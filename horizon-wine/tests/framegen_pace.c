/* What each refresh shows while frames are generated (source/framegen_pace.h),
 * for games in memory on a 60 Hz panel: one that makes its frames unevenly and
 * now and then late, one held to 30 a second, slow ones, some not much slower
 * than the screen, one that speeds up and slows down, one that stops for a
 * tenth of a second now and then, and one that comes near the screen's rate.
 * Then which moment of its world each frame shows (source/framegen_world.h), for
 * games that keep their time in many ways, and for what no game does. Then games
 * after a load, which wait for the pictures they draw in; and when the pictures
 * are begun, on a screen that shows a late one a refresh later, and all that
 * follow it.
 *
 *   cc -std=gnu11 -Wall -Wextra -Werror -O1 -g -fsanitize=address,undefined \
 *      -I source tests/framegen_pace.c -o /tmp/framegen_pace -lm
 */
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#include "framegen_pace.h"
#include "framegen_world.h"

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

/* A game from its loop to the screen. Its thread begins a frame when it is let
 * go on, works for a while, and swaps; a driver's thread hands the frame over
 * some time after that, and the GPU is done with it later. What its world does
 * from frame to frame is the game's own affair. The search says how much further
 * things went than in the frame before, and not exactly. */
enum keeps
{
    TICS,           /* the last tic there was when it began, or it waits for the next */
    PASSED,         /* as much as passed since it last began */
    ONE_BEFORE,     /* the same, but what is drawn was worked out a frame before */
    SMOOTHED,       /* it evens that itself */
    LIMITED,        /* it begins when 33.3 ms are over since it last did, or later */
};

struct world_game
{
    const char *name;
    enum keeps keeps;
    double tic;                 /* ms */
    double work, uneven;        /* ms of the thread's a frame, and by what part that varies; */
    double turns;               /* a frame so much more, the next so much less */
    double driver, driver_turns;    /* and until it is handed over; every other one more */
    double gpu;
    int race;                   /* what comes nearer, or else a player that looks round */
    int lost;                   /* half way through, beginnings are counted so many off */
    /* What is to come of it: how uneven its steps on the screen are, in
     * percent, at most, and the clock (framegen_world.h) or the kind of tics
     * plus 10 that is found for nearly all of it; -1: any clock, no tics. */
    double most;
    int found;
};

#define WORLD_FRAMES 6000
#define WORLD_SPAN 260000

static double turned[WORLD_SPAN];       /* where the player looks, each ms, or how far they drove */

static void look_round( int race )
{
    double speed = race ? 1.0 : 0.0, from, to;
    unsigned int i = 1, k, ramp, hold;

    while (i < WORLD_SPAN)
    {
        from = speed;
        if (race)
        {
            to = 0.5 + rnd();
            ramp = 800 + (unsigned int)(2500.0 * rnd());
            hold = 0;
        }
        else
        {
            to = rnd() < 0.25 ? 0.0 : (rnd() < 0.5 ? -1.0 : 1.0) * (0.05 + 1.2 * rnd() * rnd());
            ramp = 80 + (unsigned int)(250.0 * rnd());
            hold = 200 + (unsigned int)(1200.0 * rnd());
        }
        for (k = 0; k < ramp + hold && i < WORLD_SPAN; k++, i++)
        {
            speed = k < ramp ? from + (to - from) * (k + 1) / ramp : to;
            turned[i] = turned[i - 1] + speed;
        }
    }
}

static double looks( double at )
{
    const unsigned int i = at > 0.0 ? (unsigned int)at : 0;

    assert( i + 1 < WORLD_SPAN );
    return turned[i] + (at - i) * (turned[i + 1] - turned[i]);
}

static double world[WORLD_FRAMES], begun[WORLD_FRAMES], handed[WORLD_FRAMES], ready[WORLD_FRAMES];

static void play_world( const struct world_game *game )
{
    double now = 100.0, turn = 0.0, phase = 0.0, slowly = 0.0, last = 0.0, each = 28.0, due = 0.0, tic, work, at;
    unsigned int i;

    for (i = 0; i < WORLD_FRAMES; i++)
    {
        begun[i] = now;
        switch (game->keeps)
        {
        case TICS:
            now += 0.4 + 0.3 * rnd();
            tic = floor( (now - 7.0) / game->tic );
            if (i && tic <= last)
            {
                tic = last + 1.0;
                now = 7.0 + tic * game->tic + rnd();
            }
            last = tic;
            world[i] = 7.0 + tic * game->tic;
            break;
        case PASSED: world[i] = now; break;
        case ONE_BEFORE: world[i] = i ? begun[i - 1] : now - 28.0; break;
        case SMOOTHED:
            if (i) each += (i < 8 ? 0.5 : 0.12) * (now - begun[i - 1] - each);
            world[i] = i ? world[i - 1] + each + 0.02 * (now - world[i - 1] - each) : now;
            break;
        default:
            due = !i || now > due + 33.4 ? now : due + 1000.0 / 30.0;
            if (now < due) now = due;
            world[i] = due = now;
        }
        slowly = 0.97 * slowly + 0.12 * noise();
        work = game->work * (1.0 + game->uneven * (2.5 * noise() + slowly)) + (i % 2 ? 1.0 : -1.0) * game->turns * (0.7 + 0.6 * rnd());
        if (rnd() < 0.006) work += 25.0 * rnd();
        now += work > 3.0 ? work : 3.0;
        handed[i] = now + game->driver * (1.0 + rnd()) + (i % 2 ? game->driver_turns * (0.7 + 0.6 * rnd()) : 0.0);
        if (i && handed[i] < handed[i - 1] + 1.0) handed[i] = handed[i - 1] + 1.0;
        ready[i] = (i && ready[i - 1] > handed[i] ? ready[i - 1] : handed[i]) + game->gpu * (0.9 + 0.2 * rnd());
        /* one a refresh at most, as framegen.c holds it */
        at = phase + floor( (turn + PERIOD - phase) / PERIOD + 0.5 ) * PERIOD;
        if (turn && now < at + 0.75 * PERIOD && at < now + 1.5 * PERIOD)
        {
            turn = at;
            if (now < at) now = at;
        }
        else phase = turn = now;
    }
}

/* How uneven the steps are that its world makes on the screen, by how fast
 * things move, in percent: with the moments the frames were handed over, evened,
 * or with those of framegen_world.h. found: for how much of it that told them
 * what it should. */
static double shown( const struct world_game *game, int how, double *found )
{
    static double moment[WORLD_FRAMES];
    struct framegen_world w;
    struct framegen_pace pace;
    double vsync, went, before, further, stamps[FRAMEGEN_WORLD_BEGUN], evened, clock, t, showed, last = 0.0, speed, sum = 0.0,
           weight = 0.0;
    unsigned int i, k, count = 0, known = 0, all = 0, first;
    int told, which;

    *found = 0.0;
    framegen_world_restart( &w );
    framegen_pace_restart( &pace );
    for (vsync = 400.0; known < WORLD_FRAMES - 4; vsync += PERIOD)
    {
        /* The frames are looked at once the GPU is done with them, in order. */
        for (; known < WORLD_FRAMES - 4 && ready[known] <= vsync - LEAD; known++)
        {
            i = known;
            evened = framegen_pace_frame( &pace, handed[i] );
            went = i ? looks( world[i] ) - looks( world[i - 1] ) : 0.0;
            before = i > 1 ? looks( world[i - 1] ) - looks( world[i - 2] ) : 0.0;
            told = fabs( before ) > 1.5 && went * before > 0.0 && fabs( went ) > 0.4 && rnd() < 0.96;
            further = told ? log2( went / before ) + (game->race ? 0.005 * (world[i] - world[i - 2]) : 0.0) + 0.1 * noise() : 0.0;
            if (told && rnd() < 0.03) further += 2.0 * noise();
            further = further > 2.0 ? 2.0 : further < -2.0 ? -2.0 : further;
            for (k = 0; k < FRAMEGEN_WORLD_BEGUN; k++)
            {
                const int which = (int)i + 1 - (int)k + (i > WORLD_FRAMES / 2 ? game->lost : 0);

                stamps[k] = which >= 0 && which <= (int)i + 1 ? begun[which] : 0.0;
            }
            moment[i] = framegen_world_frame( &w, handed[i], evened, stamps, told, further, how );
            assert( !i || moment[i] > moment[i - 1] );
            if (i < 200 || (game->lost && i > WORLD_FRAMES / 2 && i < WORLD_FRAMES / 2 + 200)) continue;
            which = w.kind ? 9 + w.kind : (int)w.clock;
            all++;
            *found += game->found < 0 ? !w.kind : game->lost && i > WORLD_FRAMES / 2 && !w.kind ? which == game->found + game->lost :
                      which == game->found;
        }
        if (known < 8) continue;
        clock = framegen_pace_refresh( &pace, vsync, PERIOD, moment[known - 1] );
        first = known > 7 ? known - 7 : 0;
        i = first + framegen_pace_pick( moment + first, known - first, clock, 0, &t );
        showed = world[i] + (t > 0.0 ? t * (world[i + 1] - world[i]) : 0.0);
        speed = fabs( looks( showed ) - looks( showed - 8.0 ) );
        if (count++ > 300)
        {
            sum += speed * pow( (showed - last) / PERIOD - 1.0, 2.0 );
            weight += speed;
        }
        last = showed;
    }
    *found /= all;
    return 100.0 * sqrt( sum / weight );
}

/* However a game keeps its time, its frames get the moments that its world
 * shows, or nearly, and things move evenly. */
static void worlds(void)
{
    static const struct world_game games[] =
    {
        /*                                      tic  work uneven turns driver turns gpu race lost  most found */
        { "Prey at 55",             TICS,       16.0, 14.0, 0.08, 0.0, 3.0,  0.0, 11.0, 0, 0,  12.0, 10 },
        { "Doom 3 at 47",           TICS,       16.0, 20.0, 0.08, 0.0, 3.0,  0.0,  9.0, 0, 0,  12.0, 10 },
        { "Doom 3 at 38, walking",  TICS,       16.0, 25.0, 0.08, 0.0, 3.0,  0.0,  9.0, 1, 0,  12.0, 10 },
        { "Doom 3 at 28",           TICS,       16.0, 34.0, 0.06, 0.0, 3.0,  0.0,  9.0, 0, 0,  12.0, 10 },
        { "one at 45, lost",        TICS,       16.0, 20.0, 0.08, 0.0, 3.0,  0.0,  9.0, 0, 1,  15.0, 10 },
        { "tics of 60ths, 45",      TICS, 1000.0 / 60.0, 22.0, 0.08, 0.0, 3.0, 0.0, 9.0, 0, 0,  15.0, 11 },
        { "tics of 50ths, 40",      TICS,       20.0, 25.0, 0.08, 0.0, 3.0,  0.0,  9.0, 0, 0,  15.0, 12 },
        { "a race",                 PASSED,      0.0, 28.0, 0.08, 0.0, 5.0,  0.0, 18.0, 1, 0,   9.0, 2 },
        { "one with long turns",    PASSED,      0.0, 28.0, 0.06, 6.0, 5.0,  0.0, 18.0, 1, 0,   9.0, 2 },
        { "a slow driver's turns",  PASSED,      0.0, 28.0, 0.04, 0.0, 3.0, 14.0, 14.0, 1, 0,   9.0, 2 },
        { "that, one lost",         PASSED,      0.0, 28.0, 0.04, 0.0, 3.0, 14.0, 14.0, 1, 1,  11.0, 2 },
        { "that, one too many",     PASSED,      0.0, 28.0, 0.04, 0.0, 3.0, 14.0, 14.0, 1, -1, 11.0, 2 },
        { "a frame behind",         ONE_BEFORE,  0.0, 28.0, 0.08, 3.0, 5.0,  0.0, 18.0, 1, 0,  11.0, 3 },
        { "evened by the game",     SMOOTHED,    0.0, 28.0, 0.06, 0.0, 3.0, 14.0, 14.0, 1, 0,  18.0, -1 },
        { "a shooter at 40",        PASSED,      0.0, 22.0, 0.08, 0.0, 4.0,  0.0, 12.0, 0, 0,   9.0, 2 },
        { "held to 30 by itself",   LIMITED,     0.0, 25.0, 0.08, 3.0, 5.0,  0.0, 14.0, 1, 0,  12.0, 5 },
    };
    double uneven[2], found[2];
    unsigned int i;

    for (i = 0; i < sizeof(games) / sizeof(games[0]); i++)
    {
        seed = 5 + i;
        look_round( games[i].race );
        play_world( &games[i] );
        uneven[0] = shown( &games[i], 0, &found[0] );
        uneven[1] = shown( &games[i], 1, &found[1] );
        printf( "%-22s steps uneven by %4.1f%%, by when its frames were handed over %4.1f%%; what tells them is found for %.0f%%\n",
                games[i].name, uneven[1], uneven[0], 100.0 * found[1] );
        assert( uneven[1] < games[i].most && uneven[1] < 0.7 * uneven[0] && found[1] > 0.9 );
    }
}

/* Whatever the search says of how far things went, for stretches of frames that
 * come as they like: the moments are numbers and go on, near to when the frames
 * were handed over, and what the next step is taken for stays near the clock's. */
static void nonsense(void)
{
    static struct framegen_world w;
    double at, moment, last, begun[FRAMEGEN_WORLD_BEGUN], gap, uneven, far, apart, further, farthest = 0.0, most = 0.0;
    unsigned int run, i, k, left, kind;

    for (run = 0; run < 100; run++)
    {
        seed = 77 + run;
        framegen_world_restart( &w );
        at = 1e8 * rnd() + 1000.0;
        memset( begun, 0, sizeof(begun) );
        last = gap = uneven = far = 0.0;
        for (i = left = kind = 0; i < 3000; i++)
        {
            if (!left--)
            {
                left = 3 + (unsigned int)(80.0 * rnd());
                kind = (unsigned int)(5.99 * rnd());
                far = 2.0 * rnd() * rnd() * (rnd() < 0.5 ? -1.0 : 1.0);
                gap = 8.0 + 50.0 * rnd();
                uneven = rnd() < 0.3 ? 0.9 * rnd() : 0.1 * rnd();
            }
            at += gap * (i % 2 ? 1.0 + uneven : 1.0 - uneven) + rnd();
            for (k = FRAMEGEN_WORLD_BEGUN - 1; k; k--) begun[k] = begun[k - 1];
            begun[0] = rnd() < 0.02 ? 0.0 : at - 2.0 * rnd();
            /* further each time, or in turns, less and less, as it likes, evenly, or in threes */
            further = kind == 0 || (kind == 1 && i % 2) || (kind == 5 && i % 3) ? far : kind == 1 ? -far :
                      kind == 2 ? far * (1.0 - left / 83.0) : kind == 3 ? far * (2.0 * rnd() - 1.0) : kind == 4 ? 0.0 :
                      fmax( fmin( -2.0 * far, 2.0 ), -2.0 );
            moment = framegen_world_frame( &w, at, at, begun, rnd() < 0.95, further, 1 );
            assert( isfinite( moment ) && isfinite( w.step ) && isfinite( w.grows ) && (!i || moment > last) );
            last = moment;
            apart = w.clocks[w.clock].apart;
            if (apart > 0.0) farthest = fmax( farthest, fabs( w.step - log2( apart ) ) );
            most = fmax( most, fabs( moment - at ) );
        }
    }
    printf( "nonsense: moments %.0f ms from the hand-over at most, a step 2^%.1f times the clock's\n", most, farthest );
    assert( most <= FRAMEGEN_WORLD_BREAK + 1.0 && farthest <= FRAMEGEN_WORLD_FARTHEST + 0.5 );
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
enum gpu { QUICK, HICCUPS, LOADED, IN_THE_WAY, KEEPS, UNSEEN, HEAVY, GPUS };
static const char *gpus[GPUS] = {"one late", "late every 20 s", "late every 1.5 s", "the game's work", "images kept",
                                    "more than is seen", "a heavy game"};

/* again: refreshes that showed the picture of the one before, which is seen. */
struct outcome { unsigned int pictures, late, busy, without, again; double lead; };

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
        /* DiRT's: 8 ms, and now and then as many again. */
        if (gpu == HEAVY) takes = 6.0 + 4.0 * rnd() + (rnd() < 0.03 ? 9.0 * rnd() : 0.0);
        if (start > begun)
        {
            if (cure && framegen_ahead_let_go( &ahead, vsync ))
            {
                ret.without++;
                continue;
            }
        }
        done = (start > begun ? start : begun) + takes;
        /* DiRT with scanlines: they were done as long after the picture. */
        panel_show( &panel, vsync, gpu == UNSEEN ? done + 4.0 : done );
        if (panel.count > 1)
            ret.again += panel.shown[(panel.count - 1) % 4] - panel.shown[(panel.count - 2) % 4] > 1.5 * PERIOD;
        framegen_ahead_done( &ahead, start > begun ? start : begun, done, vsync, PERIOD, start > begun );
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
    static const unsigned int most[GPUS][2] = {{5, 1}, {150, 30}, {36000, 36}, {400, 80}, {36000, 36}, {2500, 18}, {36001, 3}};
    struct framegen_ahead ahead;
    unsigned int i;

    for (i = 0; i < GPUS; i++)
    {
        struct outcome was = show( i, 600, 0 ), is = show( i, 600, 1 );

        printf( "%-16s %u of %u pictures late (%u without the rules), %u refreshes without one, %u the same again, begun %.1f ms ahead\n",
                gpus[i], is.late, is.pictures, was.late, is.without, is.again, is.lead );
        assert( is.late < most[i][0] && is.without <= most[i][1] && is.without );
        /* One late picture, and without them all that follow are. */
        if (i != KEEPS && i != LOADED && i != HEAVY) assert( was.late > 34000 && is.late * 15 < was.late );
        /* What goes over its pictures now and then does not come and go with them: it stays a refresh behind. */
        if (i == HEAVY || i == LOADED) assert( is.again <= 4 );
        if (i == QUICK) assert( is.lead < 4.0 );
    }
    /* Not twice within a second, but after a pause of the program's. */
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
        framegen_ahead_done( &ahead, 1000.0, 1003.0, 1000.0, PERIOD, 1 );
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
    /* What one takes that waited for its image counts from when it came, and it is not late. */
    for (i = 0; i < 4; i++) framegen_ahead_done( &ahead, 110.0, 112.0, 110.0, PERIOD, 1 );
    assert( ahead.lead == 2.0 + FRAMEGEN_AHEAD_SPARE && ahead.stuck == 4 && !ahead.late[0] );
    /* One whose pictures need all there is stays a refresh behind. */
    for (i = 0; i < 2; i++) framegen_ahead_done( &ahead, 110.0, 125.0, 110.0, PERIOD, 1 );
    assert( ahead.lead == FRAMEGEN_AHEAD_MOST * PERIOD && !framegen_ahead_let_go( &ahead, 1e6 ) );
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
    nonsense();
    settles();
    loads();
    screens();
    puts( "what each refresh shows: ok" );
    return 0;
}
