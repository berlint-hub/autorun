/* Copyright 2026 Wine-NX contributors. LGPL-2.1-or-later.
 *
 * When a program's next frame may begin while its frames go through framegen.c:
 * as late as it is still in time, so that what the player pressed is as new as
 * it can be in what is shown. low_latency.h does the same for a program whose
 * frames go to the screen themselves. Pure, so tests/framegen_turn.c runs it on
 * a computer.
 *
 * Why: a program that is let go on as soon as it has handed a frame over is
 * ahead of the GPU by as many frames as there are pictures for it to draw in.
 * Prey was: it had been slower for a moment, five frames waited for the GPU,
 * and from then on it began one at each refresh and the GPU, which had 98 % to
 * do, finished one. Nothing ever took the five away, and the picture was 90 to
 * 110 ms behind for as long as the scene lasted. A program that is held to the
 * screen's refreshes, at 60 frames a second or at half of that, began its
 * frames at whatever time in a refresh it had begun the first one: they were
 * ready anywhere from just before the pictures' thread looked for them to just
 * after it, and waited up to a whole refresh there. And one whose frames are
 * shown as they come had one more of them wait after each that was late, up to
 * three, and never one less.
 *
 * How:
 * - The GPU (framegen_turn_gpu). When it will be done with all that it has been
 *   given is known from when it was with the frames before and its time for
 *   one. The next frame begins just so long before that as the program takes
 *   to hand one over, but for the slowest twentieth, and a little earlier. It
 *   arrives as the GPU runs out of work: any earlier it would have waited, any
 *   later the GPU, and that is the program's rate. When the GPU did wait for a
 *   program that had been held, the next frames begin that much earlier, and
 *   the extra goes again little by little. A driver may take a frame on from a
 *   thread of its own: one on its way there counts as handed over by now
 *   (framegen_turn_under_way).
 * - The screen (framegen_turn_next). The turns of a program that is held to
 *   refreshes are so many of them apart. While others are made between its
 *   frames they move, a little each time, to where its frames are ready just
 *   before they are looked for: all but the slowest one of the last few seconds,
 *   and those that are late by so much that no turn is early enough. The GPU has
 *   nothing else to do then when the picture is begun, and that is done sooner
 *   too.
 * - Where the frames are shown as they come, one at each refresh, each waits
 *   for its own. The turns move on by what even the one that waited least of the
 *   last eight seconds could have come later, be that more than a refresh. A
 *   frame that comes too late has the one before it shown twice, and those after
 *   it wait longer than they did: that is kept for as long, as what may hide the
 *   next one of a program that has many.
 * When a frame was ready the GPU's own clock says.
 *
 * All times are in milliseconds.
 */
#ifndef WINE_NX_FRAMEGEN_TURN_H
#define WINE_NX_FRAMEGEN_TURN_H

#include <math.h>
#include <stdint.h>
#include <string.h>

#define FRAMEGEN_TURN_SPENT     64      /* the program's frames whose time counts, */
#define FRAMEGEN_TURN_SLOWEST   4       /* and of them, how many may take longer than what is left for one */
#define FRAMEGEN_TURN_EARLY     2.0     /* begun so much earlier than has to be, for the GPU */
#define FRAMEGEN_TURN_EARLIEST  40.0    /* and at most so much more, when the GPU had to wait: */
#define FRAMEGEN_TURN_LEARN     4.0     /* this much for one frame, */
#define FRAMEGEN_TURN_FORGET    0.99    /* and less each frame */
#define FRAMEGEN_TURN_EACH      0.2     /* of what the GPU's time for a frame was off by, how much it follows */
#define FRAMEGEN_TURN_PAUSE     250.0   /* longer than this without one: begin anew */
#define FRAMEGEN_TURN_FRAMES    32      /* frames that say when they are ready: this many, */
#define FRAMEGEN_TURN_TIMES     8       /* times this; */
#define FRAMEGEN_TURN_WAITS     64      /* and of those shown as they come */
#define FRAMEGEN_TURN_MARGIN    1.0     /* ready so long before they are looked for */
#define FRAMEGEN_TURN_LATE      0.45    /* of a refresh: later than the others by more, and it does not count */
#define FRAMEGEN_TURN_KNOWN     8       /* frames before the turns move */
#define FRAMEGEN_TURN_LATER     0.25    /* a turn moves by at most this much, */
#define FRAMEGEN_TURN_SOONER    1.0     /* or by this when frames are too late, */
#define FRAMEGEN_TURN_ANEW      2.0     /* or by this, either way, where the turns began anew: */
#define FRAMEGEN_TURN_QUICK     8       /* for so many */
#define FRAMEGEN_TURN_COUNTED   64      /* times it is looked how many frames are on their way, before some are forgotten */

struct framegen_turn
{
    /* the program's thread */
    double began;               /* went on with a frame then, 0 when that is not known */
    double spent[FRAMEGEN_TURN_SPENT];      /* from there to the next time it asked, for the last frames */
    unsigned int spents;
    /* the GPU */
    double each;                /* its time for a frame; 0 while unknown */
    double done;                /* when it was done with the latest it is done with */
    double early;               /* frames begin so much earlier, as it had to wait */
    unsigned int held;          /* so many frames are left that may be from turns that were held for it */
    int64_t apart[2];           /* the fewest more that were begun than handed over, lately and before that */
    unsigned int counted;
    /* the screen */
    double turn;                /* the program's latest: in step with the refreshes, whenever it did go on; */
    double phase;               /* and so long after one */
    unsigned int quick;         /* so many more may move by a lot */
    double middle;              /* from a turn until its frame is ready, but for whole refreshes */
    double late[FRAMEGEN_TURN_TIMES][2];    /* the two latest of as many frames each, */
    unsigned int readies;
    /* frames shown as they come */
    double moved;               /* how much later all the turns are than they began */
    double least[FRAMEGEN_TURN_TIMES];      /* the least one waited of as many frames each, and moved then */
    unsigned int waits;
    int nothing;                /* there was no new one for the latest refresh */
};

static inline void framegen_turn_restart( struct framegen_turn *t )
{
    memset( t, 0, sizeof(*t) );
}

/* off, but for whole periods, as near to 0 as can be. */
static inline double framegen_turn_wrap( double off, double period )
{
    return off - period * floor( off / period + 0.5 );
}

/* The program's thread has handed a frame over and asks when it may go on. */
static inline void framegen_turn_asked( struct framegen_turn *t, double now )
{
    const double spent = now - t->began;

    if (!t->began || spent < 0.0 || spent > FRAMEGEN_TURN_PAUSE) t->spents = 0;
    else
    {
        t->spent[t->spents++ % FRAMEGEN_TURN_SPENT] = spent;
        if (t->spents == 2 * FRAMEGEN_TURN_SPENT) t->spents = FRAMEGEN_TURN_SPENT;
    }
}

/* It goes on, at that time. held: later than it would have without the GPU. */
static inline void framegen_turn_goes( struct framegen_turn *t, double at, int held )
{
    t->began = at;
    if (held) t->held = 4;
}

/* What the program takes for a frame, but for the slowest. */
static inline double framegen_turn_spends( const struct framegen_turn *t )
{
    double most[FRAMEGEN_TURN_SLOWEST];
    unsigned int count = t->spents < FRAMEGEN_TURN_SPENT ? t->spents : FRAMEGEN_TURN_SPENT, kept = 0, i, k;

    if (!count) return FRAMEGEN_TURN_PAUSE;
    for (i = 0; i < count; i++)
    {
        double spent = t->spent[i];

        for (k = 0; k < kept; k++)
            if (spent > most[k])
            {
                double less = most[k];

                most[k] = spent;
                spent = less;
            }
        if (kept < FRAMEGEN_TURN_SLOWEST) most[kept++] = spent;
    }
    return most[kept - 1];
}

/* It is not known any more when the GPU was done with anything. */
static inline void framegen_turn_unknown( struct framegen_turn *t )
{
    t->each = t->done = t->early = 0.0;
    t->held = t->readies = t->waits = 0;
    t->nothing = 0;
}

/* How many of the frames the program has drawn, begun of them, are still on
 * their way to being handed over, as handed of them have been: the latest, or
 * none. A frame that was never to be shown, or a turn that was none of a
 * frame's, leaves the two one further apart for good, so it goes by the fewest
 * there were between them lately. */
static inline unsigned int framegen_turn_under_way( struct framegen_turn *t, int64_t begun, int64_t handed )
{
    const int64_t apart = begun - handed;

    if (!(t->counted % FRAMEGEN_TURN_COUNTED))
    {
        t->apart[1] = t->counted ? t->apart[0] : apart;
        t->apart[0] = apart;
    }
    else if (apart < t->apart[0]) t->apart[0] = apart;
    if (++t->counted == 2 * FRAMEGEN_TURN_COUNTED) t->counted = FRAMEGEN_TURN_COUNTED;
    return apart > t->apart[0] || apart > t->apart[1];
}

/* The GPU was done at that time with a frame that was handed over at handed.
 * In order. */
static inline void framegen_turn_done( struct framegen_turn *t, double handed, double done )
{
    const double from = t->done > handed ? t->done : handed;

    if (done - t->done > FRAMEGEN_TURN_PAUSE) t->each = t->early = 0.0;
    if (done > from && done - from < FRAMEGEN_TURN_PAUSE)
        t->each += (t->each ? FRAMEGEN_TURN_EACH : 1.0) * (done - from - t->each);
    t->early *= FRAMEGEN_TURN_FORGET;
    if (t->held)
    {
        t->held--;
        /* It had been out of work until that one came. */
        if (t->done && handed > t->done)
            t->early += handed - t->done < FRAMEGEN_TURN_LEARN ? handed - t->done : FRAMEGEN_TURN_LEARN;
        if (t->early > FRAMEGEN_TURN_EARLIEST) t->early = FRAMEGEN_TURN_EARLIEST;
    }
    if (done > t->done) t->done = done;
}

/* Until when the program's next frame is to wait for the GPU, which still has
 * left frames to do, handed over at those times: now or earlier when it need
 * not. */
static inline double framegen_turn_gpu( const struct framegen_turn *t, double now, const double *handed, unsigned int left )
{
    double done = t->done;
    unsigned int i;

    if (!left || !t->each) return now;
    for (i = 0; i < left; i++)
    {
        done = (done > handed[i] ? done : handed[i]) + t->each;
        /* It should have been by now. */
        if (done < now) done = now;
    }
    return done - framegen_turn_spends( t ) - FRAMEGEN_TURN_EARLY - t->early;
}

/* A frame was ready so long after its turn. */
static inline void framegen_turn_ready( struct framegen_turn *t, double took, double period )
{
    double off, *late;

    if (t->readies) off = framegen_turn_wrap( took - t->middle, period );
    else
    {
        t->middle = framegen_turn_wrap( took, period );
        off = 0.0;
    }
    late = t->late[t->readies / FRAMEGEN_TURN_FRAMES % FRAMEGEN_TURN_TIMES];
    if (!(t->readies % FRAMEGEN_TURN_FRAMES)) late[0] = late[1] = t->middle - period;
    if (++t->readies == 2 * FRAMEGEN_TURN_FRAMES * FRAMEGEN_TURN_TIMES) t->readies = FRAMEGEN_TURN_FRAMES * FRAMEGEN_TURN_TIMES;
    if (off < FRAMEGEN_TURN_LATE * period)
    {
        const double at = t->middle + off;

        if (at > late[0]) late[1] = late[0], late[0] = at;
        else if (at > late[1]) late[1] = at;
    }
    t->middle += (t->readies < 2 * FRAMEGEN_TURN_KNOWN ? 0.3 : 0.08) * off;
}

/* From a turn until its frame is ready but for whole refreshes, for the second
 * slowest of them. */
static inline double framegen_turn_takes( const struct framegen_turn *t, double period )
{
    unsigned int i, times = (t->readies + FRAMEGEN_TURN_FRAMES - 1) / FRAMEGEN_TURN_FRAMES;
    double latest = 0.0, second = 0.0, off;

    if (times > FRAMEGEN_TURN_TIMES) times = FRAMEGEN_TURN_TIMES;
    for (i = 0; i < 2 * times; i++)
    {
        off = t->late[i / 2][i % 2] - t->middle;
        if (off >= 0.5 * period || off <= second) continue;
        if (off > latest) second = latest, latest = off;
        else second = off;
    }
    return t->middle + second;
}

/* By how much the next turn moves while other frames are made between the
 * program's. looks: so long after a refresh is chosen what it shows. */
static inline double framegen_turn_step( struct framegen_turn *t, double looks, double period )
{
    double off, later = FRAMEGEN_TURN_LATER, sooner = FRAMEGEN_TURN_SOONER;

    if (t->readies < FRAMEGEN_TURN_KNOWN) return 0.0;
    if (t->quick)
    {
        t->quick--;
        later = sooner = FRAMEGEN_TURN_ANEW;
    }
    off = framegen_turn_wrap( looks - FRAMEGEN_TURN_MARGIN - framegen_turn_takes( t, period ) - t->phase, period );
    return off > later ? later : off < -sooner ? -sooner : off;
}

/* A refresh shows the frame before it again: the next one is late. */
static inline void framegen_turn_nothing( struct framegen_turn *t )
{
    t->nothing = 1;
}

/* A frame that is shown as it came is, now that it had waited so long; when its
 * turn was, all had moved by that much. */
static inline void framegen_turn_waited( struct framegen_turn *t, double waited, double moved )
{
    double *least = &t->least[t->waits / FRAMEGEN_TURN_WAITS % FRAMEGEN_TURN_TIMES];

    if (t->nothing) waited = 0.0;
    t->nothing = 0;
    if (!(t->waits % FRAMEGEN_TURN_WAITS) || waited + moved < *least) *least = waited + moved;
    if (++t->waits == 2 * FRAMEGEN_TURN_WAITS * FRAMEGEN_TURN_TIMES) t->waits = FRAMEGEN_TURN_WAITS * FRAMEGEN_TURN_TIMES;
}

/* By how much the next turn moves while they are. */
static inline double framegen_turn_later( const struct framegen_turn *t )
{
    unsigned int i, times = (t->waits + FRAMEGEN_TURN_WAITS - 1) / FRAMEGEN_TURN_WAITS;
    double least = 1e9;

    if (t->waits < FRAMEGEN_TURN_WAITS) return 0.0;
    if (times > FRAMEGEN_TURN_TIMES) times = FRAMEGEN_TURN_TIMES;
    for (i = 0; i < times; i++) if (t->least[i] < least) least = t->least[i];
    least -= t->moved + FRAMEGEN_TURN_MARGIN;
    return least <= 0.0 ? 0.0 : least < FRAMEGEN_TURN_LATER ? least : FRAMEGEN_TURN_LATER;
}

/* It is shown from now on what was made, or no more: how long frames waited says nothing any more. */
static inline void framegen_turn_switched( struct framegen_turn *t )
{
    t->waits = 0;
    t->nothing = 0;
}

/* When the program may go on with another frame, which asks for it now: held to
 * every stride-th refresh, of which one was at vsync, period apart. A frame that
 * was a little late leaves the next one that much less. moves: they may move. */
static inline double framegen_turn_next( struct framegen_turn *t, double now, double vsync, double period, int stride,
                                         int moves, int making, double looks )
{
    double at, by;

    if (!stride || period <= 0.0) return now;
    if (t->turn)
    {
        at = t->turn + stride * period;
        at = vsync + t->phase + floor( (at - vsync - t->phase) / period + 0.5 ) * period;
        /* Not for a program that is as fast as it can be: it does not wait for
         * its turn, and would have to now and then for the sake of that. */
        if (moves && framegen_turn_spends( t ) < stride * period)
        {
            by = making ? framegen_turn_step( t, looks, period ) : framegen_turn_later( t );
            t->phase += by;
            t->moved += by;
            at += by;
        }
        if (now < at + 0.75 * period && at < now + (stride + 0.5) * period)
        {
            t->turn = at;
            return at > now ? at : now;
        }
    }
    t->turn = now;
    t->phase = now - vsync - floor( (now - vsync) / period ) * period;
    t->quick = FRAMEGEN_TURN_QUICK;
    return now;
}

#endif
