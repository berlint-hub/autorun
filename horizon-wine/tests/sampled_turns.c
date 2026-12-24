/* Copyright 2026 Wine-NX contributors. LGPL-2.1-or-later.
 *
 * The turns the profiler's sampler gives out (source/sampled_turns.h) on one
 * core of the Switch's, played in steps of 5 us by the kernel's rules:
 *  - a thread that is woken, or goes on after a pause, stands at the back of
 *    its priority's queue;
 *  - every 10 ms the front of the queue of priority 59 goes to its back;
 *  - a thread ahead of the others (58) runs before all of them.
 * The sampler pauses the threads it samples one after the other, 15 us each,
 * every 2 ms. From another core, so that the threads left run meanwhile, or
 * from this one, which it then has to itself.
 */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../source/sampled_turns.h"

#define STEP     5
#define ROUND    2050
#define PAUSE    15
#define ROTATION 10000
#define MAX      4

struct thread
{
    int ready, paused, ahead;
    unsigned int place;            /* in the queue: the smallest is its front */
    uint64_t used, last, longest;  /* processor time; when it had the core last, or wanted it first; its longest wait for it */
    unsigned int changes;          /* of its priority */
};

struct core
{
    struct thread threads[MAX];
    struct sampled_turn turns[MAX];
    unsigned int count, sampled, next, order[MAX], place;
    int turns_given;               /* 0: as it was, a sampled thread goes to the back each time */
    int same_core;                 /* the sampler's is this one */
    uint64_t now, rotation, round, resume;
    int in_system_call[MAX];       /* where the sampler finds it when it doesn't run */
};

static uint32_t seed;

static unsigned int any( unsigned int below )
{
    seed = seed * 1664525u + 1013904223u;
    return (seed >> 8) % below;
}

static int same_core;  /* for the cores started from now on */

static void start( struct core *core, unsigned int count, unsigned int sampled, int turns_given )
{
    unsigned int i;

    memset( core, 0, sizeof(*core) );
    core->count = count;
    core->sampled = sampled;
    core->turns_given = turns_given;
    core->same_core = same_core;
    core->next = sampled;
    core->rotation = any( ROTATION );
    core->round = any( ROUND );
    for (i = 0; i < sampled; i++) core->turns[i].cores = 2;
}

static void to_the_back( struct core *core, unsigned int i )
{
    core->threads[i].place = ++core->place;
}

static void wake( struct core *core, unsigned int i )
{
    if (core->threads[i].ready) return;
    core->threads[i].ready = 1;
    core->threads[i].last = core->now;
    to_the_back( core, i );
}

static int front( const struct core *core, int ahead_too )
{
    int best = -1;
    unsigned int i;

    for (i = 0; i < core->count; i++)
    {
        const struct thread *thread = &core->threads[i];

        if (!thread->ready || thread->paused || (thread->ahead && !ahead_too)) continue;
        if (best < 0 || thread->ahead > core->threads[best].ahead ||
            (thread->ahead == core->threads[best].ahead && thread->place < core->threads[best].place)) best = i;
    }
    return best;
}

/* One step; the thread that runs in it, or -1. */
static int step( struct core *core )
{
    unsigned int i;
    int running;

    core->now += STEP;
    if (core->now >= core->rotation)
    {
        core->rotation += ROTATION;
        if ((running = front( core, 0 )) >= 0) to_the_back( core, running );
    }
    if (core->resume && core->now >= core->resume)
    {
        core->threads[core->order[core->next]].paused = 0;
        to_the_back( core, core->order[core->next++] );
        core->resume = 0;
    }
    if (core->now >= core->round && core->next == core->sampled)
    {
        core->round += ROUND;
        core->next = 0;
        for (i = 0; i < core->sampled; i++) core->order[i] = i;
        if (core->turns_given) sampled_turn_order( core->turns, core->sampled, core->order );
    }
    if (!core->resume && core->next < core->sampled)
    {
        struct thread *thread = &core->threads[i = core->order[core->next]];
        int running_now = front( core, 1 ) == (int)i && !core->same_core;
        enum sampled_state state = sampled_turn_state( &core->turns[i], thread->used, thread->used + running_now,
                                                       !thread->ready || core->in_system_call[i], core->same_core );
        int ahead = sampled_turn_next( core->turns, core->sampled, i, state, thread->used, ROUND );

        if (core->turns_given && ahead != thread->ahead)
        {
            thread->ahead = ahead;
            thread->changes++;
        }
        thread->paused = 1;
        core->resume = core->now + PAUSE;
    }
    if (core->same_core && core->resume) return -1;
    if ((running = front( core, 1 )) >= 0)
    {
        struct thread *thread = &core->threads[running];

        thread->used += STEP;
        if (core->now - thread->last > thread->longest) thread->longest = core->now - thread->last;
        thread->last = core->now;
        core->in_system_call[running] = 0;
    }
    return running;
}

/* Threads that are always busy, the first ones sampled: each one's part of the
 * core in thousandths, and its longest wait for it in us. */
static void busy( unsigned int count, unsigned int sampled, int turns_given, unsigned int *part, unsigned int *longest )
{
    struct core core;
    unsigned int i, run;

    memset( part, 0, count * sizeof(*part) );
    memset( longest, 0, count * sizeof(*longest) );
    for (run = 0; run < 8; run++)
    {
        start( &core, count, sampled, turns_given );
        for (i = 0; i < count; i++) wake( &core, i );
        while (core.now < 2000000) step( &core );
        for (i = 0; i < count; i++)
        {
            uint64_t wait = core.now - core.threads[i].last;

            if (core.threads[i].longest > wait) wait = core.threads[i].longest;
            if (wait > longest[i]) longest[i] = (unsigned int)wait;
            part[i] += (unsigned int)(core.threads[i].used / 2000 / 8);
        }
    }
    printf( "%s: %u busy threads, %u of them sampled, %s:", same_core ? "same core" : "another core", count, sampled,
            turns_given ? "turns given out" : "to the back each time" );
    for (i = 0; i < count; i++) printf( " %u.%u %% (longest wait %u.%u ms)", part[i] / 10, part[i] % 10, longest[i] / 1000, longest[i] % 1000 / 100 );
    printf( "\n" );
}

/* Doom 3's core: OpenAL Soft's mixer, 1.5 or 3 ms every 21.3; the game's own
 * thread, which every 16 ms does a little and every sixth time makes 20 calls,
 * each of which waits in a loop while the mixer is in the middle of a piece;
 * and other work, 3 or 6 ms a frame. The first ones of order are sampled. The
 * longest the game's thread took for one of its rounds, in us, over twelve
 * seconds. */
static unsigned int doom( const char *order, unsigned int sampled, int turns_given, unsigned int mix, unsigned int load )
{
    enum { MIXER, GAME, OTHER } roles[3], role;
    struct core core;
    unsigned int at[3], i, tic = 0, longest = 0;
    uint64_t next_mix, next_tic, next_load, began = 0;
    int pieces = 0, mixing = 0, calls = 0, working = 0, left = 0;

    for (i = 0; i < 3; i++)
    {
        roles[i] = order[i] == 'm' ? MIXER : order[i] == 'g' ? GAME : OTHER;
        at[roles[i]] = i;
    }
    start( &core, 3, sampled, turns_given );
    next_mix = any( 21333 );
    next_tic = any( 16000 );
    next_load = any( 16000 );
    while (core.now < 12000000)
    {
        int running;

        if (core.now >= next_mix)
        {
            next_mix += 21333;
            if (pieces < 4) pieces++;
            wake( &core, at[MIXER] );
        }
        if (core.now >= next_tic)
        {
            next_tic += 16000;
            if (!core.threads[at[GAME]].ready)
            {
                began = core.now;
                calls = ++tic % 6 ? 0 : 20;
                working = calls ? 150 : 200;
                wake( &core, at[GAME] );
            }
        }
        if (core.now >= next_load)
        {
            next_load += 13000 + any( 6000 );
            if (!core.threads[at[OTHER]].ready)
            {
                left = load;
                wake( &core, at[OTHER] );
            }
        }
        if ((running = step( &core )) < 0) continue;
        role = roles[running];
        if (role == MIXER)
        {
            if (mixing <= 0) mixing = mix * (80 + any( 41 )) / 100;
            if ((mixing -= STEP) <= 0 && !--pieces) core.threads[running].ready = 0;
        }
        else if (role == OTHER)
        {
            if ((left -= STEP) <= 0) core.threads[running].ready = 0;
        }
        else if (working > 0) working -= STEP;
        else if (mixing <= 0)  /* no longer waiting for the mixer */
        {
            if (calls)
            {
                calls--;
                working = 150;
            }
            else
            {
                unsigned int took = (unsigned int)(core.now - began);

                core.threads[running].ready = 0;
                if (took > longest) longest = took;
            }
        }
    }
    return longest;
}

/* A thread woken inside a system call every 50 ms, beside two that are always
 * busy and not sampled: its longest wait for the core in us, 0 if it never had
 * it again. */
static unsigned int woken( int turns_given )
{
    struct core core;
    unsigned int longest = 0, turns = 0;
    uint64_t next = 0, since = 0;

    start( &core, 3, 1, turns_given );
    wake( &core, 1 );
    wake( &core, 2 );
    while (core.now < 10000000)
    {
        if (core.now >= next && !core.threads[0].ready)
        {
            next = core.now + 50000;
            core.in_system_call[0] = 1;
            since = core.now;
            wake( &core, 0 );
        }
        if (step( &core ) != 0) continue;
        if (core.now - since > longest) longest = (unsigned int)(core.now - since);
        core.threads[0].ready = 0;
        core.in_system_call[0] = 1;
        turns++;
    }
    printf( "%s: woken beside two busy threads, %s: %u turns, the longest wait %u.%u ms\n",
            same_core ? "same core" : "another core", turns_given ? "turns given out" : "to the back each time", turns,
            longest / 1000, longest % 1000 / 100 );
    return turns < 100 ? 0 : longest;
}

static void check(void)
{
    static const char *const orders[] = { "mog", "mgo", "gom", "gmo", "omg", "ogm" };
    unsigned int part[MAX], longest[MAX], i, sampled, mix, load;
    struct core core;

    /* The kernel's own turns, and what became of them for a sampled thread. */
    busy( 2, 0, 0, part, longest );
    assert( part[0] > 480 && part[0] < 520 && longest[0] <= ROTATION + 100 );
    busy( 2, 1, 0, part, longest );
    assert( part[0] < 150 );
    busy( 3, 1, 0, part, longest );
    assert( part[0] < 20 );
    busy( 2, 2, 0, part, longest );
    assert( part[0] < 150 || part[1] < 150 );

    /* With turns given out each sampled thread gets as much as all the others
     * together, and waits for no more than a turn of each. */
    for (sampled = 1; sampled <= 3; sampled++)
        for (i = sampled; i <= MAX; i++)
        {
            unsigned int j, others = 0;

            if (i < 2) continue;
            busy( i, sampled, 1, part, longest );
            for (j = 0; j < sampled; j++)
            {
                assert( part[j] > 1000 / (sampled + (i > sampled)) * 7 / 10 );
                assert( longest[j] <= (sampled + 1) * ROUND + 200 );
            }
            for (; j < i; j++) others += part[j];
            assert( i == sampled || others > 1000 / (sampled + 1) * 7 / 10 );
        }

    /* Alone on its core a thread that is always busy is never put ahead: the
     * sampler has nothing more to do for it than before. */
    start( &core, 1, 1, 1 );
    wake( &core, 0 );
    while (core.now < 1000000) step( &core );
    assert( core.threads[0].changes <= 2 );
    /* One that waits all the time is, every tenth round. */
    start( &core, 1, 1, 1 );
    while (core.now < 1000000) step( &core );
    assert( core.threads[0].changes <= 2 * 1000000 / ROUND / SAMPLED_TURN_WAIT_ROUNDS + 2 );

    /* Doom 3 with nobody sampled, as in the log, and now, whichever threads are
     * sampled and in which order. */
    for (mix = 1500; mix <= 3000; mix += 1500)
        for (load = 3000; load <= 6000; load += 3000)
        {
            unsigned int before = 0, now = 0, took, alone = doom( "mog", 0, 0, mix, load );

            for (sampled = 1; sampled <= 3; sampled++)
                for (i = 0; i < 6; i++)
                {
                    if (sampled == 1 && (i & 1)) continue;  /* the same thread again */
                    if ((took = doom( orders[i], sampled, 0, mix, load )) > before) before = took;
                    if ((took = doom( orders[i], sampled, 1, mix, load )) > now) now = took;
                }
            printf( "%s: Doom 3, a mix of %u.%u ms and %u ms of other work: at most %u.%u ms not sampled, %u.%u sampled and put "
                    "to the back each time, %u.%u with turns given out\n", same_core ? "same core" : "another core", mix / 1000, mix % 1000 / 100, load / 1000,
                    alone / 1000, alone % 1000 / 100, before / 1000, before % 1000 / 100, now / 1000, now % 1000 / 100 );
            /* The log's shortest was 47 ms. */
            assert( alone < 47000 && before > 47000 && now < 47000 );
        }

    assert( woken( 0 ) == 0 );
    assert( woken( 1 ) && woken( 1 ) <= (SAMPLED_TURN_WAIT_ROUNDS + 2) * ROUND );
}

int main( int argc, char **argv )
{
    setvbuf( stdout, NULL, _IOLBF, 0 );  /* what came before a failed assertion is of use */
    seed = argc > 1 ? (uint32_t)atoi( argv[1] ) : 1;
    for (same_core = 0; same_core <= 1; same_core++) check();
    printf( "sampled threads keep their turns: ok\n" );
    return 0;
}
