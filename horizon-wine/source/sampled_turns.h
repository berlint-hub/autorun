/* Copyright 2026 Wine-NX contributors. LGPL-2.1-or-later.
 *
 * Whose turn it is on a core after the profiler's sampler has paused a thread
 * there (thread_profile.c).
 *
 * To see where a thread is, the sampler has to pause it, and the kernel puts a
 * thread that goes on after a pause at the back of its priority's queue. All
 * the program's threads have the same priority, 59, and take turns on a core
 * every 10 ms, when the kernel moves the front of that queue to its back. So a
 * thread sampled every 2 ms lost its turn each time, once another one of its
 * core was ready: beside one that is always busy it got 10 % of the core, and
 * beside two nothing at all. OpenAL Soft's mixer in Doom 3, sampled, could not
 * finish the piece of sound another thread of the same core was waiting for in
 * a loop, and the game stood still for 47 to 152 ms, seventeen times in a log
 * of autorun-515. Without the profiler it does not.
 *
 * So the sampler gives out turns of its own, of about a round of samples: a
 * thread the pause took the core from goes on, ahead of the others, until it
 * has had the core for a round. One that stood ready without a core goes ahead
 * once the others have had their turn, which is after as many rounds as there
 * are sampled threads that want its cores, itself included. Those threads and
 * all the others together then get about the same part of the core each.
 *
 * Nothing here calls the kernel: tests/sampled_turns.c plays a core of the
 * Switch's with it.
 */
#ifndef SAMPLED_TURNS_H
#define SAMPLED_TURNS_H

/* A thread that was woken inside a system call, and has no core yet, looks to
 * the sampler like one that still waits there. It goes ahead every so many
 * rounds, so that two busy threads can't keep it from its core for good; one
 * that does wait doesn't notice. */
#define SAMPLED_TURN_WAIT_ROUNDS 10

enum sampled_state
{
    SAMPLED_WAITS,    /* in a system call, on no core */
    SAMPLED_READY,    /* anywhere else, on no core: it wants one */
    SAMPLED_RUNNING,  /* the pause took its core from it */
};

struct sampled_turn
{
    unsigned long long used;  /* processor time it had when it was sampled last, in ticks */
    unsigned long long held;  /* of it, since its turn began */
    unsigned int waited;      /* rounds since it had a core */
    unsigned char cores;      /* those it may run on */
    unsigned char wants;      /* it was on a core or ready for one when it was sampled last */
    unsigned char ahead;      /* the sampler has put it ahead of the others */
};

/* The order to pause the threads in: who has been without a core longest comes
 * first, and so stands before the others again. */
static inline void sampled_turn_order( const struct sampled_turn *turns, unsigned int count, unsigned int *order )
{
    unsigned int i, j;

    for (i = 0; i < count; i++)
    {
        for (j = i; j > 0 && turns[order[j - 1]].waited < turns[i].waited; j--) order[j] = order[j - 1];
        order[j] = i;
    }
}

/* What a thread that has just been paused was doing. before and after are its
 * processor time right before the pause and after it: the kernel counts it when
 * the thread leaves its core, so more of it after the pause says that the pause
 * was what took the core from it. A thread of the sampler's own core has left
 * it before the sampler can look, when the sampler woke up; there one that is
 * in no system call and has had the core since it was sampled last is taken
 * for the one that had it. */
static inline enum sampled_state sampled_turn_state( const struct sampled_turn *turn, unsigned long long before,
                                                     unsigned long long after, int in_system_call, int same_core )
{
    if (after != before) return SAMPLED_RUNNING;
    if (in_system_call) return SAMPLED_WAITS;
    return same_core && after != turn->used ? SAMPLED_RUNNING : SAMPLED_READY;
}

/* Whether thread i of the count sampled goes on ahead of the others, now that
 * it is paused: used is its processor time, period a round's length, both in
 * ticks. */
static inline int sampled_turn_next( struct sampled_turn *turns, unsigned int count, unsigned int i,
                                     enum sampled_state state, unsigned long long used, unsigned long long period )
{
    struct sampled_turn *turn = &turns[i];
    unsigned long long had = used - turn->used;
    unsigned int rivals = 0, j;

    turn->used = used;
    turn->wants = state != SAMPLED_WAITS;
    if (state == SAMPLED_RUNNING)
    {
        turn->waited = 0;
        turn->held += had;
        if (turn->held < period - period / 8) return 1;
        turn->held = 0;
        return 0;
    }
    turn->held = 0;
    turn->waited++;
    if (state == SAMPLED_WAITS) return turn->waited % SAMPLED_TURN_WAIT_ROUNDS == 0;
    for (j = 0; j < count; j++) rivals += turns[j].wants && (turns[j].cores & turn->cores);
    return turn->waited >= rivals;
}

#endif /* SAMPLED_TURNS_H */
