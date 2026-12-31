/* Host test: frame generation (source/framegen.c), all of it, below a Vulkan
 * program on Mesa's lavapipe. The screen is one in memory: a swapchain of three
 * images whose newest is shown at each of its refreshes, a timer's; or, as the
 * console's looks to be, taken up at one and shown from the next. The program
 * draws a scene that moves sideways. What each refresh showed is read back, and
 * where the scene was in it is measured: a screen that shows every moment in
 * its turn moves by the same step each time.
 *
 *   framegen [-v] [test...]    -v: what frame generation logs, and each step
 *
 * With Khronos' validation layer installed, anything it says is a failure. */
#include "../source/framegen.c"
#include "../source/framegen_depth_keys.h"

_Static_assert( FRAMEGEN_DEPTH_KEYS == WINE_NX_DEPTH_ADJUSTS && WINE_NX_DEPTH_BUFFER == 0 && WINE_NX_DEPTH_FLIP == 1 &&
                WINE_NX_DEPTH_REVERSED == 2 && WINE_NX_DEPTH_VALUES == 3 && WINE_NX_DEPTH_FAR == 4 && WINE_NX_DEPTH_VIEW == 5,
                "the settings' keys are in this order" );

#include <dlfcn.h>

#include "../../dlls/win32u/fshack_fsr.h"

/* win32u's plain scaler, cut out of dlls/win32u/vulkan.c by who builds this. */
#if defined(__has_include)
#if __has_include("blit_comp_spv.h")
#include "blit_comp_spv.h"
#define HAVE_BLIT 1
#endif
#endif

#define WIDTH    320u
#define HEIGHT   180u
#define PERIOD   40.0       /* ms between the screen's refreshes; lavapipe has a picture to make in it */
#define SHOTS    400u
#define TURNS    10u        /* the program's frames on their way */
#define EDGE     28u        /* pixels at the picture's edges the measuring leaves out: what comes in there */

#define TEST_INSTANCE_FUNCS(F) F(CreateDevice) F(DestroyInstance) F(EnumeratePhysicalDevices) F(GetDeviceProcAddr) \
    F(GetPhysicalDeviceFeatures)
#define TEST_DEVICE_FUNCS(F) F(CmdCopyBufferToImage) F(CmdCopyImageToBuffer) F(DestroyDevice) F(DeviceWaitIdle) \
    F(GetDeviceQueue)

static struct
{
#define F(name) PFN_vk##name name;
    TEST_INSTANCE_FUNCS(F) TEST_DEVICE_FUNCS(F)
#undef F
} test;
static struct funcs real;                   /* the driver's own */

static PFN_vkGetInstanceProcAddr instance_proc;
static VkInstance instance;
static VkPhysicalDevice physical;
static VkDevice device;
static VkQueue queue;                       /* lavapipe has one, the program's and frame generation's */
static uint32_t family;
static VkPhysicalDeviceMemoryProperties memory;
static VkDebugUtilsMessengerEXT messenger;
static pthread_mutex_t queue_lock;
static VkCommandPool pool;                  /* the screen's and the overlay's; under queue_lock */

static int verbose, failures, complaints;
static const char *testing = "";

#define CHECK(x) do { VkResult r_ = (x); if (r_) { fprintf( stderr, "%s:%d: %s: %d\n", __FILE__, __LINE__, #x, r_ ); exit( 1 ); } } while (0)

static void __attribute__((format(printf, 2, 3))) expect( int good, const char *format, ... )
{
    va_list args;

    if (good && !verbose) return;
    printf( "%s%s: ", good ? "  ok    " : "  WRONG ", testing );
    va_start( args, format );
    vprintf( format, args );
    va_end( args );
    printf( "\n" );
    fflush( stdout );
    if (!good) failures++;
}

/* What the runtime writes to its log. */
void wine_nx_runtime_trace( const char *line )
{
    if (verbose) printf( "        %s\n", line );
}

/* ------------------------------------------------------------------------- */
/* The screen */

enum { SCREEN_FREE, SCREEN_ACQUIRED, SCREEN_QUEUED, SCREEN_SHOWN };

struct shot
{
    unsigned char *pixels;
    int fresh;                  /* a new picture at this refresh */
};

static struct screen
{
    uint32_t width, height;
    pthread_mutex_t lock;
    pthread_cond_t changed;
    pthread_t thread;
    int stop, recording;
    struct
    {
        VkImage image;
        VkBuffer buffer;
        VkDeviceMemory memory, buffer_memory;
        void *mapped;
        VkCommandBuffer cmd;
        VkFence fence, given;   /* the copy's; and what AcquireNextImageKHR was given for it, */
        int state, used;
        int kept;               /* not signalled yet: it is given back, and still on the screen */
        unsigned int back;      /* the refresh it left the screen at, */
        unsigned int turn;      /* and when it was given back, counted */
        double done;            /* its picture is, not before that */
    } images[3];
    int queued, shown;
    /* Taken up at a refresh, a picture is on the screen from the next one on;
     * from the one after that when it was not done; never two at once. */
    int two_steps;
    int taken[3];               /* the pictures taken up, and at which refresh they are due */
    unsigned int due[3], taken_count, turns, last_due;
    int latest;                 /* the image presented last */
    int late;                   /* the GPU is done with the next picture this long after it is due: */
#define LATE (0.7 * PERIOD)     /* so slow that beginning one earlier is no help */
    double vsync;
    unsigned int refreshes, presents, dropped, empty;
    unsigned int fail_after;    /* presents until it answers this; 0 never */
    VkResult fail_with;
    struct shot shots[SHOTS];
    unsigned int shot_count;
} screen;

static VkDeviceMemory memory_for( VkMemoryRequirements need, VkMemoryPropertyFlags wanted )
{
    VkMemoryAllocateInfo info = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
    VkDeviceMemory ret;
    uint32_t i;

    for (i = 0; i < memory.memoryTypeCount; i++)
        if ((need.memoryTypeBits & (1u << i)) && (memory.memoryTypes[i].propertyFlags & wanted) == wanted) break;
    info.allocationSize = need.size;
    info.memoryTypeIndex = i;
    CHECK( real.AllocateMemory( device, &info, NULL, &ret ) );
    return ret;
}

static void *staging_make( VkDeviceSize size, VkBuffer *buffer, VkDeviceMemory *buffer_memory )
{
    VkBufferCreateInfo info = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
    VkMemoryRequirements need;
    void *mapped;

    info.size = size;
    info.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    CHECK( real.CreateBuffer( device, &info, NULL, buffer ) );
    real.GetBufferMemoryRequirements( device, *buffer, &need );
    *buffer_memory = memory_for( need, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT );
    CHECK( real.BindBufferMemory( device, *buffer, *buffer_memory, 0 ) );
    CHECK( real.MapMemory( device, *buffer_memory, 0, VK_WHOLE_SIZE, 0, &mapped ) );
    return mapped;
}

static VkCommandBuffer cmd_make( VkCommandPool from )
{
    VkCommandBufferAllocateInfo info = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
    VkCommandBuffer cmd;

    info.commandPool = from;
    info.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    info.commandBufferCount = 1;
    CHECK( real.AllocateCommandBuffers( device, &info, &cmd ) );
    return cmd;
}

static VkFence fence_make( void )
{
    VkFenceCreateInfo info = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    VkFence fence;

    CHECK( real.CreateFence( device, &info, NULL, &fence ) );
    return fence;
}

static VkSemaphore semaphore_make( void )
{
    VkSemaphoreCreateInfo info = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
    VkSemaphore semaphore;

    CHECK( real.CreateSemaphore( device, &info, NULL, &semaphore ) );
    return semaphore;
}

static VkCommandPool pool_make( void )
{
    VkCommandPoolCreateInfo info = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
    VkCommandPool ret;

    info.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    info.queueFamilyIndex = family;
    CHECK( real.CreateCommandPool( device, &info, NULL, &ret ) );
    return ret;
}

static void cmd_begin( VkCommandBuffer cmd )
{
    VkCommandBufferBeginInfo info = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };

    CHECK( real.BeginCommandBuffer( cmd, &info ) );
}

static void layout_change( VkCommandBuffer cmd, VkImage image, VkImageLayout from, VkAccessFlags from_access,
                           VkPipelineStageFlags from_stage, VkImageLayout to, VkAccessFlags to_access,
                           VkPipelineStageFlags to_stage )
{
    VkImageMemoryBarrier barrier = image_barrier( image, from, from_access, to, to_access );

    real.CmdPipelineBarrier( cmd, from_stage, to_stage, 0, 0, NULL, 0, NULL, 1, &barrier );
}

static VkBufferImageCopy whole_copy( uint32_t width, uint32_t height )
{
    VkBufferImageCopy copy = { 0 };

    copy.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    copy.imageSubresource.layerCount = 1;
    copy.imageExtent.width = width;
    copy.imageExtent.height = height;
    copy.imageExtent.depth = 1;
    return copy;
}

/* The program's Low latency setting. */
int wine_nx_low_latency = 1;

/* A GPU that takes so many ms for what is handed to it with a fence: until then
 * the fence is not signalled for who only looks. */
static struct { double takes; struct { VkFence fence; double at; } handed[64]; unsigned int count; } gpu;

/* Or for each of the program's frames, one after the other: neither for who
 * waits, and that is what its clock says. The pictures are done as they are. */
static struct { double takes, done; double slots[FG_IMAGES]; } queued;

/* The program's image the fence is of, FG_IMAGES for others. */
static unsigned int slot_of( VkFence fence )
{
    unsigned int i;

    for (i = 0; live && i < live->slot_count && (!fence || live->slots[i].fence != fence); i++) {}
    return live && i < live->slot_count ? i : FG_IMAGES;
}

/* When the GPU is done with that image, 0 when it is. */
static double queued_until( VkFence fence )
{
    const unsigned int slot = queued.takes > 0.0 ? slot_of( fence ) : FG_IMAGES;
    double until = 0.0;

    if (slot == FG_IMAGES) return 0.0;
    pthread_mutex_lock( &queue_lock );
    if (queued.slots[slot] > wine_nx_framegen_now()) until = queued.slots[slot];
    pthread_mutex_unlock( &queue_lock );
    return until;
}

/* What is for a queue of frame generation's own is marked as that, for the GPU
 * to take it first (gpu_priority.c): a picture, and with pictures from outside
 * a frame's work; not that work on the program's queue. */
static unsigned int marks_wrong, marks_right[2];

static void look_at_mark( VkFence fence )
{
    const int own = wine_nx_framegen_own_work();
    int wanted = -1;
    unsigned int i;

    if (!live || !fence) return;
    for (i = 0; i < FG_JOBS; i++) if (fence == live->jobs[i].fence || fence == live->jobs[i].drawn) wanted = 1;
    if (slot_of( fence ) < FG_IMAGES) wanted = live->from_outside;
    if (wanted < 0) return;
    if (own == wanted) marks_right[wanted]++;
    else marks_wrong++;
}

static VkResult VKAPI_CALL hook_QueueSubmit( VkQueue to, uint32_t count, const VkSubmitInfo *infos, VkFence fence )
{
    VkResult res;

    pthread_mutex_lock( &queue_lock );
    look_at_mark( fence );
    if (gpu.takes > 0.0 && fence)
    {
        gpu.handed[gpu.count % 64].fence = fence;
        gpu.handed[gpu.count++ % 64].at = wine_nx_framegen_now();
    }
    if (queued.takes > 0.0 && slot_of( fence ) < FG_IMAGES)
    {
        queued.done = fmax( queued.done, wine_nx_framegen_now() ) + queued.takes;
        queued.slots[slot_of( fence )] = queued.done;
    }
    res = real.QueueSubmit( to, count, infos, fence );
    pthread_mutex_unlock( &queue_lock );
    return res;
}

static VkResult VKAPI_CALL hook_QueueWaitIdle( VkQueue of )
{
    VkResult res;

    pthread_mutex_lock( &queue_lock );
    res = real.QueueWaitIdle( of );
    pthread_mutex_unlock( &queue_lock );
    return res;
}

static VkResult VKAPI_CALL hook_GetSwapchainImagesKHR( VkDevice of, VkSwapchainKHR swapchain, uint32_t *count, VkImage *images )
{
    unsigned int i;

    (void)of; (void)swapchain;
    for (i = 0; images && i < 3; i++) images[i] = screen.images[i].image;
    *count = 3;
    return VK_SUCCESS;
}

/* The fence is one of AcquireNextImageKHR's, which the driver never sees: the
 * image it says is free, 3 for others. Under screen.lock. */
static unsigned int given_for( VkFence fence )
{
    unsigned int i;

    for (i = 0; i < 3 && (!fence || screen.images[i].given != fence); i++) {}
    return i;
}

static VkResult VKAPI_CALL hook_GetFenceStatus( VkDevice of, VkFence fence )
{
    if (gpu.takes > 0.0)
    {
        double at = 0.0;
        unsigned int k;

        pthread_mutex_lock( &queue_lock );
        for (k = 0; k < 64 && k < gpu.count; k++) if (gpu.handed[k].fence == fence && gpu.handed[k].at > at) at = gpu.handed[k].at;
        pthread_mutex_unlock( &queue_lock );
        if (at && wine_nx_framegen_now() < at + gpu.takes) return VK_NOT_READY;
    }
    if (queued_until( fence )) return VK_NOT_READY;
    unsigned int i;
    int kept;

    pthread_mutex_lock( &screen.lock );
    kept = (i = given_for( fence )) < 3 && screen.images[i].kept;
    pthread_mutex_unlock( &screen.lock );
    return i == 3 ? real.GetFenceStatus( of, fence ) : kept ? VK_NOT_READY : VK_SUCCESS;
}

static VkResult VKAPI_CALL hook_WaitForFences( VkDevice of, uint32_t count, const VkFence *fences, VkBool32 all, uint64_t timeout )
{
    double until = wine_nx_framegen_now() + timeout / 1000000.0, left;
    unsigned int f, i;
    VkResult res;

    for (f = 0; f < count; f++)
    {
        pthread_mutex_lock( &screen.lock );
        for (i = given_for( fences[f] ); i < 3 && screen.images[i].kept; )
        {
            if ((left = until - wine_nx_framegen_now()) <= 0.0) break;
            wait_for( &screen.changed, &screen.lock, left );
        }
        res = i < 3 && screen.images[i].kept ? VK_TIMEOUT : VK_SUCCESS;
        /* The picture in it, whose fence comes with this one. */
        left = i < 3 && count == 2 && (int)i == screen.latest ? screen.images[i].done - wine_nx_framegen_now() : 0.0;
        pthread_mutex_unlock( &screen.lock );
        if (left > 0.0) sleep_for( left );
        if ((left = queued_until( fences[f] )))
        {
            sleep_for( fmin( left, until ) - wine_nx_framegen_now() );
            if (left > until) return VK_TIMEOUT;
        }
        if (i == 3) res = real.WaitForFences( of, 1, &fences[f], all, timeout );
        if (res) return res;
    }
    return VK_SUCCESS;
}

/* The last stamp of a frame's: when the GPU was done with it. */
static VkResult VKAPI_CALL hook_GetQueryPoolResults( VkDevice of, VkQueryPool from, uint32_t first, uint32_t count, size_t size,
                                                     void *data, VkDeviceSize stride, VkQueryResultFlags flags )
{
    VkResult res = real.GetQueryPoolResults( of, from, first, count, size, data, stride, flags );

    if (!res && queued.takes > 0.0 && count == 1 && first < FG_STAMPS * FG_IMAGES && first % FG_STAMPS == FG_STAMPS - 1)
    {
        pthread_mutex_lock( &queue_lock );
        *(uint64_t *)data = (uint64_t)(queued.slots[first / FG_STAMPS] * 1000000.0);
        pthread_mutex_unlock( &queue_lock );
    }
    return res;
}

static VkResult VKAPI_CALL hook_ResetFences( VkDevice of, uint32_t count, const VkFence *fences )
{
    unsigned int f, i;
    VkResult res;

    for (f = 0; f < count; f++)
    {
        pthread_mutex_lock( &screen.lock );
        if ((i = given_for( fences[f] )) < 3)
        {
            if (screen.images[i].kept) expect( 0, "the fence of an image the screen still has is reset" );
            screen.images[i].given = VK_NULL_HANDLE;
        }
        pthread_mutex_unlock( &screen.lock );
        if (i == 3 && (res = real.ResetFences( of, 1, &fences[f] ))) return res;
    }
    return VK_SUCCESS;
}

static VkResult VKAPI_CALL hook_AcquireNextImageKHR( VkDevice of, VkSwapchainKHR swapchain, uint64_t timeout,
                                                     VkSemaphore semaphore, VkFence fence, uint32_t *image )
{
    double until = wine_nx_framegen_now() + timeout / 1000000.0, left;
    VkSubmitInfo info = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO };
    unsigned int i, k;

    (void)of; (void)swapchain;
    pthread_mutex_lock( &screen.lock );
    if (given_for( fence ) < 3) expect( 0, "a fence for an image that is another's still" );
    for (;;)
    {
        for (i = 3, k = 0; k < 3; k++)
            if (screen.images[k].state == SCREEN_FREE && (i == 3 || screen.images[k].turn < screen.images[i].turn)) i = k;
        if (i < 3) break;
        if ((left = until - wine_nx_framegen_now()) <= 0.0)
        {
            pthread_mutex_unlock( &screen.lock );
            return timeout ? VK_TIMEOUT : VK_NOT_READY;
        }
        wait_for( &screen.changed, &screen.lock, left );
    }
    screen.images[i].state = SCREEN_ACQUIRED;
    screen.images[i].given = fence;
    pthread_mutex_unlock( &screen.lock );
    if (screen.images[i].used)
    {
        CHECK( real.WaitForFences( device, 1, &screen.images[i].fence, VK_TRUE, UINT64_MAX ) );
        CHECK( real.ResetFences( device, 1, &screen.images[i].fence ) );
        screen.images[i].used = 0;
    }
    info.signalSemaphoreCount = semaphore != VK_NULL_HANDLE;
    info.pSignalSemaphores = &semaphore;
    *image = i;
    return hook_QueueSubmit( queue, 1, &info, VK_NULL_HANDLE );
}

/* Under screen.lock: the program may have the image again. */
static void give_back( int i )
{
    screen.images[i].state = SCREEN_FREE;
    screen.images[i].turn = ++screen.turns;
    pthread_cond_broadcast( &screen.changed );
}

static VkResult VKAPI_CALL hook_QueuePresentKHR( VkQueue to, const VkPresentInfoKHR *present )
{
    const uint32_t i = present->pImageIndices[0];
    VkPipelineStageFlags stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
    VkSubmitInfo info = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO };
    VkBufferImageCopy copy = whole_copy( screen.width, screen.height );
    VkCommandBuffer cmd = screen.images[i].cmd;
    VkResult refused;

    if (present->swapchainCount != 1 || i > 2 || screen.images[i].state != SCREEN_ACQUIRED)
        expect( 0, "an image presented that was not acquired" );
    pthread_mutex_lock( &screen.lock );
    screen.presents++;
    refused = screen.fail_after && !--screen.fail_after ? screen.fail_with : VK_SUCCESS;
    pthread_mutex_unlock( &screen.lock );
    if (refused) return refused;
    pthread_mutex_lock( &queue_lock );
    cmd_begin( cmd );
    layout_change( cmd, screen.images[i].image, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, 0, VK_PIPELINE_STAGE_TRANSFER_BIT,
                   VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT );
    test.CmdCopyImageToBuffer( cmd, screen.images[i].image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, screen.images[i].buffer,
                               1, &copy );
    CHECK( real.EndCommandBuffer( cmd ) );
    info.waitSemaphoreCount = present->waitSemaphoreCount;
    info.pWaitSemaphores = present->pWaitSemaphores;
    info.pWaitDstStageMask = &stage;
    info.commandBufferCount = 1;
    info.pCommandBuffers = &cmd;
    CHECK( real.QueueSubmit( to, 1, &info, screen.images[i].fence ) );
    pthread_mutex_unlock( &queue_lock );
    pthread_mutex_lock( &screen.lock );
    screen.images[i].used = 1;
    screen.images[i].state = SCREEN_QUEUED;
    screen.images[i].done = 0.0;
    if (screen.late && wine_nx_framegen_now() < screen.vsync + PERIOD - 2.0)
    {
        screen.images[i].done = screen.vsync + PERIOD + LATE;
        screen.late = 0;
    }
    if (screen.queued >= 0)
    {
        /* Never shown: the newest is. */
        give_back( screen.queued );
        screen.dropped++;
    }
    screen.queued = screen.latest = i;
    pthread_mutex_unlock( &screen.lock );
    return VK_SUCCESS;
}

/* Under screen.lock: a picture is done, at the refresh at which it was there to
 * be drawn in from only now on too, when it is not. */
static int picture_done( int i, double now )
{
    return now >= screen.images[i].done && screen.images[i].back < screen.refreshes &&
           !real.GetFenceStatus( device, screen.images[i].fence );
}

/* A refresh of the screen's, under screen.lock: whether it shows a new picture. */
static int refresh_at_once( void )
{
    if (screen.queued < 0) return 0;
    if (real.GetFenceStatus( device, screen.images[screen.queued].fence ))
    {
        screen.empty++;
        return 0;
    }
    if (screen.shown >= 0) give_back( screen.shown );
    screen.shown = screen.queued;
    screen.images[screen.shown].state = SCREEN_SHOWN;
    screen.queued = -1;
    return 1;
}

static int refresh_in_two_steps( double now )
{
    const int i = screen.taken[0];
    int fresh = 0, before;

    if (screen.taken_count && screen.refreshes >= screen.due[0] && picture_done( i, now ))
    {
        if (screen.shown >= 0)
        {
            screen.images[screen.shown].kept = 0;
            screen.images[screen.shown].back = screen.refreshes;
        }
        screen.shown = i;
        memmove( screen.taken, screen.taken + 1, 2 * sizeof(screen.taken[0]) );
        memmove( screen.due, screen.due + 1, 2 * sizeof(screen.due[0]) );
        screen.taken_count--;
        fresh = 1;
    }
    if (screen.queued >= 0)
    {
        before = screen.taken_count ? screen.taken[screen.taken_count - 1] : screen.shown;
        screen.taken[screen.taken_count] = screen.queued;
        screen.due[screen.taken_count] = screen.refreshes + (picture_done( screen.queued, now ) ? 1 : 2);
        if (screen.due[screen.taken_count] <= screen.last_due) screen.due[screen.taken_count] = screen.last_due + 1;
        screen.last_due = screen.due[screen.taken_count++];
        screen.images[screen.queued].state = SCREEN_SHOWN;
        screen.queued = -1;
        /* The one before it may be drawn in, once this one is on the screen. */
        if (before >= 0)
        {
            screen.images[before].kept = 1;
            give_back( before );
        }
    }
    return fresh;
}

static void *screen_thread( void *arg )
{
    double next = wine_nx_framegen_now() + PERIOD;
    struct shot *shot;
    int fresh;

    (void)arg;
    while (!__atomic_load_n( &screen.stop, __ATOMIC_ACQUIRE ))
    {
        sleep_for( next - wine_nx_framegen_now() );
        pthread_mutex_lock( &screen.lock );
        screen.refreshes++;
        fresh = screen.two_steps ? refresh_in_two_steps( next ) : refresh_at_once();
        screen.vsync = next;
        if (screen.recording && screen.shown >= 0 && screen.shot_count < SHOTS)
        {
            shot = &screen.shots[screen.shot_count++];
            if (!shot->pixels) shot->pixels = malloc( 4 * screen.width * screen.height );
            memcpy( shot->pixels, screen.images[screen.shown].mapped, 4 * screen.width * screen.height );
            shot->fresh = fresh;
        }
        pthread_cond_broadcast( &screen.changed );
        pthread_mutex_unlock( &screen.lock );
        next += PERIOD;
    }
    return NULL;
}

static int screen_clock( void *context, double *vsync, double *period )
{
    if (context != &screen) expect( 0, "the clock's context" );
    pthread_mutex_lock( &screen.lock );
    *vsync = screen.vsync;
    *period = screen.vsync ? PERIOD : 0.0;
    pthread_mutex_unlock( &screen.lock );
    return *period > 0.0;
}

static void screen_open( uint32_t width, uint32_t height )
{
    VkImageCreateInfo info = { .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
    VkMemoryRequirements need;
    unsigned int i;

    memset( &screen, 0, sizeof(screen) );
    screen.width = width;
    screen.height = height;
    screen.queued = screen.shown = screen.latest = -1;
    pthread_mutex_init( &screen.lock, NULL );
    pthread_cond_init( &screen.changed, NULL );
    pool = pool_make();
    info.imageType = VK_IMAGE_TYPE_2D;
    info.format = VK_FORMAT_B8G8R8A8_UNORM;
    info.extent.width = width;
    info.extent.height = height;
    info.extent.depth = info.mipLevels = info.arrayLayers = 1;
    info.samples = VK_SAMPLE_COUNT_1_BIT;
    info.tiling = VK_IMAGE_TILING_OPTIMAL;
    info.usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    for (i = 0; i < 3; i++)
    {
        CHECK( real.CreateImage( device, &info, NULL, &screen.images[i].image ) );
        real.GetImageMemoryRequirements( device, screen.images[i].image, &need );
        screen.images[i].memory = memory_for( need, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT );
        CHECK( real.BindImageMemory( device, screen.images[i].image, screen.images[i].memory, 0 ) );
        screen.images[i].mapped = staging_make( 4 * width * height, &screen.images[i].buffer, &screen.images[i].buffer_memory );
        screen.images[i].cmd = cmd_make( pool );
        screen.images[i].fence = fence_make();
    }
    pthread_create( &screen.thread, NULL, screen_thread, NULL );
}

static void screen_close( void )
{
    unsigned int i;

    __atomic_store_n( &screen.stop, 1, __ATOMIC_RELEASE );
    pthread_join( screen.thread, NULL );
    pthread_mutex_lock( &queue_lock );
    CHECK( test.DeviceWaitIdle( device ) );
    pthread_mutex_unlock( &queue_lock );
    for (i = 0; i < 3; i++)
    {
        real.DestroyImage( device, screen.images[i].image, NULL );
        real.FreeMemory( device, screen.images[i].memory, NULL );
        real.DestroyBuffer( device, screen.images[i].buffer, NULL );
        real.FreeMemory( device, screen.images[i].buffer_memory, NULL );
        real.DestroyFence( device, screen.images[i].fence, NULL );
    }
    real.DestroyCommandPool( device, pool, NULL );
    for (i = 0; i < SHOTS; i++) free( screen.shots[i].pixels );
    pthread_cond_destroy( &screen.changed );
    pthread_mutex_destroy( &screen.lock );
}

static void record_shots( int on )
{
    pthread_mutex_lock( &screen.lock );
    if (on) screen.shot_count = 0;
    screen.recording = on;
    pthread_mutex_unlock( &screen.lock );
}

static PFN_vkVoidFunction VKAPI_CALL hook_device_proc( VkDevice of, const char *name )
{
    if (!strcmp( name, "vkQueueSubmit" )) return (PFN_vkVoidFunction)hook_QueueSubmit;
    if (!strcmp( name, "vkQueueWaitIdle" )) return (PFN_vkVoidFunction)hook_QueueWaitIdle;
    if (!strcmp( name, "vkGetSwapchainImagesKHR" )) return (PFN_vkVoidFunction)hook_GetSwapchainImagesKHR;
    if (!strcmp( name, "vkAcquireNextImageKHR" )) return (PFN_vkVoidFunction)hook_AcquireNextImageKHR;
    if (!strcmp( name, "vkQueuePresentKHR" )) return (PFN_vkVoidFunction)hook_QueuePresentKHR;
    if (!strcmp( name, "vkGetFenceStatus" )) return (PFN_vkVoidFunction)hook_GetFenceStatus;
    if (!strcmp( name, "vkWaitForFences" )) return (PFN_vkVoidFunction)hook_WaitForFences;
    if (!strcmp( name, "vkResetFences" )) return (PFN_vkVoidFunction)hook_ResetFences;
    if (!strcmp( name, "vkGetQueryPoolResults" )) return (PFN_vkVoidFunction)hook_GetQueryPoolResults;
    return test.GetDeviceProcAddr( of, name );
}

/* ------------------------------------------------------------------------- */
/* Scenes: noise of three sizes, wide enough to move over */

#define SCENE_WIDTH 2048u

static float scenes[2][HEIGHT][SCENE_WIDTH][3];

static float noise( unsigned int seed, int x, int y )
{
    unsigned int h = seed * 374761393u + (unsigned int)x * 668265263u + (unsigned int)y * 2246822519u;

    h = (h ^ (h >> 13)) * 1274126177u;
    return ((h ^ (h >> 16)) & 0xffff) / 65535.0f;
}

static float smooth( unsigned int seed, float x, float y, int wrap )
{
    int ix = (int)floorf( x ), iy = (int)floorf( y );
    float fx = x - ix, fy = y - iy, a, b;

    fx = fx * fx * (3.0f - 2.0f * fx);
    fy = fy * fy * (3.0f - 2.0f * fy);
    a = noise( seed, ix % wrap, iy ) * (1.0f - fx) + noise( seed, (ix + 1) % wrap, iy ) * fx;
    b = noise( seed, ix % wrap, iy + 1 ) * (1.0f - fx) + noise( seed, (ix + 1) % wrap, iy + 1 ) * fx;
    return a * (1.0f - fy) + b * fy;
}

static void scenes_make( void )
{
    unsigned int s, x, y, c;

    for (s = 0; s < 2; s++)
        for (y = 0; y < HEIGHT; y++)
            for (x = 0; x < SCENE_WIDTH; x++)
                for (c = 0; c < 3; c++)
                {
                    unsigned int seed = 7 + 31 * s + 101 * c;
                    float v = 0.5f * smooth( seed, x / 32.0f, y / 32.0f, SCENE_WIDTH / 32 ) +
                              0.3f * smooth( seed + 1, x / 16.0f, y / 16.0f, SCENE_WIDTH / 16 ) +
                              0.2f * smooth( 3 + 31 * s, x / 8.0f, y / 8.0f, SCENE_WIDTH / 8 );

                    scenes[s][y][x][c] = 0.1f + 0.8f * v;
                }
}

/* What a game writes over its scene: two lines of letters, 5 x 7 dots of two
 * pixels each. The first line is always the same; the second is another with
 * other words, no two of them alike. */
#define HUD_X       40u
#define HUD_Y       112u
#define HUD_WIDTH   (18u * 12)
#define HUD_HEIGHT  34u

static int hud = -1;            /* the words over the scene; -1: none */

static int hud_lit( int words, unsigned int x, unsigned int y )
{
    if (x < HUD_X || y < HUD_Y || x >= HUD_X + HUD_WIDTH || y >= HUD_Y + HUD_HEIGHT) return 0;
    x = (x - HUD_X) / 2;
    y = (y - HUD_Y) / 2;
    return x % 6 < 5 && y % 9 < 7 && noise( 900 + (y > 8 ? 1 + words : 0), x, y ) > 0.5f;
}

static double nearer;           /* how much further on the scene is in its top third, which is nearer */
static int told_near;           /* and the pictures say so themselves, as gl_depth.h writes it */

/* The scene shift pixels on, BGRA. */
static void scene_draw( unsigned int scene, double shift, unsigned char *pixels )
{
    unsigned int x, y, c;

    for (y = 0; y < HEIGHT; y++)
        for (x = 0; x < WIDTH; x++)
        {
            const double on = shift + (y < HEIGHT / 3 ? nearer : 0.0);
            const int whole = (int)floor( on );
            const float part = (float)(on - whole);
            const float *a = scenes[scene][y][(x + whole) % SCENE_WIDTH], *b = scenes[scene][y][(x + whole + 1) % SCENE_WIDTH];

            for (c = 0; c < 3; c++)
                pixels[4 * (y * WIDTH + x) + 2 - c] = (unsigned char)(255.0f * (a[c] + (b[c] - a[c]) * part) + 0.5f);
            pixels[4 * (y * WIDTH + x) + 3] = 255;
            if (hud >= 0 && hud_lit( hud, x, y )) memset( &pixels[4 * (y * WIDTH + x)], 255, 4 );
            if (told_near)
            {
                /* the square root of how near, 1/2 or 0, for each four by four pixels, a bit in each one's blue */
                const unsigned int its = y / 4 * 4 + 2 < HEIGHT / 3 ? 46340 : 0;

                pixels[4 * (y * WIDTH + x)] &= 0xfe;
                pixels[4 * (y * WIDTH + x)] |= (its >> (y % 4 * 4 + x % 4)) & 1;
            }
        }
}

/* How far, in 255ths, a picture is from the scene at shift. */
static double scene_apart( const unsigned char *pixels, uint32_t width, unsigned int scene, double shift )
{
    const int whole = (int)floor( shift );
    const float part = (float)(shift - whole);
    const uint32_t times = width / WIDTH;
    double sum = 0.0;
    unsigned int x, y, c, i, k, count = 0;

    for (y = EDGE; y < HEIGHT - EDGE; y += 3)
        for (x = EDGE; x < WIDTH - EDGE; x += 2)
        {
            const float *a = scenes[scene][y][(x + whole) % SCENE_WIDTH], *b = scenes[scene][y][(x + whole + 1) % SCENE_WIDTH];

            for (c = 0; c < 3; c++)
            {
                float is = 0.0f;

                for (i = 0; i < times; i++)
                    for (k = 0; k < times; k++)
                        is += pixels[4 * ((y * times + i) * width + x * times + k) + 2 - c];
                is = is / (times * times) - 255.0f * (a[c] + (b[c] - a[c]) * part);
                sum += is * is;
                count++;
            }
        }
    return sqrt( sum / count );
}

/* Where the scene is in a picture, looked for between low and high. */
static double scene_where( const unsigned char *pixels, uint32_t width, unsigned int scene, double low, double high,
                           double *apart )
{
    double best = low, least = 1e9, at, off, step;

    if (low < 0.0) low = 0.0;
    for (at = floor( low ); at <= high; at += 1.0)
        if ((off = scene_apart( pixels, width, scene, at )) < least)
        {
            least = off;
            best = at;
        }
    for (step = 0.5; step > 0.05; step /= 2.0)
    {
        double middle = best;

        for (at = middle - step; at <= middle + step; at += 2.0 * step)
            if (at >= 0.0 && (off = scene_apart( pixels, width, scene, at )) < least)
            {
                least = off;
                best = at;
            }
    }
    if (apart) *apart = least;
    return best;
}

/* ------------------------------------------------------------------------- */
/* The program */

struct program
{
    VkCommandPool pool;
    struct
    {
        VkSemaphore acquired, drawn;
        VkFence done, presented;
        VkCommandBuffer cmd;
        VkBuffer buffer;
        VkDeviceMemory memory;
        void *mapped;
        int used;
    } turns[TURNS];
    unsigned int turn;
    int shown_before[FG_IMAGES];
    VkImage images[FG_IMAGES];
    int with_fences;
    VkImageLayout leaves;       /* what it leaves its pictures in */
    double draws;               /* ms from when it has one until it hands it over */
    double waited, longest;     /* ms it waited for one, all and at most */
};

static void program_open( struct program *p )
{
    unsigned int i;

    memset( p, 0, sizeof(*p) );
    p->pool = pool_make();
    p->with_fences = 1;
    p->leaves = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    for (i = 0; i < TURNS; i++)
    {
        p->turns[i].acquired = semaphore_make();
        p->turns[i].drawn = semaphore_make();
        p->turns[i].done = fence_make();
        p->turns[i].presented = fence_make();
        p->turns[i].cmd = cmd_make( p->pool );
        p->turns[i].mapped = staging_make( 4 * WIDTH * HEIGHT, &p->turns[i].buffer, &p->turns[i].memory );
    }
}

static void program_close( struct program *p )
{
    unsigned int i;

    pthread_mutex_lock( &queue_lock );
    CHECK( test.DeviceWaitIdle( device ) );
    pthread_mutex_unlock( &queue_lock );
    for (i = 0; i < TURNS; i++)
    {
        real.DestroySemaphore( device, p->turns[i].acquired, NULL );
        real.DestroySemaphore( device, p->turns[i].drawn, NULL );
        real.DestroyFence( device, p->turns[i].done, NULL );
        real.DestroyFence( device, p->turns[i].presented, NULL );
        real.DestroyBuffer( device, p->turns[i].buffer, NULL );
        real.FreeMemory( device, p->turns[i].memory, NULL );
    }
    real.DestroyCommandPool( device, p->pool, NULL );
}

/* The program's next frame, as one of Vulkan's own goes. */
static VkResult program_frame( struct program *p, struct wine_nx_framegen *fg, unsigned int scene, double shift )
{
    const unsigned int t = p->turn++ % TURNS;
    VkPipelineStageFlags stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
    VkSubmitInfo info = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO };
    VkBufferImageCopy copy = whole_copy( WIDTH, HEIGHT );
    VkCommandBuffer cmd = p->turns[t].cmd;
    uint32_t image;
    double waited;
    VkResult res;

    if (p->turns[t].used)
    {
        VkFence fences[2] = { p->turns[t].done, p->turns[t].presented };

        CHECK( real.WaitForFences( device, p->with_fences ? 2 : 1, fences, VK_TRUE, UINT64_MAX ) );
        CHECK( real.ResetFences( device, p->with_fences ? 2 : 1, fences ) );
        p->turns[t].used = 0;
    }
    wine_nx_framegen_images( fg, p->images );
    waited = wine_nx_framegen_now();
    if ((res = wine_nx_framegen_acquire( fg, UINT64_MAX, p->turns[t].acquired, VK_NULL_HANDLE, &image ))) return res;
    waited = wine_nx_framegen_now() - waited;
    p->waited += waited;
    if (waited > p->longest) p->longest = waited;
    if (p->draws > 0.0) sleep_for( p->draws );
    scene_draw( scene, shift, p->turns[t].mapped );
    cmd_begin( cmd );
    layout_change( cmd, p->images[image], p->shown_before[image] ? p->leaves : VK_IMAGE_LAYOUT_UNDEFINED,
                   0, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT,
                   VK_PIPELINE_STAGE_TRANSFER_BIT );
    test.CmdCopyBufferToImage( cmd, p->turns[t].buffer, p->images[image], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy );
    layout_change( cmd, p->images[image], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT,
                   VK_PIPELINE_STAGE_TRANSFER_BIT, p->leaves, 0, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT );
    CHECK( real.EndCommandBuffer( cmd ) );
    info.waitSemaphoreCount = info.commandBufferCount = info.signalSemaphoreCount = 1;
    info.pWaitSemaphores = &p->turns[t].acquired;
    info.pWaitDstStageMask = &stage;
    info.pCommandBuffers = &cmd;
    info.pSignalSemaphores = &p->turns[t].drawn;
    CHECK( hook_QueueSubmit( queue, 1, &info, p->turns[t].done ) );
    p->turns[t].used = 1;
    p->shown_before[image] = 1;
    return wine_nx_framegen_present( fg, queue, image, 1, &p->turns[t].drawn,
                                     p->with_fences ? p->turns[t].presented : VK_NULL_HANDLE );
}

/* ------------------------------------------------------------------------- */
/* What it is run with */

static struct wine_nx_framegen_device *fg_device( void )
{
    struct wine_nx_framegen_device_info info = { instance, physical, device, instance_proc, hook_device_proc, family, queue };

    return wine_nx_framegen_device_create( &info );
}

static struct wine_nx_framegen_info fg_info( void )
{
    struct wine_nx_framegen_info info;

    memset( &info, 0, sizeof(info) );
    info.swapchain = (VkSwapchainKHR)(uintptr_t)&screen;
    info.screen.width = screen.width;
    info.screen.height = screen.height;
    info.extent.width = WIDTH;
    info.extent.height = HEIGHT;
    info.format = VK_FORMAT_B8G8R8A8_UNORM;
    info.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    info.images = 3;
    info.clock = screen_clock;
    info.context = &screen;
    return info;
}

struct run
{
    double shift, speed;        /* the scene's, a frame */
    double frame;               /* ms the program takes for one, at least */
    double uneven;              /* and how much that varies, either way */
    int turns;                  /* it is held at wine_nx_framegen_turn: Direct3D's (1) or OpenGL's (2) */
    double tic, began;          /* the world goes in tics of so many ms since then, speed is a tic's */
    int forget;                 /* and frame generation is kept from finding them */
    int words;                  /* the text over the scene is another after so many frames */
};

/* frames of the program; what it did wrong. */
static VkResult program_run( struct program *p, struct wine_nx_framegen *fg, struct run *how, unsigned int frames )
{
    double next = wine_nx_framegen_now(), swing;
    unsigned int i;
    VkResult res;

    for (i = 0; i < frames; i++)
    {
        if (how->tic) how->shift = how->speed * floor( (wine_nx_framegen_now() - how->began) / how->tic );
        if (how->words) hud = (int)(how->shift / how->speed + 0.5) / how->words;
        if ((res = program_frame( p, fg, 0, how->shift ))) return res;
        if (how->forget)
        {
            pthread_mutex_lock( &fg->lock );
            framegen_world_restart( &fg->world );
            pthread_mutex_unlock( &fg->lock );
        }
        if (verbose > 1) printf( "        frame at %7.2f: %6.2f ms a frame, %2u in a row %u refreshes each, %5.1f ms behind, lead %.1f\n",
                                 how->shift, fg->pace.interval, fg->pace.even, fg->pace.steps, framegen_pace_behind( &fg->pace ), fg->ahead.lead );
        swing = (i % 3 == 1) ? how->uneven : (i % 3 == 2) ? -how->uneven : 0.0;
        /* The scene is where it is at the frame's moment. */
        if (!how->tic) how->shift += how->speed;
        if (how->turns) wine_nx_framegen_turn( how->turns == 1 );
        if (how->frame)
        {
            next += how->frame;
            sleep_for( next + swing - wine_nx_framegen_now() );
        }
    }
    return VK_SUCCESS;
}

/* The steps the scene made from refresh to refresh in the shots taken: their
 * mean; what part of them is off the step they should be by more than a
 * quarter of it (a computer that is busy for a moment is late for a refresh,
 * which is two of them); how many went back; how far a picture was from the
 * scene, at most; and how uneven the steps are, but for the few that are far
 * off: the root mean square of what they are off by, in parts of a step. */
struct steps { double mean, off, back, apart, uneven; unsigned int count; };

static struct steps measure( double low, double high, double step )
{
    struct steps ret = { 0 };
    double before = 0.0, at, apart = 0.0, sum = 0.0, off;
    unsigned int i, near = 0;

    for (i = 0; i < screen.shot_count; i++)
    {
        if (screen.shots[i].fresh || !i)
            at = scene_where( screen.shots[i].pixels, screen.width, 0, i ? before - 8.0 : low, i ? before + 40.0 : high, &apart );
        else at = before;
        if (verbose > 1) printf( "        shot %3u: at %7.2f, %5.2f on, %5.1f off%s\n", i, at, i ? at - before : 0.0, apart,
                                 screen.shots[i].fresh ? "" : ", held" );
        if (i)
        {
            sum += at - before;
            off = fabs( at - before - step ) / step;
            ret.off += off > 0.25;
            if (off < 0.5)
            {
                ret.uneven += off * off;
                near++;
            }
            ret.back += at - before < -0.3;
            ret.count++;
        }
        if (apart > ret.apart) ret.apart = apart;
        before = at;
    }
    if (!ret.count) return ret;
    ret.mean = sum / ret.count;
    ret.off = 100.0 * ret.off / ret.count;
    if (near) ret.uneven = sqrt( ret.uneven / near );
    return ret;
}

static struct wine_nx_framegen *fg_open( struct wine_nx_framegen_device *dev, const struct wine_nx_framegen_info *info, int mode )
{
    struct wine_nx_framegen *fg = NULL;
    VkResult res;

    wine_nx_framegen_configure( mode );
    res = wine_nx_framegen_create( dev, info, &fg );
    expect( !res && fg, "a swapchain with frame generation (%d)", res );
    if (!fg) exit( 1 );
    return fg;
}

static struct stats stats_of( struct wine_nx_framegen *fg )
{
    struct stats stats;

    pthread_mutex_lock( &fg->lock );
    stats = fg->stats;
    pthread_mutex_unlock( &fg->lock );
    return stats;
}

static void show_report( void )
{
    char lines[8192], *line = lines, *end;

    if (!wine_nx_framegen_report( lines, sizeof(lines) )) return;
    for (; line; line = end)
    {
        if ((end = strchr( line, '\n' ))) *end++ = 0;
        if (strlen( line ) > 1000) expect( 0, "a line of the log has %u characters", (unsigned int)strlen( line ) );
        if (verbose) printf( "        %s\n", line );
    }
}

/* ------------------------------------------------------------------------- */
/* The tests */

/* A program that could do more, held to half the screen's rate: its own frames
 * and the ones halfway take turns, and every refresh is the same step on. */
static void locked( int turns )
{
    struct wine_nx_framegen_device *dev;
    struct wine_nx_framegen_info info;
    struct wine_nx_framegen *fg;
    struct program p;
    struct steps steps;
    struct stats stats;
    struct run how = { .speed = 8.0, .turns = turns };
    unsigned int shown;

    screen_open( WIDTH, HEIGHT );
    program_open( &p );
    dev = fg_device();
    info = fg_info();
    fg = fg_open( dev, &info, WINE_NX_FRAMEGEN_LOCKED );
    CHECK( program_run( &p, fg, &how, 16 ) );
    show_report();
    record_shots( 1 );
    CHECK( program_run( &p, fg, &how, 30 ) );
    record_shots( 0 );
    shown = wine_nx_framegen_shown();
    pthread_mutex_lock( &fg->lock );
    stats = fg->stats;
    pthread_mutex_unlock( &fg->lock );
    show_report();
    steps = measure( 60.0, how.shift, 4.0 );
    expect( steps.count > 50, "%u refreshes shown", steps.count );
    expect( fabs( steps.mean - 4.0 ) < 0.25, "the scene moves %.2f a refresh, half of the 8 a frame", steps.mean );
    expect( steps.off < 12.0, "%.0f%% of the refreshes are off that", steps.off );
    expect( !steps.back, "none goes back" );
    expect( steps.apart < 12.0, "pictures are the scene's, %.1f of 255 off at most", steps.apart );
    expect( stats.made > 20 && stats.own > 20, "%u made and %u of its own", stats.made, stats.own );
    expect( shown >= 20 && shown <= 27, "%u shown a second", shown );
    expect( stats.works > 20 && stats.work[0] > 0.0 && stats.work[1] > 0.0 && stats.work[2] > 0.0 && stats.work[3] > 0.0 &&
            stats.pictures_made > 20 && stats.picture[0] > 0.0 && stats.picture[1] > 0.0 && stats.picture[3] > 0.0,
            "the GPU says what each part of %u frames and %u pictures takes", stats.works, stats.pictures );
    wine_nx_framegen_destroy( fg );
    expect( !wine_nx_framegen_turn( 1 ) && !wine_nx_framegen_active(), "nothing to wait for without it" );
    program_close( &p );
    wine_nx_framegen_device_destroy( dev );
    screen_close();
}

static void test_locked( void ) { locked( 0 ); }
static void test_locked_turns( void ) { locked( 1 ); }
static void test_locked_swaps( void ) { locked( 2 ); }

/* One that is slower than the screen, 1.6 refreshes a frame and unevenly. */
static void test_adaptive( void )
{
    struct wine_nx_framegen_device *dev;
    struct wine_nx_framegen_info info;
    struct wine_nx_framegen *fg;
    struct program p;
    struct steps steps;
    struct run how = { .speed = 9.6, .frame = 1.6 * PERIOD, .uneven = 8.0, .turns = 1 };
    struct stats stats;

    screen_open( WIDTH, HEIGHT );
    program_open( &p );
    dev = fg_device();
    info = fg_info();
    fg = fg_open( dev, &info, WINE_NX_FRAMEGEN_ADAPTIVE );
    CHECK( program_run( &p, fg, &how, 16 ) );
    show_report();
    record_shots( 1 );
    CHECK( program_run( &p, fg, &how, 40 ) );
    record_shots( 0 );
    stats = stats_of( fg );
    show_report();
    steps = measure( 60.0, how.shift, 6.0 );
    expect( steps.count > 50, "%u refreshes shown", steps.count );
    expect( fabs( steps.mean - 6.0 ) < 0.4, "the scene moves %.2f a refresh, 9.6 a frame of 1.6", steps.mean );
    expect( steps.off < 15.0, "%.0f%% of the refreshes are off that", steps.off );
    expect( !steps.back, "none goes back" );
    expect( steps.apart < 12.0, "pictures are the scene's, %.1f of 255 off at most", steps.apart );
    expect( abs( (int)spread_part( stats.gaps, 0.5 ) - 64 ) < 20 && abs( (int)spread_part( stats.steps, 0.5 ) - 40 ) < 3,
            "the log says so: frames %u ms apart, and %u ms of the world's a refresh", spread_part( stats.gaps, 0.5 ),
            spread_part( stats.steps, 0.5 ) );
    wine_nx_framegen_destroy( fg );
    program_close( &p );
    wine_nx_framegen_device_destroy( dev );
    screen_close();
}

/* One whose world goes in tics of 20 ms, whatever its frames do: at 20 frames a
 * second two of them go by in one frame and three in the next. Frames shown at
 * their own moments, as they are until that is found out, make everything move
 * by a fifth less than it should, then by a fifth more. */
static void test_tics( void )
{
    struct wine_nx_framegen_device *dev;
    struct wine_nx_framegen_info info;
    struct wine_nx_framegen *fg;
    struct program p;
    struct steps steps[2];
    struct run how = { .speed = 4.0, .frame = 50.0, .tic = 20.0 };
    double from;
    int i, kind = 0;

    screen_open( WIDTH, HEIGHT );
    program_open( &p );
    dev = fg_device();
    info = fg_info();
    fg = fg_open( dev, &info, WINE_NX_FRAMEGEN_ADAPTIVE );
    how.began = wine_nx_framegen_now() - 4.0;
    for (i = 0; i < 2; i++)
    {
        how.forget = !i;
        CHECK( program_run( &p, fg, &how, i ? 60 : 16 ) );
        show_report();
        from = how.shift - 40.0;
        record_shots( 1 );
        CHECK( program_run( &p, fg, &how, 40 ) );
        record_shots( 0 );
        pthread_mutex_lock( &fg->lock );
        kind = fg->world.kind;
        pthread_mutex_unlock( &fg->lock );
        show_report();
        steps[i] = measure( from, how.shift, 8.0 );
        expect( fabs( steps[i].mean - 8.0 ) < 0.5, "the scene moves %.2f a refresh, 4 a tic", steps[i].mean );
        expect( !steps[i].back, "none goes back" );
        expect( steps[i].apart < 12.0, "pictures are the scene's, %.1f of 255 off at most", steps[i].apart );
    }
    expect( kind && framegen_tics_long( kind - 1 ) == 20.0, "its tics are found (%d)", kind );
    expect( steps[1].uneven < 0.1 && steps[1].uneven < 0.6 * steps[0].uneven, "the steps are uneven by %.0f%%, by the frames' "
            "own moments by %.0f%%", 100.0 * steps[1].uneven, 100.0 * steps[0].uneven );
    wine_nx_framegen_destroy( fg );
    program_close( &p );
    wine_nx_framegen_device_destroy( dev );
    screen_close();
}

/* The driver's thread of a program that has one: it hands a frame over when it
 * is due. */
struct driver
{
    struct program *program;
    struct wine_nx_framegen *fg;
    pthread_t thread;
    pthread_mutex_t lock;
    pthread_cond_t moved;
    struct { double shift, due; } frames[8];
    unsigned int in, out;
    int forget, quit;           /* only when they are handed over is known of the frames */
};

static void *driver_run( void *arg )
{
    struct driver *d = arg;
    double shift, due;

    pthread_mutex_lock( &d->lock );
    for (;;)
    {
        while (d->in == d->out && !d->quit) pthread_cond_wait( &d->moved, &d->lock );
        if (d->in == d->out) break;
        shift = d->frames[d->out % 8].shift;
        due = d->frames[d->out % 8].due;
        pthread_mutex_unlock( &d->lock );
        sleep_for( due - wine_nx_framegen_now() );
        CHECK( program_frame( d->program, d->fg, 0, shift ) );
        pthread_mutex_lock( &d->lock );
        if (d->forget)
        {
            pthread_mutex_lock( &d->fg->lock );
            framegen_world_restart( &d->fg->world );
            pthread_mutex_unlock( &d->fg->lock );
        }
        d->out++;
        pthread_cond_broadcast( &d->moved );
    }
    pthread_mutex_unlock( &d->lock );
    return NULL;
}

/* Frames of the program itself, whose world goes on by as much as passes
 * between two of its beginnings, the first few of them without a turn after;
 * the driver's thread hands every other one over 24 ms later than it could.
 * Their turns do not come round with the screen's: else the same one would be
 * late every time. Returns how far the world came. */
static double driver_frames( struct driver *d, double speed, unsigned int frames, unsigned int without )
{
    static double shift = 60.0, before;
    double now;
    unsigned int i;

    for (i = 0; i < frames; i++)
    {
        now = wine_nx_framegen_now();
        if (before) shift += speed * (now - before > 100.0 ? 100.0 : now - before);
        before = now;
        sleep_for( 52.0 + 9.5 * (i % 3) );
        pthread_mutex_lock( &d->lock );
        while (d->in - d->out == 8) pthread_cond_wait( &d->moved, &d->lock );
        d->frames[d->in % 8].shift = shift;
        d->frames[d->in++ % 8].due = wine_nx_framegen_now() + (i % 2 ? 30.0 : 6.0);
        pthread_cond_broadcast( &d->moved );
        pthread_mutex_unlock( &d->lock );
        if (i >= without) wine_nx_framegen_turn( 0 );
    }
    return shift;
}

/* One whose frames come in turns, for the driver's thread that hands them over,
 * and whose world does not: everything moves evenly by when the program began
 * them. A swap that presents nothing, and presents without a turn, do not
 * confuse the two for long. */
static void test_driver( void )
{
    static const char *const names[] = { "by when they are handed over", "by when they were begun", "after a turn of no frame",
                                         "after two frames without a turn" };
    const double speed = 0.15;
    struct wine_nx_framegen_device *dev;
    struct wine_nx_framegen_info info;
    struct driver d = { .lock = PTHREAD_MUTEX_INITIALIZER, .moved = PTHREAD_COND_INITIALIZER };
    struct program p;
    struct steps steps[4];
    unsigned int clock;
    double from, to;
    int i;

    screen_open( WIDTH, HEIGHT );
    program_open( &p );
    dev = fg_device();
    info = fg_info();
    d.program = &p;
    d.fg = fg_open( dev, &info, WINE_NX_FRAMEGEN_ADAPTIVE );
    pthread_create( &d.thread, NULL, driver_run, &d );
    for (i = 0; i < 4; i++)
    {
        pthread_mutex_lock( &d.lock );
        d.forget = !i;
        pthread_mutex_unlock( &d.lock );
        if (i == 2) wine_nx_framegen_turn( 0 );
        /* It takes some forty frames to tell that the beginnings have moved on. */
        from = driver_frames( &d, speed, i > 1 ? 60 : i ? 24 : 12, i == 3 ? 2 : 0 ) - 40.0;
        show_report();
        record_shots( 1 );
        to = driver_frames( &d, speed, 30, 0 );
        record_shots( 0 );
        pthread_mutex_lock( &d.lock );
        while (d.in != d.out) pthread_cond_wait( &d.moved, &d.lock );
        pthread_mutex_unlock( &d.lock );
        pthread_mutex_lock( &d.fg->lock );
        clock = d.fg->world.clock;
        pthread_mutex_unlock( &d.fg->lock );
        show_report();
        steps[i] = measure( from, to, speed * PERIOD );
        expect( fabs( steps[i].mean - speed * PERIOD ) < 0.4, "%s, the scene moves %.2f a refresh of %.2f, clock %u", names[i],
                steps[i].mean, speed * PERIOD, clock );
        expect( !steps[i].back, "none goes back" );
        expect( steps[i].apart < 12.0, "pictures are the scene's, %.1f of 255 off at most", steps[i].apart );
        if (i) expect( steps[i].uneven < 0.1 && steps[i].uneven < 0.6 * steps[0].uneven, "the steps are uneven by %.0f%%, by when "
                       "the frames are handed over by %.0f%%", 100.0 * steps[i].uneven, 100.0 * steps[0].uneven );
    }
    pthread_mutex_lock( &d.lock );
    d.quit = 1;
    pthread_cond_broadcast( &d.moved );
    pthread_mutex_unlock( &d.lock );
    pthread_join( d.thread, NULL );
    wine_nx_framegen_destroy( d.fg );
    program_close( &p );
    wine_nx_framegen_device_destroy( dev );
    screen_close();
}

/* One that reaches the screen's rate: its frames as they are, each once. */
static void test_fast( void )
{
    struct wine_nx_framegen_device *dev;
    struct wine_nx_framegen_info info;
    struct wine_nx_framegen *fg;
    struct program p;
    struct steps steps;
    struct stats stats;
    struct run how = { .speed = 5.0, .turns = 1 };

    screen_open( WIDTH, HEIGHT );
    program_open( &p );
    dev = fg_device();
    info = fg_info();
    fg = fg_open( dev, &info, WINE_NX_FRAMEGEN_ADAPTIVE );
    CHECK( program_run( &p, fg, &how, 20 ) );
    show_report();
    record_shots( 1 );
    CHECK( program_run( &p, fg, &how, 50 ) );
    record_shots( 0 );
    pthread_mutex_lock( &fg->lock );
    stats = fg->stats;
    pthread_mutex_unlock( &fg->lock );
    show_report();
    steps = measure( 50.0, how.shift, 5.0 );
    expect( !stats.made, "%u made for a program at the screen's rate", stats.made );
    expect( fabs( steps.mean - 5.0 ) < 0.3, "the scene moves %.2f a refresh, 5 a frame", steps.mean );
    expect( steps.off < 15.0, "%.0f%% of the refreshes are off that", steps.off );
    expect( !steps.back, "none goes back" );
    expect( steps.apart < 3.0, "pictures are the scene's, %.1f of 255 off at most", steps.apart );
    wine_nx_framegen_destroy( fg );
    program_close( &p );
    wine_nx_framegen_device_destroy( dev );
    screen_close();
}

/* One that could keep to the screen's rate, with a GPU that has each frame only
 * most of a refresh after it is handed over. Two of them are not shown yet then
 * when the next is begun: that must not hold it back, or it never gets there. */
static void test_deep( void )
{
    struct wine_nx_framegen_device *dev;
    struct wine_nx_framegen_info info;
    struct wine_nx_framegen *fg;
    struct program p;
    struct steps steps;
    struct stats stats;
    struct run how = { .speed = 5.0, .turns = 1 };
    double from, took;

    screen_open( WIDTH, HEIGHT );
    program_open( &p );
    dev = fg_device();
    info = fg_info();
    wine_nx_framegen_blur_configure( WINE_NX_FRAMEGEN_BLUR_LIGHT );
    fg = fg_open( dev, &info, WINE_NX_FRAMEGEN_OFF );
    p.draws = 0.55 * PERIOD;
    gpu.takes = 0.9 * PERIOD;
    CHECK( program_run( &p, fg, &how, 20 ) );
    show_report();
    from = wine_nx_framegen_now();
    record_shots( 1 );
    CHECK( program_run( &p, fg, &how, 50 ) );
    took = (wine_nx_framegen_now() - from) / 50.0;
    record_shots( 0 );
    stats = stats_of( fg );
    show_report();
    steps = measure( 50.0, how.shift, 5.0 );
    expect( took < 1.05 * PERIOD, "a frame takes %.1f ms, a refresh %.1f", took, PERIOD );
    expect( steps.off < 15.0, "%.0f%% of the refreshes are off 5 a refresh", steps.off );
    expect( stats.behind / (stats.refreshes ? stats.refreshes : 1) < 3.0 * PERIOD, "%.1f ms behind",
            stats.behind / (stats.refreshes ? stats.refreshes : 1) );
    /* It hands over some at once, and as many wait as may: it goes on when the
     * next of them is shown, not a refresh after that. */
    gpu.takes = 0.5 * PERIOD;
    p.draws = how.turns = 0;
    p.longest = 0.0;
    from = wine_nx_framegen_now();
    CHECK( program_run( &p, fg, &how, 30 ) );
    took = (wine_nx_framegen_now() - from) / 30.0;
    show_report();
    expect( p.waited > 10.0 * PERIOD, "it waits for pictures, %.0f ms in all", p.waited );
    expect( p.longest < 1.4 * PERIOD, "for %.1f ms at most", p.longest );
    expect( took < 1.05 * PERIOD, "a frame takes %.1f ms", took );
    gpu.takes = 0.0;
    wine_nx_framegen_blur_configure( WINE_NX_FRAMEGEN_BLUR_OFF );
    wine_nx_framegen_destroy( fg );
    program_close( &p );
    wine_nx_framegen_device_destroy( dev );
    screen_close();
}

/* One whose GPU has more to do for a frame than there is time for in a refresh,
 * and that would be ahead of it by as many frames as it may: it is let go on
 * when the GPU is nearly done, no later, so there are as many frames as before.
 * Not at Direct3D's present: DXVK and wined3d see to that themselves. */
static void test_queue( void )
{
    enum { AHEAD, OPENGL, VULKAN, DIRECT3D, WAYS };
    static const struct { const char *name; int low, turns; } ways[WAYS] =
        { { "low latency off", 0, 2 }, { "OpenGL", 1, 2 }, { "Vulkan", 1, 0 }, { "Direct3D", 1, 1 } };
    double took[WAYS], behind[WAYS], from;
    unsigned int held[WAYS], i;
    struct wine_nx_framegen_device *dev;
    struct wine_nx_framegen_info info;
    struct wine_nx_framegen *fg;
    struct stats stats;
    struct program p;
    struct run how;

    screen_open( WIDTH, HEIGHT );
    program_open( &p );
    dev = fg_device();
    info = fg_info();
    queued.takes = 1.3 * PERIOD;
    p.draws = 0.4 * PERIOD;
    for (i = 0; i < WAYS; i++)
    {
        memset( &how, 0, sizeof(how) );
        how.speed = 7.0;
        how.turns = ways[i].turns;
        wine_nx_low_latency = ways[i].low;
        fg = fg_open( dev, &info, WINE_NX_FRAMEGEN_ADAPTIVE );
        CHECK( program_run( &p, fg, &how, 30 ) );
        show_report();
        from = wine_nx_framegen_now();
        CHECK( program_run( &p, fg, &how, 24 ) );
        took[i] = (wine_nx_framegen_now() - from) / 24.0;
        stats = stats_of( fg );
        show_report();
        behind[i] = stats.behind / stats.refreshes;
        held[i] = stats.holds;
        wine_nx_framegen_destroy( fg );
        memset( p.shown_before, 0, sizeof(p.shown_before) );
    }
    for (i = OPENGL; i <= VULKAN; i++)
    {
        expect( held[i] > 20 && !held[AHEAD], "%s: held for the GPU %u times of 24", ways[i].name, held[i] );
        expect( behind[i] < behind[AHEAD] - 1.5 * queued.takes, "%s: %.0f ms behind, %.0f without that", ways[i].name, behind[i],
                behind[AHEAD] );
        expect( took[i] < 1.04 * queued.takes, "%s: %.1f ms a frame, the GPU's are %.1f", ways[i].name, took[i], queued.takes );
    }
    expect( !held[DIRECT3D], "Direct3D: not held for the GPU" );
    queued.takes = 0.0;
    wine_nx_low_latency = 1;
    program_close( &p );
    wine_nx_framegen_device_destroy( dev );
    screen_close();
}

/* Switched off meanwhile, and on again: without VSync the newest frame at each
 * refresh, and the program is not held. */
static void test_off( void )
{
    struct wine_nx_framegen_device *dev;
    struct wine_nx_framegen_info info;
    struct wine_nx_framegen *fg;
    struct program p;
    struct steps steps;
    struct stats stats;
    struct run how = { .speed = 2.0, .frame = 12.0, .turns = 1 };

    screen_open( WIDTH, HEIGHT );
    program_open( &p );
    dev = fg_device();
    info = fg_info();
    fg = fg_open( dev, &info, WINE_NX_FRAMEGEN_LOCKED );
    CHECK( program_run( &p, fg, &how, 20 ) );
    show_report();
    wine_nx_framegen_configure( WINE_NX_FRAMEGEN_OFF );
    CHECK( program_run( &p, fg, &how, 20 ) );
    show_report();
    record_shots( 1 );
    CHECK( program_run( &p, fg, &how, 80 ) );
    record_shots( 0 );
    pthread_mutex_lock( &fg->lock );
    stats = fg->stats;
    pthread_mutex_unlock( &fg->lock );
    show_report();
    steps = measure( 0.0, how.shift, 6.0 );
    expect( !stats.made && stats.frames >= 78, "%u made while off, %u frames presented", stats.made, stats.frames );
    expect( steps.mean > 4.5, "the scene moves %.2f a refresh: more than two frames of 2", steps.mean );
    expect( !steps.back, "none goes back" );
    expect( steps.apart < 3.0, "pictures are the scene's, %.1f of 255 off at most", steps.apart );
    /* and on again */
    wine_nx_framegen_configure( WINE_NX_FRAMEGEN_LOCKED );
    how.frame = 0.0;
    how.speed = 8.0;
    CHECK( program_run( &p, fg, &how, 16 ) );
    show_report();
    record_shots( 1 );
    CHECK( program_run( &p, fg, &how, 16 ) );
    record_shots( 0 );
    show_report();
    steps = measure( how.shift - 40 * 8.0, how.shift, 4.0 );
    expect( fabs( steps.mean - 4.0 ) < 0.4 && steps.off < 15.0, "on again, %.2f a refresh, %.0f%% of them off that", steps.mean,
            steps.off );
    wine_nx_framegen_destroy( fg );
    program_close( &p );
    wine_nx_framegen_device_destroy( dev );
    screen_close();
}

/* Another scene from one frame to the next: no picture is a mix of both. */
static void test_cut( void )
{
    struct wine_nx_framegen_device *dev;
    struct wine_nx_framegen_info info;
    struct wine_nx_framegen *fg;
    struct program p;
    double shift = 0.0, apart[2], worst = 0.0;
    unsigned int i, scene = 0, cuts, seen[2] = { 0, 0 };

    screen_open( WIDTH, HEIGHT );
    program_open( &p );
    dev = fg_device();
    info = fg_info();
    fg = fg_open( dev, &info, WINE_NX_FRAMEGEN_LOCKED );
    for (i = 0; i < 60; i++)
    {
        if (i == 10) record_shots( 1 );
        if (i > 10 && i % 12 == 0) scene = !scene;
        CHECK( program_frame( &p, fg, scene, shift ) );
        shift += 6.0;
    }
    record_shots( 0 );
    pthread_mutex_lock( &fg->lock );
    cuts = fg->stats.cuts;
    pthread_mutex_unlock( &fg->lock );
    show_report();
    for (i = 0; i < screen.shot_count; i++)
    {
        if (!screen.shots[i].fresh) continue;
        scene_where( screen.shots[i].pixels, screen.width, 0, 0.0, shift, &apart[0] );
        scene_where( screen.shots[i].pixels, screen.width, 1, 0.0, shift, &apart[1] );
        scene = apart[1] < apart[0];
        seen[scene]++;
        if (apart[scene] > worst) worst = apart[scene];
        if (verbose > 1) printf( "        shot %3u: %5.1f off the one, %5.1f the other\n", i, apart[0], apart[1] );
    }
    expect( cuts == 4, "%u cuts seen of 4", cuts );
    expect( seen[0] > 10 && seen[1] > 10, "both scenes shown, %u and %u times", seen[0], seen[1] );
    expect( worst < 14.0, "a picture is one or the other, %.1f of 255 off at most", worst );
    wine_nx_framegen_destroy( fg );
    program_close( &p );
    wine_nx_framegen_device_destroy( dev );
    screen_close();
}

/* A player who stands and turns at once, a fifth of the picture from one frame
 * to the next: that is no other scene, and the pictures between them are the
 * scene half way. */
static void test_start( void )
{
    struct wine_nx_framegen_device *dev;
    struct wine_nx_framegen_info info;
    struct wine_nx_framegen *fg;
    struct program p;
    double shift = 184.0, before = 200.0, at, apart, worst = 0.0;
    unsigned int i, cuts, between = 0;

    screen_open( WIDTH, HEIGHT );
    program_open( &p );
    dev = fg_device();
    info = fg_info();
    fg = fg_open( dev, &info, WINE_NX_FRAMEGEN_LOCKED );
    for (i = 0; i < 58; i++)
    {
        if (i == 10) record_shots( 1 );
        /* It goes a little first: what never has may be an overlay. Then twice to the one side, and twice to the other. */
        if (i < 8) shift += 2.0;
        if (i > 10 && i % 12 < 2) shift += i / 12 % 2 ? 64.0 : -64.0;
        CHECK( program_frame( &p, fg, 0, shift ) );
    }
    record_shots( 0 );
    cuts = stats_of( fg ).cuts;
    show_report();
    for (i = 0; i < screen.shot_count; i++)
    {
        if (!screen.shots[i].fresh) continue;
        at = scene_where( screen.shots[i].pixels, screen.width, 0, 0.0, 400.0, &apart );
        if (verbose > 1) printf( "        shot %3u: at %7.2f, %5.1f off\n", i, at, apart );
        if (apart > worst) worst = apart;
        between += fabs( at - before ) > 16.0 && fabs( at - before ) < 48.0 && fabs( remainder( at - 200.0, 64.0 ) ) > 16.0;
        before = at;
    }
    expect( !cuts, "%u cuts seen, and there are none", cuts );
    expect( between >= 6, "%u pictures half way at 8 turns", between );
    expect( worst < 14.0, "each is the scene, %.1f of 255 off at most", worst );
    wine_nx_framegen_destroy( fg );
    program_close( &p );
    wine_nx_framegen_device_destroy( dev );
    screen_close();
}

/* How far, in 255ths, a picture is from these words over the scene at shift:
 * the letters, and what is round them, which has nothing of other words. */
static void hud_apart( const unsigned char *pixels, int words, double shift, double *letters, double *beside )
{
    const int whole = (int)floor( shift );
    const float part = (float)(shift - whole);
    double sum[2] = { 0.0, 0.0 }, off;
    unsigned int x, y, c, count[2] = { 0, 0 };

    for (y = HUD_Y - 8; y < HUD_Y + HUD_HEIGHT + 8; y++)
        for (x = HUD_X - 8; x < HUD_X + HUD_WIDTH + 8; x++)
        {
            const float *a = scenes[0][y][(x + whole) % SCENE_WIDTH], *b = scenes[0][y][(x + whole + 1) % SCENE_WIDTH];
            const int lit = hud_lit( words, x, y );

            /* A letter's edge may be a little of both. */
            if (!lit && (hud_lit( words, x - 1, y ) || hud_lit( words, x + 1, y ) || hud_lit( words, x, y - 1 ) ||
                         hud_lit( words, x, y + 1 ))) continue;
            for (c = 0; c < 3; c++)
            {
                off = pixels[4 * (y * WIDTH + x) + 2 - c] - (lit ? 255.0 : 255.0 * (a[c] + (b[c] - a[c]) * part));
                sum[lit] += off * off;
                count[lit]++;
            }
        }
    *letters = sqrt( sum[1] / count[1] );
    *beside = sqrt( sum[0] / count[0] );
}

/* Pictures of the scene with lines of text over it, one of them another every
 * eighth frame. Each has the one or the other, whole and at its place: until
 * halfway that of the frame before, the next one's from then on. Nothing is
 * left of the other, and the scene round them does not bend. */
static void hud_pictures( const char *name, unsigned int mode, struct run how )
{
    struct wine_nx_framegen_device *dev;
    struct wine_nx_framegen_info info;
    struct wine_nx_framegen *fg;
    struct program p;
    double at, before = 60.0, part, letters[2], beside[2], worst[2] = { 0.0, 0.0 }, mean[2] = { 0.0, 0.0 };
    unsigned int i, k, count = 0, changed = 0, early = 0;
    int words, next;

    screen_open( WIDTH, HEIGHT );
    program_open( &p );
    dev = fg_device();
    info = fg_info();
    fg = fg_open( dev, &info, mode );
    CHECK( program_run( &p, fg, &how, 18 ) );
    record_shots( 1 );
    CHECK( program_run( &p, fg, &how, 62 ) );
    hud = -1;
    record_shots( 0 );
    show_report();
    for (i = 0; i < screen.shot_count; i++)
    {
        const unsigned char *pixels = screen.shots[i].pixels;

        if (!screen.shots[i].fresh) continue;
        before = at = scene_where( pixels, screen.width, 0, count ? before - 8.0 : 60.0, count ? before + 40.0 : 200.0,
                                   NULL );
        /* those of the frame it is of, or of the later of the two it is between */
        part = at / how.speed + 0.1;
        words = (int)part / how.words;
        next = ((int)part + 1) / how.words;
        part -= (int)part + 0.1;
        for (k = 0; k < 2; k++) hud_apart( pixels, words + k, at, &letters[k], &beside[k] );
        k = letters[1] + beside[1] < letters[0] + beside[0];
        if (k) changed++;
        if ((k && next == words) || (next > words && fabs( part - 0.5 ) > 0.05 && k != (part > 0.5))) early++;
        if (verbose > 1) printf( "        shot %3u: at %7.2f, %5.2f of the way, words %d: the letters %5.1f off, the rest %5.1f\n",
                                 i, at, part, words + k, letters[k], beside[k] );
        if (letters[k] > worst[0]) worst[0] = letters[k];
        if (beside[k] > worst[1]) worst[1] = beside[k];
        mean[0] += letters[k];
        mean[1] += beside[k];
        count++;
    }
    expect( count > 60 && changed > 2, "%s: %u pictures looked at, %u with the words of the frame to come", name, count, changed );
    expect( !early, "%s: %u have them before halfway, or not after it", name, early );
    expect( worst[0] < 30.0 && mean[0] / count < 4.0, "%s: the letters are there, %.1f of 255 off at most, %.1f as a mean",
            name, worst[0], mean[0] / count );
    expect( worst[1] < 8.0 && mean[1] / count < 3.0, "%s: and beside them the scene, %.1f off at most, %.1f as a mean",
            name, worst[1], mean[1] / count );
    wine_nx_framegen_destroy( fg );
    program_close( &p );
    wine_nx_framegen_device_destroy( dev );
    screen_close();
}

static void test_hud( void )
{
    hud_pictures( "locked", WINE_NX_FRAMEGEN_LOCKED, (struct run){ .speed = 6.0, .words = 8 } );
    hud_pictures( "adaptive", WINE_NX_FRAMEGEN_ADAPTIVE,
                  (struct run){ .speed = 6.0, .frame = 1.6 * PERIOD, .turns = 1, .words = 8 } );
}

struct goes_on { struct program *p; struct wine_nx_framegen *fg; struct run *how; VkResult res; };

static void *program_goes_on( void *arg )
{
    struct goes_on *program = arg;

    program->res = program_run( program->p, program->fg, program->how, 100 );
    return NULL;
}

/* The next picture is late; again: from when on a refresh may go without one. */
static void late_picture( struct wine_nx_framegen *fg, double again )
{
    pthread_mutex_lock( &fg->lock );
    fg->ahead.again = again;
    pthread_mutex_unlock( &fg->lock );
    pthread_mutex_lock( &screen.lock );
    screen.late = 1;
    pthread_mutex_unlock( &screen.lock );
}

/* A screen that shows a late picture a refresh later, and all that follow it,
 * until one goes without: so does it, and soon. */
static void test_late( void )
{
    struct wine_nx_framegen_device *dev;
    struct wine_nx_framegen_info info;
    struct wine_nx_framegen *fg;
    struct program p;
    struct steps steps;
    struct stats stats;
    struct run how = { .speed = 8.0, .turns = 1 };
    struct goes_on program = { &p, NULL, &how, VK_SUCCESS };
    pthread_t thread;
    unsigned int busy = 0, let_go = 0, pictures = 0, i;

    screen_open( WIDTH, HEIGHT );
    screen.two_steps = 1;
    program_open( &p );
    dev = fg_device();
    info = fg_info();
    fg = fg_open( dev, &info, WINE_NX_FRAMEGEN_LOCKED );
    CHECK( program_run( &p, fg, &how, 16 ) );
    show_report();
    record_shots( 1 );
    CHECK( program_run( &p, fg, &how, 20 ) );
    record_shots( 0 );
    stats = stats_of( fg );
    show_report();
    steps = measure( 60.0, how.shift, 4.0 );
    expect( steps.count > 30 && fabs( steps.mean - 4.0 ) < 0.3 && steps.off < 15.0,
            "the scene moves %.2f a refresh, %.0f%% of them off half of the 8 a frame", steps.mean, steps.off );
    expect( stats.busy < 8, "the screen still had the image for %u of %u", stats.busy, stats.made + stats.own );
    CHECK( program_run( &p, fg, &how, 10 ) );
    show_report();
    for (i = 0; i < 3; i++)
    {
        late_picture( fg, 0.0 );
        CHECK( program_run( &p, fg, &how, 20 ) );
        stats = stats_of( fg );
        busy += stats.busy;
        let_go += stats.let_go;
        pictures += stats.made + stats.own;
        show_report();
    }
    /* Late on the screen alone, which frame generation does not see: its image tells. */
    expect( busy >= 3 && let_go >= 2, "the image still on the screen for %u, %u refreshes without a picture", busy, let_go );
    expect( busy < pictures / 3, "and most of the %u pictures are in time", pictures );
    late_picture( fg, 1e12 );
    CHECK( program_run( &p, fg, &how, 20 ) );
    stats = stats_of( fg );
    show_report();
    /* Until a refresh has nothing new to show: that one puts them back in time as well. */
    expect( stats.busy > (stats.held ? 3 : 20) && !stats.let_go, "otherwise none is, %u of %u, %u held", stats.busy,
            stats.made + stats.own, stats.held );
    /* The swapchain goes while a refresh is without one: its image is kept. */
    program.fg = fg;
    pthread_create( &thread, NULL, program_goes_on, &program );
    sleep_for( 8 * PERIOD );
    let_go = stats_of( fg ).let_go;
    late_picture( fg, 0.0 );
    for (i = 0; i < 1000 && stats_of( fg ).let_go == let_go; i++) sleep_for( 1.0 );
    wine_nx_framegen_halt( fg );
    pthread_join( thread, NULL );
    expect( fg->has_image && program.res == VK_ERROR_OUT_OF_DATE_KHR, "an image is kept for the next refresh when it ends (%d)",
            program.res );
    wine_nx_framegen_destroy( fg );
    program_close( &p );
    wine_nx_framegen_device_destroy( dev );
    screen_close();
}

/* A load: gaps of a third of a second and more, and frames all at once. The
 * program is as fast again after it, and the picture as near. */
static void test_load( void )
{
    struct wine_nx_framegen_device *dev;
    struct wine_nx_framegen_info info;
    struct wine_nx_framegen *fg;
    struct program p;
    struct stats stats;
    struct run how = { .speed = 8.0, .turns = 1 };
    double usual, begun;
    unsigned int i;

    screen_open( WIDTH, HEIGHT );
    program_open( &p );
    dev = fg_device();
    info = fg_info();
    fg = fg_open( dev, &info, WINE_NX_FRAMEGEN_LOCKED );
    CHECK( program_run( &p, fg, &how, 16 ) );
    show_report();
    CHECK( program_run( &p, fg, &how, 16 ) );
    stats = stats_of( fg );
    show_report();
    usual = stats.behind / stats.refreshes;
    for (i = 0; i < 12; i++)
    {
        CHECK( program_run( &p, fg, &how, i % 4 == 3 ? 3 : 1 ) );
        sleep_for( i % 3 == 2 ? 420.0 : 200.0 );
    }
    CHECK( program_run( &p, fg, &how, 10 ) );
    show_report();
    begun = wine_nx_framegen_now();
    CHECK( program_run( &p, fg, &how, 16 ) );
    begun = wine_nx_framegen_now() - begun;
    stats = stats_of( fg );
    show_report();
    expect( begun < 1.25 * 16 * 2 * PERIOD, "after a load a frame takes %.0f ms, two refreshes are %.0f", begun / 16, 2 * PERIOD );
    expect( stats.behind / stats.refreshes < usual + PERIOD, "and the picture is %.0f ms behind, %.0f before it",
            stats.behind / stats.refreshes, usual );
    wine_nx_framegen_destroy( fg );
    program_close( &p );
    wine_nx_framegen_device_destroy( dev );
    screen_close();
}

/* What is drawn over the frames, as the keyboard and the menus are. */
static struct { VkCommandBuffer cmd[3]; VkSemaphore drawn[3]; VkFence fence[3]; int used[3]; VkBuffer buffer;
                VkDeviceMemory memory; unsigned int count; struct wine_nx_framegen_device *dev; } over;

static VkSemaphore draw_over( void *context, VkQueue to, uint32_t image, VkSemaphore wait )
{
    VkPipelineStageFlags stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
    VkSubmitInfo info = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO };
    VkBufferImageCopy copy = whole_copy( 16, 16 );
    VkCommandBuffer cmd = over.cmd[image];

    if (context != &screen || to != queue) expect( 0, "what is drawn over gets its context and queue" );
    if (over.used[image])
    {
        CHECK( real.WaitForFences( device, 1, &over.fence[image], VK_TRUE, UINT64_MAX ) );
        CHECK( real.ResetFences( device, 1, &over.fence[image] ) );
    }
    over.used[image] = 1;
    over.count++;
    copy.imageOffset.x = copy.imageOffset.y = 8;
    wine_nx_framegen_device_lock( over.dev );
    pthread_mutex_lock( &queue_lock );
    cmd_begin( cmd );
    layout_change( cmd, screen.images[image].image, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, 0, VK_PIPELINE_STAGE_TRANSFER_BIT,
                   VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT );
    test.CmdCopyBufferToImage( cmd, over.buffer, screen.images[image].image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy );
    layout_change( cmd, screen.images[image].image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT,
                   VK_PIPELINE_STAGE_TRANSFER_BIT, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, 0, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT );
    CHECK( real.EndCommandBuffer( cmd ) );
    info.waitSemaphoreCount = info.commandBufferCount = info.signalSemaphoreCount = 1;
    info.pWaitSemaphores = &wait;
    info.pWaitDstStageMask = &stage;
    info.pCommandBuffers = &cmd;
    info.pSignalSemaphores = &over.drawn[image];
    CHECK( real.QueueSubmit( to, 1, &info, over.fence[image] ) );
    pthread_mutex_unlock( &queue_lock );
    wine_nx_framegen_device_unlock( over.dev );
    return over.drawn[image];
}

/* How far, in 255ths, a picture is from the scene at shift as it goes by over
 * so many pixels, the text left out; and how rough both are along the way. */
static double blur_apart( const unsigned char *pixels, double shift, double over, double *rough, double *should )
{
    enum { PARTS = 16 };
    double sum = 0.0, was = 0.0, ought = 0.0;
    float before[2] = { 0 };
    unsigned int x, y, i, count = 0;

    *rough = *should = 0.0;
    for (y = EDGE; y < HUD_Y - 12; y++)
        for (x = EDGE; x < WIDTH - EDGE; x++)
        {
            float light = 0.0f, is = pixels[4 * (y * WIDTH + x) + 1];

            for (i = 0; i < PARTS; i++)
            {
                const double at = shift + x + over * ((i + 0.5) / PARTS - 0.5);
                const int whole = (int)floor( at );
                const float *a = scenes[0][y][whole % SCENE_WIDTH], *b = scenes[0][y][(whole + 1) % SCENE_WIDTH];
                const float c = a[1] + (b[1] - a[1]) * (float)(at - whole);

                light += c * c / PARTS;
            }
            light = 255.0f * sqrtf( light );
            sum += (is - light) * (is - light);
            if (x > EDGE)
            {
                was += (is - before[0]) * (is - before[0]);
                ought += (light - before[1]) * (light - before[1]);
            }
            before[0] = is;
            before[1] = light;
            count++;
        }
    *rough = sqrt( was / count );
    *should = sqrt( ought / count );
    return sqrt( sum / count );
}

/* Motion blur over the pictures of one run: each is the scene as it goes by for
 * so much of a refresh, the made ones and the program's own alike; the text over
 * it keeps its edges. Medium's is as long as the scene goes on in a refresh. */
static void blurred( struct wine_nx_framegen *fg, struct program *p, const char *name, struct run *how, int blur, double refresh )
{
    const double over = (blur == WINE_NX_FRAMEGEN_BLUR_STRONG ? 2.0 : 0.5 * blur) * refresh;
    double before, at, rough, should, letters, beside, apart, worst = 0.0, text = 0.0, least = 1e9, most = 0.0, ought = 0.0;
    unsigned int i, count = 0;
    struct stats stats;

    wine_nx_framegen_blur_configure( blur );
    CHECK( program_run( p, fg, how, 10 ) );
    show_report();
    before = how->shift - 8.0 * how->speed;
    record_shots( 1 );
    CHECK( program_run( p, fg, how, 24 ) );
    record_shots( 0 );
    stats = stats_of( fg );
    show_report();
    for (i = 0; i < screen.shot_count; i++)
    {
        const unsigned char *pixels = screen.shots[i].pixels;

        if (!screen.shots[i].fresh) continue;
        before = at = scene_where( pixels, screen.width, 0, count ? before - 8.0 : before, before + 9.0 * how->speed, NULL );
        apart = blur_apart( pixels, at, over, &rough, &should );
        hud_apart( pixels, 0, at, &letters, &beside );
        if (verbose > 1) printf( "        shot %3u: at %7.2f, %5.2f off, %5.2f rough of %5.2f, the letters %.1f off\n",
                                 i, at, apart, rough, should, letters );
        if (apart > worst) worst = apart;
        if (letters > text) text = letters;
        if (rough < least) least = rough;
        if (rough > most) most = rough;
        ought += should;
        count++;
    }
    ought /= count ? count : 1;
    expect( count > 20, "%s: %u pictures looked at", name, count );
    expect( worst < 9.0, "%s: each is the scene over %.1f pixels, %.1f of 255 off at most", name, over, worst );
    expect( least > 0.75 * ought && most < 1.3 * ought, "%s: as rough as that, %.1f to %.1f of %.1f", name, least, most, ought );
    expect( text < 6.0, "%s: the letters are as sharp as ever, %.1f off at most", name, text );
    expect( blur ? stats.pictures_blurred + 2 >= stats.pictures && stats.picture[2] > 0.0 : !stats.pictures_blurred,
            "%s: %u of %u pictures blurred", name, stats.pictures_blurred, stats.pictures );
}

static void test_blur( void )
{
    struct wine_nx_framegen_device *dev;
    struct wine_nx_framegen_info info;
    struct wine_nx_framegen *fg;
    struct program p;
    struct run how = { .speed = 12.0, .turns = 1 };
    struct stats stats;

    screen_open( WIDTH, HEIGHT );
    program_open( &p );
    dev = fg_device();
    info = fg_info();
    hud = 0;
    fg = fg_open( dev, &info, WINE_NX_FRAMEGEN_LOCKED );
    CHECK( program_run( &p, fg, &how, 12 ) );
    show_report();
    /* as the program runs, on and off */
    blurred( fg, &p, "medium", &how, WINE_NX_FRAMEGEN_BLUR_MEDIUM, 6.0 );
    blurred( fg, &p, "off", &how, WINE_NX_FRAMEGEN_BLUR_OFF, 6.0 );
    blurred( fg, &p, "light", &how, WINE_NX_FRAMEGEN_BLUR_LIGHT, 6.0 );
    blurred( fg, &p, "strong", &how, WINE_NX_FRAMEGEN_BLUR_STRONG, 6.0 );
    /* no frame is made at the screen's rate, and the blur is the same */
    wine_nx_framegen_configure( WINE_NX_FRAMEGEN_ADAPTIVE );
    how.speed = 6.0;
    blurred( fg, &p, "fast", &how, WINE_NX_FRAMEGEN_BLUR_MEDIUM, 6.0 );
    stats = stats_of( fg );
    expect( !stats.made, "%u made at the screen's rate", stats.made );
    /* nor without frame generation */
    wine_nx_framegen_configure( WINE_NX_FRAMEGEN_OFF );
    expect( wine_nx_framegen_wanted(), "motion blur alone is reason enough" );
    blurred( fg, &p, "alone", &how, WINE_NX_FRAMEGEN_BLUR_MEDIUM, 6.0 );
    stats = stats_of( fg );
    expect( !stats.made, "%u made without frame generation", stats.made );
    wine_nx_framegen_blur_configure( WINE_NX_FRAMEGEN_BLUR_OFF );
    expect( !wine_nx_framegen_wanted(), "with neither there is none" );
    CHECK( program_run( &p, fg, &how, 8 ) );
    show_report();
    CHECK( program_run( &p, fg, &how, 8 ) );
    stats = stats_of( fg );
    expect( !stats.pictures_blurred && !stats.works, "nothing is searched or blurred with both off" );
    hud = -1;
    wine_nx_framegen_destroy( fg );
    program_close( &p );
    wine_nx_framegen_device_destroy( dev );
    screen_close();
}

/* A screen twice as large, the picture through win32u's scalers, and something
 * drawn over: 0 FSR, 1 the plain one. With motion blur too. */
static void scaled( int plain, int blur )
{
    struct wine_nx_framegen_device *dev;
    struct wine_nx_framegen_info info;
    struct wine_nx_framegen *fg;
    struct program p;
    struct steps steps;
    struct stats stats;
    struct run how = { .speed = 8.0, .turns = 1 };
    unsigned int i, white = 0, fresh = 0;
    void *mapped;

    screen_open( 2 * WIDTH, 2 * HEIGHT );
    program_open( &p );
    memset( &over, 0, sizeof(over) );
    over.dev = dev = fg_device();
    mapped = staging_make( 4 * 16 * 16, &over.buffer, &over.memory );
    memset( mapped, 0xff, 4 * 16 * 16 );
    for (i = 0; i < 3; i++)
    {
        over.cmd[i] = cmd_make( pool );
        over.drawn[i] = semaphore_make();
        over.fence[i] = fence_make();
    }
    info = fg_info();
    info.format = plain ? VK_FORMAT_R8G8B8A8_UNORM : VK_FORMAT_B8G8R8A8_SRGB;
    info.overlay = draw_over;
    if (plain)
    {
#ifdef HAVE_BLIT
        const float place[4] = { 0, 0, 2 * WIDTH, 2 * HEIGHT };

        memcpy( info.scale_push, place, sizeof(place) );
        info.scale_push_size = sizeof(place);
        info.scale_groups[0] = (2 * WIDTH + 7) / 8;
        info.scale_groups[1] = (2 * HEIGHT + 7) / 8;
        info.scale_code[0] = blit_comp_spv;
        info.scale_size[0] = sizeof(blit_comp_spv);
        info.scale_linear = info.scale_border[0] = info.scale_border[1] = 1;
#endif
    }
    else
    {
        struct fsr_constants fsr;

        fsr_set_constants( &fsr, info.scale_groups, (uint32_t[]){ WIDTH, HEIGHT }, (float[]){ 0, 0, 2 * WIDTH, 2 * HEIGHT },
                           (uint32_t[]){ 2 * WIDTH, 2 * HEIGHT }, 0.2f );
        memcpy( info.scale_push, &fsr, sizeof(fsr) );
        info.scale_push_size = sizeof(fsr);
        info.scale_code[0] = easu_comp_spv;
        info.scale_size[0] = sizeof(easu_comp_spv);
        info.scale_code[1] = rcas_comp_spv;
        info.scale_size[1] = sizeof(rcas_comp_spv);
    }
    wine_nx_framegen_blur_configure( blur );
    fg = fg_open( dev, &info, WINE_NX_FRAMEGEN_LOCKED );
    CHECK( program_run( &p, fg, &how, 16 ) );
    show_report();
    record_shots( 1 );
    CHECK( program_run( &p, fg, &how, 20 ) );
    record_shots( 0 );
    stats = stats_of( fg );
    show_report();
    if (plain)
        /* The program drew blue where this one has red. */
        for (i = 0; i < screen.shot_count; i++)
        {
            unsigned int k;

            for (k = 0; k < 16 * WIDTH * HEIGHT; k += 4)
            {
                unsigned char red = screen.shots[i].pixels[k];

                screen.shots[i].pixels[k] = screen.shots[i].pixels[k + 2];
                screen.shots[i].pixels[k + 2] = red;
            }
        }
    steps = measure( 60.0, how.shift, 4.0 );
    for (i = 0; i < screen.shot_count; i++)
    {
        const unsigned char *in = screen.shots[i].pixels + 4 * (16 * screen.width + 16);

        fresh += screen.shots[i].fresh;
        white += screen.shots[i].fresh && in[0] == 255 && in[1] == 255 && in[2] == 255;
    }
    expect( steps.count > 30 && fabs( steps.mean - 4.0 ) < 0.3, "the scene moves %.2f a refresh, half of the 8 a frame",
            steps.mean );
    expect( steps.off < 18.0, "%.0f%% of the refreshes are off that", steps.off );
    expect( steps.apart < (blur ? 24.0 : 14.0), "pictures are the scene's, %.1f of 255 off at most", steps.apart );
    expect( blur ? stats.pictures_blurred + 2 >= stats.pictures : !stats.pictures_blurred, "%u of %u blurred",
            stats.pictures_blurred, stats.pictures );
    expect( fresh && white == fresh, "what goes over them is in %u of %u", white, fresh );
    wine_nx_framegen_destroy( fg );
    pthread_mutex_lock( &queue_lock );
    CHECK( test.DeviceWaitIdle( device ) );
    pthread_mutex_unlock( &queue_lock );
    for (i = 0; i < 3; i++)
    {
        real.DestroySemaphore( device, over.drawn[i], NULL );
        real.DestroyFence( device, over.fence[i], NULL );
    }
    real.DestroyBuffer( device, over.buffer, NULL );
    real.FreeMemory( device, over.memory, NULL );
    program_close( &p );
    wine_nx_framegen_device_destroy( dev );
    screen_close();
}

static void test_scaled_fsr( void ) { scaled( 0, 0 ); }
static void test_blur_fsr( void ) { scaled( 0, WINE_NX_FRAMEGEN_BLUR_MEDIUM ); wine_nx_framegen_blur_configure( 0 ); }
#ifdef HAVE_BLIT
static void test_scaled_plain( void ) { scaled( 1, 0 ); }
static void test_blur_plain( void ) { scaled( 1, WINE_NX_FRAMEGEN_BLUR_LIGHT ); wine_nx_framegen_blur_configure( 0 ); }
#endif

struct waiter { struct wine_nx_framegen *fg; VkSemaphore semaphore; VkResult res; double took; };

static void *wait_for_image( void *arg )
{
    struct waiter *waiter = arg;
    double begun = wine_nx_framegen_now();
    uint32_t image;

    waiter->res = wine_nx_framegen_acquire( waiter->fg, UINT64_MAX, waiter->semaphore, VK_NULL_HANDLE, &image );
    waiter->took = wine_nx_framegen_now() - begun;
    return NULL;
}

/* The calls one by one, a swapchain in another's place, and what Vulkan refuses. */
static void test_calls( void )
{
    struct wine_nx_framegen_device *dev;
    struct wine_nx_framegen_info info;
    struct wine_nx_framegen *fg, *next;
    struct program p;
    struct run how = { .speed = 8.0 };
    struct waiter waiter;
    pthread_t thread;
    VkFence fence;
    VkSemaphore semaphores[FG_IMAGES + 1];
    VkImage images[FG_IMAGES];
    uint32_t image, taken[FG_IMAGES], count, i;
    double begun;
    VkResult res;

    screen_open( WIDTH, HEIGHT );
    program_open( &p );
    fence = fence_make();
    for (i = 0; i <= FG_IMAGES; i++) semaphores[i] = semaphore_make();
    dev = fg_device();
    info = fg_info();
    fg = fg_open( dev, &info, WINE_NX_FRAMEGEN_ADAPTIVE );
    count = wine_nx_framegen_images( fg, images );
    expect( count == 7 && wine_nx_framegen_images( fg, NULL ) == 7, "%u images for a program that asks for 3", count );
    for (i = 0; i < count; i++)
        expect( images[i] && !wine_nx_framegen_acquire( fg, 0, semaphores[i], i ? VK_NULL_HANDLE : fence, &taken[i] ) &&
                taken[i] == i, "image %u at once", i );
    CHECK( real.WaitForFences( device, 1, &fence, VK_TRUE, 1000000000ull ) );
    begun = wine_nx_framegen_now();
    res = wine_nx_framegen_acquire( fg, 0, semaphores[count], VK_NULL_HANDLE, &image );
    expect( res == VK_NOT_READY && wine_nx_framegen_now() - begun < 20.0, "none left: %d", res );
    begun = wine_nx_framegen_now();
    res = wine_nx_framegen_acquire( fg, 30000000, semaphores[count], VK_NULL_HANDLE, &image );
    begun = wine_nx_framegen_now() - begun;
    expect( res == VK_TIMEOUT && begun > 28.0 && begun < 150.0, "nor in 30 ms: %d after %.0f", res, begun );
    /* one given back is there for who waits */
    waiter.fg = fg;
    waiter.semaphore = semaphores[count];
    pthread_create( &thread, NULL, wait_for_image, &waiter );
    sleep_for( 50.0 );
    wine_nx_framegen_release( fg, 1, &taken[2] );
    pthread_join( thread, NULL );
    expect( !waiter.res && waiter.took > 40.0 && waiter.took < 150.0, "one given back: %d after %.0f ms", waiter.res, waiter.took );
    /* the swapchain another takes the place of: who waits in it hears of it */
    waiter.semaphore = VK_NULL_HANDLE;
    pthread_create( &thread, NULL, wait_for_image, &waiter );
    sleep_for( 50.0 );
    wine_nx_framegen_halt( fg );
    pthread_join( thread, NULL );
    expect( waiter.res == VK_ERROR_OUT_OF_DATE_KHR, "out of date: %d after %.0f ms", waiter.res, waiter.took );
    next = fg_open( dev, &info, WINE_NX_FRAMEGEN_LOCKED );
    CHECK( real.ResetFences( device, 1, &fence ) );
    res = wine_nx_framegen_present( fg, queue, 0, 1, &semaphores[0], fence );
    expect( res == VK_ERROR_OUT_OF_DATE_KHR, "a present to the old one: %d", res );
    CHECK( real.WaitForFences( device, 1, &fence, VK_TRUE, 1000000000ull ) );
    wine_nx_framegen_destroy( fg );
    CHECK( program_run( &p, next, &how, 12 ) );
    pthread_mutex_lock( &screen.lock );
    count = screen.presents;
    pthread_mutex_unlock( &screen.lock );
    expect( count > 10, "%u pictures from the one after it", count );

    /* The screen refuses: the program is told, and its fence still signalled. */
    pthread_mutex_lock( &screen.lock );
    screen.fail_after = 3;
    screen.fail_with = VK_ERROR_OUT_OF_DATE_KHR;
    pthread_mutex_unlock( &screen.lock );
    for (i = 0; i < 40 && !(res = program_run( &p, next, &how, 1 )); i++) {}
    expect( res == VK_ERROR_OUT_OF_DATE_KHR && i < 12, "refused by the screen: %d after %u frames", res, i );
    expect( !dev->refused, "which is not frame generation's fault" );
    wine_nx_framegen_destroy( next );
    program_close( &p );
    screen_close();

    /* Vulkan refuses three times over: the device does without. */
    screen_open( WIDTH, HEIGHT );
    for (i = 0; i < FG_REFUSED; i++)
    {
        program_open( &p );
        info = fg_info();
        screen.fail_after = 2;
        screen.fail_with = VK_ERROR_DEVICE_LOST;
        fg = fg_open( dev, &info, WINE_NX_FRAMEGEN_LOCKED );
        for (count = 0; count < 40 && !(res = program_run( &p, fg, &how, 1 )); count++) {}
        expect( res == VK_ERROR_OUT_OF_DATE_KHR && count < 12, "refused by Vulkan: %d after %u frames", res, count );
        wine_nx_framegen_destroy( fg );
        program_close( &p );
        /* the image that was never presented */
        pthread_mutex_lock( &screen.lock );
        for (count = 0; count < 3; count++)
            if (screen.images[count].state == SCREEN_ACQUIRED) screen.images[count].state = SCREEN_FREE;
        pthread_mutex_unlock( &screen.lock );
    }
    res = wine_nx_framegen_create( dev, &info, &fg );
    expect( res == VK_ERROR_FEATURE_NOT_PRESENT && !fg, "not again then: %d", res );
    wine_nx_framegen_device_destroy( dev );

    /* A device goes with its swapchain still there. */
    program_open( &p );
    dev = fg_device();
    info = fg_info();
    fg = fg_open( dev, &info, WINE_NX_FRAMEGEN_LOCKED );
    CHECK( program_run( &p, fg, &how, 6 ) );
    program_close( &p );
    expect( wine_nx_framegen_active(), "one has the screen" );
    wine_nx_framegen_device_destroy( dev );
    expect( !live && !wine_nx_framegen_active(), "none left" );
    pthread_mutex_lock( &queue_lock );
    CHECK( test.DeviceWaitIdle( device ) );
    pthread_mutex_unlock( &queue_lock );
    for (i = 0; i <= FG_IMAGES; i++) real.DestroySemaphore( device, semaphores[i], NULL );
    real.DestroyFence( device, fence, NULL );
    screen_close();
}

/* A program that draws with depth buffers, all of whose calls go through
 * framegen_depth.c as Direct3D's and Zink's do. The near third of the picture
 * goes on twice as fast as the rest, which only its depth can tell. */
#define DEPTH_WIDTH     (2 * WIDTH)     /* of the picture's shape, and larger than what is not looked at */
#define DEPTH_HEIGHT    (2 * HEIGHT)
#define DEPTHS          2

struct depths
{
#define F(name) PFN_vk##name name;
    F(CreateImage) F(DestroyImage) F(CreateImageView) F(DestroyImageView) F(CreateRenderPass) F(DestroyRenderPass)
    F(CreateFramebuffer) F(DestroyFramebuffer) F(BeginCommandBuffer) F(CmdBeginRenderPass) F(CmdClearAttachments)
    F(QueueSubmit) F(CmdSetViewport) PFN_vkCmdEndRenderPass CmdEndRenderPass;
#undef F
    struct { VkImage color, image; VkDeviceMemory color_memory, memory; VkImageView color_view, view; VkFramebuffer framebuffer; } of[DEPTHS];
    VkRenderPass pass;
    VkCommandPool pool;
    VkCommandBuffer cmd[TURNS];
    VkFence fence[TURNS];
    int used[TURNS];
    unsigned int turn;
};

static VkImageView depths_image( struct depths *d, VkFormat format, VkImageUsageFlags usage, VkImageAspectFlags aspect,
                                 VkImage *image, VkDeviceMemory *at )
{
    VkImageCreateInfo info = { .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = format,
                               .extent = { DEPTH_WIDTH, DEPTH_HEIGHT, 1 }, .mipLevels = 1, .arrayLayers = 1,
                               .samples = VK_SAMPLE_COUNT_1_BIT, .usage = usage };
    VkImageViewCreateInfo view_info = { .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .viewType = VK_IMAGE_VIEW_TYPE_2D,
                                        .format = format, .subresourceRange = { aspect, 0, 1, 0, 1 } };
    VkMemoryRequirements need;
    VkImageView view;

    CHECK( d->CreateImage( device, &info, NULL, image ) );
    real.GetImageMemoryRequirements( device, *image, &need );
    *at = memory_for( need, 0 );
    CHECK( real.BindImageMemory( device, *image, *at, 0 ) );
    view_info.image = *image;
    CHECK( d->CreateImageView( device, &view_info, NULL, &view ) );
    return view;
}

static void depths_open( struct depths *d, int zink )
{
    const VkAttachmentDescription attachments[2] =
    {
        { .format = VK_FORMAT_R8G8B8A8_UNORM, .samples = VK_SAMPLE_COUNT_1_BIT, .loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
          .storeOp = VK_ATTACHMENT_STORE_OP_STORE, .finalLayout = VK_IMAGE_LAYOUT_GENERAL },
        { .format = VK_FORMAT_D32_SFLOAT, .samples = VK_SAMPLE_COUNT_1_BIT, .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
          .storeOp = VK_ATTACHMENT_STORE_OP_STORE, .finalLayout = VK_IMAGE_LAYOUT_GENERAL },
    };
    const VkAttachmentReference color = { 0, VK_IMAGE_LAYOUT_GENERAL }, depth = { 1, VK_IMAGE_LAYOUT_GENERAL };
    const VkSubpassDescription subpass = { .colorAttachmentCount = 1, .pColorAttachments = &color, .pDepthStencilAttachment = &depth };
    const VkSubpassDependency after[2] =
    {
        { VK_SUBPASS_EXTERNAL, 0, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT,
          VK_ACCESS_MEMORY_WRITE_BIT, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT, 0 },
        { 0, VK_SUBPASS_EXTERNAL, VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
          VK_ACCESS_MEMORY_WRITE_BIT, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT, 0 },
    };
    const VkRenderPassCreateInfo pass = { .sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO, .attachmentCount = 2,
                                          .pAttachments = attachments, .subpassCount = 1, .pSubpasses = &subpass,
                                          .dependencyCount = 2, .pDependencies = after };
    unsigned int i;

    memset( d, 0, sizeof(*d) );
#define F(name) \
    d->name = (PFN_vk##name)wine_nx_framegen_depth_proc( device, hook_device_proc, "vk" #name, hook_device_proc( device, "vk" #name ), zink ); \
    if (!d->name) d->name = (PFN_vk##name)hook_device_proc( device, "vk" #name );
    F(CreateImage) F(DestroyImage) F(CreateImageView) F(DestroyImageView) F(CreateRenderPass) F(DestroyRenderPass)
    F(CreateFramebuffer) F(DestroyFramebuffer) F(BeginCommandBuffer) F(CmdBeginRenderPass) F(CmdClearAttachments)
    F(QueueSubmit) F(CmdSetViewport) F(CmdEndRenderPass)
#undef F
    CHECK( d->CreateRenderPass( device, &pass, NULL, &d->pass ) );
    for (i = 0; i < DEPTHS; i++)
    {
        VkFramebufferCreateInfo info = { .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, .renderPass = d->pass,
                                         .attachmentCount = 2, .width = DEPTH_WIDTH, .height = DEPTH_HEIGHT, .layers = 1 };
        VkImageView views[2];

        views[0] = d->of[i].color_view = depths_image( d, attachments[0].format, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
                                                       VK_IMAGE_ASPECT_COLOR_BIT, &d->of[i].color, &d->of[i].color_memory );
        views[1] = d->of[i].view = depths_image( d, attachments[1].format, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT,
                                                 VK_IMAGE_ASPECT_DEPTH_BIT, &d->of[i].image, &d->of[i].memory );
        info.pAttachments = views;
        CHECK( d->CreateFramebuffer( device, &info, NULL, &d->of[i].framebuffer ) );
    }
    d->pool = pool_make();
    for (i = 0; i < TURNS; i++)
    {
        d->cmd[i] = cmd_make( d->pool );
        d->fence[i] = fence_make();
    }
}

static void depths_wait( struct depths *d )
{
    for (unsigned int i = 0; i < TURNS; i++)
        if (d->used[i]) CHECK( real.WaitForFences( device, 1, &d->fence[i], VK_TRUE, UINT64_MAX ) );
}

/* The program is done with it, which is all it knows of. */
static void depths_drop( struct depths *d, unsigned int i )
{
    depths_wait( d );
    d->DestroyFramebuffer( device, d->of[i].framebuffer, NULL );
    d->DestroyImageView( device, d->of[i].color_view, NULL );
    d->DestroyImageView( device, d->of[i].view, NULL );
    d->DestroyImage( device, d->of[i].color, NULL );
    d->DestroyImage( device, d->of[i].image, NULL );
    real.FreeMemory( device, d->of[i].color_memory, NULL );
    real.FreeMemory( device, d->of[i].memory, NULL );
    memset( &d->of[i], 0, sizeof(d->of[i]) );
}

static void depths_close( struct depths *d )
{
    unsigned int i;

    for (i = 0; i < DEPTHS; i++) if (d->of[i].image) depths_drop( d, i );
    for (i = 0; i < TURNS; i++) real.DestroyFence( device, d->fence[i], NULL );
    d->DestroyRenderPass( device, d->pass, NULL );
    real.DestroyCommandPool( device, d->pool, NULL );
}

/* How a frame of that program's is drawn: passes with each buffer. */
struct drawn
{
    unsigned int passes[DEPTHS];
    int flipped, turned, clear_last;
};

static void depths_frame( struct depths *d, const struct drawn *how )
{
    const unsigned int t = d->turn++ % TURNS;
    const float far = how->turned ? 0.0f : 1.0f, near = 0.5f;
    VkCommandBufferBeginInfo begin = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    VkSubmitInfo submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &d->cmd[t] };
    unsigned int i, k;

    if (d->used[t])
    {
        CHECK( real.WaitForFences( device, 1, &d->fence[t], VK_TRUE, UINT64_MAX ) );
        CHECK( real.ResetFences( device, 1, &d->fence[t] ) );
    }
    CHECK( d->BeginCommandBuffer( d->cmd[t], &begin ) );
    for (i = 0; i < DEPTHS; i++)
        for (k = 0; k < how->passes[i]; k++)
        {
            const VkClearValue values[2] = { { .depthStencil = { 0 } }, { .depthStencil = { far, 0 } } };
            const VkRenderPassBeginInfo info = { .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, .renderPass = d->pass,
                                                 .framebuffer = d->of[i].framebuffer,
                                                 .renderArea = { { 0, 0 }, { DEPTH_WIDTH, DEPTH_HEIGHT } },
                                                 .clearValueCount = 2, .pClearValues = values };
            const VkClearAttachment to = { VK_IMAGE_ASPECT_DEPTH_BIT, 0, { .depthStencil = { near, 0 } } };
            const VkClearAttachment away = { VK_IMAGE_ASPECT_DEPTH_BIT, 0, { .depthStencil = { far, 0 } } };
            const VkClearRect third = { { { 0, how->flipped ? 2 * DEPTH_HEIGHT / 3 : 0 }, { DEPTH_WIDTH, DEPTH_HEIGHT / 3 } }, 0, 1 };
            const VkClearRect whole = { { { 0, 0 }, { DEPTH_WIDTH, DEPTH_HEIGHT } }, 0, 1 };
            const VkViewport view = { 0.0f, how->flipped ? 0.0f : DEPTH_HEIGHT, DEPTH_WIDTH,
                                      how->flipped ? DEPTH_HEIGHT : -(float)DEPTH_HEIGHT, 0.0f, 1.0f };

            d->CmdBeginRenderPass( d->cmd[t], &info, VK_SUBPASS_CONTENTS_INLINE );
            d->CmdSetViewport( d->cmd[t], 0, 1, &view );
            /* the one that counts has the picture's depth, the other one nothing */
            if (i == 1) d->CmdClearAttachments( d->cmd[t], 1, &to, 1, &third );
            if (how->clear_last) d->CmdClearAttachments( d->cmd[t], 1, &away, 1, &whole );
            d->CmdEndRenderPass( d->cmd[t] );
        }
    CHECK( real.EndCommandBuffer( d->cmd[t] ) );
    CHECK( d->QueueSubmit( queue, 1, &submit, d->fence[t] ) );
    d->used[t] = 1;
}

/* So many frames; how many of them had a buffer, and in how many the camera's
 * motion came out of it. */
static struct stats depth_run( struct program *p, struct wine_nx_framegen *fg, struct depths *d, const struct drawn *how,
                               double *shift, unsigned int frames )
{
    struct stats before = stats_of( fg ), stats;

    for (unsigned int i = 0; i < frames; i++, *shift += 6.0)
    {
        depths_frame( d, how );
        nearer = *shift;
        CHECK( program_frame( p, fg, 0, *shift ) );
    }
    stats = stats_of( fg );
    stats.near -= before.near;
    stats.camera -= before.camera;
    return stats;
}

/* What is shown instead of the picture with something said by hand: the
 * colours, BGR, a sixth from its top, where the scene is near, and at half its
 * height, where it is far away. */
static void depth_view( struct program *p, struct wine_nx_framegen *fg, struct depths *d, const struct drawn *how, double *shift,
                        const int adjusts[WINE_NX_DEPTH_ADJUSTS], int colours[2][3] )
{
    unsigned int i, x, c;

    for (i = 0; i < WINE_NX_DEPTH_ADJUSTS; i++) wine_nx_framegen_depth_adjust( i, adjusts[i] );
    depth_run( p, fg, d, how, shift, 8 );
    record_shots( 1 );
    depth_run( p, fg, d, how, shift, 4 );
    record_shots( 0 );
    memset( colours, 0, 2 * sizeof(colours[0]) );
    if (!screen.shot_count) return;
    for (i = 0; i < 2; i++)
        for (c = 0; c < 3; c++)
        {
            const unsigned char *row = screen.shots[screen.shot_count - 1].pixels + 4 * screen.width * (screen.height * (i ? 3 : 1) / 6);

            for (x = 20; x < 300; x++) colours[i][c] += row[4 * x + c];
            colours[i][c] /= 280;
        }
}

static int about( const int colour[3], int blue, int green, int red )
{
    return abs( colour[0] - blue ) < 4 && abs( colour[1] - green ) < 4 && abs( colour[2] - red ) < 4;
}

/* By hand, and seen. The buffer that counts is the second, where 0 is far
 * away, and what is near is at 0.5. */
static void depth_by_hand( struct program *p, struct wine_nx_framegen *fg, struct depths *d, const struct drawn *how, double *shift )
{
    static const struct { const char *name; int adjusts[WINE_NX_DEPTH_ADJUSTS], near[3], far[3]; const char *label; } ways[] =
    {
        { "how far away",            { 0, 0, 0, 0, 0, 1 },   { 0, 0, 0 },       { 255, 255, 255 }, "DEPTH 2 OF 2: 640X360 D32F REVERSED" },
        { "a near far plane",        { 0, 0, 0, 0, 3, 1 },   { 128, 128, 128 }, { 255, 255, 255 }, "DEPTH 2 OF 2" },
        { "upside down",             { 0, 2, 0, 0, 0, 1 },   { 255, 255, 255 }, { 255, 255, 255 }, "FLIPPED" },
        { "1 is far away",           { 0, 1, 1, 0, 2, 1 },   { 255, 255, 255 }, { 0, 0, 0 },       "DEPTH 2 OF 2" },
        { "logarithms",              { 2, 1, 2, 1, 3, 1 },   { 128, 128, 128 }, { 255, 255, 255 }, "LOG" },
        { "in proportion",           { 2, 1, 2, 2, 3, 1 },   { 191, 191, 191 }, { 255, 255, 255 }, "LINEAR" },
        { "the other one",           { 1, 0, 0, 0, 0, 1 },   { 255, 255, 255 }, { 255, 255, 255 }, "DEPTH 1 OF 2" },
        { "one there is none of",    { 5, 0, 0, 0, 0, 1 },   { 64, 0, 0 },      { 64, 0, 0 },      "NO DEPTH BUFFER" },
    };
    static const int use[WINE_NX_DEPTH_ADJUSTS] = { 0, 0, 0, 0, 0, 2 }, none[WINE_NX_DEPTH_ADJUSTS];
    int colours[2][3];
    char text[128];
    unsigned int i;

    for (i = 0; i < sizeof(ways) / sizeof(ways[0]); i++)
    {
        depth_view( p, fg, d, how, shift, ways[i].adjusts, colours );
        wine_nx_framegen_depth_label( text, sizeof(text) );
        expect( about( colours[0], ways[i].near[0], ways[i].near[1], ways[i].near[2] ) &&
                about( colours[1], ways[i].far[0], ways[i].far[1], ways[i].far[2] ) && strstr( text, ways[i].label ),
                "by hand, %s: %d %d %d where it is near, %d %d %d far away; %s", ways[i].name, colours[0][0], colours[0][1],
                colours[0][2], colours[1][0], colours[1][1], colours[1][2], text );
    }
    depth_view( p, fg, d, how, shift, none, colours );      /* the camera's motion is found again */
    depth_run( p, fg, d, how, shift, 10 );
    depth_view( p, fg, d, how, shift, use, colours );
    expect( colours[0][1] > colours[0][0] + 40 && colours[0][1] > colours[0][2] + 40, "green where the depth is used: %d %d %d",
            colours[0][0], colours[0][1], colours[0][2] );
    depth_view( p, fg, d, how, shift, none, colours );
    {
        double apart;

        scene_where( screen.shots[screen.shot_count - 1].pixels, screen.width, 0, *shift - 60.0, *shift + 6.0, &apart );
        expect( apart < 40.0, "and the picture again, %.1f off", apart );
    }
}

static void depth_test( int zink )
{
    struct wine_nx_framegen_device *dev;
    struct wine_nx_framegen_info info;
    struct wine_nx_framegen *fg;
    struct program p;
    struct depths d;
    struct drawn how = { .passes = { 1, 3 } };
    struct stats stats;
    double shift = 0.0;
    char text[400];

    expect( !wine_nx_framegen_depth_proc( device, hook_device_proc, "vkCmdDraw", hook_device_proc( device, "vkCmdDraw" ), zink ),
            "draws are left alone" );
    screen_open( WIDTH, HEIGHT );
    program_open( &p );
    wine_nx_framegen_depth_configure( 1 );
    dev = fg_device();
    info = fg_info();
    fg = fg_open( dev, &info, WINE_NX_FRAMEGEN_LOCKED );
    depths_open( &d, zink );
    stats = depth_run( &p, fg, &d, &how, &shift, 30 );
    wine_nx_framegen_depth_report( text, sizeof(text) );
    show_report();
    expect( strstr( text, "number 2 of 2" ) && strstr( text, "; 2 is 640x360 D32F, 1 passes after a clear, 2 before it" ), "the buffer most is drawn with: %s", text );
    expect( stats.near >= 20 && stats.camera >= stats.near - 10, "seen in %u frames, the camera's motion in %u", stats.near, stats.camera );
    if (zink)
    {
        /* what is drawn into an FBO, which its viewports tell */
        how.flipped = 1;
        stats = depth_run( &p, fg, &d, &how, &shift, 40 );
        wine_nx_framegen_depth_report( text, sizeof(text) );
        expect( strstr( text, "upside down" ) != NULL, "drawn upside down: %s", text );
        expect( stats.camera >= 25, "and right that way, in %u of %u", stats.camera, stats.near );
        how.flipped = 0;
    }
    how.turned = 1;
    stats = depth_run( &p, fg, &d, &how, &shift, 40 );
    wine_nx_framegen_depth_report( text, sizeof(text) );
    expect( strstr( text, "0 far away" ) && !strstr( text, "upside" ), "0 is far away: %s", text );
    expect( stats.camera >= 25, "and right, in %u of %u", stats.camera, stats.near );
    depth_by_hand( &p, fg, &d, &how, &shift );
    /* cleared before the frame is shown: nothing to be had, and it goes on without */
    how.clear_last = 1;
    how.passes[0] = 0;
    how.passes[1] = 1;
    depths_frame( &d, &how );
    /* it goes while the last frame's work may still read it */
    depths_drop( &d, 1 );
    how = (struct drawn){ .passes = { 2, 0 } };
    stats = depth_run( &p, fg, &d, &how, &shift, 10 );
    wine_nx_framegen_depth_report( text, sizeof(text) );
    expect( stats.near >= 6 && strstr( text, "number 1 of 1" ), "then the one that is left, %u times: %s", stats.near, text );
    how.passes[0] = 0;
    stats = depth_run( &p, fg, &d, &how, &shift, 10 );
    wine_nx_framegen_depth_report( text, sizeof(text) );
    expect( stats.near <= 4 && !strncmp( text, "none", 4 ), "a frame drawn without: %s", text );
    show_report();
    depths_close( &d );
    wine_nx_framegen_depth_report( text, sizeof(text) );
    expect( !strncmp( text, "none", 4 ) && !strchr( text, '(' ), "all of them gone: %s", text );
    nearer = 0.0;
    wine_nx_framegen_depth_configure( 0 );
    wine_nx_framegen_destroy( fg );
    program_close( &p );
    wine_nx_framegen_depth_device_gone( device );
    wine_nx_framegen_device_destroy( dev );
    screen_close();
}

/* ------------------------------------------------------------------------- */
/* The camera's motion (camera.comp) by itself */

/* Flat walls, each as near at (x, y) as wall . (x, y, 1), places counted from the
 * middle in halves of the width; the nearest is what is seen. Below low, if there
 * is one, all is far away. */
struct world { unsigned int count; double walls[6][3], low; };

/* A camera that turns (left and right, up and down, over; in degrees) and goes
 * (aside, down, ahead), as camera.glsl has it: a, b and c. */
static void camera_truth( const double turn[3], const double go[3], double wide, double m[3][4] )
{
    const double a = turn[0] * M_PI / 180, b = turn[1] * M_PI / 180, c = turn[2] * M_PI / 180;
    const double yaw[3][3] = { { cos( a ), 0, sin( a ) }, { 0, 1, 0 }, { -sin( a ), 0, cos( a ) } };
    const double pitch[3][3] = { { 1, 0, 0 }, { 0, cos( b ), -sin( b ) }, { 0, sin( b ), cos( b ) } };
    const double roll[3][3] = { { cos( c ), -sin( c ), 0 }, { sin( c ), cos( c ), 0 }, { 0, 0, 1 } };
    double r[3][3] = { { 0 } };
    unsigned int i, j, k, l;

    for (i = 0; i < 3; i++) for (j = 0; j < 3; j++) for (k = 0; k < 3; k++) for (l = 0; l < 3; l++) r[i][j] += roll[i][k] * pitch[k][l] * yaw[l][j];
    for (i = 0; i < 3; i++)
    {
        const double lens = i < 2 ? wide : 1;

        m[i][0] = r[i][0] * lens / wide;
        m[i][1] = r[i][1] * lens / wide;
        m[i][2] = r[i][2] * lens;
        m[i][3] = -(r[i][0] * go[0] + r[i][1] * go[1] + r[i][2] * go[2]) * lens;
    }
}

/* Where a place goes, and how many times as far away it is then. */
static double camera_goes( const double m[3][4], double x, double y, double near, double to[2] )
{
    const double p[4] = { x, y, 1, near };
    double q[3] = { 0 };
    unsigned int i, j;

    for (i = 0; i < 3; i++) for (j = 0; j < 4; j++) q[i] += m[i][j] * p[j];
    to[0] = q[0] / q[2];
    to[1] = q[1] / q[2];
    return q[2];
}

/* How near the world is at a place: of the frame before without m, of this one with it. */
static double world_near( const struct world *w, const double m[3][4], double x, double y )
{
    double most = 0;
    unsigned int i, j, k;

    if (w->low && y > w->low) return 0;
    for (i = 0; i < w->count; i++)
    {
        const double *wall = w->walls[i];
        double h[3][4], p[3], over;

        if (!m) { most = fmax( most, wall[0] * x + wall[1] * y + wall[2] ); continue; }
        /* the place of the frame before that comes here: Gauss' elimination */
        for (j = 0; j < 3; j++) for (k = 0; k < 3; k++) h[j][k] = m[j][k] + m[j][3] * wall[k];
        h[0][3] = x; h[1][3] = y; h[2][3] = 1;
        for (j = 0; j < 3; j++)
        {
            unsigned int l, n;

            for (l = j, n = j + 1; n < 3; n++) if (fabs( h[n][j] ) > fabs( h[l][j] )) l = n;
            for (k = 0; k < 4; k++) { const double t = h[j][k]; h[j][k] = h[l][k]; h[l][k] = t; }
            for (n = 0; n < 3; n++)
            {
                const double f = n == j ? 0 : h[n][j] / h[j][j];
                for (k = 0; k < 4; k++) h[n][k] -= f * h[j][k];
            }
        }
        for (j = 0; j < 3; j++) p[j] = h[j][3] / h[j][j];
        if (p[2] <= 0) continue;
        over = 1 / p[2];        /* (x, y, 1) is where (p, 1) goes, over that */
        most = fmax( most, (wall[0] * p[0] + wall[1] * p[1] + wall[2] * p[2]) / p[2] / over );
    }
    return most;
}

static uint16_t to_half( double value )
{
    float f = value;
    uint32_t bits;
    int e;

    memcpy( &bits, &f, sizeof(bits) );
    e = (int)(bits >> 23 & 255) - 112;
    return (bits >> 16 & 0x8000) | (e <= 0 ? 0 : e << 10 | (bits >> 13 & 0x3ff));
}

/* A search for it: what the patches say, by hand, and the pass. */
struct search
{
    const char *what;
    struct world world;
    double turn[3], go[3];
    double other;               /* so many of the patches go anywhere else */
    int again;                  /* the frame before went: another way (1), as this one (2) */
    int found;
    double off, over;           /* pixels a place may be off, there and back, and parts of the distance */
    unsigned int frames;        /* in a row, each from the one before on */
};

/* What the frame'th of them is off by, at most: there, back, and in parts of the distance. */
static int camera_search( struct wine_nx_framegen *fg, const struct search *t, unsigned int frame, double off[3] )
{
    const uint32_t cells = fg->cells[1][0], rows = fg->cells[1][1], across = (fg->size[1][0] + 1) / 2, down = (fg->size[1][1] + 1) / 2;
    const double width = fg->info.extent.width, height = fg->info.extent.height, half = width / 2, wide = 1.1, scale = fg->scale_down;
    const VkDeviceSize near_at = 8 * cells * rows, now_at = near_at + 4 * across * down;
    const struct { float cells[2], frame[2], scale, again; } push = { { cells, rows }, { width, height }, scale, t->again || frame };
    const struct pass pass = { .which = PASS_CAMERA, .exact = 3, .camera = 1, .width = 1, .height = 1, PUSH(push),
                               .sampled = { fg->patch[1][0].view, fg->slots[0].near.view, fg->slots[1].near.view } };
    const VkImage images[3] = { fg->patch[1][0].image, fg->slots[0].near.image, fg->slots[1].near.image };
    const uint32_t sizes[3][2] = { { cells, rows }, { across, down }, { across, down } };
    struct camera *camera = (struct camera *)fg->camera;
    VkMemoryBarrier barrier = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER };
    VkSubmitInfo submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO };
    VkDeviceMemory staging_memory;
    VkBuffer staging;
    VkCommandBuffer cmd;
    VkFence fence;
    double m[3][4], to[2];
    unsigned int x, y, i, j, seed = 11 + 20 * frame;
    char *data;

    camera_truth( t->turn, t->go, wide, m );
    data = staging_make( now_at + 4 * across * down, &staging, &staging_memory );
    for (y = 0; y < rows; y++)
        for (x = 0; x < cells; x++)
        {
            const double px = ((4 * x + 2) * scale - width / 2) / half, py = ((4 * y + 2) * scale - height / 2) / half;
            uint16_t *patch = (uint16_t *)data + 4 * (cells * y + x);

            camera_goes( m, px, py, world_near( &t->world, NULL, px, py ), to );
            to[0] = (to[0] - px) * half + noise( seed, x, y ) - 0.5;       /* it is found to half a pixel */
            to[1] = (to[1] - py) * half + noise( seed + 1, x, y ) - 0.5;
            if (noise( seed + 2, x, y ) < t->other) for (i = 0; i < 2; i++) to[i] = 120 * noise( seed + 3 + i, x, y ) - 60;
            patch[0] = to_half( to[0] );
            patch[1] = to_half( to[1] );
            patch[2] = to_half( 0.05 );
            patch[3] = to_half( 1 );
        }
    for (y = 0; y < down; y++)
        for (x = 0; x < across; x++)
        {
            const double px = ((2 * x + 0.5) * scale - width / 2) / half, py = ((2 * y + 0.5) * scale - height / 2) / half;

            ((float *)(data + near_at))[across * y + x] = 0.01 * world_near( &t->world, NULL, px, py );
            ((float *)(data + now_at))[across * y + x] = 0.01 * world_near( &t->world, m, px, py );
        }
    if (!frame) memset( camera, 0, sizeof(*camera) );
    if (!frame && t->again)
    {
        const double turn[3] = { -4, 3, 0 }, go[3] = { 0.3, 0, -0.4 };
        double had[3][4];

        if (t->again == 1) camera_truth( turn, go, wide, had );
        else memcpy( had, m, sizeof(had) );
        for (i = 0; i < 3; i++) for (j = 0; j < 4; j++) camera->its[4 * i + j] = had[i][j] / had[2][2];
        camera->unit = 100;     /* and near is a hundredth of what it goes by here */
        camera->sure = 1;
    }

    pthread_mutex_lock( &queue_lock );
    cmd = cmd_make( pool );
    fence = fence_make();
    cmd_begin( cmd );
    for (i = 0; i < 3; i++)
    {
        VkBufferImageCopy copy = whole_copy( sizes[i][0], sizes[i][1] );

        copy.bufferOffset = i == 0 ? 0 : i == 1 ? near_at : now_at;
        test.CmdCopyBufferToImage( cmd, staging, images[i], VK_IMAGE_LAYOUT_GENERAL, 1, &copy );
    }
    barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    real.CmdPipelineBarrier( cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &barrier, 0, NULL, 0, NULL );
    run( fg, cmd, &fg->slots[0].sets[0], &pass );
    barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    barrier.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    real.CmdPipelineBarrier( cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &barrier, 0, NULL, 0, NULL );
    CHECK( real.EndCommandBuffer( cmd ) );
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &cmd;
    CHECK( real.QueueSubmit( queue, 1, &submit, fence ) );
    CHECK( real.WaitForFences( device, 1, &fence, VK_TRUE, UINT64_MAX ) );
    pthread_mutex_unlock( &queue_lock );

    /* Any place that is not far away goes where it does and comes back, and is as much further away. */
    for (y = 0; camera->sure && y < 9; y++)
        for (x = 0; x < 16; x++)
        {
            const double px = (x - 7.5) / 8, py = (y - 4.0) / 4.2 * height / width, near = world_near( &t->world, NULL, px, py );
            double had[3][4], home[3][4], went[2], came[2], far, truth = camera_goes( m, px, py, near, to );

            if (near <= 0) continue;        /* what is far away may as well go as if the camera turned */
            for (i = 0; i < 3; i++) for (j = 0; j < 4; j++)
            {
                had[i][j] = camera->its[4 * i + j] * (j == 3 ? camera->unit * 0.01 : 1);
                home[i][j] = camera->its[12 + 4 * i + j] * (j == 3 ? camera->unit * 0.01 : 1);
            }
            far = camera_goes( (const double (*)[4])had, px, py, near, went );
            off[0] = fmax( off[0], half * hypot( went[0] - to[0], went[1] - to[1] ) );
            off[2] = fmax( off[2], fabs( far / truth - 1 ) );
            camera_goes( (const double (*)[4])home, to[0], to[1], near / truth, came );
            off[1] = fmax( off[1], half * hypot( came[0] - px, came[1] - py ) );
        }
    real.DestroyFence( device, fence, NULL );
    real.DestroyBuffer( device, staging, NULL );
    real.FreeMemory( device, staging_memory, NULL );
    return camera->sure > 0.5;
}

static void camera_searches( uint32_t width, uint32_t height, const struct search *t, unsigned int count )
{
    struct wine_nx_framegen_device *dev;
    struct wine_nx_framegen_info info;
    struct wine_nx_framegen *fg;
    unsigned int frame;

    screen_open( width, height );
    dev = fg_device();
    info = fg_info();
    info.extent = info.screen;
    fg = fg_open( dev, &info, WINE_NX_FRAMEGEN_LOCKED );
    for (; count; count--, t++)
    {
        double off[3] = { 0, 0, 0 };
        unsigned int found = 0;

        for (frame = 0; frame < t->frames; frame++) found += camera_search( fg, t, frame, off );
        if (verbose) printf( "    %-50s found in %u of %u; %.2f pixels off, %.2f back, %.1f %% of the distance\n", t->what, found, t->frames,
                             off[0], off[1], 100 * off[2] );
        expect( found == (t->found ? t->frames : 0), "%s: found in %u of %u", t->what, found, t->frames );
        if (t->found) expect( off[0] < t->off && off[1] < t->off && off[2] < t->over, "%s: %.2f pixels off, %.2f on the way back, %.1f %% of the distance",
                              t->what, off[0], off[1], 100 * off[2] );
    }
    wine_nx_framegen_destroy( fg );
    wine_nx_framegen_device_destroy( dev );
    screen_close();
}

static void test_camera( void )
{
#define WALL(...) { 1, { { __VA_ARGS__ } }, 0 }
#define ROOM { 5, { { 0, 0, 0.12 }, { 0.6, 0, 0 }, { -0.7, 0, 0 }, { 0, 0.9, 0 }, { 0, -1.1, 0 } }, 0 }
#define TOP { 1, { { 0, 0, 0.5 } }, -0.1875 }
    static const struct search large[] =
    {
        { "a wall across the way", WALL( 0, 0, 0.5 ), { 0.5, 0.2, 0 }, { 0.05, 0.02, 0.25 }, 0.0, 0, 1, 1.0, 0.01, 1 },
        { "a wall on the left", WALL( -0.35, 0, 0.5 ), { 1.5, 0, 0 }, { 0.02, 0, 0.2 }, 0.0, 0, 1, 1.0, 0.01, 6 },
        { "a wall that goes by", WALL( 0.4, 0.1, 0.45 ), { -0.5, 0.5, 0.5 }, { 0.2, 0, 0.05 }, 0.1, 0, 1, 1.0, 0.01, 1 },
        { "a room", ROOM, { 1, -0.5, 0 }, { 0.05, 0, 0.4 }, 0.0, 0, 1, 2.0, 0.02, 1 },
        { "a room, and a third goes elsewhere", ROOM, { 2, 0, 0.5 }, { 0, 0.05, 0.5 }, 0.33, 0, 1, 3.0, 0.02, 6 },
        { "a room, and nearly half goes elsewhere", ROOM, { -3, 1, 0 }, { 0.1, 0, 0.6 }, 0.45, 0, 1, 4.0, 0.02, 1 },
        { "the same after another motion", ROOM, { -3, 1, 0 }, { 0.1, 0, 0.6 }, 0.45, 1, 1, 4.0, 0.02, 1 },
        { "the same after the same", ROOM, { -3, 1, 0 }, { 0.1, 0, 0.6 }, 0.45, 2, 1, 4.0, 0.02, 1 },
        { "a quick turn", ROOM, { 9, -2, 1 }, { 0, 0, 0.1 }, 0.2, 0, 1, 3.0, 0.03, 1 },
        { "nothing but what goes elsewhere", ROOM, { 0, 0, 0 }, { 0, 0, 0 }, 1.0, 0, 0, 0, 0, 6 },
    },
    /* which leaves single precision little to go by, and would drift away from frame to frame */
    small[] =
    {
        { "a wall in the top third of a small picture", TOP, { 0, 0, 0 }, { 0.08, 0, 0 }, 0.0, 0, 1, 1.0, 0.02, 40 },
        { "a wall that fills a small picture", WALL( 0.1, 0.2, 0.5 ), { 0.5, 0, 0 }, { 0.05, 0, 0.1 }, 0.0, 0, 1, 1.0, 0.02, 20 },
    };
#undef TOP
#undef ROOM
#undef WALL

    camera_searches( 1280, 720, large, sizeof(large) / sizeof(large[0]) );
    camera_searches( WIDTH, HEIGHT, small, sizeof(small) / sizeof(small[0]) );
}

static void test_depth( void ) { depth_test( 0 ); }
static void test_depth_zink( void ) { depth_test( 1 ); }

/* nvc0's pictures, which are there already and say how near things are
 * themselves; those that do not are done without it. */
static void test_depth_gl( void )
{
    struct wine_nx_framegen_device *dev;
    struct wine_nx_framegen_info info;
    struct wine_nx_framegen *fg;
    struct program p;
    struct stats stats, before;
    VkImage images[FG_IMAGES < 6 ? FG_IMAGES : 6];
    VkDeviceMemory at[sizeof(images) / sizeof(images[0])];
    const unsigned int count = sizeof(images) / sizeof(images[0]);
    double shift = 0.0;
    unsigned int i;

    screen_open( WIDTH, HEIGHT );
    program_open( &p );
    p.leaves = VK_IMAGE_LAYOUT_GENERAL;
    wine_nx_framegen_depth_configure( 1 );
    dev = fg_device();
    info = fg_info();
    for (i = 0; i < count; i++)
    {
        VkImageCreateInfo image = { .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D,
                                    .format = info.format, .extent = { WIDTH, HEIGHT, 1 }, .mipLevels = 1, .arrayLayers = 1,
                                    .samples = VK_SAMPLE_COUNT_1_BIT,
                                    .usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT };
        VkMemoryRequirements need;

        CHECK( real.CreateImage( device, &image, NULL, &images[i] ) );
        real.GetImageMemoryRequirements( device, images[i], &need );
        at[i] = memory_for( need, 0 );
        CHECK( real.BindImageMemory( device, images[i], at[i], 0 ) );
    }
    info.pictures = images;
    info.picture_count = count;
    fg = fg_open( dev, &info, WINE_NX_FRAMEGEN_LOCKED );
    told_near = 1;
    for (i = 0; i < 40; i++, shift += 6.0)
    {
        nearer = shift;
        wine_nx_framegen_depth_written();
        CHECK( program_frame( &p, fg, 0, shift ) );
    }
    before = stats_of( fg );
    expect( before.near >= 30 && before.camera >= 25, "seen in %u frames of 40, the camera's motion in %u", before.near, before.camera );
    told_near = 0;
    for (i = 0; i < 10; i++, shift += 6.0)
    {
        nearer = shift;
        CHECK( program_frame( &p, fg, 0, shift ) );
    }
    stats = stats_of( fg );
    show_report();
    expect( stats.near - before.near <= 4, "without it none is made up, in %u of 10", stats.near - before.near );
    nearer = 0.0;
    wine_nx_framegen_depth_configure( 0 );
    wine_nx_framegen_destroy( fg );
    program_close( &p );
    for (i = 0; i < count; i++)
    {
        real.DestroyImage( device, images[i], NULL );
        real.FreeMemory( device, at[i], NULL );
    }
    wine_nx_framegen_device_destroy( dev );
    screen_close();
}

/* The program's end, for good, so the last of the tests: the threads end though
 * one that is gone holds the locks, and what is called after that, by a thread
 * of Mesa's or by who takes OpenGL down, waits for none of them. */
static void test_end( void )
{
    struct wine_nx_framegen_device *dev;
    struct wine_nx_framegen_info info;
    struct wine_nx_framegen *fg, *other;
    struct program p;
    struct run how = { .speed = 8.0 };
    uint32_t image, drawn;
    VkSemaphore semaphore;
    double begun, took;
    VkFence fence;
    VkResult res;

    screen_open( WIDTH, HEIGHT );
    program_open( &p );
    fence = fence_make();
    semaphore = semaphore_make();
    dev = fg_device();
    info = fg_info();
    fg = fg_open( dev, &info, WINE_NX_FRAMEGEN_LOCKED );
    CHECK( program_run( &p, fg, &how, 6 ) );
    CHECK( wine_nx_framegen_acquire( fg, UINT64_MAX, VK_NULL_HANDLE, fence, &drawn ) );
    CHECK( real.WaitForFences( device, 1, &fence, VK_TRUE, 1000000000ull ) );
    CHECK( real.ResetFences( device, 1, &fence ) );
    expect( wine_nx_framegen_active() && !wine_nx_framegen_stopped(), "it has the screen" );
    pthread_mutex_lock( &live_lock );
    pthread_mutex_lock( &fg->lock );
    begun = wine_nx_framegen_now();
    wine_nx_framegen_stop();
    took = wine_nx_framegen_now() - begun;
    expect( fg->ended && !fg->started && took < 1000.0, "its thread ends in %.0f ms", took );
    expect( !wine_nx_framegen_active() && wine_nx_framegen_stopped(), "and it is over" );

    begun = wine_nx_framegen_now();
    res = wine_nx_framegen_acquire( fg, UINT64_MAX, semaphore, VK_NULL_HANDLE, &image );
    expect( res == VK_ERROR_OUT_OF_DATE_KHR, "no image any more: %d", res );
    res = wine_nx_framegen_present( fg, queue, drawn, 0, NULL, fence );
    expect( res == VK_ERROR_OUT_OF_DATE_KHR, "nor a present: %d", res );
    res = real.WaitForFences( device, 1, &fence, VK_TRUE, 1000000000ull );
    expect( !res, "whose fence is reached all the same: %d", res );
    res = wine_nx_framegen_create( dev, &info, &other );
    expect( res == VK_ERROR_FEATURE_NOT_PRESENT && !other, "nor another swapchain: %d", res );
    expect( !wine_nx_framegen_turn( 0 ), "nor a turn" );
    wine_nx_framegen_set_vsync( fg, 0 );
    wine_nx_framegen_release( fg, 1, &drawn );
    wine_nx_framegen_halt( fg );
    wine_nx_framegen_destroy( fg );
    wine_nx_framegen_device_destroy( dev );
    took = wine_nx_framegen_now() - begun;
    expect( live == fg && took < 500.0, "what there was stays, and nothing waits: %.0f ms", took );
    pthread_mutex_unlock( &fg->lock );
    pthread_mutex_unlock( &live_lock );
    program_close( &p );
    real.DestroySemaphore( device, semaphore, NULL );
    real.DestroyFence( device, fence, NULL );
    screen_close();
}

/* ------------------------------------------------------------------------- */

static VkBool32 VKAPI_CALL complain( VkDebugUtilsMessageSeverityFlagBitsEXT severity, VkDebugUtilsMessageTypeFlagsEXT types,
                                     const VkDebugUtilsMessengerCallbackDataEXT *data, void *arg )
{
    (void)types; (void)arg;
    if (!(severity & (VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT)))
        return VK_FALSE;
    /* what the end leaves on a device that goes */
    if (wine_nx_framegen_stopped() && data->pMessageIdName && strstr( data->pMessageIdName, "VUID-vkDestroyDevice-device-" ))
        return VK_FALSE;
    if (complaints++ < 12) printf( "  WRONG %s: %s\n", testing, data->pMessage );
    fflush( stdout );
    return VK_FALSE;
}

static int vulkan_open( void )
{
    static const char *const layer = "VK_LAYER_KHRONOS_validation";
    static const char *instance_extensions[2] = { VK_KHR_SURFACE_EXTENSION_NAME, VK_EXT_DEBUG_UTILS_EXTENSION_NAME };
    static const char *device_extensions[1] = { VK_KHR_SWAPCHAIN_EXTENSION_NAME };
    static const VkValidationFeatureEnableEXT more[1] = { VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT };
    VkValidationFeaturesEXT checks = { .sType = VK_STRUCTURE_TYPE_VALIDATION_FEATURES_EXT };
    VkApplicationInfo app = { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO };
    VkInstanceCreateInfo info = { .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO };
    VkDebugUtilsMessengerCreateInfoEXT debug = { .sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT };
    VkDeviceQueueCreateInfo queues = { .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO };
    VkDeviceCreateInfo device_info = { .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO };
    VkPhysicalDeviceFeatures features = { 0 }, has;
    VkPhysicalDeviceProperties properties;
    VkLayerProperties layers[64];
    PFN_vkCreateInstance create;
    PFN_vkEnumerateInstanceLayerProperties list;
    PFN_vkCreateDebugUtilsMessengerEXT create_messenger;
    uint32_t count = 64, i, validated = 0;
    float priority = 1.0f;
    pthread_mutexattr_t attr;
    void *library = dlopen( "libvulkan.so.1", RTLD_NOW );

    if (!library || !(instance_proc = (PFN_vkGetInstanceProcAddr)dlsym( library, "vkGetInstanceProcAddr" ))) return 0;
    list = (PFN_vkEnumerateInstanceLayerProperties)instance_proc( NULL, "vkEnumerateInstanceLayerProperties" );
    create = (PFN_vkCreateInstance)instance_proc( NULL, "vkCreateInstance" );
    if (list && list( &count, layers ) >= 0)
        for (i = 0; i < count; i++) validated |= !strcmp( layers[i].layerName, layer );
    if (getenv( "FRAMEGEN_NO_VALIDATION" )) validated = 0;
    app.apiVersion = VK_API_VERSION_1_1;
    info.pApplicationInfo = &app;
    info.enabledExtensionCount = validated ? 2 : 1;
    info.ppEnabledExtensionNames = instance_extensions;
    info.enabledLayerCount = validated;
    info.ppEnabledLayerNames = &layer;
    checks.enabledValidationFeatureCount = 1;
    checks.pEnabledValidationFeatures = more;
    if (validated) info.pNext = &checks;
    if (create( &info, NULL, &instance )) return 0;
#define F(name) test.name = (PFN_vk##name)instance_proc( instance, "vk" #name );
    TEST_INSTANCE_FUNCS(F)
#undef F
#define F(name) real.name = (PFN_vk##name)instance_proc( instance, "vk" #name );
    FG_INSTANCE_FUNCS(F)
#undef F
    if (validated)
    {
        debug.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT;
        debug.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT;
        debug.pfnUserCallback = complain;
        create_messenger = (PFN_vkCreateDebugUtilsMessengerEXT)instance_proc( instance, "vkCreateDebugUtilsMessengerEXT" );
        CHECK( create_messenger( instance, &debug, NULL, &messenger ) );
    }
    count = 1;
    if (test.EnumeratePhysicalDevices( instance, &count, &physical ) < 0 || !count) return 0;
    real.GetPhysicalDeviceMemoryProperties( physical, &memory );
    real.GetPhysicalDeviceProperties( physical, &properties );
    test.GetPhysicalDeviceFeatures( physical, &has );
    features.shaderStorageImageWriteWithoutFormat = has.shaderStorageImageWriteWithoutFormat;
    queues.queueFamilyIndex = family = 0;
    queues.queueCount = 1;
    queues.pQueuePriorities = &priority;
    device_info.queueCreateInfoCount = 1;
    device_info.pQueueCreateInfos = &queues;
    device_info.enabledExtensionCount = 1;
    device_info.ppEnabledExtensionNames = device_extensions;
    device_info.pEnabledFeatures = &features;
    CHECK( test.CreateDevice( physical, &device_info, NULL, &device ) );
#define F(name) test.name = (PFN_vk##name)test.GetDeviceProcAddr( device, "vk" #name );
    TEST_DEVICE_FUNCS(F)
#undef F
#define F(name) real.name = (PFN_vk##name)test.GetDeviceProcAddr( device, "vk" #name );
    FG_DEVICE_FUNCS(F)
#undef F
    test.GetDeviceQueue( device, family, 0, &queue );
    pthread_mutexattr_init( &attr );
    pthread_mutexattr_settype( &attr, PTHREAD_MUTEX_RECURSIVE );
    pthread_mutex_init( &queue_lock, &attr );
    printf( "frame generation on %s%s\n", properties.deviceName, validated ? ", with Khronos' validation" : "" );
    return 1;
}

int main( int argc, char **argv )
{
    static const struct { const char *name; void (*test)( void ); } tests[] =
    {
        { "calls", test_calls }, { "locked", test_locked }, { "turns", test_locked_turns }, { "swaps", test_locked_swaps },
        { "adaptive", test_adaptive },
        { "tics", test_tics }, { "driver", test_driver }, { "fast", test_fast }, { "deep", test_deep }, { "queue", test_queue }, { "off", test_off }, { "cut", test_cut }, { "start", test_start }, { "hud", test_hud },
        { "late", test_late }, { "load", test_load }, { "fsr", test_scaled_fsr },
        { "blur", test_blur }, { "blurfsr", test_blur_fsr },
#ifdef HAVE_BLIT
        { "plain", test_scaled_plain }, { "blurplain", test_blur_plain },
#endif
        { "camera", test_camera }, { "depth", test_depth }, { "depthzink", test_depth_zink }, { "depthgl", test_depth_gl },
        { "end", test_end },
    };
    PFN_vkDestroyDebugUtilsMessengerEXT destroy_messenger;
    unsigned int i;
    int k, chosen = 0;

    setvbuf( stdout, NULL, _IOLBF, 0 );
    for (k = 1; k < argc; k++)
        if (!strcmp( argv[k], "-v" )) verbose++;
        else chosen = 1;
    if (!vulkan_open())
    {
        printf( "no Vulkan here\n" );
        return 1;
    }
    scenes_make();
    for (i = 0; i < sizeof(tests) / sizeof(tests[0]); i++)
    {
        int had = failures + complaints, wanted = !chosen;

        for (k = 1; k < argc; k++) wanted |= !strcmp( argv[k], tests[i].name );
        if (!wanted) continue;
        testing = tests[i].name;
        if (verbose) printf( "%s\n", testing );
        tests[i].test();
        expect( !marks_wrong && !wine_nx_framegen_own_work(), "of what the GPU was handed %u are marked as the other's work",
                marks_wrong );
        if (verbose) printf( "    %u of frame generation's own, %u on the program's queue\n", marks_right[1], marks_right[0] );
        marks_wrong = marks_right[0] = marks_right[1] = 0;
        printf( "%-10s %s\n", testing, failures + complaints == had ? "ok" : "FAILED" );
    }
    test.DestroyDevice( device, NULL );
    if (messenger)
    {
        destroy_messenger = (PFN_vkDestroyDebugUtilsMessengerEXT)instance_proc( instance, "vkDestroyDebugUtilsMessengerEXT" );
        destroy_messenger( instance, messenger, NULL );
    }
    test.DestroyInstance( instance, NULL );
    if (failures || complaints) printf( "%d wrong, %d complaints\n", failures, complaints );
    return failures || complaints;
}
