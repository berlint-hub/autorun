/* Copyright 2026 Wine-NX contributors. LGPL-2.1-or-later.
 *
 * What each refresh of the screen shows while frames are generated for a
 * Vulkan or Direct3D program (framegen.c). Pure, so tests/framegen_pace.c
 * runs it on a computer.
 *
 * Why: a game that cannot reach the screen's rate hands its frames over
 * unevenly, 24 to 34 ms apart on a panel that refreshes every 16.7, and each
 * is shown for one refresh or for two. The picture then stands still in four
 * refreshes of ten and jumps in the next ones, whatever the counter says.
 * Putting one made frame between every two would double the number, not make
 * the steps even. So each refresh shows its own moment instead: the frame
 * made for exactly that moment between the two real ones round it.
 *
 * How:
 * - Stamps. A frame shows the game's world at the moment the game began it;
 *   handing it over takes the processor and the queues an uneven time after
 *   that. The moments it is handed over are evened with a phase-locked loop
 *   (framegen_pace_frame): the interval it expects, moved by part of what it
 *   was wrong by. A frame off by more than half an interval was late in the
 *   game's world too, and keeps its own time. Three in a row late, or early,
 *   by a good part of one, and it is the game's pace that changed.
 * - The clock. The moment of the game's world a refresh shows runs on by a
 *   refresh each time, as real time does (framegen_pace_refresh). It is as
 *   far behind as the later frame of the pair needs to be there: each frame
 *   says, once the next is ready, how old it was at the last refresh that
 *   had nothing newer, and the clock keeps behind the third oldest of the
 *   last frames. It gets there by running a few percent faster or slower,
 *   which the eye does not see.
 * - A frame that comes later than that holds the picture where it is, on the
 *   last real frame; the clock goes on from there without a jump, and wins
 *   the time back slowly. After a hitch of more than two refreshes it jumps:
 *   the game's world did.
 * - A game held to a whole number of refreshes a frame (Locked 2x, or its own
 *   limit) gets steps of just that: its real frames themselves, and the ones
 *   halfway (framegen_pace_steps).
 * - Making frames is for a game slower than the screen. One that comes near
 *   the screen's rate is shown as it is (framegen_pace_making), which costs
 *   neither the GPU nor the time behind. 50 frames a second are not near 60:
 *   one refresh in six shows the same picture again, which the eye sees.
 *
 * All times are in milliseconds.
 */
#ifndef WINE_NX_FRAMEGEN_PACE_H
#define WINE_NX_FRAMEGEN_PACE_H

#include <string.h>

#define FRAMEGEN_PACE_PHASE     0.6     /* of what a frame was off by, how much its stamp follows */
#define FRAMEGEN_PACE_RATE      0.06    /* and the interval, once it is known: the first frames weigh more */
#define FRAMEGEN_PACE_LATE      0.5     /* of an interval: off by more, a frame was late in the game's world too */
#define FRAMEGEN_PACE_ASIDE     0.2     /* off by more than this part, */
#define FRAMEGEN_PACE_ASTRAY    3       /* so many in a row the same way, and the interval is another */
#define FRAMEGEN_PACE_BREAK     250.0   /* no frame for this long: a load, begin anew */
#define FRAMEGEN_PACE_SHORTEST  4.0     /* an interval, at least */
#define FRAMEGEN_PACE_FRAMES    32      /* the frames whose ages count */
#define FRAMEGEN_PACE_SPARE     2       /* of them, how many may come too late */
#define FRAMEGEN_PACE_MARGIN    1.0     /* on top of the age the clock keeps behind */
#define FRAMEGEN_PACE_GAIN      0.12    /* of what the clock is off by, how much it moves in a refresh */
#define FRAMEGEN_PACE_FASTER    0.06    /* at most this much faster than time */
#define FRAMEGEN_PACE_SLOWER    0.04    /* or slower */
#define FRAMEGEN_PACE_HITCH     2.0     /* refreshes behind after a hold: jump, */
#define FRAMEGEN_PACE_LEFT      0.5     /* to this many */
#define FRAMEGEN_PACE_NEAR      1.2     /* a real frame this near the moment is shown itself */
#define FRAMEGEN_PACE_ON        1.15    /* frames are made from this many refreshes a frame on, */
#define FRAMEGEN_PACE_OFF       1.05    /* until this few */
#define FRAMEGEN_PACE_EVEN      0.012   /* a whole number of refreshes a frame, give or take this part, */
#define FRAMEGEN_PACE_SETTLED   24      /* for this many frames, */
#define FRAMEGEN_PACE_HELD      0.02    /* or this part at once, when it is the number the game is held to, */
#define FRAMEGEN_PACE_LEAVE     0.04    /* until it is this far off */
#define FRAMEGEN_PACE_STEPS     4       /* refreshes a frame at most, for that */

struct framegen_pace
{
    /* the program's frames */
    double at;              /* when the latest was handed over */
    double stamp;           /* and its moment */
    double interval;        /* between two, evened; 0 while unknown */
    unsigned int frames;    /* since it began anew */
    unsigned int known;     /* the frames the interval is from */
    unsigned int astray;    /* in a row aside from when they were expected, */
    int way;                /* late (1) or early (-1), */
    double from;            /* and when the one before those was handed over */
    unsigned int even;      /* in a row a whole number of refreshes apart */
    unsigned int steps;     /* that number */
    /* the screen's refreshes */
    double vsync;           /* the latest one served */
    double clock;           /* the moment it showed */
    double newest;          /* the newest frame there was for it */
    double oldest;          /* how old that one has been at a refresh */
    int running;            /* the clock is */
    int held;               /* refreshes in a row the picture has been held */
    double age[FRAMEGEN_PACE_FRAMES];
    unsigned int ages;
    int making;
};

static inline void framegen_pace_restart( struct framegen_pace *p )
{
    memset( p, 0, sizeof(*p) );
}

/* A frame was handed over at that time: its moment. */
static inline double framegen_pace_frame( struct framegen_pace *p, double at )
{
    double since = at - p->at, off, far, rate;
    int way;

    if (!p->frames || since > FRAMEGEN_PACE_BREAK || since < 0.0)
    {
        p->frames = p->astray = 0;
        p->interval = 0.0;
        p->stamp = at;
    }
    else if (!p->interval)
    {
        p->interval = since < FRAMEGEN_PACE_SHORTEST ? FRAMEGEN_PACE_SHORTEST : since;
        p->stamp += p->interval;
        p->known = 1;
    }
    else
    {
        off = at - (p->stamp + p->interval);
        way = off > 0.0 ? 1 : -1;
        far = way * off / p->interval;
        if (far < FRAMEGEN_PACE_ASIDE) p->astray = 0;
        else if (p->astray && way == p->way) p->astray++;
        else
        {
            p->astray = 1;
            p->way = way;
            p->from = p->at;
        }
        /* Never back past the frame before. */
        if (far > FRAMEGEN_PACE_LATE) p->stamp = at > p->stamp + 1.0 ? at : p->stamp + 1.0;
        else p->stamp += p->interval + FRAMEGEN_PACE_PHASE * off;
        if (p->astray == FRAMEGEN_PACE_ASTRAY)
        {
            p->interval = (at - p->from) / p->astray;
            p->known = p->astray;
            p->astray = 0;
        }
        else if (far > FRAMEGEN_PACE_LATE)
            p->interval += 0.1 * ((since < 2.0 * p->interval ? since : 2.0 * p->interval) - p->interval);
        else
        {
            rate = 1.0 / ++p->known;
            p->interval += (rate > FRAMEGEN_PACE_RATE ? rate : FRAMEGEN_PACE_RATE) * off;
        }
        if (p->interval < FRAMEGEN_PACE_SHORTEST) p->interval = FRAMEGEN_PACE_SHORTEST;
    }
    p->at = at;
    p->frames++;
    return p->stamp;
}

/* How far behind the clock is to keep. */
static inline double framegen_pace_behind( const struct framegen_pace *p )
{
    double most[FRAMEGEN_PACE_SPARE + 1];
    unsigned int count = p->ages < FRAMEGEN_PACE_FRAMES ? p->ages : FRAMEGEN_PACE_FRAMES, kept = 0, i, k;

    if (!count) return p->oldest + p->interval + FRAMEGEN_PACE_MARGIN;
    for (i = 0; i < count; i++)
    {
        double age = p->age[i];

        for (k = 0; k < kept; k++)
            if (age > most[k])
            {
                double less = most[k];

                most[k] = age;
                age = less;
            }
        if (kept <= FRAMEGEN_PACE_SPARE) most[kept++] = age;
    }
    return most[kept - 1] + FRAMEGEN_PACE_MARGIN;
}

/* The refresh at vsync, refreshes being period apart, with newest the moment of
 * the newest frame ready for it: the moment it shows, at most that. */
static inline double framegen_pace_refresh( struct framegen_pace *p, double vsync, double period, double newest )
{
    double step = vsync - p->vsync, off;

    if (!p->running || step > FRAMEGEN_PACE_BREAK || step <= 0.0 || newest < p->newest)
    {
        p->ages = 0;
        p->held = 0;
        p->running = 1;
        p->newest = newest;
        p->oldest = vsync - newest;
        p->clock = vsync - framegen_pace_behind( p );
    }
    else
    {
        if (newest > p->newest)
        {
            p->age[p->ages++ % FRAMEGEN_PACE_FRAMES] = p->oldest;
            if (p->ages == 2 * FRAMEGEN_PACE_FRAMES) p->ages = FRAMEGEN_PACE_FRAMES;
            p->newest = newest;
        }
        p->oldest = vsync - newest;
        p->clock += step;
        off = vsync - framegen_pace_behind( p ) - p->clock;
        if (p->held > 1 && off > FRAMEGEN_PACE_HITCH * period) p->clock += off - FRAMEGEN_PACE_LEFT * period;
        else
        {
            off *= FRAMEGEN_PACE_GAIN;
            if (off > FRAMEGEN_PACE_FASTER * step) off = FRAMEGEN_PACE_FASTER * step;
            if (off < -FRAMEGEN_PACE_SLOWER * step) off = -FRAMEGEN_PACE_SLOWER * step;
            p->clock += off;
        }
    }
    p->vsync = vsync;
    if (p->clock > newest)
    {
        p->clock = newest;
        p->held++;
    }
    else p->held = 0;
    return p->clock;
}

/* The refreshes a frame takes, for a program whose frames have kept to a whole
 * number of them, 0 for any other. held: how many it is held to, 0 when it is
 * not. Asked once a frame. */
static inline unsigned int framegen_pace_steps( struct framegen_pace *p, double period, unsigned int held )
{
    unsigned int steps = (unsigned int)(p->interval / period + 0.5);
    double off = p->interval - steps * period, within = FRAMEGEN_PACE_EVEN;

    if (off < 0.0) off = -off;
    held = held > 1 && steps == held;
    if (held) within = p->even == FRAMEGEN_PACE_SETTLED ? FRAMEGEN_PACE_LEAVE : FRAMEGEN_PACE_HELD;
    if (steps < 1 || steps > FRAMEGEN_PACE_STEPS || steps != p->steps || off > within * p->interval) p->even = 0;
    else if (held) p->even = FRAMEGEN_PACE_SETTLED;
    else if (p->even < FRAMEGEN_PACE_SETTLED) p->even++;
    p->steps = steps;
    return p->even == FRAMEGEN_PACE_SETTLED ? steps : 0;
}

/* Of count frames in order, the one a moment comes at or after. t: how far it
 * is from it to the next, 0 when that frame itself is to be shown. steps: what
 * framegen_pace_steps says. */
static inline unsigned int framegen_pace_pick( const double *stamps, unsigned int count, double moment,
                                               unsigned int steps, double *t )
{
    unsigned int i = count - 1, step;
    double apart;

    *t = 0.0;
    while (i && stamps[i] > moment) i--;
    if (i == count - 1) return i;
    apart = stamps[i + 1] - stamps[i];
    if (steps)
    {
        step = (unsigned int)((moment - stamps[i]) / apart * steps + 0.5);
        if (step && step < steps) *t = (double)step / steps;
        return step < steps ? i : i + 1;
    }
    if (moment - stamps[i] < FRAMEGEN_PACE_NEAR) return i;
    if (stamps[i + 1] - moment < FRAMEGEN_PACE_NEAR) return i + 1;
    *t = (moment - stamps[i]) / apart;
    return i;
}

/* Whether frames are made for a program this fast, on a screen that refreshes
 * every period. */
static inline int framegen_pace_making( struct framegen_pace *p, double period )
{
    if (p->interval > FRAMEGEN_PACE_ON * period) p->making = 1;
    else if (p->interval && p->interval < FRAMEGEN_PACE_OFF * period) p->making = 0;
    return p->making;
}

#endif
