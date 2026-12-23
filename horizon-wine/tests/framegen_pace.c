/* What each refresh shows while frames are generated (source/framegen_pace.h),
 * for games in memory on a 60 Hz panel: one that makes its frames unevenly and
 * now and then late, one held to 30 a second, slow ones, some not much slower
 * than the screen, one that speeds up and slows down, one that stops for a
 * tenth of a second now and then, and one that comes near the screen's rate.
 *
 *   cc -std=gnu11 -Wall -Wextra -Werror -O1 -g -fsanitize=address,undefined \
 *      -I source tests/framegen_pace.c -o /tmp/framegen_pace -lm
 */
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#include "framegen_pace.h"

#define PERIOD (1000.0 / 59.94)
#define SECONDS 60
#define FRAMES 8000
#define LEAD 7.0        /* what is to be shown is chosen this long before a refresh */

static unsigned int seed;

/* 0 to 1, the same each run. */
static double rnd(void)
{
    seed = seed * 1103515245u + 12345u;
    return ((seed >> 8) & 0xffff) / 65535.0;
}

/* About -1 to 1, mostly near 0. */
static double noise(void)
{
    return (rnd() + rnd() + rnd() + rnd() - 2.0) * 0.86;
}

enum game { UNEVEN, THIRTY, SLOW, ALTERNATING, FAST, FASTER, CHANGING, HITCHING, GAMES };
static const char *names[GAMES] = {"uneven", "30 a second", "slow", "alternating", "45 a second", "50 a second", "changing",
                                   "hitching"};

static double frame_time( enum game game, unsigned int i )
{
    switch (game)
    {
    case UNEVEN: return 27.5 + 2.2 * noise() + 3.0 * sin( i / 160.0 ) + (rnd() < 0.012 ? 14.0 + 20.0 * rnd() : 0.0);
    case THIRTY: return 2.0 * PERIOD;
    case SLOW: return 45.0 + 5.0 * noise();
    case ALTERNATING: return i % 2 ? 24.0 : 34.0;
    case FAST: return 22.0 + 2.0 * noise();
    case FASTER: return 20.0 + 2.0 * noise();
    case CHANGING: return 36.0 + 14.0 * sin( i / 60.0 ) + 1.5 * noise();
    default: return 28.0 + 1.5 * noise() + (i % 100 == 99 ? 120.0 : 0.0);
    }
}

/* What a run came to. The steps are what the picture moves on by from one
 * refresh to the next, in refreshes: 1 where it moves evenly. */
struct run
{
    double uneven;      /* root mean square of the steps' distance from 1 */
    double held;        /* part of the refreshes that showed the same moment again */
    double behind;      /* how old the shown moment is, ms on average, without the game's own time to make a frame */
    double real;        /* part of the refreshes that showed a frame of the game's */
};

/* made: with frames made; without them each refresh shows the newest frame. */
static struct run play( enum game game, int made )
{
    static double began[FRAMES], handed[FRAMES], ready[FRAMES], moment[FRAMES];
    struct framegen_pace pace;
    struct run run = {0};
    double vsync, last = 0.0;
    unsigned int i, known = 0, usable = 0, shown = 0, steps = 0;

    seed = 1 + game;
    framegen_pace_restart( &pace );
    began[0] = 0.0;
    for (i = 0; i < FRAMES; i++)
    {
        if (i) began[i] = began[i - 1] + frame_time( game, i );
        handed[i] = began[i] + 40.0 + 3.0 * rnd() + (game == UNEVEN ? 2.0 * rnd() : 0.0);
        ready[i] = handed[i] + 7.0 + 4.0 * rnd();
        if (i && handed[i] < handed[i - 1]) handed[i] = handed[i - 1];
        if (i && ready[i] < ready[i - 1]) ready[i] = ready[i - 1];
    }
    for (vsync = 300.0; vsync < SECONDS * 1000.0; vsync += PERIOD)
    {
        double now = vsync - LEAD, showed, clock, t = 0.0, step;
        unsigned int first;

        for (; known < FRAMES && handed[known] <= now; known++)
        {
            moment[known] = framegen_pace_frame( &pace, handed[known] );
            assert( !known || moment[known] > moment[known - 1] );
            steps = framegen_pace_steps( &pace, PERIOD, 0 );
        }
        while (usable + 1 < known && ready[usable + 1] <= now) usable++;
        assert( known < FRAMES );
        if (made)
        {
            clock = framegen_pace_refresh( &pace, vsync, PERIOD, moment[usable] );
            assert( clock <= moment[usable] );
            first = usable > 5 ? usable - 5 : 0;
            i = first + framegen_pace_pick( moment + first, usable - first + 1, clock, steps, &t );
            assert( i <= usable && t >= 0.0 && t < 1.0 && (i < usable || t == 0.0) );
            showed = t ? began[i] + t * (began[i + 1] - began[i]) : began[i];
        }
        else showed = began[usable];
        if (vsync > 2000.0)
        {
            step = (showed - last) / PERIOD;
            assert( step > -0.2 );      /* never back in time, but by a frame's worth of noise */
            run.uneven += (step - 1.0) * (step - 1.0);
            run.held += step < 0.1;
            run.behind += vsync - showed - 40.0;
            run.real += t == 0.0;
            shown++;
        }
        last = showed;
    }
    run.uneven = sqrt( run.uneven / shown );
    run.held /= shown;
    run.behind /= shown;
    run.real /= shown;
    return run;
}

static void games(void)
{
    /* the most each may be: unevenness, part held, time behind over showing the newest frame */
    static const double most[GAMES][3] = {{0.13, 0.01, 22.0}, {0.05, 0.002, 15.0}, {0.11, 0.002, 32.0}, {0.13, 0.002, 22.0},
                                          {0.09, 0.002, 18.0}, {0.09, 0.002, 18.0}, {0.08, 0.002, 28.0}, {0.55, 0.05, 25.0}};
    unsigned int i;

    for (i = 0; i < GAMES; i++)
    {
        struct run without = play( i, 0 ), with = play( i, 1 );

        printf( "%-12s steps uneven by %.3f (%.3f without), held %.1f%% (%.1f%%), %.0f ms behind (%.0f), %.0f%% real\n", names[i],
                with.uneven, without.uneven, with.held * 100, without.held * 100, with.behind, without.behind, with.real * 100 );
        assert( with.uneven < most[i][0] && with.held < most[i][1] && with.behind - without.behind < most[i][2] );
        assert( with.uneven < without.uneven / (i == HITCHING ? 1.5 : 5.0) );
        /* 30 a second on 60 Hz: every other refresh is the game's own frame. */
        if (i == THIRTY) assert( with.real > 0.45 && with.real < 0.55 );
    }
}

/* A stop of a load's length begins anew; one of a few refreshes jumps on, and
 * the delay is what it was before. */
static void stops(void)
{
    struct framegen_pace pace;
    double at = 1000.0, vsync = 1010.0, usual, clock = 0.0, stamp = 0.0;
    unsigned int i, k;

    framegen_pace_restart( &pace );
    for (i = 0; i < 200; i++)
    {
        stamp = framegen_pace_frame( &pace, at );
        for (; vsync < at + 28.0; vsync += PERIOD) clock = framegen_pace_refresh( &pace, vsync, PERIOD, stamp );
        at += 28.0;
    }
    usual = vsync - clock;
    assert( usual > 28.0 && usual < 65.0 );
    /* 180 ms without a frame: the picture stands, at the last one. */
    for (at += 180.0; vsync < at; vsync += PERIOD)
    {
        clock = framegen_pace_refresh( &pace, vsync, PERIOD, stamp );
        assert( clock <= stamp );
    }
    assert( clock == stamp );
    for (i = 0; i < 6; i++)
    {
        stamp = framegen_pace_frame( &pace, at );
        for (; vsync < at + 28.0; vsync += PERIOD) clock = framegen_pace_refresh( &pace, vsync, PERIOD, stamp );
        at += 28.0;
    }
    assert( vsync - clock < usual + 20.0 );
    /* A load: a second without a frame. */
    at += 1000.0;
    vsync = at + 5.0;
    stamp = framegen_pace_frame( &pace, at );
    assert( stamp == at && pace.frames == 1 && !pace.interval );
    clock = framegen_pace_refresh( &pace, vsync, PERIOD, stamp );
    assert( clock <= stamp && clock > stamp - 50.0 );
    /* Frames all at once, as after a stall of the queue: in order still. */
    for (k = 0; k < 10; k++)
    {
        double next = framegen_pace_frame( &pace, at + 1.0 + k * 0.01 );

        assert( next > stamp );
        stamp = next;
    }
}

/* Made for a game slower than the screen, not for one near its rate; and not
 * on and off for one in between. */
static void making(void)
{
    struct framegen_pace pace;
    double at = 0.0;
    unsigned int i, changes = 0;
    int was;

    framegen_pace_restart( &pace );
    for (i = 0; i < 200; i++) framegen_pace_frame( &pace, at += 28.0 );
    assert( framegen_pace_making( &pace, PERIOD ) );
    for (i = 0; i < 200; i++) framegen_pace_frame( &pace, at += PERIOD );
    assert( !framegen_pace_making( &pace, PERIOD ) );
    for (i = 0; i < 200; i++) framegen_pace_frame( &pace, at += 20.0 + 1.5 * noise() );
    assert( framegen_pace_making( &pace, PERIOD ) );
    for (i = 0; i < 200; i++) framegen_pace_frame( &pace, at += PERIOD + 0.3 * noise() );
    assert( !framegen_pace_making( &pace, PERIOD ) );
    was = 0;
    for (i = 0; i < 2000; i++)
    {
        framegen_pace_frame( &pace, at += 18.4 + 1.5 * noise() );
        if (framegen_pace_making( &pace, PERIOD ) != was) changes++;
        was = pace.making;
    }
    assert( changes <= 1 );
    /* 90 Hz: 60 frames a second are slower than that screen. */
    for (i = 0; i < 200; i++) framegen_pace_frame( &pace, at += PERIOD );
    assert( framegen_pace_making( &pace, 1000.0 / 90.0 ) );
}

/* The interval is found again within a few frames of its change, and steps of
 * whole refreshes with it for a program held to them. */
static void settles(void)
{
    struct framegen_pace pace;
    double at = 100.0, stamp = 0.0;
    unsigned int i, steps = 0;

    framegen_pace_restart( &pace );
    /* The first two at once, as nothing holds the program yet. */
    framegen_pace_frame( &pace, at );
    framegen_pace_frame( &pace, at += 6.0 );
    for (i = 0; i < 6; i++)
    {
        stamp = framegen_pace_frame( &pace, at += 2.0 * PERIOD );
        steps = framegen_pace_steps( &pace, PERIOD, 2 );
    }
    assert( fabs( pace.interval - 2.0 * PERIOD ) < 0.3 && fabs( stamp - at ) < 0.3 && steps == 2 );
    /* A few milliseconds early or late change nothing of that, */
    for (i = 0; i < 400; i++)
    {
        at += 2.0 * PERIOD;
        framegen_pace_frame( &pace, at + 2.5 * noise() );
        assert( framegen_pace_steps( &pace, PERIOD, 2 ) == 2 );
    }
    /* a program too slow to be held is not one in whole steps, */
    for (i = 0; i < 40; i++) framegen_pace_frame( &pace, at += 36.0 ), steps = framegen_pace_steps( &pace, PERIOD, 2 );
    assert( !steps && fabs( pace.interval - 36.0 ) < 0.2 );
    /* and from a menu at 60 a second into a race at 30 it takes as few. */
    for (i = 0; i < 100; i++) framegen_pace_frame( &pace, at += PERIOD );
    assert( fabs( pace.interval - PERIOD ) < 0.1 );
    for (i = 0; i < 8; i++) framegen_pace_frame( &pace, at += 33.0 );
    assert( fabs( pace.interval - 33.0 ) < 1.0 );
    for (i = 0; i < 8; i++) framegen_pace_frame( &pace, at += PERIOD );
    assert( fabs( pace.interval - PERIOD ) < 1.0 );
}

static void picks(void)
{
    static const double stamps[4] = {100.0, 130.0, 160.0, 190.0};
    double t;

    assert( framegen_pace_pick( stamps, 4, 190.0, 0, &t ) == 3 && t == 0.0 );
    assert( framegen_pace_pick( stamps, 4, 145.0, 0, &t ) == 1 && fabs( t - 0.5 ) < 1e-9 );
    assert( framegen_pace_pick( stamps, 4, 130.5, 0, &t ) == 1 && t == 0.0 );
    assert( framegen_pace_pick( stamps, 4, 159.5, 0, &t ) == 2 && t == 0.0 );
    assert( framegen_pace_pick( stamps, 4, 50.0, 0, &t ) == 0 && t == 0.0 );   /* older than all: the oldest there is */
    assert( framegen_pace_pick( stamps, 1, 145.0, 0, &t ) == 0 && t == 0.0 );
    /* two refreshes a frame: the frames and the halfway ones, nothing else */
    assert( framegen_pace_pick( stamps, 4, 151.0, 2, &t ) == 1 && t == 0.5 );
    assert( framegen_pace_pick( stamps, 4, 154.0, 2, &t ) == 2 && t == 0.0 );
    assert( framegen_pace_pick( stamps, 4, 134.0, 2, &t ) == 1 && t == 0.0 );
    assert( framegen_pace_pick( stamps, 4, 170.0, 3, &t ) == 2 && fabs( t - 1.0 / 3.0 ) < 1e-9 );
}

int main(void)
{
    picks();
    games();
    stops();
    making();
    settles();
    puts( "what each refresh shows: ok" );
    return 0;
}
