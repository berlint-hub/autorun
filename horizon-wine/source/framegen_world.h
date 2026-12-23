/* Copyright 2026 Wine-NX contributors. LGPL-2.1-or-later.
 *
 * Which moment of its world each of a game's frames shows, while frames are
 * generated between them (framegen.c). Pure, so tests/framegen_pace.c runs it
 * on a computer.
 *
 * Why: made frames move as evenly as these moments are right. When a frame is
 * taken for one 20 ms after the one before it, and the game's world went on by
 * 36, everything goes at nearly twice its speed there and too slowly in the
 * next: the counter says 60 and the picture sways. When a frame is handed over
 * tells little of it. The processor and the driver's threads take an uneven
 * time first, and evening that out (framegen_pace.h) leaves what comes in
 * turns: frames handed over 10 and 46 ms apart, one after the other, of a world
 * that went on evenly all the while.
 *
 * What is known better:
 * - When the program's thread went on after a present, and began another frame:
 *   framegen.c is what lets it. Games ask for the time there, and their world
 *   goes on by as much as has passed since they last did. Which of them a frame
 *   shows is not certain, though. An engine that draws on one thread what
 *   another has worked out shows the one before, or the one before that; one
 *   that asks for the time at its end the one after.
 * - How many times as far as in the pair of frames before things went. The
 *   search for motion measures that (tools/framegen/pace.comp), to a few percent
 *   in most frames, but for what the player does with the camera in the
 *   meantime. It says nothing of when a frame was, and it adds up what it is
 *   wrong by; but as often as the frames' moments are wrong, it says so.
 *
 * How:
 * - Clocks. Each of the times a frame may be from is a clock of its own
 *   (framegen_clock): when it was handed over, evened, and four of the program's
 *   beginnings round it. One more is for programs that hold themselves to 30
 *   frames a second: they begin when their last frame's 33.3 ms are over, or
 *   later. Every frame costs something on each of them: how far the time that
 *   passed by it is from how far things went (framegen_world_cost). The one that
 *   costs clearly less than the clock in use is the one from then on.
 * - Tics. The world of some games goes in steps: id Tech 4's (Doom 3, Prey,
 *   Quake 4) in tics of 16 ms, view and all, others' in 60ths or 50ths of a
 *   second. A frame shows the last tic there was when it was begun: at 47
 *   frames a second the world goes on by 16 ms, then by 32, though the frames
 *   themselves come evenly. Where between two beginnings the tics fall is not
 *   known, so each of 32 places is tried, for each kind and each of the
 *   beginnings (framegen_tics). A step costs as above, and it costs something
 *   to have the tics move. The tics are taken for the world's once they cost
 *   much less than the best of the clocks.
 * - The two together. A clock that is right but for some unevenness of its own
 *   is evened by the motion: the filter (framegen_world_filter) knows a frame's
 *   moment from the last one's and how far things went, and from the clock, and
 *   believes each of them as much as it was right of late. Errors that take
 *   turns are the clock's: a moment too late makes one step too long and the
 *   next too short. The rest is the camera's.
 * - Things that come nearer go further each time without any more time having
 *   passed. That is known by and by, and left out (framegen_world_lean).
 * - From one clock to another a frame's moment goes on by the new one's step,
 *   so that nothing jumps, and then slowly to where the frames are handed over
 *   by and large: how far behind the screen's clock is (framegen_pace_refresh)
 *   is meant from there.
 *
 * All times are in milliseconds.
 */
#ifndef WINE_NX_FRAMEGEN_WORLD_H
#define WINE_NX_FRAMEGEN_WORLD_H

#include <math.h>
#include <string.h>

#define FRAMEGEN_WORLD_BEGUN    4       /* beginnings that may be a frame's: the one after its own, that, and two before */
#define FRAMEGEN_WORLD_CLOCKS   (1 + FRAMEGEN_WORLD_BEGUN + 1)
#define FRAMEGEN_WORLD_BREAK    250.0   /* no frame for this long: a load, or a pause */
#define FRAMEGEN_WORLD_LIMIT    (1000.0 / 30.0) /* what a program that holds itself waits for */
#define FRAMEGEN_WORLD_OFF      0.4     /* things went so much further, or less far, than the time says, as log2: half of */
#define FRAMEGEN_WORLD_FADE     0.992   /* what a frame costs at most, that is 1; and it is worth this much of it a frame later */
#define FRAMEGEN_WORLD_ENOUGH   12      /* frames that have told something, before anything is changed for it */
#define FRAMEGEN_WORLD_LESS     0.85    /* another clock costs this part, */
#define FRAMEGEN_WORLD_LESS_BY  0.6     /* and so much less than that */
#define FRAMEGEN_WORLD_FRAMES   64      /* that the errors are evened over */
#define FRAMEGEN_WORLD_GROW     0.06    /* how much of what things went too far the lean follows */
#define FRAMEGEN_WORLD_BACK     0.01    /* of the way to where the frames are handed over, a frame */

/* The filter: how uneven a camera is at least and at most, as log2, and what is
 * not believed: so many times as far off as it should be, squared, or a step so
 * much longer or shorter than the clock's, as log2. */
#define FRAMEGEN_WORLD_STEADY   0.06
#define FRAMEGEN_WORLD_WILD     0.3
#define FRAMEGEN_WORLD_BEYOND   12.0
#define FRAMEGEN_WORLD_FARTHEST 3.0

#define FRAMEGEN_TICS_KINDS     3
#define FRAMEGEN_TICS_PLACES    32      /* where they may fall, in each of them */
#define FRAMEGEN_TICS_MOST      7       /* from one frame to the next */
#define FRAMEGEN_TICS_MOVE      0.4f    /* what it costs them to be a place further, */
#define FRAMEGEN_TICS_JUMP      4.0f    /* or anywhere else; */
#define FRAMEGEN_TICS_WAIT      0.1f    /* and the program to wait for the next, when it has shown the last one already */
#define FRAMEGEN_TICS_ALIKE     0.4f    /* places that cost so little more are as good */
#define FRAMEGEN_TICS_FOLLOW    0.08    /* of the way to another place, a frame */
#define FRAMEGEN_TICS_PART      0.75    /* the world goes in them when they cost this part of the best clock, */
#define FRAMEGEN_TICS_LESS_BY   3.0     /* so much less, */
#define FRAMEGEN_TICS_LEAVE     1.0     /* until it is not even so much; */
#define FRAMEGEN_TICS_OTHERS    2.0     /* and others when those cost as much less than another clock has to, and this */

struct framegen_clock
{
    double moment;          /* the latest frame's; 0: not known */
    double apart, before;   /* how long after the one before, and that after the one before it; 0: not known, or a pause */
    double cost;            /* what the frames cost by it */
    double last;            /* how far off the latest was, as log2, */
    double off;             /* squared, evened, */
    double turns;           /* and times the one before, evened: above 0 when they take turns */
};

struct framegen_tics
{
    float cost[FRAMEGEN_TICS_PLACES];           /* of the best way there */
    int tic[FRAMEGEN_TICS_PLACES];              /* the latest frame's on it, counted since the clock's zero, */
    unsigned char steps[FRAMEGEN_TICS_PLACES];  /* so many after the one before */
    unsigned char best, before;                 /* the place they fall in, and the frame before's steps there */
    double off;
};

struct framegen_world
{
    struct framegen_clock clocks[FRAMEGEN_WORLD_CLOCKS];
    struct framegen_tics tics[FRAMEGEN_WORLD_BEGUN][FRAMEGEN_TICS_KINDS];
    unsigned int clock;     /* the one in use: 0 when a frame was handed over, then the beginnings, last the limit's */
    int kind;               /* or these tics, plus one; 0: not in any */
    unsigned int from;      /* by this beginning */
    double place;           /* where they fall, evened */
    double grows;           /* so much further things go for each ms that passes, as log2 */
    /* the filter's */
    int running;
    double shown, step;     /* the latest frame's moment, and log2 of what it is after the one before; */
    double doubt[3];        /* how uncertain: the moment, both together, and the step */
    /* the latest frame */
    double at;              /* handed over, */
    double moment;          /* the moment it was given, */
    double shift;           /* that much after the clock's; */
    double apart, before;   /* after the one before, and that after the one before it, by the clock */
    unsigned int mode;      /* what told it; 0: nothing did but the hand-over */
    unsigned int frames;    /* in a row */
    unsigned int told;      /* those the search could say something of */
};

static inline void framegen_world_restart( struct framegen_world *w )
{
    memset( w, 0, sizeof(*w) );
}

static inline double framegen_tics_long( unsigned int kind )
{
    return kind == 2 ? 1000.0 / 50.0 : kind ? 1000.0 / 60.0 : 16.0;
}

static inline double framegen_world_within( double value, double most )
{
    return value > most ? most : value < -most ? -most : value;
}

/* What a frame costs that things went so much further in than the time says. A
 * camera does as it likes at times, so no single one says much. */
static inline double framegen_world_cost( double off )
{
    return off * off / (off * off + FRAMEGEN_WORLD_OFF * FRAMEGEN_WORLD_OFF);
}

/* A frame, with tics this long, that was begun then. */
static inline void framegen_tics_frame( struct framegen_tics *t, double tic, double begun, int told, double further,
                                        double grows, int anew, double share )
{
    static const double doubled[FRAMEGEN_TICS_MOST + 1] = { 0.0, 0.0, 1.0, 1.584963, 2.0, 2.321928, 2.584963, 2.807355 };
    const int places = FRAMEGEN_TICS_PLACES, others = FRAMEGEN_TICS_PLACES - 1;
    const struct framegen_tics was = *t;
    const double part = begun / tic;
    const int whole = (int)floor( part );
    const float rest = (float)((part - whole) * places), fade = told ? (float)FRAMEGEN_WORLD_FADE : 1.0f;
    float costs[FRAMEGEN_TICS_MOST + 1][FRAMEGEN_TICS_MOST + 1], cost, best, least = 0.0f;
    int i, k, from, tics, steps, now, wide, most = 0;
    double off;

    for (i = 1; told && i <= FRAMEGEN_TICS_MOST; i++)
        for (k = 1; k <= FRAMEGEN_TICS_MOST; k++)
            costs[i][k] = (float)framegen_world_cost( further - grows * 0.5 * (i + k) * tic - doubled[i] + doubled[k] );
    for (i = 0; i < places; i++)
    {
        /* The last tic there was then, if they fall in this place. */
        now = whole - ((float)i > rest);
        best = 0.0f;
        for (k = 0; k < 4; k++)
        {
            /* as before, or in the place beside it, or in the best one of all */
            from = k == 3 ? was.best : (i + (k == 1) - (k == 2)) & others;
            tics = now - was.tic[from] + (i - from >= places / 2) - (i - from < -places / 2);
            if (anew) tics = 1;
            steps = tics < 1 ? 1 : tics > FRAMEGEN_TICS_MOST ? FRAMEGEN_TICS_MOST : tics;
            cost = fade * was.cost[from] + (k == 3 ? FRAMEGEN_TICS_JUMP : k ? FRAMEGEN_TICS_MOVE : 0.0f);
            if (tics < 1) cost += FRAMEGEN_TICS_WAIT * (float)(1 - tics);
            if (told && was.steps[from]) cost += costs[steps][was.steps[from]];
            if (k && cost >= best) continue;
            best = cost;
            t->tic[i] = tics < 1 ? now + 1 - tics : now;
            t->steps[i] = (unsigned char)steps;
        }
        t->cost[i] = best;
        if (!i || best < least) least = best;
    }
    /* Of the places that are as good, the one with the most of them round it. */
    for (i = 0; i < places; i++)
    {
        for (wide = 0; wide <= places / 2 && t->cost[(i - wide) & others] <= least + FRAMEGEN_TICS_ALIKE &&
                       t->cost[(i + wide) & others] <= least + FRAMEGEN_TICS_ALIKE; wide++) {}
        if (wide <= most) continue;
        most = wide;
        t->best = (unsigned char)i;
    }
    t->before = was.steps[was.best];
    if (!told || !t->before) return;
    steps = t->steps[t->best];
    off = further - grows * 0.5 * (steps + t->before) * tic - doubled[steps] + doubled[t->before];
    off = framegen_world_within( off, 1.0 );
    t->off += share * (off * off - t->off);
}

/* The frame's moment by a clock, evened by how far things went. */
static inline double framegen_world_filter( struct framegen_world *w, const struct framegen_clock *clock, int told,
                                            double further )
{
    const double ln2 = 0.693147, apart = clock->apart, turns = clock->turns > 0.0 ? clock->turns : 0.0;
    /* A clock's unevenness is in an error once, twice the other way in the one before, and once in that before it: a
     * product of two in turn has four times its square, and one's own square six. */
    const double uneven = (turns > 0.003 ? turns - 0.003 : 0.0) / 4.0 * apart * apart * ln2 * ln2;
    double camera = clock->off - 1.5 * turns, step, ms, slope, moment, both, rate, off, sum;

    if (camera < FRAMEGEN_WORLD_STEADY * FRAMEGEN_WORLD_STEADY) camera = FRAMEGEN_WORLD_STEADY * FRAMEGEN_WORLD_STEADY;
    if (camera > FRAMEGEN_WORLD_WILD * FRAMEGEN_WORLD_WILD) camera = FRAMEGEN_WORLD_WILD * FRAMEGEN_WORLD_WILD;
    if (!w->running || apart <= 0.0)
    {
        w->running = 1;
        w->step = log2( apart > 0.0 ? apart : 16.0 );
        w->doubt[0] = uneven;
        w->doubt[1] = 0.0;
        w->doubt[2] = 0.1;
        return w->shown = clock->moment;
    }
    /* As much later than the one before as things went further. */
    step = w->step + further - w->grows * 0.5 * (exp2( w->step ) + apart);
    ms = exp2( step );
    slope = ms * ln2;
    rate = w->doubt[2] + camera;
    both = w->doubt[1] + slope * rate;
    moment = w->doubt[0] + 2.0 * slope * w->doubt[1] + slope * slope * rate;
    off = clock->moment - w->shown - ms;
    sum = moment + uneven + 0.05;
    if (!told || off * off > FRAMEGEN_WORLD_BEYOND * sum || fabs( step - log2( apart ) ) > FRAMEGEN_WORLD_FARTHEST)
    {
        /* Nothing said that, or the camera went another way. The longer a step,
         * the less certain it is, so one that has got far off would be believed
         * and lead to one that is further off yet. */
        ms = apart;
        step = log2( ms );
        slope = ms * ln2;
        rate = 2.0 * uneven / (slope * slope) + 0.01;
        both = uneven / slope;
        moment = w->doubt[0] + 0.3 * uneven + 0.05;
        off = clock->moment - w->shown - ms;
        sum = moment + uneven + 0.05;
    }
    w->shown += ms + moment / sum * off;
    w->step = step + framegen_world_within( both / sum * off, 0.5 );
    w->doubt[0] = moment - moment / sum * moment;
    w->doubt[1] = both - moment / sum * both;
    w->doubt[2] = rate - both / sum * both;
    if (w->doubt[2] < 0.00001) w->doubt[2] = 0.00001;
    return w->shown;
}

/* The beginnings are counted anew: the one a frame is taken to be from is so many
 * further on from now on. What is known of each stays with it, so that nothing
 * jumps. Those that were none of a frame's before are as good as the one beside
 * them, and a little worse. */
static inline void framegen_world_recount( struct framegen_world *w, int further )
{
    const struct framegen_world was = *w;
    const int all = FRAMEGEN_WORLD_BEGUN, limit = FRAMEGEN_WORLD_CLOCKS - 1;
    unsigned int k, place;
    int i, old;

    if (!further) return;
    for (i = 0; i < all; i++)
    {
        old = i - further < 0 ? 0 : i - further >= all ? all - 1 : i - further;
        w->clocks[1 + i] = was.clocks[1 + old];
        memcpy( w->tics[i], was.tics[old], sizeof(w->tics[i]) );
        if (old == i - further) continue;
        w->clocks[1 + i].moment = w->clocks[1 + i].apart = 0.0;
        w->clocks[1 + i].cost += FRAMEGEN_TICS_JUMP;
        for (k = 0; k < FRAMEGEN_TICS_KINDS; k++)
            for (place = 0; place < FRAMEGEN_TICS_PLACES; place++) w->tics[i][k].cost[place] += FRAMEGEN_TICS_JUMP;
    }
    w->clocks[limit].moment = 0.0;      /* by a frame's own */
    if (w->clock && (int)w->clock < limit)
    {
        i = (int)w->clock + further;
        w->clock = i < 1 ? 1 : i > all ? all : i;
        if (i != (int)w->clock) w->running = 0;
    }
    i = (int)w->from + further;
    w->from = i < 0 ? 0 : i >= all ? all - 1 : i;
    /* and what told the latest frame, if that is among them still */
    if (w->mode > FRAMEGEN_WORLD_CLOCKS)
    {
        i = (int)(w->mode - FRAMEGEN_WORLD_CLOCKS - 1) / FRAMEGEN_TICS_KINDS + further;
        w->mode = i < 0 || i >= all ? 0 : w->mode + further * FRAMEGEN_TICS_KINDS;
    }
    else if (w->mode > 1)
    {
        i = (int)w->mode - 1 + further;
        w->mode = (int)w->mode > limit || i < 1 || i > all ? 0 : i + 1;
    }
}

/* A frame that was handed over at that time, whose moment is stamp by that;
 * begun: when the program began the one after it, itself, the one before and the
 * one before that, 0 where that is not known. told: whether the search could say
 * how far things went in it, further: log2 of how many times as far as in the
 * one before. All frames, in order. Returns its moment if the frames are to
 * follow the game's world, else stamp. */
static inline double framegen_world_frame( struct framegen_world *w, double at, double stamp,
                                           const double begun[FRAMEGEN_WORLD_BEGUN], int told, double further, int follow )
{
    const double since = at - w->at;
    const int anew = !w->frames || since <= 0.0 || since > FRAMEGEN_WORLD_BREAK;
    struct framegen_clock *clock = &w->clocks[FRAMEGEN_WORLD_CLOCKS - 1];
    struct framegen_tics *tics;
    double times[FRAMEGEN_WORLD_CLOCKS], share, off, apart, moment, step, tic, best = 1e9;
    unsigned int i, k, place, mode, best_from = 0, best_kind = 0;
    int known, joined;

    if (anew) w->frames = 0;        /* what is known of the game stays */
    told = told && w->frames > 1;
    w->told += told;
    share = 1.0 / (w->told < FRAMEGEN_WORLD_FRAMES ? w->told + 1 : FRAMEGEN_WORLD_FRAMES);

    times[0] = stamp;
    for (i = 0; i < FRAMEGEN_WORLD_BEGUN; i++) times[1 + i] = begun[i];
    /* It waits for as long after its last frame, but not when it is late. */
    apart = clock->moment + FRAMEGEN_WORLD_LIMIT - begun[1];
    times[i + 1] = begun[1] <= 0.0 || anew || apart < 0.0 ? begun[1] :
                   begun[1] + (apart < FRAMEGEN_WORLD_LIMIT ? apart : FRAMEGEN_WORLD_LIMIT);
    for (i = 0; i < FRAMEGEN_WORLD_CLOCKS; i++)
    {
        clock = &w->clocks[i];
        /* One that is not known for once: as if evenly handed over. */
        known = times[i] > 0.0;
        if (!known && !anew && clock->moment > 0.0) times[i] = clock->moment + w->clocks[0].apart;
        /* A pause is between two other frames by each of them. */
        apart = !anew && times[i] > 0.0 && clock->moment > 0.0 ? times[i] - clock->moment : 0.0;
        if (apart < 0.0 || apart > FRAMEGEN_WORLD_BREAK) apart = 0.0;
        else if (apart > 0.0 && apart < 1.0) apart = 1.0;
        off = 0.0;
        if (told && known && apart > 0.0 && clock->apart > 0.0)
        {
            off = further - w->grows * 0.5 * (apart + clock->apart) - log2( apart / clock->apart );
            clock->cost = FRAMEGEN_WORLD_FADE * clock->cost + framegen_world_cost( off );
            off = framegen_world_within( off, 1.0 );
            clock->off += share * (off * off - clock->off);
            clock->turns += share * (-off * clock->last - clock->turns);
        }
        else if (told) clock->cost = FRAMEGEN_WORLD_FADE * clock->cost + 1.0;
        clock->last = off;
        clock->before = clock->apart;
        clock->apart = apart;
        clock->moment = times[i];
    }
    for (i = 0; i < FRAMEGEN_WORLD_BEGUN; i++)
        for (k = 0; k < FRAMEGEN_TICS_KINDS; k++)
        {
            tics = &w->tics[i][k];
            known = begun[i] > 0.0;
            if (times[1 + i] > 0.0) framegen_tics_frame( tics, framegen_tics_long( k ), times[1 + i], told && known, further,
                                                         w->grows, w->clocks[1 + i].apart <= 0.0, share );
            for (place = 0; told && !known && place < FRAMEGEN_TICS_PLACES; place++)
                tics->cost[place] = (float)FRAMEGEN_WORLD_FADE * tics->cost[place] + 1.0f;
            if (tics->cost[tics->best] >= best) continue;
            best = tics->cost[tics->best];
            best_from = i;
            best_kind = k;
        }

    /* Which of them it is. */
    if (w->told >= FRAMEGEN_WORLD_ENOUGH)
    {
        for (i = 0; i < FRAMEGEN_WORLD_CLOCKS; i++)
        {
            if (i == w->clock || w->clocks[i].apart <= 0.0) continue;
            if (w->clocks[i].cost + FRAMEGEN_WORLD_LESS_BY >= FRAMEGEN_WORLD_LESS * w->clocks[w->clock].cost) continue;
            w->clock = i;
            w->running = 0;
        }
        off = w->clocks[w->clock].cost;
        if (w->kind)
        {
            tics = &w->tics[w->from][w->kind - 1];
            if (tics->cost[tics->best] > off - FRAMEGEN_TICS_LEAVE) w->kind = 0;
            else if (best + FRAMEGEN_TICS_OTHERS < FRAMEGEN_WORLD_LESS * tics->cost[tics->best])
            {
                w->kind = (int)best_kind + 1;
                w->from = best_from;
            }
        }
        else if (best < off - FRAMEGEN_TICS_LESS_BY && best < FRAMEGEN_TICS_PART * off)
        {
            w->kind = (int)best_kind + 1;
            w->from = best_from;
        }
    }

    clock = &w->clocks[w->clock];
    moment = stamp;
    joined = clock->apart > 0.0;
    step = clock->apart;
    off = clock->last;
    mode = 0;
    if (clock->moment > 0.0)
    {
        moment = framegen_world_filter( w, clock, told, further );
        mode = 1 + w->clock;
    }
    else w->running = 0;
    w->apart = clock->apart;
    w->before = clock->before;
    if (w->kind && w->clocks[1 + w->from].moment > 0.0)
    {
        tics = &w->tics[w->from][w->kind - 1];
        tic = framegen_tics_long( w->kind - 1 );
        mode = FRAMEGEN_WORLD_CLOCKS + w->from * FRAMEGEN_TICS_KINDS + (unsigned int)w->kind;
        apart = tic * tics->best / FRAMEGEN_TICS_PLACES - w->place;
        apart -= tic * floor( apart / tic + 0.5 );
        share = mode == w->mode ? FRAMEGEN_TICS_FOLLOW : 1.0;
        w->place += share * apart;
        moment = tic * (tics->tic[tics->best] + (double)tics->best / FRAMEGEN_TICS_PLACES) - (1.0 - share) * apart;
        w->apart = tic * tics->steps[tics->best];
        w->before = tic * tics->before;
        joined = w->clocks[1 + w->from].apart > 0.0;
        step = w->apart;
        off = told && w->before > 0.0 ? further - w->grows * 0.5 * (w->apart + w->before) - log2( w->apart / w->before ) : 0.0;
    }
    if (told && w->apart > 0.0 && w->before > 0.0)
    {
        w->grows += FRAMEGEN_WORLD_GROW * framegen_world_within( off, 0.4 ) / (0.5 * (w->apart + w->before));
        w->grows = framegen_world_within( w->grows, 0.03 );
    }

    if (!w->frames) w->shift = stamp - moment;
    else if (!joined) w->shift = w->moment + since - moment;
    else if (mode != w->mode) w->shift = w->moment + step - moment;
    else w->shift += FRAMEGEN_WORLD_BACK * (stamp - moment - w->shift);
    w->mode = mode;
    moment += w->shift;
    /* Wrong, wherever that is from. */
    if (fabs( moment - stamp ) > FRAMEGEN_WORLD_BREAK)
    {
        w->shift += stamp - moment;
        moment = stamp;
    }
    if (!follow) moment = stamp;
    /* Never back past the frame before. */
    if (w->frames++ && moment < w->moment + 1.0) moment = w->moment + 1.0;
    w->at = at;
    return w->moment = moment;
}

/* How much further than by the time that passed things go in the frames to come. */
static inline double framegen_world_lean( const struct framegen_world *w )
{
    return w->grows * 0.5 * (w->apart + w->before);
}

/* The tics that fit best, whether they are the world's or not. */
static inline const struct framegen_tics *framegen_world_likely( const struct framegen_world *w, unsigned int *kind )
{
    const struct framegen_tics *best = &w->tics[0][0], *tics;
    unsigned int i, k;

    *kind = 0;
    for (i = 0; i < FRAMEGEN_WORLD_BEGUN; i++)
        for (k = 0; k < FRAMEGEN_TICS_KINDS; k++)
        {
            tics = &w->tics[i][k];
            if (tics->cost[tics->best] >= best->cost[best->best]) continue;
            best = tics;
            *kind = k;
        }
    return best;
}

#endif
