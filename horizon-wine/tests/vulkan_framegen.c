/* Host test: win32u's Vulkan (dlls/win32u/vulkan.c) with frame generation
 * (source/framegen.c) behind it, both as they are and win32u's with the
 * console's switches. Below them is Mesa's lavapipe made to look like the
 * console's driver: a device whose family has a queue more than it says, and
 * a screen in memory with swapchains of three images, one of them acquired at
 * a time. It holds win32u to Vulkan's rules, a queue used by one thread at a
 * time among them, with Khronos' validation for the rest where that is
 * installed. Above them is a program that calls what winevulkan's thunks do,
 * in DXVK's order; and an OpenGL one, Mesa's two drivers as mesa-switch has
 * them (winnx_gl_present.h): what Zink does with a swapchain, and what nvc0
 * does with a surface's buffers.
 *
 *   vulkan_framegen [-v] [test...]    -v: what is logged, and what is right
 *
 * Frame generation is stopped once, for good, so a test of the end is run by a
 * process of its own.
 *
 * How the frames made look and when they are shown is tests/framegen.c's. */
#include "../../dlls/win32u/vulkan.c"
#include "../../dlls/win32u/winnx_fps.h"

#include <dlfcn.h>
#include <math.h>
#include <sys/wait.h>
#include <unistd.h>

#define SCREEN_WIDTH  640u
#define SCREEN_HEIGHT 360u
#define WIDTH         384u      /* the program's, three fifths of that */
#define HEIGHT        216u
#define PERIOD        50.0      /* ms between the screen's refreshes; lavapipe has a picture to make in it */
#define SHOTS         160u
#define TURNS         6u        /* the program's frames on their way */

extern double wine_nx_framegen_now( void );

static int verbose, failures, complaints;
static const char *testing = "";

static void __attribute__((format(printf, 2, 3))) expect( int good, const char *format, ... )
{
    char text[400];
    va_list args;

    if (good && !verbose) return;
    va_start( args, format );
    vsnprintf( text, sizeof(text), format, args );
    va_end( args );
    printf( "%s%s: %s\n", good ? "  ok    " : "  WRONG ", testing, text );
    fflush( stdout );
    if (!good) __atomic_add_fetch( &failures, 1, __ATOMIC_RELAXED );
}

#define CHECK(x) do { VkResult r_ = (x); if (r_) { fprintf( stderr, "%s:%d: %s: %d\n", __FILE__, __LINE__, #x, r_ ); exit( 1 ); } } while (0)

static void sleep_ms( double ms )
{
    struct timespec time;

    if (ms <= 0.0) return;
    time.tv_sec = (time_t)(ms / 1000.0);
    time.tv_nsec = (long)((ms - time.tv_sec * 1000.0) * 1000000.0);
    while (nanosleep( &time, &time ) && errno == EINTR) {}
}

/* ------------------------------------------------------------------------- */
/* The rest of the runtime */

static pthread_mutex_t traced_lock = PTHREAD_MUTEX_INITIALIZER;
static char traced[8192];       /* what was logged since the program began, its last part */

void wine_nx_runtime_trace( const char *line )
{
    size_t used, length = strlen( line );

    if (verbose) printf( "        %s\n", line );
    pthread_mutex_lock( &traced_lock );
    if ((used = strlen( traced )) + length + 2 > sizeof(traced)) used = 0;
    snprintf( traced + used, sizeof(traced) - used, "%s\n", line );
    pthread_mutex_unlock( &traced_lock );
}

static int logged( const char *text )
{
    int ret;

    pthread_mutex_lock( &traced_lock );
    ret = strstr( traced, text ) != NULL;
    pthread_mutex_unlock( &traced_lock );
    return ret;
}

/* Wine's messages, which the console has none of; what they are made of still
 * goes into the runtime's lines. */
int __cdecl __wine_dbg_output( const char *text ) { return 0; }
int __cdecl __wine_dbg_header( enum __wine_debug_class cls, struct __wine_debug_channel *channel, const char *function )
{ return -1; }
const char * __cdecl __wine_dbg_strdup( const char *text )
{
    static __thread char texts[8][200];
    static __thread unsigned int next;

    return strcpy( texts[next++ % 8], text );
}

static VkExtent2D surface_extent = { SCREEN_WIDTH, SCREEN_HEIGHT };        /* the console's window, as Vulkan has it */
static struct client_surface client_surfaces[2];
static UINT window_width = SCREEN_WIDTH, window_height = SCREEN_HEIGHT;     /* the program's, as Windows has it */
static unsigned int window_presents;        /* pictures the runtime was told of, for its loading screen */

const struct user_driver_funcs *user_driver;
ULONG_PTR zero_bits;

ULONG_PTR WINAPI NtUserCallHwnd( HWND hwnd, DWORD code )
{
    if (code == NtUserCallHwnd_GetDpiForWindow) return 96;
    return TRUE;
}

ULONG_PTR WINAPI NtUserCallHwndParam( HWND hwnd, DWORD_PTR param, DWORD code )
{
    struct get_window_rects_params *params = (void *)param;

    switch (code)
    {
    case NtUserCallHwndParam_GetWinMonitorDpi: return 96;
    case NtUserCallHwndParam_GetClientRect:
        SetRect( params->rect, 0, 0, window_width, window_height );
        return TRUE;
    }
    return FALSE;
}

HWND WINAPI NtUserGetForegroundWindow(void) { return ULongToHandle( 1 ); }
struct client_surface *get_unused_client_surface( HWND hwnd, int format, BOOL raw )
{
    client_surfaces[HandleToULong( hwnd ) - 1].hwnd = hwnd;
    return &client_surfaces[HandleToULong( hwnd ) - 1];
}
void use_window_client_surface( struct client_surface *surface, BOOL use ) {}
void client_surface_release( struct client_surface *surface ) {}
void client_surface_present( struct client_surface *surface ) {}
void client_surface_update( struct client_surface *surface ) {}
BOOL set_window_pixel_format( HWND hwnd, int format, BOOL internal ) { return TRUE; }
DWORD get_window_long( HWND hwnd, INT offset ) { return 0; }
BOOL is_iconic( HWND hwnd ) { return FALSE; }
void horizon_get_address_space_limits( void **start, void **limit ) { *start = NULL; *limit = NULL; }
NTSTATUS d3dkmt_destroy_sync( D3DKMT_HANDLE local ) { return 0; }
void wine_nx_gl_release_window(void) {}
void wine_nx_window_picture_presented(void) { __atomic_add_fetch( &window_presents, 1, __ATOMIC_RELAXED ); }

/* The keyboard: a white panel, or a see-through one. panel counts how often
 * its picture changed, 0 without one. */
static _Atomic int panel, panel_clear;

int wine_nx_osk_visible(void) { return panel; }
int wine_nx_osk_map_visible(void) { return 0; }
int wine_nx_osk_translucent(void) { return panel_clear; }
int wine_nx_osk_opaque(void) { return 0; }
int wine_nx_osk_frame( int width, int height, struct wine_nx_osk_frame *frame )
{
    const int generation = panel, clear = panel_clear;

    if (!generation) return 0;
    frame->x = clear ? 0 : 64;
    frame->y = clear ? 0 : height - 160;
    frame->width = clear ? width : 200;
    frame->height = clear ? height : 100;
    frame->generation = generation;
    return 1;
}
unsigned int wine_nx_osk_copy( int width, int height, void *pixels, int stride, int rgba )
{
    const int generation = panel, clear = panel_clear, columns = clear ? width : 200, rows = clear ? height : 100;
    int x, y;

    if (!generation) return 0;
    for (y = 0; y < rows; y++)
        for (x = 0; x < columns; x++)
            ((uint32_t *)((char *)pixels + y * stride))[x] =
                !clear || (x >= 64 && x < 264 && y >= 200 && y < 300) ? 0xffffffff : 0;
    return generation;
}

/* The hotbar, white in its upper part and nothing in its lower one, and the
 * cursor, white too, which can be there together. */
static _Atomic int bar, cursor;

int wine_nx_hotbar_visible(void) { return bar; }
int wine_nx_hotbar_frame( int width, int height, struct wine_nx_osk_frame *frame )
{
    if (!bar || panel) return 0;
    *frame = (struct wine_nx_osk_frame){ 64, 200, 200, 100, bar };
    return 1;
}
unsigned int wine_nx_hotbar_copy( int width, int height, void *pixels, int stride, int rgba )
{
    int x, y;

    if (!bar || panel) return 0;
    for (y = 0; y < 100; y++)
        for (x = 0; x < 200; x++) ((uint32_t *)((char *)pixels + y * stride))[x] = y < 60 ? 0xffffffff : 0;
    return bar;
}
int wine_nx_cursor_state( int *x, int *y, int *visible )
{
    *x = 700;
    *y = 400;
    *visible = cursor;
    return cursor;
}
void wine_nx_cursor_bitmap( uint32_t *pixels )
{
    for (int i = 0; i < 12 * 19; i++) pixels[i] = 0xffffffff;
}

/* The magnifier, over the middle of the screen. */
static _Atomic int finger;
static int loupes;

int wine_nx_loupe_state( int *x, int *y, int *width, int *height, int *zoom )
{
    *x = 320;
    *y = 180;
    *width = SCREEN_WIDTH;
    *height = SCREEN_HEIGHT;
    *zoom = 2;
    return finger;
}
void wine_nx_loupe_drawable_add( int delta ) { loupes += delta; }

/* The DXVK HUD setting. */
int wine_nx_fps_counter;

/* "Ambient occlusion" and what to show of it. */
int wine_nx_ambient_occlusion, wine_nx_ambient_occlusion_view, wine_nx_bloom;
int wine_nx_bump_mapping, wine_nx_clarity, wine_nx_trails, wine_nx_sharpness_by_depth;

/* "Picture of another mode" and "Render resolution". */
int wine_nx_picture_mode, wine_nx_render_width, wine_nx_render_height;

/* What win32u's mapping of the pointer was told of the screen (sysparams.c). */
static struct { enum nx_vulkan_picture picture; UINT width, height; } told;

void nx_vulkan_shows( enum nx_vulkan_picture picture, UINT width, UINT height )
{
    told.picture = picture;
    told.width = width;
    told.height = height;
}

/* LSFG-VK, which is not built here (it needs a file of the user's own): what
 * is given to it when it is on. */
struct wine_nx_lsfg { unsigned int presents, taken; };
static struct wine_nx_lsfg lsfg;
static int lsfg_on, lsfg_swapchains;
static int lsfg_takes;          /* it shows the frames itself */
static VkResult drv_vkQueuePresentKHR( VkQueue handle, const VkPresentInfoKHR *info );

int wine_nx_lsfg_wanted(void) { return lsfg_on; }
void wine_nx_lsfg_device_features( VkInstance instance, VkPhysicalDevice physical, VkPhysicalDeviceFeatures *features ) {}
int wine_nx_lsfg_prepare_swapchain( VkInstance instance, VkPhysicalDevice physical, VkSwapchainCreateInfoKHR *info )
{
    return lsfg_on;
}
struct wine_nx_lsfg *wine_nx_lsfg_create( VkInstance instance, VkPhysicalDevice physical, VkDevice device,
                                          VkSwapchainKHR swapchain, const VkSwapchainCreateInfoKHR *info )
{
    lsfg_swapchains++;
    return &lsfg;
}
void wine_nx_lsfg_destroy( struct wine_nx_lsfg *state )
{
    if (state) lsfg_swapchains--;
}
int wine_nx_lsfg_present( struct wine_nx_lsfg *state, VkQueue queue, unsigned int family, int generate,
                          const VkPresentInfoKHR *info, wine_nx_lsfg_overlay overlay, void *context, VkResult *result )
{
    VkPresentInfoKHR shown = *info;
    VkSemaphore wait;

    if (state) state->presents++;
    if (!state || !lsfg_takes) return 0;
    /* a picture of its own would come first, drawn over the same way */
    state->taken++;
    wait = overlay( context, info->pImageIndices[0], info->pWaitSemaphores[0] );
    shown.waitSemaphoreCount = 1;
    shown.pWaitSemaphores = &wait;
    *result = drv_vkQueuePresentKHR( queue, &shown );
    return 1;
}

/* ------------------------------------------------------------------------- */
/* The console's driver, from lavapipe */

#define HOST_INSTANCE_FUNCS(F) F(vkCreateDevice) F(vkDestroyInstance) F(vkGetDeviceProcAddr) \
    F(vkGetPhysicalDeviceMemoryProperties) F(vkCreateDebugUtilsMessengerEXT) F(vkDestroyDebugUtilsMessengerEXT)
#define HOST_DEVICE_FUNCS(F) F(vkAllocateCommandBuffers) F(vkAllocateMemory) F(vkBeginCommandBuffer) F(vkBindBufferMemory) \
    F(vkBindImageMemory) F(vkCmdCopyImageToBuffer) F(vkCmdPipelineBarrier) F(vkCreateBuffer) F(vkCreateCommandPool) \
    F(vkCreateFence) F(vkCreateImage) F(vkDestroyBuffer) F(vkDestroyCommandPool) F(vkDestroyDevice) F(vkDestroyFence) \
    F(vkDestroyImage) F(vkDeviceWaitIdle) F(vkEndCommandBuffer) F(vkFreeMemory) F(vkGetBufferMemoryRequirements) \
    F(vkGetDeviceQueue) F(vkGetFenceStatus) F(vkGetImageMemoryRequirements) F(vkMapMemory) F(vkQueueSubmit) \
    F(vkQueueSubmit2) F(vkQueueWaitIdle) F(vkResetFences) F(vkWaitForFences) MAKING_FUNCS(F)
/* What a scaled swapchain is made with besides, and driver.fail_making fails. */
#define MAKING_FUNCS(F) F(vkAllocateDescriptorSets) F(vkCreateComputePipelines) F(vkCreateDescriptorPool) \
    F(vkCreateDescriptorSetLayout) F(vkCreateImageView) F(vkCreatePipelineLayout) F(vkCreateSampler) F(vkCreateSemaphore) \
    F(vkCreateShaderModule)

static struct
{
    PFN_vkGetInstanceProcAddr vkGetInstanceProcAddr;
#define F(name) PFN_##name name;
    HOST_INSTANCE_FUNCS(F) HOST_DEVICE_FUNCS(F)
#undef F
} host;

struct driver_queue { unsigned int index; int users; };     /* what a VkQueue of the driver's is */

enum { IMAGE_FREE, IMAGE_ACQUIRED, IMAGE_QUEUED, IMAGE_SHOWN };

struct window
{
    struct host_swapchain *owner;       /* the one that has the console's window */
};

struct host_swapchain
{
    struct window *window;
    VkExtent2D extent;
    VkPresentModeKHR mode;
    VkFormat format;
    struct { VkImage image; VkBuffer buffer; VkDeviceMemory memory, buffer_memory; void *mapped; VkCommandBuffer cmd;
             VkFence fence; int state, used; } images[3];
    int queue[3], queued, shown, acquired;
    VkCommandPool pool;
};

struct shot { unsigned char *pixels; int fresh; };

static struct
{
    VkInstance instance;
    VkPhysicalDevice physical;
    VkDevice device;
    VkQueue queue;                      /* lavapipe has one */
    VkPhysicalDeviceMemoryProperties memory;
    VkDebugUtilsMessengerEXT messenger;
    struct driver_queue queues[4];
    unsigned int queue_count;           /* as the device was asked for */
    VkFence given[8];                   /* AcquireNextImageKHR was given, and not reset since; under screen.lock */
    int validated;
    /* what goes wrong */
    int no_more_queues, no_clock;
    int fail_images;                    /* images until one cannot be made; 0 never */
    int fail_making;                    /* the same for all there is to make; not with fail_images */
    int fail_submits;                   /* the same for submits */
    int leaving;                        /* the device is to go with what is on it */
    VkResult fail_create;               /* what the next swapchain answers */
    /* what was done */
    unsigned int swapchains, made, presents, released, refused_creates;
} driver;

static pthread_mutex_t real_lock;       /* lavapipe's queue */

static struct
{
    struct window windows[2];           /* the first is on the screen */
    pthread_mutex_t lock;
    pthread_cond_t changed;
    pthread_t thread;
    int stop, recording;
    double vsync;
    struct shot shots[SHOTS];
    unsigned int shot_count, refreshes;
} screen;

static struct driver_queue *queue_enter( VkQueue handle, const char *what )
{
    struct driver_queue *queue = (struct driver_queue *)handle;

    if (queue < driver.queues || queue >= driver.queues + driver.queue_count)
    {
        expect( 0, "%s on a queue the device has not", what );
        exit( 1 );
    }
    if (__atomic_fetch_add( &queue->users, 1, __ATOMIC_ACQ_REL )) expect( 0, "%s while another thread is on queue %u", what, queue->index );
    pthread_mutex_lock( &real_lock );
    return queue;
}

static void queue_leave( struct driver_queue *queue )
{
    pthread_mutex_unlock( &real_lock );
    __atomic_fetch_sub( &queue->users, 1, __ATOMIC_ACQ_REL );
}

static VkResult drv_vkQueueSubmit( VkQueue handle, uint32_t count, const VkSubmitInfo *infos, VkFence fence )
{
    struct driver_queue *queue = queue_enter( handle, "a submit" );
    const int fails = __atomic_load_n( &driver.fail_submits, __ATOMIC_RELAXED ) &&
                      !__atomic_sub_fetch( &driver.fail_submits, 1, __ATOMIC_RELAXED );
    VkResult res = fails ? VK_ERROR_OUT_OF_DEVICE_MEMORY : host.vkQueueSubmit( driver.queue, count, infos, fence );

    queue_leave( queue );
    return res;
}

static VkResult drv_vkQueueSubmit2( VkQueue handle, uint32_t count, const VkSubmitInfo2 *infos, VkFence fence )
{
    struct driver_queue *queue = queue_enter( handle, "a submit" );
    VkResult res = host.vkQueueSubmit2( driver.queue, count, infos, fence );

    queue_leave( queue );
    return res;
}

static VkResult drv_vkQueueWaitIdle( VkQueue handle )
{
    struct driver_queue *queue = queue_enter( handle, "a wait for the queue" );
    VkResult res = host.vkQueueWaitIdle( driver.queue );

    queue_leave( queue );
    return res;
}

/* Mesa's goes through every queue there is. */
static VkResult drv_vkDeviceWaitIdle( VkDevice device )
{
    VkResult res;
    unsigned int i;

    for (i = 0; i < driver.queue_count; i++)
        if (__atomic_fetch_add( &driver.queues[i].users, 1, __ATOMIC_ACQ_REL ))
            expect( 0, "a wait for the device while another thread is on queue %u", i );
    pthread_mutex_lock( &real_lock );
    res = host.vkDeviceWaitIdle( device );
    pthread_mutex_unlock( &real_lock );
    for (i = 0; i < driver.queue_count; i++) __atomic_fetch_sub( &driver.queues[i].users, 1, __ATOMIC_ACQ_REL );
    return res;
}

static void drv_vkGetDeviceQueue( VkDevice device, uint32_t family, uint32_t index, VkQueue *ret )
{
    *ret = !family && index < driver.queue_count ? (VkQueue)&driver.queues[index] : VK_NULL_HANDLE;
}

static void drv_vkGetDeviceQueue2( VkDevice device, const VkDeviceQueueInfo2 *info, VkQueue *ret )
{
    drv_vkGetDeviceQueue( device, info->queueFamilyIndex, info->queueIndex, ret );
}

static VkDeviceMemory memory_for( VkMemoryRequirements need, VkMemoryPropertyFlags wanted )
{
    VkMemoryAllocateInfo info = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
    VkDeviceMemory ret;
    uint32_t i;

    for (i = 0; i < driver.memory.memoryTypeCount; i++)
        if ((need.memoryTypeBits & (1u << i)) && (driver.memory.memoryTypes[i].propertyFlags & wanted) == wanted) break;
    info.allocationSize = need.size;
    info.memoryTypeIndex = i;
    CHECK( host.vkAllocateMemory( driver.device, &info, NULL, &ret ) );
    return ret;
}

static void *staging_make( VkDeviceSize size, VkBuffer *buffer, VkDeviceMemory *memory )
{
    VkBufferCreateInfo info = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
    VkMemoryRequirements need;
    void *mapped;

    info.size = size;
    info.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    CHECK( host.vkCreateBuffer( driver.device, &info, NULL, buffer ) );
    host.vkGetBufferMemoryRequirements( driver.device, *buffer, &need );
    *memory = memory_for( need, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT );
    CHECK( host.vkBindBufferMemory( driver.device, *buffer, *memory, 0 ) );
    CHECK( host.vkMapMemory( driver.device, *memory, 0, VK_WHOLE_SIZE, 0, &mapped ) );
    return mapped;
}

static VkCommandPool pool_make( void )
{
    VkCommandPoolCreateInfo info = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
    VkCommandPool ret;

    info.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    CHECK( host.vkCreateCommandPool( driver.device, &info, NULL, &ret ) );
    return ret;
}

static VkCommandBuffer cmd_make( VkCommandPool pool )
{
    VkCommandBufferAllocateInfo info = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
    VkCommandBuffer ret;

    info.commandPool = pool;
    info.commandBufferCount = 1;
    CHECK( host.vkAllocateCommandBuffers( driver.device, &info, &ret ) );
    return ret;
}

static void cmd_begin( VkCommandBuffer cmd )
{
    VkCommandBufferBeginInfo info = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };

    CHECK( host.vkBeginCommandBuffer( cmd, &info ) );
}

static void layout_change( VkCommandBuffer cmd, VkImage image, VkImageLayout from, VkAccessFlags from_access,
                           VkImageLayout to, VkAccessFlags to_access )
{
    VkImageMemoryBarrier barrier = { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };

    barrier.srcAccessMask = from_access;
    barrier.dstAccessMask = to_access;
    barrier.oldLayout = from;
    barrier.newLayout = to;
    barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = image;
    barrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    barrier.subresourceRange.levelCount = barrier.subresourceRange.layerCount = 1;
    host.vkCmdPipelineBarrier( cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1,
                               &barrier );
}

static VkBufferImageCopy whole_copy( VkExtent2D extent )
{
    VkBufferImageCopy copy = { 0 };

    copy.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    copy.imageSubresource.layerCount = 1;
    copy.imageExtent.width = extent.width;
    copy.imageExtent.height = extent.height;
    copy.imageExtent.depth = 1;
    return copy;
}

static int making_fails( void )
{
    return driver.fail_making && !--driver.fail_making;
}

#define MAKING(name, params, args) \
static VkResult drv_##name params { return making_fails() ? VK_ERROR_OUT_OF_DEVICE_MEMORY : host.name args; }
#define MAKING_ONE(name, type) \
MAKING( vkCreate##name, ( VkDevice device, const Vk##name##CreateInfo *info, const VkAllocationCallbacks *allocator, type *ret ), \
        ( device, info, allocator, ret ) )
MAKING_ONE( DescriptorPool, VkDescriptorPool )
MAKING_ONE( DescriptorSetLayout, VkDescriptorSetLayout )
MAKING_ONE( ImageView, VkImageView )
MAKING_ONE( PipelineLayout, VkPipelineLayout )
MAKING_ONE( Sampler, VkSampler )
MAKING_ONE( Semaphore, VkSemaphore )
MAKING_ONE( ShaderModule, VkShaderModule )
MAKING( vkAllocateDescriptorSets, ( VkDevice device, const VkDescriptorSetAllocateInfo *info, VkDescriptorSet *ret ),
        ( device, info, ret ) )
MAKING( vkAllocateMemory, ( VkDevice device, const VkMemoryAllocateInfo *info, const VkAllocationCallbacks *allocator,
                            VkDeviceMemory *ret ), ( device, info, allocator, ret ) )
MAKING( vkBindImageMemory, ( VkDevice device, VkImage image, VkDeviceMemory memory, VkDeviceSize offset ),
        ( device, image, memory, offset ) )
MAKING( vkCreateComputePipelines, ( VkDevice device, VkPipelineCache cache, uint32_t count,
                                    const VkComputePipelineCreateInfo *infos, const VkAllocationCallbacks *allocator,
                                    VkPipeline *ret ), ( device, cache, count, infos, allocator, ret ) )

/* An image of a program's or of frame generation's, or the one that fails. */
static VkResult drv_vkCreateImage( VkDevice device, const VkImageCreateInfo *info, const VkAllocationCallbacks *allocator,
                                   VkImage *ret )
{
    VkImageCreateInfo mine = *info;

    if ((driver.fail_images && !--driver.fail_images) || making_fails()) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    /* nvc0's, which this is to draw in as well */
    if (mine.usage == VK_IMAGE_USAGE_SAMPLED_BIT) mine.usage |= VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    return host.vkCreateImage( device, &mine, allocator, ret );
}

static VkResult drv_vkGetPhysicalDeviceSurfaceCapabilitiesKHR( VkPhysicalDevice physical, VkSurfaceKHR surface,
                                                               VkSurfaceCapabilitiesKHR *caps )
{
    memset( caps, 0, sizeof(*caps) );
    caps->minImageCount = caps->maxImageCount = 3;
    caps->currentExtent = surface_extent;
    caps->minImageExtent.width = caps->minImageExtent.height = 1;
    caps->maxImageExtent.width = caps->maxImageExtent.height = 4096;
    caps->maxImageArrayLayers = 1;
    caps->supportedTransforms = caps->currentTransform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
    caps->supportedCompositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    caps->supportedUsageFlags = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                                VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    return VK_SUCCESS;
}

static VkResult drv_vkGetPhysicalDeviceSurfacePresentModesKHR( VkPhysicalDevice physical, VkSurfaceKHR surface,
                                                               uint32_t *count, VkPresentModeKHR *modes )
{
    if (modes && *count > 1) modes[0] = VK_PRESENT_MODE_FIFO_KHR, modes[1] = VK_PRESENT_MODE_IMMEDIATE_KHR;
    *count = 2;
    return VK_SUCCESS;
}

static void drv_vkDestroySurfaceKHR( VkInstance instance, VkSurfaceKHR surface, const VkAllocationCallbacks *allocator )
{
    if (((struct window *)(uintptr_t)surface)->owner) expect( 0, "a surface destroyed with its swapchain there" );
}

static VkResult drv_vkCreateSwapchainKHR( VkDevice device, const VkSwapchainCreateInfoKHR *info,
                                          const VkAllocationCallbacks *allocator, VkSwapchainKHR *ret )
{
    struct window *window = (struct window *)(uintptr_t)info->surface;
    struct host_swapchain *swapchain, *old = (struct host_swapchain *)(uintptr_t)info->oldSwapchain;
    VkImageCreateInfo image_info = { .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
    VkFenceCreateInfo fence_info = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    VkMemoryRequirements need;
    unsigned int i;

    expect( info->minImageCount <= 3 && info->imageExtent.width <= SCREEN_WIDTH && info->imageExtent.height <= SCREEN_HEIGHT &&
            (info->imageFormat == VK_FORMAT_B8G8R8A8_UNORM || info->imageFormat == VK_FORMAT_R8G8B8A8_UNORM ||
             info->imageFormat == VK_FORMAT_B8G8R8A8_SRGB) &&
            info->imageArrayLayers == 1 && info->imageSharingMode == VK_SHARING_MODE_EXCLUSIVE &&
            info->compositeAlpha == VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR,
            "a swapchain of %u images, %ux%u, format %d, usage %#x, flags %#x, mode %d", info->minImageCount,
            info->imageExtent.width, info->imageExtent.height, info->imageFormat, info->imageUsage, info->flags,
            info->presentMode );
    pthread_mutex_lock( &screen.lock );
    /* Whatever becomes of the new one, the old one's time is over. */
    if (old && old->window->owner == old) old->window->owner = NULL;
    if (window->owner)
    {
        driver.refused_creates++;
        pthread_mutex_unlock( &screen.lock );
        return VK_ERROR_NATIVE_WINDOW_IN_USE_KHR;
    }
    if (driver.fail_create)
    {
        VkResult res = driver.fail_create;

        driver.fail_create = 0;
        pthread_mutex_unlock( &screen.lock );
        return res;
    }
    swapchain = calloc( 1, sizeof(*swapchain) );
    window->owner = swapchain;
    pthread_mutex_unlock( &screen.lock );
    swapchain->window = window;
    swapchain->extent = info->imageExtent;
    swapchain->mode = info->presentMode;
    swapchain->format = info->imageFormat;
    swapchain->shown = swapchain->acquired = -1;
    swapchain->pool = pool_make();
    if (info->flags & VK_SWAPCHAIN_CREATE_MUTABLE_FORMAT_BIT_KHR)
        image_info.flags = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT | VK_IMAGE_CREATE_EXTENDED_USAGE_BIT;
    image_info.imageType = VK_IMAGE_TYPE_2D;
    image_info.format = info->imageFormat;
    image_info.extent.width = info->imageExtent.width;
    image_info.extent.height = info->imageExtent.height;
    image_info.extent.depth = image_info.mipLevels = image_info.arrayLayers = 1;
    image_info.samples = VK_SAMPLE_COUNT_1_BIT;
    image_info.usage = info->imageUsage | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;     /* to see what is shown */
    for (i = 0; i < 3; i++)
    {
        CHECK( host.vkCreateImage( device, &image_info, NULL, &swapchain->images[i].image ) );
        host.vkGetImageMemoryRequirements( device, swapchain->images[i].image, &need );
        swapchain->images[i].memory = memory_for( need, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT );
        CHECK( host.vkBindImageMemory( device, swapchain->images[i].image, swapchain->images[i].memory, 0 ) );
        swapchain->images[i].mapped = staging_make( 4 * info->imageExtent.width * info->imageExtent.height,
                                                    &swapchain->images[i].buffer, &swapchain->images[i].buffer_memory );
        swapchain->images[i].cmd = cmd_make( swapchain->pool );
        CHECK( host.vkCreateFence( device, &fence_info, NULL, &swapchain->images[i].fence ) );
    }
    driver.made++;
    driver.swapchains++;
    *ret = (VkSwapchainKHR)(uintptr_t)swapchain;
    return VK_SUCCESS;
}

static void drv_vkDestroySwapchainKHR( VkDevice device, VkSwapchainKHR handle, const VkAllocationCallbacks *allocator )
{
    struct host_swapchain *swapchain = (struct host_swapchain *)(uintptr_t)handle;
    unsigned int i;

    if (!swapchain) return;
    pthread_mutex_lock( &screen.lock );
    if (swapchain->window->owner == swapchain) swapchain->window->owner = NULL;
    pthread_mutex_unlock( &screen.lock );
    for (i = 0; i < 3; i++)
    {
        /* the presentation engine's own use of it; the program's is for validation to find */
        if (swapchain->images[i].used)
            CHECK( host.vkWaitForFences( device, 1, &swapchain->images[i].fence, VK_TRUE, UINT64_MAX ) );
        host.vkDestroyImage( device, swapchain->images[i].image, NULL );
        host.vkFreeMemory( device, swapchain->images[i].memory, NULL );
        host.vkDestroyBuffer( device, swapchain->images[i].buffer, NULL );
        host.vkFreeMemory( device, swapchain->images[i].buffer_memory, NULL );
        host.vkDestroyFence( device, swapchain->images[i].fence, NULL );
    }
    host.vkDestroyCommandPool( device, swapchain->pool, NULL );
    free( swapchain );
    driver.swapchains--;
}

static VkResult drv_vkGetSwapchainImagesKHR( VkDevice device, VkSwapchainKHR handle, uint32_t *count, VkImage *images )
{
    struct host_swapchain *swapchain = (struct host_swapchain *)(uintptr_t)handle;
    unsigned int i;

    for (i = 0; images && i < 3 && i < *count; i++) images[i] = swapchain->images[i].image;
    if (images && *count < 3) return VK_INCOMPLETE;
    *count = 3;
    return VK_SUCCESS;
}

/* An image is never given back before the screen is done with it, so its fence
 * is signalled as it is given one; lavapipe's only queue would get to that when
 * it is done with all there is. */
static VkResult drv_vkGetFenceStatus( VkDevice device, VkFence fence )
{
    unsigned int i;

    pthread_mutex_lock( &screen.lock );
    for (i = 0; i < ARRAY_SIZE(driver.given) && driver.given[i] != fence; i++) {}
    pthread_mutex_unlock( &screen.lock );
    return i < ARRAY_SIZE(driver.given) ? VK_SUCCESS : host.vkGetFenceStatus( device, fence );
}

static VkResult drv_vkResetFences( VkDevice device, uint32_t count, const VkFence *fences )
{
    unsigned int i, k;

    pthread_mutex_lock( &screen.lock );
    for (i = 0; i < count; i++)
        for (k = 0; k < ARRAY_SIZE(driver.given); k++)
            if (driver.given[k] == fences[i]) driver.given[k] = VK_NULL_HANDLE;
    pthread_mutex_unlock( &screen.lock );
    return host.vkResetFences( device, count, fences );
}

static VkResult drv_vkAcquireNextImageKHR( VkDevice device, VkSwapchainKHR handle, uint64_t timeout, VkSemaphore semaphore,
                                           VkFence fence, uint32_t *image )
{
    struct host_swapchain *swapchain = (struct host_swapchain *)(uintptr_t)handle;
    VkSubmitInfo info = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO };
    double until = wine_nx_framegen_now() + timeout / 1000000.0;
    struct timespec time;
    VkResult res;
    int i;

    pthread_mutex_lock( &screen.lock );
    for (;;)
    {
        if (swapchain->window->owner != swapchain)
        {
            pthread_mutex_unlock( &screen.lock );
            return VK_ERROR_OUT_OF_DATE_KHR;
        }
        if (swapchain->acquired >= 0) expect( 0, "a second image acquired: the console's window gives one at a time" );
        for (i = 0; i < 3 && swapchain->images[i].state != IMAGE_FREE; i++) {}
        if (i < 3) break;
        if (wine_nx_framegen_now() >= until)
        {
            pthread_mutex_unlock( &screen.lock );
            return timeout ? VK_TIMEOUT : VK_NOT_READY;
        }
        clock_gettime( CLOCK_REALTIME, &time );
        if ((time.tv_nsec += 2000000) >= 1000000000) time.tv_nsec -= 1000000000, time.tv_sec++;
        pthread_cond_timedwait( &screen.changed, &screen.lock, &time );
    }
    swapchain->images[i].state = IMAGE_ACQUIRED;
    swapchain->acquired = i;
    if (fence)
    {
        unsigned int k;

        for (k = 0; k < ARRAY_SIZE(driver.given) && driver.given[k]; k++) {}
        if (k < ARRAY_SIZE(driver.given)) driver.given[k] = fence;
        else expect( 0, "eight fences given for images and not reset" );
    }
    pthread_mutex_unlock( &screen.lock );
    if (swapchain->images[i].used)
    {
        CHECK( host.vkWaitForFences( device, 1, &swapchain->images[i].fence, VK_TRUE, UINT64_MAX ) );
        CHECK( host.vkResetFences( device, 1, &swapchain->images[i].fence ) );
        swapchain->images[i].used = 0;
    }
    info.signalSemaphoreCount = semaphore != VK_NULL_HANDLE;
    info.pSignalSemaphores = &semaphore;
    pthread_mutex_lock( &real_lock );
    res = host.vkQueueSubmit( driver.queue, 1, &info, fence );
    pthread_mutex_unlock( &real_lock );
    *image = i;
    return res;
}

static VkResult drv_vkAcquireNextImage2KHR( VkDevice device, const VkAcquireNextImageInfoKHR *info, uint32_t *image )
{
    return drv_vkAcquireNextImageKHR( device, info->swapchain, info->timeout, info->semaphore, info->fence, image );
}

static VkResult drv_vkReleaseSwapchainImagesKHR( VkDevice device, const VkReleaseSwapchainImagesInfoKHR *info )
{
    struct host_swapchain *swapchain = (struct host_swapchain *)(uintptr_t)info->swapchain;
    uint32_t i;

    pthread_mutex_lock( &screen.lock );
    for (i = 0; i < info->imageIndexCount; i++)
    {
        const uint32_t image = info->pImageIndices[i];

        if (image > 2 || swapchain->images[image].state != IMAGE_ACQUIRED) expect( 0, "image %u released, not acquired", image );
        else swapchain->images[image].state = IMAGE_FREE;
        swapchain->acquired = -1;
        driver.released++;
    }
    pthread_cond_broadcast( &screen.changed );
    pthread_mutex_unlock( &screen.lock );
    return VK_SUCCESS;
}

static VkResult drv_vkQueuePresentKHR( VkQueue handle, const VkPresentInfoKHR *info )
{
    VkPipelineStageFlags stages[4] = { VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                       VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT };
    const VkSwapchainPresentFenceInfoKHR *fences = find_next_struct( info->pNext,
                                                                     VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_FENCE_INFO_KHR );
    struct driver_queue *queue = queue_enter( handle, "a present" );
    VkResult res = VK_SUCCESS;
    uint32_t i;

    driver.presents++;
    for (i = 0; i < info->swapchainCount; i++)
    {
        struct host_swapchain *swapchain = (struct host_swapchain *)(uintptr_t)info->pSwapchains[i];
        const uint32_t image = info->pImageIndices[i];
        VkSubmitInfo submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO };
        VkBufferImageCopy copy = whole_copy( swapchain->extent );
        VkCommandBuffer cmd;

        pthread_mutex_lock( &screen.lock );
        if (image > 2 || swapchain->images[image].state != IMAGE_ACQUIRED)
        {
            pthread_mutex_unlock( &screen.lock );
            expect( 0, "image %u presented, not acquired", image );
            continue;
        }
        if (swapchain->window->owner != swapchain) res = VK_ERROR_OUT_OF_DATE_KHR;
        if (info->pResults) info->pResults[i] = res;
        swapchain->acquired = -1;
        pthread_mutex_unlock( &screen.lock );
        cmd = swapchain->images[image].cmd;
        cmd_begin( cmd );
        layout_change( cmd, swapchain->images[image].image, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, 0,
                       VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_TRANSFER_READ_BIT );
        host.vkCmdCopyImageToBuffer( cmd, swapchain->images[image].image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                     swapchain->images[image].buffer, 1, &copy );
        layout_change( cmd, swapchain->images[image].image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_TRANSFER_READ_BIT,
                       VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, 0 );
        CHECK( host.vkEndCommandBuffer( cmd ) );
        submit.waitSemaphoreCount = i ? 0 : info->waitSemaphoreCount;
        submit.pWaitSemaphores = info->pWaitSemaphores;
        submit.pWaitDstStageMask = stages;
        submit.commandBufferCount = 1;
        submit.pCommandBuffers = &cmd;
        CHECK( host.vkQueueSubmit( driver.queue, 1, &submit, swapchain->images[image].fence ) );
        if (fences) CHECK( host.vkQueueSubmit( driver.queue, 0, NULL, fences->pFences[i] ) );
        pthread_mutex_lock( &screen.lock );
        swapchain->images[image].used = 1;
        swapchain->images[image].state = IMAGE_QUEUED;
        if (swapchain->mode == VK_PRESENT_MODE_IMMEDIATE_KHR)
            /* The newest is shown, the ones before it never. */
            while (swapchain->queued) swapchain->images[swapchain->queue[--swapchain->queued]].state = IMAGE_FREE;
        swapchain->queue[swapchain->queued++] = image;
        pthread_cond_broadcast( &screen.changed );
        pthread_mutex_unlock( &screen.lock );
    }
    queue_leave( queue );
    return res;
}

static void *screen_thread( void *arg )
{
    double next = wine_nx_framegen_now() + PERIOD;

    while (!__atomic_load_n( &screen.stop, __ATOMIC_ACQUIRE ))
    {
        struct host_swapchain *swapchain;
        int fresh = 0;

        sleep_ms( next - wine_nx_framegen_now() );
        pthread_mutex_lock( &screen.lock );
        if ((swapchain = screen.windows[0].owner))
        {
            if (swapchain->queued && !host.vkGetFenceStatus( driver.device, swapchain->images[swapchain->queue[0]].fence ))
            {
                if (swapchain->shown >= 0) swapchain->images[swapchain->shown].state = IMAGE_FREE;
                swapchain->shown = swapchain->queue[0];
                swapchain->images[swapchain->shown].state = IMAGE_SHOWN;
                memmove( swapchain->queue, swapchain->queue + 1, --swapchain->queued * sizeof(swapchain->queue[0]) );
                fresh = 1;
            }
            if (screen.recording && swapchain->shown >= 0 && screen.shot_count < SHOTS)
            {
                struct shot *shot = &screen.shots[screen.shot_count++];

                if (!shot->pixels) shot->pixels = malloc( 4 * SCREEN_WIDTH * SCREEN_HEIGHT );
                memcpy( shot->pixels, swapchain->images[swapchain->shown].mapped,
                        4 * swapchain->extent.width * swapchain->extent.height );
                shot->fresh = fresh;
            }
        }
        screen.vsync = next;
        screen.refreshes++;
        pthread_cond_broadcast( &screen.changed );
        pthread_mutex_unlock( &screen.lock );
        next += PERIOD;
    }
    return NULL;
}

/* low_latency.c's: the screen's refreshes. */
int wine_nx_low_latency_refresh( double *vsync, double *period )
{
    if (driver.no_clock) return -1;
    pthread_mutex_lock( &screen.lock );
    *vsync = screen.vsync;
    *period = PERIOD;
    pthread_mutex_unlock( &screen.lock );
    return *vsync > 0.0;
}

static void record_shots( int on )
{
    pthread_mutex_lock( &screen.lock );
    if (on) screen.shot_count = 0;
    screen.recording = on;
    pthread_mutex_unlock( &screen.lock );
}

static VkResult drv_vkCreateDevice( VkPhysicalDevice physical, const VkDeviceCreateInfo *info,
                                    const VkAllocationCallbacks *allocator, VkDevice *ret )
{
    VkDeviceCreateInfo mine = *info;
    VkDeviceQueueCreateInfo queue = info->pQueueCreateInfos[0];
    unsigned int i;
    VkResult res;

    if (info->queueCreateInfoCount != 1 || queue.queueFamilyIndex) expect( 0, "queues of a family there is not" );
    if (queue.queueCount > 1 && driver.no_more_queues) return VK_ERROR_INITIALIZATION_FAILED;
    for (i = 0; i < queue.queueCount; i++)
        if (!(queue.pQueuePriorities[i] >= 0.0f && queue.pQueuePriorities[i] <= 1.0f)) expect( 0, "queue %u's priority", i );
    driver.queue_count = queue.queueCount;
    queue.queueCount = 1;
    mine.pQueueCreateInfos = &queue;
    if ((res = host.vkCreateDevice( physical, &mine, allocator, ret ))) return res;
    driver.device = *ret;
#define F(name) host.name = (PFN_##name)host.vkGetDeviceProcAddr( *ret, #name );
    HOST_DEVICE_FUNCS(F)
#undef F
    host.vkGetDeviceQueue( *ret, 0, 0, &driver.queue );
    host.vkGetPhysicalDeviceMemoryProperties( physical, &driver.memory );
    memset( driver.queues, 0, sizeof(driver.queues) );
    for (i = 0; i < 4; i++) driver.queues[i].index = i;
    __atomic_store_n( &screen.stop, 0, __ATOMIC_RELEASE );
    screen.vsync = 0.0;
    pthread_create( &screen.thread, NULL, screen_thread, NULL );
    return VK_SUCCESS;
}

static void drv_vkDestroyDevice( VkDevice device, const VkAllocationCallbacks *allocator )
{
    unsigned int i;

    for (i = 0; i < driver.queue_count; i++)
        if (driver.queues[i].users) expect( 0, "the device destroyed while a thread is on queue %u", i );
    if (driver.swapchains) expect( 0, "the device destroyed with %u swapchains", driver.swapchains );
    __atomic_store_n( &screen.stop, 1, __ATOMIC_RELEASE );
    pthread_join( screen.thread, NULL );
    host.vkDestroyDevice( device, allocator );
}

static VkBool32 complain( VkDebugUtilsMessageSeverityFlagBitsEXT severity, VkDebugUtilsMessageTypeFlagsEXT types,
                          const VkDebugUtilsMessengerCallbackDataEXT *data, void *arg )
{
    if (!(severity & (VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT)))
        return VK_FALSE;
    /* what is still on a device that goes */
    if (driver.leaving && data->pMessageIdName && strstr( data->pMessageIdName, "VUID-vkDestroyDevice-device-" )) return VK_FALSE;
    if (__atomic_fetch_add( &complaints, 1, __ATOMIC_RELAXED ) < 12) printf( "  WRONG %s: %s\n", testing, data->pMessage );
    fflush( stdout );
    return VK_FALSE;
}

static VkResult drv_vkCreateInstance( const VkInstanceCreateInfo *info, const VkAllocationCallbacks *allocator, VkInstance *ret )
{
    static const char *const layer = "VK_LAYER_KHRONOS_validation";
    static const VkValidationFeatureEnableEXT more[1] = { VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT };
    PFN_vkEnumerateInstanceLayerProperties list =
        (PFN_vkEnumerateInstanceLayerProperties)host.vkGetInstanceProcAddr( NULL, "vkEnumerateInstanceLayerProperties" );
    PFN_vkCreateInstance create = (PFN_vkCreateInstance)host.vkGetInstanceProcAddr( NULL, "vkCreateInstance" );
    VkDebugUtilsMessengerCreateInfoEXT debug = { .sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT };
    VkValidationFeaturesEXT checks = { .sType = VK_STRUCTURE_TYPE_VALIDATION_FEATURES_EXT };
    VkInstanceCreateInfo mine = *info;
    VkLayerProperties layers[64];
    const char *extensions[64];
    uint32_t i, count = 64;
    VkResult res;

    driver.validated = 0;
    if (!getenv( "FRAMEGEN_NO_VALIDATION" ) && list && list( &count, layers ) >= 0)
        for (i = 0; i < count; i++) driver.validated |= !strcmp( layers[i].layerName, layer );
    for (i = mine.enabledExtensionCount = 0; i < info->enabledExtensionCount; i++)
        /* the console's own, for its window */
        if (strcmp( info->ppEnabledExtensionNames[i], "VK_NN_vi_surface" ))
            extensions[mine.enabledExtensionCount++] = info->ppEnabledExtensionNames[i];
    if (driver.validated)
    {
        extensions[mine.enabledExtensionCount++] = "VK_EXT_debug_utils";
        mine.enabledLayerCount = 1;
        mine.ppEnabledLayerNames = &layer;
        checks.pNext = info->pNext;
        checks.enabledValidationFeatureCount = 1;
        checks.pEnabledValidationFeatures = more;
        mine.pNext = &checks;
    }
    mine.ppEnabledExtensionNames = extensions;
    if ((res = create( &mine, allocator, ret ))) return res;
    driver.instance = *ret;
#define F(name) host.name = (PFN_##name)host.vkGetInstanceProcAddr( *ret, #name );
    HOST_INSTANCE_FUNCS(F)
#undef F
    if (driver.validated)
    {
        debug.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT;
        debug.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT;
        debug.pfnUserCallback = complain;
        CHECK( host.vkCreateDebugUtilsMessengerEXT( *ret, &debug, NULL, &driver.messenger ) );
    }
    return VK_SUCCESS;
}

static void drv_vkDestroyInstance( VkInstance instance, const VkAllocationCallbacks *allocator )
{
    if (driver.messenger) host.vkDestroyDebugUtilsMessengerEXT( instance, driver.messenger, NULL );
    driver.messenger = VK_NULL_HANDLE;
    host.vkDestroyInstance( instance, allocator );
}

/* What vulkan.c gets the driver through, which is linked in on the console. */
PFN_vkVoidFunction wine_nx_vkGetDeviceProcAddr( VkDevice device, const char *name )
{
#define F(x) if (!strcmp( name, #x )) return (PFN_vkVoidFunction)drv_##x;
    F(vkAcquireNextImage2KHR) F(vkAcquireNextImageKHR) F(vkCreateImage) F(vkCreateSwapchainKHR) F(vkDestroyDevice)
    F(vkDestroySwapchainKHR) F(vkDeviceWaitIdle) F(vkGetDeviceQueue) F(vkGetDeviceQueue2) F(vkGetFenceStatus)
    F(vkGetSwapchainImagesKHR) F(vkQueuePresentKHR) F(vkQueueSubmit) F(vkQueueSubmit2) F(vkQueueWaitIdle)
    F(vkReleaseSwapchainImagesKHR) F(vkResetFences) F(vkAllocateMemory) F(vkBindImageMemory) MAKING_FUNCS(F)
#undef F
    if (!strcmp( name, "vkReleaseSwapchainImagesEXT" )) return (PFN_vkVoidFunction)drv_vkReleaseSwapchainImagesKHR;
    if (!strcmp( name, "vkQueueSubmit2KHR" )) return (PFN_vkVoidFunction)drv_vkQueueSubmit2;
    return host.vkGetDeviceProcAddr( device, name );
}

PFN_vkVoidFunction wine_nx_vkGetInstanceProcAddr( VkInstance instance, const char *name )
{
#define F(x) if (!strcmp( name, #x )) return (PFN_vkVoidFunction)drv_##x;
    F(vkCreateDevice) F(vkCreateInstance) F(vkDestroyInstance) F(vkDestroySurfaceKHR)
    F(vkGetPhysicalDeviceSurfaceCapabilitiesKHR) F(vkGetPhysicalDeviceSurfacePresentModesKHR)
#undef F
    if (!strcmp( name, "vkGetDeviceProcAddr" )) return (PFN_vkVoidFunction)wine_nx_vkGetDeviceProcAddr;
    return host.vkGetInstanceProcAddr( instance, name );
}

/* winnx_vulkan.c's: a surface for each window. */
static VkResult test_surface_create( struct client_surface *client, const struct vulkan_instance *instance, VkSurfaceKHR *surface )
{
    *surface = (VkSurfaceKHR)(uintptr_t)&screen.windows[HandleToULong( client->hwnd ) - 1];
    return VK_SUCCESS;
}
static VkBool32 test_presentation_support( struct vulkan_physical_device *physical_device, uint32_t index ) { return VK_TRUE; }
static void test_map_instance_extensions( struct vulkan_instance_extensions *extensions ) {}
static void test_map_device_extensions( struct vulkan_device_extensions *extensions ) {}
static const struct vulkan_driver_funcs test_driver_funcs =
{
    .p_vulkan_surface_create = test_surface_create,
    .p_get_physical_device_presentation_support = test_presentation_support,
    .p_map_instance_extensions = test_map_instance_extensions,
    .p_map_device_extensions = test_map_device_extensions,
};
static UINT test_vulkan_init( UINT version, void *handle, const struct vulkan_driver_funcs **funcs )
{
    *funcs = &test_driver_funcs;
    return 0;
}

/* ------------------------------------------------------------------------- */
/* The program: what winevulkan has for one, and what one does with it */

struct program
{
    struct VkInstance_T instance;                       /* the client's side of each */
    struct { struct VkDevice_T device; } made;
    VkQueue queue;
    struct vulkan_device *device;                       /* whose functions the thunks call */
    VkSurfaceKHR surfaces[2];
    VkSwapchainKHR swapchain;
    VkExtent2D extent;
    VkFormat format;
    VkSwapchainCreateFlagsKHR flags;
    VkImage images[8];
    uint32_t image_count, image;
    int drawn[8], acquired, plain_old;
    VkCommandPool pool;
    struct
    {
        VkSemaphore acquired, drawn;
        VkFence done, presented;
        VkCommandBuffer cmd;
        struct vulkan_command_buffer unix_cmd;
        struct vulkan_client_object client_cmd;
        VkBuffer buffer;
        VkDeviceMemory memory;
        void *mapped;
        int used;
    } turns[TURNS];
    /* What the depth buffer is, when there is one, and a picture to go with it. */
    struct
    {
        VkExtent2D extent;
        VkImage image, color;
        VkImageView view, color_view;
        VkDeviceMemory memory, color_memory, buffer_memory;
        VkBuffer buffer;
    } depth;
    unsigned int turn, recreated, frames;
    double shift;
    pthread_mutex_t lock;                               /* its queue */
};

static const struct vulkan_funcs *vk;

/* The scene: noise of two sizes, shift pixels on. */
static float noise( int x, int y, unsigned int seed )
{
    unsigned int h = seed * 374761393u + (unsigned int)x * 668265263u + (unsigned int)y * 2246822519u;

    h = (h ^ (h >> 13)) * 1274126177u;
    return ((h ^ (h >> 16)) & 0xffff) / 65535.0f;
}

static float field( double x, double y, unsigned int seed )
{
    const int ix = (int)floor( x ), iy = (int)floor( y );
    float fx = (float)(x - ix), fy = (float)(y - iy);

    fx = fx * fx * (3.0f - 2.0f * fx);
    fy = fy * fy * (3.0f - 2.0f * fy);
    return (noise( ix, iy, seed ) * (1.0f - fx) + noise( ix + 1, iy, seed ) * fx) * (1.0f - fy) +
           (noise( ix, iy + 1, seed ) * (1.0f - fx) + noise( ix + 1, iy + 1, seed ) * fx) * fy;
}

static void scene_draw( const VkExtent2D *extent, double shift, unsigned char *pixels )
{
    uint32_t x, y, c;

    for (y = 0; y < extent->height; y++)
        for (x = 0; x < extent->width; x++, pixels += 4)
        {
            for (c = 0; c < 3; c++)
                pixels[c] = (unsigned char)(24.0f + 200.0f * (0.7f * field( (x + shift) / 24.0, y / 24.0, 5 + c ) +
                                                              0.3f * field( (x + shift) / 6.0, y / 6.0, 9 + c )));
            pixels[3] = 255;
        }
}

/* What waits for frames that are never shown would wait here for ever. */
static void turn_wait( struct program *p, unsigned int t )
{
    VkFence fences[2] = { vulkan_fence_from_handle( p->turns[t].done )->host.fence,
                          vulkan_fence_from_handle( p->turns[t].presented )->host.fence };

    if (!p->turns[t].used) return;
    if (p->device->p_vkWaitForFences( p->device->host.device, 2, fences, VK_TRUE, 10000000000ull ))
    {
        expect( 0, "a frame's fences are signalled: drawn %d, presented %d",
                p->device->p_vkGetFenceStatus( p->device->host.device, fences[0] ),
                p->device->p_vkGetFenceStatus( p->device->host.device, fences[1] ) );
        exit( 1 );
    }
    CHECK( p->device->p_vkResetFences( p->device->host.device, 2, fences ) );
    p->turns[t].used = 0;
}

/* Another swapchain, once the GPU has done with the one there is. */
static void program_swapchain( struct program *p, int with_old )
{
    VkSwapchainCreateInfoKHR info = { .sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR };
    static const VkFormat views[2] = { VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_B8G8R8A8_SRGB };
    VkImageFormatListCreateInfo formats = { .sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO };
    VkSwapchainKHR old = p->swapchain;
    unsigned int i;

    for (i = 0; i < TURNS; i++) turn_wait( p, i );
    pthread_mutex_lock( &p->lock );
    CHECK( p->device->p_vkDeviceWaitIdle( p->device->host.device ) );
    pthread_mutex_unlock( &p->lock );
    if (old && !with_old)
    {
        vk->p_vkDestroySwapchainKHR( &p->made.device, old, NULL );
        old = VK_NULL_HANDLE;
    }
    if (p->flags & VK_SWAPCHAIN_CREATE_MUTABLE_FORMAT_BIT_KHR) info.pNext = &formats;
    formats.viewFormatCount = 2;
    formats.pViewFormats = views;
    info.flags = p->flags;
    info.surface = p->surfaces[0];
    info.minImageCount = 3;
    info.imageFormat = p->format;
    info.imageExtent = p->extent;
    info.imageArrayLayers = 1;
    info.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    info.preTransform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
    info.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    info.presentMode = VK_PRESENT_MODE_IMMEDIATE_KHR;
    info.oldSwapchain = old;
    CHECK( vk->p_vkCreateSwapchainKHR( &p->made.device, &info, NULL, &p->swapchain ) );
    if (old) vk->p_vkDestroySwapchainKHR( &p->made.device, old, NULL );
    CHECK( vk->p_vkGetSwapchainImagesKHR( &p->made.device, p->swapchain, &p->image_count, NULL ) );
    if (p->image_count > 8) p->image_count = 8;
    CHECK( vk->p_vkGetSwapchainImagesKHR( &p->made.device, p->swapchain, &p->image_count, p->images ) );
    memset( p->drawn, 0, sizeof(p->drawn) );
    p->acquired = 0;
}

static struct swapchain *swapchain_of( struct program *p ) { return swapchain_from_handle( p->swapchain ); }
static struct host_swapchain *host_swapchain_of( struct program *p )
{
    return (struct host_swapchain *)(uintptr_t)swapchain_of( p )->obj.host.swapchain;
}

/* How near things are, for a program that draws with a depth buffer: a value
 * for each pixel of it. */
static const float *drawn_depth;
static VkExtent2D drawn_depth_extent;

static VkImageView program_attachment( struct program *p, VkFormat format, VkImageUsageFlags usage, VkImageAspectFlags aspect,
                                       VkImage *image, VkDeviceMemory *memory )
{
    VkImageCreateInfo info = { .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = format,
                               .extent = { p->depth.extent.width, p->depth.extent.height, 1 }, .mipLevels = 1, .arrayLayers = 1,
                               .samples = VK_SAMPLE_COUNT_1_BIT, .usage = usage };
    VkImageViewCreateInfo view_info = { .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .viewType = VK_IMAGE_VIEW_TYPE_2D,
                                        .format = format, .subresourceRange = { aspect, 0, 1, 0, 1 } };
    VkMemoryRequirements need;
    VkImageView view;

    CHECK( p->device->p_vkCreateImage( driver.device, &info, NULL, image ) );
    host.vkGetImageMemoryRequirements( driver.device, *image, &need );
    *memory = memory_for( need, 0 );
    CHECK( host.vkBindImageMemory( driver.device, *image, *memory, 0 ) );
    view_info.image = *image;
    CHECK( p->device->p_vkCreateImageView( driver.device, &view_info, NULL, &view ) );
    return view;
}

static void program_depth_open( struct program *p )
{
    const size_t size = sizeof(float) * drawn_depth_extent.width * drawn_depth_extent.height;

    p->depth.extent = drawn_depth_extent;
    p->depth.view = program_attachment( p, VK_FORMAT_D32_SFLOAT, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT |
                                        VK_IMAGE_USAGE_TRANSFER_DST_BIT, VK_IMAGE_ASPECT_DEPTH_BIT, &p->depth.image, &p->depth.memory );
    p->depth.color_view = program_attachment( p, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
                                              VK_IMAGE_ASPECT_COLOR_BIT, &p->depth.color, &p->depth.color_memory );
    memcpy( staging_make( size, &p->depth.buffer, &p->depth.buffer_memory ), drawn_depth, size );
}

/* The program is done with it, which is all it knows of. */
static void program_depth_close( struct program *p )
{
    unsigned int i;

    for (i = 0; i < TURNS; i++) turn_wait( p, i );
    p->device->p_vkDestroyImageView( driver.device, p->depth.view, NULL );
    p->device->p_vkDestroyImageView( driver.device, p->depth.color_view, NULL );
    p->device->p_vkDestroyImage( driver.device, p->depth.image, NULL );
    p->device->p_vkDestroyImage( driver.device, p->depth.color, NULL );
    host.vkFreeMemory( driver.device, p->depth.memory, NULL );
    host.vkFreeMemory( driver.device, p->depth.color_memory, NULL );
    host.vkDestroyBuffer( driver.device, p->depth.buffer, NULL );
    host.vkFreeMemory( driver.device, p->depth.buffer_memory, NULL );
    memset( &p->depth, 0, sizeof(p->depth) );
}

/* A pass as DXVK has it, after which the depth is what was to be drawn. */
static void program_depth_draw( struct program *p, VkCommandBuffer cmd )
{
    VkImageMemoryBarrier barriers[2] = { { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER } };
    VkRenderingAttachmentInfo color = { .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = p->depth.color_view,
                                        .imageLayout = VK_IMAGE_LAYOUT_GENERAL, .loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
                                        .storeOp = VK_ATTACHMENT_STORE_OP_STORE };
    VkRenderingAttachmentInfo depth = { .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = p->depth.view,
                                        .imageLayout = VK_IMAGE_LAYOUT_GENERAL, .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
                                        .storeOp = VK_ATTACHMENT_STORE_OP_STORE };
    VkRenderingInfo info = { .sType = VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = { .extent = p->depth.extent },
                             .layerCount = 1, .colorAttachmentCount = 1, .pColorAttachments = &color, .pDepthAttachment = &depth };
    VkBufferImageCopy copy = whole_copy( p->depth.extent );

    /* The end of the world is what the picture's first corner shows. */
    depth.clearValue.depthStencil.depth = drawn_depth[0];
    copy.imageSubresource.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
    barriers[0].srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
    barriers[0].dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    barriers[0].newLayout = VK_IMAGE_LAYOUT_GENERAL;
    barriers[0].srcQueueFamilyIndex = barriers[0].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barriers[0].subresourceRange.levelCount = barriers[0].subresourceRange.layerCount = 1;
    barriers[1] = barriers[0];
    barriers[0].image = p->depth.image;
    barriers[0].subresourceRange.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
    barriers[1].image = p->depth.color;
    barriers[1].subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    host.vkCmdPipelineBarrier( cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0, NULL, 2,
                               barriers );
    p->device->p_vkCmdBeginRendering( cmd, &info );
    p->device->p_vkCmdEndRendering( cmd );
    barriers[0].oldLayout = VK_IMAGE_LAYOUT_GENERAL;
    host.vkCmdPipelineBarrier( cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1,
                               barriers );
    p->device->p_vkCmdCopyBufferToImage( cmd, p->depth.buffer, p->depth.image, VK_IMAGE_LAYOUT_GENERAL, 1, &copy );
    /* as if it had been drawn */
    host.vkCmdPipelineBarrier( cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0, NULL, 1,
                               barriers );
}

static void program_open( struct program *p, uint32_t width, uint32_t height, VkFormat format )
{
    static const float priority = 0.5f;
    VkApplicationInfo app = { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_3 };
    VkInstanceCreateInfo instance_info = { .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app };
    VkPhysicalDeviceVulkan13Features features13 = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES };
    VkPhysicalDeviceFeatures2 features = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &features13 };
    VkDeviceQueueCreateInfo queue_info = { .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO };
    VkDeviceCreateInfo device_info = { .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .pNext = &features };
    VkWin32SurfaceCreateInfoKHR surface_info = { .sType = VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR };
    VkSemaphoreCreateInfo semaphore_info = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
    VkFenceCreateInfo fence_info = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    VkInstance instance;
    VkDevice device;
    unsigned int i;

    traced[0] = 0;
    memset( p, 0, sizeof(*p) );
    pthread_mutex_init( &p->lock, NULL );
    p->extent.width = width;
    p->extent.height = height;
    p->format = format;
    window_width = width;
    window_height = height;
    instance = &p->instance;
    p->instance.physical_device_count = 1;
    p->instance.extensions.has_VK_KHR_surface = 1;
    p->instance.extensions.has_VK_KHR_win32_surface = 1;
    CHECK( vk->p_vkCreateInstance( &instance_info, NULL, &instance ) );
    device = &p->made.device;
    device->extensions.has_VK_KHR_swapchain = 1;
    device->extensions.has_VK_KHR_swapchain_mutable_format = 1;
    queue_info.queueCount = 1;
    queue_info.pQueuePriorities = &priority;
    device_info.queueCreateInfoCount = 1;
    device_info.pQueueCreateInfos = &queue_info;
    features13.synchronization2 = features13.dynamicRendering = VK_TRUE;
    CHECK( vk->p_vkCreateDevice( &p->instance.physical_device[0], &device_info, NULL, &device ) );
    p->device = vulkan_device_from_handle( device );
    vk->p_vkGetDeviceQueue( device, 0, 0, &p->queue );
    for (i = 0; i < 2; i++)
    {
        surface_info.hwnd = ULongToHandle( i + 1 );
        CHECK( vk->p_vkCreateWin32SurfaceKHR( instance, &surface_info, NULL, &p->surfaces[i] ) );
    }
    p->pool = pool_make();
    for (i = 0; i < TURNS; i++)
    {
        CHECK( vk->p_vkCreateSemaphore( device, &semaphore_info, NULL, &p->turns[i].acquired ) );
        CHECK( vk->p_vkCreateSemaphore( device, &semaphore_info, NULL, &p->turns[i].drawn ) );
        CHECK( vk->p_vkCreateFence( device, &fence_info, NULL, &p->turns[i].done ) );
        CHECK( vk->p_vkCreateFence( device, &fence_info, NULL, &p->turns[i].presented ) );
        p->turns[i].cmd = cmd_make( p->pool );
        vulkan_object_init_ptr( &p->turns[i].unix_cmd.obj, (UINT_PTR)p->turns[i].cmd, &p->turns[i].client_cmd );
        p->turns[i].unix_cmd.device = p->device;
        p->turns[i].mapped = staging_make( 4 * width * height, &p->turns[i].buffer, &p->turns[i].memory );
    }
    if (drawn_depth) program_depth_open( p );
}

static VkResult program_acquire( struct program *p )
{
    const unsigned int t = p->turn % TURNS;
    VkResult res;

    if (p->acquired) return VK_SUCCESS;
    turn_wait( p, t );
    res = vk->p_vkAcquireNextImageKHR( &p->made.device, p->swapchain, UINT64_MAX, p->turns[t].acquired, VK_NULL_HANDLE,
                                       &p->image );
    if (res >= 0) p->acquired = 1;
    return res;
}

/* A picture to draw in place of the scene. */
static const unsigned char *drawn_picture;

static void program_draw( struct program *p )
{
    const unsigned int t = p->turn % TURNS;
    VkPipelineStageFlags stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
    VkCommandBuffer cmd = p->turns[t].cmd, client = (VkCommandBuffer)&p->turns[t].client_cmd;
    VkSemaphore wait = p->turns[t].acquired, signal = p->turns[t].drawn;
    VkSubmitInfo submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO };
    VkBufferImageCopy copy = whole_copy( p->extent );

    if (drawn_picture) memcpy( p->turns[t].mapped, drawn_picture, 4 * p->extent.width * p->extent.height );
    else scene_draw( &p->extent, p->shift, p->turns[t].mapped );
    if (p->depth.image)
    {
        static const VkCommandBufferBeginInfo begin = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                                                        .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };

        CHECK( p->device->p_vkBeginCommandBuffer( cmd, &begin ) );
        program_depth_draw( p, cmd );
    }
    else cmd_begin( cmd );
    layout_change( cmd, p->images[p->image], p->drawn[p->image] ? VK_IMAGE_LAYOUT_PRESENT_SRC_KHR : VK_IMAGE_LAYOUT_UNDEFINED, 0,
                   VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT );
    p->device->p_vkCmdCopyBufferToImage( cmd, p->turns[t].buffer, p->images[p->image], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1,
                                         &copy );
    layout_change( cmd, p->images[p->image], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT,
                   VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, 0 );
    CHECK( host.vkEndCommandBuffer( cmd ) );
    submit.waitSemaphoreCount = submit.commandBufferCount = submit.signalSemaphoreCount = 1;
    submit.pWaitSemaphores = &wait;
    submit.pWaitDstStageMask = &stage;
    submit.pCommandBuffers = &client;
    submit.pSignalSemaphores = &signal;
    pthread_mutex_lock( &p->lock );
    CHECK( vk->p_vkQueueSubmit( p->queue, 1, &submit, p->turns[t].done ) );
    pthread_mutex_unlock( &p->lock );
    p->drawn[p->image] = 1;
}

static VkResult program_present( struct program *p )
{
    const unsigned int t = p->turn++ % TURNS;
    VkSwapchainPresentFenceInfoKHR fences = { .sType = VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_FENCE_INFO_KHR };
    VkPresentInfoKHR present = { .sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR, .pNext = &fences };
    VkFence fence = vulkan_fence_from_handle( p->turns[t].presented )->host.fence;    /* which the thunks have done */
    VkSemaphore wait = p->turns[t].drawn;
    VkSwapchainKHR swapchain = p->swapchain;
    uint32_t image = p->image;
    VkResult res, result = VK_NOT_READY;

    fences.swapchainCount = 1;
    fences.pFences = &fence;
    present.waitSemaphoreCount = 1;
    present.pWaitSemaphores = &wait;
    present.swapchainCount = 1;
    present.pSwapchains = &swapchain;
    present.pImageIndices = &image;
    present.pResults = &result;
    pthread_mutex_lock( &p->lock );
    res = vk->p_vkQueuePresentKHR( p->queue, &present );
    pthread_mutex_unlock( &p->lock );
    if (result != res) expect( 0, "a present answers %d and says %d of its swapchain", res, result );
    p->turns[t].used = 1;
    p->acquired = 0;
    p->frames++;
    return res;
}

/* One frame as DXVK does it, which makes its swapchain again when told to. */
static void program_frame( struct program *p, double speed )
{
    unsigned int tries;

    for (tries = 0; tries < 20; tries++)
    {
        if (program_acquire( p ) >= 0) break;
        program_swapchain( p, p->plain_old );
        p->recreated++;
    }
    if (tries == 20)
    {
        expect( 0, "a swapchain that lasts until its first image is acquired" );
        exit( 1 );
    }
    program_draw( p );
    if (program_present( p ) < 0)
    {
        program_swapchain( p, p->plain_old );
        p->recreated++;
    }
    p->shift += speed;
}

static void program_close( struct program *p, int leave_swapchain )
{
    VkInstance instance = &p->instance;
    VkDevice device = &p->made.device;
    unsigned int i;

    for (i = 0; i < TURNS; i++) turn_wait( p, i );
    p->device->p_vkDeviceWaitIdle( p->device->host.device );
    if (p->depth.image) program_depth_close( p );
    if (p->swapchain && !leave_swapchain) vk->p_vkDestroySwapchainKHR( device, p->swapchain, NULL );
    for (i = 0; i < TURNS; i++)
    {
        vk->p_vkDestroySemaphore( device, p->turns[i].acquired, NULL );
        vk->p_vkDestroySemaphore( device, p->turns[i].drawn, NULL );
        vk->p_vkDestroyFence( device, p->turns[i].done, NULL );
        vk->p_vkDestroyFence( device, p->turns[i].presented, NULL );
        host.vkDestroyBuffer( driver.device, p->turns[i].buffer, NULL );
        host.vkFreeMemory( driver.device, p->turns[i].memory, NULL );
    }
    host.vkDestroyCommandPool( driver.device, p->pool, NULL );
    if (leave_swapchain)
    {
        /* Mesa frees what a program left; here that is for the test to do. */
        struct swapchain *swapchain = swapchain_of( p );
        struct host_swapchain *left = host_swapchain_of( p );

        nx_framegen_device_gone( p->device );
        expect( !swapchain->nx_framegen && !swapchain->nx_framegen_device, "a swapchain left behind goes from frame generation" );
        if (nx_screen_swapchain == swapchain) nx_screen_swapchain = NULL;
        drv_vkDestroySwapchainKHR( driver.device, (VkSwapchainKHR)(uintptr_t)left, NULL );
        free( swapchain );
        loupes = 0;
    }
    vk->p_vkDestroyDevice( device, NULL );
    for (i = 0; i < 2; i++) vk->p_vkDestroySurfaceKHR( instance, p->surfaces[i], NULL );
    vk->p_vkDestroyInstance( instance, NULL );
    pthread_mutex_destroy( &p->lock );
    expect( !loupes && !driver.swapchains, "nothing left: %d to magnify, %u swapchains", loupes, driver.swapchains );
}

static void show_report( void )
{
    char lines[8192];

    if (wine_nx_framegen_report( lines, sizeof(lines) ) && verbose) printf( "        %s\n", lines );
}

/* How many of the screen's refreshes are kept so far. */
static unsigned int shots( void )
{
    unsigned int ret;

    pthread_mutex_lock( &screen.lock );
    ret = screen.shot_count;
    pthread_mutex_unlock( &screen.lock );
    return ret;
}

static unsigned int shots_fresh( void )
{
    unsigned int i, fresh = 0;

    for (i = 0; i < screen.shot_count; i++) fresh += screen.shots[i].fresh;
    return fresh;
}

/* How far two pictures are apart: the most and the mean, of 255. */
static double apart_in( const unsigned char *a, const unsigned char *b, unsigned int pixels, unsigned int *most )
{
    double sum = 0.0;
    unsigned int i;

    *most = 0;
    for (i = 0; i < 4 * pixels; i++)
    {
        const unsigned int off = abs( a[i] - b[i] );

        if (i % 4 == 3) continue;
        if (off > *most) *most = off;
        sum += off;
    }
    return sum / (3.0 * pixels);
}

static double apart( const unsigned char *a, const unsigned char *b, unsigned int *most )
{
    return apart_in( a, b, SCREEN_WIDTH * SCREEN_HEIGHT, most );
}

/* What the frame rate counter's label in a picture says: the program's frames
 * a second and those shown, 0 for a single number. 0 if there is none. */
static int read_counter( const unsigned char *pixels, unsigned int *rate, unsigned int *shown )
{
    const unsigned int width = WINE_NX_FPS_W * SCREEN_HEIGHT / 720, height = WINE_NX_FPS_H * SCREEN_HEIGHT / 720;
    const unsigned int margin = 8 * SCREEN_HEIGHT / 720;
    uint32_t label[WINE_NX_FPS_W * WINE_NX_FPS_H];
    unsigned int across, x, y, i;

    /* The widest first: "9 FPS" looks like the end of "10/19 FPS". */
    for (i = 64 * 65; i--;)
    {
        *rate = i % 64 + 1;
        *shown = i / 64;
        across = wine_nx_fps_draw( *rate, *shown, label ) * width / WINE_NX_FPS_W;
        for (y = 0; y < height; y++)
        {
            const unsigned char *row = pixels + 4 * ((margin + y) * SCREEN_WIDTH + SCREEN_WIDTH - margin - across);

            for (x = 0; x < across; x++)
            {
                const int ink = label[y * WINE_NX_FPS_H / height * WINE_NX_FPS_W + x * WINE_NX_FPS_W / width] == WINE_NX_FPS_INK;

                /* pale yellow on black, blue first */
                if (row[4 * x] != (ink ? 0x60 : 0) || row[4 * x + 1] != (ink ? 0xff : 0) || row[4 * x + 2] != (ink ? 0xff : 0))
                    break;
            }
            if (x < across) break;
        }
        if (y == height) return 1;
    }
    return 0;
}

/* ------------------------------------------------------------------------- */
/* The tests */

/* Without the setting nothing of it is there. */
static void test_without( void )
{
    struct program p;
    unsigned int i;

    wine_nx_framegen_configure( WINE_NX_FRAMEGEN_OFF );
    program_open( &p, WIDTH, HEIGHT, VK_FORMAT_B8G8R8A8_UNORM );
    expect( driver.queue_count == 1 && list_empty( &nx_framegen_devices ), "the device has the program's queue alone" );
    expect( p.device->p_vkDeviceWaitIdle == drv_vkDeviceWaitIdle, "and the driver's functions" );
    program_swapchain( &p, 0 );
    expect( !swapchain_of( &p )->nx_framegen && swapchain_of( &p )->fshack_dpi && p.image_count == 3,
            "a swapchain is scaled as ever" );
    /* what is switched on later is for the next device */
    wine_nx_framegen_configure( WINE_NX_FRAMEGEN_LOCKED );
    driver.presents = 0;
    for (i = 0; i < 12; i++) program_frame( &p, 4.0 );
    expect( driver.presents == 12 && !p.recreated, "%u of 12 presents reach the driver", driver.presents );
    program_swapchain( &p, 1 );
    expect( !swapchain_of( &p )->nx_framegen, "nor has the next swapchain it" );
    for (i = 0; i < 4; i++) program_frame( &p, 4.0 );
    program_close( &p, 0 );
    /* LSFG-VK, on as well, makes the frames */
    lsfg_on = 1;
    lsfg.presents = 0;
    program_open( &p, WIDTH, HEIGHT, VK_FORMAT_B8G8R8A8_UNORM );
    expect( driver.queue_count == 1 && logged( "LSFG-VK is on" ), "nor a device that LSFG-VK is on for" );
    program_swapchain( &p, 0 );
    expect( !swapchain_of( &p )->nx_framegen && lsfg_swapchains == 1, "whose swapchains go to that" );
    for (i = 0; i < 4; i++) program_frame( &p, 4.0 );
    expect( lsfg.presents == 4 && !p.recreated, "and their presents" );
    program_close( &p, 0 );
    lsfg_on = 0;
}

/* What a program's swapchain gets, its rate, and the frames between. */
static void test_frames( void )
{
    struct wine_nx_framegen *before;
    struct program p;
    unsigned int i, presents, fresh;
    double begun;
    uint32_t count = 2;
    VkImage some[2];

    wine_nx_framegen_configure( WINE_NX_FRAMEGEN_LOCKED );
    nx_present_mode = VK_PRESENT_MODE_IMMEDIATE_KHR;
    program_open( &p, WIDTH, HEIGHT, VK_FORMAT_B8G8R8A8_SRGB );
    p.flags = VK_SWAPCHAIN_CREATE_MUTABLE_FORMAT_BIT_KHR;
    expect( driver.queue_count == 2, "the device has a queue more, %u", driver.queue_count );
    program_swapchain( &p, 0 );
    before = swapchain_of( &p )->nx_framegen;
    expect( before && !swapchain_of( &p )->fshack_dpi, "the swapchain is frame generation's" );
    expect( p.image_count > 3 && vk->p_vkGetSwapchainImagesKHR( &p.made.device, p.swapchain, &count, some ) == VK_INCOMPLETE &&
            count == 2 && some[0] == p.images[0] && some[1] == p.images[1], "with %u images of its own", p.image_count );
    expect( host_swapchain_of( &p )->extent.width == SCREEN_WIDTH && host_swapchain_of( &p )->format == VK_FORMAT_B8G8R8A8_UNORM &&
            host_swapchain_of( &p )->mode == VK_PRESENT_MODE_IMMEDIATE_KHR, "the driver's is the screen's" );
    for (i = 0; i < 16; i++) program_frame( &p, 6.0 );
    show_report();
    presents = driver.presents;
    record_shots( 1 );
    begun = wine_nx_framegen_now();
    for (i = 0; i < 24; i++) program_frame( &p, 6.0 );
    begun = wine_nx_framegen_now() - begun;
    record_shots( 0 );
    presents = driver.presents - presents;
    fresh = shots_fresh();
    show_report();
    expect( begun > 24 * 2 * PERIOD * 0.85 && begun < 24 * 2 * PERIOD * 1.25, "24 frames in %.0f ms, two refreshes each", begun );
    expect( fresh * 10 > screen.shot_count * 8, "%u of %u refreshes show another picture", fresh, screen.shot_count );
    expect( presents >= 40 && presents <= 56, "%u presents reach the driver", presents );
    expect( wine_nx_framegen_active() && !p.recreated, "and the swapchain stays" );
    /* made again, with the old one and without */
    program_swapchain( &p, 1 );
    expect( swapchain_of( &p )->nx_framegen != NULL, "the next one is as well" );
    for (i = 0; i < 6; i++) program_frame( &p, 6.0 );
    program_swapchain( &p, 0 );
    expect( swapchain_of( &p )->nx_framegen != NULL, "and one after the old one is gone" );
    for (i = 0; i < 6; i++) program_frame( &p, 6.0 );
    expect( !p.recreated && !driver.refused_creates, "none of them is refused" );
    program_close( &p, 0 );
    expect( !wine_nx_framegen_active(), "nothing is left of it" );
}

/* The picture on the screen is the one there is without frame generation, for
 * each way it gets there: a still scene, so the frames between are it too. */
static void test_picture( void )
{
    static const struct { uint32_t width, height; VkFormat format; int upscaling; const char *what; } cases[] =
    {
        { WIDTH, HEIGHT, VK_FORMAT_B8G8R8A8_UNORM, 0, "scaled" },
        { WIDTH, HEIGHT, VK_FORMAT_B8G8R8A8_SRGB, 0, "scaled, sRGB" },
        { WIDTH, HEIGHT, VK_FORMAT_R8G8B8A8_UNORM, 1, "FSR, red first" },
        { WIDTH, HEIGHT, VK_FORMAT_B8G8R8A8_SRGB, 1, "FSR, sRGB" },
        { 320, 240, VK_FORMAT_B8G8R8A8_UNORM, 0, "another shape" },
        { 320, 240, VK_FORMAT_B8G8R8A8_UNORM, 1, "another shape, FSR" },
        { 320, 200, VK_FORMAT_B8G8R8A8_UNORM, 2, "whole pixels" },
        { SCREEN_WIDTH, SCREEN_HEIGHT, VK_FORMAT_B8G8R8A8_UNORM, 0, "the screen's size" },
    };
    unsigned char *without = malloc( 4 * SCREEN_WIDTH * SCREEN_HEIGHT );
    unsigned int c, i, with, most, worst;
    double mean, worst_mean;
    struct program p;

    for (c = 0; c < ARRAY_SIZE(cases); c++)
    {
        nx_upscaling_mode = cases[c].upscaling;
        for (with = 0; with < 2; with++)
        {
            wine_nx_framegen_configure( with ? WINE_NX_FRAMEGEN_LOCKED : WINE_NX_FRAMEGEN_OFF );
            program_open( &p, cases[c].width, cases[c].height, cases[c].format );
            p.shift = 100.0;
            program_swapchain( &p, 0 );
            if (!!swapchain_of( &p )->nx_framegen != with) expect( 0, "%s: with frame generation or without", cases[c].what );
            for (i = 0; i < (with ? 8 : 4); i++) program_frame( &p, 0.0 );
            record_shots( 1 );
            for (i = 0; i < 4 || shots() < 5; i++) program_frame( &p, 0.0 );
            record_shots( 0 );
            if (!with) memcpy( without, screen.shots[screen.shot_count - 1].pixels, 4 * SCREEN_WIDTH * SCREEN_HEIGHT );
            else
            {
                for (i = worst = 0, worst_mean = 0.0; i < screen.shot_count; i++)
                {
                    mean = apart( screen.shots[i].pixels, without, &most );
                    if (most > worst) worst = most;
                    if (mean > worst_mean) worst_mean = mean;
                }
                expect( worst <= 2 && worst_mean < 0.6, "%s: %u of 255 off at most in %u shots, %.3f on average", cases[c].what,
                        worst, screen.shot_count, worst_mean );
            }
            program_close( &p, 0 );
        }
    }
    nx_upscaling_mode = 0;
    free( without );
}

/* Where a finger finds the program's window on the screen: what sysparams.c
 * makes of the setting and of what it was told. */
static void window_place( double place[4] )
{
    const struct picture_scale scale = picture_scale( wine_nx_picture_mode, 0, window_width, window_height,
                                                      SCREEN_WIDTH, SCREEN_HEIGHT );

    place[2] = (double)window_width * scale.num_x / scale.den_x;
    place[3] = (double)window_height * scale.num_y / scale.den_y;
    if (told.picture == NX_VULKAN_WHOLE_STEPS && wine_nx_picture_mode != PICTURE_OWN_SIZE)
    {
        place[2] = told.width;
        place[3] = told.height;
    }
    place[0] = (SCREEN_WIDTH - place[2]) / 2.0;
    place[1] = (SCREEN_HEIGHT - place[3]) / 2.0;
}

/* How far a shot is from picture shown at place with black around it, on
 * average; edge is that where the screen ends with the picture or before it,
 * lit counts what is not black outside, dark what is inside. */
static double apart_from_place( const unsigned char *shot, const unsigned char *picture, const VkExtent2D *extent,
                                const double place[4], double *edge, unsigned int *lit, unsigned int *dark )
{
    const int bars_x = place[0] >= 0.5, bars_y = place[1] >= 0.5;
    unsigned int x, y, c, inside = 0, edges = 0;
    double sum = 0.0, before;

    *lit = *dark = 0;
    *edge = 0.0;
    for (y = 0; y < SCREEN_HEIGHT; y++)
        for (x = 0; x < SCREEN_WIDTH; x++, shot += 4)
        {
            const double u = (x + 0.5 - place[0]) / place[2] * extent->width, v = (y + 0.5 - place[1]) / place[3] * extent->height;
            const double out_x = bars_x ? max( place[0] - (x + 0.5), x + 0.5 - (place[0] + place[2]) ) : -2.0;
            const double out_y = bars_y ? max( place[1] - (y + 0.5), y + 0.5 - (place[1] + place[3]) ) : -2.0;
            const double out = max( out_x, out_y );
            const double s = min( max( u - 0.5, 0.0 ), extent->width - 1.0 ), t = min( max( v - 0.5, 0.0 ), extent->height - 1.0 );
            const unsigned int left = s, top = t, right = min( left + 1, extent->width - 1 ),
                               bottom = min( top + 1, extent->height - 1 );

            if (out > 1.0) *lit += shot[0] || shot[1] || shot[2];
            if (out > -1.0) continue;
            *dark += shot[0] < 12 && shot[1] < 12 && shot[2] < 12;
            inside++;
            before = sum;
            for (c = 0; c < 3; c++)
            {
                const unsigned char *above = picture + 4 * top * extent->width + c, *below = picture + 4 * bottom * extent->width + c;

                sum += fabs( shot[c] - ((above[4 * left] * (1.0 - (s - left)) + above[4 * right] * (s - left)) * (1.0 - (t - top)) +
                                        (below[4 * left] * (1.0 - (s - left)) + below[4 * right] * (s - left)) * (t - top)) );
            }
            if ((!bars_x && (!x || x == SCREEN_WIDTH - 1)) || (!bars_y && (!y || y == SCREEN_HEIGHT - 1)))
            {
                edges++;
                *edge += sum - before;
            }
        }
    if (edges) *edge /= 3.0 * edges;
    return inside ? sum / (3.0 * inside) : 255.0;
}

/* A picture of another shape is where the setting has it, with frame
 * generation and without; and a finger finds it there. */
static void test_place( void )
{
    static const struct
    {
        uint32_t width, height;         /* the window */
        int render_width, render_height;        /* what it is drawn at, where that is another size */
        int picture, upscaling;
        int left, top, shown_width, shown_height;
        const char *how, *what;
    } cases[] =
    {
        { 320, 240, 0, 0, PICTURE_WHOLE, 0, 80, 0, 480, 360, "whole, bilinear", "4:3" },
        { 320, 240, 0, 0, PICTURE_WHOLE, 1, 80, 0, 480, 360, "whole, FSR 1.0", "4:3, FSR" },
        { 320, 240, 0, 0, PICTURE_STRETCHED, 0, 0, 0, 640, 360, "stretched, bilinear", "4:3 stretched" },
        { 320, 240, 0, 0, PICTURE_STRETCHED, 1, 0, 0, 640, 360, "stretched, FSR 1.0", "4:3 stretched, FSR" },
        { 320, 240, 0, 0, PICTURE_EDGES, 0, 0, -60, 640, 480, "edges cropped, bilinear", "4:3 cropped" },
        { 320, 240, 0, 0, PICTURE_EDGES, 1, 0, -60, 640, 480, "edges cropped, FSR 1.0", "4:3 cropped, FSR" },
        { 320, 240, 0, 0, PICTURE_OWN_SIZE, 0, 160, 60, 320, 240, "its own size, bilinear", "4:3, its own size" },
        { 300, 170, 0, 0, PICTURE_STRETCHED, 2, 20, 10, 600, 340, "whole, whole steps", "whole pixels" },
        { 512, 384, 0, 0, PICTURE_STRETCHED, 1, 0, 0, 640, 360, "stretched, FSR 1.0", "wider and a little less high" },
        { 480, 480, 0, 0, PICTURE_STRETCHED, 1, 0, 0, 640, 360, "stretched, bilinear", "wider and much less high" },
        { 800, 400, 0, 0, PICTURE_EDGES, 1, -40, 0, 720, 360, "edges cropped, bilinear", "larger than the screen" },
        { 640, 480, 320, 240, PICTURE_OWN_SIZE, 1, 0, -60, 640, 480, "its own size, FSR 1.0", "drawn smaller, its own size" },
        { 640, 480, 320, 240, PICTURE_WHOLE, 2, 160, 60, 320, 240, "whole, whole steps", "drawn smaller, whole pixels" },
    };
    static const signed char moves[][4] = { { -2 }, { 2 }, { 0, -2 }, { 0, 2 }, { 0, 0, -3 }, { 0, 0, 3 }, { 0, 0, 0, -3 }, { 0, 0, 0, 3 } };
    unsigned char *picture = malloc( 4 * 800 * 480 );
    unsigned int c, i, k, with, lit, dark, better, ignored;
    double place[4], moved[4], off, off_moved, near_off, edge, none;
    const unsigned char *shot;
    struct program p;
    char line[64];

    for (c = 0; c < ARRAY_SIZE(cases); c++)
        for (with = 0; with < 2; with++)
        {
            wine_nx_picture_mode = cases[c].picture;
            wine_nx_render_width = cases[c].render_width;
            wine_nx_render_height = cases[c].render_height;
            nx_upscaling_mode = cases[c].upscaling;
            wine_nx_framegen_configure( with ? WINE_NX_FRAMEGEN_LOCKED : WINE_NX_FRAMEGEN_OFF );
            program_open( &p, cases[c].render_width ? cases[c].render_width : cases[c].width,
                          cases[c].render_height ? cases[c].render_height : cases[c].height, VK_FORMAT_B8G8R8A8_UNORM );
            window_width = cases[c].width;
            window_height = cases[c].height;
            p.shift = 100.0;
            program_swapchain( &p, 0 );
            snprintf( line, sizeof(line), "over %dx%d of the %ux%u screen, from %d,%d: ", cases[c].shown_width,
                      cases[c].shown_height, SCREEN_WIDTH, SCREEN_HEIGHT, cases[c].left, cases[c].top );
            expect( logged( line ) && logged( cases[c].how ), "%s: %s%s", cases[c].what, line, cases[c].how );
            for (i = 0; i < (with ? 8 : 4); i++) program_frame( &p, 0.0 );
            record_shots( 1 );
            for (i = 0; i < 4 || shots() < 5; i++) program_frame( &p, 0.0 );
            record_shots( 0 );
            shot = screen.shots[screen.shot_count - 1].pixels;
            scene_draw( &p.extent, p.shift, picture );

            window_place( place );
            for (i = 0; i < 4; i++)
                if (fabs( place[i] - (&cases[c].left)[i] ) > 0.5) break;
            expect( i == 4, "%s: a finger finds it over %.1fx%.1f, from %.1f,%.1f", cases[c].what, place[2], place[3], place[0], place[1] );
            off = apart_from_place( shot, picture, &p.extent, place, &edge, &lit, &dark );
            near_off = 255.0;
            for (k = better = 0; k < ARRAY_SIZE(moves); k++)
            {
                for (i = 0; i < 4; i++) moved[i] = place[i] + moves[k][i];
                off_moved = apart_from_place( shot, picture, &p.extent, moved, &none, &ignored, &ignored );
                better += off_moved < off * 1.15;
                near_off = min( near_off, off_moved );
            }
            expect( off < 4.0 && !better && edge < 4.0 && !lit && !dark, "%s%s: it is shown there: %.2f of 255 off, %.2f and more a "
                    "little beside, %.2f at the screen's edges; %u lit in the bars, %u dark in it", cases[c].what,
                    with ? ", frame generation" : "", off, near_off, edge, lit, dark );
            program_close( &p, 0 );
            expect( told.picture == NX_VULKAN_NONE, "%s: and gone with its swapchain", cases[c].what );
        }
    wine_nx_picture_mode = nx_upscaling_mode = wine_nx_render_width = wine_nx_render_height = 0;
    free( picture );
}

static BOOL white_at( const unsigned char *picture, int x, int y )
{
    const unsigned char *pixels = picture + 4 * (y * SCREEN_WIDTH + x);

    return pixels[0] == 255 && pixels[1] == 255 && pixels[2] == 255;
}

/* What goes over the frames: the keyboard, a see-through one, the magnifier,
 * the hotbar with the cursor. */
static void test_over( void )
{
    struct program p;
    unsigned int i, kind, white, inside, fresh, changed, beside;
    const unsigned char *pixels;
    unsigned char *without = malloc( 4 * SCREEN_WIDTH * SCREEN_HEIGHT );

    wine_nx_framegen_configure( WINE_NX_FRAMEGEN_LOCKED );
    for (kind = 0; kind < 4; kind++)
    {
        /* the magnifier is for a picture of the screen's size */
        program_open( &p, kind == 2 ? SCREEN_WIDTH : WIDTH, kind == 2 ? SCREEN_HEIGHT : HEIGHT, VK_FORMAT_B8G8R8A8_UNORM );
        p.shift = 100.0;
        program_swapchain( &p, 0 );
        expect( loupes == (kind == 2), "%d to magnify", loupes );
        for (i = 0; i < 5; i++) program_frame( &p, 0.0 );
        record_shots( 1 );
        while (shots() < 3) program_frame( &p, 0.0 );
        record_shots( 0 );
        memcpy( without, screen.shots[screen.shot_count - 1].pixels, 4 * SCREEN_WIDTH * SCREEN_HEIGHT );
        panel_clear = kind == 1;
        panel = kind < 2;
        finger = kind == 2;
        bar = kind == 3;
        cursor = kind == 3;
        for (i = 0; i < 5; i++) program_frame( &p, 0.0 );
        record_shots( 1 );
        for (i = 0; i < 6; i++) program_frame( &p, 0.0 );
        /* its picture changes, while it is shown */
        panel += kind < 2;
        bar += kind == 3;
        for (i = 0; i < 4; i++) program_frame( &p, 0.0 );
        record_shots( 0 );
        for (i = fresh = white = changed = beside = 0; i < screen.shot_count; i++)
        {
            if (!screen.shots[i].fresh) continue;
            fresh++;
            pixels = screen.shots[i].pixels + 4 * (250 * SCREEN_WIDTH + 160);
            inside = pixels[0] == 255 && pixels[1] == 255 && pixels[2] == 255;
            pixels = screen.shots[i].pixels + 4 * (190 * SCREEN_WIDTH + 160);
            white += inside && !memcmp( pixels, without + 4 * (190 * SCREEN_WIDTH + 160), 3 );
            changed += apart( screen.shots[i].pixels, without, &inside ) > 0.5;
            beside += white_at( screen.shots[i].pixels, 64, 200 ) && white_at( screen.shots[i].pixels, 263, 259 ) &&
                      white_at( screen.shots[i].pixels, 351, 201 ) &&
                      !memcmp( screen.shots[i].pixels + 4 * (290 * SCREEN_WIDTH + 160), without + 4 * (290 * SCREEN_WIDTH + 160), 3 ) &&
                      !memcmp( screen.shots[i].pixels + 4 * (250 * SCREEN_WIDTH + 270), without + 4 * (250 * SCREEN_WIDTH + 270), 3 );
        }
        if (kind < 2) expect( fresh > 10 && white == fresh, "the keyboard%s is over %u of %u pictures",
                              kind ? ", see-through," : "", white, fresh );
        else if (kind == 3) expect( fresh > 10 && white == fresh && beside == fresh,
                                    "the hotbar and the cursor are over %u and %u of %u pictures", white, beside, fresh );
        else expect( fresh > 10 && changed == fresh, "the magnifier is over %u of %u pictures", changed, fresh );
        expect( !logged( "could not" ), "all of it could be set up" );
        if (kind == 3)
        {
            /* the see-through keyboard takes its place, and gives it back */
            panel = panel_clear = 1;
            for (i = 0; i < 6; i++) program_frame( &p, 0.0 );
            record_shots( 1 );
            while (shots() < 3) program_frame( &p, 0.0 );
            record_shots( 0 );
            expect( white_at( screen.shots[2].pixels, 160, 290 ) && !white_at( screen.shots[2].pixels, 351, 201 ),
                    "the keyboard is there without them" );
            panel = panel_clear = 0;
            for (i = 0; i < 6; i++) program_frame( &p, 0.0 );
            record_shots( 1 );
            while (shots() < 3) program_frame( &p, 0.0 );
            record_shots( 0 );
            expect( white_at( screen.shots[2].pixels, 160, 250 ) && white_at( screen.shots[2].pixels, 351, 201 ) &&
                    !white_at( screen.shots[2].pixels, 160, 290 ), "and they again without it" );
        }
        panel = panel_clear = finger = bar = cursor = 0;
        for (i = 0; i < 6; i++) program_frame( &p, 0.0 );
        record_shots( 1 );
        while (shots() < 3) program_frame( &p, 0.0 );
        record_shots( 0 );
        expect( apart( screen.shots[2].pixels, without, &inside ) < 0.5, "and gone with it" );
        program_close( &p, 0 );
    }
    free( without );
}

/* How far each line of a picture is from what the scanlines make of the one
 * without them, at the most, of 255. */
static unsigned int apart_from_lines( const unsigned char *shot, const unsigned char *without, const struct scanlines *lines,
                                      int linear )
{
    unsigned int x, y, k, worst = 0;

    for (y = 0; y < SCREEN_HEIGHT; y++)
    {
        const double turn = 2.0 * M_PI * (y % (int)lines->period) / lines->period;
        const double bright = fmin( (0.5 - 0.5 * cos( turn )) / lines->top, 1.0 );
        const double by = lines->dark + (lines->light - lines->dark) * bright;

        for (x = 0; x < SCREEN_WIDTH; x++)
            for (k = 0; k < 3; k++)
            {
                double want = without[4 * (y * SCREEN_WIDTH + x) + k] / 255.0;
                unsigned int off;

                if (linear)
                {
                    want = want <= 0.04045 ? want / 12.92 : pow( (want + 0.055) / 1.055, 2.4 );
                    want = fmin( want * by, 1.0 );
                    want = want <= 0.0031308 ? want * 12.92 : 1.055 * pow( want, 1.0 / 2.4 ) - 0.055;
                }
                else want = fmin( want * by, 1.0 );
                off = abs( (int)(want * 255.0 + 0.5) - shot[4 * (y * SCREEN_WIDTH + x) + k] );
                if (off > worst) worst = off;
            }
    }
    return worst;
}

/* Scanlines are the last thing done to a picture, once, whoever shows it: the
 * picture without them with each line multiplied, at the lines of the screen. */
static void test_scanlines( void )
{
    static const struct { uint32_t width, height; VkFormat format; int framegen, lsfg, upscaling; const char *what; } cases[] =
    {
        { SCREEN_WIDTH, SCREEN_HEIGHT, VK_FORMAT_B8G8R8A8_UNORM, 0, 0, 0, "the program's picture" },
        { WIDTH, HEIGHT, VK_FORMAT_B8G8R8A8_UNORM, 0, 0, 1, "after FSR" },
        { SCREEN_WIDTH, SCREEN_HEIGHT, VK_FORMAT_B8G8R8A8_SRGB, 0, 0, 0, "sRGB" },
        { SCREEN_WIDTH, SCREEN_HEIGHT, VK_FORMAT_B8G8R8A8_UNORM, 1, 0, 0, "after frame generation" },
        { WIDTH, HEIGHT, VK_FORMAT_B8G8R8A8_UNORM, 1, 0, 1, "after frame generation and FSR" },
        { WIDTH, HEIGHT, VK_FORMAT_B8G8R8A8_UNORM, 1, 0, 0, "after frame generation and the plain scaler" },
        { SCREEN_WIDTH, SCREEN_HEIGHT, VK_FORMAT_B8G8R8A8_UNORM, 0, 1, 0, "left by LSFG-VK" },
        { SCREEN_WIDTH, SCREEN_HEIGHT, VK_FORMAT_B8G8R8A8_UNORM, 0, 2, 0, "shown by LSFG-VK" },
    };
    unsigned char *without = malloc( 4 * SCREEN_WIDTH * SCREEN_HEIGHT );
    unsigned int c, i, k, most, off, checked;
    struct scanlines lines;
    struct program p;

    for (c = 0; c < ARRAY_SIZE(cases); c++)
    {
        nx_upscaling_mode = cases[c].upscaling;
        lsfg_on = cases[c].lsfg != 0;
        lsfg_takes = cases[c].lsfg == 2;
        wine_nx_framegen_configure( cases[c].framegen ? WINE_NX_FRAMEGEN_LOCKED : WINE_NX_FRAMEGEN_OFF );
        wine_nx_scanlines_configure( 0, 0 );
        program_open( &p, cases[c].width, cases[c].height, cases[c].format );
        p.shift = 100.0;
        program_swapchain( &p, 0 );
        for (i = 0; i < 8; i++) program_frame( &p, 0.0 );
        record_shots( 1 );
        while (shots() < 3) program_frame( &p, 0.0 );
        record_shots( 0 );
        memcpy( without, screen.shots[screen.shot_count - 1].pixels, 4 * SCREEN_WIDTH * SCREEN_HEIGHT );
        expect( !swapchain_of( &p )->nx_scan, "%s: nothing is made for them while they are off", cases[c].what );
        /* changed while the program runs, as Carafe's menu does */
        for (k = 0; k < 4; k++)
        {
            wine_nx_scanlines_configure( k == 3 ? 0 : k + 1, k == 1 );
            for (i = 0; i < 8; i++) program_frame( &p, 0.0 );
            record_shots( 1 );
            for (i = 0; i < 6 || shots() < 6; i++) program_frame( &p, 0.0 );
            record_shots( 0 );
            if (k == 3)
            {
                apart( screen.shots[screen.shot_count - 1].pixels, without, &most );
                expect( most <= 1, "%s: and off again, %u of 255 off", cases[c].what, most );
                break;
            }
            /* a driver's image of sRGB is presented as it is stored */
            expect( scanlines_for( wine_nx_scanlines, SCREEN_HEIGHT, cases[c].format == VK_FORMAT_B8G8R8A8_SRGB, &lines ) &&
                    lines.period == (k == 1 ? 3 : 2), "a dark line every %d", (int)lines.period );
            for (i = checked = most = 0; i < screen.shot_count; i++)
            {
                if (!screen.shots[i].fresh) continue;
                off = apart_from_lines( screen.shots[i].pixels, without, &lines, cases[c].format == VK_FORMAT_B8G8R8A8_SRGB );
                if (off > most) most = off;
                checked++;
            }
            expect( checked >= 3 && most <= 3, "%s, strength %u: %u of 255 off at most in %u pictures", cases[c].what, k + 1,
                    most, checked );
        }
        if (cases[c].lsfg) expect( !!lsfg.taken == lsfg_takes, "%u frames shown by LSFG-VK", lsfg.taken );
        lsfg.taken = 0;
        expect( !logged( "could not" ), "%s: all of it could be set up", cases[c].what );
        expect( !swapchain_of( &p )->nx_scan == !!cases[c].framegen, "%s: no pass of their own with frame generation", cases[c].what );
        /* it goes with a swapchain that has them */
        wine_nx_scanlines_configure( 2, 0 );
        for (i = 0; i < 4; i++) program_frame( &p, 0.0 );
        program_swapchain( &p, 1 );
        for (i = 0; i < 4; i++) program_frame( &p, 4.0 );
        program_close( &p, 0 );
    }
    /* moving, over pictures frame generation made: the lines stay where they are;
     * with motion blur too, which writes the screen's image itself, and with that alone */
    for (k = 0; k < 3; k++)
    {
        wine_nx_framegen_blur_configure( k ? WINE_NX_FRAMEGEN_BLUR_MEDIUM : 0 );
        wine_nx_framegen_configure( k == 2 ? WINE_NX_FRAMEGEN_OFF : WINE_NX_FRAMEGEN_LOCKED );
        wine_nx_scanlines_configure( 3, 0 );
        lsfg_on = lsfg_takes = nx_upscaling_mode = 0;
        program_open( &p, SCREEN_WIDTH, SCREEN_HEIGHT, VK_FORMAT_B8G8R8A8_UNORM );
        program_swapchain( &p, 0 );
        for (i = 0; i < 16; i++) program_frame( &p, 6.0 );
        record_shots( 1 );
        for (i = 0; i < 12; i++) program_frame( &p, 6.0 );
        record_shots( 0 );
        for (i = checked = 0, most = 0; i < screen.shot_count; i++)
        {
            double sum[2] = { 0.0, 0.0 };
            unsigned int n;

            if (!screen.shots[i].fresh) continue;
            for (n = 0; n < SCREEN_WIDTH * SCREEN_HEIGHT; n++) sum[n / SCREEN_WIDTH % 2] += screen.shots[i].pixels[4 * n + 1];
            most += fabs( sum[0] / sum[1] - 0.38 / 1.16 ) < 0.03;
            checked++;
        }
        expect( checked > (k == 2 ? 7 : 12) && most == checked, "in motion %u of %u pictures have them", most, checked );
        expect( wine_nx_framegen_active(), "%s", k == 2 ? "motion blur alone has the frames" : "frame generation has the frames" );
        program_close( &p, 0 );
    }
    wine_nx_framegen_blur_configure( 0 );
    wine_nx_scanlines_configure( 0, 0 );
    free( without );
}

/* How far a picture is from the one without grain, with the grain lines says
 * and its scanlines, at the most, of 255: what tools/scanlines.glsl does. */
static unsigned int apart_from_grain( const unsigned char *shot, const unsigned char *without, const struct scanlines *lines,
                                      unsigned int step )
{
    unsigned int x, y, k, worst = 0;

    for (y = 0; y < SCREEN_HEIGHT; y += step)
    {
        const double bright = lines->period ? fmin( (0.5 - 0.5 * cos( 2.0 * M_PI * (y % (int)lines->period) / lines->period )) / lines->top, 1.0 ) : 0.0;
        const double by = lines->period ? lines->dark + (lines->light - lines->dark) * bright : 1.0;

        for (x = 0; x < SCREEN_WIDTH; x += step)
        {
            const unsigned char *of = without + 4 * (y * SCREEN_WIDTH + x);
            const double l = (0.114 * of[0] + 0.587 * of[1] + 0.299 * of[2]) / 255.0;
            uint32_t n = (x + (y << 12) + ((uint32_t)lines->turn << 22)) * 747796405u + 2891336453u;
            double off;

            n = ((n >> ((n >> 28) + 4)) ^ n) * 277803737u;
            n ^= n >> 22;
            off = ((double)(n >> 16) - (n & 0xffff)) / 65535.0;
            off *= lines->grain * 4.0 * l * (1.0 - l) + lines->least * fmax( fmin( 32.0 * fmin( l, 1.0 - l ), 1.0 ), 0.0 );
            for (k = 0; k < 3; k++)
            {
                const double want = fmin( fmin( fmax( of[k] / 255.0 + off, 0.0 ), 1.0 ) * by, 1.0 );
                const unsigned int far = abs( (int)(want * 255.0 + 0.5) - shot[4 * (y * SCREEN_WIDTH + x) + k] );

                if (far > worst) worst = far;
            }
        }
    }
    return worst;
}

/* From black to white, and a stripe of each: what grain leaves alone. */
static void ramp_draw( unsigned int width, unsigned int height, unsigned char *pixels )
{
    unsigned int x, y;

    for (y = 0; y < height; y++)
        for (x = 0; x < width; x++, pixels += 4)
        {
            pixels[0] = pixels[1] = pixels[2] = y < height / 8 ? 0 : y >= height - height / 8 ? 255 : x * 255 / (width - 1);
            if (y > height / 2 && y < height - height / 8) pixels[2] /= 2;
            pixels[3] = 255;
        }
}

/* Film grain is in every picture the screen shows, another one in each, under
 * the scanlines, and the same whoever writes it. */
static void test_grain( void )
{
    static const struct { uint32_t width, height; VkFormat format; int framegen, blur, lsfg, upscaling; const char *what; } cases[] =
    {
        { SCREEN_WIDTH, SCREEN_HEIGHT, VK_FORMAT_B8G8R8A8_UNORM, 0, 0, 0, 0, "the program's picture" },
        { WIDTH, HEIGHT, VK_FORMAT_B8G8R8A8_UNORM, 0, 0, 0, 1, "after FSR" },
        { SCREEN_WIDTH, SCREEN_HEIGHT, VK_FORMAT_B8G8R8A8_SRGB, 0, 0, 0, 0, "sRGB" },
        { SCREEN_WIDTH, SCREEN_HEIGHT, VK_FORMAT_B8G8R8A8_UNORM, 1, 0, 0, 0, "after frame generation" },
        { SCREEN_WIDTH, SCREEN_HEIGHT, VK_FORMAT_B8G8R8A8_UNORM, 0, 1, 0, 0, "after motion blur alone" },
        { WIDTH, HEIGHT, VK_FORMAT_B8G8R8A8_UNORM, 1, 0, 0, 1, "after frame generation and FSR" },
        { WIDTH, HEIGHT, VK_FORMAT_B8G8R8A8_UNORM, 1, 0, 0, 0, "after frame generation and the plain scaler" },
        { SCREEN_WIDTH, SCREEN_HEIGHT, VK_FORMAT_B8G8R8A8_UNORM, 0, 0, 2, 0, "shown by LSFG-VK" },
    };
    unsigned char *without = malloc( 4 * SCREEN_WIDTH * SCREEN_HEIGHT ), *ramp = malloc( 4 * SCREEN_WIDTH * SCREEN_HEIGHT );
    unsigned int c, i, k, most, off, checked, turn, last, same;
    struct scanlines lines;
    struct program p;

    for (c = 0; c < ARRAY_SIZE(cases); c++)
    {
        nx_upscaling_mode = cases[c].upscaling;
        lsfg_on = cases[c].lsfg != 0;
        lsfg_takes = cases[c].lsfg == 2;
        wine_nx_framegen_configure( cases[c].framegen ? WINE_NX_FRAMEGEN_LOCKED : WINE_NX_FRAMEGEN_OFF );
        wine_nx_framegen_blur_configure( cases[c].blur ? WINE_NX_FRAMEGEN_BLUR_MEDIUM : 0 );
        wine_nx_scanlines_configure( 0, 0 );
        wine_nx_film_grain_configure( 0 );
        ramp_draw( cases[c].width, cases[c].height, ramp );
        drawn_picture = ramp;
        program_open( &p, cases[c].width, cases[c].height, cases[c].format );
        program_swapchain( &p, 0 );
        for (i = 0; i < 8; i++) program_frame( &p, 0.0 );
        record_shots( 1 );
        while (shots() < 3) program_frame( &p, 0.0 );
        record_shots( 0 );
        memcpy( without, screen.shots[screen.shot_count - 1].pixels, 4 * SCREEN_WIDTH * SCREEN_HEIGHT );
        expect( !swapchain_of( &p )->nx_scan, "%s: nothing is made for it while it is off", cases[c].what );
        /* light, strong, medium with scanlines, off */
        for (k = 0; k < 4; k++)
        {
            wine_nx_film_grain_configure( k == 0 ? 1 : k == 1 ? 3 : k == 2 ? 2 : 0 );
            wine_nx_scanlines_configure( k == 2 ? 2 : 0, 0 );
            for (i = 0; i < 8; i++) program_frame( &p, 0.0 );
            record_shots( 1 );
            for (i = 0; i < 6 || shots() < 6; i++) program_frame( &p, 0.0 );
            record_shots( 0 );
            if (k == 3)
            {
                apart( screen.shots[screen.shot_count - 1].pixels, without, &most );
                expect( most <= 1, "%s: and off again, %u of 255 off", cases[c].what, most );
                break;
            }
            last = ~0u;
            for (i = checked = most = same = 0; i < screen.shot_count; i++)
            {
                if (!screen.shots[i].fresh) continue;
                scanlines_for( wine_nx_scanlines, SCREEN_HEIGHT, 0, &lines );
                /* which one it is, by a few of its pixels */
                for (turn = 0; turn < FILM_GRAIN_TURNS; turn++)
                {
                    film_grain_for( wine_nx_film_grain, turn, &lines );
                    if (apart_from_grain( screen.shots[i].pixels, without, &lines, 37 ) <= 2) break;
                }
                off = turn < FILM_GRAIN_TURNS ? apart_from_grain( screen.shots[i].pixels, without, &lines, 1 ) : 255;
                if (off > most) most = off;
                same += turn == last;
                last = turn;
                checked++;
            }
            expect( checked >= 3 && most <= 2 && !same, "%s, %s: %u of 255 off at most in %u pictures, %u like the one before",
                    cases[c].what, k == 0 ? "light" : k == 1 ? "strong" : "medium and scanlines", most, checked, same );
        }
        lsfg.taken = 0;
        expect( !logged( "could not" ), "%s: all of it could be set up", cases[c].what );
        expect( !swapchain_of( &p )->nx_scan == (cases[c].framegen || cases[c].blur),
                "%s: a pass of its own only where nothing else writes the picture", cases[c].what );
        /* it goes with a swapchain that has it */
        wine_nx_film_grain_configure( 2 );
        for (i = 0; i < 4; i++) program_frame( &p, 0.0 );
        program_swapchain( &p, 1 );
        for (i = 0; i < 4; i++) program_frame( &p, 0.0 );
        program_close( &p, 0 );
    }
    /* What it is for: the steps of a slow change of colour go. Seen from afar
     * nothing is brighter or darker for it. */
    {
        double sum = 0.0;
        unsigned int changed = 0, of = 0;

        scanlines_for( 0, SCREEN_HEIGHT, 0, &lines );
        film_grain_for( 1, 5, &lines );
        for (i = 0; i < 1 << 20; i++)
        {
            uint32_t n = (i + (5u << 22)) * 747796405u + 2891336453u;
            double v;

            n = ((n >> ((n >> 28) + 4)) ^ n) * 277803737u;
            n ^= n >> 22;
            v = ((double)(n >> 16) - (n & 0xffff)) / 65535.0;
            sum += v;
            changed += fabs( v * (lines.least + lines.grain * 4.0 * 0.1 * 0.9) ) > 0.5 / 255.0;
            of++;
        }
        expect( fabs( sum / of ) < 0.002, "its mean is %.5f", sum / of );
        expect( changed > of / 2, "light changes %u %% of the pixels at a tenth of the brightness", (unsigned int)(100.0 * changed / of) );
    }
    drawn_picture = NULL;
    lsfg_on = lsfg_takes = nx_upscaling_mode = 0;
    wine_nx_framegen_blur_configure( 0 );
    wine_nx_film_grain_configure( 0 );
    wine_nx_scanlines_configure( 0, 0 );
    free( without );
    free( ramp );
}

/* How far a picture is from the one without the screen's edges and scanlines,
 * with those lines says, at the most, of 255; linear: blended as light. */
static unsigned int apart_from_edges( const unsigned char *shot, const unsigned char *without, const struct scanlines *lines,
                                      int linear )
{
    unsigned int x, y, k, worst = 0;

    for (y = 0; y < SCREEN_HEIGHT; y++)
    {
        const double bright = lines->period ? fmin( (0.5 - 0.5 * cos( 2.0 * M_PI * (y % (int)lines->period) / lines->period )) / lines->top, 1.0 ) : 0.0;
        const double line = lines->period ? lines->dark + (lines->light - lines->dark) * bright : 1.0;
        const double fy = fabs( y + 0.5 - SCREEN_HEIGHT / 2.0 ), dy = fmax( fy - SCREEN_HEIGHT / 2.0 + lines->radius, 0.0 );

        for (x = 0; x < SCREEN_WIDTH; x++)
        {
            const double fx = fabs( x + 0.5 - SCREEN_WIDTH / 2.0 ), dx = fmax( fx - SCREEN_WIDTH / 2.0 + lines->radius, 0.0 );
            const double u = fmax( fx - SCREEN_WIDTH / 2.0 + lines->reach, 0.0 ), v = fmax( fy - SCREEN_HEIGHT / 2.0 + lines->reach, 0.0 );
            double by = 1.0;

            if (lines->reach > 0.0)
                by -= pow( fmin( sqrt( u * u + v * v ) / (sqrt( 2.0 ) * lines->reach - (sqrt( 2.0 ) - 1.0) * lines->radius), 1.0 ), 4.0 );

            if (lines->radius > 0.0) by *= fmin( fmax( 0.5 + lines->radius - sqrt( dx * dx + dy * dy ), 0.0 ), 1.0 );
            for (k = 0; k < 3; k++)
            {
                double want = without[4 * (y * SCREEN_WIDTH + x) + k] / 255.0;
                unsigned int off;

                if (linear)
                {
                    want = want <= 0.04045 ? want / 12.92 : pow( (want + 0.055) / 1.055, 2.4 );
                    want = fmin( want * by * by * line, 1.0 );
                    want = want <= 0.0031308 ? want * 12.92 : 1.055 * pow( want, 1.0 / 2.4 ) - 0.055;
                }
                else want = fmin( want * by * line, 1.0 );
                off = abs( (int)(want * 255.0 + 0.5) - shot[4 * (y * SCREEN_WIDTH + x) + k] );
                if (off > worst) worst = off;
            }
        }
    }
    return worst;
}

/* The vignette and the round corners are the screen's, once, whoever writes the
 * picture into it, alone and with scanlines. */
static void test_edges( void )
{
    static const struct { uint32_t width, height; VkFormat format; int framegen, blur, lsfg, upscaling; const char *what; } cases[] =
    {
        { SCREEN_WIDTH, SCREEN_HEIGHT, VK_FORMAT_B8G8R8A8_UNORM, 0, 0, 0, 0, "the program's picture" },
        { WIDTH, HEIGHT, VK_FORMAT_B8G8R8A8_UNORM, 0, 0, 0, 1, "after FSR" },
        { SCREEN_WIDTH, SCREEN_HEIGHT, VK_FORMAT_B8G8R8A8_SRGB, 0, 0, 0, 0, "sRGB" },
        { SCREEN_WIDTH, SCREEN_HEIGHT, VK_FORMAT_B8G8R8A8_UNORM, 1, 0, 0, 0, "after frame generation" },
        { SCREEN_WIDTH, SCREEN_HEIGHT, VK_FORMAT_B8G8R8A8_UNORM, 0, 1, 0, 0, "after motion blur alone" },
        { WIDTH, HEIGHT, VK_FORMAT_B8G8R8A8_UNORM, 1, 0, 0, 1, "after frame generation and FSR" },
        { WIDTH, HEIGHT, VK_FORMAT_B8G8R8A8_UNORM, 1, 0, 0, 0, "after frame generation and the plain scaler" },
        { SCREEN_WIDTH, SCREEN_HEIGHT, VK_FORMAT_B8G8R8A8_UNORM, 0, 0, 2, 0, "shown by LSFG-VK" },
    };
    /* The picture is white: film grain leaves that alone, and its pass has the edges too. */
    static const struct { int vignette, corners, scanlines, grain; } sets[] =
        { { 2, 0, 0, 0 }, { 0, 1, 0, 0 }, { 3, 3, 1, 0 }, { 1, 2, 0, 1 }, { 0, 0, 0, 0 } };
    unsigned char *without = malloc( 4 * SCREEN_WIDTH * SCREEN_HEIGHT ), *white = malloc( 4 * SCREEN_WIDTH * SCREEN_HEIGHT );
    unsigned int c, i, k, most, off, checked;
    struct scanlines lines;
    struct program p;

    memset( white, 255, 4 * SCREEN_WIDTH * SCREEN_HEIGHT );
    for (c = 0; c < ARRAY_SIZE(cases); c++)
    {
        const int linear = cases[c].format == VK_FORMAT_B8G8R8A8_SRGB;

        nx_upscaling_mode = cases[c].upscaling;
        lsfg_on = cases[c].lsfg != 0;
        lsfg_takes = cases[c].lsfg == 2;
        wine_nx_framegen_configure( cases[c].framegen ? WINE_NX_FRAMEGEN_LOCKED : WINE_NX_FRAMEGEN_OFF );
        wine_nx_framegen_blur_configure( cases[c].blur ? WINE_NX_FRAMEGEN_BLUR_MEDIUM : 0 );
        wine_nx_vignette_configure( 0 );
        wine_nx_round_corners_configure( 0 );
        drawn_picture = white;
        program_open( &p, cases[c].width, cases[c].height, cases[c].format );
        program_swapchain( &p, 0 );
        for (i = 0; i < 8; i++) program_frame( &p, 0.0 );
        record_shots( 1 );
        while (shots() < 3) program_frame( &p, 0.0 );
        record_shots( 0 );
        memcpy( without, screen.shots[screen.shot_count - 1].pixels, 4 * SCREEN_WIDTH * SCREEN_HEIGHT );
        expect( !swapchain_of( &p )->nx_scan, "%s: nothing is made for them while they are off", cases[c].what );
        for (k = 0; k < ARRAY_SIZE(sets); k++)
        {
            wine_nx_vignette_configure( sets[k].vignette );
            wine_nx_round_corners_configure( sets[k].corners );
            wine_nx_scanlines_configure( sets[k].scanlines, 0 );
            wine_nx_film_grain_configure( sets[k].grain );
            for (i = 0; i < 8; i++) program_frame( &p, 0.0 );
            record_shots( 1 );
            for (i = 0; i < 6 || shots() < 6; i++) program_frame( &p, 0.0 );
            record_shots( 0 );
            scanlines_for( wine_nx_scanlines, SCREEN_HEIGHT, linear, &lines );
            screen_edges_for( sets[k].vignette, sets[k].corners, SCREEN_WIDTH, SCREEN_HEIGHT, &lines );
            for (i = checked = most = 0; i < screen.shot_count; i++)
            {
                if (!screen.shots[i].fresh) continue;
                off = apart_from_edges( screen.shots[i].pixels, without, &lines, linear && !sets[k].grain );
                if (off > most) most = off;
                checked++;
            }
            expect( checked >= 3 && most <= 2, "%s, vignette %d, corners %d, scanlines %d, grain %d: %u of 255 off at most in %u pictures",
                    cases[c].what, sets[k].vignette, sets[k].corners, sets[k].scanlines, sets[k].grain, most, checked );
        }
        lsfg.taken = 0;
        expect( !logged( "could not" ), "%s: all of it could be set up", cases[c].what );
        expect( !swapchain_of( &p )->nx_scan == (cases[c].framegen || cases[c].blur),
                "%s: a pass of its own only where nothing else writes the picture", cases[c].what );
        program_close( &p, 0 );
    }
    drawn_picture = NULL;
    lsfg_on = lsfg_takes = nx_upscaling_mode = 0;
    wine_nx_framegen_blur_configure( 0 );
    free( without );
    free( white );
}

/* What needs smoothing: triangles and stripes of every slope and thin lines,
 * each pixel all of one colour or of another, up to the picture's border. */
static void jagged_draw( unsigned int width, unsigned int height, unsigned char *pixels )
{
    unsigned int x, y, i, seed = 7;
    double edges[24][4];

    for (i = 0; i < 24; i++)
    {
        double turn, at;

        seed = seed * 1103515245u + 12345u;
        turn = (seed >> 8) % 6283 / 1000.0;
        seed = seed * 1103515245u + 12345u;
        at = (seed >> 8) % 1000 / 1000.0 - 0.5;
        edges[i][0] = cos( turn );
        edges[i][1] = sin( turn );
        edges[i][2] = at * height * 1.4;
        edges[i][3] = i % 3 ? 1e9 : 1.5 + i % 5;    /* a half plane, or a line this wide */
    }
    for (y = 0; y < height; y++)
        for (x = 0; x < width; x++, pixels += 4)
        {
            unsigned int color = 0x305070;

            for (i = 0; i < 24; i++)
            {
                const double off = (x - width / 2.0) * edges[i][0] + (y - height / 2.0) * edges[i][1] - edges[i][2];

                if (off >= 0.0 && off < edges[i][3]) color ^= 0x231F47 * (i + 1) & 0xF8FCF8;
            }
            pixels[0] = color;
            pixels[1] = color >> 8;
            pixels[2] = color >> 16;
            pixels[3] = 255;
        }
}

int postfx_reference( unsigned char *pixels, int width, int height, int blue_first, int aa, float threshold,
                      int color_edges, int sharpening, int fxaa_preset );
int ao_reference( unsigned char *pixels, const float *depth, int width, int height, int blue_first, int mode, int show,
                  int turned, int values, float far_plane );
int bloom_reference( unsigned char *pixels, int width, int height, int blue_first, int mode );
int look_reference( unsigned char *pixels, const float *depth, int width, int height, int blue_first, int clarity, int turned,
                    float sharpness );
int bump_reference( unsigned char *pixels, const float *depth, int width, int height, int blue_first, int mode, int turned );

/* What the screen shows of picture, still, with the settings as they are. */
static void smooth_shown( unsigned int width, unsigned int height, VkFormat format, const unsigned char *picture, int recreate,
                          unsigned char *shown, unsigned int *apart_most )
{
    struct program p;
    unsigned int i, most;

    drawn_picture = picture;
    program_open( &p, width, height, format );
    program_swapchain( &p, 0 );
    if (recreate)
    {
        for (i = 0; i < 4; i++) program_frame( &p, 0.0 );
        program_swapchain( &p, 1 );
    }
    for (i = 0; i < 8; i++) program_frame( &p, 0.0 );
    record_shots( 1 );
    for (i = 0; i < 4 || shots() < 5; i++) program_frame( &p, 0.0 );
    record_shots( 0 );
    memcpy( shown, screen.shots[screen.shot_count - 1].pixels, 4 * SCREEN_WIDTH * SCREEN_HEIGHT );
    for (i = *apart_most = 0; i < screen.shot_count; i++)
    {
        apart( screen.shots[i].pixels, shown, &most );
        if (screen.shots[i].fresh && most > *apart_most) *apart_most = most;
    }
    if (nx_aa_mode)
    {
        const struct nx_aa *aa = swapchain_of( &p )->nx_aa;

        expect( aa && aa->ready && aa->mode == nx_aa_mode, "it is done, as asked" );
        if (aa && aa->times) expect( aa->costs + aa->cost > 0.0, "and what it costs is counted" );
    }
    else expect( !swapchain_of( &p )->nx_aa, "nothing is made without it" );
    program_close( &p, 0 );
    drawn_picture = NULL;
}

/* FXAA and CMAA2 over the program's picture before all else: what is shown is
 * what would be of a picture that OpenGL's had smoothed before it was drawn. */
static void test_smooth( void )
{
    static const struct
    {
        unsigned int width, height;
        VkFormat format;
        int aa, framegen, lsfg, upscaling, scanlines;
        float threshold;
        int color_edges, sharpening, preset;
        const char *what;
    } cases[] =
    {
        { SCREEN_WIDTH, SCREEN_HEIGHT, VK_FORMAT_B8G8R8A8_UNORM, 1, 0, 0, 0, 0, 0.07f, 0, 0, 12, "FXAA" },
        { SCREEN_WIDTH, SCREEN_HEIGHT, VK_FORMAT_B8G8R8A8_SRGB, 1, 0, 0, 0, 0, 0.07f, 0, 0, 15, "FXAA, sRGB, preset 15" },
        { SCREEN_WIDTH, SCREEN_HEIGHT, VK_FORMAT_B8G8R8A8_UNORM, 2, 0, 0, 0, 0, 0.07f, 0, 0, 12, "CMAA2" },
        { SCREEN_WIDTH, SCREEN_HEIGHT, VK_FORMAT_B8G8R8A8_SRGB, 2, 0, 0, 0, 0, 0.05f, 1, 1, 12, "CMAA2, sRGB, colour, sharp" },
        { WIDTH, HEIGHT, VK_FORMAT_R8G8B8A8_UNORM, 1, 0, 0, 1, 0, 0.07f, 0, 0, 10, "FXAA, red first, then FSR" },
        { 383, 215, VK_FORMAT_R8G8B8A8_SRGB, 2, 0, 0, 0, 0, 0.07f, 0, 0, 12, "CMAA2, an odd size, red first, then scaled" },
        { SCREEN_WIDTH, SCREEN_HEIGHT, VK_FORMAT_B8G8R8A8_UNORM, 1, 1, 0, 0, 0, 0.07f, 0, 0, 13, "FXAA, then frame generation" },
        { WIDTH, HEIGHT, VK_FORMAT_B8G8R8A8_SRGB, 2, 1, 0, 1, 2, 0.10f, 0, 0, 12, "CMAA2, frame generation, FSR and scanlines" },
        { SCREEN_WIDTH, SCREEN_HEIGHT, VK_FORMAT_B8G8R8A8_UNORM, 2, 0, 1, 0, 1, 0.07f, 0, 1, 12, "CMAA2, LSFG-VK and scanlines" },
    };
    unsigned char *jagged = malloc( 4 * SCREEN_WIDTH * SCREEN_HEIGHT ), *smooth = malloc( 4 * SCREEN_WIDTH * SCREEN_HEIGHT );
    unsigned char *shown = malloc( 4 * SCREEN_WIDTH * SCREEN_HEIGHT ), *want = malloc( 4 * SCREEN_WIDTH * SCREEN_HEIGHT );
    unsigned int c, i, most, steady, changed, reference = 1;
    double mean;

    for (c = 0; c < ARRAY_SIZE(cases); c++)
    {
        const unsigned int pixels = cases[c].width * cases[c].height;
        const int blue_first = nx_aa_plain( cases[c].format ) == VK_FORMAT_B8G8R8A8_UNORM;

        nx_upscaling_mode = cases[c].upscaling;
        lsfg_on = lsfg_takes = cases[c].lsfg;
        wine_nx_framegen_configure( cases[c].framegen ? WINE_NX_FRAMEGEN_LOCKED : WINE_NX_FRAMEGEN_OFF );
        wine_nx_scanlines_configure( cases[c].scanlines, 0 );
        jagged_draw( cases[c].width, cases[c].height, jagged );
        wine_nx_vk_aa_configure( cases[c].aa, cases[c].threshold, cases[c].color_edges, cases[c].sharpening, cases[c].preset );
        smooth_shown( cases[c].width, cases[c].height, cases[c].format, jagged, c & 1, shown, &steady );
        expect( steady <= 1, "%s: %u of 255 between its frames", cases[c].what, steady );
        wine_nx_vk_aa_configure( 0, 0, 0, 0, 0 );

        memcpy( smooth, jagged, 4 * pixels );
        if (reference && !postfx_reference( smooth, cases[c].width, cases[c].height, blue_first, cases[c].aa, cases[c].threshold,
                                            cases[c].color_edges, cases[c].sharpening, cases[c].preset ))
        {
            printf( "        no OpenGL here to compare with\n" );
            reference = 0;
        }
        if (!reference) continue;
        for (i = changed = 0; i < pixels; i++) changed += !!memcmp( smooth + 4 * i, jagged + 4 * i, 3 );
        expect( changed > pixels / 100, "%s: OpenGL's changes %u of %u pixels", cases[c].what, changed, pixels );
        smooth_shown( cases[c].width, cases[c].height, cases[c].format, smooth, 0, want, &steady );
        mean = apart( shown, want, &most );
        for (i = changed = 0; i < 4 * SCREEN_WIDTH * SCREEN_HEIGHT; i++) changed += abs( shown[i] - want[i] ) > 2;
        expect( changed <= SCREEN_WIDTH * SCREEN_HEIGHT / 2000 && mean < 0.05,
                "%s: %u of 255 off OpenGL's at most, %.4f on average, %u values more than 2", cases[c].what, most, mean, changed );
    }
    wine_nx_framegen_configure( WINE_NX_FRAMEGEN_OFF );
    wine_nx_scanlines_configure( 0, 0 );
    lsfg_on = lsfg_takes = nx_upscaling_mode = 0;

    /* Without the format for CMAA2's edges FXAA does it; of a format neither
     * knows the picture stays. */
    wine_nx_vk_aa_configure( 2, 0.07f, 0, 0, 12 );
    {
        struct program p;

        program_open( &p, WIDTH, HEIGHT, VK_FORMAT_B8G8R8A8_UNORM );
        nx_aa_no_edge_format = TRUE;
        program_swapchain( &p, 0 );
        for (i = 0; i < 8; i++) program_frame( &p, 4.0 );
        expect( swapchain_of( &p )->nx_aa && swapchain_of( &p )->nx_aa->mode == 1 && logged( "FXAA instead" ),
                "FXAA where CMAA2 cannot be" );
        program_close( &p, 0 );
    }
    wine_nx_vk_aa_configure( 0, 0, 0, 0, 0 );
    free( jagged );
    free( smooth );
    free( shown );
    free( want );
}

/* Things on a floor before a wall, and the sky over that: how near they are,
 * 1 at the near plane, and how that is written. */
static void depth_draw( unsigned int width, unsigned int height, int turned, int flipped, float *values )
{
    static const float boxes[][6] =     /* from and to, in near planes: to the right, up and away */
    {
        { -14.0f, -10.0f, 30.0f, -6.0f, -3.0f, 38.0f }, { -4.0f, -10.0f, 44.0f, 3.0f, 2.0f, 50.0f },
        { 6.0f, -10.0f, 24.0f, 9.0f, -7.0f, 27.0f }, { 9.0f, -10.0f, 26.0f, 16.0f, 0.0f, 40.0f },
        { -40.0f, -10.0f, 60.0f, 40.0f, 14.0f, 61.0f }, { -3.0f, -10.0f, 22.0f, 0.0f, -8.5f, 25.0f },
    };
    unsigned int x, y, i, k;

    for (y = 0; y < height; y++)
        for (x = 0; x < width; x++)
        {
            const float ray[3] = { ((x + 0.5f) / width * 2.0f - 1.0f) * 0.5f * width / height, 0.5f - (y + 0.5f) / height, 1.0f };
            float away = ray[1] < 0.0f ? -10.0f / ray[1] : 1e9f, near;

            for (i = 0; i < ARRAY_SIZE(boxes); i++)
            {
                float from = 1.0f, to = 1e9f;

                for (k = 0; k < 3; k++)
                {
                    const float a = boxes[i][k] / ray[k], b = boxes[i][k + 3] / ray[k];

                    from = max( from, min( a, b ));
                    to = min( to, max( a, b ));
                }
                if (from < to) away = min( away, from );
            }
            near = away < 1000.0f ? 1.0f / away : 0.001f;
            near = (near - 0.001f) / 0.999f;    /* 1000 near planes away is the end */
            values[(flipped ? height - 1 - y : y) * width + x] = turned ? near : 1.0f - near;
        }
}

/* Ambient occlusion over the program's picture before all else, out of the
 * depth buffer it drew with: what is shown is what would be of a picture
 * OpenGL's had darkened before it was drawn. */
static void test_occlusion( void )
{
    static const struct
    {
        unsigned int width, height, larger;     /* the depth buffer, than the picture */
        VkFormat format;
        int mode, show, turned, flipped, framegen, aa, upscaling;
        double mean;
        const char *what;
    } cases[] =
    {
        { SCREEN_WIDTH, SCREEN_HEIGHT, 1, VK_FORMAT_B8G8R8A8_UNORM, 1, 0, 0, 0, 0, 0, 0, 0.05, "low" },
        { SCREEN_WIDTH, SCREEN_HEIGHT, 1, VK_FORMAT_B8G8R8A8_UNORM, 2, 0, 1, 0, 0, 0, 0, 0.05, "medium, 0 far away" },
        { SCREEN_WIDTH, SCREEN_HEIGHT, 1, VK_FORMAT_B8G8R8A8_SRGB, 2, 0, 1, 0, 0, 0, 0, 1.2, "medium, sRGB" },
        { WIDTH, HEIGHT, 2, VK_FORMAT_R8G8B8A8_UNORM, 1, 0, 0, 0, 0, 0, 1, 0.05, "low, a larger buffer, red first, then FSR" },
        { WIDTH, HEIGHT, 1, VK_FORMAT_B8G8R8A8_UNORM, 2, 0, 1, 1, 0, 1, 0, 0.05, "medium, upside down, then FXAA" },
        { SCREEN_WIDTH, SCREEN_HEIGHT, 1, VK_FORMAT_B8G8R8A8_UNORM, 2, 0, 1, 0, 1, 0, 0, 0.05, "medium, then frame generation" },
        { SCREEN_WIDTH, SCREEN_HEIGHT, 1, VK_FORMAT_B8G8R8A8_UNORM, 2, 1, 1, 0, 1, 0, 0, 0.05, "medium, alone" },
        { SCREEN_WIDTH, SCREEN_HEIGHT, 1, VK_FORMAT_B8G8R8A8_UNORM, 1, 2, 0, 0, 0, 0, 0, 0.05, "how far away things are" },
        { SCREEN_WIDTH, SCREEN_HEIGHT, 1, VK_FORMAT_B8G8R8A8_UNORM, 3, 0, 1, 0, 0, 0, 0, 0.05, "high" },
        { WIDTH, HEIGHT, 1, VK_FORMAT_R8G8B8A8_UNORM, 3, 1, 0, 0, 0, 0, 1, 0.05, "high, alone, red first, then FSR" },
        { SCREEN_WIDTH, SCREEN_HEIGHT, 1, VK_FORMAT_B8G8R8A8_UNORM, 4, 0, 0, 0, 0, 0, 0, 0.05, "ultra" },
    };
    const unsigned int bytes = 4 * SCREEN_WIDTH * SCREEN_HEIGHT;
    unsigned char *picture = malloc( bytes ), *darker = malloc( bytes ), *shown = malloc( bytes ), *want = malloc( bytes );
    float *depth = malloc( bytes ), *larger = malloc( 4 * bytes );
    unsigned int c, i, x, y, most, steady, changed, reference = 1;
    struct program p;
    double mean;

    for (c = 0; c < ARRAY_SIZE(cases); c++)
    {
        const unsigned int width = cases[c].width, height = cases[c].height, pixels = width * height, by = cases[c].larger;
        const VkExtent2D extent = { width, height };

        scene_draw( &extent, 0.0, picture );
        for (i = 0; i < 4 * pixels; i++) picture[i] = picture[i] * 3 / 4 + 20;
        depth_draw( width, height, cases[c].turned, cases[c].flipped, depth );
        for (y = 0; y < height * by; y++)
            for (x = 0; x < width * by; x++) larger[y * width * by + x] = depth[y / by * width + x / by];
        drawn_depth = larger;
        drawn_depth_extent.width = width * by;
        drawn_depth_extent.height = height * by;
        nx_upscaling_mode = cases[c].upscaling;
        wine_nx_framegen_configure( cases[c].framegen ? WINE_NX_FRAMEGEN_LOCKED : WINE_NX_FRAMEGEN_OFF );
        wine_nx_framegen_depth_configure( cases[c].framegen );
        wine_nx_framegen_depth_adjust( WINE_NX_DEPTH_FLIP, cases[c].flipped ? 2 : 0 );
        wine_nx_vk_aa_configure( cases[c].aa, 0.07f, 0, 0, 12 );
        wine_nx_ambient_occlusion = cases[c].mode;
        /* the distance through the depth buffer's own view, which is for this one without frame generation */
        wine_nx_ambient_occlusion_view = cases[c].show == 2 ? 0 : cases[c].show;
        wine_nx_framegen_depth_adjust( WINE_NX_DEPTH_VIEW, cases[c].show == 2 );
        smooth_shown( width, height, cases[c].format, picture, c & 1, shown, &steady );
        expect( steady <= 1, "%s: %u of 255 between its frames", cases[c].what, steady );
        expect( logged( "ambient occlusion (" ), "%s: and it is said", cases[c].what );
        wine_nx_ambient_occlusion = wine_nx_ambient_occlusion_view = 0;
        wine_nx_framegen_depth_adjust( WINE_NX_DEPTH_VIEW, 0 );
        drawn_depth = NULL;

        memcpy( darker, picture, 4 * pixels );
        if (cases[c].flipped) depth_draw( width, height, cases[c].turned, 0, depth );
        if (reference && !ao_reference( darker, depth, width, height, nx_aa_plain( cases[c].format ) == VK_FORMAT_B8G8R8A8_UNORM,
                                        cases[c].mode, cases[c].show, cases[c].turned, 0, 0.0f ))
        {
            printf( "        no OpenGL here to compare with\n" );
            reference = 0;
        }
        if (!reference) continue;
        for (i = changed = 0; i < pixels; i++) changed += abs( darker[4 * i + 1] - picture[4 * i + 1] ) > 6;
        expect( changed > pixels / 30, "%s: OpenGL's changes %u of %u pixels", cases[c].what, changed, pixels );
        smooth_shown( width, height, cases[c].format, darker, 0, want, &steady );
        mean = apart( shown, want, &most );
        for (i = changed = 0; i < bytes; i++) changed += abs( shown[i] - want[i] ) > (cases[c].mean > 1.0 ? 12 : 2);
        expect( changed <= SCREEN_WIDTH * SCREEN_HEIGHT / 1000 && mean < cases[c].mean,
                "%s: %u of 255 off OpenGL's at most, %.4f on average, %u values more than a few", cases[c].what, most, mean, changed );
    }
    wine_nx_framegen_configure( WINE_NX_FRAMEGEN_OFF );
    wine_nx_framegen_depth_configure( 0 );
    wine_nx_framegen_depth_adjust( WINE_NX_DEPTH_FLIP, 0 );
    wine_nx_vk_aa_configure( 0, 0, 0, 0, 0 );
    nx_upscaling_mode = 0;

    /* Off and on again while it runs, and the depth buffer goes and comes. */
    depth_draw( WIDTH, HEIGHT, 1, 0, depth );
    drawn_depth = depth;
    drawn_depth_extent.width = WIDTH;
    drawn_depth_extent.height = HEIGHT;
    surface_extent = drawn_depth_extent;
    wine_nx_ambient_occlusion = GL_AO_MEDIUM;
    program_open( &p, WIDTH, HEIGHT, VK_FORMAT_B8G8R8A8_UNORM );
    program_swapchain( &p, 0 );
    for (i = 0; i < 8; i++)
    {
        const struct wine_nx_framegen_depth none = {0};
        struct wine_nx_framegen_depth last;
        unsigned int before = p.frames;

        wine_nx_ambient_occlusion = i == 1 ? GL_AO_OFF : i > 4 ? (i & 1 ? GL_AO_HIGH : GL_AO_ULTRA) : i & 1 ? GL_AO_LOW : GL_AO_MEDIUM;
        if (i == 3) program_depth_close( &p );
        if (i == 4) program_depth_open( &p );
        while (p.frames < before + 8) program_frame( &p, 0.0 );
        /* the answer of the last frame's is there until the next */
        last = none;
        if (i != 1)
        {
            const int found = wine_nx_framegen_depth_begin( driver.device, WIDTH, HEIGHT, -1, &last );

            wine_nx_framegen_depth_end( VK_NULL_HANDLE );
            expect( found == (i != 3) && (!found || (last.image == p.depth.image && last.turned && !last.coarse)),
                    "step %u: a depth buffer %s", i, found ? "is found" : "is not found" );
        }
    }
    expect( swapchain_of( &p )->nx_ao && !swapchain_of( &p )->nx_ao->failed && !p.recreated, "all with one swapchain" );
    program_close( &p, 0 );
    drawn_depth = NULL;
    wine_nx_ambient_occlusion = 0;
    free( picture );
    free( darker );
    free( shown );
    free( want );
    free( depth );
    free( larger );
}

/* Bloom over the program's picture: what is shown is what would be of a picture
 * that OpenGL's shone over before it was drawn. */
static void test_bloom( void )
{
    static const struct
    {
        unsigned int width, height;
        VkFormat format;
        int mode, framegen, aa, upscaling;
        double mean;
        const char *what;
    } cases[] =
    {
        { SCREEN_WIDTH, SCREEN_HEIGHT, VK_FORMAT_B8G8R8A8_UNORM, 1, 0, 0, 0, 0.1, "light" },
        { SCREEN_WIDTH, SCREEN_HEIGHT, VK_FORMAT_B8G8R8A8_UNORM, 3, 0, 0, 0, 0.1, "strong" },
        { SCREEN_WIDTH, SCREEN_HEIGHT, VK_FORMAT_B8G8R8A8_SRGB, 2, 0, 0, 0, 1.5, "medium, sRGB" },
        { WIDTH, HEIGHT, VK_FORMAT_R8G8B8A8_UNORM, 2, 0, 0, 1, 0.1, "medium, red first, then FSR" },
        { SCREEN_WIDTH, SCREEN_HEIGHT, VK_FORMAT_B8G8R8A8_UNORM, 3, 1, 1, 0, 0.1, "strong, then FXAA and frame generation" },
    };
    const unsigned int bytes = 4 * SCREEN_WIDTH * SCREEN_HEIGHT;
    unsigned char *picture = malloc( bytes ), *shining = malloc( bytes ), *shown = malloc( bytes ), *want = malloc( bytes );
    unsigned int c, i, x, y, most, steady, changed, reference = 1;
    struct program p;
    double mean;

    for (c = 0; c < ARRAY_SIZE(cases); c++)
    {
        const unsigned int width = cases[c].width, height = cases[c].height, pixels = width * height;
        const VkExtent2D extent = { width, height };

        /* A dark scene with two lamps, a white one and one with a colour. */
        scene_draw( &extent, 0.0, picture );
        for (i = 0; i < 4 * pixels; i++) picture[i] = picture[i] / 3;
        for (y = height / 4; y < height / 4 + 30; y++)
            for (x = 0; x < 50; x++)
            {
                memset( picture + 4 * (y * width + width / 5 + x), 255, 3 );
                picture[4 * (y * width + width / 2 + x) + 1] = 250;
            }
        nx_upscaling_mode = cases[c].upscaling;
        wine_nx_framegen_configure( cases[c].framegen ? WINE_NX_FRAMEGEN_LOCKED : WINE_NX_FRAMEGEN_OFF );
        wine_nx_vk_aa_configure( cases[c].aa, 0.07f, 0, 0, 12 );
        wine_nx_bloom = cases[c].mode;
        smooth_shown( width, height, cases[c].format, picture, c & 1, shown, &steady );
        expect( steady <= 1, "%s: %u of 255 between its frames", cases[c].what, steady );
        expect( logged( "bloom (" ), "%s: and it is said", cases[c].what );
        wine_nx_bloom = 0;

        memcpy( shining, picture, 4 * pixels );
        if (reference && !bloom_reference( shining, width, height, nx_aa_plain( cases[c].format ) == VK_FORMAT_B8G8R8A8_UNORM,
                                           cases[c].mode ))
        {
            printf( "        no OpenGL here to compare with\n" );
            reference = 0;
        }
        if (!reference) continue;
        for (i = changed = 0; i < pixels; i++) changed += shining[4 * i + 1] > picture[4 * i + 1] + 4;
        expect( changed > pixels / 50, "%s: OpenGL's changes %u of %u pixels", cases[c].what, changed, pixels );
        smooth_shown( width, height, cases[c].format, shining, 0, want, &steady );
        mean = apart( shown, want, &most );
        expect( most <= (cases[c].mean > 1.0 ? 16 : 4) && mean < cases[c].mean, "%s: %u of 255 off OpenGL's at most, %.4f on average",
                cases[c].what, most, mean );
    }
    wine_nx_framegen_configure( WINE_NX_FRAMEGEN_OFF );
    wine_nx_vk_aa_configure( 0, 0, 0, 0, 0 );
    nx_upscaling_mode = 0;

    /* On in a program that began without it, off, and another one. */
    surface_extent = (VkExtent2D){ WIDTH, HEIGHT };
    program_open( &p, WIDTH, HEIGHT, VK_FORMAT_B8G8R8A8_UNORM );
    program_swapchain( &p, 0 );
    for (i = 0; i < 4; i++)
    {
        const unsigned int before = p.frames;

        wine_nx_bloom = (3 * i) % 4;
        while (p.frames < before + 8) program_frame( &p, 0.0 );
        expect( !swapchain_of( &p )->nx_bloom == !i, "step %u: it is made when it is turned on", i );
    }
    expect( !swapchain_of( &p )->nx_bloom->failed && !p.recreated, "all with one swapchain" );
    program_close( &p, 0 );
    wine_nx_bloom = 0;
    free( picture );
    free( shining );
    free( shown );
    free( want );
}

/* The frame rate counter, when DXVK's is on: the program's rate and the one
 * shown over each picture, and nothing else of the picture is another. */
static void test_counter( void )
{
    unsigned char *without = malloc( 4 * SCREEN_WIDTH * SCREEN_HEIGHT );
    unsigned int i, kind, x, y, rate, shown, fresh, right, single, off, least, most;
    const unsigned int lines = (8 + WINE_NX_FPS_H) * SCREEN_HEIGHT / 720 + 1;
    const unsigned int columns = (8 + WINE_NX_FPS_W) * SCREEN_HEIGHT / 720 + 1;
    struct program p;
    double times[256];

    for (kind = 0; kind < 2; kind++)
    {
        /* scaled to the screen, and of its size */
        wine_nx_framegen_configure( WINE_NX_FRAMEGEN_LOCKED );
        program_open( &p, kind ? SCREEN_WIDTH : WIDTH, kind ? SCREEN_HEIGHT : HEIGHT, VK_FORMAT_B8G8R8A8_UNORM );
        p.shift = 100.0;
        program_swapchain( &p, 0 );
        for (i = 0; i < 26; i++) program_frame( &p, 0.0 );
        record_shots( 1 );
        while (shots() < 3) program_frame( &p, 0.0 );
        record_shots( 0 );
        memcpy( without, screen.shots[2].pixels, 4 * SCREEN_WIDTH * SCREEN_HEIGHT );
        expect( !read_counter( without, &rate, &shown ), "no counter without the setting" );
        program_close( &p, 0 );

        wine_nx_fps_counter = 1;
        program_open( &p, kind ? SCREEN_WIDTH : WIDTH, kind ? SCREEN_HEIGHT : HEIGHT, VK_FORMAT_B8G8R8A8_UNORM );
        p.shift = 100.0;
        program_swapchain( &p, 0 );
        for (i = 0; i < 26; i++) program_frame( &p, 0.0 );
        record_shots( 1 );
        while (shots() < 24) program_frame( &p, 0.0 );
        record_shots( 0 );
        for (i = fresh = right = off = 0; i < screen.shot_count; i++)
        {
            const unsigned char *pixels = screen.shots[i].pixels;

            if (!screen.shots[i].fresh) continue;
            fresh++;
            right += read_counter( pixels, &rate, &shown ) && rate >= 8 && rate <= 11 && shown >= 16 && shown <= 22;
            for (y = 0; y < SCREEN_HEIGHT; y++)
                for (x = 0; x < SCREEN_WIDTH; x++)
                    if ((y > lines || x + columns < SCREEN_WIDTH) &&
                        memcmp( pixels + 4 * (y * SCREEN_WIDTH + x), without + 4 * (y * SCREEN_WIDTH + x), 3 )) off++;
        }
        expect( fresh > 16 && right == fresh, "the counter is right on %u of %u pictures, %u/%u on the last", right, fresh,
                rate, shown );
        expect( !off, "%u pixels beside it are other ones", off );
        /* and the one number while no frames are made, what a second of those
         * frames had */
        wine_nx_framegen_configure( WINE_NX_FRAMEGEN_OFF );
        for (i = single = 0; i < ARRAY_SIZE(times) && (!single || shots() < 4); i++)
        {
            times[i] = wine_nx_framegen_now();
            if (!single && times[i] - times[0] > 2200.0) record_shots( single = 1 );
            sleep_ms( 20.0 );   /* as fast as it can it has more than read_counter reads */
            program_frame( &p, 0.0 );
        }
        record_shots( 0 );
        for (y = 0, least = ~0u, most = 0; times[i - 1] - times[y] >= 1000.0; y++)
        {
            for (x = y; times[x] - times[y] < 1000.0; x++) ;
            least = min( least, x - y );
            most = max( most, x - y );
        }
        single = read_counter( screen.shots[3].pixels, &rate, &shown );
        expect( single && !shown && rate + 1 >= least && rate <= most + 1, "%u and %u with it off, for %u to %u",
                rate, shown, least, most );
        program_close( &p, 0 );
        wine_nx_fps_counter = 0;
    }
    free( without );
}

static int displacing;

static void *displace_thread( void *arg )
{
    while (__atomic_load_n( &displacing, __ATOMIC_ACQUIRE ))
    {
        sleep_ms( 130.0 );
        wine_nx_vk_displace_screen();
    }
    return NULL;
}

/* A window drawn with GDI takes the screen from the swapchain, again and
 * again: the program is told, makes another, and all its fences signal. */
static void test_displaced( void )
{
    struct program p;
    pthread_t thread;
    unsigned int i, kind;

    for (kind = 0; kind < 4; kind++)
    {
        /* With frame generation, and without, in the screen's own images. */
        const int framegen = kind < 2, old = kind & 1;

        wine_nx_framegen_configure( framegen ? WINE_NX_FRAMEGEN_ADAPTIVE : WINE_NX_FRAMEGEN_OFF );
        program_open( &p, framegen ? WIDTH : SCREEN_WIDTH, framegen ? HEIGHT : SCREEN_HEIGHT, VK_FORMAT_B8G8R8A8_UNORM );
        p.plain_old = old;
        program_swapchain( &p, 0 );
        panel = 1;          /* what goes over the frames goes with them */
        for (i = 0; i < 4; i++) program_frame( &p, 6.0 );
        driver.released = 0;
        displacing = 1;
        pthread_create( &thread, NULL, displace_thread, NULL );
        for (i = 0; i < 24; i++) program_frame( &p, 6.0 );
        __atomic_store_n( &displacing, 0, __ATOMIC_RELEASE );
        pthread_join( thread, NULL );
        panel = 0;
        for (i = 0; i < 8; i++) program_frame( &p, 6.0 );
        expect( p.recreated >= 3, "the swapchain was taken and made again %u times%s", p.recreated,
                old ? ", with the old one" : "" );
        expect( !swapchain_of( &p )->nx_framegen == !framegen && !wine_nx_framegen_active() == !framegen,
                "with%s frame generation each time", framegen ? "" : "out" );
        expect( !driver.released && !driver.refused_creates, "no image of the program's was given to the screen" );
        /* and one taken for good, that the program never hears of */
        wine_nx_vk_displace_screen();
        program_close( &p, 0 );
    }
}

/* The images of one that was taken are the program's still, the screen's own
 * among them, until it destroys the swapchain: it may ask for them only now,
 * have one acquired that it draws in next, and the GPU may be at one. */
static void test_taken( void )
{
    static const struct { unsigned int width, height; int aa, upscaling; const char *what; } cases[] =
    {
        { SCREEN_WIDTH, SCREEN_HEIGHT, 0, 0, "the screen's size" }, { SCREEN_WIDTH, SCREEN_HEIGHT, 1, 0, "smoothed" },
        { WIDTH, HEIGHT, 0, 0, "scaled" }, { WIDTH, HEIGHT, 2, 1, "smoothed and scaled" },
    };
    struct program p;
    unsigned int c, i, drawn;
    VkImage images[8];
    uint32_t count;
    VkResult res;

    wine_nx_framegen_configure( WINE_NX_FRAMEGEN_OFF );
    for (c = 0; c < ARRAY_SIZE(cases); c++)
    {
        nx_upscaling_mode = cases[c].upscaling;
        wine_nx_vk_aa_configure( cases[c].aa, 0.07f, 0, 0, 12 );
        program_open( &p, cases[c].width, cases[c].height, VK_FORMAT_B8G8R8A8_UNORM );
        p.plain_old = c & 1;
        panel = 1;
        driver.released = 0;
        program_swapchain( &p, 0 );
        wine_nx_vk_displace_screen();
        count = 0;
        CHECK( vk->p_vkGetSwapchainImagesKHR( &p.made.device, p.swapchain, &count, NULL ) );
        expect( count == p.image_count, "%s: %u images of %u", cases[c].what, count, p.image_count );
        CHECK( vk->p_vkGetSwapchainImagesKHR( &p.made.device, p.swapchain, &count, images ) );
        expect( !memcmp( images, p.images, count * sizeof(*images) ), "%s: which are the same", cases[c].what );
        for (i = 0; i < 4; i++) program_frame( &p, 6.0 );
        expect( p.recreated == 1, "%s: made again %u times", cases[c].what, p.recreated );
        for (drawn = 0; drawn < 2; drawn++)
        {
            CHECK( program_acquire( &p ) );
            if (drawn) program_draw( &p );
            wine_nx_vk_displace_screen();
            expect( driver.swapchains == 1 && !screen.windows[0].owner && !loupes, "%s: the window is free, %u swapchains",
                    cases[c].what, driver.swapchains );
            if (!drawn) program_draw( &p );
            res = program_present( &p );
            expect( res == VK_ERROR_OUT_OF_DATE_KHR, "%s: a present answers %d", cases[c].what, res );
            for (i = 0; i < 4; i++) program_frame( &p, 6.0 );
            expect( p.recreated == 2 + drawn && loupes == (cases[c].width == SCREEN_WIDTH), "%s: made again %u times",
                    cases[c].what, p.recreated );
        }
        expect( !driver.released && !driver.refused_creates, "%s: no image was given back", cases[c].what );
        panel = 0;
        wine_nx_vk_displace_screen();
        program_close( &p, 0 );
    }
    nx_upscaling_mode = 0;
    wine_nx_vk_aa_configure( 0, 0, 0, 0, 0 );
}

/* One that cannot be made, whichever part of it: the program hears of it, there
 * is nothing left of it, and the next is as good as any. */
static void test_unmade( void )
{
    VkSwapchainCreateInfoKHR info = { .sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR };
    struct program p;
    unsigned int i, failed;
    VkSwapchainKHR made;
    VkResult res;

    wine_nx_framegen_configure( WINE_NX_FRAMEGEN_OFF );
    for (nx_upscaling_mode = 0; nx_upscaling_mode < 2; nx_upscaling_mode++)
    {
        program_open( &p, WIDTH, HEIGHT, VK_FORMAT_B8G8R8A8_UNORM );
        info.surface = p.surfaces[0];
        info.minImageCount = 3;
        info.imageFormat = p.format;
        info.imageExtent = p.extent;
        info.imageArrayLayers = 1;
        info.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        info.preTransform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
        info.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
        info.presentMode = VK_PRESENT_MODE_FIFO_KHR;
        for (failed = 0; ; failed++)
        {
            driver.fail_making = failed + 1;
            made = VK_NULL_HANDLE;
            res = vk->p_vkCreateSwapchainKHR( &p.made.device, &info, NULL, &made );
            if (!res) break;
            expect( res == VK_ERROR_OUT_OF_DEVICE_MEMORY && !driver.fail_making && !made && !driver.swapchains &&
                    !screen.windows[0].owner && !nx_screen_swapchain && !nx_screen_swapchains,
                    "without its part %u: %d, %u swapchains", failed, res, driver.swapchains );
        }
        driver.fail_making = 0;
        expect( failed > (nx_upscaling_mode ? 30 : 20), "%u parts", failed );
        vk->p_vkDestroySwapchainKHR( &p.made.device, made, NULL );
        program_swapchain( &p, 0 );
        for (i = 0; i < 4; i++) program_frame( &p, 6.0 );
        expect( !p.recreated && !driver.refused_creates, "the next one shows its frames" );
        program_close( &p, 0 );
    }
    nx_upscaling_mode = 0;
}

static int waiting;
static unsigned int waits;

static void *wait_thread( void *arg )
{
    struct program *p = arg;

    while (__atomic_load_n( &waiting, __ATOMIC_ACQUIRE ))
    {
        /* The program's own queue is its to keep quiet meanwhile. */
        pthread_mutex_lock( &p->lock );
        CHECK( p->device->p_vkDeviceWaitIdle( p->device->host.device ) );
        pthread_mutex_unlock( &p->lock );
        waits++;
        sleep_ms( 3.0 );
    }
    return NULL;
}

/* The device's functions that would reach frame generation's queue or images:
 * a wait for the device from another thread, images given back. */
static void test_device( void )
{
    VkReleaseSwapchainImagesInfoKHR release = { .sType = VK_STRUCTURE_TYPE_RELEASE_SWAPCHAIN_IMAGES_INFO_KHR };
    VkSemaphoreCreateInfo semaphore_info = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
    VkAcquireNextImageInfoKHR acquire = { .sType = VK_STRUCTURE_TYPE_ACQUIRE_NEXT_IMAGE_INFO_KHR };
    VkFenceCreateInfo fence_info = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    VkSemaphore semaphore;
    VkFence fence, host_fence;
    struct program p;
    pthread_t thread;
    uint32_t taken[8], count, i, again;
    VkResult res;

    wine_nx_framegen_configure( WINE_NX_FRAMEGEN_LOCKED );
    program_open( &p, WIDTH, HEIGHT, VK_FORMAT_B8G8R8A8_UNORM );
    program_swapchain( &p, 0 );
    waiting = 1;
    waits = 0;
    pthread_create( &thread, NULL, wait_thread, &p );
    for (i = 0; i < 30; i++) program_frame( &p, 6.0 );
    __atomic_store_n( &waiting, 0, __ATOMIC_RELEASE );
    pthread_join( thread, NULL );
    expect( waits > 20 && !p.recreated, "the device waited for %u times meanwhile", waits );
    /* As many images as Vulkan has a program acquire at once, and back. */
    CHECK( vk->p_vkCreateFence( &p.made.device, &fence_info, NULL, &fence ) );
    CHECK( vk->p_vkCreateSemaphore( &p.made.device, &semaphore_info, NULL, &semaphore ) );
    host_fence = vulkan_fence_from_handle( fence )->host.fence;
    acquire.swapchain = p.swapchain;
    acquire.timeout = 2000000000ull;
    acquire.fence = fence;
    acquire.deviceMask = 1;
    for (count = 0; count < p.image_count - 3 + 1; count++)
    {
        CHECK( vk->p_vkAcquireNextImage2KHR( &p.made.device, &acquire, &taken[count] ) );
        CHECK( p.device->p_vkWaitForFences( p.device->host.device, 1, &host_fence, VK_TRUE, 2000000000ull ) );
        CHECK( p.device->p_vkResetFences( p.device->host.device, 1, &host_fence ) );
    }
    /* the rest are frames that are shown, or made from */
    acquire.timeout = 0;
    while (!(res = vk->p_vkAcquireNextImage2KHR( &p.made.device, &acquire, &taken[count] )))
    {
        CHECK( p.device->p_vkWaitForFences( p.device->host.device, 1, &host_fence, VK_TRUE, 2000000000ull ) );
        CHECK( p.device->p_vkResetFences( p.device->host.device, 1, &host_fence ) );
        count++;
    }
    expect( res == VK_NOT_READY && count < p.image_count, "none left after %u of %u: %d", count, p.image_count, res );
    driver.released = 0;
    release.swapchain = swapchain_of( &p )->obj.host.swapchain;     /* which the thunks have done */
    release.imageIndexCount = 1;
    release.pImageIndices = &taken[3];
    CHECK( p.device->p_vkReleaseSwapchainImagesEXT( p.device->host.device, &release ) );
    acquire.timeout = 2000000000ull;
    CHECK( vk->p_vkAcquireNextImage2KHR( &p.made.device, &acquire, &again ) );
    CHECK( p.device->p_vkWaitForFences( p.device->host.device, 1, &host_fence, VK_TRUE, 2000000000ull ) );
    expect( again == taken[3] && !driver.released, "one given back is the program's again" );
    release.imageIndexCount = count;
    release.pImageIndices = taken;
    CHECK( p.device->p_vkReleaseSwapchainImagesKHR( p.device->host.device, &release ) );
    for (i = 0; i < 8; i++) program_frame( &p, 6.0 );
    expect( !p.recreated, "and the frames go on" );
    vk->p_vkDestroyFence( &p.made.device, fence, NULL );
    vk->p_vkDestroySemaphore( &p.made.device, semaphore, NULL );
    program_close( &p, 0 );
}

/* What it cannot do goes as if it were off, and the log says why. */
static void test_refused( void )
{
    VkSwapchainPresentFenceInfoKHR fences = { .sType = VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_FENCE_INFO_KHR };
    VkPresentInfoKHR present = { .sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR, .pNext = &fences };
    VkResult res, results[2] = { VK_SUCCESS, VK_SUCCESS };
    VkSwapchainKHR swapchains[2], first;
    VkSurfaceKHR surface;
    uint32_t images[2] = { 0, 0 };
    VkFence host_fences[2];
    VkSemaphore wait;
    struct program p;
    unsigned int i, t;

    wine_nx_framegen_configure( WINE_NX_FRAMEGEN_LOCKED );

    /* The driver has no queue more. */
    driver.no_more_queues = 1;
    program_open( &p, WIDTH, HEIGHT, VK_FORMAT_B8G8R8A8_UNORM );
    driver.no_more_queues = 0;
    expect( driver.queue_count == 1 && list_empty( &nx_framegen_devices ), "a device without the queue is made all the same" );
    program_swapchain( &p, 0 );
    expect( !swapchain_of( &p )->nx_framegen, "and does without" );
    for (i = 0; i < 6; i++) program_frame( &p, 6.0 );
    program_close( &p, 0 );

    /* Too small, or in a way of its own. */
    program_open( &p, 256, 144, VK_FORMAT_B8G8R8A8_UNORM );
    program_swapchain( &p, 0 );
    expect( !swapchain_of( &p )->nx_framegen && logged( "256x144" ) && logged( "its size" ), "not for one of 256x144" );
    for (i = 0; i < 6; i++) program_frame( &p, 6.0 );
    program_close( &p, 0 );

    /* Its images cannot be made, neither the first nor one in the middle: that
     * swapchain goes without, and the next one with it again. */
    program_open( &p, WIDTH, HEIGHT, VK_FORMAT_B8G8R8A8_UNORM );
    p.plain_old = 1;
    program_swapchain( &p, 0 );
    for (i = 0; i < 4; i++) program_frame( &p, 6.0 );
    for (t = 1; t < 20; t += 12)
    {
        driver.fail_images = t;
        program_swapchain( &p, 1 );
        expect( !driver.fail_images && !swapchain_of( &p )->nx_framegen && !driver.refused_creates,
                "without its image %u: a plain swapchain", t );
        for (i = 0; i < 5; i++) program_frame( &p, 6.0 );
        program_swapchain( &p, 1 );
        expect( swapchain_of( &p )->nx_framegen != NULL, "and the next with it" );
        for (i = 0; i < 5; i++) program_frame( &p, 6.0 );
    }
    expect( !p.recreated, "no frame of any was refused" );

    /* The driver cannot make the screen's: the program hears of it. */
    {
        VkSwapchainCreateInfoKHR info = { .sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR };

        info.surface = p.surfaces[0];
        info.minImageCount = 3;
        info.imageFormat = p.format;
        info.imageExtent = p.extent;
        info.imageArrayLayers = 1;
        info.imageUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        info.preTransform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
        info.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
        info.presentMode = VK_PRESENT_MODE_FIFO_KHR;
        info.oldSwapchain = p.swapchain;
        driver.fail_create = VK_ERROR_OUT_OF_HOST_MEMORY;
        first = VK_NULL_HANDLE;
        res = vk->p_vkCreateSwapchainKHR( &p.made.device, &info, NULL, &first );
        expect( res == VK_ERROR_OUT_OF_HOST_MEMORY, "one that cannot be made: %d", res );
        /* whose old one is over in any case */
        program_frame( &p, 6.0 );
        expect( p.recreated == 1 && swapchain_of( &p )->nx_framegen, "the old one is out of date then" );
    }

    /* The third that goes wrong is the last it is tried for. */
    driver.fail_images = 5;
    program_swapchain( &p, 1 );
    expect( !driver.fail_images && !swapchain_of( &p )->nx_framegen, "without its image 5" );
    program_swapchain( &p, 1 );
    expect( !swapchain_of( &p )->nx_framegen, "and not for the next either" );
    for (i = 0; i < 5; i++) program_frame( &p, 6.0 );
    expect( p.recreated == 1 && !driver.refused_creates, "the frames go on" );
    program_close( &p, 0 );

    /* Two swapchains in one present, which it cannot do: the program is to
     * make them again, and those go without. */
    program_open( &p, WIDTH, HEIGHT, VK_FORMAT_B8G8R8A8_UNORM );
    program_swapchain( &p, 0 );
    for (i = 0; i < 4; i++) program_frame( &p, 6.0 );
    CHECK( program_acquire( &p ) );
    images[0] = p.image;
    program_draw( &p );
    first = p.swapchain;
    t = p.turn++ % TURNS;
    p.swapchain = VK_NULL_HANDLE;
    surface = p.surfaces[0];
    p.surfaces[0] = p.surfaces[1];
    p.surfaces[1] = surface;
    program_swapchain( &p, 0 );
    expect( swapchain_from_handle( first )->nx_framegen && swapchain_of( &p )->nx_framegen, "two swapchains with it" );
    host_fences[0] = vulkan_fence_from_handle( p.turns[t].presented )->host.fence;
    host_fences[1] = vulkan_fence_from_handle( p.turns[(t + 2) % TURNS].presented )->host.fence;
    CHECK( vk->p_vkAcquireNextImageKHR( &p.made.device, p.swapchain, UINT64_MAX, VK_NULL_HANDLE,
                                        p.turns[(t + 2) % TURNS].presented, &images[1] ) );
    CHECK( p.device->p_vkWaitForFences( p.device->host.device, 1, &host_fences[1], VK_TRUE, 2000000000ull ) );
    CHECK( p.device->p_vkResetFences( p.device->host.device, 1, &host_fences[1] ) );
    wait = p.turns[t].drawn;
    swapchains[0] = first;
    swapchains[1] = p.swapchain;
    fences.swapchainCount = 2;
    fences.pFences = host_fences;
    present.waitSemaphoreCount = 1;
    present.pWaitSemaphores = &wait;
    present.swapchainCount = 2;
    present.pSwapchains = swapchains;
    present.pImageIndices = images;
    present.pResults = results;
    pthread_mutex_lock( &p.lock );
    res = vk->p_vkQueuePresentKHR( p.queue, &present );
    pthread_mutex_unlock( &p.lock );
    expect( res == VK_ERROR_OUT_OF_DATE_KHR && results[0] == res && results[1] == res && logged( "2 swapchains at once" ),
            "two at once: %d, %d and %d", res, results[0], results[1] );
    p.turns[t].used = 1;
    turn_wait( &p, t );
    CHECK( p.device->p_vkWaitForFences( p.device->host.device, 1, &host_fences[1], VK_TRUE, 2000000000ull ) );
    CHECK( p.device->p_vkResetFences( p.device->host.device, 1, &host_fences[1] ) );
    vk->p_vkDestroySwapchainKHR( &p.made.device, first, NULL );
    program_swapchain( &p, 0 );
    expect( !swapchain_of( &p )->nx_framegen, "the ones after it go without" );
    for (i = 0; i < 6; i++) program_frame( &p, 6.0 );
    program_close( &p, 0 );
}

/* Without the screen's refreshes to go by, and with VSync. */
static void test_blind( void )
{
    struct program p;
    unsigned int i, fresh;

    wine_nx_framegen_configure( WINE_NX_FRAMEGEN_LOCKED );
    driver.no_clock = 1;
    nx_present_mode = VK_PRESENT_MODE_FIFO_KHR;
    program_open( &p, WIDTH, HEIGHT, VK_FORMAT_B8G8R8A8_UNORM );
    program_swapchain( &p, 0 );
    expect( swapchain_of( &p )->nx_framegen && host_swapchain_of( &p )->mode == VK_PRESENT_MODE_FIFO_KHR,
            "the driver's swapchain keeps the refreshes" );
    for (i = 0; i < 12; i++) program_frame( &p, 6.0 );
    record_shots( 1 );
    for (i = 0; i < 12; i++) program_frame( &p, 6.0 );
    record_shots( 0 );
    show_report();
    fresh = shots_fresh();
    expect( fresh * 10 > screen.shot_count * 7, "%u of %u refreshes show another picture", fresh, screen.shot_count );
    program_close( &p, 0 );
    driver.no_clock = 0;
}

/* ------------------------------------------------------------------------- */
/* An OpenGL program with Zink: what that does with a swapchain, in its order
 * (src/gallium/drivers/zink/zink_kopper.c in mesa-switch) */

static PFN_vkGetInstanceProcAddr zink_instance_proc;
static PFN_vkGetDeviceProcAddr zink_device_proc;

void horizon_zink_set_vulkan( PFN_vkGetInstanceProcAddr instance_proc, PFN_vkGetDeviceProcAddr device_proc )
{
    zink_instance_proc = instance_proc;
    zink_device_proc = device_proc;
}

#define ZINK_FUNCS(F) F(vkAcquireNextImageKHR) F(vkCmdCopyBufferToImage) F(vkCreateSemaphore) F(vkCreateSwapchainKHR) \
    F(vkDestroyDevice) F(vkDestroySemaphore) F(vkDestroySwapchainKHR) F(vkGetDeviceQueue) F(vkGetSwapchainImagesKHR) \
    F(vkQueuePresentKHR) F(vkQueueSubmit) F(vkQueueWaitIdle)

/* What a frame of either driver's is drawn with: the scene, from memory. */
struct gl_turn
{
    VkCommandBuffer cmd;
    VkFence done;
    VkBuffer buffer;
    VkDeviceMemory memory;
    void *mapped;
    int used;
};

struct zink
{
#define F(name) PFN_##name name;
    ZINK_FUNCS(F)
#undef F
    PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR vkGetPhysicalDeviceSurfaceCapabilitiesKHR;
    PFN_vkDestroyInstance vkDestroyInstance;
    VkInstance instance;
    VkPhysicalDevice physical;
    VkDevice device;
    VkQueue queue;
    VkCommandPool pool;
    VkFormat format;
    VkPresentModeKHR mode;
    VkSwapchainCreateInfoKHR info;      /* what the swapchain there is was asked for */
    VkSwapchainKHR swapchain, old[4];
    unsigned int old_count, old_frames;
    VkImage images[32];
    int drawn[32];
    uint32_t image_count, image;
    int another;                        /* the next image is of a new swapchain */
    int from_nothing;                   /* it does not wait for an image, but asks again and again */
    struct gl_turn turns[TURNS];
    VkSemaphore acquired[TURNS], presented[TURNS];
    unsigned int turn, made;
    double shift;
};

static struct swapchain *zink_swapchain( struct zink *z ) { return swapchain_from_handle( z->swapchain ); }
static struct host_swapchain *zink_host_swapchain( struct zink *z )
{
    return (struct host_swapchain *)(uintptr_t)zink_swapchain( z )->obj.host.swapchain;
}

static void gl_turn_make( struct gl_turn *turn, VkCommandPool pool )
{
    VkFenceCreateInfo info = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };

    turn->cmd = cmd_make( pool );
    CHECK( host.vkCreateFence( driver.device, &info, NULL, &turn->done ) );
    turn->mapped = staging_make( 4 * SCREEN_WIDTH * SCREEN_HEIGHT, &turn->buffer, &turn->memory );
}

static void gl_turn_wait( struct gl_turn *turn )
{
    if (!turn->used) return;
    if (host.vkWaitForFences( driver.device, 1, &turn->done, VK_TRUE, 10000000000ull ))
    {
        expect( 0, "a frame is drawn" );
        exit( 1 );
    }
    CHECK( host.vkResetFences( driver.device, 1, &turn->done ) );
    turn->used = 0;
}

static void gl_turn_destroy( struct gl_turn *turn )
{
    gl_turn_wait( turn );
    host.vkDestroyFence( driver.device, turn->done, NULL );
    host.vkDestroyBuffer( driver.device, turn->buffer, NULL );
    host.vkFreeMemory( driver.device, turn->memory, NULL );
}

static void zink_open( struct zink *z, int stores )
{
    static const float priority = 1.0f;
    static const char *const extensions[] = { "VK_KHR_swapchain", "VK_KHR_swapchain_mutable_format" };
    PFN_vkCreateInstance create = (PFN_vkCreateInstance)zink_instance_proc( NULL, "vkCreateInstance" );
    VkApplicationInfo app = { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_3 };
    VkInstanceCreateInfo instance_info = { .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app };
    VkPhysicalDeviceVulkan13Features features13 = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES };
    VkPhysicalDeviceFeatures2 features = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &features13 };
    VkDeviceQueueCreateInfo queue_info = { .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO };
    VkDeviceCreateInfo device_info = { .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .pNext = &features };
    VkSemaphoreCreateInfo semaphore_info = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
    static const char *const instance_extensions[] = { "VK_KHR_surface" };
    uint32_t i, one = 1;

    traced[0] = 0;
    memset( z, 0, sizeof(*z) );
    z->format = VK_FORMAT_B8G8R8A8_UNORM;
    z->mode = VK_PRESENT_MODE_IMMEDIATE_KHR;
    instance_info.enabledExtensionCount = 1;
    instance_info.ppEnabledExtensionNames = instance_extensions;
    CHECK( create( &instance_info, NULL, &z->instance ) );
#define F(name) PFN_##name name = (PFN_##name)zink_instance_proc( z->instance, #name )
    F(vkEnumeratePhysicalDevices);
    F(vkCreateDevice);
#undef F
#define F(name) z->name = (PFN_##name)zink_instance_proc( z->instance, #name );
    F(vkGetPhysicalDeviceSurfaceCapabilitiesKHR) F(vkDestroyInstance)
#undef F
    vkEnumeratePhysicalDevices( z->instance, &one, &z->physical );
    features.features.shaderStorageImageWriteWithoutFormat = stores;
    features13.synchronization2 = VK_TRUE;
    queue_info.queueCount = 1;
    queue_info.pQueuePriorities = &priority;
    device_info.queueCreateInfoCount = 1;
    device_info.pQueueCreateInfos = &queue_info;
    device_info.enabledExtensionCount = ARRAY_SIZE(extensions);
    device_info.ppEnabledExtensionNames = extensions;
    CHECK( vkCreateDevice( z->physical, &device_info, NULL, &z->device ) );
#define F(name) z->name = (PFN_##name)zink_device_proc( z->device, #name );
    ZINK_FUNCS(F)
#undef F
    z->vkGetDeviceQueue( z->device, 0, 0, &z->queue );
    z->pool = pool_make();
    for (i = 0; i < TURNS; i++)
    {
        gl_turn_make( &z->turns[i], z->pool );
        CHECK( z->vkCreateSemaphore( z->device, &semaphore_info, NULL, &z->acquired[i] ) );
        CHECK( z->vkCreateSemaphore( z->device, &semaphore_info, NULL, &z->presented[i] ) );
    }
}

/* Old swapchains go once the GPU is done with what was drawn in them, some
 * frames later, or with the surface. */
static void zink_prune( struct zink *z, int wait )
{
    unsigned int i;

    if (!z->old_count || (!wait && ++z->old_frames < 4)) return;
    for (i = 0; i < TURNS; i++) gl_turn_wait( &z->turns[i] );
    for (i = 0; i < z->old_count; i++) z->vkDestroySwapchainKHR( z->device, z->old[i], NULL );
    z->old_count = 0;
}

static void zink_swapchain_make( struct zink *z )
{
    static const VkFormat views[2] = { VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_B8G8R8A8_SRGB };
    static const VkImageFormatListCreateInfo formats =
        { .sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO, .viewFormatCount = 2, .pViewFormats = views };
    VkSurfaceCapabilitiesKHR caps;
    VkResult res;

    memset( &z->info, 0, sizeof(z->info) );
    z->info.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
    z->info.pNext = &formats;
    z->info.flags = VK_SWAPCHAIN_CREATE_MUTABLE_FORMAT_BIT_KHR;
    z->info.surface = (VkSurfaceKHR)(uintptr_t)&screen.windows[0];
    CHECK( z->vkGetPhysicalDeviceSurfaceCapabilitiesKHR( z->physical, z->info.surface, &caps ) );
    z->info.minImageCount = caps.minImageCount;
    z->info.imageFormat = z->format;
    z->info.imageColorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
    z->info.imageExtent = caps.currentExtent;
    z->info.imageArrayLayers = 1;
    z->info.imageUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                         VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    z->info.preTransform = caps.currentTransform;
    z->info.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    z->info.presentMode = z->mode;
    z->info.clipped = VK_TRUE;
    z->info.oldSwapchain = z->swapchain;
    if (z->swapchain)
    {
        z->old[z->old_count++] = z->swapchain;
        z->old_frames = 0;
    }
    if ((res = z->vkCreateSwapchainKHR( z->device, &z->info, NULL, &z->swapchain )) == VK_ERROR_NATIVE_WINDOW_IN_USE_KHR)
    {
        z->vkQueueWaitIdle( z->queue );
        z->info.oldSwapchain = VK_NULL_HANDLE;
        res = z->vkCreateSwapchainKHR( z->device, &z->info, NULL, &z->swapchain );
    }
    CHECK( res );
    CHECK( z->vkGetSwapchainImagesKHR( z->device, z->swapchain, &z->image_count, NULL ) );
    if (z->image_count > ARRAY_SIZE(z->images)) expect( 0, "%u images, which Zink has no room for", z->image_count );
    CHECK( z->vkGetSwapchainImagesKHR( z->device, z->swapchain, &z->image_count, z->images ) );
    memset( z->drawn, 0, sizeof(z->drawn) );
    z->another = 0;
    z->made++;
}

/* eglDestroySurface */
static void zink_surface_gone( struct zink *z )
{
    unsigned int i;

    for (i = 0; i < TURNS; i++) gl_turn_wait( &z->turns[i] );
    if (z->swapchain) z->vkDestroySwapchainKHR( z->device, z->swapchain, NULL );
    zink_prune( z, 1 );
    z->swapchain = VK_NULL_HANDLE;
}

/* The scene into an image, by the GPU: the caller submits it. */
static void gl_draw( struct gl_turn *turn, VkImage image, VkImageLayout from, VkImageLayout to, double shift )
{
    VkBufferImageCopy copy = whole_copy( surface_extent );

    scene_draw( &surface_extent, shift, turn->mapped );
    cmd_begin( turn->cmd );
    layout_change( turn->cmd, image, from, from == VK_IMAGE_LAYOUT_GENERAL ? VK_ACCESS_MEMORY_WRITE_BIT : 0,
                   VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT );
    ((PFN_vkCmdCopyBufferToImage)host.vkGetDeviceProcAddr( driver.device, "vkCmdCopyBufferToImage" ))
        ( turn->cmd, turn->buffer, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy );
    layout_change( turn->cmd, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT, to, 0 );
    CHECK( host.vkEndCommandBuffer( turn->cmd ) );
}

static VkResult zink_frame( struct zink *z, double speed )
{
    const unsigned int t = z->turn++ % TURNS;
    VkPipelineStageFlags stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
    VkSubmitInfo submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO };
    VkPresentInfoKHR present = { .sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR };
    VkResult res, result = VK_NOT_READY;
    uint64_t timeout = z->from_nothing ? 0 : UINT64_MAX;

    gl_turn_wait( &z->turns[t] );
    for (;;)
    {
        if (z->another || !z->swapchain) zink_swapchain_make( z );
        res = z->vkAcquireNextImageKHR( z->device, z->swapchain, timeout, z->acquired[t], VK_NULL_HANDLE, &z->image );
        if (!res || res == VK_SUBOPTIMAL_KHR) break;
        if (res == VK_ERROR_OUT_OF_DATE_KHR) z->another = 1;
        else if (res == VK_NOT_READY || res == VK_TIMEOUT)
        {
            if (timeout > 1000000)
            {
                expect( 0, "an image before Zink gives up" );
                exit( 1 );
            }
            timeout += 4000;
        }
        else CHECK( res );
    }
    gl_draw( &z->turns[t], z->images[z->image], z->drawn[z->image] ? VK_IMAGE_LAYOUT_PRESENT_SRC_KHR : VK_IMAGE_LAYOUT_UNDEFINED,
             VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, z->shift );
    z->drawn[z->image] = z->turns[t].used = 1;
    submit.waitSemaphoreCount = submit.commandBufferCount = submit.signalSemaphoreCount = 1;
    submit.pWaitSemaphores = &z->acquired[t];
    submit.pWaitDstStageMask = &stage;
    submit.pCommandBuffers = &z->turns[t].cmd;
    submit.pSignalSemaphores = &z->presented[t];
    CHECK( z->vkQueueSubmit( z->queue, 1, &submit, z->turns[t].done ) );
    zink_prune( z, 0 );
    present.waitSemaphoreCount = present.swapchainCount = 1;
    present.pWaitSemaphores = &z->presented[t];
    present.pSwapchains = &z->swapchain;
    present.pImageIndices = &z->image;
    present.pResults = &result;
    res = z->vkQueuePresentKHR( z->queue, &present );
    if (result != res) expect( 0, "a present answers %d and says %d of its swapchain", res, result );
    if (res == VK_SUBOPTIMAL_KHR || res == VK_ERROR_OUT_OF_DATE_KHR) z->another = 1;
    else CHECK( res );
    z->shift += speed;
    /* the program's thread after its swap (low_latency.c) */
    if (wine_nx_framegen_active()) wine_nx_framegen_turn( 0 );
    return res;
}

static void zink_close( struct zink *z )
{
    unsigned int i;

    zink_surface_gone( z );
    CHECK( z->vkQueueWaitIdle( z->queue ) );
    for (i = 0; i < TURNS; i++)
    {
        gl_turn_destroy( &z->turns[i] );
        z->vkDestroySemaphore( z->device, z->acquired[i], NULL );
        z->vkDestroySemaphore( z->device, z->presented[i], NULL );
    }
    host.vkDestroyCommandPool( z->device, z->pool, NULL );
    z->vkDestroyDevice( z->device, NULL );
    z->vkDestroyInstance( z->instance, NULL );
    expect( !driver.swapchains && (wine_nx_framegen_stopped() || (!loupes && !wine_nx_framegen_active() &&
            list_empty( &nx_gl_devices ) && list_empty( &nx_framegen_devices ))),
            "nothing left: %d to magnify, %u swapchains", loupes, driver.swapchains );
}

/* The last of the screen's pictures is the scene, all of it and nothing but it. */
static void expect_scene( double shift, int red_first, const char *what )
{
    const unsigned int pixels = surface_extent.width * surface_extent.height;
    unsigned char *scene = malloc( 4 * pixels ), swap;
    unsigned int i, most;
    double mean;

    scene_draw( &surface_extent, shift, scene );
    for (i = 0; red_first && i < pixels; i++)
        swap = scene[4 * i], scene[4 * i] = scene[4 * i + 2], scene[4 * i + 2] = swap;
    mean = apart_in( screen.shots[screen.shot_count - 1].pixels, scene, pixels, &most );
    expect( most <= 1, "%s: %u of 255 off at most, %.3f on average", what, most, mean );
    free( scene );
}

/* Zink's device, for the desktop the compositor draws and for a program: the
 * setting, as Carafe's menu switches it, is the program's next swapchain. */
static void test_zink( void )
{
    unsigned int i, made, presents, fresh, white;
    const struct swapchain *before;
    VkSwapchainKHR left;
    struct zink z;
    double begun;

    wine_nx_gl_present_init();
    wine_nx_framegen_configure( WINE_NX_FRAMEGEN_LOCKED );
    surface_extent.width = WIDTH;
    surface_extent.height = HEIGHT;
    zink_open( &z, VK_TRUE );
    expect( driver.queue_count == 2 && nx_framegen_find( z.device ), "its device has a queue more" );
    driver.presents = 0;
    for (i = 0; i < 6; i++) zink_frame( &z, 6.0 );
    expect( z.made == 1 && z.image_count == 3 && driver.presents == 6 && !wine_nx_framegen_active() &&
            !wine_nx_gl_present_state(), "the desktop's frames go to the screen, whatever the setting" );
    zink_surface_gone( &z );

    wine_nx_framegen_configure( WINE_NX_FRAMEGEN_OFF );
    wine_nx_gl_present_screen( 1 );
    driver.presents = 0;
    for (i = 0; i < 6; i++) zink_frame( &z, 6.0 );
    expect( z.made == 2 && z.image_count == 3 && driver.presents == 6 && !wine_nx_gl_present_state(),
            "and a program's without it" );
    record_shots( 1 );
    while (shots() < 3) zink_frame( &z, 0.0 );
    record_shots( 0 );
    expect_scene( z.shift, 0, "as it drew them" );

    /* on: the next frame says so, and the one after it is frame generation's */
    wine_nx_framegen_configure( WINE_NX_FRAMEGEN_LOCKED );
    expect( wine_nx_gl_present_state() == 1, "switched on, it is about to begin" );
    before = zink_swapchain( &z );
    expect( zink_frame( &z, 6.0 ) == VK_SUBOPTIMAL_KHR && z.another && !wine_nx_framegen_active(), "which a present answers" );
    expect( zink_frame( &z, 6.0 ) == VK_SUCCESS && z.made == 3 && zink_swapchain( &z ) != before &&
            wine_nx_gl_present_state() == 2 && wine_nx_framegen_active(), "the next swapchain is its" );
    expect( z.image_count == 7 && zink_host_swapchain( &z )->extent.width == WIDTH &&
            zink_host_swapchain( &z )->format == VK_FORMAT_B8G8R8A8_UNORM &&
            zink_host_swapchain( &z )->mode == VK_PRESENT_MODE_IMMEDIATE_KHR,
            "with %u images of its own, and the driver's of the surface's size", z.image_count );
    for (i = 0; i < 16; i++) zink_frame( &z, 6.0 );
    show_report();
    presents = driver.presents;
    record_shots( 1 );
    begun = wine_nx_framegen_now();
    for (i = 0; i < 24; i++) zink_frame( &z, 6.0 );
    begun = wine_nx_framegen_now() - begun;
    record_shots( 0 );
    presents = driver.presents - presents;
    fresh = shots_fresh();
    show_report();
    expect( begun > 24 * 2 * PERIOD * 0.85 && begun < 24 * 2 * PERIOD * 1.25, "24 frames in %.0f ms, two refreshes each", begun );
    expect( fresh * 10 > screen.shot_count * 8, "%u of %u refreshes show another picture", fresh, screen.shot_count );
    expect( presents >= 40 && presents <= 56 && z.made == 3, "%u presents reach the driver", presents );
    for (i = 0; i < 5; i++) zink_frame( &z, 0.0 );
    record_shots( 1 );
    while (shots() < 3) zink_frame( &z, 0.0 );
    record_shots( 0 );
    expect_scene( z.shift, 0, "what is shown" );

    /* the keyboard, which OpenGL does not draw any more */
    panel = 1;
    for (i = 0; i < 5; i++) zink_frame( &z, 0.0 );
    record_shots( 1 );
    while (shots() < 8) zink_frame( &z, 0.0 );
    record_shots( 0 );
    panel = 0;
    for (i = white = fresh = 0; i < screen.shot_count; i++)
    {
        const unsigned char *pixels = screen.shots[i].pixels + 4 * ((HEIGHT - 110) * WIDTH + 160);

        fresh += screen.shots[i].fresh;
        white += screen.shots[i].fresh && pixels[0] == 255 && pixels[1] == 255 && pixels[2] == 255;
    }
    expect( fresh > 3 && white == fresh, "the keyboard is over %u of %u pictures", white, fresh );

    /* its display mode is another: eglResizeSurfaceMESA */
    surface_extent.width = SCREEN_WIDTH;
    surface_extent.height = SCREEN_HEIGHT;
    z.another = 1;
    for (i = 0; i < 8; i++) zink_frame( &z, 0.0 );
    record_shots( 1 );
    while (shots() < 3) zink_frame( &z, 0.0 );
    record_shots( 0 );
    expect( z.made == 4 && wine_nx_gl_present_state() == 2 && zink_host_swapchain( &z )->extent.width == SCREEN_WIDTH && loupes == 1,
            "another size is another swapchain with it" );
    expect_scene( z.shift, 0, "and all of it shown" );
    /* another swap interval, and images asked for without waiting */
    z.mode = VK_PRESENT_MODE_FIFO_KHR;
    z.another = z.from_nothing = 1;
    for (i = 0; i < 12; i++) zink_frame( &z, 0.0 );
    expect( z.made == 5 && wine_nx_gl_present_state() == 2, "and so is another swap interval" );
    z.from_nothing = 0;

    /* off again, on and off: and nothing is left over */
    made = z.made;
    for (i = 0; i < 3; i++)
    {
        /* motion blur alone is as good a reason */
        wine_nx_framegen_configure( WINE_NX_FRAMEGEN_OFF );
        wine_nx_framegen_blur_configure( i & 1 ? WINE_NX_FRAMEGEN_BLUR_LIGHT : 0 );
        zink_frame( &z, 6.0 );
        zink_frame( &z, 6.0 );
        expect( z.made == made + 1 + i && wine_nx_gl_present_state() == (i & 1 ? 2 : 0) &&
                wine_nx_framegen_active() == (int)(i & 1) && z.image_count == (i & 1 ? 7 : 3), "switched %s", i & 1 ? "on" : "off" );
        for (white = 0; white < 5; white++) zink_frame( &z, 6.0 );
    }
    expect( !driver.refused_creates && !logged( "could not" ), "none of them is refused" );
    wine_nx_framegen_blur_configure( 0 );
    /* the screen is given back with it on */
    wine_nx_framegen_configure( WINE_NX_FRAMEGEN_LOCKED );
    for (i = 0; i < 5; i++) zink_frame( &z, 6.0 );
    expect( wine_nx_framegen_active(), "on for the last" );
    zink_surface_gone( &z );
    wine_nx_gl_present_screen( 0 );
    expect( !wine_nx_framegen_active() && !wine_nx_gl_present_state() && driver.swapchains == 0, "it goes with the surface" );
    /* and when Zink still has what the surface was drawn in */
    wine_nx_gl_present_screen( 1 );
    for (i = 0; i < 5; i++) zink_frame( &z, 6.0 );
    expect( wine_nx_framegen_active(), "another surface" );
    wine_nx_gl_present_screen( 0 );
    expect( !wine_nx_framegen_active() && !screen.windows[0].owner && !loupes, "the screen is free without Zink" );
    left = z.swapchain;
    z.swapchain = VK_NULL_HANDLE;
    made = z.made;
    for (i = 0; i < 4; i++) zink_frame( &z, 6.0 );
    expect( z.made == made + 1 && !wine_nx_framegen_active() && !driver.refused_creates, "and the desktop is back" );
    for (i = 0; i < TURNS; i++) gl_turn_wait( &z.turns[i] );
    z.vkDestroySwapchainKHR( z.device, left, NULL );
    zink_close( &z );
}

/* What cannot be: the program's frames go to the screen as ever, and OpenGL's
 * own way has them (a state of 0). */
static void test_zink_refused( void )
{
    unsigned int i, t, made;
    struct zink z;

    wine_nx_gl_present_init();
    wine_nx_framegen_configure( WINE_NX_FRAMEGEN_LOCKED );
    surface_extent.width = WIDTH;
    surface_extent.height = HEIGHT;
    for (t = 0; t < 2; t++)
    {
        driver.no_more_queues = !t;
        zink_open( &z, !t );
        driver.no_more_queues = 0;
        expect( driver.queue_count == 1 && !nx_framegen_find( z.device ) &&
                logged( t ? "it is not to write the screen's images" : "one more queue answered" ), "a device without what it %s",
                t ? "needs" : "asks for" );
        wine_nx_gl_present_screen( 1 );
        for (i = 0; i < 6; i++) zink_frame( &z, 6.0 );
        expect( z.made == 1 && !wine_nx_gl_present_state(), "whose swapchain stays" );
        zink_surface_gone( &z );
        wine_nx_gl_present_screen( 0 );
        zink_close( &z );
    }

    /* the images of one cannot be made, nor of the next, nor the next */
    zink_open( &z, VK_TRUE );
    wine_nx_gl_present_screen( 1 );
    for (t = 1; t < 4; t++)
    {
        driver.fail_images = 7 * t;
        z.another = 1;
        made = z.made;
        expect( wine_nx_gl_present_state() == (t == 1), "it is tried%s", t == 1 ? "" : " again" );
        for (i = 0; i < 5; i++) zink_frame( &z, 6.0 );
        expect( !driver.fail_images && z.made == made + 1 && z.image_count == 3 && !wine_nx_gl_present_state() &&
                !driver.refused_creates, "without its image %u: the same swapchain without", 7 * t );
    }
    z.another = 1;
    for (i = 0; i < 5; i++) zink_frame( &z, 6.0 );
    expect( z.image_count == 3 && !wine_nx_gl_present_state() && z.made == 4, "and not tried after three" );
    zink_surface_gone( &z );
    wine_nx_gl_present_screen( 0 );
    zink_close( &z );

    /* the screen's swapchain cannot, and the one without it can */
    zink_open( &z, VK_TRUE );
    wine_nx_gl_present_screen( 1 );
    driver.fail_create = VK_ERROR_OUT_OF_DEVICE_MEMORY;
    for (i = 0; i < 5; i++) zink_frame( &z, 6.0 );
    expect( !driver.fail_create && z.made == 1 && z.image_count == 3, "without the screen's: a plain one" );
    /* the setting off and on is another try */
    wine_nx_framegen_configure( WINE_NX_FRAMEGEN_OFF );
    for (i = 0; i < 3; i++) zink_frame( &z, 6.0 );
    wine_nx_framegen_configure( WINE_NX_FRAMEGEN_LOCKED );
    for (i = 0; i < 5; i++) zink_frame( &z, 6.0 );
    expect( wine_nx_gl_present_state() == 2 && wine_nx_framegen_active(), "which the setting is asked for with again" );
    /* and it goes wrong in the middle: the program draws on */
    __atomic_store_n( &driver.fail_submits, 9, __ATOMIC_RELAXED );
    for (i = 0; i < 12; i++) zink_frame( &z, 6.0 );
    expect( !driver.fail_submits && wine_nx_gl_present_state() == 2 && wine_nx_framegen_active(),
            "a submit that failed is another swapchain, %u of them now", z.made );
    zink_surface_gone( &z );
    wine_nx_gl_present_screen( 0 );
    zink_close( &z );
}

/* ------------------------------------------------------------------------- */
/* And with nvc0: what its EGL does with a surface's buffers
 * (src/egl/drivers/switch/egl_switch.c in mesa-switch) */

static const struct nx_egl_presenter *egl_presenter;
static struct { VkImage image; VkDeviceMemory memory; } shared[64];        /* NVK's, by the buffer they are */
static uint32_t shared_pitch;               /* as NVK has it; 0 for nvc0's */
static struct gl_turn gl_turns[TURNS];      /* nvc0's frames; the one a fence is of is its value */
static unsigned int nvc0_waits;

#define NVC0_SYNCPOINT 77

bool horizon_egl_set_presenter( const struct nx_egl_presenter *presenter )
{
    egl_presenter = presenter;
    return presenter->size == sizeof(*presenter);
}

VkResult wine_nx_vk_create_surface( VkInstance instance, void *window, VkSurfaceKHR *surface )
{
    *surface = (VkSurfaceKHR)(uintptr_t)window;
    return VK_SUCCESS;
}

VkResult wine_nx_vk_allocate_shared_memory( VkDevice device, const VkMemoryAllocateInfo *info, unsigned int nvmap_id,
                                            VkDeviceMemory *memory )
{
    const VkMemoryDedicatedAllocateInfo *dedicated = find_next_struct( info->pNext, VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO );
    VkResult res;

    if (nvmap_id >= ARRAY_SIZE(shared) || !dedicated) return VK_ERROR_INVALID_EXTERNAL_HANDLE;
    if ((res = host.vkAllocateMemory( device, info, NULL, memory ))) return res;
    shared[nvmap_id].image = dedicated->image;
    shared[nvmap_id].memory = *memory;
    return VK_SUCCESS;
}

VkResult nvk_switch_get_scanout_layout( VkImage image, VkDeviceMemory memory, struct nvk_switch_scanout_layout *layout )
{
    unsigned int i;

    for (i = 0; i < ARRAY_SIZE(shared) && (shared[i].image != image || shared[i].memory != memory); i++) {}
    if (i == ARRAY_SIZE(shared)) return VK_ERROR_FEATURE_NOT_PRESENT;
    layout->nvmap_id = i;
    layout->row_stride_B = shared_pitch ? shared_pitch : (4 * surface_extent.width + 63) & ~63u;
    layout->block_height_log2 = 4;
    layout->pte_kind = 0xfe;
    return VK_SUCCESS;
}

/* The GPU gets there: what was drawn is submitted only now, so that a frame
 * looked at without waiting for its fence would be the one before. */
VkResult nvk_switch_semaphore_import_nvmultifence( VkDevice device, VkSemaphore semaphore, const struct nx_gpu_fences *fences )
{
    VkSubmitInfo submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO };
    struct gl_turn *turn;
    VkResult res;

    if (fences->count != 1 || fences->fences[0].id != NVC0_SYNCPOINT) return VK_ERROR_FEATURE_NOT_PRESENT;
    turn = &gl_turns[fences->fences[0].value % TURNS];
    submit.commandBufferCount = submit.signalSemaphoreCount = 1;
    submit.pCommandBuffers = &turn->cmd;
    submit.pSignalSemaphores = &semaphore;
    pthread_mutex_lock( &real_lock );
    res = host.vkQueueSubmit( driver.queue, 1, &submit, turn->done );
    pthread_mutex_unlock( &real_lock );
    turn->used = !res;
    nvc0_waits++;
    return res;
}

struct nvc0
{
    uint32_t count, width, height;
    struct nx_gpu_buffer buffers[8];
    unsigned int next_buffer, frames, opened, lost, plain;
    void *presenter;
    int failed;
    uint32_t interval;
    double shift;
};

/* How many buffers the surface is to have. */
static uint32_t nvc0_wants( struct nvc0 *gl )
{
    const uint32_t count = egl_presenter->wanted( &screen.windows[0], surface_extent.width, surface_extent.height );

    if (count <= 3 || count > 8)
    {
        gl->failed = 0;
        return 3;
    }
    return gl->failed ? 3 : count;
}

/* The surface's buffers, made again when it is to have others. */
static void nvc0_follow( struct nvc0 *gl )
{
    const uint32_t count = nvc0_wants( gl );
    unsigned int i;

    if (count == gl->count && gl->width == surface_extent.width && gl->height == surface_extent.height) return;
    if (gl->presenter) egl_presenter->close( gl->presenter );
    gl->presenter = NULL;
    gl->count = count;
    gl->width = surface_extent.width;
    gl->height = surface_extent.height;
    for (i = 0; i < count; i++)
    {
        struct nx_gpu_buffer *buffer = &gl->buffers[i];

        memset( buffer, 0, sizeof(*buffer) );
        buffer->nvmap_id = gl->next_buffer++ % ARRAY_SIZE(shared);
        buffer->format = NX_GPU_FORMAT_RGBA_8888;
        buffer->stride = gl->width;
        buffer->total_size = 4 * gl->width * gl->height;
        buffer->plane_count = 1;
        buffer->planes[0].width = gl->width;
        buffer->planes[0].height = gl->height;
        buffer->planes[0].pitch = (4 * gl->width + 63) & ~63u;
        buffer->planes[0].kind = 0xfe;
        buffer->planes[0].block_height_log2 = 4;
        buffer->planes[0].size = buffer->total_size;
    }
    if (count <= 3) return;
    if (screen.windows[0].owner) expect( 0, "the window is nobody's when it is offered" );
    if ((gl->presenter = egl_presenter->open( &screen.windows[0], gl->width, gl->height, gl->buffers, count, gl->interval )))
        gl->opened++;
    else
    {
        if (screen.windows[0].owner) expect( 0, "and when it was not taken" );
        gl->failed = 1;
        gl->count = 3;
    }
}

static void nvc0_frame( struct nvc0 *gl, double speed )
{
    static VkCommandPool pool;
    static VkDevice pool_device;
    struct nx_gpu_fences fences = { 0 };
    const unsigned int t = gl->frames++;
    struct gl_turn *turn = &gl_turns[t % TURNS];
    int32_t slot = -1;
    unsigned int i;

    if (!gl->presenter) gl->plain++;
    else
    {
        if (pool_device != driver.device)
        {
            pool = pool_make();
            pool_device = driver.device;
            for (i = 0; i < TURNS; i++) gl_turn_make( &gl_turns[i], pool );
        }
        gl_turn_wait( turn );
        if (!egl_presenter->dequeue( gl->presenter, &slot, &fences ) || slot < 0 || slot >= (int)gl->count || fences.count)
            expect( 0, "a buffer to draw in: %d", slot );
        gl_draw( turn, shared[gl->buffers[slot].nvmap_id].image, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL, gl->shift );
        fences.count = 1;
        fences.fences[0].id = NVC0_SYNCPOINT;
        fences.fences[0].value = t;
        gl->lost += !egl_presenter->queue( gl->presenter, slot, &fences );
    }
    nvc0_follow( gl );
    gl->shift += speed;
    if (wine_nx_framegen_active()) wine_nx_framegen_turn( 0 );
}

/* The device nvc0's pictures are shown with stays until the program ends, and
 * the next test has one of its own. */
static void nvc0_forget( void )
{
    unsigned int i;

    if (!nx_nvc0_device) return;
    for (i = 0; i < TURNS; i++) gl_turn_destroy( &gl_turns[i] );
    driver.leaving = 1;         /* the pool */
    nx_framegen_device_gone( &nx_nvc0_device->device );
    list_remove( &nx_nvc0_device->entry );
    drv_vkDestroyDevice( nx_nvc0_device->device.host.device, NULL );
    driver.leaving = 0;
    drv_vkDestroyInstance( nx_nvc0_device->instance.host.instance, NULL );
    free( nx_nvc0_device );
    nx_nvc0_device = NULL;
    nx_nvc0_refused = 0;
}

static void test_nvc0( void )
{
    const struct nx_gpu_fences none = { 0 };
    unsigned int i, presents, fresh, white, opened;
    struct nx_gpu_fences fences;
    struct nvc0 gl = { 0 };
    int32_t slot;
    double begun;

    traced[0] = 0;
    wine_nx_gl_present_init();
    wine_nx_framegen_configure( WINE_NX_FRAMEGEN_LOCKED );
    surface_extent.width = WIDTH;
    surface_extent.height = HEIGHT;
    expect( egl_presenter == &nx_nvc0_presenter, "Mesa is told who shows its frames" );
    nvc0_follow( &gl );
    for (i = 0; i < 3; i++) nvc0_frame( &gl, 6.0 );
    expect( gl.count == 3 && gl.plain == 3 && !nx_nvc0_device, "the desktop's are the window's" );

    memset( &gl, 0, sizeof(gl) );
    wine_nx_framegen_configure( WINE_NX_FRAMEGEN_OFF );
    wine_nx_gl_present_screen( 1 );
    nvc0_follow( &gl );
    for (i = 0; i < 3; i++) nvc0_frame( &gl, 6.0 );
    expect( gl.count == 3 && gl.plain == 3 && !nx_nvc0_device && !wine_nx_gl_present_state(), "and a program's without it" );

    /* on: after the next frame its buffers are frame generation's */
    wine_nx_framegen_configure( WINE_NX_FRAMEGEN_LOCKED );
    expect( wine_nx_gl_present_state() == 1, "switched on, it is about to begin" );
    nvc0_frame( &gl, 6.0 );
    expect( gl.presenter && gl.count == 7 && wine_nx_gl_present_state() == 2 && wine_nx_framegen_active(),
            "the surface goes over with %u buffers", gl.count );
    if (!gl.presenter) exit( 1 );
    expect( driver.queue_count == 2 && screen.windows[0].owner && screen.windows[0].owner->extent.width == WIDTH &&
            screen.windows[0].owner->format == VK_FORMAT_B8G8R8A8_UNORM, "and the window has a swapchain of its size" );
    for (i = 0; i < 16; i++) nvc0_frame( &gl, 6.0 );
    show_report();
    presents = driver.presents;
    record_shots( 1 );
    begun = wine_nx_framegen_now();
    for (i = 0; i < 24; i++) nvc0_frame( &gl, 6.0 );
    begun = wine_nx_framegen_now() - begun;
    record_shots( 0 );
    presents = driver.presents - presents;
    fresh = shots_fresh();
    show_report();
    expect( begun > 24 * 2 * PERIOD * 0.85 && begun < 24 * 2 * PERIOD * 1.25, "24 frames in %.0f ms, two refreshes each", begun );
    expect( fresh * 10 > screen.shot_count * 8, "%u of %u refreshes show another picture", fresh, screen.shot_count );
    expect( presents >= 40 && presents <= 56 && nvc0_waits == gl.frames - gl.plain && !gl.lost,
            "%u presents reach the driver, for each frame's fence", presents );
    for (i = 0; i < 5; i++) nvc0_frame( &gl, 0.0 );
    record_shots( 1 );
    while (shots() < 3) nvc0_frame( &gl, 0.0 );
    record_shots( 0 );
    expect_scene( gl.shift, 1, "what is shown" );
    panel = 1;
    for (i = 0; i < 5; i++) nvc0_frame( &gl, 0.0 );
    record_shots( 1 );
    while (shots() < 8) nvc0_frame( &gl, 0.0 );
    record_shots( 0 );
    panel = 0;
    for (i = white = fresh = 0; i < screen.shot_count; i++)
    {
        const unsigned char *pixels = screen.shots[i].pixels + 4 * ((HEIGHT - 110) * WIDTH + 160);

        fresh += screen.shots[i].fresh;
        white += screen.shots[i].fresh && pixels[0] == 255 && pixels[1] == 255 && pixels[2] == 255;
    }
    expect( fresh > 3 && white == fresh, "the keyboard is over %u of %u pictures", white, fresh );

    /* buffers that are not drawn after all, more than there are, and a frame
     * without a fence */
    for (i = 0; i < 20; i++)
    {
        egl_presenter->dequeue( gl.presenter, &slot, &fences );
        egl_presenter->cancel( gl.presenter, slot, NULL );
    }
    egl_presenter->dequeue( gl.presenter, &slot, &fences );
    i = nvc0_waits;
    expect( egl_presenter->queue( gl.presenter, slot, &none ) && nvc0_waits == i, "a frame there is nothing to wait for" );
    egl_presenter->interval( gl.presenter, 0 );
    egl_presenter->interval( gl.presenter, 1 );
    for (i = 0; i < 6; i++) nvc0_frame( &gl, 6.0 );
    expect( gl.opened == 1 && !gl.lost, "and the frames go on" );

    /* another size, and off and on */
    surface_extent.width = SCREEN_WIDTH;
    surface_extent.height = SCREEN_HEIGHT;
    nvc0_follow( &gl );
    for (i = 0; i < 8; i++) nvc0_frame( &gl, 0.0 );
    record_shots( 1 );
    while (shots() < 3) nvc0_frame( &gl, 0.0 );
    record_shots( 0 );
    expect( gl.opened == 2 && wine_nx_gl_present_state() == 2 && loupes == 1 &&
            screen.windows[0].owner->extent.width == SCREEN_WIDTH, "another size is another swapchain" );
    expect_scene( gl.shift, 1, "and all of it shown" );
    surface_extent.width = WIDTH;
    surface_extent.height = HEIGHT;
    nvc0_follow( &gl );
    for (i = 0; i < 4; i++)
    {
        opened = gl.opened;
        wine_nx_framegen_configure( (i & 3) == 1 ? WINE_NX_FRAMEGEN_ADAPTIVE : WINE_NX_FRAMEGEN_OFF );
        wine_nx_framegen_blur_configure( (i & 3) == 3 ? WINE_NX_FRAMEGEN_BLUR_LIGHT : 0 );
        nvc0_frame( &gl, 6.0 );
        expect( gl.opened == opened + (i & 1) && !gl.presenter == !(i & 1) && wine_nx_gl_present_state() == (i & 1 ? 2 : 0) &&
                !screen.windows[0].owner == !(i & 1), "switched %s", i & 1 ? "on" : "off" );
        for (white = 0; white < 5; white++) nvc0_frame( &gl, 6.0 );
    }

    wine_nx_framegen_configure( WINE_NX_FRAMEGEN_ADAPTIVE );
    wine_nx_framegen_blur_configure( 0 );

    /* what goes wrong: a frame, then the ways of three surfaces */
    __atomic_store_n( &driver.fail_submits, 5, __ATOMIC_RELAXED );
    opened = gl.opened;
    for (i = 0; i < 12; i++) nvc0_frame( &gl, 6.0 );
    expect( !driver.fail_submits && gl.lost && gl.opened == opened + 1 && wine_nx_gl_present_state() == 2,
            "%u frame lost, and the surface goes over again", gl.lost );
    shared_pitch = 4096;
    wine_nx_framegen_configure( WINE_NX_FRAMEGEN_OFF );
    nvc0_frame( &gl, 6.0 );
    wine_nx_framegen_configure( WINE_NX_FRAMEGEN_LOCKED );
    opened = gl.opened;
    for (i = 0; i < 6; i++) nvc0_frame( &gl, 6.0 );
    expect( gl.opened == opened && !gl.presenter && !wine_nx_gl_present_state() && !screen.windows[0].owner &&
            logged( "rows of 1536 bytes" ), "not for buffers that NVK would read otherwise" );
    shared_pitch = 0;
    for (i = 0; i < 3; i++) nvc0_frame( &gl, 6.0 );
    expect( gl.opened == opened && !gl.presenter, "which are not offered again" );
    wine_nx_framegen_configure( WINE_NX_FRAMEGEN_OFF );
    nvc0_frame( &gl, 6.0 );
    wine_nx_framegen_configure( WINE_NX_FRAMEGEN_LOCKED );
    for (i = 0; i < 6; i++) nvc0_frame( &gl, 6.0 );
    expect( gl.opened == opened + 1 && wine_nx_gl_present_state() == 2, "until it is switched off and on" );
    /* eglDestroySurface */
    if (gl.presenter) egl_presenter->close( gl.presenter );
    wine_nx_gl_present_screen( 0 );
    expect( !driver.swapchains && !loupes && !wine_nx_framegen_active() && !wine_nx_gl_present_state(), "nothing left with the surface" );

    /* 16 bits a pixel, or too small, are the window's */
    memset( &gl, 0, sizeof(gl) );
    wine_nx_gl_present_screen( 1 );
    surface_extent.width = 256;
    surface_extent.height = 144;
    nvc0_follow( &gl );
    expect( gl.count == 3 && !wine_nx_gl_present_state(), "not for 256x144" );
    surface_extent.width = WIDTH;
    surface_extent.height = HEIGHT;
    /* three swapchains of the screen's that go wrong, and it is over */
    for (i = 0; i < 4; i++)
    {
        wine_nx_framegen_configure( WINE_NX_FRAMEGEN_OFF );
        nvc0_frame( &gl, 6.0 );
        wine_nx_framegen_configure( WINE_NX_FRAMEGEN_LOCKED );
        driver.fail_images = i < 3 ? 14 : 0;
        nvc0_frame( &gl, 6.0 );
        expect( !gl.presenter && !wine_nx_gl_present_state(), "without its image %d", 14 );
        nvc0_frame( &gl, 6.0 );
    }
    expect( nx_nvc0_refused && !gl.opened && !driver.swapchains, "nor for a device it always goes wrong on" );
    wine_nx_gl_present_screen( 0 );
    nvc0_forget();
}

/* ------------------------------------------------------------------------- */

static void expect_stop( void )
{
    double begun = wine_nx_framegen_now();
    unsigned int presents;

    wine_nx_framegen_stop();
    begun = wine_nx_framegen_now() - begun;
    presents = driver.presents;
    sleep_ms( 4 * PERIOD );
    expect( begun < 1000.0 && driver.presents == presents && wine_nx_framegen_stopped(),
            "its threads end in %.0f ms and nothing is shown after", begun );
}

/* The end: a program that leaves its swapchain behind, and the launcher, which
 * wants the threads gone whatever the program left. */
static void test_end( void )
{
    struct program p;
    unsigned int i;

    wine_nx_framegen_configure( WINE_NX_FRAMEGEN_LOCKED );
    program_open( &p, WIDTH, HEIGHT, VK_FORMAT_B8G8R8A8_UNORM );
    program_swapchain( &p, 0 );
    for (i = 0; i < 6; i++) program_frame( &p, 6.0 );
    program_close( &p, 1 );
    expect( list_empty( &nx_framegen_devices ) && list_empty( &nx_framegen_swapchains ) && !wine_nx_framegen_active(),
            "nothing is left of either" );

    program_open( &p, WIDTH, HEIGHT, VK_FORMAT_B8G8R8A8_UNORM );
    program_swapchain( &p, 0 );
    for (i = 0; i < 6; i++) program_frame( &p, 6.0 );
    expect_stop();
}

/* The same with an OpenGL program, whose driver goes on: Mesa's thread draws,
 * and the compositor, who shares its display, takes the driver down. */
static void test_zink_end( void )
{
    struct zink z;
    unsigned int i;

    wine_nx_gl_present_init();
    wine_nx_framegen_configure( WINE_NX_FRAMEGEN_LOCKED );
    surface_extent.width = WIDTH;
    surface_extent.height = HEIGHT;
    zink_open( &z, VK_TRUE );
    wine_nx_gl_present_screen( 1 );
    for (i = 0; i < 6; i++) zink_frame( &z, 6.0 );
    expect( wine_nx_gl_present_state() == 2 && wine_nx_framegen_active(), "its frames are frame generation's" );
    expect_stop();
    driver.leaving = 1;
    driver.presents = 0;
    for (i = 0; i < 6; i++) zink_frame( &z, 6.0 );
    expect( z.made == 2 && z.image_count == 3 && driver.presents == 6, "what is still drawn is shown as ever" );
    zink_close( &z );
}

static void test_nvc0_end( void )
{
    struct nvc0 gl = { 0 };
    unsigned int i;

    wine_nx_gl_present_init();
    wine_nx_framegen_configure( WINE_NX_FRAMEGEN_LOCKED );
    surface_extent.width = WIDTH;
    surface_extent.height = HEIGHT;
    wine_nx_gl_present_screen( 1 );
    nvc0_follow( &gl );
    for (i = 0; i < 6; i++) nvc0_frame( &gl, 6.0 );
    expect( wine_nx_gl_present_state() == 2 && wine_nx_framegen_active(), "its frames are frame generation's" );
    expect_stop();
    for (i = 0; i < 6; i++) nvc0_frame( &gl, 6.0 );
    expect( gl.opened == 1 && gl.lost == 1 && gl.plain == 5 && !driver.swapchains && !screen.windows[0].owner,
            "the window has the surface back after %u frame", gl.lost );
}

/* Clarity, and sharpening that fades with distance, over the program's picture:
 * what is shown is what would be of a picture OpenGL's had gone over before. */
static void test_look( void )
{
    static const struct
    {
        unsigned int width, height, larger;     /* the depth buffer, than the picture, 0 without one */
        VkFormat format;
        int clarity, trails, turned, flipped, by_depth, occlusion, framegen, aa, upscaling;
        double mean;
        const char *what;
    } cases[] =
    {
        { SCREEN_WIDTH, SCREEN_HEIGHT, 0, VK_FORMAT_B8G8R8A8_UNORM, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0.1, "light" },
        { SCREEN_WIDTH, SCREEN_HEIGHT, 0, VK_FORMAT_B8G8R8A8_UNORM, 3, 2, 0, 0, 0, 0, 0, 0, 0, 0.1, "strong, with trails of what stands still" },
        { SCREEN_WIDTH, SCREEN_HEIGHT, 0, VK_FORMAT_B8G8R8A8_SRGB, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0.5, "medium, sRGB" },
        { WIDTH, HEIGHT, 0, VK_FORMAT_R8G8B8A8_UNORM, 2, 0, 0, 0, 0, 0, 1, 1, 1, 0.1, "medium, red first, FXAA before, then FSR and frame generation" },
        { WIDTH, HEIGHT, 1, VK_FORMAT_B8G8R8A8_UNORM, 0, 0, 0, 0, 1, 0, 0, 0, 1, 0.2, "sharp by depth, then FSR" },
        { WIDTH, HEIGHT, 2, VK_FORMAT_B8G8R8A8_SRGB, 2, 1, 1, 0, 1, 0, 0, 0, 1, 0.8, "sharp by a larger buffer, 0 far away, medium, sRGB" },
        { WIDTH, HEIGHT, 1, VK_FORMAT_B8G8R8A8_UNORM, 0, 0, 1, 1, 1, 0, 1, 0, 1, 0.2, "sharp by depth upside down, then FSR and frame generation" },
    };
    const unsigned int bytes = 4 * SCREEN_WIDTH * SCREEN_HEIGHT;
    unsigned char *picture = malloc( bytes ), *clear = malloc( bytes ), *shown = malloc( bytes ), *want = malloc( bytes );
    float *depth = malloc( bytes ), *larger = malloc( 4 * bytes );
    unsigned int c, i, x, y, most, steady, changed, reference = 1;
    double mean;

    for (c = 0; c < ARRAY_SIZE(cases); c++)
    {
        const unsigned int width = cases[c].width, height = cases[c].height, pixels = width * height, by = cases[c].larger;
        const int blue = nx_aa_plain( cases[c].format ) == VK_FORMAT_B8G8R8A8_UNORM;
        const VkExtent2D extent = { width, height };

        scene_draw( &extent, 0.0, picture );
        for (i = 0; i < 4 * pixels; i++) picture[i] = picture[i] * 3 / 4 + 20;
        depth_draw( width, height, cases[c].turned, cases[c].flipped, depth );
        for (y = 0; y < height * by; y++)
            for (x = 0; x < width * by; x++) larger[y * width * by + x] = depth[y / by * width + x / by];
        drawn_depth = by ? larger : NULL;
        drawn_depth_extent = (VkExtent2D){ width * by, height * by };
        nx_upscaling_mode = cases[c].upscaling;
        nx_upscaling_sharpness = cases[c].by_depth ? 0.9f : 0.0f;
        wine_nx_framegen_configure( cases[c].framegen ? WINE_NX_FRAMEGEN_LOCKED : WINE_NX_FRAMEGEN_OFF );
        wine_nx_framegen_depth_configure( cases[c].framegen && by );
        wine_nx_framegen_depth_adjust( WINE_NX_DEPTH_FLIP, cases[c].flipped ? 2 : 0 );
        wine_nx_vk_aa_configure( cases[c].aa, 0.07f, 0, 0, 12 );
        wine_nx_clarity = cases[c].clarity;
        wine_nx_trails = cases[c].trails;
        wine_nx_sharpness_by_depth = cases[c].by_depth;
        smooth_shown( width, height, cases[c].format, picture, c & 1, shown, &steady );
        expect( steady <= 1, "%s: %u of 255 between its frames", cases[c].what, steady );
        expect( logged( cases[c].clarity ? "clarity (" : "sharpening goes by depth" ), "%s: and it is said", cases[c].what );
        wine_nx_clarity = wine_nx_trails = wine_nx_sharpness_by_depth = 0;
        nx_upscaling_sharpness = 0.0f;
        drawn_depth = NULL;

        memcpy( clear, picture, 4 * pixels );
        if (cases[c].flipped) depth_draw( width, height, cases[c].turned, 0, depth );
        if (reference && ((cases[c].aa && !postfx_reference( clear, width, height, blue, cases[c].aa, 0.07f, 0, 0, 12 )) ||
                          !look_reference( clear, by ? depth : NULL, width, height, blue, cases[c].clarity, cases[c].turned, 0.9f )))
        {
            printf( "        no OpenGL here to compare with\n" );
            reference = 0;
        }
        if (!reference) continue;
        for (i = changed = 0; i < pixels; i++) changed += abs( clear[4 * i + 1] - picture[4 * i + 1] ) > 2;
        expect( changed > pixels / 50, "%s: OpenGL's changes %u of %u pixels", cases[c].what, changed, pixels );
        wine_nx_vk_aa_configure( 0, 0, 0, 0, 0 );
        smooth_shown( width, height, cases[c].format, clear, 0, want, &steady );
        mean = apart( shown, want, &most );
        for (i = changed = 0; i < bytes; i++) changed += abs( shown[i] - want[i] ) > (cases[c].mean > 0.3 ? 8 : 3);
        expect( changed <= SCREEN_WIDTH * SCREEN_HEIGHT / 500 && mean < cases[c].mean,
                "%s: %u of 255 off OpenGL's at most, %.4f on average, %u values more than a few", cases[c].what, most, mean, changed );
    }
    wine_nx_framegen_configure( WINE_NX_FRAMEGEN_OFF );
    wine_nx_framegen_depth_configure( 0 );
    wine_nx_framegen_depth_adjust( WINE_NX_DEPTH_FLIP, 0 );
    wine_nx_vk_aa_configure( 0, 0, 0, 0, 0 );
    nx_upscaling_mode = 0;
    nx_upscaling_sharpness = 0.4f;
    free( picture );
    free( clear );
    free( shown );
    free( want );
    free( depth );
    free( larger );
}

/* Bump mapping: as OpenGL's, by the program's depth where there is one, and the
 * light from the same side. */
static void test_bump( void )
{
    static const struct { unsigned int width, height; VkFormat format; int mode, by, turned, flipped, upscaling; double mean; const char *what; }
    cases[] =
    {
        { SCREEN_WIDTH, SCREEN_HEIGHT, VK_FORMAT_B8G8R8A8_UNORM, 1, 0, 0, 0, 0, 0.2, "light" },
        { SCREEN_WIDTH, SCREEN_HEIGHT, VK_FORMAT_R8G8B8A8_UNORM, 3, 0, 0, 0, 0, 0.2, "strong, red first" },
        { SCREEN_WIDTH, SCREEN_HEIGHT, VK_FORMAT_B8G8R8A8_SRGB, 2, 1, 0, 0, 0, 0.5, "medium, by depth, sRGB" },
        { WIDTH, HEIGHT, VK_FORMAT_B8G8R8A8_UNORM, 3, 1, 1, 1, 1, 0.3, "strong, by depth upside down, 0 far away, then FSR" },
    };
    const unsigned int bytes = 4 * SCREEN_WIDTH * SCREEN_HEIGHT;
    unsigned char *picture = malloc( bytes ), *clear = malloc( bytes ), *shown = malloc( bytes ), *want = malloc( bytes );
    float *depth = malloc( bytes );
    unsigned int c, i, most, steady, changed;
    double mean;

    for (c = 0; c < ARRAY_SIZE(cases); c++)
    {
        const unsigned int width = cases[c].width, height = cases[c].height, pixels = width * height;
        const int blue = nx_aa_plain( cases[c].format ) == VK_FORMAT_B8G8R8A8_UNORM;
        const VkExtent2D extent = { width, height };

        scene_draw( &extent, 0.0, picture );
        for (i = 0; i < 4 * pixels; i++) picture[i] = picture[i] * 3 / 4 + 20;
        depth_draw( width, height, cases[c].turned, cases[c].flipped, depth );
        drawn_depth = cases[c].by ? depth : NULL;
        drawn_depth_extent = extent;
        nx_upscaling_mode = cases[c].upscaling;
        nx_upscaling_sharpness = 0.0f;
        wine_nx_framegen_depth_adjust( WINE_NX_DEPTH_FLIP, cases[c].flipped ? 2 : 0 );
        wine_nx_bump_mapping = cases[c].mode;
        smooth_shown( width, height, cases[c].format, picture, c & 1, shown, &steady );
        expect( steady <= 1, "%s: %u of 255 between its frames", cases[c].what, steady );
        expect( logged( "and bump mapping (" ) && (!cases[c].by || logged( "bump mapping goes by depth" )), "%s: and it is said", cases[c].what );
        wine_nx_bump_mapping = 0;
        drawn_depth = NULL;
        memcpy( clear, picture, 4 * pixels );
        if (cases[c].flipped) depth_draw( width, height, cases[c].turned, 0, depth );
        if (!bump_reference( clear, cases[c].by ? depth : NULL, width, height, blue, cases[c].mode, cases[c].turned ))
        {
            printf( "        no OpenGL here to compare with\n" );
            break;
        }
        for (i = changed = 0; i < pixels; i++) changed += abs( clear[4 * i + 1] - picture[4 * i + 1] ) > 2;
        expect( changed > pixels / 50, "%s: OpenGL's changes %u of %u pixels", cases[c].what, changed, pixels );
        smooth_shown( width, height, cases[c].format, clear, 0, want, &steady );
        mean = apart( shown, want, &most );
        for (i = changed = 0; i < bytes; i++) changed += abs( shown[i] - want[i] ) > (cases[c].mean > 0.4 ? 8 : 3);
        expect( changed <= SCREEN_WIDTH * SCREEN_HEIGHT / 500 && mean < cases[c].mean,
                "%s: %u of 255 off OpenGL's at most, %.4f on average, %u values more than a few", cases[c].what, most, mean, changed );
    }
    wine_nx_framegen_depth_adjust( WINE_NX_DEPTH_FLIP, 0 );
    nx_upscaling_mode = 0;
    nx_upscaling_sharpness = 0.4f;
    free( picture );
    free( clear );
    free( shown );
    free( want );
    free( depth );
}

/* Trails: a picture gives way to another step by step and is then gone, with
 * them on in a program that began without, and off again. */
static void test_trails( void )
{
    const unsigned int bytes = 4 * WIDTH * HEIGHT, middle = 4 * (SCREEN_HEIGHT / 2 * SCREEN_WIDTH + SCREEN_WIDTH / 2);
    unsigned char *dark = malloc( bytes ), *light = malloc( bytes );
    unsigned int i, last = 255, between = 0;
    struct program p;

    memset( dark, 40, bytes );
    memset( light, 200, bytes );
    drawn_picture = light;
    program_open( &p, WIDTH, HEIGHT, VK_FORMAT_B8G8R8A8_UNORM );
    program_swapchain( &p, 0 );
    for (i = 0; i < 6; i++) program_frame( &p, 0.0 );
    expect( !swapchain_of( &p )->nx_look, "nothing is made without them" );
    wine_nx_trails = LOOK_STRONG;
    for (i = 0; i < 6; i++) program_frame( &p, 0.0 );
    record_shots( 1 );
    drawn_picture = dark;
    for (i = 0; i < 40; i++)    /* at a pace the screen can show */
    {
        program_frame( &p, 0.0 );
        sleep_ms( 10.0 );
    }
    record_shots( 0 );
    for (i = 0; i < screen.shot_count; i++)
    {
        const unsigned int now = screen.shots[i].pixels[middle];

        expect( now <= last, "shot %u: %u after %u", i, now, last );
        between += now > 41 && now < 199 && now != last;
        last = now;
    }
    expect( between >= 3, "%u steps between the two", between );
    /* As many as there can be in half a second, each of which takes next to nothing away. */
    record_shots( 1 );
    while (shots() < 30) program_frame( &p, 0.0 );
    record_shots( 0 );
    expect( screen.shots[screen.shot_count - 1].pixels[middle] == 40, "nothing stays of what is gone: %u",
            screen.shots[screen.shot_count - 1].pixels[middle] );
    wine_nx_trails = 0;
    drawn_picture = light;
    for (i = 0; i < 6; i++) program_frame( &p, 0.0 );
    record_shots( 1 );
    for (i = 0; i < 4 || shots() < 3; i++) program_frame( &p, 0.0 );
    record_shots( 0 );
    expect( screen.shots[screen.shot_count - 1].pixels[middle] == 200, "nor without them: %u",
            screen.shots[screen.shot_count - 1].pixels[middle] );
    expect( !swapchain_of( &p )->nx_look->failed && !p.recreated, "all with one swapchain" );
    program_close( &p, 0 );
    drawn_picture = NULL;
    free( dark );
    free( light );
}

/* FSR's sharpness, another one while the program runs: as if it had begun with it. */
static void test_sharpness( void )
{
    const unsigned int bytes = 4 * SCREEN_WIDTH * SCREEN_HEIGHT;
    unsigned char *picture = malloc( bytes ), *soft = malloc( bytes ), *sharp = malloc( bytes );
    const VkExtent2D extent = { WIDTH, HEIGHT };
    unsigned int i, most, steady;
    struct program p;
    int framegen;

    scene_draw( &extent, 0.0, picture );
    nx_upscaling_mode = 1;
    for (framegen = 0; framegen < 2; framegen++)
    {
        const char *what = framegen ? "with frame generation" : "without frame generation";

        wine_nx_framegen_configure( framegen ? WINE_NX_FRAMEGEN_LOCKED : WINE_NX_FRAMEGEN_OFF );
        nx_upscaling_sharpness = 0.0f;
        smooth_shown( WIDTH, HEIGHT, VK_FORMAT_B8G8R8A8_UNORM, picture, 0, soft, &steady );
        nx_upscaling_sharpness = 1.0f;
        smooth_shown( WIDTH, HEIGHT, VK_FORMAT_B8G8R8A8_UNORM, picture, 0, sharp, &steady );
        apart( soft, sharp, &most );
        expect( most > 10, "%s: %u of 255 between soft and sharp", what, most );
        nx_upscaling_sharpness = 0.0f;
        drawn_picture = picture;
        program_open( &p, WIDTH, HEIGHT, VK_FORMAT_B8G8R8A8_UNORM );
        program_swapchain( &p, 0 );
        for (i = 0; i < 8; i++) program_frame( &p, 0.0 );
        for (i = 0; i < 3; i++)
        {
            int k;

            wine_nx_sharpness_configure( i & 1 ? 0.0f : 1.0f );
            for (k = 0; k < 8; k++) program_frame( &p, 0.0 );
            record_shots( 1 );
            for (k = 0; k < 4 || shots() < 3; k++) program_frame( &p, 0.0 );
            record_shots( 0 );
            apart( screen.shots[screen.shot_count - 1].pixels, i & 1 ? soft : sharp, &most );
            expect( most <= 1, "%s, step %u: %u of 255 off one that began so", what, i, most );
        }
        expect( !p.recreated, "%s: with one swapchain", what );
        program_close( &p, 0 );
        drawn_picture = NULL;
    }
    wine_nx_framegen_configure( WINE_NX_FRAMEGEN_OFF );
    nx_upscaling_mode = 0;
    nx_upscaling_sharpness = 0.4f;
    free( picture );
    free( soft );
    free( sharp );
}

/* ------------------------------------------------------------------------- */

int main( int argc, char **argv )
{
    static const struct { const char *name; void (*test)( void ); int alone; } tests[] =
    {
        { "without", test_without }, { "frames", test_frames }, { "picture", test_picture }, { "place", test_place },
        { "over", test_over }, { "scanlines", test_scanlines }, { "grain", test_grain }, { "edges", test_edges }, { "smooth", test_smooth },
        { "occlusion", test_occlusion }, { "bloom", test_bloom }, { "look", test_look }, { "bump", test_bump }, { "trails", test_trails }, { "sharpness", test_sharpness },
        { "counter", test_counter }, { "displaced", test_displaced }, { "taken", test_taken }, { "unmade", test_unmade },
        { "device", test_device }, { "refused", test_refused },
        { "blind", test_blind }, { "zink", test_zink }, { "zink-refused", test_zink_refused }, { "nvc0", test_nvc0 },
        { "end", test_end, 1 }, { "zink-end", test_zink_end, 1 }, { "nvc0-end", test_nvc0_end, 1 },
    };
    static struct user_driver_funcs funcs;
    void *library = dlopen( "libvulkan.so.1", RTLD_NOW );
    pthread_mutexattr_t attr;
    unsigned int i;
    int k, chosen = 0;

    setvbuf( stdout, NULL, _IOLBF, 0 );
    for (k = 1; k < argc; k++)
        if (!strcmp( argv[k], "-v" )) verbose++;
        else chosen++;
    if (!library || !(host.vkGetInstanceProcAddr = (PFN_vkGetInstanceProcAddr)dlsym( library, "vkGetInstanceProcAddr" )))
    {
        printf( "no Vulkan here\n" );
        return 1;
    }
    pthread_mutexattr_init( &attr );
    pthread_mutexattr_settype( &attr, PTHREAD_MUTEX_RECURSIVE );
    pthread_mutex_init( &real_lock, &attr );
    pthread_mutex_init( &screen.lock, NULL );
    pthread_cond_init( &screen.changed, NULL );
    funcs.pVulkanInit = test_vulkan_init;
    user_driver = &funcs;
    if (!(vk = __wine_get_vulkan_driver( WINE_VULKAN_DRIVER_VERSION )))
    {
        printf( "no Vulkan of win32u's\n" );
        return 1;
    }
    for (i = 0; i < ARRAY_SIZE(tests); i++)
    {
        int had = failures + complaints, wanted = !chosen;
        double begun = wine_nx_framegen_now();

        for (k = 1; k < argc; k++) wanted |= !strcmp( argv[k], tests[i].name );
        if (!wanted) continue;
        if (tests[i].alone && chosen != 1)
        {
            const char *args[] = { argv[0], tests[i].name, verbose ? "-v" : NULL, NULL };
            int status = -1;
            pid_t child;

            if (!(child = fork()))
            {
                execv( "/proc/self/exe", (char **)args );
                _exit( 1 );
            }
            if (child < 0 || waitpid( child, &status, 0 ) != child || status) failures++;
            continue;
        }
        testing = tests[i].name;
        if (verbose) printf( "%s\n", testing );
        driver.refused_creates = 0;
        nx_present_mode = VK_PRESENT_MODE_IMMEDIATE_KHR;
        surface_extent.width = SCREEN_WIDTH;
        surface_extent.height = SCREEN_HEIGHT;
        tests[i].test();
        printf( "%-12s %s, %.1f s\n", testing, failures + complaints == had ? "ok" : "FAILED",
                (wine_nx_framegen_now() - begun) / 1000.0 );
    }
    printf( "win32u's Vulkan with frame generation%s: ", driver.validated ? ", with Khronos' validation" : "" );
    if (failures || complaints) printf( "%d wrong, %d complaints\n", failures, complaints );
    else printf( "ok\n" );
    return failures || complaints;
}
