/* Host test: win32u's Vulkan (dlls/win32u/vulkan.c) with frame generation
 * (source/framegen.c) behind it, both as they are and win32u's with the
 * console's switches. Below them is Mesa's lavapipe made to look like the
 * console's driver: a device whose family has a queue more than it says, and
 * a screen in memory with swapchains of three images, one of them acquired at
 * a time. It holds win32u to Vulkan's rules, a queue used by one thread at a
 * time among them, with Khronos' validation for the rest where that is
 * installed. Above them is a program that calls what winevulkan's thunks do,
 * in DXVK's order.
 *
 *   vulkan_framegen [-v] [test...]    -v: what is logged, and what is right
 *
 * How the frames made look and when they are shown is tests/framegen.c's. */
#include "../../dlls/win32u/vulkan.c"
#include "../../dlls/win32u/winnx_fps.h"

#include <dlfcn.h>
#include <math.h>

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
    frame->y = clear ? 0 : 200;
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

/* LSFG-VK, which is not built here (it needs a file of the user's own): what
 * is given to it when it is on. */
struct wine_nx_lsfg { unsigned int presents; };
static struct wine_nx_lsfg lsfg;
static int lsfg_on, lsfg_swapchains;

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
                          const VkPresentInfoKHR *info, VkResult *result )
{
    if (state) state->presents++;
    return 0;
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
    F(vkQueueSubmit2) F(vkQueueWaitIdle) F(vkResetFences) F(vkWaitForFences)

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
    int validated;
    /* what goes wrong */
    int no_more_queues, no_clock;
    int fail_images;                    /* images until one cannot be made; 0 never */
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
    VkResult res = host.vkQueueSubmit( driver.queue, count, infos, fence );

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

/* An image of a program's or of frame generation's, or the one that fails. */
static VkResult drv_vkCreateImage( VkDevice device, const VkImageCreateInfo *info, const VkAllocationCallbacks *allocator,
                                   VkImage *ret )
{
    if (driver.fail_images && !--driver.fail_images) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    return host.vkCreateImage( device, info, allocator, ret );
}

static VkResult drv_vkGetPhysicalDeviceSurfaceCapabilitiesKHR( VkPhysicalDevice physical, VkSurfaceKHR surface,
                                                               VkSurfaceCapabilitiesKHR *caps )
{
    memset( caps, 0, sizeof(*caps) );
    caps->minImageCount = caps->maxImageCount = 3;
    caps->currentExtent.width = SCREEN_WIDTH;
    caps->currentExtent.height = SCREEN_HEIGHT;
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
            (info->imageFormat == VK_FORMAT_B8G8R8A8_UNORM || info->imageFormat == VK_FORMAT_R8G8B8A8_UNORM) &&
            info->imageArrayLayers == 1 && info->imageSharingMode == VK_SHARING_MODE_EXCLUSIVE,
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
    for (i = 0; i < info->enabledExtensionCount; i++) extensions[i] = info->ppEnabledExtensionNames[i];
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
    F(vkDestroySwapchainKHR) F(vkDeviceWaitIdle) F(vkGetDeviceQueue) F(vkGetDeviceQueue2) F(vkGetSwapchainImagesKHR)
    F(vkQueuePresentKHR) F(vkQueueSubmit) F(vkQueueSubmit2) F(vkQueueWaitIdle) F(vkReleaseSwapchainImagesKHR)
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
    features13.synchronization2 = VK_TRUE;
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

static void program_draw( struct program *p )
{
    const unsigned int t = p->turn % TURNS;
    VkPipelineStageFlags stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
    VkCommandBuffer cmd = p->turns[t].cmd, client = (VkCommandBuffer)&p->turns[t].client_cmd;
    VkSemaphore wait = p->turns[t].acquired, signal = p->turns[t].drawn;
    VkSubmitInfo submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO };
    VkBufferImageCopy copy = whole_copy( p->extent );

    scene_draw( &p->extent, p->shift, p->turns[t].mapped );
    cmd_begin( cmd );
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
    char line[1024];

    if (wine_nx_framegen_report( line, sizeof(line) ) && verbose) printf( "        %s\n", line );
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
static double apart( const unsigned char *a, const unsigned char *b, unsigned int *most )
{
    double sum = 0.0;
    unsigned int i;

    *most = 0;
    for (i = 0; i < 4 * SCREEN_WIDTH * SCREEN_HEIGHT; i++)
    {
        const unsigned int off = abs( a[i] - b[i] );

        if (i % 4 == 3) continue;
        if (off > *most) *most = off;
        sum += off;
    }
    return sum / (3.0 * SCREEN_WIDTH * SCREEN_HEIGHT);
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

/* What goes over the frames: the keyboard, a see-through one, the magnifier. */
static void test_over( void )
{
    struct program p;
    unsigned int i, kind, white, inside, fresh, changed;
    const unsigned char *pixels;
    unsigned char *without = malloc( 4 * SCREEN_WIDTH * SCREEN_HEIGHT );

    wine_nx_framegen_configure( WINE_NX_FRAMEGEN_LOCKED );
    for (kind = 0; kind < 3; kind++)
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
        for (i = 0; i < 5; i++) program_frame( &p, 0.0 );
        record_shots( 1 );
        for (i = 0; i < 6; i++) program_frame( &p, 0.0 );
        /* its picture changes, while it is shown */
        panel += kind < 2;
        for (i = 0; i < 4; i++) program_frame( &p, 0.0 );
        record_shots( 0 );
        for (i = fresh = white = changed = 0; i < screen.shot_count; i++)
        {
            if (!screen.shots[i].fresh) continue;
            fresh++;
            pixels = screen.shots[i].pixels + 4 * (250 * SCREEN_WIDTH + 160);
            inside = pixels[0] == 255 && pixels[1] == 255 && pixels[2] == 255;
            pixels = screen.shots[i].pixels + 4 * (190 * SCREEN_WIDTH + 160);
            white += inside && !memcmp( pixels, without + 4 * (190 * SCREEN_WIDTH + 160), 3 );
            changed += apart( screen.shots[i].pixels, without, &inside ) > 0.5;
        }
        if (kind < 2) expect( fresh > 10 && white == fresh, "the keyboard%s is over %u of %u pictures",
                              kind ? ", see-through," : "", white, fresh );
        else expect( fresh > 10 && changed == fresh, "the magnifier is over %u of %u pictures", changed, fresh );
        expect( !logged( "could not" ), "all of it could be set up" );
        panel = panel_clear = finger = 0;
        for (i = 0; i < 6; i++) program_frame( &p, 0.0 );
        record_shots( 1 );
        while (shots() < 3) program_frame( &p, 0.0 );
        record_shots( 0 );
        expect( apart( screen.shots[2].pixels, without, &inside ) < 0.5, "and gone with it" );
        program_close( &p, 0 );
    }
    free( without );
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
    unsigned int i, old;

    wine_nx_framegen_configure( WINE_NX_FRAMEGEN_ADAPTIVE );
    for (old = 0; old < 2; old++)
    {
        program_open( &p, WIDTH, HEIGHT, VK_FORMAT_B8G8R8A8_UNORM );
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
        expect( swapchain_of( &p )->nx_framegen && wine_nx_framegen_active(), "with frame generation each time" );
        expect( !driver.released && !driver.refused_creates, "no image of the program's was given to the screen" );
        /* and one taken for good, that the program never hears of */
        wine_nx_vk_displace_screen();
        program_close( &p, 0 );
    }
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
    __atomic_store_n( &swapchain_of( &p )->nx_acquired, 0, __ATOMIC_RELAXED );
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

/* The end: a program that leaves its swapchain behind, and the launcher, which
 * wants the threads gone whatever the program left. */
static void test_end( void )
{
    struct program p;
    unsigned int i;
    double begun;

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
    begun = wine_nx_framegen_now();
    wine_nx_framegen_stop();
    begun = wine_nx_framegen_now() - begun;
    i = driver.presents;
    sleep_ms( 4 * PERIOD );
    expect( begun < 1000.0 && driver.presents == i, "its threads end in %.0f ms and nothing is shown after", begun );
    program_close( &p, 0 );
}

/* ------------------------------------------------------------------------- */

int main( int argc, char **argv )
{
    static const struct { const char *name; void (*test)( void ); } tests[] =
    {
        { "without", test_without }, { "frames", test_frames }, { "picture", test_picture }, { "over", test_over },
        { "counter", test_counter }, { "displaced", test_displaced }, { "device", test_device }, { "refused", test_refused },
        { "blind", test_blind }, { "end", test_end },
    };
    static struct user_driver_funcs funcs;
    void *library = dlopen( "libvulkan.so.1", RTLD_NOW );
    pthread_mutexattr_t attr;
    unsigned int i;
    int k, chosen = 0;

    setvbuf( stdout, NULL, _IOLBF, 0 );
    for (k = 1; k < argc; k++)
        if (!strcmp( argv[k], "-v" )) verbose++;
        else chosen = 1;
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
        testing = tests[i].name;
        if (verbose) printf( "%s\n", testing );
        driver.refused_creates = 0;
        nx_present_mode = VK_PRESENT_MODE_IMMEDIATE_KHR;
        tests[i].test();
        printf( "%-10s %s, %.1f s\n", testing, failures + complaints == had ? "ok" : "FAILED",
                (wine_nx_framegen_now() - begun) / 1000.0 );
    }
    printf( "win32u's Vulkan with frame generation%s: ", driver.validated ? ", with Khronos' validation" : "" );
    if (failures || complaints) printf( "%d wrong, %d complaints\n", failures, complaints );
    else printf( "ok\n" );
    return failures || complaints;
}
