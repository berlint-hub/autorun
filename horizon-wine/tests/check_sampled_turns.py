#!/usr/bin/env python3
"""The profiler's sampler doesn't take their turns from the threads it samples.

A thread that goes on after a pause stands at the back of its priority's queue,
and the sampler pauses its threads every 2 ms: one that shared its core with
another busy thread hardly got on, and what waited for it stood still (Doom 3,
47 to 152 ms at a time). Now the sampler gives out turns by priority:

- tests/sampled_turns.c plays a core of the Switch's with the rule itself
  (source/sampled_turns.h);
- here the sampler's own loop (source/thread_profile.c) runs against a kernel
  in memory: a thread's priority changes only while it is paused, only between
  the program's and the one above it, and is the program's again whenever the
  sampler stops looking after it."""
from pathlib import Path
import os
import re
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
wine = root / "horizon-wine"
source = (wine / "source/thread_profile.c").read_text()
compiler = os.environ.get("WINE_NX_HOST_CC", "clang")


def definition(start):
    """The function or structure whose first line begins with start."""
    match = re.search("^" + re.escape(start), source, re.M)
    assert match, start
    pos = source.index("{", match.end() - 1) + 1
    depth = 1
    while depth:
        depth += (source[pos] == "{") - (source[pos] == "}")
        pos += 1
    return source[match.start():pos] + (";\n" if start.startswith("struct ") else "\n")


defines = "\n".join(re.findall(r"^#define NX_PROF_\w+ .*", source, re.M))
fex_parts = re.search(r"^enum[^;{]*\{[^}]*NX_PROF_FEX_ENTRY[^}]*\};", source, re.M)
assert fex_parts, "the parts of FEX's own time"
fixture = r'''
#include <assert.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "thread_profile.h"
#include "frame_pacing.h"
#include "sampled_turns.h"
typedef uint64_t u64;
typedef uint32_t u32, Handle, Result;
typedef int32_t s32;
typedef struct { uint64_t x; } CpuRegister;
typedef struct { CpuRegister pc; uint64_t lr; } ThreadContext;
enum { ThreadActivity_Runnable, ThreadActivity_Paused };
#define R_SUCCEEDED(rc) (!(rc))
#define R_FAILED(rc) (!!(rc))
''' + defines + '\n' + fex_parts.group(0) + '\n' + definition('struct nx_prof_target') + r'''
static pthread_mutex_t profile_mutex = PTHREAD_MUTEX_INITIALIZER;
static struct nx_prof_target targets[NX_PROF_ALL_TARGETS];
static struct sampled_turn turns[NX_PROF_ALL_TARGETS];
static uintptr_t runtime_base = 0x1000, runtime_end = 0x2000;
static struct nx_prof_table jit_blocks;
static uint32_t jit_samples;
volatile int wine_nx_quit_requested;

/* The kernel: one core for the threads (handles 1 to 4), the one that stands
 * first in the queue of the highest priority on it. Time passes in ticks of
 * 19.2 MHz: in the sampler's sleep, and a little with every system call. */
struct thread
{
    int priority, paused, in_svc;
    unsigned int cores, place, changes;
    u64 ticks;            /* its time, without that since it got the core */
};
static struct thread threads[5];
static unsigned int running, places, processor, rounds, last_round, core_asks, seen[5][3];
static u64 since;         /* how long the one running has had the core */
static int asleep;        /* the sampler */
static void (*between)( unsigned int round );

static unsigned int front( int below )
{
    unsigned int i, best = 0;

    for (i = 1; i < 5; i++)
        if (threads[i].cores && !threads[i].paused && !threads[i].in_svc && threads[i].priority > below &&
            (!best || threads[i].priority < threads[best].priority ||
             (threads[i].priority == threads[best].priority && threads[i].place < threads[best].place))) best = i;
    return best;
}

static void schedule(void)
{
    unsigned int next = processor == 1 && !asleep ? 0 : front( 0 );

    if (next == running) return;
    threads[running].ticks += since;
    since = 0;
    running = next;
}

static void pass( u64 ticks ) { if (running) since += ticks; }

static u32 svcGetCurrentProcessorNumber(void) { return processor; }
static u64 armNsToTicks( u64 ns ) { return ns * 12 / 625; }
static uint64_t thread_ticks( Handle handle ) { pass( 10 ); return threads[handle].ticks; }
static Result svcGetThreadCoreMask( s32 *core, u64 *mask, Handle handle )
{
    core_asks++;
    *core = 0;
    *mask = threads[handle].cores;
    return 0;
}
static Result svcGetThreadPriority( s32 *priority, Handle handle ) { *priority = threads[handle].priority; return 0; }
static Result svcSetThreadPriority( Handle handle, s32 priority )
{
    /* One that runs would lose its turn, but for the end of it all. */
    assert( threads[handle].paused || wine_nx_quit_requested || !between );
    assert( priority == 58 || priority == 59 );
    assert( threads[handle].priority == 58 || threads[handle].priority == 59 );
    threads[handle].priority = priority;
    threads[handle].changes++;
    return 0;
}
static Result svcSetThreadActivity( Handle handle, int activity )
{
    struct thread *thread = &threads[handle];

    pass( 50 );
    assert( thread->paused != (activity == ThreadActivity_Paused) );
    thread->paused = activity == ThreadActivity_Paused;
    if (!thread->paused) thread->place = ++places;
    schedule();
    return 0;
}
static Result svcGetThreadContext3( ThreadContext *ctx, Handle handle )
{
    assert( threads[handle].paused );
    pass( 200 );
    ctx->pc.x = threads[handle].in_svc ? 0x1000 + threads[handle].in_svc : 0x5000;
    ctx->lr = 0;
    return 0;
}
static void svcSleepThread( int64_t ns )
{
    assert( ns == NX_PROF_PERIOD_NS );
    if (++rounds > last_round)
    {
        wine_nx_quit_requested = 1;
        return;
    }
    asleep = 1;
    schedule();
    pass( armNsToTicks( ns ) / 2 );
    if (!(rounds % 5) && front( 58 ))
    {
        threads[front( 58 )].place = ++places;
        schedule();
    }
    pass( armNsToTicks( ns ) / 2 );
    asleep = 0;
    schedule();
    if (between) between( rounds );
    schedule();
}

/* What is no part of this: the walks of the stacks, and the tables. */
static unsigned int walk_callers( const ThreadContext *ctx, uint64_t *callers, unsigned int max ) { (void)ctx; (void)callers; (void)max; return 0; }
static int fex_pc_to_x86( const ThreadContext *ctx, uintptr_t *x86, uint64_t *block ) { (void)ctx; (void)x86; (void)block; return 0; }
static int fex_entry_to_x86( uint64_t pc, uintptr_t *x86, uint64_t *block ) { (void)pc; (void)x86; (void)block; return 0; }
static int fex_scan_to_x86( uint64_t pc, uintptr_t *x86, uint64_t *block ) { (void)pc; (void)x86; (void)block; return 0; }
static int fex_dispatcher_part( const ThreadContext *ctx ) { (void)ctx; return -1; }
static int wine_nx_box64_pc_to_x86( uintptr_t pc, uintptr_t *x86 ) { (void)pc; (void)x86; return 0; }
static unsigned int walk_x86( uint64_t teb, uint32_t *out ) { (void)teb; (void)out; return 0; }
static unsigned int walk_x86_frames( const ThreadContext *ctx, unsigned int esp, unsigned int ebp, uint32_t *out )
{
    (void)ctx; (void)esp; (void)ebp; (void)out;
    return 0;
}
static unsigned int stage_chain( const struct nx_prof_target *target, const ThreadContext *ctx, int translated, int fex,
                                 uint32_t *chain )
{
    (void)target; (void)ctx; (void)translated; (void)fex; (void)chain;
    return 0;
}
static unsigned int game_anchor( const uint32_t *chain, unsigned int count ) { (void)chain; (void)count; return 0; }
static void add_stages( struct nx_prof_target *target, const uint32_t *chain, unsigned int count )
{
    (void)target; (void)chain; (void)count;
}
static void jit_pc_add( uint64_t pc ) { (void)pc; }
/* A thread in the runtime at 0x1000 + n is in system call n. */
static int system_call( const ThreadContext *ctx, int translated )
{
    (void)translated;
    return ctx->pc.x > runtime_base && ctx->pc.x < runtime_end ? (int)(ctx->pc.x - runtime_base) : -1;
}
static void record( struct nx_prof_target *target, const ThreadContext *ctx, int translated, uintptr_t x86, int svc,
                    enum sampled_state state, const uint64_t *callers, unsigned int count, const uint32_t *x86_callers,
                    unsigned int x86_count )
{
    (void)ctx; (void)translated; (void)x86; (void)svc; (void)callers; (void)count; (void)x86_callers; (void)x86_count;
    assert( !threads[target->handle].paused );
    target->samples++;
    seen[target->handle][state]++;
}
'''
test = r'''
/* The first sampled of count threads, all of them busy unless what says so. */
static void run( unsigned int count, unsigned int sampled, unsigned int core, void (*what)( unsigned int ),
                 unsigned int how_long )
{
    unsigned int i;

    memset( targets, 0, sizeof(targets) );
    memset( turns, 0, sizeof(turns) );
    memset( threads, 0, sizeof(threads) );
    memset( seen, 0, sizeof(seen) );
    running = places = rounds = core_asks = 0;
    since = 0;
    /* Each has run before: that is what it is sampled for. */
    for (i = 1; i <= count; i++)
        threads[i] = (struct thread){ .priority = 59, .cores = 2, .place = ++places, .ticks = 1000 };
    for (i = 0; i < sampled; i++) targets[i].handle = i + 1;
    processor = core;
    last_round = how_long;
    wine_nx_quit_requested = 0;
    between = what;
    sampler( NULL );
    between = NULL;
    for (i = 1; i <= count; i++) assert( !threads[i].paused && threads[i].priority != 58 );
}

/* Each thread's part of the core, in hundredths. */
static unsigned int part( unsigned int thread, unsigned int count )
{
    u64 all = 0;
    unsigned int i;

    for (i = 1; i <= count; i++) all += threads[i].ticks;
    return (unsigned int)(threads[thread].ticks * 100 / all);
}

static void nothing( unsigned int round ) { (void)round; }

/* One of the threads waits for a lock all the time, and one is a graphics
 * helper of core 3. */
static void others( unsigned int round )
{
    threads[3].in_svc = NX_PROF_SVC_LOCK;
    if (round == 1) threads[4].priority = 63;
    assert( threads[3].priority == 59 && threads[4].priority == 63 );
}

/* Once it is ahead the first thread waits for a lock: it stays as it is until
 * that is over, since the lock's owner has its priority from it. */
static void lock( unsigned int round )
{
    static unsigned int waits;

    if (round == 1) waits = 0;
    if (!waits && threads[1].priority == 58) waits = round;
    if (!waits) return;
    threads[1].in_svc = round < waits + 20 ? NX_PROF_SVC_LOCK : 0x18;
    if (round <= waits + 20) assert( threads[1].priority == 58 );
    else if (round < waits + 28) assert( threads[1].priority == 59 );  /* then it has a turn, in case it was woken */
    if (round == last_round) assert( round > waits + 28 );
}

/* Made a helper by someone else while it was ahead: left alone. */
static void helper( unsigned int round )
{
    static unsigned int since_round;

    if (round == 1) since_round = 0;
    if (!since_round && threads[1].priority == 58)
    {
        threads[1].priority = 63;
        since_round = round;
    }
    if (since_round) assert( threads[1].priority == 63 );
    if (round == last_round) assert( since_round );
}

int main(void)
{
    unsigned int core;

    setvbuf( stdout, NULL, _IOLBF, 0 );
    /* Alone on its core and always busy: nothing to be done for it. */
    run( 1, 1, 2, nothing, 300 );
    assert( seen[1][SAMPLED_RUNNING] == 300 && threads[1].changes <= 2 );
    assert( core_asks == 1 + 300 / NX_PROF_CORES_ROUNDS );

    /* Beside others, with the sampler on another core and on this one. */
    for (core = 2; core >= 1; core--)
    {
        run( 2, 1, core, nothing, 1000 );
        printf( "sampler %s: sampled %u %%, not sampled %u %%\n", core == 1 ? "on their core" : "elsewhere", part( 1, 2 ),
                part( 2, 2 ) );
        assert( part( 1, 2 ) >= 40 && part( 2, 2 ) >= 40 );
        assert( seen[1][SAMPLED_READY] > 300 && seen[1][SAMPLED_RUNNING] > 300 && !seen[1][SAMPLED_WAITS] );
        run( 2, 2, core, nothing, 1000 );
        printf( "sampler %s: both sampled, %u %% and %u %%\n", core == 1 ? "on their core" : "elsewhere", part( 1, 2 ),
                part( 2, 2 ) );
        assert( part( 1, 2 ) >= 40 && part( 2, 2 ) >= 40 );
        run( 4, 2, core, nothing, 1000 );
        printf( "sampler %s: two sampled, %u %% and %u %%, two others %u %% and %u %%\n",
                core == 1 ? "on their core" : "elsewhere", part( 1, 4 ), part( 2, 4 ), part( 3, 4 ), part( 4, 4 ) );
        assert( part( 1, 4 ) >= 25 && part( 2, 4 ) >= 25 && part( 3, 4 ) + part( 4, 4 ) >= 25 );
        assert( part( 3, 4 ) >= 10 && part( 4, 4 ) >= 10 );
    }

    run( 4, 4, 2, others, 400 );
    assert( threads[1].changes > 20 && threads[2].changes > 20 && !threads[3].changes && !threads[4].changes );
    assert( seen[3][SAMPLED_WAITS] == 400 );

    run( 2, 1, 2, lock, 40 );
    run( 2, 1, 2, helper, 40 );

    /* A thread that ends is among the others again. */
    run( 1, 1, 2, nothing, 1 );
    threads[1].priority = 58;
    turns[0].ahead = 1;
    wine_nx_profile_thread_gone( 1 );
    assert( threads[1].priority == 59 && !targets[0].handle && !turns[0].ahead && !turns[0].cores );
    printf( "the sampler gives out turns: ok\n" );
    return 0;
}
'''
code = fixture + definition("static void set_turn(") + definition("void wine_nx_profile_thread_gone(") + \
    definition("static void sampler(") + test

# The report forgets the threads sampled: none may keep the sampler's priority.
report = definition("static void profile_report(")
assert report.index("set_turn( i, 0 )") < report.index("memset( targets, 0, sizeof(targets) )") < \
    report.index("memset( turns, 0, sizeof(turns) )")
assert report.index("pthread_mutex_lock( &profile_mutex )") < report.index("set_turn( i, 0 )") < \
    report.index("wine_nx_runtime_trace(")

with tempfile.TemporaryDirectory(prefix="sampled-turns-") as directory:
    directory = Path(directory)
    (directory / "sampler.c").write_text(code)
    subprocess.run([compiler, "-std=gnu11", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-Wno-address", "-pthread",
                    "-fsanitize=address,undefined", "-I", wine / "source", directory / "sampler.c", "-o",
                    directory / "sampler"], check=True)
    subprocess.run([directory / "sampler"], check=True)
    # The model without the sanitizers: it plays some minutes of a core.
    subprocess.run([compiler, "-std=gnu11", "-O2", "-Wall", "-Wextra", "-Werror", wine / "tests/sampled_turns.c", "-o",
                    directory / "model"], check=True)
    subprocess.run([directory / "model"], check=True)
