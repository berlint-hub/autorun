/* Copyright 2026 Wine-NX contributors. LGPL-2.1-or-later.
 *
 * How far a game's world goes from one of its frames to the next, while frames
 * are generated between them (framegen.c). Pure, so tests/framegen_pace.c runs
 * it on a computer.
 *
 * Why: framegen_pace.h takes a frame to show the world as it was when the game
 * began it, so that frames as far apart as their moments make an even motion.
 * The world of some games goes in steps of its own, though: id Tech 4's (Doom
 * 3, Prey, Quake 4) in tics of 16 ms, view and all; others' in 60ths or 50ths
 * of a second. Each frame shows the last tic there was. At 47 frames a second
 * the world goes on by 16 ms from one frame to the next, then by 32, while the
 * frames themselves come evenly: shown as they come, everything moves by a
 * quarter less than it should, then by half as much again, many times a second.
 *
 * How: the search for motion knows (tools/framegen/pace.comp). It says how many
 * times as far things went as in the pair of frames before: as often as one step
 * is of one tic and the next of two, that is about twice as far. Which steps the
 * last frames made is the way through them that costs the least, where a step
 * costs that does not agree with
 * - when the frame was handed over: anywhere within the tic after the one it
 *   shows costs nothing, as that is how a frame and the tics fall together;
 * - how much further things went, but for what they lean to: what comes nearer
 *   goes further each time without any more time having passed.
 * That is worked out for each kind of tics there is (framegen_tics_long), and
 * one of them has to fit well, much better than the frames' own moments, and
 * than the other kinds. A camera that turns faster or slower for a moment does
 * not look like that for long, nor does a game whose world goes on by just the
 * time between its frames. Until then, and where nothing moves, the frames keep
 * the moments they have.
 *
 * All times are in milliseconds.
 */
#ifndef WINE_NX_FRAMEGEN_TICS_H
#define WINE_NX_FRAMEGEN_TICS_H

#include <math.h>
#include <string.h>

#define FRAMEGEN_TICS_KINDS     3
#define FRAMEGEN_TICS_MOST      6       /* from one frame to the next */
#define FRAMEGEN_TICS_EARLY     2.0     /* handed over so far outside of its tic, a frame costs 1; */
#define FRAMEGEN_TICS_OFF       0.35    /* and one that went so much further or less far, as log2, too, */
#define FRAMEGEN_TICS_WILD      4.0     /* but at most this: the game's camera does as it likes */
#define FRAMEGEN_TICS_FADE      0.9     /* what a cost still counts a frame later */
#define FRAMEGEN_TICS_PULL      0.03    /* how much of what a frame is off its tic's middle the tics follow */
#define FRAMEGEN_TICS_LEAN      0.08    /* the same for what the motion leans to */
#define FRAMEGEN_TICS_FRAMES    24      /* the frames the averages are over, */
#define FRAMEGEN_TICS_LASTING   64      /* and the one that tells the kinds from each other */
#define FRAMEGEN_TICS_ENOUGH    16      /* that have to have told something */
#define FRAMEGEN_TICS_SEEN      8       /* one of the last so many of them, */
#define FRAMEGEN_TICS_LOST      120     /* and later one of so many */

/* The averages it takes, and the ones it ends at. */
#define FRAMEGEN_TICS_UNEVEN    0.09    /* how far the frames' own moments are off: a third of a doubling, squared */
#define FRAMEGEN_TICS_EVEN      0.04
#define FRAMEGEN_TICS_FIT       0.18    /* the tics' steps at most so much of that */
#define FRAMEGEN_TICS_MISFIT    0.4
#define FRAMEGEN_TICS_COST      0.6     /* and what the frames cost */
#define FRAMEGEN_TICS_COSTLY    1.2
#define FRAMEGEN_TICS_OTHERS    0.6     /* of what they do with the next best kind */

struct framegen_tics
{
    /* For each number of tics the latest frame may be after the one before: */
    struct
    {
        double cost;        /* of the best way there, over that of the best of all */
        double moment;      /* the frame's on it, and */
        double lean;        /* how much further than by their steps things went */
    } way[FRAMEGEN_TICS_MOST + 1];
    unsigned int best;
    double off;             /* how far its steps are from what the search saw; squared, and evened */
    double cost;            /* what a frame costs on it, evened */
};

struct framegen_world
{
    struct framegen_tics tics[FRAMEGEN_TICS_KINDS];
    int kind;               /* the world goes in these, plus one; 0 while it does not, or nobody can tell */
    double at;              /* when the latest frame was handed over; */
    double stamp, apart;    /* its moment, evened, and how long after the one before; */
    double moment;          /* and the one it was given */
    double off, lean;       /* as the tics', for the evened moments */
    unsigned int frames;    /* in a row */
    unsigned int told;      /* those the search could say something of; since the last of them */
    unsigned int untold;
};

static inline void framegen_world_restart( struct framegen_world *w )
{
    memset( w, 0, sizeof(*w) );
}

static inline double framegen_tics_long( unsigned int kind )
{
    return kind == 2 ? 1000.0 / 50.0 : kind ? 1000.0 / 60.0 : 16.0;
}

static inline double framegen_tics_within( double value, double most )
{
    return value > most ? most : value < -most ? -most : value;
}

/* A frame, with tics this long. */
static inline void framegen_tics_frame( struct framegen_tics *tics, double tic, double at, int told, double further,
                                        double share, double lasting )
{
    static const double doubled[FRAMEGEN_TICS_MOST + 1] = { 0.0, 0.0, 1.0, 1.584963, 2.0, 2.321928, 2.584963 };
    const struct framegen_tics was = *tics;
    double cost, least, best = 0.0, off, out, best_off = 0.0;
    unsigned int steps, before, from;

    for (steps = 1; steps <= FRAMEGEN_TICS_MOST; steps++)
    {
        for (before = from = 1, least = 0.0; before <= FRAMEGEN_TICS_MOST; before++)
        {
            cost = FRAMEGEN_TICS_FADE * was.way[before].cost;
            out = (fabs( at - was.way[before].moment - steps * tic ) - 0.5 * tic) / FRAMEGEN_TICS_EARLY;
            if (out > 0.0) cost += out * out;
            if (told)
            {
                off = (further - was.way[before].lean - doubled[steps] + doubled[before]) / FRAMEGEN_TICS_OFF;
                cost += off * off < FRAMEGEN_TICS_WILD ? off * off : FRAMEGEN_TICS_WILD;
            }
            if (before > 1 && cost >= least) continue;
            least = cost;
            from = before;
        }
        off = told ? further - was.way[from].lean - doubled[steps] + doubled[from] : 0.0;
        tics->way[steps].cost = least;
        tics->way[steps].moment = was.way[from].moment + steps * tic;
        tics->way[steps].moment += FRAMEGEN_TICS_PULL * framegen_tics_within( at - tics->way[steps].moment, 0.5 * tic );
        tics->way[steps].lean = was.way[from].lean + FRAMEGEN_TICS_LEAN * framegen_tics_within( off, 0.4 );
        if (steps > 1 && least >= best) continue;
        best = least;
        best_off = framegen_tics_within( off, 1.0 );
        tics->best = steps;
    }
    for (steps = 1; steps <= FRAMEGEN_TICS_MOST; steps++) tics->way[steps].cost -= best;
    if (!told) return;
    tics->off += share * (best_off * best_off - tics->off);
    tics->cost += lasting * (best - tics->cost);
}

/* The kind of tics that fits best, whether it fits or not. */
static inline unsigned int framegen_world_likely( const struct framegen_world *w )
{
    unsigned int i, kind = 0;

    for (i = 1; i < FRAMEGEN_TICS_KINDS; i++) if (w->tics[i].cost < w->tics[kind].cost) kind = i;
    return kind;
}

/* A frame that was handed over at that time, whose moment is stamp by that; told:
 * whether the search could say how far things went in it, further: log2 of how
 * many times as far as in the one before. All frames, in order. Returns its
 * moment by the world's tics, if it goes in any and the frames are to follow
 * them; else stamp. */
static inline double framegen_world_frame( struct framegen_world *w, double at, double stamp, int told, double further,
                                           int follow )
{
    const double since = at - w->at, apart = stamp - w->stamp;
    const struct framegen_tics *tics;
    double moment = stamp, off, share, lasting, next = 1e9;
    unsigned int i, steps, kind;
    int fits;

    if (!w->frames || since <= 0.0 || since > FRAMEGEN_TICS_MOST * framegen_tics_long( 0 ))
    {
        /* The tics are anywhere now; what is known of the game stays. */
        for (i = 0; i < FRAMEGEN_TICS_KINDS; i++)
            for (steps = 1; steps <= FRAMEGEN_TICS_MOST; steps++)
            {
                w->tics[i].way[steps].cost = 0.0;
                w->tics[i].way[steps].moment = at;
            }
        w->frames = 0;
    }
    else
    {
        told = told && w->frames > 1 && w->apart > 0.0;
        w->untold = told ? 0 : w->untold + 1;
        w->told += told;
        share = 1.0 / (w->told < FRAMEGEN_TICS_FRAMES ? w->told + 1 : FRAMEGEN_TICS_FRAMES);
        lasting = 1.0 / (w->told < FRAMEGEN_TICS_LASTING ? w->told + 1 : FRAMEGEN_TICS_LASTING);
        if (told)
        {
            off = framegen_tics_within( further - w->lean - log2( apart / w->apart ), 1.5 );
            w->lean += FRAMEGEN_TICS_LEAN * off;
            w->off += share * (off * off - w->off);
        }
        for (i = 0; i < FRAMEGEN_TICS_KINDS; i++)
            framegen_tics_frame( &w->tics[i], framegen_tics_long( i ), at, told, further, share, lasting );
        kind = framegen_world_likely( w );
        for (i = 0; i < FRAMEGEN_TICS_KINDS; i++) if (i != kind && w->tics[i].cost < next) next = w->tics[i].cost;
        tics = &w->tics[kind];
        if (w->kind == (int)kind + 1)
            fits = w->untold <= FRAMEGEN_TICS_LOST && w->off >= FRAMEGEN_TICS_EVEN &&
                   tics->off <= FRAMEGEN_TICS_MISFIT * w->off && tics->cost <= FRAMEGEN_TICS_COSTLY;
        else
            fits = w->told >= FRAMEGEN_TICS_ENOUGH && w->untold <= FRAMEGEN_TICS_SEEN && w->off >= FRAMEGEN_TICS_UNEVEN &&
                   tics->off <= FRAMEGEN_TICS_FIT * w->off && tics->cost <= FRAMEGEN_TICS_COST &&
                   tics->cost <= FRAMEGEN_TICS_OTHERS * next;
        w->kind = fits ? (int)kind + 1 : 0;
        if (fits && follow) moment = tics->way[tics->best].moment;
    }
    /* Never back past the frame before. */
    if (w->frames++ && moment < w->moment + 1.0) moment = w->moment + 1.0;
    w->at = at;
    w->stamp = stamp;
    w->apart = apart > 1.0 ? apart : 1.0;
    w->moment = moment;
    return moment;
}

/* How much further than by the time that passed things go in the frames to come. */
static inline double framegen_world_lean( const struct framegen_world *w )
{
    const struct framegen_tics *tics = &w->tics[w->kind ? w->kind - 1 : 0];

    return w->kind ? tics->way[tics->best].lean : w->lean;
}

#endif
