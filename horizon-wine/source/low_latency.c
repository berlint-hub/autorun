/* Copyright 2026 Wine-NX contributors. LGPL-2.1-or-later.
 *
 * Low latency on the console (low_latency.h says what and why). What feeds it:
 * - The display's vsync event, from libnx's default display (captured where
 *   libnx opens it, __wrap_viOpenDisplay), waited for on a thread of its own.
 * - Each frame queued for the screen (__wrap_nwindowQueueBuffer: Mesa's EGL
 *   and Vulkan presents both end there) with the fence of its GPU work. A
 *   thread waits for the fences in turn and says when each frame was ready.
 * - The program's thread after each swap of an OpenGL frame to the screen with
 *   a swap interval of 1 (win32u's winnx_opengl.c), which waits there while
 *   the GPU has two frames to do and then for its turn
 *   (wine_nx_low_latency_frame). With OpenGL's own frame generation the swap
 *   goes to the screen as two frames, the one made ahead first, which the swap's
 *   hook says (wine_nx_low_latency_made): that one is the frame's for the
 *   turns, the program's own after it only counted, and the turns are two
 *   refreshes apart (low_latency_stride).
 * - Or the program's thread at Direct3D's present, before it reads its input
 *   for the next frame: wined3d and Carafe's DXVK ask win32u for its turn
 *   (NtUserCallOneParam_WineNxLowLatencyPresent, wine_nx_low_latency_present).
 *   Their own threads take the frame on to the screen's queue, so it counts
 *   as the GPU's from the present on (low_latency_queued). While Direct3D
 *   takes the turns, the OpenGL swap wined3d's command stream makes under it
 *   only says its swap interval, which counts for the present, not the one
 *   the game asked for (the VSync setting forces it: winnx_opengl.c's
 *   nx_vsync_interval): FPSLocker pacing that swap, or another interval,
 *   turns low latency off.
 * Frames are counted in any case, for the [LATENCY] line of the reports
 * (carafe_diag.c): how many were queued behind another, which is what low
 * latency takes away.
 *
 * Frame generation (framegen.c) has the screen to itself while it is on: it
 * puts a picture into each refresh, from a thread of its own, and says when
 * the program's next frame is to begin. Low latency stands aside then, and
 * only lends it the screen's refreshes (wine_nx_low_latency_refresh) and
 * Direct3D's present or OpenGL's swap to wait at. OpenGL's own frame
 * generation, above, is for when an OpenGL program's frames cannot go there.
 */
#include <stdio.h>
#include <string.h>

#include <switch.h>

#include "low_latency.h"

extern void wine_nx_runtime_trace( const char *msg ) __attribute__((weak));
/* framegen.c: whether a swapchain goes through it, and the wait for the turn
 * of the program's next frame there. */
extern int wine_nx_framegen_active( void ) __attribute__((weak));
extern int wine_nx_framegen_turn( int direct3d ) __attribute__((weak));

/* The program's setting (runtime.c), changed live by Carafe's menu. */
int wine_nx_low_latency = 1;

extern Result __real_viOpenDisplay( const char *name, ViDisplay *display );
extern Result __real_nwindowQueueBuffer( NWindow *nw, s32 slot, const NvMultiFence *fence );

/* Frames queued and not yet seen ready, at most; past it the oldest is taken
 * as ready, a thread that waits for fences being that far behind. */
#define LOW_LATENCY_RING 8u
/* How long the program's thread waits at most for the GPU, in refreshes. */
#define LOW_LATENCY_GPU_WAIT 3
/* Frames handed over at Direct3D's present and not yet queued, at most; one
 * not queued in four refreshes never will be (a present that showed nothing). */
#define LOW_LATENCY_PENDING 4u
#define LOW_LATENCY_PENDING_REFRESHES 4

struct low_latency_frame
{
    int64_t queued;
    NvMultiFence fence;
    int behind;
};

static ViDisplay ll_display;
static int ll_display_open;
static Event ll_vsync_event;
static Thread ll_vsync_thread, ll_fence_thread;
/* Set at the program's end: both threads leave their loops, so that they can be
 * closed and the heap pages of their stacks given back (wine_nx_low_latency_stop). */
static volatile int ll_stopping;
static int ll_vsync_started, ll_fence_started;

static Mutex ll_lock;
static CondVar ll_fence_wake;    /* a frame for the fence thread */
static CondVar ll_ready_wake;    /* a frame was ready */
static struct low_latency ll;    /* all under ll_lock */
static struct low_latency_frame ll_ring[LOW_LATENCY_RING];
static unsigned int ll_head, ll_tail;  /* frames queued; seen ready */
static unsigned int ll_queued, ll_behind;  /* counted for the report */
static int ll_state;   /* 0 not started, 2 starting, 1 running, -1 not to be had */
static int ll_active;  /* frames go through it */
/* Direct3D's frames, handed over at its present and not yet queued: when. */
static int64_t ll_pending[LOW_LATENCY_PENDING];
static unsigned int ll_pending_head, ll_pending_tail;
static int64_t ll_present_last;  /* Direct3D's latest present; 0 none */
static int64_t ll_swap_last;     /* the latest OpenGL swap; 0 none */
static int ll_swap_interval;     /* its swap interval */
static int ll_traced, ll_present_traced;
/* The next frame queued is one frame generation made ahead of the program's
 * (set by the swap's hook, on the thread that queues both); the frame queued
 * after that one is the program's own, which follows it. */
static int ll_made_next;
static int ll_follow;  /* under ll_lock */

void wine_nx_low_latency_made( int made )
{
    __atomic_store_n( &ll_made_next, made, __ATOMIC_RELAXED );
}

/* libnx opens its default display once, for the default window
 * (__nx_win_init): the display whose refreshes are the screen's. */
Result __wrap_viOpenDisplay( const char *name, ViDisplay *display )
{
    Result rc = __real_viOpenDisplay( name, display );

    if (R_SUCCEEDED( rc ) && name && !strcmp( name, "Default" ) && !ll_display_open)
    {
        ll_display = *display;
        ll_display_open = 1;
    }
    return rc;
}

/* Of Direct3D's frames on their way to the queue, those handed over longer
 * than LOW_LATENCY_PENDING_REFRESHES before t: never to be queued. */
static void ll_pending_drop( int64_t t )
{
    int64_t limit = LOW_LATENCY_PENDING_REFRESHES * (ll.period ? ll.period : 20 * ll.ms);

    while (ll_pending_head != ll_pending_tail && t - ll_pending[ll_pending_tail % LOW_LATENCY_PENDING] > limit)
        ll_pending_tail++;
}

/* Frames the GPU has yet to finish: queued and not seen ready, and Direct3D's
 * on their way to the queue. */
static unsigned int ll_in_flight(void)
{
    return (ll_head - ll_tail) + (ll_pending_head - ll_pending_tail);
}

Result __wrap_nwindowQueueBuffer( NWindow *nw, s32 slot, const NvMultiFence *fence )
{
    int64_t queued = (int64_t)armGetSystemTick();
    Result rc = __real_nwindowQueueBuffer( nw, slot, fence );
    int behind, made = __atomic_exchange_n( &ll_made_next, 0, __ATOMIC_RELAXED );

    if (R_FAILED( rc )) return rc;
    behind = nwindowIsConsumerRunningBehind( nw );
    mutexLock( &ll_lock );
    ll_queued++;
    if (behind) ll_behind++;
    if (ll_active && ll_follow && !made)
    {
        /* The program's frame after the one made ahead of it: shown at the
         * refresh after that one, whose turn it was. */
        ll_follow = 0;
    }
    else if (ll_active)
    {
        struct low_latency_frame *frame;

        ll_follow = made && ll.stride == 2;
        if (ll_head - ll_tail >= LOW_LATENCY_RING) ll_tail++;
        frame = &ll_ring[ll_head++ % LOW_LATENCY_RING];
        frame->queued = queued;
        frame->behind = behind;
        if (fence) frame->fence = *fence;
        else frame->fence.num_fences = 0;
        condvarWakeOne( &ll_fence_wake );
        /* The oldest of Direct3D's frames on their way is this one. */
        ll_pending_drop( queued );
        if (ll_pending_head != ll_pending_tail)
            low_latency_queued( &ll, ll_pending[ll_pending_tail++ % LOW_LATENCY_PENDING], queued );
    }
    mutexUnlock( &ll_lock );
    return rc;
}

static void ll_trace( const char *line )
{
    if (wine_nx_runtime_trace) wine_nx_runtime_trace( line );
}

/* The screen's refreshes, from when they are heard of. */
static void ll_vsync_main( void *arg )
{
    (void)arg;
    while (!__atomic_load_n( &ll_stopping, __ATOMIC_ACQUIRE ))
    {
        Result rc = eventWait( &ll_vsync_event, 100000000ull );

        if (R_FAILED( rc ))
        {
            /* None for a tenth of a second (the screen is off), or the event
             * is gone: asked again a little later. */
            if (R_VALUE( rc ) != KERNELRESULT( TimedOut )) svcSleepThread( 100000000ll );
            continue;
        }
        mutexLock( &ll_lock );
        low_latency_vsync( &ll, (int64_t)armGetSystemTick() );
        mutexUnlock( &ll_lock );
    }
}

/* Each frame's GPU work, in turn: when it was done is when it was ready. A
 * fence that is not reached in a second is taken as done. */
static void ll_fence_main( void *arg )
{
    (void)arg;
    for (;;)
    {
        struct low_latency_frame frame;
        unsigned int index;
        int tries;

        mutexLock( &ll_lock );
        while (ll_head == ll_tail && !__atomic_load_n( &ll_stopping, __ATOMIC_ACQUIRE ))
            condvarWait( &ll_fence_wake, &ll_lock );
        if (__atomic_load_n( &ll_stopping, __ATOMIC_ACQUIRE ))
        {
            mutexUnlock( &ll_lock );
            return;
        }
        index = ll_tail;
        frame = ll_ring[index % LOW_LATENCY_RING];
        mutexUnlock( &ll_lock );
        if (frame.fence.num_fences)
            for (tries = 0; tries < 10 && R_FAILED( nvMultiFenceWait( &frame.fence, 100000 ) ); tries++) {}
        mutexLock( &ll_lock );
        if (ll_tail == index)
        {
            ll_tail++;
            if (ll_active) low_latency_ready( &ll, frame.queued, (int64_t)armGetSystemTick(), frame.behind );
            condvarWakeAll( &ll_ready_wake );
        }
        mutexUnlock( &ll_lock );
    }
}

static Result ll_thread( Thread *thread, ThreadFunc entry )
{
    Result rc = threadCreate( thread, entry, NULL, NULL, 0x4000, 0x24, 2 );

    if (R_FAILED( rc )) rc = threadCreate( thread, entry, NULL, NULL, 0x4000, 0x24, -2 );
    if (R_SUCCEEDED( rc ) && R_FAILED( rc = threadStart( thread ) )) threadClose( thread );
    return rc;
}

/* The two threads, once; -1 when low latency cannot be had: without the
 * display's refreshes, or without a thread for the GPU's fences. */
static int ll_start(void)
{
    char line[160];
    Result rc;

    if (!ll_display_open)
    {
        ll_trace( "[LATENCY] low latency unavailable: libnx's default display was not opened" );
        return -1;
    }
    if (R_FAILED( rc = viGetDisplayVsyncEvent( &ll_display, &ll_vsync_event ) ))
    {
        snprintf( line, sizeof(line), "[LATENCY] low latency unavailable: no vsync event (%#x)", rc );
        ll_trace( line );
        return -1;
    }
    if (R_FAILED( rc = ll_thread( &ll_vsync_thread, ll_vsync_main ) ))
    {
        snprintf( line, sizeof(line), "[LATENCY] low latency unavailable: no thread (%#x)", rc );
        ll_trace( line );
        eventClose( &ll_vsync_event );
        return -1;
    }
    ll_vsync_started = 1;
    if (R_SUCCEEDED( rc = ll_thread( &ll_fence_thread, ll_fence_main ) )) ll_fence_started = 1;
    else
    {
        /* The refreshes alone say nothing of when frames are ready: off. The
         * thread that hears of them goes on, at no cost. */
        snprintf( line, sizeof(line), "[LATENCY] low latency unavailable: no thread for the GPU's fences (%#x)", rc );
        ll_trace( line );
        return -1;
    }
    return 1;
}

/* Starts them the first time, outside the lock (it asks vi for the event);
 * another thread's frames go as they are until then. Called with ll_lock
 * held, and leaves it so. */
static void ll_begin(void)
{
    int state;

    if (ll_state) return;
    low_latency_init( &ll, (int64_t)(armGetSystemTickFreq() / 1000) );
    ll_state = 2;
    mutexUnlock( &ll_lock );
    state = ll_start();
    mutexLock( &ll_lock );
    ll_state = state;
}

/* The program's thread handed a frame over at handed: when on, it waits for
 * the GPU and for its turn. present: at Direct3D's present, its frame on its
 * way to the queue. stride: the refreshes the frame takes (2 with a frame made
 * ahead of it). Called with ll_lock held, and leaves it unlocked. */
static void ll_pace( int64_t handed, int on, int present, int stride )
{
    int64_t now, begin;

    if (!on)
    {
        if (ll_active)
        {
            ll_active = 0;
            ll_follow = 0;
            ll_tail = ll_head;
            ll_pending_tail = ll_pending_head;
            low_latency_restart( &ll );
        }
        mutexUnlock( &ll_lock );
        return;
    }
    ll_begin();
    if (ll_state != 1)
    {
        mutexUnlock( &ll_lock );
        return;
    }
    if (!ll_traced)
    {
        ll_traced = 1;
        mutexUnlock( &ll_lock );
        ll_trace( "[LATENCY] low latency: frames follow the screen's refreshes and the GPU's fences" );
        mutexLock( &ll_lock );
    }
    ll_active = 1;
    low_latency_stride( &ll, stride );
    /* The time from a hand-over to the queue is Direct3D's: an OpenGL swap
     * queues its frame itself. */
    if (!present) ll.lag = 0;
    if (present)
    {
        ll_pending_drop( handed );
        if (ll_pending_head - ll_pending_tail >= LOW_LATENCY_PENDING) ll_pending_tail++;
        ll_pending[ll_pending_head++ % LOW_LATENCY_PENDING] = handed;
        if (ll.period) ll.presents++;
    }
    /* The GPU: one frame to do after the one it is on, at most, and for
     * Direct3D one more in its command stream. */
    if (ll_in_flight() >= low_latency_most_in_flight( &ll, present ))
    {
        int64_t limit = handed + LOW_LATENCY_GPU_WAIT * (ll.period ? ll.period : 20 * ll.ms);
        unsigned int most = low_latency_most_in_flight( &ll, present );

        while (ll_in_flight() >= most)
        {
            int64_t left = limit - (int64_t)armGetSystemTick();

            if (left <= 0) break;
            condvarWaitTimeout( &ll_ready_wake, &ll_lock, armTicksToNs( (u64)left ) );
        }
    }
    now = (int64_t)armGetSystemTick();
    begin = low_latency_begin( &ll, handed, now, ll_in_flight() );
    mutexUnlock( &ll_lock );
    if (begin > now) svcSleepThread( (s64)armTicksToNs( (u64)(begin - now) ) );
}

/* The screen's refreshes, for frame generation (dlls/win32u/vulkan.c): when
 * the latest was and how far apart they are, in milliseconds of the system's
 * tick. Returns 1 with both, 0 while they are still being measured, -1 when
 * they cannot be had. Whether low latency is on makes no difference. */
int wine_nx_low_latency_refresh( double *vsync, double *period )
{
    int ret = 0;

    mutexLock( &ll_lock );
    ll_begin();
    if (ll_state != 2 && !ll_vsync_started) ret = -1;
    else if (ll.vsync && ll.period)
    {
        *vsync = (double)ll.vsync / ll.ms;
        *period = (double)ll.period / ll.ms;
        ret = 1;
    }
    mutexUnlock( &ll_lock );
    return ret;
}

/* After the program's thread swapped a frame to the screen, at a swap
 * interval of interval (0 when FPSLocker paces it otherwise), as frames
 * frames (2 with one frame generation made ahead of it). */
void wine_nx_low_latency_frame( int interval, int frames )
{
    int64_t handed = (int64_t)armGetSystemTick();
    int on = __atomic_load_n( &wine_nx_low_latency, __ATOMIC_RELAXED ) && interval == 1;

    mutexLock( &ll_lock );
    ll_swap_last = handed;
    ll_swap_interval = interval;
    if (ll_present_last && handed - ll_present_last < (int64_t)(armGetSystemTickFreq() / 4))
    {
        /* Direct3D takes the turns at its present: this is wined3d's command
         * stream swapping the frame it handed over. */
        mutexUnlock( &ll_lock );
        return;
    }
    if (wine_nx_framegen_active && wine_nx_framegen_active())
    {
        /* As at Direct3D's present below. */
        ll_pace( handed, 0, 0, 1 );
        wine_nx_framegen_turn( 0 );
        return;
    }
    ll_pace( handed, on, 0, frames );
}

/* At Direct3D's present on the program's thread (wined3d, Carafe's DXVK,
 * through win32u), at a swap interval of interval: waits for the next
 * frame's turn. Returns 0 when low latency cannot be had at all, which the
 * callers take as not to ask again. */
int wine_nx_low_latency_present( unsigned long interval )
{
    int64_t handed = (int64_t)armGetSystemTick();
    int on = __atomic_load_n( &wine_nx_low_latency, __ATOMIC_RELAXED ), first = 0;

    mutexLock( &ll_lock );
    if (wine_nx_framegen_active && wine_nx_framegen_active())
    {
        /* Frame generation has the screen: the next frame's turn is its. */
        ll_present_last = handed;
        ll_pace( handed, 0, 1, 1 );
        wine_nx_framegen_turn( 1 );
        return 1;
    }
    if (ll_state < 0)
    {
        mutexUnlock( &ll_lock );
        return 0;
    }
    ll_present_last = handed;
    /* wined3d's swap under it: its interval, as the VSync setting and
     * FPSLocker made it, is what reaches the screen, not the game's. */
    if (ll_swap_last && handed - ll_swap_last < (int64_t)(armGetSystemTickFreq() / 4))
        on = on && ll_swap_interval == 1;
    else
        on = on && interval == 1;
    if (on && ll_state == 1 && !ll_present_traced) ll_present_traced = first = 1;
    ll_pace( handed, on, 1, 1 );
    if (first) ll_trace( "[LATENCY] low latency: Direct3D's present takes the frames' turns, on the program's thread" );
    return 1;
}

/* The program's own time for a frame lately, from its beginning to its
 * hand-over, in microseconds, for the automatic refresh rate (saltynx.c,
 * refresh_auto.h); 0 while low latency does not take the frames' turns. It
 * leaves out the wait for the frame's turn, so a game held to the screen's
 * rate says how much faster it could go. */
unsigned int wine_nx_low_latency_work_us( void )
{
    int64_t now = (int64_t)armGetSystemTick(), cpu = 0, ms = 0;

    mutexLock( &ll_lock );
    if (ll_active && ll_state == 1 && ll.cpu > 0 && ll.began && now - ll.began < (int64_t)armGetSystemTickFreq())
    {
        cpu = ll.cpu;
        ms = ll.ms;
    }
    mutexUnlock( &ll_lock );
    return cpu && ms ? (unsigned int)(cpu * 1000 / ms) : 0;
}

/* The [LATENCY] line since the last, into line; 0 when no frame was queued. */
int wine_nx_low_latency_report( char *line, size_t size )
{
    int written;

    mutexLock( &ll_lock );
    if (!ll.ms) low_latency_init( &ll, (int64_t)(armGetSystemTickFreq() / 1000) );
    written = low_latency_report( &ll, ll_state == 1 && __atomic_load_n( &wine_nx_low_latency, __ATOMIC_RELAXED ),
                                  ll_queued, ll_behind, line, size );
    ll_queued = ll_behind = 0;
    mutexUnlock( &ll_lock );
    return written;
}

/* At the program's end (runtime.c): a thread that is never closed keeps the
 * heap pages of its stack lent to the kernel, and with a page lent the loader
 * cannot take the process back, so the console went to the HOME menu instead of
 * the launcher. Each thread notices within a tenth of a second (the vsync wait's
 * timeout) or at once (the fence thread's wake), or after its fence wait. */
void wine_nx_low_latency_stop( void );
void wine_nx_low_latency_stop( void )
{
    __atomic_store_n( &ll_stopping, 1, __ATOMIC_RELEASE );
    if (ll_fence_started)
    {
        mutexLock( &ll_lock );
        condvarWakeAll( &ll_fence_wake );
        mutexUnlock( &ll_lock );
        threadWaitForExit( &ll_fence_thread );
        threadClose( &ll_fence_thread );
        ll_fence_started = 0;
    }
    if (ll_vsync_started)
    {
        threadWaitForExit( &ll_vsync_thread );
        threadClose( &ll_vsync_thread );
        eventClose( &ll_vsync_event );
        ll_vsync_started = 0;
    }
}
