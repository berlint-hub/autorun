/* Copyright 2026 Wine-NX contributors. LGPL-2.1-or-later. */
#include <malloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <switch.h>

/* A native thread's stack is a block of the heap libnx maps a second time
 * (svcMapMemory), and Horizon refuses a block that is still lent out: one a
 * driver freed while the GPU's or another process's mapping of it is not gone.
 * The next thread's stack comes out of the same freed block, so the thread is
 * not made, and Mesa then waits for one it never got: Anachronox stood still
 * with Zink, "Mesa queue gdrv: ..., not made", its EGL having just thrown
 * away five contexts it tried. The block is kept aside while another is
 * tried; what was wrong with it goes to the log. A thread refused for want of
 * a place is svcCreateThread's (horizon.c) and not tried again here. */

extern Result __real_threadCreate( Thread *thread, ThreadFunc entry, void *arg, void *stack, size_t size,
                                   int priority, int core );
extern void wine_nx_runtime_trace( const char *msg ) __attribute__((weak));

#define STACK_TRIES 8

/* Kernel results: the memory's state, or the range the stack would be at. */
static int stack_refused( Result rc )
{
    return rc == MAKERESULT( Module_Kernel, KernelError_InvalidMemoryState ) ||
           rc == MAKERESULT( Module_Kernel, KernelError_InvalidMemoryRange );
}

Result __wrap_threadCreate( Thread *thread, ThreadFunc entry, void *arg, void *stack, size_t size,
                            int priority, int core )
{
    void *aside[STACK_TRIES];
    unsigned int tries = 0, i;
    Result rc, first;

    first = rc = __real_threadCreate( thread, entry, arg, stack, size, priority, core );
    if (stack || !stack_refused( rc )) goto done;
    while (stack_refused( rc ) && tries < STACK_TRIES)
    {
        MemoryInfo info = {0};
        u32 page;
        char line[200];

        if (!(aside[tries] = memalign( 0x1000, size ))) break;
        if (&wine_nx_runtime_trace && R_SUCCEEDED(svcQueryMemory( &info, &page, (u64)aside[tries] )))
        {
            snprintf( line, sizeof(line), "[THREAD] a stack of %u KB refused (0x%x) at %p: %#llx bytes from %#llx of "
                      "type %#x, attributes %#x, lent %u times to devices and %u to processes", (unsigned int)(size >> 10),
                      rc, aside[tries], (unsigned long long)info.size, (unsigned long long)info.addr, info.type, info.attr,
                      info.device_refcount, info.ipc_refcount );
            wine_nx_runtime_trace( line );
        }
        tries++;
        rc = __real_threadCreate( thread, entry, arg, NULL, size, priority, core );
    }
    for (i = 0; i < tries; i++) free( aside[i] );
done:
    /* Any other failure is said where it is made, or meant (runtime.c's placeholders). */
    if (&wine_nx_runtime_trace && !stack && stack_refused( first ))
    {
        char line[120];

        snprintf( line, sizeof(line), "[THREAD] a native thread with %u KB of stack %s after %u more tries: 0x%x, then 0x%x",
                  (unsigned int)(size >> 10), R_SUCCEEDED(rc) ? "made" : "not made", tries, first, rc );
        wine_nx_runtime_trace( line );
    }
    return rc;
}
