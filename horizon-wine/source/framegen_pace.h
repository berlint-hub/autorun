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
 * - The delay is for frames as they come now, never for what a load has left
 *   behind: the ages from before a pause, or before the game took up another
 *   pace, no longer count, and a clock that is much too far behind jumps. It
 *   must not hold the game back either: when the program waits for a picture
 *   to draw in, and all of its frames are done and kept for later, the next of
 *   them is shown at once (framegen_pace_hurry). Without these a load's gaps,
 *   of seconds, became the delay; the frames kept for that long filled the
 *   program's pictures, and it went on at a few frames a second, which kept
 *   the delay as it was: for two minutes in Doom 3.
 * - A game held to a whole number of refreshes a frame (Locked 2x, or its own
 *   limit) gets steps of just that: its real frames themselves, and the ones
 *   halfway (framegen_pace_steps).
 * - Making frames is for a game slower than the screen. One that keeps to
 *   the screen's rate is shown as it is (framegen_pace_making), which costs
 *   neither the GPU nor the time behind. 55 frames a second are not 60: one
 *   refresh in twelve shows the same picture again, which the eye sees. Going
 *   from the one to the other is seen too, a picture that stands or a jump by
 *   as much as the clock is behind: a game that is now a little faster, now a
 *   little slower would do that every other second. So frames are made as soon
 *   as it is slower for a moment, and are until it has kept up for some
 *   seconds; for longer each time when it was too early.
 * - A picture is begun as long before its refresh as the slowest of the last
 *   few seconds took, and a little more (framegen_ahead_done): longer at once,
 *   shorter after that time and little by little. The GPU does the program's
 *   own work in the same part of each refresh, and a picture begun later than
 *   the ones before may land in the middle of it, and be late. One slow one in
 *   that time does not count, nor any for which no start is early enough: what
 *   is begun earlier shows older frames.
 * - One that is done too late is shown a refresh later, and so are all that
 *   follow: the screen has one more of its images under way then, and gives
 *   each back only at the very refresh the next picture is for. That is even,
 *   and nothing is late any more, as the GPU has two refreshes for a picture;
 *   but it is older. Its frame is therefore chosen when the image is there and
 *   not before (framegen.c), which leaves it only as much older as a refresh
 *   is longer than the lead. A game whose pictures need the longest lead stays
 *   so: leaving gains 4 ms, and the next late picture is seen. For a lighter
 *   one a refresh goes without a picture (framegen_ahead_let_go), and the next
 *   is on time again; the world goes on by one refresh there and not by two
 *   (framegen_pace_slip), as it is shown one refresh sooner from then on.
 *   Where the pictures after it are late again soon, the start was too late
 *   for something not seen here: the next ones are begun a little earlier, and
 *   it is tried again after twice the time. The extra goes again little by
 *   little.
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
#define FRAMEGEN_PACE_ASTRAY    3       /* so many in a row the same way, and the interval is another; */
#define FRAMEGEN_PACE_OTHER     0.3     /* by more than this part, and the ages of the frames before say nothing */
#define FRAMEGEN_PACE_BREAK     250.0   /* no frame for this long: a load, begin anew */
#define FRAMEGEN_PACE_SHORTEST  4.0     /* an interval, at least */
#define FRAMEGEN_PACE_FRAMES    32      /* the frames whose ages count */
#define FRAMEGEN_PACE_SPARE     2       /* of them, how many may come too late */
#define FRAMEGEN_PACE_MARGIN    1.0     /* on top of the age the clock keeps behind */
#define FRAMEGEN_PACE_GAIN      0.12    /* of what the clock is off by, how much it moves in a refresh */
#define FRAMEGEN_PACE_FASTER    0.06    /* at most this much faster than time */
#define FRAMEGEN_PACE_SLOWER    0.04    /* or slower */
#define FRAMEGEN_PACE_HITCH     2.0     /* refreshes behind after a hold: jump, */
#define FRAMEGEN_PACE_ADRIFT    8.0     /* or so many without one, */
#define FRAMEGEN_PACE_LEFT      0.5     /* to this many */
#define FRAMEGEN_PACE_NEAR      1.2     /* a real frame this near the moment is shown itself */
#define FRAMEGEN_PACE_ON        1.07    /* frames are made from this many refreshes a frame on, */
#define FRAMEGEN_PACE_SLOW      400.0   /* for so long, */
#define FRAMEGEN_PACE_OFF       1.02    /* until this few */
#define FRAMEGEN_PACE_CALM      8000.0  /* for so long; a slower frame in between takes off */
#define FRAMEGEN_PACE_CALMLESS  4.0     /* so many times as much as it lasts, and as many as above, all; */
#define FRAMEGEN_PACE_CALMEST   64000.0 /* twice as long, and up to this, when it was slower again */
#define FRAMEGEN_PACE_SOON      4.0     /* before so many times as long was over */
#define FRAMEGEN_PACE_EVEN      0.012   /* a whole number of refreshes a frame, give or take this part, */
#define FRAMEGEN_PACE_SETTLED   24      /* for this many frames, */
#define FRAMEGEN_PACE_HELD      0.02    /* or this part at once, when it is the number the game is held to, */
#define FRAMEGEN_PACE_LEAVE     0.04    /* until it is this far off */
#define FRAMEGEN_PACE_STEPS     4       /* refreshes a frame at most, for that */

#define FRAMEGEN_AHEAD_FIRST    5.0     /* a picture is begun this long before its refresh, at first */
#define FRAMEGEN_AHEAD_LEAST    2.5
#define FRAMEGEN_AHEAD_MOST     0.75    /* of a refresh */
#define FRAMEGEN_AHEAD_SPARE    1.5     /* more than the pictures lately took, as low latency's frames have */
#define FRAMEGEN_AHEAD_LESS     0.1     /* less a picture, at most */
#define FRAMEGEN_AHEAD_PICTURES 64      /* the ones that count: this many, */
#define FRAMEGEN_AHEAD_TIMES    8       /* times this */
#define FRAMEGEN_AHEAD_STUCK    3       /* images in a row the screen still had, and a refresh goes without a picture */
#define FRAMEGEN_AHEAD_LASTED   300     /* it was worth it when so many in a row were free after that: */
#define FRAMEGEN_AHEAD_SOON     1000.0  /* the next time is this long after it at least, */
#define FRAMEGEN_AHEAD_SELDOM   32000.0 /* and up to this long when it was not: twice as long each time */
#define FRAMEGEN_AHEAD_MORE     1.0     /* begun so much earlier each time it was not */
#define FRAMEGEN_AHEAD_BACK     0.0002  /* and so much less a picture */
#define FRAMEGEN_AHEAD_WATCHED  3       /* pictures after a late one that tell whether it did any harm */
#define FRAMEGEN_AHEAD_PARTS    5       /* late by a quarter of a refresh, a half, three quarters, a whole one, more */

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
    /* whether frames are made */
    int making;
    double looked;          /* when the latest frame that says so was handed over */
    double slow, calm;      /* ms: slower than the screen, in a row; as fast, by and large */
    double wait, ended;     /* how much of that it takes, and when it was enough */
};

/* When the pictures for the screen are begun, and how they come out. */
struct framegen_ahead
{
    double lead;            /* before the refresh, */
    double more;            /* and how much of it is only as pictures were late again */
    double took[FRAMEGEN_AHEAD_TIMES][2];   /* the two longest of as many pictures each */
    unsigned int pictures;
    unsigned int stuck;     /* in a row whose image the screen still had */
    unsigned int lasted;    /* in a row whose image it had not, since a refresh went without a picture, */
    int lasting;            /* and there was no other since */
    double again, wait;     /* when one may go without again, and how long that is after the last */
    double period;          /* the screen's, of the latest picture */
    /* For the log: the late ones that had an image, by how late they were, and
     * those of them after which the screen kept its images. */
    unsigned int late[FRAMEGEN_AHEAD_PARTS], slipped[FRAMEGEN_AHEAD_PARTS];
    unsigned int watched, part;
};

static inline void framegen_pace_restart( struct framegen_pace *p )
{
    memset( p, 0, sizeof(*p) );
}

/* A frame was handed over at that time: its moment. */
static inline double framegen_pace_frame( struct framegen_pace *p, double at )
{
    double since = at - p->at, off, far, rate, was;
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
            was = p->interval;
            p->interval = (at - p->from) / p->astray;
            p->known = p->astray;
            p->astray = 0;
            if (way * (p->interval - was) > FRAMEGEN_PACE_OTHER * was) p->ages = 0;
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

    /* Anew after a pause of the screen's, or of the program's: the refreshes
     * go on while it loads. */
    if (!p->running || step > FRAMEGEN_PACE_BREAK || step <= 0.0 || newest < p->newest ||
        newest > p->newest + FRAMEGEN_PACE_BREAK)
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
        if (off > (p->held > 1 ? FRAMEGEN_PACE_HITCH : FRAMEGEN_PACE_ADRIFT) * period)
            p->clock += off - FRAMEGEN_PACE_LEFT * period;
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

/* The program waits for a picture, and nothing holds it but the frames kept for
 * later: the clock goes on to the next of them, for this refresh and from here
 * on. */
static inline double framegen_pace_hurry( struct framegen_pace *p, double next )
{
    if (p->clock < next) p->clock = next;
    return p->clock;
}

/* A refresh went without a picture, and what is shown from here on is so much
 * sooner on the screen: the clock takes that up at once. */
static inline void framegen_pace_slip( struct framegen_pace *p, double by )
{
    if (p->running) p->clock -= by;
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

static inline void framegen_ahead_restart( struct framegen_ahead *a )
{
    memset( a, 0, sizeof(*a) );
    a->lead = FRAMEGEN_AHEAD_FIRST;
}

/* The picture for the refresh at vsync is about to be made, and the screen
 * still has the image for it: whether the refresh goes without. The image is
 * for the next one then. */
static inline int framegen_ahead_let_go( struct framegen_ahead *a, double vsync )
{
    if (a->stuck < FRAMEGEN_AHEAD_STUCK || vsync < a->again) return 0;
    /* Next to nothing to gain. */
    if (a->lead >= FRAMEGEN_AHEAD_MOST * a->period) return 0;
    if (!a->wait || a->lasted >= FRAMEGEN_AHEAD_LASTED) a->wait *= 0.5;
    else
    {
        /* The lead follows at once. */
        a->more += FRAMEGEN_AHEAD_MORE;
        a->lead += FRAMEGEN_AHEAD_MORE;
        if (a->lead > FRAMEGEN_AHEAD_MOST * a->period) a->lead = FRAMEGEN_AHEAD_MOST * a->period;
        a->wait *= 2.0;
    }
    if (a->wait < FRAMEGEN_AHEAD_SOON) a->wait = FRAMEGEN_AHEAD_SOON;
    if (a->wait > FRAMEGEN_AHEAD_SELDOM) a->wait = FRAMEGEN_AHEAD_SELDOM;
    a->again = vsync + a->wait;
    a->stuck = a->lasted = 0;
    a->lasting = 1;
    return 1;
}

/* The program has done something else for a while: how long that lasted before
 * says nothing about what comes now. */
static inline void framegen_ahead_forget( struct framegen_ahead *a )
{
    a->again = a->wait = 0.0;
}

/* The picture for the refresh at vsync, which was to be begun at woke, was done
 * at ended. busy: the screen still had the image for it then, and woke is when
 * it came back. */
static inline void framegen_ahead_done( struct framegen_ahead *a, double woke, double ended, double vsync, double period,
                                        int busy )
{
    double lead = 0.0, longest = 0.0, time = ended - woke, *took;
    unsigned int i, part;

    a->period = period;
    if (a->watched && busy)
    {
        a->slipped[a->part]++;
        a->watched = 0;
    }
    else if (a->watched) a->watched--;
    if (busy)
    {
        /* What it takes is worth knowing, but not when it was done. */
        a->stuck++;
        a->lasting = 0;
        if (time > FRAMEGEN_AHEAD_MOST * period) time = FRAMEGEN_AHEAD_MOST * period;
    }
    else a->stuck = 0;
    if (a->lasting) a->lasted++;
    a->more = a->more > FRAMEGEN_AHEAD_BACK ? a->more - FRAMEGEN_AHEAD_BACK : 0.0;
    if (!busy && ended > vsync)
    {
        part = ended - vsync < period ? (unsigned int)(4.0 * (ended - vsync) / period) : FRAMEGEN_AHEAD_PARTS - 1;
        a->late[part]++;
        if (!a->watched || part > a->part) a->part = part;
        a->watched = FRAMEGEN_AHEAD_WATCHED;
    }
    took = a->took[a->pictures / FRAMEGEN_AHEAD_PICTURES % FRAMEGEN_AHEAD_TIMES];
    if (!(a->pictures++ % FRAMEGEN_AHEAD_PICTURES)) took[0] = took[1] = 0.0;
    if (time > took[1] && time <= FRAMEGEN_AHEAD_MOST * period)
    {
        took[1] = time < took[0] ? time : took[0];
        if (time > took[0]) took[0] = time;
    }
    /* The second longest of them all. */
    for (i = 0; i < 2 * FRAMEGEN_AHEAD_TIMES; i++)
    {
        time = a->took[i / 2][i % 2];
        if (time > longest)
        {
            lead = longest;
            longest = time;
        }
        else if (time > lead) lead = time;
    }
    lead += FRAMEGEN_AHEAD_SPARE + a->more;
    if (lead > FRAMEGEN_AHEAD_MOST * period) lead = FRAMEGEN_AHEAD_MOST * period;
    if (lead < FRAMEGEN_AHEAD_LEAST) lead = FRAMEGEN_AHEAD_LEAST;
    a->lead = lead < a->lead - FRAMEGEN_AHEAD_LESS ? a->lead - FRAMEGEN_AHEAD_LESS : lead;
}

/* Whether frames are made for a program this fast, on a screen that refreshes
 * every period. Asked at each frame. */
static inline int framegen_pace_making( struct framegen_pace *p, double period )
{
    const double since = p->at - p->looked;

    p->looked = p->at;
    if (!p->interval || since <= 0.0) return p->making;     /* the first one, or that again */
    p->slow = p->interval > FRAMEGEN_PACE_ON * period ? p->slow + since : 0.0;
    if (!p->making)
    {
        if (p->slow < FRAMEGEN_PACE_SLOW) return 0;
        if (p->wait && p->at - p->ended < FRAMEGEN_PACE_SOON * p->wait) p->wait *= 2.0;
        else p->wait = FRAMEGEN_PACE_CALM;
        if (p->wait > FRAMEGEN_PACE_CALMEST) p->wait = FRAMEGEN_PACE_CALMEST;
        p->calm = 0.0;
        return p->making = 1;
    }
    p->calm += p->interval < FRAMEGEN_PACE_OFF * period ? since : -FRAMEGEN_PACE_CALMLESS * since;
    if (p->calm < 0.0 || p->slow >= FRAMEGEN_PACE_SLOW) p->calm = 0.0;
    if (p->calm < p->wait) return 1;
    p->ended = p->at;
    p->slow = 0.0;
    return p->making = 0;
}

#endif
