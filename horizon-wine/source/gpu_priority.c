/* Copyright 2026 Wine-NX contributors. LGPL-2.1-or-later. */
#include <stdio.h>
#include <switch.h>

/* The GPU takes frame generation's pictures before the program's work.
 *
 * Its channels, one for each of Vulkan's queues and each of nvc0's contexts,
 * get the GPU in turns: one with work to do for a slice of time, then the
 * next. Mesa asks for the same priority for all of them (nvkmd_switch_dev.c),
 * so a picture that is 1 to 2.6 ms of work was done after 2.5 to 7 ms, by the
 * logs, and after 7 to 13 at worst, as the program's next frame had its turns
 * in between. A picture has to be begun as long before its refresh as the
 * worst of them takes, and all of that is time the program's frames are shown
 * later. With the high priority its slices are longer, and a picture is done in
 * one or two of them. The program's frame waits for as much work as before, in
 * one piece, and the GPU changes between the two less often.
 *
 * Which channel is whose Mesa does not say, but the threads that hand the work
 * over do (wine_nx_framegen_own_work). Not quite: a thread that submits to one
 * queue may find another thread's work for another one there and hand that over
 * as well (vk_device_flush). So a channel is frame generation's when its last
 * ones all were.
 *
 * framegen-gpu-priority=false in settings.json leaves them all as Mesa has
 * them. */
int wine_nx_framegen_gpu_priority = 1;

#define OWN_IN_A_ROW 8
#define CHANNELS     8

/* The channels that were handed work of frame generation's. */
static struct
{
    u32 fd;
    unsigned int row;           /* so many times in a row, up to OWN_IN_A_ROW: it has the priority then */
} channels[CHANNELS];
static unsigned int count;      /* atomic, to be read without the lock */
static Mutex lock;

extern int wine_nx_framegen_own_work( void );
extern void wine_nx_runtime_trace( const char *line );
extern Result __real_nvGpuChannelKickoff( NvGpuChannel *channel );
extern void __real_nvGpuChannelClose( NvGpuChannel *channel );

/* Whether the channel is to get the priority now. */
static int is_time( u32 fd, int own )
{
    unsigned int i;
    int ret = 0;

    mutexLock( &lock );
    for (i = 0; i < count && channels[i].fd != fd; i++) {}
    if (i == count && own && count < CHANNELS)
    {
        channels[i].fd = fd;
        channels[i].row = 0;
        __atomic_store_n( &count, count + 1, __ATOMIC_RELAXED );
    }
    if (i < count && channels[i].row < OWN_IN_A_ROW)
    {
        channels[i].row = own ? channels[i].row + 1 : 0;
        ret = channels[i].row == OWN_IN_A_ROW;
    }
    mutexUnlock( &lock );
    return ret;
}

Result __wrap_nvGpuChannelKickoff( NvGpuChannel *channel )
{
    const int own = wine_nx_framegen_own_work();
    char line[160];
    Result res;

    if (wine_nx_framegen_gpu_priority && (own || __atomic_load_n( &count, __ATOMIC_RELAXED )) &&
        is_time( channel->base.fd, own ))
    {
        res = nvChannelSetPriority( &channel->base, NvChannelPriority_High );
        if (R_SUCCEEDED( res ))
            snprintf( line, sizeof(line), "[FRAMEGEN] the GPU takes its pictures before the program's work: channel %u has the "
                      "high priority (framegen-gpu-priority)", (unsigned int)channel->base.fd );
        else
            snprintf( line, sizeof(line), "[FRAMEGEN] the GPU takes its pictures in turn with the program's work: the high "
                      "priority for channel %u was refused, 0x%x", (unsigned int)channel->base.fd, (unsigned int)res );
        wine_nx_runtime_trace( line );
    }
    return __real_nvGpuChannelKickoff( channel );
}

/* The next one may get its number. */
void __wrap_nvGpuChannelClose( NvGpuChannel *channel )
{
    unsigned int i;

    if (channel->base.has_init && __atomic_load_n( &count, __ATOMIC_RELAXED ))
    {
        mutexLock( &lock );
        for (i = 0; i < count && channels[i].fd != channel->base.fd; i++) {}
        if (i < count)
        {
            channels[i] = channels[count - 1];
            __atomic_store_n( &count, count - 1, __ATOMIC_RELAXED );
        }
        mutexUnlock( &lock );
    }
    __real_nvGpuChannelClose( channel );
}
