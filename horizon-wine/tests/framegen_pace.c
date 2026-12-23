/* What each refresh shows while frames are generated (source/framegen_pace.h),
 * for games in memory on a 60 Hz panel: one that makes its frames unevenly and
 * now and then late, one held to 30 a second, slow ones, some not much slower
 * than the screen, one that speeds up and slows down, one that stops for a
 * tenth of a second now and then, and one that comes near the screen's rate.
 * Games whose world goes in tics of its own (source/framegen_tics.h), next to
 * others whose does not. Then games after a load, which wait for the pictures they draw in; and when
 * the pictures are begun, on a screen that shows a late one a refresh later,
 * and all that follow it.
 *
 *   cc -std=gnu11 -Wall -Wextra -Werror -O1 -g -fsanitize=address,undefined \
 *      -I source tests/framegen_pace.c -o /tmp/framegen_pace -lm
 */
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#include "framegen_pace.h"
#include "framegen_tics.h"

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

/* A game for so many seconds, at a rate that swings from low to high frames a
 * second and back every so many seconds, and stops for a moment now and then:
 * how often frames begin to be made, or stop. last: at which second. */
static unsigned int swings( struct framegen_pace *pace, double *at, double seconds, double low, double high, double every,
                            double hitches, double *last )
{
    const double from = *at, end = from + 1000.0 * seconds;
    unsigned int changes = 0;
    double rate, ms;
    int was;

    while (*at < end)
    {
        rate = 0.5 * (low + high) + 0.5 * (high - low) * sin( 2.0 * M_PI * (*at - from) / (1000.0 * every) );
        ms = 1000.0 / rate * (1.0 + 0.03 * noise());
        if (rnd() < hitches) ms += 30.0 + 40.0 * rnd();
        framegen_pace_frame( pace, *at += ms < PERIOD ? PERIOD : ms );      /* it is held to the screen's */
        was = pace->making;
        if (framegen_pace_making( pace, PERIOD ) == was) continue;
        changes++;
        *last = (*at - from) / 1000.0;
    }
    return changes;
}

/* Made for a game slower than the screen, soon after it is; not for one that
 * keeps up with it, but for some seconds; and not on and off for one that is
 * slower and faster in turn. */
static void making(void)
{
    struct framegen_pace pace;
    double at = 0.0, last = 0.0;
    unsigned int i, changes;

    seed = 3;
    framegen_pace_restart( &pace );
    assert( swings( &pace, &at, 10.0, 35.0, 35.0, 1.0, 0.0, &last ) == 1 && pace.making && last < 0.6 );
    assert( swings( &pace, &at, 30.0, 60.0, 60.0, 1.0, 0.0, &last ) == 1 && !pace.making && last > 8.0 && last < 9.5 );
    assert( swings( &pace, &at, 300.0, 58.0, 58.0, 1.0, 0.003, &last ) == 0 );
    assert( swings( &pace, &at, 300.0, 60.0, 60.0, 1.0, 0.005, &last ) == 0 );
    assert( swings( &pace, &at, 10.0, 50.0, 50.0, 1.0, 0.0, &last ) == 1 && pace.making && last < 1.0 );
    assert( swings( &pace, &at, 10.0, 55.0, 55.0, 1.0, 0.0, &last ) == 0 && pace.making );
    /* up and down, */
    assert( swings( &pace, &at, 300.0, 41.0, 59.0, 4.0, 0.003, &last ) == 0 && pace.making );
    assert( swings( &pace, &at, 300.0, 51.0, 61.0, 3.0, 0.003, &last ) == 0 && pace.making );
    /* and a second of slow frames in each twenty: that it may last is learnt */
    for (i = changes = 0; i < 40; i++)
    {
        changes += swings( &pace, &at, 1.0, 45.0, 45.0, 1.0, 0.0, &last );
        changes += swings( &pace, &at, 19.0, 60.0, 60.0, 1.0, 0.0, &last );
        if (i == 19) assert( changes < 12 && pace.making );
        if (i == 19) changes = 0;
    }
    assert( !changes );
    /* 90 Hz: 60 frames a second are slower than that screen. */
    framegen_pace_restart( &pace );
    for (i = 0; i < 60; i++) framegen_pace_frame( &pace, at += PERIOD ), framegen_pace_making( &pace, 1000.0 / 90.0 );
    assert( pace.making );
}

/* A game seen through its player's eyes, a frame each so many ms, whose world
 * goes in tics or not. What the search says of a frame is how much further
 * things went than in the one before, and a little more: they come nearer. */
#define WORLD_FRAMES 6000
struct walk
{
    double uneven[2];   /* as a run's, but by how fast things move: by the frames' own moments, and by the world's */
    double found;       /* part of the frames for which tics are, */
    double wrong;       /* and part of these given another step than the world made */
    double other;       /* or another kind of tics */
};

static double turned[WORLD_FRAMES * 45];    /* where the player looks, each ms */

static void look_round(void)
{
    double speed = 0.0, from, to = 0.0;
    unsigned int i = 1, k, ramp, hold;

    while (i < sizeof(turned) / sizeof(turned[0]))
    {
        from = speed;
        to = rnd() < 0.35 ? 0.0 : (rnd() < 0.5 ? -1.0 : 1.0) * (0.05 + 1.2 * rnd() * rnd());
        ramp = 60 + (unsigned int)(200.0 * rnd());
        hold = 200 + (unsigned int)(1200.0 * rnd());
        for (k = 0; k < ramp + hold && i < sizeof(turned) / sizeof(turned[0]); k++, i++)
        {
            speed = k < ramp ? from + (to - from) * (k + 1) / ramp : to;
            turned[i] = turned[i - 1] + speed;
        }
    }
}

static double looks( double at )
{
    unsigned int i = (unsigned int)at;

    assert( i + 1 < sizeof(turned) / sizeof(turned[0]) );
    return turned[i] + (at - i) * (turned[i + 1] - turned[i]);
}

static struct walk walk( double each, double tic, double lean )
{
    static double world[WORLD_FRAMES], handed[WORLD_FRAMES], evened[WORLD_FRAMES], moment[2][WORLD_FRAMES];
    struct framegen_world tics;
    struct framegen_pace pace[2];
    struct walk ret = {.found = 0.0};
    double now = 0.0, steps, went, before, further, vsync, clock, t, showed, last[2] = {0.0}, speed, weight = 0.0;
    unsigned int i, k, first, known = 0, found = 0, right = 0;
    int told;

    framegen_world_restart( &tics );
    for (k = 0; k < 2; k++) framegen_pace_restart( &pace[k] );
    for (i = 0; i < WORLD_FRAMES; i++)
    {
        /* The last tic there was, but not that of the frame before: it waits for another then. */
        if (tic)
        {
            steps = floor( now / tic );
            if (i && steps * tic < world[i - 1] + 0.5 * tic) now = (steps = floor( world[i - 1] / tic + 1.5 )) * tic;
            world[i] = steps * tic;
        }
        else world[i] = now;
        /* A frame that does two tics takes longer. */
        now += (each - 3.0) * (1.0 + 0.05 * noise()) + (tic && i ? 3.0 * (world[i] - world[i - 1]) / each : 3.0);
        handed[i] = now + 2.0 + 1.5 * rnd();
        if (i && handed[i] < handed[i - 1] + 2.0) handed[i] = handed[i - 1] + 2.0;
        evened[i] = framegen_pace_frame( &pace[0], handed[i] );
        went = i ? looks( world[i] ) - looks( world[i - 1] ) : 0.0;
        before = i > 1 ? looks( world[i - 1] ) - looks( world[i - 2] ) : 0.0;
        told = fabs( before ) > 1.5 && went * before > 0.0 && fabs( went ) > 0.4 * fabs( before );
        further = told ? log2( went / before ) + lean + 0.06 * noise() : 0.0;
        moment[0][i] = evened[i];
        moment[1][i] = framegen_world_frame( &tics, handed[i], evened[i], told, further, 1 );
        assert( !i || moment[1][i] > moment[1][i - 1] );
        if (i < 100 || !tics.kind) continue;
        found++;
        right += tic && fabs( tics.tics[tics.kind - 1].best * framegen_tics_long( tics.kind - 1 ) - world[i] + world[i - 1] ) < 3.0;
        ret.other += fabs( framegen_tics_long( tics.kind - 1 ) - tic ) > 0.01;
    }
    ret.found = (double)found / (WORLD_FRAMES - 100);
    ret.wrong = found ? 1.0 - (double)right / found : 0.0;
    ret.other /= found ? found : 1;
    for (vsync = 1000.0; vsync < handed[WORLD_FRAMES - 1]; vsync += PERIOD)
    {
        while (known + 1 < WORLD_FRAMES && handed[known + 1] + 5.0 <= vsync - LEAD) known++;
        for (k = 0; k < 2; k++)
        {
            clock = framegen_pace_refresh( &pace[k], vsync, PERIOD, moment[k][known] );
            first = known - 5;
            i = first + framegen_pace_pick( moment[k] + first, 6, clock, 0, &t );
            showed = world[i] + (t ? t * (world[i + 1] - world[i]) : 0.0);
            speed = fabs( looks( showed + 1.0 ) - looks( showed ) );
            if (vsync > 4000.0) ret.uneven[k] += speed * pow( (showed - last[k]) / PERIOD - 1.0, 2.0 );
            if (vsync > 4000.0 && !k) weight += speed;
            last[k] = showed;
        }
    }
    for (k = 0; k < 2; k++) ret.uneven[k] = sqrt( ret.uneven[k] / weight );
    return ret;
}

/* A world in tics is found out about and shown evenly at any pace of the game's
 * but one that is just as many of them each time; any other is left alone. */
static void worlds(void)
{
    static const double paces[] = {18.5, 20.5, 22.5, 25.5, 29.0, 38.0};
    static const double tics[] = {16.0, 1000.0 / 60.0, 20.0, 14.0, 1000.0 / 30.0, 0.0};     /* 0: none */
    unsigned int i, k;

    seed = 5;
    look_round();
    for (k = 0; k < sizeof(tics) / sizeof(tics[0]); k++)
    {
        const int known = tics[k] > 15.0 && tics[k] < 21.0;
        double uneven[2] = {0.0}, found = 1.0, wrong = 0.0, never = 0.0;

        for (i = 0; i < sizeof(paces) / sizeof(paces[0]); i++)
        {
            struct walk w = walk( paces[i], tics[k], i % 2 ? 0.2 : 0.0 );

            if (getenv( "VERBOSE" ))
                printf( "  tics of %5.2f, a frame each %.1f: uneven by %.3f, %.3f; found for %.0f%%, wrong %.1f%%, other %.1f%%\n", tics[k],
                        paces[i], w.uneven[0], w.uneven[1], 100.0 * w.found, 100.0 * w.wrong, 100.0 * w.other );
            if (known && paces[i] < tics[k] + 1.0) continue;    /* one in each frame but a few */
            uneven[0] += w.uneven[0];
            uneven[1] += w.uneven[1];
            if (w.found < found) found = w.found;
            if (w.found > never) never = w.found;
            if (w.wrong > wrong) wrong = w.wrong;
            if (known) assert( !w.other );
        }
        printf( "a world in tics of %4.1f ms: steps uneven by %.0f%%, by the frames' own moments %.0f%%, found for %.0f%% of the "
                "frames or more\n", tics[k], 100.0 * uneven[1] / i, 100.0 * uneven[0] / i, 100.0 * found );
        if (known) assert( found > 0.85 && wrong < 0.06 && uneven[1] < 0.6 * uneven[0] );
        else assert( never < 0.02 && uneven[1] < 1.02 * uneven[0] );
    }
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

/* A game that has only so many pictures to draw in, and gets one back when no
 * refresh needs it any more: what a load leaves behind. */
#define PICTURES 7
#define LOAD_BEGINS 5000.0
#define LOAD_ENDS 25000.0

enum load { BIG_GAPS, SMALL_GAPS, ALL_GAPS, ONE_STOP, SLOWER, LOADS };
static const char *loads_names[LOADS] = {"gaps of seconds", "of tenths", "of any length", "one stop", "15 a second"};

/* What the frame begun at now takes the game, on top of being held. */
static double load_time( enum load load, double now, int *stopped )
{
    double what = rnd();

    if (load == ONE_STOP && now > LOAD_BEGINS && !*stopped)
    {
        *stopped = 1;
        return 2500.0;
    }
    if (load == ONE_STOP || now < LOAD_BEGINS || now > LOAD_ENDS) return 20.0 + 4.0 * rnd();
    if (load == SLOWER) return 60.0 + 10.0 * rnd();
    if (load == BIG_GAPS) return 300.0 + 600.0 * rnd();
    if (load == SMALL_GAPS) return 100.0 + 150.0 * rnd();
    return what < 0.5 ? 5.0 + 20.0 * rnd() : what < 0.8 ? 60.0 + 100.0 * rnd() : 300.0 + 900.0 * rnd();
}

/* held: the refreshes a frame it is held to, 0 for none. */
static void load( enum load load, unsigned int held )
{
    struct { double stamp, ready; } frames[PICTURES];
    struct framegen_pace pace;
    double vsync, now = 0.0, turn = 0.0, end = 5.0, gpu = 0.0, since = 0.0, waited = 0.0, usual = 0.0, behind = 0.0;
    double normal = -1.0, clock, t, stamps[PICTURES];
    unsigned int count = 0, ready, steps = 0, first, i, refreshes = 0, handed = 0, usually = 0;
    int stopped = 0, waiting = 0, drawing = 1;

    seed = 7 + load;
    framegen_pace_restart( &pace );
    for (vsync = 100.0; vsync < 45000.0; vsync += PERIOD)
    {
        /* The game, until this refresh's picture is chosen. */
        while (!drawing || end <= vsync - LEAD)
        {
            if (!drawing)
            {
                if (now > vsync - LEAD) break;
                if ((waiting = count == PICTURES)) break;
                if (now > LOAD_ENDS) waited += now - since;
                end = now + load_time( load, now, &stopped );
                drawing = 1;
                continue;
            }
            frames[count].stamp = framegen_pace_frame( &pace, end );
            steps = framegen_pace_steps( &pace, PERIOD, held );
            gpu = (gpu > end ? gpu : end) + 9.0;
            frames[count++].ready = gpu;
            handed += end > LOAD_ENDS + 1000.0;
            usually += end > 1000.0 && end < LOAD_BEGINS;
            now = end;
            if (held)
            {
                turn += held * PERIOD;
                if (now > turn + 0.75 * PERIOD) turn = now;
                if (now < turn) now = turn;
            }
            since = now;
            drawing = 0;
        }
        for (ready = 0; ready < count && frames[ready].ready <= vsync - LEAD; ready++) stamps[ready] = frames[ready].stamp;
        if (!ready) continue;
        clock = framegen_pace_refresh( &pace, vsync, PERIOD, stamps[ready - 1] );
        if (waiting && ready == count && ready > 2) clock = framegen_pace_hurry( &pace, stamps[1] );
        first = framegen_pace_pick( stamps, ready, clock, steps, &t );
        for (i = first; i < count; i++) frames[i - first] = frames[i];
        count -= first;
        if (waiting && first) now = vsync - LEAD;
        if (vsync > 2000.0 && vsync < LOAD_BEGINS)
        {
            usual += vsync - clock;
            refreshes++;
        }
        if (vsync < LOAD_ENDS) continue;
        behind = vsync - clock;
        if (normal < 0.0 && behind < usual / refreshes + PERIOD) normal = vsync - LOAD_ENDS;
        if (vsync > LOAD_ENDS + 1000.0) assert( behind < usual / refreshes + 2.0 * PERIOD );
    }
    printf( "%-16s %s: behind as before %.0f ms after the load, %.0f ms of waiting for a picture, %.1f frames a second (%.1f)\n",
            loads_names[load], held ? "held" : "free", normal, waited, handed / 19.0, usually / 4.0 );
    assert( normal >= 0.0 && normal < 800.0 && waited < 100.0 && handed / 19.0 > usually / 4.0 - 1.5 );
}

static void loads(void)
{
    unsigned int i;

    for (i = 0; i < LOADS; i++)
    {
        load( i, 2 );
        load( i, 0 );
    }
}

/* A screen of three images as the console's looks to be: it takes up the
 * picture there is at a refresh and shows it from the next one on, or from the
 * one after that when it was not done yet; no two at once; and an image is free
 * once the next picture is shown. */
struct panel
{
    double shown[4];        /* from when on each of the last four pictures was */
    unsigned int count;
    double done;            /* when the last was */
};

/* The image for the next picture is free from then on. */
static double panel_free( const struct panel *p )
{
    return p->count < 3 ? 0.0 : p->shown[(p->count - 2) % 4];
}

static void panel_show( struct panel *p, double vsync, double done )
{
    double from = vsync + (done > vsync ? 2.0 : 1.0) * PERIOD;

    if (p->count && from < p->shown[(p->count - 1) % 4] + PERIOD) from = p->shown[(p->count - 1) % 4] + PERIOD;
    while (from < done) from += PERIOD;
    p->shown[p->count++ % 4] = from;
    p->done = done;
}

/* How the GPU gets on with pictures: what one takes that is begun so long
 * before its refresh. */
enum gpu { QUICK, HICCUPS, LOADED, IN_THE_WAY, KEEPS, GPUS };
static const char *gpus[GPUS] = {"one late", "late every 20 s", "late every 1.5 s", "the game's work", "images kept"};

struct outcome { unsigned int pictures, late, busy, without; double lead; };

static struct outcome show( enum gpu gpu, unsigned int seconds, int cure )
{
    struct outcome ret = {0};
    struct framegen_ahead ahead;
    struct panel panel = {0};
    double vsync, begun, start, done, takes;
    unsigned int n;

    seed = 11;
    framegen_ahead_restart( &ahead );
    for (n = 0; n < seconds * 60; n++)
    {
        vsync = 1000.0 + n * PERIOD;
        begun = vsync - ahead.lead;
        assert( ahead.lead >= FRAMEGEN_AHEAD_LEAST && ahead.lead <= FRAMEGEN_AHEAD_MOST * PERIOD );
        start = gpu == KEEPS ? vsync + 0.5 : panel_free( &panel );
        takes = 1.5 + 0.3 * rnd();
        if ((gpu == QUICK && n == 600) || (gpu == HICCUPS && n % 1200 == 600) || (gpu == LOADED && n % 90 == 60)) takes += 18.0;
        /* The game's work: from 4 ms before a refresh until 1 ms after it, and
         * what is begun in it waits for its end. */
        if (gpu == IN_THE_WAY && ahead.lead < 4.0) takes += ahead.lead + 1.0;
        if (start > begun)
        {
            if (cure && framegen_ahead_let_go( &ahead, vsync ))
            {
                ret.without++;
                continue;
            }
        }
        done = (start > begun ? start : begun) + takes;
        panel_show( &panel, vsync, done );
        framegen_ahead_done( &ahead, begun, done, vsync, PERIOD, start > begun );
        ret.pictures++;
        ret.late += done > vsync;
        ret.busy += start > begun;
    }
    ret.lead = ahead.lead;
    return ret;
}

static void screens(void)
{
    /* the most late ones, and refreshes without a picture, in ten minutes */
    static const unsigned int most[GPUS][2] = {{5, 1}, {150, 30}, {36000, 24}, {400, 80}, {36000, 24}};
    struct framegen_ahead ahead;
    unsigned int i;

    for (i = 0; i < GPUS; i++)
    {
        struct outcome was = show( i, 600, 0 ), is = show( i, 600, 1 );

        printf( "%-16s %u of %u pictures late (%u without the rules), %u refreshes without one, begun %.1f ms ahead\n", gpus[i],
                is.late, is.pictures, was.late, is.without, is.lead );
        assert( is.late < most[i][0] && is.without <= most[i][1] && is.without );
        /* One late picture, and without them all that follow are. */
        if (i != KEEPS && i != LOADED) assert( was.late > 34000 && is.late * 50 < was.late );
        if (i == QUICK) assert( is.lead < 4.0 );
    }
    /* Not twice within two seconds, but after a pause of the program's. */
    framegen_ahead_restart( &ahead );
    for (i = 0; i < 3 * FRAMEGEN_AHEAD_STUCK; i++)
    {
        if (i % FRAMEGEN_AHEAD_STUCK == 0 && i)
        {
            if (i == 2 * FRAMEGEN_AHEAD_STUCK)
            {
                assert( !framegen_ahead_let_go( &ahead, 1000.0 + 2 * PERIOD ) );
                framegen_ahead_forget( &ahead );
            }
            assert( framegen_ahead_let_go( &ahead, 1000.0 + 2 * PERIOD ) );
        }
        assert( !framegen_ahead_let_go( &ahead, 1000.0 + 2 * PERIOD ) );
        framegen_ahead_done( &ahead, 990.0, 1003.0, 1000.0, PERIOD, 1 );
    }
    assert( !framegen_ahead_let_go( &ahead, 1000.0 + FRAMEGEN_AHEAD_SOON ) );
    assert( framegen_ahead_let_go( &ahead, 1000.0 + 2.1 * FRAMEGEN_AHEAD_SOON ) );
    /* Longer at once, but not for a single slow one nor for one that no start
     * is early enough for; shorter little by little. */
    framegen_ahead_restart( &ahead );
    assert( ahead.lead == FRAMEGEN_AHEAD_FIRST );
    framegen_ahead_done( &ahead, 100.0, 102.0, 110.0, PERIOD, 0 );
    framegen_ahead_done( &ahead, 100.0, 109.0, 110.0, PERIOD, 0 );
    framegen_ahead_done( &ahead, 100.0, 150.0, 110.0, PERIOD, 0 );
    framegen_ahead_done( &ahead, 100.0, 150.0, 110.0, PERIOD, 0 );
    assert( ahead.lead < FRAMEGEN_AHEAD_FIRST );
    framegen_ahead_done( &ahead, 100.0, 107.0, 110.0, PERIOD, 0 );
    assert( ahead.lead == 7.0 + FRAMEGEN_AHEAD_SPARE );
    for (i = 5; i < FRAMEGEN_AHEAD_PICTURES * FRAMEGEN_AHEAD_TIMES; i++)
        framegen_ahead_done( &ahead, 100.0, 102.0, 110.0, PERIOD, 0 );
    assert( ahead.lead == 7.0 + FRAMEGEN_AHEAD_SPARE );
    framegen_ahead_done( &ahead, 100.0, 102.0, 110.0, PERIOD, 0 );
    assert( fabs( ahead.lead - 7.0 - FRAMEGEN_AHEAD_SPARE + FRAMEGEN_AHEAD_LESS ) < 1e-9 );
    for (i = 0; i < 100; i++) framegen_ahead_done( &ahead, 100.0, 102.0, 110.0, PERIOD, 0 );
    assert( ahead.lead == 2.0 + FRAMEGEN_AHEAD_SPARE );
    /* What one that waited for its image took says nothing. */
    for (i = 0; i < 4; i++) framegen_ahead_done( &ahead, 100.0, 111.0, 110.0, PERIOD, 1 );
    assert( ahead.lead == 2.0 + FRAMEGEN_AHEAD_SPARE && ahead.stuck == 4 );
    /* For the log: which late ones the screen kept its images after. */
    framegen_ahead_restart( &ahead );
    framegen_ahead_done( &ahead, 100.0, 111.0, 110.0, PERIOD, 0 );
    for (i = 0; i < 5; i++) framegen_ahead_done( &ahead, 100.0, 105.0, 110.0, PERIOD, 0 );
    framegen_ahead_done( &ahead, 100.0, 110.0 + 0.6 * PERIOD, 110.0, PERIOD, 0 );
    framegen_ahead_done( &ahead, 100.0, 105.0, 110.0, PERIOD, 0 );
    framegen_ahead_done( &ahead, 100.0, 112.0, 110.0, PERIOD, 1 );
    framegen_ahead_done( &ahead, 100.0, 112.0, 110.0, PERIOD, 1 );
    framegen_ahead_done( &ahead, 100.0, 110.0 + 2.5 * PERIOD, 110.0, PERIOD, 0 );
    assert( ahead.late[0] == 1 && !ahead.late[1] && ahead.late[2] == 1 && !ahead.late[3] && ahead.late[4] == 1 );
    assert( !ahead.slipped[0] && ahead.slipped[2] == 1 && !ahead.slipped[4] );
}

int main(void)
{
    setvbuf( stdout, NULL, _IOLBF, 0 );
    picks();
    games();
    stops();
    making();
    worlds();
    settles();
    loads();
    screens();
    puts( "what each refresh shows: ok" );
    return 0;
}
