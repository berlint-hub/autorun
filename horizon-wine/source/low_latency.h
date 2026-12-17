/* Copyright 2026 Wine-NX contributors. LGPL-2.1-or-later.
 *
 * Low latency for a program's frames, as NVIDIA's Reflex does it: the
 * program's thread is held back after it handed a frame over, so that the
 * next one is made only as it can still be shown in time, and none waits in
 * a queue for the screen. Pure, so tests/low_latency.c runs it on a computer;
 * source/low_latency.c feeds it on the console.
 *
 * Why: a game that makes its frames faster than the screen shows them fills
 * every queue between them. With the screen at 60 Hz and VSync on, the
 * compositor holds a frame waiting for the next refresh, the GPU's swapchain
 * one more, Mesa's GL thread one it is still to submit, and the program then
 * waits in its next draw for room. What the player pressed reaches the screen
 * three to four refreshes later. Doom 3 spends 60 to 80 percent of its main
 * thread waiting so. Here the frame begins later instead, as late as it can
 * while it is still ready just before a refresh: the time it would have
 * waited in the queues is spent before the program reads its input.
 *
 * How:
 * - The display's vsync event gives when each refresh happens and how far
 *   apart (low_latency_vsync).
 * - Each frame queued to the screen says, once its GPU work is done, when it
 *   was ready (low_latency_ready). Where that was in the refresh says how
 *   early or late frames begin: one ready just before a refresh began as late
 *   as it could. The frames' beginnings move by part of the difference each
 *   time, so they lock onto the refresh, with the margin a frame is to keep
 *   before it.
 * - After each frame the program's thread waits for its turn, one refresh
 *   after the frame before (low_latency_begin). A frame that is late begins
 *   at once: a game slower than the screen is never held back.
 * - While the GPU is the slower (each frame queued before the one before is
 *   ready), the frame also begins late enough to be handed over just before
 *   the GPU is done with what it has: the time it would wait in the GPU's
 *   queue is spent before it reads its input too.
 * - A frame that, once ready, still had another before it for the screen
 *   waits a refresh more than it had to: twice in a row means a queue built up
 *   (a frame missed its refresh). The next frame then waits one refresh more,
 *   which empties it, and the margin grows. It shrinks back slowly while no
 *   frame misses. A frame queued behind another that was shown at a refresh
 *   before it was ready waited for nothing: a GPU that takes most of a refresh
 *   queues so every frame.
 * - A program about as slow as the screen, and uneven, has frames now and
 *   then that take longer than their turn: held back, each has only the
 *   refresh to be made in, and every one that does not fit leaves the
 *   screen without a new frame at a refresh, where without low latency a
 *   frame queued ahead would have filled it. More than six such over about
 *   four seconds, and frames are not held back for five seconds, twice as
 *   long each time that comes back within a minute, up to half a minute.
 * - Direct3D (wined3d, DXVK) hands a frame over at its present on the
 *   program's thread, and a thread of its own takes it to the screen's queue
 *   a while later. The program's thread waits at its present then, which is
 *   before it reads its input, as Reflex has it (low_latency_queued says how
 *   long frames take from there to the queue, the GPU's turn counts it).
 * - With OpenGL frame generation each of the program's frames goes to the
 *   screen as two, a frame made ahead of it and then itself, a refresh each
 *   (low_latency_stride): the turns are two refreshes apart, and only the
 *   frame made is fed to low_latency_ready, the program's own following it
 *   to the next refresh. It is to be ready just before its refresh; one ready
 *   a refresh earlier waits behind the program's frame before it, which
 *   counts as a queue as any other.
 *
 * Times are in the clock's units, ms of them a millisecond (the system tick
 * on the console, 19200 a millisecond).
 */
#ifndef WINE_NX_LOW_LATENCY_H
#define WINE_NX_LOW_LATENCY_H

#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* Frames that need not wait behind another before the margin shrinks a
 * quarter of a millisecond, about ten seconds at 60 frames a second. */
#define LOW_LATENCY_CLEAN 600u
/* Frames after the turns start before a queue to empty says the margin is too
 * small; before then the turns are still finding their place. */
#define LOW_LATENCY_SETTLED 120u
/* Frames after one that began late within which a queue is that one's. */
#define LOW_LATENCY_LATE 4u
/* Frames queued behind another in a row that are a queue to drain. */
#define LOW_LATENCY_BEHIND 2u
/* Frames after a drain before another may be asked for. */
#define LOW_LATENCY_COOLDOWN 4u
/* Refreshes that showed no new frame while frames were held back, more of
 * them than this over about the last 256 frames (four seconds at 60 frames a
 * second), and frames stop being held back for a while. */
#define LOW_LATENCY_REPEATS 6
/* Frames not held back then, at first (five seconds at 60 frames a second),
 * twice as many each time the turns came back too soon, up to half a
 * minute; after a minute of turns without, at first again. */
#define LOW_LATENCY_RELAX 300u
#define LOW_LATENCY_RELAX_MOST 1800u
#define LOW_LATENCY_RELAX_FORGET 3600u

struct low_latency
{
    int64_t ms;               /* the clock's units in a millisecond */
    /* The screen's refreshes. */
    int64_t vsync;            /* the latest, smoothed; 0 none yet */
    int64_t period;           /* between two; 0 until known */
    unsigned int outliers;    /* refreshes in a row heard of out of step */
    /* The frames' turns. */
    int64_t next;             /* when the next frame may begin; 0 for a new start */
    int64_t correction;       /* how much later the next one begins, from when frames were ready */
    int skip;                 /* the next frame waits a refresh more, to empty a queue */
    /* How frames came out. */
    int64_t error_mean;       /* how early frames were ready, past the margin */
    int64_t jitter;           /* how much that varies */
    int64_t margin_base;      /* what frames missing their refresh taught */
    unsigned int behind_run, cooldown, clean, settle, late_recent;
    /* A program whose frames now and then take longer than their turn (its
     * thread about as slow as the screen, and uneven): held back, each frame
     * has only the refresh to be made in, and every one that does not fit
     * leaves the screen without a new frame, where without low latency a
     * queued one would have filled it. */
    int64_t shown;            /* the refresh that shows the latest frame; 0 none */
    int repeats;              /* refreshes that showed no new frame, 256ths, fading over about 256 frames */
    unsigned int relax;       /* frames still not held back */
    unsigned int relax_next;  /* how many the next time; 0 the first */
    unsigned int turns_run;   /* frames under the turns since they came back */
    /* Counted since the last report. */
    unsigned int frames, slept, late, readies, behind, drains, misses, relaxed, relaxes;
    int64_t slept_total, slack_total;
    /* The GPU, while frames keep it busy one after another. */
    int64_t last_ready;       /* when the latest frame was ready */
    int64_t gpu_frame;        /* its time for a frame then; 0 unknown */
    unsigned int back_to_back;/* frames in a row queued before the one before was ready */
    unsigned int held;        /* counted: frames held back for the GPU */
    /* The program's thread. */
    int64_t began;            /* when the latest frame began */
    int64_t cpu, cpu_jitter;  /* from a frame's beginning to its hand-over, and how much that varies */
    int64_t lag;              /* from a hand-over at Direct3D's present to the frame queued; 0 none */
    unsigned int presents;    /* counted: turns taken at Direct3D's present */
    int stride;               /* refreshes for each of the program's frames: 1, or 2 with a frame made ahead */
};

/* Frames in a row that kept the GPU busy, one queued before the one before
 * was ready, before frames are held back for it. */
#define LOW_LATENCY_GPU_BOUND 3u

static inline void low_latency_init( struct low_latency *ll, int64_t ms )
{
    memset( ll, 0, sizeof(*ll) );
    ll->ms = ms;
    ll->stride = 1;
    ll->margin_base = ms + ms / 2;
}

/* a modulo p, in [0, p). */
static inline int64_t low_latency_mod( int64_t a, int64_t p )
{
    a %= p;
    return a < 0 ? a + p : a;
}

/* a divided by p, rounded down. */
static inline int64_t low_latency_floor( int64_t a, int64_t p )
{
    return a >= 0 ? a / p : -((-a + p - 1) / p);
}

/* a modulo p, in (-p/2, p/2]. */
static inline int64_t low_latency_wrap( int64_t a, int64_t p )
{
    a = low_latency_mod( a, p );
    return a > p / 2 ? a - p : a;
}

static inline int64_t low_latency_clamp( int64_t a, int64_t low, int64_t high )
{
    return a < low ? low : a > high ? high : a;
}

/* How long before a refresh a frame is to be ready: what misses taught and
 * three times how much readiness varies, from half a millisecond to half a
 * refresh. */
static inline int64_t low_latency_margin( const struct low_latency *ll )
{
    int64_t high = ll->period ? ll->period / 2 : 8 * ll->ms;

    return low_latency_clamp( ll->margin_base + 3 * ll->jitter, ll->ms / 2, high );
}

/* Forgets the frames' turns, as when frames stop for a while or the program's
 * setting goes off: the next frame begins at once. */
static inline void low_latency_restart( struct low_latency *ll )
{
    ll->next = 0;
    ll->correction = 0;
    ll->skip = 0;
    ll->behind_run = 0;
    ll->settle = 0;
    ll->late_recent = 0;
    ll->repeats = 0;
    ll->relax = 0;
}

/* Each of the program's frames from here on takes stride refreshes (2 with a
 * frame made ahead of it, 1 otherwise); the turns start again when that
 * changes. */
static inline void low_latency_stride( struct low_latency *ll, int stride )
{
    stride = stride == 2 ? 2 : 1;
    if (stride == ll->stride) return;
    ll->stride = stride;
    ll->shown = 0;
    low_latency_restart( ll );
}

/* The screen refreshed at t, as the thread that waits for its refreshes heard.
 * Their period is measured, and followed as it moves (display sync can change
 * the panel's rate); a refresh that thread slept through is counted over, and
 * one it heard of late is passed over. Three such in a row are another rate:
 * measured again. */
static inline void low_latency_vsync( struct low_latency *ll, int64_t t )
{
    int64_t delta, count, predicted, error;

    if (!ll->vsync || t <= ll->vsync)
    {
        ll->vsync = t;
        return;
    }
    delta = t - ll->vsync;
    if (!ll->period)
    {
        if (delta >= 8 * ll->ms && delta <= 40 * ll->ms) ll->period = delta;
        ll->vsync = t;
        return;
    }
    count = (delta + ll->period / 2) / ll->period;
    if (count > 600)
    {
        /* Not heard of for ten seconds: from here on. */
        ll->vsync = t;
        ll->outliers = 0;
        return;
    }
    predicted = ll->vsync + count * ll->period;
    error = t - predicted;
    if (count < 1 || error > ll->period / 4 || error < -ll->period / 4)
    {
        if (++ll->outliers < 3) return;
        ll->outliers = 0;
        ll->period = 0;
        ll->vsync = t;
        return;
    }
    ll->outliers = 0;
    ll->vsync = predicted + error / 4;
    ll->period += error / (16 * count);
}

/* A frame queued for the screen at queued was ready, its GPU work done, at t;
 * behind when it was queued behind another the screen had yet to show. Returns
 * whether it waited for a refresh behind that one: no refresh came between, to
 * show the other, before it was ready. */
/* The frames the program's thread may have handed over and the GPU not yet
 * finished before it waits: one on the GPU and one after it. Direct3D's count
 * from its present, while DXVK's or wined3d's command stream still records them
 * on a thread of its own, so they get one more unless the GPU is what holds the
 * frames back (frames queued back to back): with two, the program's thread and
 * that stream took turns instead of working side by side (Prince of Persia
 * through DXVK: the game's thread waited here 25 to 50% of the time with the GPU
 * 40% busy, 47 to 53 FPS where it makes 60 without low latency). */
static inline unsigned int low_latency_most_in_flight( const struct low_latency *ll, int present )
{
    return present && ll->back_to_back < LOW_LATENCY_GPU_BOUND ? 3u : 2u;
}

static inline int low_latency_ready( struct low_latency *ll, int64_t queued, int64_t t, int behind )
{
    int64_t period = ll->period, slack, error, deviation, step, limit, at;
    int64_t stride = ll->stride > 1 ? ll->stride : 1;

    if (!period || !ll->vsync) return 0;
    ll->readies++;
    /* Queued while the GPU was still on the one before: the GPU went from
     * one to the other, and the time between them is its time for a frame. */
    if (ll->last_ready && queued <= ll->last_ready && t > ll->last_ready && t - ll->last_ready < 8 * period)
    {
        int64_t sample = t - ll->last_ready;

        ll->gpu_frame = ll->gpu_frame ? ll->gpu_frame + (sample - ll->gpu_frame) / 8 : sample;
        if (ll->back_to_back < 1000) ll->back_to_back++;
    }
    else ll->back_to_back = 0;
    /* The refresh that shows this frame: the next after it was ready, or the
     * one after the frame before it, which it waits behind. Before it, the
     * screen showed no new frame at refreshes since that one's, counted while
     * frames are held back to their turns, once they found their place; not
     * for the GPU, nor across a pause (a load, which no queue would fill).
     * One far behind that (the screen's refreshes measured again, frames
     * faster than them at another swap interval) starts from this frame. */
    at = ll->vsync + (low_latency_floor( t - ll->vsync, period ) + 1) * period;
    if (ll->shown && at <= ll->shown + (stride - 1) * period + period / 2 && at > ll->shown - 4 * period)
        at = ll->shown + stride * period;
    if (ll->shown && at > ll->shown && at - ll->shown <= (3 + stride) * period && !ll->relax &&
        ll->settle >= LOW_LATENCY_SETTLED && ll->back_to_back < LOW_LATENCY_GPU_BOUND)
    {
        int64_t refreshes = (at - ll->shown + period / 2) / period;

        ll->repeats -= ll->repeats / 256;
        if (refreshes > stride) ll->repeats += (int)(refreshes - stride) * 256;
        if (ll->repeats > LOW_LATENCY_REPEATS * 256)
        {
            /* Not held back for a while: the program runs ahead, as without
             * low latency, and frames queue to fill such refreshes. */
            unsigned int frames = ll->relax_next && ll->turns_run < LOW_LATENCY_RELAX_FORGET ? ll->relax_next
                                                                                             : LOW_LATENCY_RELAX;

            ll->relax = frames;
            ll->relax_next = frames * 2 < LOW_LATENCY_RELAX_MOST ? frames * 2 : LOW_LATENCY_RELAX_MOST;
            ll->repeats = 0;
            ll->turns_run = 0;
            ll->relaxes++;
        }
    }
    ll->shown = at;
    if (t > ll->last_ready) ll->last_ready = t;
    if (behind && queued < t &&
        low_latency_mod( queued - ll->vsync, period ) + (t - queued) >= period) behind = 0;
    if (ll->relax)
    {
        /* Not held back: frames queue as without low latency, which says
         * nothing of the turns or their margin. */
        if (behind) ll->behind++;
        return behind;
    }
    /* Until the refresh after it. */
    slack = period - low_latency_mod( t - ll->vsync, period );
    ll->slack_total += slack;
    /* Ready earlier than the margin asks begins later, and the other way:
     * one just past a refresh was late, not early by nearly a refresh. */
    error = low_latency_wrap( slack - low_latency_margin( ll ), period );
    ll->error_mean += (error - ll->error_mean) / 16;
    deviation = error - ll->error_mean;
    if (deviation < 0) deviation = -deviation;
    ll->jitter += (deviation - ll->jitter) / 16;
    step = error * 3 / 10;
    limit = 3 * ll->ms;
    ll->correction = low_latency_clamp( ll->correction + step, -limit, limit );

    if (behind)
    {
        ll->behind++;
        ll->behind_run++;
        ll->clean = 0;
    }
    else ll->behind_run = 0;
    if (ll->settle < LOW_LATENCY_SETTLED) ll->settle++;
    if (ll->cooldown) ll->cooldown--;
    else if (ll->behind_run >= LOW_LATENCY_BEHIND)
    {
        ll->skip = 1;
        ll->cooldown = LOW_LATENCY_COOLDOWN;
        ll->behind_run = 0;
        ll->drains++;
        if (ll->settle >= LOW_LATENCY_SETTLED && !ll->late_recent)
        {
            /* A frame that began in its turn missed its refresh: more
             * margin. One that began late (a frame that took longer) is not
             * the margin's doing. */
            ll->misses++;
            ll->margin_base = low_latency_clamp( ll->margin_base + ll->ms / 2, ll->ms, 6 * ll->ms );
        }
    }
    if (!behind && ++ll->clean >= LOW_LATENCY_CLEAN)
    {
        ll->clean = 0;
        ll->margin_base = low_latency_clamp( ll->margin_base - ll->ms / 4, ll->ms, 6 * ll->ms );
    }
    return behind;
}

/* A frame Direct3D handed over at its present, at handed, was queued for the
 * screen at queued: the time between, Direct3D's own threads at it, comes
 * before the GPU has it. One that took longer than four refreshes was not
 * that frame's. */
static inline void low_latency_queued( struct low_latency *ll, int64_t handed, int64_t queued )
{
    int64_t sample = queued - handed;

    if (!ll->period || sample < 0 || sample >= 4 * ll->period) return;
    ll->lag = ll->lag ? ll->lag + (sample - ll->lag) / 8 : sample;
}

/* The program's thread handed a frame over at handed and, past any wait for
 * the GPU, may go on at now, when the GPU has in_flight frames queued for the
 * screen still to do. Returns when the frame after it may begin, now when at
 * once:
 * - its turn, a refresh after the one before it (two with a frame made
 *   ahead of each, low_latency_stride), moved by the correction;
 * - while the GPU is slower than the program (frames keep it busy one after
 *   another), late enough too that the frame is queued just before the GPU
 *   is done with those (handed over the lag before), as it would otherwise
 *   wait for it in a queue. in_flight then counts frames handed over and not
 *   yet queued too, where there are such (Direct3D). */
static inline int64_t low_latency_begin( struct low_latency *ll, int64_t handed, int64_t now,
                                         unsigned int in_flight )
{
    int64_t period = ll->period, target, result, turn;
    int late = 0;

    if (!period) return now;
    turn = (ll->stride > 1 ? ll->stride : 1) * period;
    ll->frames++;
    if (ll->began && handed > ll->began && handed - ll->began < 4 * period)
    {
        int64_t cpu = handed - ll->began, deviation;

        if (!ll->cpu) ll->cpu = cpu;
        deviation = cpu - ll->cpu;
        if (deviation < 0) deviation = -deviation;
        ll->cpu += (cpu - ll->cpu) / 8;
        ll->cpu_jitter += (deviation - ll->cpu_jitter) / 8;
    }
    if (ll->relax)
    {
        /* Too many refreshes showed no new frame: not held back for a while,
         * as without low latency, and then the turns start again from the
         * next. */
        ll->relaxed++;
        if (--ll->relax)
        {
            ll->began = now;
            return now;
        }
        low_latency_restart( ll );
    }
    if (!ll->next || now - ll->next > 250 * ll->ms)
    {
        /* The first frame, or one after a pause: begins at once, and the
         * turns follow from it. */
        low_latency_restart( ll );
        ll->next = now + turn;
        ll->began = now;
        return now;
    }
    if (ll->late_recent) ll->late_recent--;
    target = ll->next + ll->correction;
    ll->correction = 0;
    if (ll->skip)
    {
        target += period;
        ll->skip = 0;
    }
    if (now >= target)
    {
        /* Late: at once, and the turns keep their place in the refresh. */
        target += (now - target) / turn * turn;
        ll->next = target + turn;
        late = 1;
        ll->late_recent = LOW_LATENCY_LATE;
        result = now;
    }
    else
    {
        if (target - now > 2 * turn) target = now + turn;
        ll->next = target + turn;
        result = target;
    }
    if (ll->back_to_back >= LOW_LATENCY_GPU_BOUND && ll->gpu_frame && in_flight)
    {
        int64_t done = ll->last_ready + (int64_t)in_flight * ll->gpu_frame;
        int64_t gpu_target = done - ll->cpu - ll->lag - (ll->ms + 2 * ll->cpu_jitter);

        if (gpu_target > now + 2 * turn) gpu_target = now + 2 * turn;
        if (gpu_target > result)
        {
            result = gpu_target;
            ll->held++;
        }
    }
    if (late && result == now) ll->late++;
    if (ll->turns_run < LOW_LATENCY_RELAX_FORGET) ll->turns_run++;
    if (result > now)
    {
        ll->slept++;
        ll->slept_total += result - now;
    }
    ll->began = result;
    return result;
}

/* The line for the frames since the last one, which it starts counting
 * again; 0 when there were none. It ends with how many turns Direct3D took
 * at its present, where it did. queued: frames queued to the screen in that
 * time, of them behind queued behind another, whether or not low latency is
 * on. on: whether it is; then what counts is the frames that waited behind
 * another for a refresh (low_latency_ready). */
static inline int low_latency_report( struct low_latency *ll, int on, unsigned int queued, unsigned int behind,
                                      char *line, size_t size )
{
    double ms = (double)ll->ms;
    int length;

    if (!queued && !ll->frames) return 0;
    if (!on || !ll->frames)
        length = snprintf( line, size, "[LATENCY] low latency off: %u frames queued for the screen, %u (%u%%) "
                           "behind another, a refresh later each", queued, behind,
                           queued ? behind * 100 / queued : 0 );
    else
        length = snprintf( line, size, "[LATENCY] low latency on: %u frames, %u waited %.1f ms on average for "
                           "their turn, %u late, %u held for the GPU (%.1f ms a frame); ready %.1f ms before the "
                           "refresh (margin %.1f ms, jitter %.1f ms); %u of %u queued waited behind another, "
                           "%u queues emptied (%u frames missed); refresh %.2f ms", ll->frames, ll->slept,
                           ll->slept ? (double)ll->slept_total / ll->slept / ms : 0.0, ll->late, ll->held,
                           ll->back_to_back >= LOW_LATENCY_GPU_BOUND ? (double)ll->gpu_frame / ms : 0.0,
                           ll->readies ? (double)ll->slack_total / ll->readies / ms : 0.0,
                           (double)low_latency_margin( ll ) / ms, (double)ll->jitter / ms,
                           ll->behind, queued, ll->drains, ll->misses, (double)ll->period / ms );
    if (on && ll->frames && ll->relaxed && length > 0 && (size_t)length < size)
    {
        /* Frames that went as without low latency, as too many refreshes
         * showed no new frame; how many times that began since the last. */
        int more = ll->relaxes ? snprintf( line + length, size - length, "; %u not held back, too many refreshes "
                                           "showed no new frame (%u time%s)", ll->relaxed, ll->relaxes,
                                           ll->relaxes == 1 ? "" : "s" )
                               : snprintf( line + length, size - length, "; %u not held back, too many refreshes "
                                           "showed no new frame", ll->relaxed );

        if (more > 0) length += more;
    }
    if (on && ll->frames && ll->stride == 2 && length > 0 && (size_t)length < size)
    {
        /* OpenGL frame generation: a frame made ahead of each, the turns two
         * refreshes apart. */
        int more = snprintf( line + length, size - length, "; two refreshes a frame, a frame made ahead of each" );

        if (more > 0) length += more;
    }
    if (on && ll->frames && ll->presents && length > 0 && (size_t)length < size)
    {
        /* Direct3D took the turns at its present on the program's thread. */
        int more = snprintf( line + length, size - length, "; %u at Direct3D's present, queued %.1f ms after it",
                             ll->presents, (double)ll->lag / ms );

        if (more > 0) length += more;
    }
    ll->presents = 0;
    ll->frames = ll->slept = ll->late = ll->readies = ll->behind = ll->drains = ll->misses = ll->held = 0;
    ll->relaxed = ll->relaxes = 0;
    ll->slept_total = ll->slack_total = 0;
    return length > 0;
}

#endif /* WINE_NX_LOW_LATENCY_H */
