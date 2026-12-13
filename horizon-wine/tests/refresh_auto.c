/* Automatic refresh rate (source/refresh_auto.h) against a game and a panel in
 * memory: a game at a steady rate under the screen's, one that dips and comes
 * back, one whose GPU is slower than its own time for a frame says, one whose
 * time is not measured (DXVK), one at 30 frames a second, a load, one that
 * wavers about a step, and the panel's lowest rate on an OLED and the others.
 * What counts: how often the rate changes (an OLED is a little darker at a
 * lower rate, so each change is seen), how long frames stayed on the screen
 * twice (the game under the panel's rate), and how long the panel ran lower
 * than the game could have been shown at.
 *
 *   cc -std=gnu11 -Wall -Wextra -Werror -O1 -g -fsanitize=address,undefined \
 *      -I source tests/refresh_auto.c -o /tmp/refresh_auto
 */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "refresh_auto.h"

#define TICK 100                 /* ms, as the bridge looks */
#define WINDOW 10                /* ticks the frame rate is counted over */
#define PANEL_LAG 2              /* ticks SaltyNX takes to set the panel */

/* What the game could do at t (ms): its own frames a second (what its own time
 * for a frame allows) and its GPU's; and whether its own time is measured. */
typedef void (*game_fn)( int64_t t, float *own, float *gpu );

struct outcome
{
    unsigned int changes, undone;
    double judder_s;   /* the game under the panel's rate: frames twice on the screen */
    double lower_s;    /* the panel under the best step the game keeps up with */
    int final_rate;
};

static unsigned int seed;
static float noise( float range )
{
    seed = seed * 1103515245u + 12345u;
    return range * ((float)((seed >> 8) % 2001) / 1000.0f - 1.0f);
}

static void run( game_fn game, int measured, int low, int64_t length_ms, struct outcome *out, int verbose )
{
    struct refresh_auto ra;
    float shown[WINDOW] = {0};
    int panel = 60, pending = 0, pending_ticks = 0, filled = 0, slot = 0;
    int64_t t;

    memset( out, 0, sizeof(*out) );
    seed = 7;
    refresh_auto_init( &ra, low );
    for (t = 0; t < length_ms; t += TICK)
    {
        float own, gpu, can, now_fps, fps = 0;
        int best, i;

        game( t, &own, &gpu );
        can = own < gpu ? own : gpu;
        /* With VSync at the panel's rate the game shows at most that. */
        now_fps = can < (float)panel ? can : (float)panel;
        shown[slot] = now_fps;
        slot = (slot + 1) % WINDOW;
        if (filled < WINDOW) filled++;
        for (i = 0; i < filled; i++) fps += shown[i];
        fps /= (float)filled;
        /* Frames shown for a whole number of refreshes each are even (30 at 60 Hz). */
        if (can >= REFRESH_AUTO_SLOW_FPS)
        {
            int even = 0, k;

            for (k = 1; k <= 3; k++)
                if ((float)panel - (float)k * now_fps <= REFRESH_AUTO_TOLERANCE &&
                    (float)k * now_fps - (float)panel <= REFRESH_AUTO_TOLERANCE) even = 1;
            if (!even) out->judder_s += TICK / 1000.0;
        }
        best = can >= (float)low ? refresh_auto_step( low, (int)can ) : panel;
        if (can >= REFRESH_AUTO_SLOW_FPS && panel < best) out->lower_s += TICK / 1000.0;

        if (refresh_auto_tick( &ra, t, fps + noise( 0.3f ), panel,
                               measured && own > 0 ? (unsigned int)(1000000.0f / own) : 0 ))
        {
            if (verbose) printf( "    %6.1f s: %d Hz, %s\n", t / 1000.0, ra.rate, ra.why );
            pending = ra.rate;
            pending_ticks = PANEL_LAG;
        }
        if (pending && !--pending_ticks)
        {
            panel = pending;
            pending = 0;
        }
    }
    out->changes = ra.changes;
    out->undone = ra.undone;
    out->final_rate = panel;
}

static void show( const char *name, const struct outcome *o )
{
    printf( "  %-44s %2u changes (%u undone), judder %5.1f s, lower than it could %5.1f s, ends at %d Hz\n", name,
            o->changes, o->undone, o->judder_s, o->lower_s, o->final_rate );
}

static void steady_52( int64_t t, float *own, float *gpu ) { (void)t; *own = 52; *gpu = 200; }
static void steady_80( int64_t t, float *own, float *gpu ) { (void)t; *own = 80; *gpu = 200; }
static void steady_57( int64_t t, float *own, float *gpu ) { (void)t; *own = 57; *gpu = 200; }
static void steady_30( int64_t t, float *own, float *gpu ) { (void)t; *own = 30; *gpu = 200; }
static void steady_40( int64_t t, float *own, float *gpu ) { (void)t; *own = 40; *gpu = 200; }
static void steady_47( int64_t t, float *own, float *gpu ) { (void)t; *own = 47; *gpu = 200; }

/* 70 a second of its own, 47 for half a minute from 20 s, then 70 again. */
static void dip( int64_t t, float *own, float *gpu )
{
    *own = t >= 20000 && t < 50000 ? 47 : 70;
    *gpu = 200;
}

/* Its own time says 75 a second; its GPU does 52. */
static void gpu_bound( int64_t t, float *own, float *gpu ) { (void)t; *own = 75; *gpu = 52; }

/* A load: 5 frames a second for 8 s, then 70. */
static void load( int64_t t, float *own, float *gpu )
{
    *own = t < 8000 ? 5 : 70;
    *gpu = 200;
}

/* Wavering about 55: 51 to 59, changing every few seconds. */
static void waver( int64_t t, float *own, float *gpu )
{
    static const float rates[] = { 56, 52, 58, 53, 59, 51, 57, 54 };

    *own = rates[(t / 3700) % 8];
    *gpu = 200;
}

static void test_fit(void)
{
    assert( refresh_auto_step( 45, 52 ) == 50 && refresh_auto_step( 45, 41 ) == 45 && refresh_auto_step( 40, 41 ) == 40 );
    assert( refresh_auto_step( 45, 75 ) == 60 );
    assert( refresh_auto_fit( 45, 52.0f ) == 50 );
    assert( refresh_auto_fit( 45, 49.6f ) == 50 && refresh_auto_fit( 45, 49.4f ) == 45 );
    assert( refresh_auto_fit( 45, 47.0f ) == 45 && refresh_auto_fit( 45, 44.6f ) == 45 );
    assert( refresh_auto_fit( 45, 57.0f ) == 55 && refresh_auto_fit( 45, 59.0f ) == 55 && refresh_auto_fit( 45, 70.0f ) == 60 );
    /* Under the lowest: twice or three times it, else the lowest. */
    assert( refresh_auto_fit( 45, 30.0f ) == 60 && refresh_auto_fit( 45, 29.5f ) == 60 );
    assert( refresh_auto_fit( 45, 25.0f ) == 50 && refresh_auto_fit( 45, 20.0f ) == 60 );
    assert( refresh_auto_fit( 45, 40.0f ) == 45 && refresh_auto_fit( 40, 40.0f ) == 40 && refresh_auto_fit( 40, 37.0f ) == 40 );
    assert( refresh_auto_fit( 45, 35.0f ) == 45 );
    /* Room: 92% of the higher rate's frame. */
    assert( refresh_auto_room( 15000, 60 ) && !refresh_auto_room( 15500, 60 ) && !refresh_auto_room( 0, 60 ) );
    assert( refresh_auto_room( 18000, 50 ) && !refresh_auto_room( 18500, 50 ) );
}

static void test_ticks(void)
{
    struct refresh_auto ra;
    int64_t t = 0;

    /* The first look takes the panel's rate; a game at it changes nothing. */
    refresh_auto_init( &ra, 45 );
    assert( !refresh_auto_tick( &ra, t, 60.0f, 60, 9000 ) && ra.rate == 60 );
    /* Under it for less than a second: nothing; then the highest step it keeps up with. */
    for (t = 100; t < 1000; t += 100) assert( !refresh_auto_tick( &ra, t, 52.0f, 60, 9000 ) );
    assert( !refresh_auto_tick( &ra, 1000, 52.0f, 60, 9000 ) );
    assert( refresh_auto_tick( &ra, 1100, 52.0f, 60, 9000 ) && ra.rate == 50 && strstr( ra.why, "52.0 FPS" ) );
    /* Settling: nothing looked at for 1.5 s, even a game far under. */
    assert( !refresh_auto_tick( &ra, 2500, 20.0f, 50, 9000 ) && ra.rate == 50 );
    /* At 50 Hz with room for 60 (9 ms of its own): none within ten seconds of the step down. */
    for (t = 2600; t < 1100 + REFRESH_AUTO_DWELL_MS; t += 100) assert( !refresh_auto_tick( &ra, t, 50.0f, 50, 9000 ) );
    /* Then two seconds of room, and straight to 60. */
    for (; t < 1100 + REFRESH_AUTO_DWELL_MS + REFRESH_AUTO_UP_MS; t += 100)
        assert( !refresh_auto_tick( &ra, t, 50.0f, 50, 9000 ) );
    assert( refresh_auto_tick( &ra, t, 50.0f, 50, 9000 ) && ra.rate == 60 && ra.raised_from == 50 );
    assert( strstr( ra.why, "room for 60 Hz" ) );

    /* A load decides nothing. */
    refresh_auto_init( &ra, 45 );
    for (t = 0; t < 10000; t += 100) assert( !refresh_auto_tick( &ra, t, 4.0f, 60, 0 ) );
    assert( ra.rate == 60 && !ra.changes );

    /* No time of its own: a step tried after five seconds at the rate; undone,
     * then that rate not tried for 30 s, then 60, one step at a time. */
    refresh_auto_init( &ra, 45 );
    ra.rate = 50;
    for (t = 0; t < REFRESH_AUTO_PROBE_MS; t += 100) assert( !refresh_auto_tick( &ra, t, 50.0f, 50, 0 ) );
    assert( refresh_auto_tick( &ra, t, 50.0f, 50, 0 ) && ra.rate == 55 && strstr( ra.why, "trying 55 Hz" ) );
    for (t += REFRESH_AUTO_SETTLE_MS; !refresh_auto_tick( &ra, t, 52.0f, 55, 0 ); t += 100) assert( t < 10000 );
    assert( ra.rate == 50 && ra.undone == 1 && ra.stepwise && ra.ceiling == 55 && !ra.ceiling_work );
    assert( ra.ceiling_until == t + REFRESH_AUTO_BACKOFF_MS && ra.hold == t + REFRESH_AUTO_DWELL_MS );
    assert( ra.backoff == 2 * REFRESH_AUTO_BACKOFF_MS && strstr( ra.why, "did not keep up with 55 Hz" ) );
    {
        int64_t undone = t;

        /* At 50 Hz: nothing tried until 55 may be again. */
        for (t += 100; t < undone + REFRESH_AUTO_BACKOFF_MS; t += 100) assert( !refresh_auto_tick( &ra, t, 50.0f, 50, 0 ) );
        for (; !refresh_auto_tick( &ra, t, 50.0f, 50, 0 ); t += 100) assert( t < undone + REFRESH_AUTO_BACKOFF_MS + 6000 );
        assert( ra.rate == 55 );
    }

    /* Measured: a rate undone is not tried for five minutes, but sooner when the
     * game's own time is a tenth shorter than it was. */
    refresh_auto_init( &ra, 45 );
    ra.rate = 50;
    for (t = 0; !refresh_auto_tick( &ra, t, 50.0f, 50, 13000 ); t += 100) assert( t < 3000 );
    assert( ra.rate == 60 && ra.raised_work == 13000 );
    for (t += REFRESH_AUTO_SETTLE_MS; !refresh_auto_tick( &ra, t, 52.0f, 60, 13000 ); t += 100) assert( t < 10000 );
    assert( ra.rate == 50 && ra.ceiling == 60 && ra.ceiling_work == 13000 && strstr( ra.why, "gets lighter" ) );
    {
        int64_t undone = t;

        /* After the dwell, 55 (under the ceiling), one step. */
        for (t += 100; !refresh_auto_tick( &ra, t, 50.0f, 50, 13000 ); t += 100) assert( t < undone + 13000 );
        assert( ra.rate == 55 );
        for (t += REFRESH_AUTO_SETTLE_MS; !refresh_auto_tick( &ra, t, 52.0f, 55, 13000 ); t += 100) assert( t < undone + 20000 );
        assert( ra.rate == 50 && ra.ceiling == 55 && ra.ceiling_until == t + REFRESH_AUTO_BACKOFF_MOST_MS );
        /* Not lighter: nothing for five minutes. */
        undone = t;
        for (t += 100; t < undone + 60000; t += 100) assert( !refresh_auto_tick( &ra, t, 50.0f, 50, 12500 ) );
        /* A tenth lighter: 55 again. */
        for (; !refresh_auto_tick( &ra, t, 50.0f, 50, 11500 ); t += 100) assert( t < undone + 64000 );
        assert( ra.rate == 55 );
    }
    /* A step up that holds for 20 s forgets it. */
    refresh_auto_init( &ra, 45 );
    ra.rate = 55;
    ra.raised_from = 50;
    ra.changed_ever = 1;
    ra.changed = 1000;
    ra.backoff = 4 * REFRESH_AUTO_BACKOFF_MS;
    ra.stepwise = 1;
    assert( !refresh_auto_tick( &ra, 1000 + REFRESH_AUTO_FAILED_MS, 55.0f, 55, 0 ) );
    assert( !ra.raised_from && ra.backoff == REFRESH_AUTO_BACKOFF_MS && !ra.stepwise );

    /* At 45 a game under it stays there. */
    refresh_auto_init( &ra, 45 );
    ra.rate = 45;
    for (t = 0; t < 5000; t += 100) assert( !refresh_auto_tick( &ra, t, 38.0f, 45, 0 ) );
    /* The panel not following (SaltyNX refused): what it runs at is taken. */
    refresh_auto_init( &ra, 45 );
    ra.rate = 50;
    ra.changed_ever = 1;
    ra.changed = 1;
    assert( !refresh_auto_tick( &ra, 5000, 60.0f, 60, 0 ) && ra.rate == 60 );
}

int main( void )
{
    struct outcome o;

    test_fit();
    test_ticks();
    puts( "refresh_auto: ten minutes of each, an OLED (45 to 60 Hz) unless said:" );

    run( steady_80, 1, 45, 600000, &o, 0 );
    show( "faster than the screen", &o );
    assert( o.changes == 0 && o.final_rate == 60 && o.judder_s == 0 );

    run( steady_52, 1, 45, 600000, &o, 1 );
    show( "52 a second, measured", &o );
    assert( o.changes == 1 && o.final_rate == 50 && o.judder_s < 3 && o.lower_s == 0 );

    run( steady_52, 0, 45, 600000, &o, 0 );
    show( "52 a second, not measured (DXVK)", &o );
    /* A step tried now and then, less often each time. */
    assert( o.final_rate == 50 && o.undone >= 3 && o.changes <= 2 * o.undone + 1 && o.changes <= 13 );
    assert( o.judder_s < 25 && o.lower_s == 0 );

    run( steady_57, 1, 45, 600000, &o, 0 );
    show( "57 a second, measured", &o );
    assert( o.changes == 1 && o.final_rate == 55 && o.lower_s == 0 );

    run( steady_47, 1, 45, 600000, &o, 0 );
    show( "47 a second", &o );
    assert( o.changes == 1 && o.final_rate == 45 );

    run( steady_47, 1, 40, 600000, &o, 0 );
    show( "47 a second, LCD (40 to 60 Hz)", &o );
    assert( o.changes == 1 && o.final_rate == 45 );

    run( steady_40, 1, 45, 600000, &o, 0 );
    show( "40 a second, OLED", &o );
    assert( o.changes == 1 && o.final_rate == 45 );

    run( steady_40, 1, 40, 600000, &o, 0 );
    show( "40 a second, LCD", &o );
    assert( o.changes == 1 && o.final_rate == 40 && o.judder_s < 3 );

    run( steady_30, 1, 45, 600000, &o, 0 );
    show( "30 a second: 60 Hz, two refreshes each", &o );
    assert( o.changes == 0 && o.final_rate == 60 );

    run( dip, 1, 45, 120000, &o, 1 );
    show( "70, 47 for half a minute, 70 (two minutes)", &o );
    assert( o.changes == 2 && o.final_rate == 60 && o.judder_s < 3 && o.lower_s < 13 );

    run( gpu_bound, 1, 45, 600000, &o, 0 );
    show( "GPU at 52, its own time says 75", &o );
    assert( o.final_rate == 50 && o.changes <= 2 * o.undone + 1 && o.changes <= 13 && o.judder_s < 25 );

    run( load, 1, 45, 60000, &o, 0 );
    show( "a load of 8 s at 5 a second, then 70 (a minute)", &o );
    assert( o.changes == 0 && o.final_rate == 60 );

    run( waver, 1, 45, 600000, &o, 0 );
    show( "wavering 51 to 59 every 3.7 s", &o );
    assert( o.changes <= 60 );

    puts( "refresh_auto: ok" );
    return 0;
}
