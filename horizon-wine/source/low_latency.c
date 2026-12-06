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
 *   (wine_nx_low_latency_frame).
 * Frames are counted in any case, for the [LATENCY] line of the reports
 * (carafe_diag.c): how many were queued behind another, which is what low
 * latency takes away.
 */
#include <stdio.h>
#include <string.h>

#include <switch.h>

#include "low_latency.h"

extern void wine_nx_runtime_trace( const char *msg ) __attribute__((weak));

/* The program's setting (runtime.c), changed live by Carafe's menu. */
int wine_nx_low_latency = 1;

extern Result __real_viOpenDisplay( const char *name, ViDisplay *display );
extern Result __real_nwindowQueueBuffer( NWindow *nw, s32 slot, const NvMultiFence *fence );

/* Frames queued and not yet seen ready, at most; past it the oldest is taken
 * as ready, a thread that waits for fences being that far behind. */
#define LOW_LATENCY_RING 8u
/* How long the program's thread waits at most for the GPU, in refreshes. */
#define LOW_LATENCY_GPU_WAIT 3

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

static Mutex ll_lock;
static CondVar ll_fence_wake;    /* a frame for the fence thread */
static CondVar ll_ready_wake;    /* a frame was ready */
static struct low_latency ll;    /* all under ll_lock */
static struct low_latency_frame ll_ring[LOW_LATENCY_RING];
static unsigned int ll_head, ll_tail;  /* frames queued; seen ready */
static unsigned int ll_queued, ll_behind;  /* counted for the report */
static int ll_state;   /* 0 not started, 1 running, -1 not to be had */
static int ll_active;  /* frames go through it */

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

Result __wrap_nwindowQueueBuffer( NWindow *nw, s32 slot, const NvMultiFence *fence )
{
    int64_t queued = (int64_t)armGetSystemTick();
    Result rc = __real_nwindowQueueBuffer( nw, slot, fence );
    int behind;

    if (R_FAILED( rc )) return rc;
    behind = nwindowIsConsumerRunningBehind( nw );
    mutexLock( &ll_lock );
    ll_queued++;
    if (behind) ll_behind++;
    if (ll_active)
    {
        struct low_latency_frame *frame;

        if (ll_head - ll_tail >= LOW_LATENCY_RING) ll_tail++;
        frame = &ll_ring[ll_head++ % LOW_LATENCY_RING];
        frame->queued = queued;
        frame->behind = behind;
        if (fence) frame->fence = *fence;
        else frame->fence.num_fences = 0;
        condvarWakeOne( &ll_fence_wake );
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
    for (;;)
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
        while (ll_head == ll_tail) condvarWait( &ll_fence_wake, &ll_lock );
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

/* The two threads, once; -1 when the display's refreshes cannot be had. */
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
    if (R_FAILED( rc = ll_thread( &ll_fence_thread, ll_fence_main ) ))
    {
        /* The refreshes alone say nothing of when frames are ready: off. The
         * thread that hears of them goes on, at no cost. */
        snprintf( line, sizeof(line), "[LATENCY] low latency unavailable: no thread for the GPU's fences (%#x)", rc );
        ll_trace( line );
        return -1;
    }
    ll_trace( "[LATENCY] low latency: frames follow the screen's refreshes and the GPU's fences" );
    return 1;
}

/* After the program's thread swapped a frame to the screen, at a swap
 * interval of interval (0 when FPSLocker paces it otherwise). */
void wine_nx_low_latency_frame( int interval )
{
    int64_t handed = (int64_t)armGetSystemTick(), now, begin;
    int on = __atomic_load_n( &wine_nx_low_latency, __ATOMIC_RELAXED ) && interval == 1;
    int state;

    mutexLock( &ll_lock );
    if (!on)
    {
        if (ll_active)
        {
            ll_active = 0;
            ll_tail = ll_head;
            low_latency_restart( &ll );
        }
        mutexUnlock( &ll_lock );
        return;
    }
    if (!ll_state)
    {
        /* Started once, outside the lock (it asks vi for the event); another
         * thread's frames go as they are until then. */
        low_latency_init( &ll, (int64_t)(armGetSystemTickFreq() / 1000) );
        ll_state = -1;
        mutexUnlock( &ll_lock );
        state = ll_start();
        mutexLock( &ll_lock );
        ll_state = state;
    }
    if (ll_state < 0)
    {
        mutexUnlock( &ll_lock );
        return;
    }
    ll_active = 1;
    /* The GPU: one frame to do after the one it is on, at most. */
    if (ll_head - ll_tail >= 2)
    {
        int64_t limit = handed + LOW_LATENCY_GPU_WAIT * (ll.period ? ll.period : 20 * ll.ms);

        while (ll_head - ll_tail >= 2)
        {
            int64_t left = limit - (int64_t)armGetSystemTick();

            if (left <= 0) break;
            condvarWaitTimeout( &ll_ready_wake, &ll_lock, armTicksToNs( (u64)left ) );
        }
    }
    now = (int64_t)armGetSystemTick();
    begin = low_latency_begin( &ll, handed, now, ll_head - ll_tail );
    mutexUnlock( &ll_lock );
    if (begin > now) svcSleepThread( (s64)armTicksToNs( (u64)(begin - now) ) );
}

/* The [LATENCY] line since the last, into line; 0 when no frame was queued. */
int wine_nx_low_latency_report( char *line, size_t size )
{
    int written;

    mutexLock( &ll_lock );
    if (!ll.ms) low_latency_init( &ll, (int64_t)(armGetSystemTickFreq() / 1000) );
    written = low_latency_report( &ll, ll_state > 0 && __atomic_load_n( &wine_nx_low_latency, __ATOMIC_RELAXED ),
                                  ll_queued, ll_behind, line, size );
    ll_queued = ll_behind = 0;
    mutexUnlock( &ll_lock );
    return written;
}
