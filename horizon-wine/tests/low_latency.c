/* Low latency (source/low_latency.h) against a screen in memory: a program
 * that makes its frames faster than the screen shows them, one slower, one
 * whose GPU takes most of a refresh, frames now and then late, a compositor
 * that takes frames before the refresh, the screen's rate changing, and the
 * [LATENCY] line.
 *
 *   cc -std=gnu11 -Wall -Wextra -Werror -O1 -g -fsanitize=address,undefined \
 *      -I source tests/low_latency.c -o /tmp/low_latency
 */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "low_latency.h"

#define MS 19200        /* the console's tick */
#define P60 320000      /* 60 Hz */
#define P50 384000      /* 50 Hz */
#define FRAMES 3000
#define SKIP 300        /* frames before what a run measures: the turns settle */

static unsigned int seed;

/* 0 to n, the same each run. */
static int64_t rnd( int64_t n )
{
    seed = seed * 1103515245u + 12345u;
    return n > 0 ? (int64_t)((seed >> 8) % (uint64_t)(n + 1)) : 0;
}

/* The program and the screen. cpu: the program's thread from a frame's
 * beginning to handing it over; lag: from then to the frame queued for the
 * screen (Mesa's GL thread); gpu: the GPU from then, after the frame before
 * it, to ready; noise: up to that much more of each, at random. hitch: every
 * hitch_every-th frame takes that much more on the thread. latch: how long
 * before a refresh the compositor takes a frame. wake: how long after a refresh
 * the console's thread that waits for them hears of it, up to twice that. images:
 * the swapchain's, which hold back a program that runs ahead. period, then
 * period2 from change_at on. on: low latency. */
struct program
{
    int64_t cpu, lag, gpu, noise, hitch, latch, wake, period, period2, change_at;
    int hitch_every, images, on;
    int present;   /* handed over at Direct3D's present: frames on their way to the queue count as in flight */
};

/* What a run came to, over the frames past the first SKIP. */
struct run
{
    double latency;         /* from a frame's beginning to the refresh that showed it, ms, on average */
    double worst;           /* the most of that, ms */
    unsigned int frames;    /* shown */
    unsigned int repeats;   /* refreshes that showed no new frame */
    unsigned int waited;    /* frames that, ready, waited a refresh behind another */
    unsigned int late;      /* frames whose turn had passed when the one before was handed over */
    unsigned int slept;     /* frames that waited for their turn */
    unsigned int held;      /* of them, for the GPU */
};

static int64_t refreshes[8000];
static int64_t begin[FRAMES], handed_at[FRAMES], queued[FRAMES], ready[FRAMES], shown[FRAMES];
static int behind[FRAMES];

/* Frames up to the i-th queued for the screen by t and not ready, and the
 * first of them. */
/* Frames the GPU has yet to finish at t, of those up to i: queued, and with
 * pending also those handed over and on their way to the queue. */
static unsigned int in_flight( int i, int64_t t, int *first, int pending )
{
    unsigned int count = 0;

    *first = -1;
    for (; i >= 0 && ready[i] > t; i--)
    {
        if ((pending ? handed_at[i] : queued[i]) > t) continue;
        count++;
        *first = i;
    }
    return count;
}

static void simulate( const struct program *prog, struct low_latency *ll, struct run *out )
{
    int64_t now = 0, total = 0, period, handed, t;
    unsigned int vsyncs_fed = 0, readies_fed = 0, lags_fed = 0, late = 0, slept = 0, held = 0, k, count = 0, gpu_frames;
    int i, first_in_flight;

    memset( out, 0, sizeof(*out) );
    seed = 12345;
    low_latency_init( ll, MS );
    refreshes[0] = 5 * MS;
    for (k = 1; k < sizeof(refreshes) / sizeof(*refreshes); k++)
    {
        period = prog->change_at && refreshes[k - 1] >= prog->change_at ? prog->period2 : prog->period;
        refreshes[k] = refreshes[k - 1] + period;
    }
    k = 0;
    for (i = 0; i < FRAMES; i++)
    {
        int64_t cpu = prog->cpu + rnd( prog->noise ), gpu = prog->gpu + rnd( prog->noise ), first;

        if (prog->hitch_every && i % prog->hitch_every == prog->hitch_every - 1) cpu += prog->hitch;
        begin[i] = now;
        handed = now + cpu;
        /* A swapchain image is free once the frame after the one it held is
         * on the screen. */
        if (prog->images && i >= prog->images - 1 && handed < shown[i - prog->images + 1])
            handed = shown[i - prog->images + 1];
        handed_at[i] = handed;
        queued[i] = handed + prog->lag;
        ready[i] = (i && ready[i - 1] > queued[i] ? ready[i - 1] : queued[i]) + gpu;
        /* At each refresh the compositor takes the oldest frame ready by its
         * latch, one a refresh. */
        while (refreshes[k] - prog->latch < ready[i]) k++;
        first = refreshes[k];
        if (i && first <= shown[i - 1])
        {
            unsigned int m = k;

            while (refreshes[m] <= shown[i - 1]) m++;
            shown[i] = refreshes[m];
        }
        else shown[i] = first;
        assert( k + 4 < sizeof(refreshes) / sizeof(*refreshes) );
        behind[i] = i && shown[i - 1] > queued[i];
        if (i >= SKIP)
        {
            int64_t latency = shown[i] - begin[i];

            total += latency;
            if ((double)latency / MS > out->worst) out->worst = (double)latency / MS;
            if (shown[i] > first) out->waited++;
            if (i > SKIP)
            {
                out->repeats += (unsigned int)((shown[i] - shown[i - 1] - 1) /
                                               (prog->change_at && shown[i] > prog->change_at ? prog->period2
                                                                                              : prog->period));
            }
            count++;
        }
        /* With low latency the program's thread waits, after handing a frame
         * over, while the GPU has two to do, three for Direct3D's counted from
         * its present (source/low_latency.c). */
        t = handed;
        while (prog->on && (gpu_frames = in_flight( i, t, &first_in_flight, prog->present )) >= low_latency_most_in_flight( ll, prog->present ))
            t = ready[first_in_flight];
        gpu_frames = in_flight( i, t, &first_in_flight, prog->present );
        /* Direct3D's frames, as the console hears of them queued. */
        while (prog->present && lags_fed <= (unsigned int)i && queued[lags_fed] <= t)
        {
            low_latency_queued( ll, handed_at[lags_fed], queued[lags_fed] );
            lags_fed++;
        }
        /* What the console's threads hear of by then, in order: the
         * refreshes, a little after them, and the frames' readiness. */
        for (;;)
        {
            int64_t vsync = refreshes[vsyncs_fed] + prog->wake + rnd( prog->wake );
            int64_t done = readies_fed <= (unsigned int)i && queued[readies_fed] <= t ? ready[readies_fed]
                                                                                       : INT64_MAX;

            if (vsync <= done && vsync <= t)
            {
                low_latency_vsync( ll, vsync );
                vsyncs_fed++;
            }
            else if (done <= t)
            {
                low_latency_ready( ll, queued[readies_fed], done, behind[readies_fed] );
                readies_fed++;
            }
            else break;
        }
        if (prog->on)
        {
            unsigned int frames_late = ll->late, frames_slept = ll->slept, frames_held = ll->held;

            now = low_latency_begin( ll, handed, t, gpu_frames );
            assert( now >= t );
            assert( now - t <= 2 * (prog->period2 > prog->period ? prog->period2 : prog->period) );
            if (i >= SKIP)
            {
                late += ll->late - frames_late;
                slept += ll->slept - frames_slept;
                held += ll->held - frames_held;
            }
            if (ll->late != frames_late) assert( now == t );
        }
        else now = handed;
    }
    out->latency = (double)total / count / MS;
    out->frames = count;
    out->late = late;
    out->slept = slept;
    out->held = held;
}

static void show( const char *name, const struct run *off, const struct run *on, const struct low_latency *ll )
{
    printf( "  %-24s off %5.1f ms (worst %5.1f) %3u repeats | on %5.1f ms (worst %5.1f) %3u repeats, %3u waited, "
            "%4u slept, %4u held, %4u late, margin %.2f ms\n", name, off->latency, off->worst, off->repeats,
            on->latency, on->worst, on->repeats, on->waited, on->slept, on->held, on->late,
            (double)low_latency_margin( ll ) / MS );
}

static void test_helpers(void)
{
    assert( low_latency_mod( 5, 4 ) == 1 );
    assert( low_latency_mod( -1, 4 ) == 3 );
    assert( low_latency_mod( -8, 4 ) == 0 );
    assert( low_latency_wrap( 3, 10 ) == 3 );
    assert( low_latency_wrap( 5, 10 ) == 5 );
    assert( low_latency_wrap( 6, 10 ) == -4 );
    assert( low_latency_wrap( -6, 10 ) == 4 );
    assert( low_latency_clamp( 5, 0, 3 ) == 3 );
    assert( low_latency_clamp( -5, 0, 3 ) == 0 );
    assert( low_latency_clamp( 2, 0, 3 ) == 2 );
}

static void test_vsync(void)
{
    struct low_latency ll;
    int64_t t = 1000 * MS, period, vsync;
    int i;

    low_latency_init( &ll, MS );
    /* Nothing is known before two refreshes. */
    assert( low_latency_begin( &ll, t, t, 0 ) == t );
    low_latency_vsync( &ll, t );
    assert( !ll.period );
    low_latency_vsync( &ll, t + P60 + MS / 2 );
    assert( ll.period == P60 + MS / 2 );
    /* Followed through the thread's wake-up jitter, and a refresh it slept
     * through counts over. */
    seed = 7;
    for (i = 2; i < 600; i++)
    {
        if (i % 50 == 0) continue;
        low_latency_vsync( &ll, t + i * (int64_t)P60 + rnd( MS / 4 ) );
    }
    assert( ll.period > P60 - MS / 50 && ll.period < P60 + MS / 50 );
    assert( low_latency_mod( ll.vsync - t, P60 ) < MS / 4 );
    /* Another rate: measured again. */
    t += 600 * (int64_t)P60;
    for (i = 0; i < 200; i++) low_latency_vsync( &ll, t + i * (int64_t)P50 );
    assert( ll.period > P50 - MS / 50 && ll.period < P50 + MS / 50 );
    /* One heard of late is passed over, three in a row are another rate. */
    t += 200 * (int64_t)P50;
    low_latency_vsync( &ll, t - P50 );
    period = ll.period;
    vsync = ll.vsync;
    low_latency_vsync( &ll, t + 7 * MS );
    assert( ll.period == period && ll.vsync == vsync && ll.outliers == 1 );
    low_latency_vsync( &ll, t + P50 );
    assert( ll.period == period && !ll.outliers );
    low_latency_vsync( &ll, t + 2 * P50 + 7 * MS );
    low_latency_vsync( &ll, t + 3 * P50 + 13 * MS );
    assert( ll.outliers == 2 && ll.period == period );
    low_latency_vsync( &ll, t + 4 * P50 + 7 * MS + 26 * MS );
    assert( !ll.period && !ll.outliers && ll.vsync == t + 4 * P50 + 33 * MS );
    low_latency_vsync( &ll, t + 4 * P50 + 33 * MS + P60 );
    assert( ll.period == P60 );
    /* Ten seconds not heard of: from there, at the same rate. */
    low_latency_vsync( &ll, t + 4 * P50 + 33 * MS + P60 + 11000 * MS + 3 * MS );
    assert( ll.period == P60 && ll.vsync == t + 4 * P50 + 33 * MS + P60 + 11003 * MS );
    /* A time that goes back is taken as the latest. */
    low_latency_vsync( &ll, 5 );
    assert( ll.vsync == 5 );
}

/* A frame queued behind another: whether it waited for a refresh for it. */
static void test_waits(void)
{
    struct low_latency ll;
    int64_t base = 100 * (int64_t)P60;
    unsigned int i;

    low_latency_init( &ll, MS );
    assert( !low_latency_ready( &ll, base, base + MS, 1 ) );  /* no refreshes known */
    assert( !ll.readies );
    low_latency_vsync( &ll, base );
    low_latency_vsync( &ll, base + P60 );
    /* Queued 10 ms after a refresh and ready 5 ms later: the other frame
     * was still there to be shown. */
    assert( low_latency_ready( &ll, base + 10 * MS, base + 15 * MS, 1 ) );
    assert( ll.behind == 1 && ll.behind_run == 1 && !ll.skip );
    /* Queued 10 ms after a refresh and ready 10 ms later: the next refresh
     * took the other one first, this one waited for nothing. */
    assert( !low_latency_ready( &ll, base + 10 * MS, base + 20 * MS, 1 ) );
    assert( ll.behind == 1 && !ll.behind_run );
    assert( !low_latency_ready( &ll, base + 10 * MS, base + 11 * MS, 0 ) );
    /* Twice in a row: a queue, emptied by the next frame waiting a refresh
     * more. While the turns settle it is no miss. */
    assert( low_latency_ready( &ll, base + 2 * MS, base + 3 * MS, 1 ) );
    assert( !ll.skip );
    assert( low_latency_ready( &ll, base + 2 * MS, base + 3 * MS, 1 ) );
    assert( ll.skip && ll.drains == 1 && !ll.misses );
    assert( ll.margin_base == MS + MS / 2 );
    /* Then a few frames before another is asked for. */
    for (i = 0; i < LOW_LATENCY_COOLDOWN; i++) low_latency_ready( &ll, base + 2 * MS, base + 3 * MS, 1 );
    assert( ll.drains == 1 );
    while (ll.settle < LOW_LATENCY_SETTLED) low_latency_ready( &ll, base + 2 * MS, base + 3 * MS, 0 );
    /* Settled, a queue is a frame that missed its refresh: more margin. */
    low_latency_ready( &ll, base + 2 * MS, base + 3 * MS, 1 );
    low_latency_ready( &ll, base + 2 * MS, base + 3 * MS, 1 );
    assert( ll.drains == 2 && ll.misses == 1 && ll.margin_base == 2 * MS );
    /* Unless a frame began late just before: the queue is that one's. */
    ll.late_recent = 1;
    for (i = 0; i < LOW_LATENCY_COOLDOWN; i++) low_latency_ready( &ll, base + 2 * MS, base + 3 * MS, 0 );
    low_latency_ready( &ll, base + 2 * MS, base + 3 * MS, 1 );
    low_latency_ready( &ll, base + 2 * MS, base + 3 * MS, 1 );
    assert( ll.drains == 3 && ll.misses == 1 && ll.margin_base == 2 * MS );
    /* The skip is a refresh later for the next frame. */
    ll.skip = 1;
    ll.correction = 0;
    ll.next = base + 50 * MS;
    assert( low_latency_begin( &ll, base + 40 * MS, base + 40 * MS, 0 ) == base + 50 * MS + ll.period );
    assert( !ll.skip );
}

/* The margin: grows a half millisecond a miss up to 6 ms, shrinks a quarter
 * each LOW_LATENCY_CLEAN frames that waited behind none, down to 1 ms. */
static void test_margin(void)
{
    struct low_latency ll;
    int64_t base = 100 * (int64_t)P60;
    unsigned int i;

    low_latency_init( &ll, MS );
    low_latency_vsync( &ll, base );
    low_latency_vsync( &ll, base + P60 );
    assert( low_latency_margin( &ll ) == MS + MS / 2 );
    for (i = 0; i < 40; i++)
    {
        ll.settle = LOW_LATENCY_SETTLED;
        ll.cooldown = 0;
        low_latency_ready( &ll, base, base + MS, 1 );
        low_latency_ready( &ll, base, base + MS, 1 );
    }
    assert( ll.margin_base == 6 * MS );
    ll.jitter = 0;
    for (i = 0; i < 40 * LOW_LATENCY_CLEAN; i++) low_latency_ready( &ll, base, base + MS, 0 );
    assert( ll.margin_base == MS );
    /* With jitter, three times it more, up to half a refresh. */
    ll.jitter = MS;
    assert( low_latency_margin( &ll ) == 4 * MS );
    ll.jitter = 10 * MS;
    assert( low_latency_margin( &ll ) == P60 / 2 );
}

/* The GPU: its time for a frame is measured only from frames that kept it
 * busy one after another, and only three of those in a row hold frames back,
 * to be handed over just before it is done with the ones it has. */
static void test_gpu(void)
{
    struct low_latency ll;
    int64_t base = 100 * (int64_t)P60, t, now;
    unsigned int i;

    low_latency_init( &ll, MS );
    low_latency_vsync( &ll, base );
    low_latency_vsync( &ll, base + P60 );
    /* Queued after the one before was ready: the GPU waited between them. */
    t = base + 2 * P60;
    for (i = 0; i < 6; i++, t += 25 * MS) low_latency_ready( &ll, t, t + 5 * MS, 0 );
    assert( !ll.gpu_frame && !ll.back_to_back && ll.last_ready == t - 20 * MS );
    now = t;
    assert( low_latency_begin( &ll, now, now, 1 ) == now );  /* a new start */
    ll.cpu = 5 * MS;
    ll.cpu_jitter = MS / 2;
    ll.began = 0;
    assert( low_latency_begin( &ll, now + 30 * MS, now + 30 * MS, 1 ) == now + 30 * MS );
    assert( !ll.held );
    /* Queued while the GPU was on the one before, twice: measured, but not yet
     * three in a row. */
    t = ll.last_ready;
    low_latency_ready( &ll, t - 4 * MS, t + 22 * MS, 0 );
    low_latency_ready( &ll, t + 10 * MS, t + 44 * MS, 0 );
    assert( ll.back_to_back == 2 && ll.gpu_frame == 22 * MS );
    now = t + 50 * MS;
    ll.next = now + MS;
    ll.correction = 0;
    ll.began = 0;
    assert( low_latency_begin( &ll, now, now, 1 ) == now + MS && !ll.held );
    /* Three: the frame after begins so as to be handed over its time and a
     * margin (a millisecond and twice the jitter) before the GPU is done with
     * the frames it has. */
    low_latency_ready( &ll, t + 30 * MS, t + 66 * MS, 0 );
    assert( ll.back_to_back == 3 && ll.gpu_frame == 22 * MS && ll.last_ready == t + 66 * MS );
    now = t + 70 * MS;
    ll.next = now - MS;  /* its turn has passed */
    ll.began = 0;
    assert( low_latency_begin( &ll, now, now, 1 ) == t + 66 * MS + 22 * MS - 5 * MS - 2 * MS );
    assert( ll.held == 1 && ll.began == t + 81 * MS );
    ll.next = now - MS;
    ll.began = 0;
    assert( low_latency_begin( &ll, now, now, 2 ) == t + 66 * MS + 44 * MS - 5 * MS - 2 * MS );
    /* At most two refreshes. */
    ll.next = now - MS;
    ll.began = 0;
    assert( low_latency_begin( &ll, now, now, 5 ) == now + 2 * P60 );
    /* Nothing for it to do: not held. */
    ll.next = now - MS;
    ll.began = 0;
    assert( low_latency_begin( &ll, now, now, 0 ) == now );
    /* A frame queued after the GPU was done ends the run. */
    low_latency_ready( &ll, t + 90 * MS, t + 95 * MS, 0 );
    assert( !ll.back_to_back && ll.gpu_frame == 22 * MS );
    /* The program's time for a frame: from its beginning to its hand-over. */
    low_latency_init( &ll, MS );
    low_latency_vsync( &ll, base );
    low_latency_vsync( &ll, base + P60 );
    now = base + 2 * P60;
    assert( low_latency_begin( &ll, now, now, 0 ) == now && ll.began == now );
    low_latency_begin( &ll, now + 6 * MS, now + 6 * MS, 0 );
    assert( ll.cpu == 6 * MS && !ll.cpu_jitter && ll.began == now + P60 );
    low_latency_begin( &ll, now + P60 + 14 * MS, now + P60 + 14 * MS, 0 );
    assert( ll.cpu == 7 * MS && ll.cpu_jitter == MS );
}

/* A turn never more than two refreshes away: one that is, from a correction
 * or a skip piled onto it, is a refresh from now. */
static void test_turn_limit(void)
{
    struct low_latency ll;
    int64_t base = 100 * (int64_t)P60, now;

    low_latency_init( &ll, MS );
    low_latency_vsync( &ll, base );
    low_latency_vsync( &ll, base + P60 );
    now = base + 2 * P60;
    low_latency_begin( &ll, now, now, 0 );
    ll.next = now + 3 * P60;
    assert( low_latency_begin( &ll, now + MS, now + MS, 0 ) == now + MS + P60 );
    assert( ll.next == now + MS + 2 * P60 );
    ll.next = now + MS + 2 * P60;
    ll.skip = 1;
    assert( low_latency_begin( &ll, now + 2 * MS, now + 2 * MS, 0 ) == now + 2 * MS + P60 );
}

/* A pause starts the turns again: that frame begins at once. */
static void test_pause(void)
{
    struct low_latency ll;
    int64_t base = 100 * (int64_t)P60, t;

    low_latency_init( &ll, MS );
    low_latency_vsync( &ll, base );
    low_latency_vsync( &ll, base + P60 );
    t = base + P60 + MS;
    assert( low_latency_begin( &ll, t, t, 0 ) == t );
    assert( ll.next == t + P60 );
    assert( low_latency_begin( &ll, t + MS, t + MS, 0 ) == t + P60 );
    ll.correction = 3 * MS;
    ll.skip = 1;
    t += 400 * MS;
    assert( low_latency_begin( &ll, t, t, 0 ) == t );
    assert( !ll.correction && !ll.skip && ll.next == t + P60 );
    /* Off: the same. */
    low_latency_restart( &ll );
    assert( low_latency_begin( &ll, t + MS, t + MS, 0 ) == t + MS );
}

static void compare( const char *name, struct program prog, struct run *off, struct run *on, struct low_latency *ll )
{
    prog.on = 0;
    simulate( &prog, ll, off );
    prog.on = 1;
    simulate( &prog, ll, on );
    show( name, off, on, ll );
}

/* Faster than the screen: the queues fill without it, and with it a frame
 * is shown within a refresh of beginning, still every refresh. */
static void test_fast(void)
{
    struct program prog = { .cpu = 4 * MS, .gpu = 3 * MS, .noise = MS, .wake = MS / 5, .period = P60, .images = 3 };
    struct low_latency ll;
    struct run off, on;

    compare( "fast program", prog, &off, &on, &ll );
    assert( off.latency > 30 );
    assert( on.latency < 13 && on.worst < 30 );
    assert( on.repeats <= off.repeats + on.frames / 200 );
    assert( on.waited <= on.frames / 100 );
    assert( on.slept >= on.frames * 9 / 10 );
    assert( low_latency_margin( &ll ) <= 3 * MS );
}

/* The same through Mesa's GL thread, which queues the frame 1.5 ms after the
 * program handed it over, with more for the GPU. */
static void test_fast_lag(void)
{
    struct program prog = { .cpu = 4 * MS, .lag = MS + MS / 2, .gpu = 8 * MS, .noise = 2 * MS, .wake = MS / 5,
                            .period = P60, .images = 3 };
    struct low_latency ll;
    struct run off, on;

    compare( "through the GL thread", prog, &off, &on, &ll );
    assert( on.latency < off.latency - 25 && on.latency < 20 );
    assert( on.repeats <= off.repeats + on.frames / 100 );
    assert( on.waited <= on.frames / 50 );
}

/* Slower than the screen: never held back. */
static void test_slow(void)
{
    struct program prog = { .cpu = 19 * MS, .gpu = 3 * MS, .noise = 2 * MS, .wake = MS / 5, .period = P60, .images = 3 };
    struct low_latency ll;
    struct run off, on;

    compare( "slow program", prog, &off, &on, &ll );
    assert( on.slept <= on.frames / 50 );
    assert( on.repeats <= off.repeats + on.frames / 100 );
    assert( on.latency <= off.latency + 1 );
}

/* The GPU takes most of a refresh, so each frame is queued while the one
 * before is still to be shown: no queue to empty, every refresh still shows
 * a frame. */
static void test_gpu_heavy(void)
{
    struct program prog = { .cpu = 3 * MS, .gpu = 14 * MS + MS / 2, .noise = MS / 2, .wake = MS / 5,
                            .period = P60, .images = 3 };
    struct low_latency ll;
    struct run off, on;

    compare( "GPU most of a refresh", prog, &off, &on, &ll );
    assert( on.latency < off.latency - 10 );
    assert( on.repeats <= off.repeats + on.frames / 100 );
    assert( ll.misses <= 2 );
}

/* The GPU is slower than the screen: frames are held back from the GPU's
 * queue instead, one frame to do after the one it is on. */
static void test_gpu_bound(void)
{
    struct program prog = { .cpu = 5 * MS, .gpu = 22 * MS, .noise = MS, .wake = MS / 5, .period = P60, .images = 3 };
    struct low_latency ll;
    struct run off, on;

    compare( "GPU slower than screen", prog, &off, &on, &ll );
    assert( on.latency < off.latency - 15 );
    assert( on.repeats <= off.repeats + on.frames / 100 );
}

/* A frame now and then much later on the program's thread: it begins at
 * once after, and the queue it left is emptied. */
static void test_hitches(void)
{
    struct program prog = { .cpu = 5 * MS, .gpu = 3 * MS, .noise = MS, .hitch = 14 * MS, .hitch_every = 97,
                            .wake = MS / 5, .period = P60, .images = 3 };
    struct low_latency ll;
    struct run off, on;

    compare( "a hitch every 97", prog, &off, &on, &ll );
    assert( on.late >= on.frames / 97 / 2 );
    assert( on.latency < off.latency - 15 );
    assert( on.repeats <= off.repeats + on.frames / 30 );
}

/* The compositor takes frames 2.5 ms before the refresh the console hears
 * of: frames that are ready by the margin miss it, until it grows. */
static void test_latch(void)
{
    struct program prog = { .cpu = 4 * MS, .gpu = 3 * MS, .noise = MS, .latch = 2 * MS + MS / 2, .wake = MS / 5,
                            .period = P60, .images = 3 };
    struct low_latency ll;
    struct run off, on;

    compare( "compositor 2.5 ms early", prog, &off, &on, &ll );
    assert( ll.margin_base > MS + MS / 2 );
    assert( on.latency < 16 );
    assert( on.repeats <= off.repeats + on.frames / 50 );
}

/* Direct3D: the program's thread hands frames over at its present, and
 * wined3d's command stream or DXVK's threads take them on to the screen's
 * queue some milliseconds later. */
static void test_d3d(void)
{
    struct program prog = { .cpu = 5 * MS, .lag = 6 * MS, .gpu = 8 * MS, .noise = 2 * MS, .wake = MS / 5,
                            .period = P60, .images = 3, .present = 1 };
    struct low_latency ll;
    struct run off, on;

    compare( "Direct3D, queued 6 ms on", prog, &off, &on, &ll );
    assert( on.latency < off.latency - 20 && on.latency < 27 );
    assert( on.repeats <= off.repeats + on.frames / 100 );
    assert( on.waited <= on.frames / 50 );
    assert( ll.lag > 5 * MS && ll.lag < 7 * MS );
}

/* The same with the GPU slower than the screen: the frames on their way to
 * the queue count as the GPU's, and the turn makes up for the way. */
static void test_d3d_gpu_bound(void)
{
    struct program prog = { .cpu = 4 * MS, .lag = 5 * MS, .gpu = 22 * MS, .noise = MS, .wake = MS / 5,
                            .period = P60, .images = 3, .present = 1 };
    struct low_latency ll;
    struct run off, on;

    compare( "Direct3D, GPU slower", prog, &off, &on, &ll );
    assert( on.latency < off.latency - 20 && on.latency < 43 );
    assert( on.repeats <= off.repeats + on.frames / 100 );
    assert( on.held >= on.frames / 2 );
    /* Handed over the way to the queue before the GPU is free: none late. */
    assert( on.late <= on.frames / 50 );
}

/* Prince of Persia through DXVK: the game's thread 13 ms a frame, DXVK's
 * command stream and its present 14 more before the frame reaches the queue, the GPU 7. The
 * program's thread works on the next frame while the stream records this one;
 * with only two frames counted as the GPU's from the present it waited for the
 * stream each frame and a refresh went by without a new frame, 47 to 53 FPS. */
static void test_d3d_command_stream(void)
{
    struct program prog = { .cpu = 13 * MS, .lag = 14 * MS, .gpu = 7 * MS, .noise = MS, .wake = MS / 5,
                            .period = P60, .images = 3, .present = 1 };
    struct low_latency ll;
    struct run off, on;

    compare( "Direct3D, a busy stream", prog, &off, &on, &ll );
    assert( on.repeats <= off.repeats + on.frames / 100 );
    assert( on.latency <= off.latency + 1 );
}

/* About as slow as the screen, and uneven (the program's thread 12 ms, up to
 * 8 more): held back, frames that take longer than their turn leave the
 * screen without a new one at a refresh, where without low latency the queue
 * would fill it. Not held back for a while then. */
static void test_uneven(void)
{
    struct program prog = { .cpu = 12 * MS, .lag = MS, .gpu = 5 * MS, .noise = 8 * MS, .wake = MS / 5,
                            .period = P60, .images = 3 };
    struct low_latency ll;
    struct run off, on;

    compare( "uneven, near the screen", prog, &off, &on, &ll );
    assert( ll.relaxes >= 1 );
    assert( on.repeats <= off.repeats + on.frames / 50 );
    assert( on.latency <= off.latency + 1 );
}

/* Refreshes that showed no new frame, from when frames were ready. */
static void test_relax(void)
{
    struct low_latency ll;
    int64_t base = 100 * (int64_t)P60, t;
    unsigned int i;

    low_latency_init( &ll, MS );
    low_latency_vsync( &ll, base );
    low_latency_vsync( &ll, base + P60 );
    ll.settle = LOW_LATENCY_SETTLED;
    /* Each ready 3 ms before a refresh, one a refresh: none missed. */
    t = base + 2 * P60 - 3 * MS;
    for (i = 0; i < 4; i++, t += P60) low_latency_ready( &ll, t - 5 * MS, t, 0 );
    assert( !ll.repeats && ll.shown == base + 5 * P60 );
    /* Ready just past its refresh: the screen showed none at that one. */
    t += 4 * MS;
    low_latency_ready( &ll, t - 9 * MS, t, 0 );
    assert( ll.repeats == 256 && ll.shown == base + 7 * P60 );
    /* The next ready before the same refresh waits behind it: shown at the
     * one after, none missed. */
    t += P60 - 7 * MS;
    low_latency_ready( &ll, t - 5 * MS, t, 0 );
    assert( ll.repeats == 255 && ll.shown == base + 8 * P60 );
    /* Two refreshes without, and then a pause (a load): not counted. */
    t = base + 11 * P60 - 3 * MS;
    low_latency_ready( &ll, t - 5 * MS, t, 0 );
    assert( ll.repeats == 255 + 2 * 256 && ll.shown == base + 11 * P60 );
    t += 10 * P60;
    low_latency_ready( &ll, t - 5 * MS, t, 0 );
    assert( ll.repeats == 255 + 2 * 256 && ll.shown == base + 21 * P60 );
    /* One far ahead of when frames are ready (the refreshes measured again,
     * or frames faster than them): from this frame, not counted. */
    ll.shown = base + 40 * P60;
    low_latency_ready( &ll, t - 5 * MS, t, 0 );
    assert( ll.repeats == 255 + 2 * 256 && ll.shown == base + 21 * P60 );
    /* More than six: not held back for 300 frames. */
    for (i = 0; i < 4; i++)
    {
        t += 2 * P60;
        low_latency_ready( &ll, t - 5 * MS, t, 0 );
    }
    assert( ll.relax == LOW_LATENCY_RELAX && ll.relaxes == 1 && !ll.repeats );
    assert( ll.relax_next == 2 * LOW_LATENCY_RELAX );
    /* Not counted meanwhile. */
    t += 3 * P60;
    low_latency_ready( &ll, t - 5 * MS, t, 0 );
    assert( !ll.repeats );
    /* Each frame begins at once, then the turns start again. */
    t += MS;
    for (i = 1; i < LOW_LATENCY_RELAX; i++) assert( low_latency_begin( &ll, t + i, t + i, 0 ) == t + i );
    assert( ll.relax == 1 && ll.relaxed == LOW_LATENCY_RELAX - 1 && !ll.slept );
    t += 5 * P60;
    assert( low_latency_begin( &ll, t, t, 0 ) == t );
    assert( !ll.relax && ll.relaxed == LOW_LATENCY_RELAX && ll.next == t + P60 && !ll.settle );
    assert( low_latency_begin( &ll, t + MS, t + MS, 0 ) == t + P60 );
    /* Back within a minute: twice as long, up to half a minute. */
    ll.settle = LOW_LATENCY_SETTLED;
    ll.repeats = LOW_LATENCY_REPEATS * 256;
    t = ll.shown;
    low_latency_ready( &ll, t + P60, t + 2 * P60 - 3 * MS, 0 );
    assert( ll.relax == 2 * LOW_LATENCY_RELAX && ll.relax_next == 4 * LOW_LATENCY_RELAX && ll.relaxes == 2 );
    ll.relax = 0;
    ll.relax_next = LOW_LATENCY_RELAX_MOST;
    ll.repeats = LOW_LATENCY_REPEATS * 256;
    t = ll.shown;
    low_latency_ready( &ll, t + P60, t + 2 * P60 - 3 * MS, 0 );
    assert( ll.relax == LOW_LATENCY_RELAX_MOST && ll.relax_next == LOW_LATENCY_RELAX_MOST );
    /* After a minute of turns, at first again. */
    ll.relax = 0;
    ll.turns_run = LOW_LATENCY_RELAX_FORGET;
    ll.repeats = LOW_LATENCY_REPEATS * 256;
    t = ll.shown;
    low_latency_ready( &ll, t + P60, t + 2 * P60 - 3 * MS, 0 );
    assert( ll.relax == LOW_LATENCY_RELAX && ll.relax_next == 2 * LOW_LATENCY_RELAX );
    /* Not while the GPU is the slower: it fills the refreshes it can. */
    ll.relax = 0;
    ll.relaxes = 0;
    ll.repeats = LOW_LATENCY_REPEATS * 256;
    ll.back_to_back = LOW_LATENCY_GPU_BOUND;
    t = ll.shown;
    low_latency_ready( &ll, ll.last_ready - MS, t + 2 * P60 - 3 * MS, 0 );
    assert( !ll.relax && !ll.relaxes && ll.repeats == LOW_LATENCY_REPEATS * 256 );
    /* Nor before the turns found their place. */
    ll.back_to_back = 0;
    ll.settle = 0;
    t = ll.shown;
    low_latency_ready( &ll, t + P60, t + 2 * P60 - 3 * MS, 0 );
    assert( !ll.relax && !ll.relaxes );
    /* Low latency off: forgotten, the turns from the next frame. */
    ll.relax = 5;
    low_latency_restart( &ll );
    assert( !ll.relax );
}

/* The panel goes from 60 to 50 Hz (display sync) half way. */
static void test_rate_change(void)
{
    struct program prog = { .cpu = 4 * MS, .gpu = 3 * MS, .noise = MS, .wake = MS / 5, .period = P60,
                            .period2 = P50, .change_at = 1500 * (int64_t)P60, .images = 3 };
    struct low_latency ll;
    struct run off, on;

    compare( "60 Hz, then 50 Hz", prog, &off, &on, &ll );
    assert( ll.period > P50 - MS / 20 && ll.period < P50 + MS / 20 );
    assert( on.latency < 15 );
    assert( on.repeats <= off.repeats + on.frames / 50 );
}

static void test_report(void)
{
    struct low_latency ll;
    char line[512], *part;
    size_t cut;
    int64_t base = 100 * (int64_t)P60;

    low_latency_init( &ll, MS );
    assert( !low_latency_report( &ll, 1, 0, 0, line, sizeof(line) ) );
    assert( low_latency_report( &ll, 0, 600, 450, line, sizeof(line) ) );
    assert( !strcmp( line, "[LATENCY] low latency off: 600 frames queued for the screen, 450 (75%) behind another, "
                           "a refresh later each" ) );
    low_latency_vsync( &ll, base );
    low_latency_vsync( &ll, base + P60 );
    assert( low_latency_begin( &ll, base + P60 + MS, base + P60 + MS, 0 ) == base + P60 + MS );
    assert( low_latency_begin( &ll, base + P60 + 2 * MS, base + P60 + 2 * MS, 0 ) == base + 2 * P60 + MS );
    assert( low_latency_begin( &ll, base + 4 * P60, base + 4 * P60, 0 ) == base + 4 * P60 );
    low_latency_ready( &ll, base + 2 * P60 + 3 * MS, base + 2 * P60 + 5 * MS, 1 );
    assert( low_latency_report( &ll, 1, 3, 1, line, sizeof(line) ) );
    puts( line );
    assert( !strncmp( line, "[LATENCY] low latency on: 3 frames, 1 waited 15.7 ms on average for their turn, 1 late, "
                            "0 held for the GPU (0.0 ms a frame); ready 11.7 ms before the refresh (margin ", 151 ) );
    assert( strstr( line, "1 of 3 queued waited behind another, 0 queues emptied (0 frames missed); refresh 16.67 ms" ) );
    /* Counted again from there. */
    assert( !ll.frames && !ll.slept && !ll.late && !ll.readies && !ll.behind && !ll.slept_total && !ll.slack_total &&
            !ll.held && !ll.drains && !ll.misses );
    /* Low latency on but no frame through it (another swap interval): off. */
    assert( low_latency_report( &ll, 1, 10, 0, line, sizeof(line) ) );
    assert( !strncmp( line, "[LATENCY] low latency off: 10 frames", 36 ) );
    /* Cut short, not over the end. */
    assert( low_latency_report( &ll, 0, 10, 0, line, 16 ) );
    assert( strlen( line ) == 15 );
    /* Turns taken at Direct3D's present: said at the end, and counted again. */
    assert( low_latency_begin( &ll, base + 6 * P60, base + 6 * P60, 0 ) );
    ll.presents = 1;
    low_latency_queued( &ll, base + 6 * P60, base + 6 * P60 + 6 * MS );
    assert( low_latency_report( &ll, 1, 1, 0, line, sizeof(line) ) );
    assert( strstr( line, "; refresh 16.67 ms; 1 at Direct3D's present, queued 6.0 ms after it" ) );
    assert( !ll.presents && ll.lag == 6 * MS );
    /* None at it: the line as it was. */
    assert( low_latency_begin( &ll, base + 7 * P60, base + 7 * P60, 0 ) );
    assert( low_latency_report( &ll, 1, 1, 0, line, sizeof(line) ) );
    assert( strstr( line, "; refresh 16.67 ms" ) && !strstr( line, "Direct3D" ) );
    /* Cut short in the part for Direct3D, not over the end. */
    assert( low_latency_begin( &ll, base + 8 * P60, base + 8 * P60, 0 ) );
    ll.presents = 1;
    assert( low_latency_report( &ll, 1, 1, 0, line, sizeof(line) ) );
    assert( (part = strstr( line, "; 1 at Direct3D" )) );
    cut = part - line + 6;
    assert( low_latency_begin( &ll, base + 9 * P60, base + 9 * P60, 0 ) );
    ll.presents = 1;
    assert( low_latency_report( &ll, 1, 1, 0, line, cut ) );
    assert( strlen( line ) == cut - 1 && !strcmp( line + cut - 6, "; 1 a" ) );
    /* Frames not held back, as too many refreshes showed no new frame. */
    assert( low_latency_begin( &ll, base + 10 * P60, base + 10 * P60, 0 ) );
    ll.relaxed = 240;
    ll.relaxes = 1;
    assert( low_latency_report( &ll, 1, 1, 0, line, sizeof(line) ) );
    assert( strstr( line, "; refresh 16.67 ms; 240 not held back, too many refreshes showed no new frame (1 time)" ) );
    assert( !ll.relaxed && !ll.relaxes );
    /* Still, since the last line. */
    assert( low_latency_begin( &ll, base + 11 * P60, base + 11 * P60, 0 ) );
    ll.relaxed = 60;
    assert( low_latency_report( &ll, 1, 1, 0, line, sizeof(line) ) );
    assert( strstr( line, "; 60 not held back, too many refreshes showed no new frame" ) && !strstr( line, "time" ) );
}

/* How long Direct3D's frames take from its present to the queue. */
static void test_queued(void)
{
    struct low_latency ll;

    low_latency_init( &ll, MS );
    /* No refresh known yet. */
    low_latency_queued( &ll, 0, 5 * MS );
    assert( !ll.lag );
    ll.period = P60;
    /* Queued before it was handed over, or four refreshes after: not that
     * frame's. */
    low_latency_queued( &ll, 10 * MS, 9 * MS );
    low_latency_queued( &ll, 0, 4 * P60 );
    assert( !ll.lag );
    low_latency_queued( &ll, 0, 6 * MS );
    assert( ll.lag == 6 * MS );
    low_latency_queued( &ll, 0, 14 * MS );
    assert( ll.lag == 7 * MS );
}

/* OpenGL frame generation: each of the program's frames goes to the screen as
 * two, a frame made ahead of it (ready once the program's GPU work and its
 * own are done) and then the program's own a refresh later. Only the made
 * frame is fed (low_latency_stride, source/low_latency.c). Without low latency
 * the program runs ahead until a buffer is free, two of its frames queued;
 * with it each frame begins just in time for its made frame to be ready
 * before its refresh. */
static void frame_pairs( int on, double *latency, unsigned int *repeats, unsigned int *behinds )
{
    enum { N = 2400 };
    static int64_t begun[N], handed[N], ready[N], shown[N];
    struct low_latency ll;
    int64_t base = 1000 * MS, t = base, gpu_free = 0, total = 0;
    unsigned int vsyncs = 0, readies = 0, count = 0;
    int i;

    seed = 11;
    low_latency_init( &ll, MS );
    low_latency_stride( &ll, 2 );
    *repeats = *behinds = 0;
    for (i = 0; i < N; i++)
    {
        int64_t start, at, k;

        /* A buffer for the frame: the program's frame two before shown. */
        if (i >= 2 && t < shown[i - 2] + P60) t = shown[i - 2] + P60;
        begun[i] = t;
        handed[i] = t + 6 * MS + rnd( 2 * MS );
        start = handed[i] > gpu_free ? handed[i] : gpu_free;
        ready[i] = start + 9 * MS + rnd( MS );    /* the program's GPU work and the frame made */
        gpu_free = ready[i] + MS / 2;              /* the program's frame drawn back */
        k = low_latency_floor( ready[i] - base, P60 ) + 1;
        at = base + k * P60;
        if (i && at <= shown[i - 1] + P60) at = shown[i - 1] + 2 * P60;
        shown[i] = at;
        if (i > SKIP)
        {
            total += shown[i] - begun[i];
            count++;
            *repeats += (unsigned int)((shown[i] - shown[i - 1]) / P60 - 2);
        }
        t = handed[i];
        if (!on) continue;
        /* What the console's threads hear of by then: the refreshes, a
         * little after them, and the made frames' readiness. The program's
         * thread waits while the GPU has two of them to do. */
        for (;;)
        {
            int64_t vsync = base + (int64_t)vsyncs * P60 + MS / 4;
            unsigned int in_flight = (unsigned int)i + 1 - readies;

            if (in_flight >= 2 && ready[readies] > t && ready[readies] <= vsync) t = ready[readies];
            if (vsync <= t && (readies > (unsigned int)i || vsync <= ready[readies]))
            {
                low_latency_vsync( &ll, vsync );
                vsyncs++;
            }
            else if (readies <= (unsigned int)i && ready[readies] <= t)
            {
                int was = handed[readies] < (readies ? shown[readies - 1] + P60 : 0);

                if (low_latency_ready( &ll, handed[readies], ready[readies], was ) && readies > SKIP) (*behinds)++;
                readies++;
            }
            else if (in_flight >= 2) t = ready[readies] < vsync ? ready[readies] : vsync;
            else break;
        }
        {
            unsigned int in_flight = (unsigned int)i + 1 - readies;
            int64_t now = low_latency_begin( &ll, handed[i], t, in_flight );

            assert( now >= t && now - t <= 4 * P60 );
            t = now;
        }
    }
    *latency = (double)total / count / MS;
}

static void test_frame_pairs(void)
{
    struct low_latency ll;
    double off, on;
    unsigned int off_repeats, on_repeats, off_behind, on_behind;

    /* The stride: 1 or 2, and the turns start again when it changes. */
    low_latency_init( &ll, MS );
    assert( ll.stride == 1 );
    ll.next = 5 * MS;
    low_latency_stride( &ll, 2 );
    assert( ll.stride == 2 && !ll.next );
    ll.next = 5 * MS;
    low_latency_stride( &ll, 2 );
    assert( ll.next == 5 * MS );
    low_latency_stride( &ll, 7 );
    assert( ll.stride == 1 && !ll.next );

    frame_pairs( 0, &off, &off_repeats, &off_behind );
    frame_pairs( 1, &on, &on_repeats, &on_behind );
    printf( "  %-24s off %5.1f ms %3u repeats | on %5.1f ms %3u repeats, %u made frames waited behind another\n",
            "frame generation", off, off_repeats, on, on_repeats, on_behind );
    /* The queue goes: at least a refresh sooner, as many frames shown. */
    assert( on + 16.0 < off );
    assert( on_repeats <= 20 );
}

int main( void )
{
    test_helpers();
    test_vsync();
    test_waits();
    test_margin();
    test_pause();
    test_gpu();
    test_turn_limit();
    test_report();
    test_queued();
    puts( "low_latency: frames' latency, from beginning to the refresh that shows them:" );
    test_fast();
    test_fast_lag();
    test_slow();
    test_gpu_heavy();
    test_gpu_bound();
    test_hitches();
    test_uneven();
    test_relax();
    test_latch();
    test_rate_change();
    test_d3d();
    test_d3d_gpu_bound();
    test_d3d_command_stream();
    test_frame_pairs();
    puts( "low_latency: ok" );
    return 0;
}
