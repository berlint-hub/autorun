/*
 * Vulkan display driver loading
 *
 * Copyright (c) 2017 Roderick Colenbrander
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA 02110-1301, USA
 */

#if 0
#pragma makedep unix
#endif

#include "config.h"

#include <math.h>
#include <errno.h>
#include <dlfcn.h>
#include <pthread.h>
#include <unistd.h>
#include <time.h>

#include "ntstatus.h"
#define WIN32_NO_STATUS
#include "win32u_private.h"
#include "ntuser_private.h"

WINE_DEFAULT_DEBUG_CHANNEL(vulkan);

#ifdef WINE_NX_SWAP_POC
#include "../ntdll/unix/horizon_swap.h"
#endif

static PFN_vkGetDeviceProcAddr p_vkGetDeviceProcAddr;
static PFN_vkGetInstanceProcAddr p_vkGetInstanceProcAddr;
static PFN_vkCreateInstance p_vkCreateInstance;
static PFN_vkEnumerateInstanceExtensionProperties p_vkEnumerateInstanceExtensionProperties;

static void *vulkan_handle;
static struct vulkan_funcs vulkan_funcs;
static pthread_mutex_t present_lock = PTHREAD_MUTEX_INITIALIZER;

#ifdef WINE_NX_LSFG
#include "../../horizon-wine/source/lsfg.h"
#endif
#ifdef __SWITCH__
#include "../../horizon-wine/source/osk.h"
#include "../../horizon-wine/source/fpslocker.h"
#include "../../horizon-wine/source/gl_render_scale.h"

extern int wine_nx_render_width __attribute__((weak));
extern int wine_nx_render_height __attribute__((weak));

/* The size a swapchain of width x height (a game's, in its own client
 * coordinates) is made at under the render resolution forced on the program:
 * the pattern's largest shape that fits inside the setting, at least 320x200,
 * never larger than the client. 1 with the size, 0 for the game's own.
 *
 * A smaller swapchain than the screen's already takes the fullscreen hack's
 * path (nx_scaled_host_extent): the host images are the screen's, and the
 * game's images are scaled into them by the compute blit, EASU when the
 * Upscaling setting says FSR. The surface's capabilities give the program
 * this smaller size (its current, smallest and largest extent), so that it
 * makes its swapchain at it and draws all of its picture into it; its
 * swapchain then fits the window (extents_equals). */
static BOOL nx_forced_render_extent( UINT width, UINT height, VkExtent2D *extent )
{
    int w, h;

    if (!&wine_nx_render_width || !&wine_nx_render_height) return FALSE;
    if (!gl_render_size( wine_nx_render_width, wine_nx_render_height, width, height, &w, &h )) return FALSE;
    if (w < 320 || h < 200) return FALSE;
    extent->width = w;
    extent->height = h;
    return TRUE;
}
#include "../../horizon-wine/source/touch_loupe.h"
extern int wine_nx_loupe_state( int *x, int *y, int *width, int *height, int *zoom );
extern void wine_nx_loupe_drawable_add( int delta );
#endif
#ifdef WINE_NX_MESA_SWITCH
#include "../../horizon-wine/source/framegen.h"
#include "../../horizon-wine/source/framegen_depth.h"
#endif
#ifdef __SWITCH__
#include "../../horizon-wine/source/picture_place.h"
extern int wine_nx_picture_mode __attribute__((weak));  /* runtime.c: one of enum picture_mode */
#include "../../horizon-wine/source/scanlines.h"

/* The Scanlines setting (scanlines.h), winnx_opengl.c's as well. Read at each
 * present: Carafe's menu changes it while the program runs. */
int wine_nx_scanlines;

void wine_nx_scanlines_configure( int strength, int coarse )
{
    if (strength < SCANLINES_OFF || strength >= SCANLINES_STRENGTHS) strength = SCANLINES_OFF;
    __atomic_store_n( &wine_nx_scanlines, strength ? strength | (coarse ? SCANLINES_COARSE : 0) : 0, __ATOMIC_RELAXED );
}

int wine_nx_film_grain;

void wine_nx_film_grain_configure( int strength )
{
    if (strength < FILM_GRAIN_OFF || strength >= FILM_GRAIN_STRENGTHS) strength = FILM_GRAIN_OFF;
    __atomic_store_n( &wine_nx_film_grain, strength, __ATOMIC_RELAXED );
}

int wine_nx_vignette, wine_nx_round_corners;

void wine_nx_vignette_configure( int strength )
{
    if (strength < VIGNETTE_OFF || strength >= VIGNETTE_STRENGTHS) strength = VIGNETTE_OFF;
    __atomic_store_n( &wine_nx_vignette, strength, __ATOMIC_RELAXED );
}

void wine_nx_round_corners_configure( int size )
{
    if (size < ROUND_CORNERS_OFF || size >= ROUND_CORNERS_SIZES) size = ROUND_CORNERS_OFF;
    __atomic_store_n( &wine_nx_round_corners, size, __ATOMIC_RELAXED );
}
#endif

/* The Upscaling setting a scaled swapchain is made with: 0 bilinear, 1 FSR 1.0
 * (EASU then RCAS, tools/fshack_*.comp), 2 whole-pixel steps with nearest
 * sampling. sharpness is 0 to 1 of RCAS's range. Only the Switch runtime sets
 * them (wine_nx_upscaling_configure). */
static int nx_upscaling_mode;
static float nx_upscaling_sharpness = 0.4f;

#if defined(__SWITCH__) && defined(WINE_NX_MESA_SWITCH)
/* mesa-switch's loaderless NVK (build-mesa-switch.sh) is linked into the Switch
 * runtime, which has no dynamic linker. */
extern PFN_vkVoidFunction wine_nx_vkGetDeviceProcAddr( VkDevice device, const char *name ) __asm__("vkGetDeviceProcAddr");
extern PFN_vkVoidFunction wine_nx_vkGetInstanceProcAddr( VkInstance instance, const char *name ) __asm__("vkGetInstanceProcAddr");
extern VkResult wine_nx_vk_allocate_shared_memory( VkDevice device,
                                                    const VkMemoryAllocateInfo *allocate_info,
                                                    uint32_t nvmap_id, VkDeviceMemory *memory_out );
extern BOOL wine_nx_vk_export_memory( VkDeviceMemory memory, uint32_t *nvmap_id,
                                      void **reference );

static uint64_t nx_frame_interval;
static VkPresentModeKHR nx_present_mode = VK_PRESENT_MODE_FIFO_KHR;

void wine_nx_graphics_configure( int frame_limit, int vsync )
{
    nx_frame_interval = frame_limit > 0 ? 1000000000ull / frame_limit : 0;
    nx_present_mode = vsync ? VK_PRESENT_MODE_FIFO_KHR : VK_PRESENT_MODE_IMMEDIATE_KHR;
}

void wine_nx_upscaling_configure( int mode, float sharpness )
{
    nx_upscaling_mode = mode;
    nx_upscaling_sharpness = sharpness;
}

/* The sharpness alone, while the program runs (Carafe's menu). */
void wine_nx_sharpness_configure( float sharpness )
{
    __atomic_store( &nx_upscaling_sharpness, &sharpness, __ATOMIC_RELAXED );
}

static float nx_sharpness(void)
{
    float sharpness;

    __atomic_load( &nx_upscaling_sharpness, &sharpness, __ATOMIC_RELAXED );
    return sharpness;
}

/* FPSLocker's target and the panel's rate (saltynx.c). */
extern int wine_nx_fps_lock_target __attribute__((weak));
extern int wine_nx_fps_lock_panel __attribute__((weak));

static void nx_pace_present( uint64_t *previous, VkPresentModeKHR mode )
{
    struct timespec now, delay;
    uint64_t time, remaining, interval = nx_frame_interval;
    int target = &wine_nx_fps_lock_target ? __atomic_load_n( &wine_nx_fps_lock_target, __ATOMIC_ACQUIRE ) : 0;
    int panel = &wine_nx_fps_lock_panel ? __atomic_load_n( &wine_nx_fps_lock_panel, __ATOMIC_RELAXED ) : 0;

    /* FPSLocker's target (fpslocker.h): a FIFO swapchain on a panel running
     * at the target, as display sync puts it, needs nothing more. On a panel at
     * a multiple of it or at another rate, frames wait for their time here,
     * unless the frame limit of the game's settings is the lower. */
    if (target > 0 && 1000000000ull / target > interval &&
        !(mode == VK_PRESENT_MODE_FIFO_KHR && fpslocker_swap_interval( target, panel ) == 1))
        interval = 1000000000ull / target;
    if (!interval || clock_gettime( CLOCK_MONOTONIC, &now )) return;
    time = (uint64_t)now.tv_sec * 1000000000ull + now.tv_nsec;
    if (*previous && time < *previous + interval)
    {
        remaining = *previous + interval - time;
        delay.tv_sec = remaining / 1000000000ull;
        delay.tv_nsec = remaining % 1000000000ull;
        while (nanosleep( &delay, &delay ) && errno == EINTR) {}
        if (clock_gettime( CLOCK_MONOTONIC, &now )) return;
        time = (uint64_t)now.tv_sec * 1000000000ull + now.tv_nsec;
    }
    *previous = time;
}
#endif

#ifdef __SWITCH__
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>

/* [NXVK] lines in the runtime's log: this build keeps no TRACE output. */
extern void wine_nx_runtime_trace( const char *msg ) __attribute__((weak));

static void nx_vk_trace( const char *format, ... )
{
    char buffer[320];
    va_list args;

    if (!&wine_nx_runtime_trace) return;
    va_start( args, format );
    vsnprintf( buffer, sizeof(buffer), format, args );
    va_end( args );
    wine_nx_runtime_trace( buffer );
}

extern void horizon_get_address_space_limits( void **start, void **limit );

static BOOL nx_uses_32bit_address_space(void)
{
    static int is_32bit = -1;
    void *start, *limit;

    if (is_32bit >= 0) return is_32bit;
    horizon_get_address_space_limits( &start, &limit );
    is_32bit = (ULONG_PTR)limit <= 0x100000000;
    return is_32bit;
}
#endif

WINE_DECLARE_DEBUG_CHANNEL(fps);

static const struct vulkan_driver_funcs *driver_funcs;
static int fshack_enabled = -1;

static const UINT EXTERNAL_MEMORY_WIN32_BITS = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT |
                                               VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_KMT_BIT |
                                               VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT |
                                               VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_KMT_BIT |
                                               VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_HEAP_BIT |
                                               VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_RESOURCE_BIT;
static const UINT EXTERNAL_SEMAPHORE_WIN32_BITS = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_WIN32_BIT |
                                                  VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_WIN32_KMT_BIT |
                                                  VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_D3D12_FENCE_BIT;
static const UINT EXTERNAL_FENCE_WIN32_BITS = VK_EXTERNAL_FENCE_HANDLE_TYPE_OPAQUE_WIN32_BIT |
                                              VK_EXTERNAL_FENCE_HANDLE_TYPE_OPAQUE_WIN32_KMT_BIT;

#define ROUND_SIZE(size, mask) ((((SIZE_T)(size) + (mask)) & ~(SIZE_T)(mask)))

static BOOL use_external_memory(void)
{
#ifdef __SWITCH__
    return TRUE;
#else
    return zero_bits != 0;
#endif
}

struct mempool
{
    struct mempool *next;
    size_t mem_used;
    char mem[2048];
};

static void mem_free( struct mempool *pool )
{
    struct mempool *iter, *next = pool->next;
    while ((iter = next)) { next = iter->next; free( iter ); }
    pool->mem_used = 0;
    pool->next = NULL;
}

static void *mem_alloc( struct mempool *pool, size_t size )
{
    struct mempool *next = pool;
    if (pool->mem_used + size > sizeof(pool->mem)) next = pool->next;
    if (next && next->mem_used <= sizeof(next->mem) && next->mem_used + size <= sizeof(next->mem))
    {
        void *ret = next->mem + next->mem_used;
        next->mem_used += ROUND_SIZE( size, sizeof(UINT64) - 1 );
        return ret;
    }
    if (!(next = malloc( max( sizeof(*next), offsetof(struct mempool, mem[size]) ) ))) return NULL;
    next->next = pool->next;
    next->mem_used = size;
    pool->next = next;
    return next->mem;
}

struct instance
{
    struct vulkan_instance obj;
    BOOL enable_win32_surface;

    struct list utils_messengers;
    struct list report_callbacks;

    struct rb_tree objects;
    pthread_rwlock_t objects_lock;
};

static struct instance *instance_from_handle( VkInstance handle )
{
    struct vulkan_instance *object = vulkan_instance_from_handle( handle );
    return CONTAINING_RECORD( object, struct instance, obj );
}

struct device_memory
{
    struct vulkan_device_memory obj;
    VkDeviceSize size;
    void *vm_map;

    D3DKMT_HANDLE local;
    D3DKMT_HANDLE global;
    HANDLE shared;

    D3DKMT_HANDLE sync;
    D3DKMT_HANDLE mutex;
    VkSemaphore semaphore;
    UINT64 semaphore_value;
};

static inline struct device_memory *device_memory_from_handle( VkDeviceMemory handle )
{
    struct vulkan_device_memory *obj = vulkan_device_memory_from_handle( handle );
    return CONTAINING_RECORD( obj, struct device_memory, obj );
}

struct surface
{
    struct vulkan_surface obj;
    struct client_surface *client;
    HWND hwnd;
};

static struct surface *surface_from_handle( VkSurfaceKHR handle )
{
    struct vulkan_surface *obj = vulkan_surface_from_handle( handle );
    return CONTAINING_RECORD( obj, struct surface, obj );
}

/* Return whether integer scaling is on */
static BOOL fs_hack_is_integer(void)
{
    static int is_int = -1;
    if (nx_upscaling_mode == 2) return TRUE;
    if (is_int < 0)
    {
        const char *e = getenv( "WINE_FULLSCREEN_INTEGER_SCALING" );
        is_int = e && strcmp( e, "0" );
        TRACE( "is_integer_scaling: %s\n", is_int ? "TRUE" : "FALSE" );
    }
    return is_int;
}

struct fs_hack_image
{
    uint32_t cmd_queue_idx;
    VkCommandBuffer cmd;
    VkImage swapchain_image;
    VkImage user_image;
    VkSemaphore blit_finished;
    VkImageView user_view, blit_view;
    VkDescriptorSet descriptor_set;
    /* FSR: the game's image read as UNORM, and what EASU leaves for RCAS */
    VkImageView gamma_view, mid_view;
    VkImage mid_image;
    float strength;             /* of the sharpening cmd was recorded with */
};

static const char *debugstr_vkextent2d( const VkExtent2D *ext )
{
    if (!ext) return "(null)";
    return wine_dbg_sprintf( "(%d,%d)", (int)ext->width, (int)ext->height );
}

#ifdef __SWITCH__
/* Where the screen shows a swapchain's picture of another size than its own,
 * and how the blit draws it there (nx_place_picture). */
struct nx_picture
{
    float left, top, width, height;     /* in the screen's pixels, past its edges where the picture is cropped */
    BOOL whole_steps;                   /* enlarged by a whole number, from the nearest pixel */
    BOOL bars[2];                       /* black at its sides; above and below */
};
#endif

struct swapchain
{
    struct vulkan_swapchain obj;
#ifdef __SWITCH__
    /* The floating keyboard's copy into the host images (nx_osk_present). */
    VkFormat nx_format;
    VkExtent2D nx_extent;
    BOOL nx_osk_usable;
    BOOL nx_menu_drawable;
    BOOL nx_readable;           /* the screen's images can be copied from */
    struct nx_osk_overlay *nx_osk;
    struct nx_scan_overlay *nx_scan;
    /* The program's own images, for its anti-aliasing (winnx_aa.h). */
    BOOL nx_aa_usable;
    VkFormat nx_aa_format;
    VkExtent2D nx_aa_extent;
    struct nx_aa *nx_aa;
#ifdef WINE_NX_MESA_SWITCH
    BOOL nx_ao_usable;                  /* likewise for ambient occlusion (winnx_ao.h) */
    struct nx_ao *nx_ao;
    BOOL nx_bloom_usable;               /* and for bloom (winnx_bloom.h) */
    struct nx_bloom *nx_bloom;
    struct nx_look *nx_look;            /* clarity, trails, bump mapping and sharpening by depth (winnx_look.h), if bloom can be */
    BOOL nx_far;                        /* that last one sharpens this frame, and the scaler does not */
    float nx_strength;                  /* of the scaler's sharpening */
#endif
    struct vulkan_device *nx_device;    /* the program's on the screen, and OpenGL's */
    BOOL nx_displaced;                  /* it has lost the screen, and only its images are left of it */
    BOOL nx_loupe_usable;
    struct nx_loupe_overlay *nx_loupe;
    struct nx_picture nx_picture;
#endif
#ifdef WINE_NX_MESA_SWITCH
    uint64_t nx_last_present;
    VkPresentModeKHR nx_present_mode;
    /* Set when the program draws in frame generation's images. */
    struct nx_framegen_device *nx_framegen_device;
    struct wine_nx_framegen *nx_framegen;
    struct list nx_framegen_entry;
    BOOL nx_gl_wanted;          /* Zink's (winnx_gl_present.h): made for frame generation, whether it got it or not */
#endif
#ifdef WINE_NX_LSFG
    struct wine_nx_lsfg *lsfg;
    unsigned int lsfg_acquires;
#endif
    struct surface *surface;
    VkExtent2D extents;

    /* fs hack data below */
    UINT fshack_dpi;
    VkExtent2D host_extents;
    VkCommandPool *cmd_pools; /* VkCommandPool[device->queue_count] */
    VkDeviceMemory user_image_memory;
    uint32_t n_images;
    struct fs_hack_image *fs_hack_images; /* struct fs_hack_image[n_images] */
    VkSampler sampler;
    VkDescriptorPool descriptor_pool;
    VkDescriptorSetLayout descriptor_set_layout;
    VkPipelineLayout pipeline_layout;
    VkPipeline pipeline;
    BOOL fsr;                /* pipeline is EASU, and rcas_pipeline follows it */
    VkPipeline rcas_pipeline;
};

#ifdef __SWITCH__
static void nx_osk_free( struct vulkan_device *device, struct nx_osk_overlay *osk );
static void nx_scan_free( struct vulkan_device *device, struct nx_scan_overlay *scan );
static void nx_aa_free( struct vulkan_device *device, struct nx_aa *aa );
static void nx_aa_device_features( struct vulkan_instance *instance, VkPhysicalDevice physical_device,
                                   VkPhysicalDeviceFeatures *features );
static VkImageUsageFlags nx_aa_usage( const VkSwapchainCreateInfoKHR *info, VkImageUsageFlags supported );
#ifdef WINE_NX_MESA_SWITCH
static BOOL nx_ao_on(void);
static void nx_ao_free( struct vulkan_device *device, struct nx_ao *ao );
static VkImageUsageFlags nx_ao_usage( const VkSwapchainCreateInfoKHR *info, VkImageUsageFlags supported );
static void nx_bloom_free( struct vulkan_device *device, struct nx_bloom *bloom );
static VkImageUsageFlags nx_bloom_usage( const VkSwapchainCreateInfoKHR *info, VkImageUsageFlags supported );
static BOOL nx_far_on(void);
static BOOL nx_bump_on(void);
static void nx_look_free( struct vulkan_device *device, struct nx_look *look );
static void nx_look_strength( struct swapchain *swapchain );
#endif
static void nx_loupe_free( struct vulkan_device *device, struct nx_loupe_overlay *loupe );
static void nx_overlay_wait_idle( struct vulkan_device *device, struct swapchain *swapchain );
#endif

static struct swapchain *swapchain_from_handle( VkSwapchainKHR handle )
{
    struct vulkan_swapchain *obj = vulkan_swapchain_from_handle( handle );
    return CONTAINING_RECORD( obj, struct swapchain, obj );
}

#ifdef WINE_NX_MESA_SWITCH
/* Frame generation (horizon-wine/source/framegen.c), for a device made while
 * its setting was on, and for OpenGL's (winnx_gl_present.h). The host's device
 * has one more queue than the program asked for, and the program's swapchains
 * give it images of frame generation's to draw in: only the thread there
 * acquires and presents the screen's, on that queue. What it is made of is
 * kept beside the device, whose functions that would touch the queue or a
 * swapchain behind its back go through here. */
struct nx_framegen_device
{
    struct list entry;
    struct vulkan_device *device;
    struct wine_nx_framegen_device *framegen;
    VkQueue queue;
    uint32_t family;
    BOOL refused;               /* no more of the program's swapchains */
    PFN_vkDeviceWaitIdle wait_idle;
    PFN_vkReleaseSwapchainImagesKHR release_images;
};

static pthread_mutex_t nx_framegen_lock = PTHREAD_MUTEX_INITIALIZER;
static struct list nx_framegen_devices = LIST_INIT( nx_framegen_devices );
static struct list nx_framegen_swapchains = LIST_INIT( nx_framegen_swapchains );

static struct nx_framegen_device *nx_framegen_find( VkDevice host_device )
{
    struct nx_framegen_device *framegen, *found = NULL;

    pthread_mutex_lock( &nx_framegen_lock );
    LIST_FOR_EACH_ENTRY( framegen, &nx_framegen_devices, struct nx_framegen_device, entry )
        if (framegen->device->host.device == host_device) found = framegen;
    pthread_mutex_unlock( &nx_framegen_lock );
    return found;
}

/* The driver waits for each queue of the device in turn, with work of its own
 * on it: not while frame generation's thread uses its queue. */
static VkResult nx_framegen_wait_idle( VkDevice host_device )
{
    struct nx_framegen_device *framegen = nx_framegen_find( host_device );
    VkResult res;

    if (!framegen) return VK_ERROR_DEVICE_LOST;
    if (wine_nx_framegen_stopped()) return framegen->wait_idle( host_device );
    wine_nx_framegen_device_lock( framegen->framegen );
    res = framegen->wait_idle( host_device );
    wine_nx_framegen_device_unlock( framegen->framegen );
    return res;
}

/* Images the program acquired and gives back without showing them. */
static VkResult nx_framegen_release_images( VkDevice host_device, const VkReleaseSwapchainImagesInfoKHR *info )
{
    struct nx_framegen_device *framegen = nx_framegen_find( host_device );
    struct swapchain *swapchain;
    BOOL found = FALSE;

    if (!framegen) return VK_ERROR_DEVICE_LOST;
    pthread_mutex_lock( &nx_framegen_lock );
    LIST_FOR_EACH_ENTRY( swapchain, &nx_framegen_swapchains, struct swapchain, nx_framegen_entry )
    {
        if (swapchain->nx_framegen_device != framegen || swapchain->obj.host.swapchain != info->swapchain) continue;
        wine_nx_framegen_release( swapchain->nx_framegen, info->imageIndexCount, info->pImageIndices );
        found = TRUE;
        break;
    }
    pthread_mutex_unlock( &nx_framegen_lock );
    return found ? VK_SUCCESS : framegen->release_images( host_device, info );
}

/* Whether the device a program is about to make is to be made for it. */
static BOOL nx_framegen_for_device( void )
{
    if (!wine_nx_framegen_wanted()) return FALSE;
#ifdef WINE_NX_LSFG
    if (wine_nx_lsfg_wanted())
    {
        nx_vk_trace( "[FRAMEGEN] not on this device: LSFG-VK is on, and makes its frames" );
        return FALSE;
    }
#endif
    return TRUE;
}

/* What the host's device is asked for with frame generation: the program's
 * queues and one more, in the family it draws with. index is that one's. */
static BOOL nx_framegen_add_queue( struct vulkan_physical_device *physical_device, const VkDeviceCreateInfo *create_info,
                                   struct mempool *pool, VkDeviceCreateInfo *with, uint32_t *family, uint32_t *index )
{
    const VkQueueFlags needed = VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT;
    VkQueueFamilyProperties families[16];
    uint32_t count = ARRAY_SIZE(families);
    VkDeviceQueueCreateInfo *queues;
    float *priorities;

    physical_device->instance->p_vkGetPhysicalDeviceQueueFamilyProperties( physical_device->host.physical_device,
                                                                          &count, families );
    for (uint32_t i = 0; i < create_info->queueCreateInfoCount; i++)
    {
        const VkDeviceQueueCreateInfo *asked = &create_info->pQueueCreateInfos[i];

        if (asked->flags || asked->queueFamilyIndex >= count ||
            (families[asked->queueFamilyIndex].queueFlags & needed) != needed)
            continue;
        if (!(queues = mem_alloc( pool, create_info->queueCreateInfoCount * sizeof(*queues) )) ||
            !(priorities = mem_alloc( pool, (asked->queueCount + 1) * sizeof(*priorities) )))
            return FALSE;
        memcpy( queues, create_info->pQueueCreateInfos, create_info->queueCreateInfoCount * sizeof(*queues) );
        memcpy( priorities, asked->pQueuePriorities, asked->queueCount * sizeof(*priorities) );
        priorities[asked->queueCount] = 1.0f;
        queues[i].queueCount = asked->queueCount + 1;
        queues[i].pQueuePriorities = priorities;
        *with = *create_info;
        with->pQueueCreateInfos = queues;
        *family = asked->queueFamilyIndex;
        *index = asked->queueCount;
        return TRUE;
    }
    nx_vk_trace( "[FRAMEGEN] not on this device: it has no queue that both draws and computes" );
    return FALSE;
}

/* The program's calls that tell which its depth buffer is, for frame
 * generation and for ambient occlusion (framegen_depth.h). */
static void nx_depth_device_made( struct vulkan_device *device )
{
    PFN_vkVoidFunction func;

#define USE_VK_FUNC( name ) \
    if ((func = wine_nx_framegen_depth_proc( device->host.device, wine_nx_vkGetDeviceProcAddr, #name, \
                                             (PFN_vkVoidFunction)device->p_##name, FALSE ))) \
        device->p_##name = (void *)func;
    ALL_VK_DEVICE_FUNCS
#undef USE_VK_FUNC
}

/* The device is made, with that queue. */
static void nx_framegen_device_made( struct vulkan_device *device, uint32_t family, uint32_t index )
{
    struct vulkan_physical_device *physical_device = device->physical_device;
    struct wine_nx_framegen_device_info info = {0};
    struct nx_framegen_device *framegen;

    if (!(framegen = calloc( 1, sizeof(*framegen) ))) return;
    device->p_vkGetDeviceQueue( device->host.device, family, index, &framegen->queue );
    info.instance = physical_device->instance->host.instance;
    info.physical = physical_device->host.physical_device;
    info.device = device->host.device;
    info.instance_proc = wine_nx_vkGetInstanceProcAddr;
    info.device_proc = wine_nx_vkGetDeviceProcAddr;
    info.family = family;
    info.queue = framegen->queue;
    if (!framegen->queue || !(framegen->framegen = wine_nx_framegen_device_create( &info )))
    {
        nx_vk_trace( "[FRAMEGEN] not on this device: queue %p, and what it needs could not be made", framegen->queue );
        free( framegen );
        return;
    }
    framegen->device = device;
    framegen->family = family;
    framegen->wait_idle = device->p_vkDeviceWaitIdle;
    framegen->release_images = device->p_vkReleaseSwapchainImagesKHR ? device->p_vkReleaseSwapchainImagesKHR
                                                                     : device->p_vkReleaseSwapchainImagesEXT;
    device->p_vkDeviceWaitIdle = nx_framegen_wait_idle;
    if (device->p_vkReleaseSwapchainImagesKHR) device->p_vkReleaseSwapchainImagesKHR = nx_framegen_release_images;
    if (device->p_vkReleaseSwapchainImagesEXT) device->p_vkReleaseSwapchainImagesEXT = nx_framegen_release_images;
    pthread_mutex_lock( &nx_framegen_lock );
    list_add_tail( &nx_framegen_devices, &framegen->entry );
    pthread_mutex_unlock( &nx_framegen_lock );
}

/* The swapchain's frames no longer go through frame generation; its thread
 * and what it drew with are gone after this. */
static void nx_framegen_swapchain_gone( struct swapchain *swapchain )
{
    if (!swapchain->nx_framegen) return;
    pthread_mutex_lock( &nx_framegen_lock );
    list_remove( &swapchain->nx_framegen_entry );
    pthread_mutex_unlock( &nx_framegen_lock );
    wine_nx_framegen_destroy( swapchain->nx_framegen );
    swapchain->nx_framegen = NULL;
}

/* The device is about to go, and with it the swapchains the program left on
 * it, whose threads look at both until they end. */
static void nx_framegen_device_gone( struct vulkan_device *device )
{
    struct nx_framegen_device *framegen = nx_framegen_find( device->host.device );
    struct swapchain *swapchain, *left;

    if (!framegen)
    {
        wine_nx_framegen_depth_device_gone( device->host.device );
        return;
    }
    do
    {
        left = NULL;
        pthread_mutex_lock( &nx_framegen_lock );
        LIST_FOR_EACH_ENTRY( swapchain, &nx_framegen_swapchains, struct swapchain, nx_framegen_entry )
            if (swapchain->nx_framegen_device == framegen) left = swapchain;
        pthread_mutex_unlock( &nx_framegen_lock );
        if (!left) break;
        nx_ao_free( device, left->nx_ao );
        left->nx_ao = NULL;
        nx_bloom_free( device, left->nx_bloom );
        left->nx_bloom = NULL;
        nx_look_free( device, left->nx_look );
        left->nx_look = NULL;
        nx_aa_free( device, left->nx_aa );
        left->nx_aa = NULL;
        nx_framegen_swapchain_gone( left );
        left->nx_framegen_device = NULL;
    } while (left);
    wine_nx_framegen_depth_device_gone( device->host.device );
    pthread_mutex_lock( &nx_framegen_lock );
    list_remove( &framegen->entry );
    pthread_mutex_unlock( &nx_framegen_lock );
    wine_nx_framegen_device_destroy( framegen->framegen );
    free( framegen );
}
#endif

struct semaphore
{
    struct vulkan_semaphore obj;
    D3DKMT_HANDLE local;
    D3DKMT_HANDLE global;
    HANDLE shared;
};

static struct semaphore *semaphore_from_handle( VkSemaphore handle )
{
    struct vulkan_semaphore *obj = vulkan_semaphore_from_handle( handle );
    return CONTAINING_RECORD( obj, struct semaphore, obj );
}

struct fence
{
    struct vulkan_fence obj;
    D3DKMT_HANDLE local;
    D3DKMT_HANDLE global;
    HANDLE shared;
};

static struct fence *fence_from_handle( VkFence handle )
{
    struct vulkan_fence *obj = vulkan_fence_from_handle( handle );
    return CONTAINING_RECORD( obj, struct fence, obj );
}

#ifdef __SWITCH__
static LONG nx_host_import_logs;

/* The program's Vulkan memory, logged every 256 allocations and on failures:
 * DXVK sub-allocates, so an allocator that churns or fails shows nowhere else. */
static LONG nx_memory_allocs, nx_memory_frees, nx_memory_imports, nx_memory_failure_logs;
static LONGLONG nx_memory_alloc_bytes, nx_memory_free_bytes;

static void nx_memory_note_alloc( VkDeviceSize size, BOOL imported )
{
    const LONG allocs = __atomic_add_fetch( &nx_memory_allocs, 1, __ATOMIC_RELAXED );
    const LONGLONG bytes = __atomic_add_fetch( &nx_memory_alloc_bytes, (LONGLONG)size, __ATOMIC_RELAXED );
    LONGLONG freed;

    if (imported) __atomic_add_fetch( &nx_memory_imports, 1, __ATOMIC_RELAXED );
    if (allocs % 256) return;
    freed = __atomic_load_n( &nx_memory_free_bytes, __ATOMIC_RELAXED );
    nx_vk_trace( "[NXVK] memory: %d allocations of %lld MB, %d frees of %lld MB, %lld MB live, "
                 "%d with imported host mappings", (int)allocs, bytes >> 20,
                 (int)__atomic_load_n( &nx_memory_frees, __ATOMIC_RELAXED ), freed >> 20,
                 (bytes - freed) >> 20, (int)__atomic_load_n( &nx_memory_imports, __ATOMIC_RELAXED ) );
}

static BOOL nx_memory_log_failure(void)
{
    return __atomic_add_fetch( &nx_memory_failure_logs, 1, __ATOMIC_RELAXED ) <= 32;
}

static BOOL nx_driver_maps_preferred(void)
{
    static LONG logged;
    BOOL native = !zero_bits || nx_uses_32bit_address_space();

    if (__atomic_add_fetch( &logged, 1, __ATOMIC_RELAXED ) == 1)
        nx_vk_trace( "[NXVK] Vulkan memory uses %s",
                     native ? "native driver mappings" : "low host imports for the Win32 guest" );
    return native;
}

static BOOL nx_can_import_fragmented_memory( const VkMemoryAllocateInfo *info )
{
    const VkBaseInStructure *next;

    if (zero_bits || nx_uses_32bit_address_space()) return FALSE;
    for (next = info->pNext; next; next = next->pNext)
    {
        if (next->sType == VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO &&
            (((const VkMemoryAllocateFlagsInfo *)next)->flags &
             (VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_CAPTURE_REPLAY_BIT | VK_MEMORY_ALLOCATE_ZERO_INITIALIZE_BIT_EXT)))
            return FALSE;
        if (next->sType == VK_STRUCTURE_TYPE_MEMORY_OPAQUE_CAPTURE_ADDRESS_ALLOCATE_INFO &&
            ((const VkMemoryOpaqueCaptureAddressAllocateInfo *)next)->opaqueCaptureAddress)
            return FALSE;
        if (next->sType == VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO &&
            (((const VkMemoryDedicatedAllocateInfo *)next)->image || ((const VkMemoryDedicatedAllocateInfo *)next)->buffer))
            return FALSE;
        if (next->sType == VK_STRUCTURE_TYPE_DEDICATED_ALLOCATION_MEMORY_ALLOCATE_INFO_NV ||
            next->sType == VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO_TENSOR_ARM)
            return FALSE;
    }
    return TRUE;
}
#endif

static VkResult import_external_host_memory( struct vulkan_device *device, VkMemoryAllocateInfo *alloc_info,
                                             uint32_t mem_flags, void *mapping,
                                             VkImportMemoryHostPointerInfoEXT *import_info )
{
    struct vulkan_physical_device *physical_device = device->physical_device;
    VkMemoryHostPointerPropertiesEXT props =
    {
        .sType = VK_STRUCTURE_TYPE_MEMORY_HOST_POINTER_PROPERTIES_EXT,
    };
    uint32_t i, align = physical_device->external_memory_align - 1;
    VkResult res;

    if ((res = device->p_vkGetMemoryHostPointerPropertiesEXT( device->host.device, VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT,
                                                              mapping, &props )))
        return res;

    if (!(props.memoryTypeBits & (1u << alloc_info->memoryTypeIndex)))
    {
        /* If requested memory type is not allowed to use external memory, try to find a supported compatible type. */
        uint32_t mask = mem_flags & ~VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
        for (i = 0; i < physical_device->memory_properties.memoryTypeCount; i++)
        {
            if (!(props.memoryTypeBits & (1u << i))) continue;
            if ((physical_device->memory_properties.memoryTypes[i].propertyFlags & mask) != mask) continue;

            TRACE( "Memory type not compatible with host memory, using %u instead\n", i );
            alloc_info->memoryTypeIndex = i;
            break;
        }
        if (i == physical_device->memory_properties.memoryTypeCount)
        {
            return VK_ERROR_FEATURE_NOT_PRESENT;
        }
    }

    if (props.memoryTypeBits & (1u << alloc_info->memoryTypeIndex))
    {
        import_info->sType = VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT;
        import_info->handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT;
        import_info->pHostPointer = mapping;
        import_info->pNext = alloc_info->pNext;
        alloc_info->pNext = import_info;
        alloc_info->allocationSize = (alloc_info->allocationSize + align) & ~align;
#ifdef __SWITCH__
        if (__atomic_add_fetch( &nx_host_import_logs, 1, __ATOMIC_RELAXED ) <= 8)
            nx_vk_trace( "[NXVK] %llu bytes of memory type %u imported from host mapping %p",
                         (unsigned long long)alloc_info->allocationSize, alloc_info->memoryTypeIndex, mapping );
#endif
    }

    return VK_SUCCESS;
}

static VkResult allocate_external_host_memory( struct vulkan_device *device, VkMemoryAllocateInfo *alloc_info, uint32_t mem_flags,
                                               VkImportMemoryHostPointerInfoEXT *import_info )
{
    SIZE_T alloc_size = alloc_info->allocationSize;
    static int once;
    void *mapping = NULL;
    NTSTATUS status;
    VkResult res;

    if (!once++) FIXME( "Using VK_EXT_external_memory_host\n" );
    if ((status = NtAllocateVirtualMemory( GetCurrentProcess(), &mapping, zero_bits, &alloc_size, MEM_COMMIT, PAGE_READWRITE )))
    {
#ifdef __SWITCH__
        if (nx_memory_log_failure())
            nx_vk_trace( "[NXVK] no host mapping for %llu bytes of memory type %u: status %#x",
                         (unsigned long long)alloc_info->allocationSize, alloc_info->memoryTypeIndex, (unsigned int)status );
#endif
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    res = import_external_host_memory( device, alloc_info, mem_flags, mapping, import_info );
    if (res != VK_SUCCESS)
    {
#ifdef __SWITCH__
        if (nx_memory_log_failure())
            nx_vk_trace( "[NXVK] host import at %p for %llu bytes failed: %d", mapping,
                         (unsigned long long)alloc_info->allocationSize, res );
#endif
        alloc_size = 0;
        NtFreeVirtualMemory( GetCurrentProcess(), &mapping, &alloc_size, MEM_RELEASE );
        if (res == VK_ERROR_FEATURE_NOT_PRESENT) return VK_SUCCESS;
    }
    return res;
}

static VkExternalMemoryHandleTypeFlagBits get_host_external_memory_type(void)
{
    struct vulkan_device_extensions extensions = {.has_VK_KHR_external_memory_win32 = 1};
    driver_funcs->p_map_device_extensions( &extensions );
    if (extensions.has_VK_KHR_external_memory_fd) return VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;
    if (extensions.has_VK_EXT_external_memory_dma_buf) return VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT;
    if (extensions.has_VK_EXT_external_memory_host) return VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT;
    return 0;
}

static void map_external_memory_properties( VkExternalMemoryProperties *properties,
                                            VkExternalMemoryHandleTypeFlagBits handle_type )
{
    properties->compatibleHandleTypes = handle_type;
    properties->exportFromImportedHandleTypes = handle_type;
#ifdef __SWITCH__
    if ((handle_type & EXTERNAL_MEMORY_WIN32_BITS) &&
        get_host_external_memory_type() == VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT)
        properties->externalMemoryFeatures |= VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT |
                                               VK_EXTERNAL_MEMORY_FEATURE_EXPORTABLE_BIT;
#endif
}

static VkExternalSemaphoreHandleTypeFlagBits get_host_external_semaphore_type(void)
{
    struct vulkan_device_extensions extensions = {.has_VK_KHR_external_semaphore_win32 = 1};
    driver_funcs->p_map_device_extensions( &extensions );
    if (extensions.has_VK_KHR_external_semaphore_fd) return VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_FD_BIT;
    return 0;
}

static VkExternalFenceHandleTypeFlagBits get_host_external_fence_type(void)
{
    struct vulkan_device_extensions extensions = {.has_VK_KHR_external_fence_win32 = 1};
    driver_funcs->p_map_device_extensions( &extensions );
    if (extensions.has_VK_KHR_external_fence_fd) return VK_EXTERNAL_FENCE_HANDLE_TYPE_OPAQUE_FD_BIT;
    return 0;
}

static void init_shared_resource_path( const WCHAR *name, UNICODE_STRING *str )
{
    UINT len = wcslen( name );
    char buffer[MAX_PATH];

    snprintf( buffer, ARRAY_SIZE(buffer), "\\Sessions\\%u\\BaseNamedObjects\\",
              NtCurrentTeb()->Peb->SessionId );
    str->MaximumLength = asciiz_to_unicode( str->Buffer, buffer );
    str->Length = str->MaximumLength - sizeof(WCHAR);

    memcpy( str->Buffer + str->Length / sizeof(WCHAR), name, (len + 1) * sizeof(WCHAR) );
    str->MaximumLength += len * sizeof(WCHAR);
    str->Length += len * sizeof(WCHAR);
}

static HANDLE create_shared_resource_handle( D3DKMT_HANDLE local, const VkExportMemoryWin32HandleInfoKHR *info )
{
    SECURITY_DESCRIPTOR *security = info->pAttributes ? info->pAttributes->lpSecurityDescriptor : NULL;
    WCHAR bufferW[MAX_PATH * 2];
    UNICODE_STRING name = {.Buffer = bufferW};
    OBJECT_ATTRIBUTES attr;
    NTSTATUS status;
    HANDLE shared;

    if (info->name) init_shared_resource_path( info->name, &name );
    InitializeObjectAttributes( &attr, info->name ? &name : NULL, OBJ_CASE_INSENSITIVE, NULL, security );

    if (!(status = NtGdiDdDDIShareObjects( 1, &local, &attr, info->dwAccess, &shared ))) return shared;
    WARN( "Failed to share resource %#x, status %#x\n", local, status );
    return NULL;
}

HANDLE open_shared_resource_from_name( const WCHAR *name )
{
    D3DKMT_OPENNTHANDLEFROMNAME open_name = {0};
    WCHAR bufferW[MAX_PATH * 2];
    UNICODE_STRING name_str = {.Buffer = bufferW};
    OBJECT_ATTRIBUTES attr;
    NTSTATUS status;

    init_shared_resource_path( name, &name_str );
    InitializeObjectAttributes( &attr, &name_str, OBJ_OPENIF, NULL, NULL );

    open_name.dwDesiredAccess = GENERIC_ALL;
    open_name.pObjAttrib = &attr;
    status = NtGdiDdDDIOpenNtHandleFromName( &open_name );
    if (status) WARN( "Failed to open %s, status %#x\n", debugstr_w( name ), status );
    return open_name.hNtHandle;
}

static const void *find_next_struct( const VkBaseInStructure *header, VkStructureType type )
{
    for (; header; header = header->pNext) if (header->sType == type) return header;
    return NULL;
}

static const void *pop_next_struct( VkBaseOutStructure **next, VkStructureType type )
{
    VkBaseOutStructure *ptr;
    while (*next && (*next)->sType != type) next = &(*next)->pNext;
    if ((ptr = *next)) *next = ptr->pNext;
    return ptr;
}

static int vulkan_object_compare( const void *key, const struct rb_entry *entry )
{
    struct vulkan_object *object = RB_ENTRY_VALUE( entry, struct vulkan_object, entry );
    const uint64_t *host_handle = key;
    if (*host_handle < object->host_handle) return -1;
    if (*host_handle > object->host_handle) return 1;
    return 0;
}

static uint64_t vulkan_instance_client_handle_from_host( struct vulkan_instance *instance, uint64_t host_handle )
{
    struct instance *impl = CONTAINING_RECORD( instance, struct instance, obj );
    struct rb_entry *entry;
    uint64_t result = 0;

    pthread_rwlock_rdlock( &impl->objects_lock );
    if ((entry = rb_get( &impl->objects, &host_handle )))
    {
        struct vulkan_object *object = RB_ENTRY_VALUE( entry, struct vulkan_object, entry );
        result = object->client_handle;
    }
    pthread_rwlock_unlock( &impl->objects_lock );
    return result;
}

static void vulkan_instance_insert_object( struct vulkan_instance *instance, struct vulkan_object *obj )
{
    struct instance *impl = CONTAINING_RECORD( instance, struct instance, obj );
    if (impl->objects.compare)
    {
        pthread_rwlock_wrlock( &impl->objects_lock );
        rb_put( &impl->objects, &obj->host_handle, &obj->entry );
        pthread_rwlock_unlock( &impl->objects_lock );
    }
}

static void vulkan_instance_remove_object( struct vulkan_instance *instance, struct vulkan_object *obj )
{
    struct instance *impl = CONTAINING_RECORD( instance, struct instance, obj );
    if (impl->objects.compare)
    {
        pthread_rwlock_wrlock( &impl->objects_lock );
        rb_remove( &impl->objects, &obj->entry );
        pthread_rwlock_unlock( &impl->objects_lock );
    }
}

static void free_debug_utils_messengers( struct list *messengers )
{
    struct vulkan_debug_utils_messenger *messenger, *next;

    LIST_FOR_EACH_ENTRY_SAFE( messenger, next, messengers, struct vulkan_debug_utils_messenger, entry )
    {
        list_remove( &messenger->entry );
        free( messenger );
    }
}

static void free_debug_report_callbacks( struct list *callbacks )
{
    struct vulkan_debug_report_callback *callback, *next;

    LIST_FOR_EACH_ENTRY_SAFE( callback, next, callbacks, struct vulkan_debug_report_callback, entry )
    {
        list_remove( &callback->entry );
        free( callback );
    }
}

static VkResult convert_instance_create_info( struct mempool *pool, VkInstanceCreateInfo *info, struct instance *instance )
{
    const VkBaseInStructure *header = (const VkBaseInStructure *)info;
    const VkDebugReportCallbackCreateInfoEXT *debug_report_callback;
    const char **extensions;
    uint32_t count = 0;

    while ((header = find_next_struct( header->pNext, VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT )))
    {
        const VkDebugUtilsMessengerCreateInfoEXT *debug_utils_messenger = (const VkDebugUtilsMessengerCreateInfoEXT *)header;
        struct vulkan_debug_utils_messenger *messenger = debug_utils_messenger->pUserData;

        list_remove( &messenger->entry );
        list_add_tail( &instance->utils_messengers, &messenger->entry );
        messenger->instance = &instance->obj;
    }

    if ((debug_report_callback = find_next_struct( info->pNext, VK_STRUCTURE_TYPE_DEBUG_REPORT_CALLBACK_CREATE_INFO_EXT )))
    {
        struct vulkan_debug_report_callback *callback = debug_report_callback->pUserData;

        list_remove( &callback->entry );
        list_add_tail( &instance->report_callbacks, &callback->entry );
        callback->instance = &instance->obj;
    }

    if (info->enabledLayerCount)
    {
        FIXME( "Loading explicit layers is not supported!\n" );
        return VK_ERROR_LAYER_NOT_PRESENT;
    }

    driver_funcs->p_map_instance_extensions( &instance->obj.extensions );
    instance->obj.extensions.has_VK_KHR_win32_surface = 0;

    if (instance->obj.extensions.has_VK_EXT_debug_utils || instance->obj.extensions.has_VK_EXT_debug_report)
    {
        rb_init( &instance->objects, vulkan_object_compare );
        pthread_rwlock_init( &instance->objects_lock, NULL );
    }

    if (instance->obj.extensions.has_VK_KHR_win32_surface && vulkan_funcs.host_extensions.has_VK_EXT_surface_maintenance1)
        instance->obj.extensions.has_VK_EXT_surface_maintenance1 = 1;
    if (vulkan_funcs.host_extensions.has_VK_KHR_get_physical_device_properties2)
        instance->obj.extensions.has_VK_KHR_get_physical_device_properties2 = 1;
    if (use_external_memory())
        instance->obj.extensions.has_VK_KHR_external_memory_capabilities = 1;

    /* VK_KHR_win32_keyed_mutex only requires external memory extensions, but we will use
     * external semaphore fds to implement it, so we enable the instance extensions too */
    instance->obj.extensions.has_VK_KHR_external_semaphore_capabilities = 1;

    if (!(extensions = mem_alloc( pool, sizeof(instance->obj.extensions) * 8 * sizeof(*extensions) ))) return VK_ERROR_OUT_OF_HOST_MEMORY;
#define USE_VK_EXT(x) if (instance->obj.extensions.has_ ## x) extensions[count++] = #x;
    ALL_VK_INSTANCE_EXTS
#undef USE_VK_EXT

    TRACE( "Enabling %u host instance extensions\n", count );
    for (const char **extension = extensions, **end = extension + count; extension < end; extension++)
        TRACE( "  - %s\n", debugstr_a(*extension) );

    info->ppEnabledExtensionNames = extensions;
    info->enabledExtensionCount = count;
    return VK_SUCCESS;
}

static VkResult init_physical_device( struct vulkan_physical_device *physical_device, VkPhysicalDevice host_physical_device,
                                      VkPhysicalDevice client_physical_device, struct vulkan_instance *instance )
{
    struct vulkan_device_extensions extensions = {0};
    VkExtensionProperties *properties;
    uint32_t count;
    VkResult res;

    vulkan_object_init_ptr( &physical_device->obj, (UINT_PTR)host_physical_device, &client_physical_device->obj );
    physical_device->instance = instance;

    instance->p_vkGetPhysicalDeviceMemoryProperties( host_physical_device, &physical_device->memory_properties );

    if ((res = instance->p_vkEnumerateDeviceExtensionProperties( host_physical_device, NULL, &count, NULL ))) return res;
    if (!(properties = calloc( count, sizeof(*properties) )))
    {
#ifdef __SWITCH__
        nx_vk_trace( "[NXVK] no memory for %u host device extensions; the client sees none", count );
#endif
        return res;
    }
    if ((res = instance->p_vkEnumerateDeviceExtensionProperties( host_physical_device, NULL, &count, properties ))) goto done;

    TRACE( "Host physical device extensions:\n" );
    for (uint32_t i = 0; i < count; i++)
    {
        const char *extension = properties[i].extensionName;
#define USE_VK_EXT(x)                           \
        if (!strcmp( extension, #x ))           \
        {                                       \
            extensions.has_ ## x = 1;           \
            TRACE( "  - %s\n", extension );     \
        } else
        ALL_VK_DEVICE_EXTS
#undef USE_VK_EXT
        WARN( "Extension %s is not supported.\n", debugstr_a(extension) );
    }
    physical_device->extensions = extensions;

    if (zero_bits && physical_device->extensions.has_VK_EXT_map_memory_placed && physical_device->extensions.has_VK_KHR_map_memory2)
    {
        VkPhysicalDeviceMapMemoryPlacedFeaturesEXT map_placed_feature = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAP_MEMORY_PLACED_FEATURES_EXT};
        VkPhysicalDeviceFeatures2 features = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &map_placed_feature};

        instance->p_vkGetPhysicalDeviceFeatures2KHR( host_physical_device, &features );
        if (map_placed_feature.memoryMapPlaced && map_placed_feature.memoryUnmapReserve)
        {
            VkPhysicalDeviceMapMemoryPlacedPropertiesEXT map_placed_props = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAP_MEMORY_PLACED_PROPERTIES_EXT};
            VkPhysicalDeviceProperties2 props = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2,.pNext = &map_placed_props};

            instance->p_vkGetPhysicalDeviceProperties2( host_physical_device, &props );
            physical_device->map_placed_align = map_placed_props.minPlacedMemoryMapAlignment;
            TRACE( "Using placed map with alignment %u\n", physical_device->map_placed_align );
        }
    }

    if (use_external_memory() && physical_device->extensions.has_VK_EXT_external_memory_host && !physical_device->map_placed_align)
    {
        VkPhysicalDeviceExternalMemoryHostPropertiesEXT host_mem_props = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_MEMORY_HOST_PROPERTIES_EXT};
        VkPhysicalDeviceProperties2 props = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &host_mem_props};

        instance->p_vkGetPhysicalDeviceProperties2KHR( host_physical_device, &props );
        physical_device->external_memory_align = host_mem_props.minImportedHostPointerAlignment;
        if (!physical_device->external_memory_align) WARN( "Not using VK_EXT_external_memory_host for memory mapping\n" );
        else TRACE( "Using VK_EXT_external_memory_host for memory mapping with alignment: %u\n", physical_device->external_memory_align );
    }

    driver_funcs->p_map_device_extensions( &extensions );
    if (extensions.has_VK_KHR_external_memory_win32 && zero_bits && !physical_device->map_placed_align &&
        get_host_external_memory_type() != VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT)
    {
        WARN( "Cannot export WOW64 memory without VK_EXT_map_memory_placed\n" );
        extensions.has_VK_KHR_external_memory_win32 = 0;
    }
#ifdef __SWITCH__
    extensions.has_VK_KHR_win32_keyed_mutex = 0;
#else
    extensions.has_VK_KHR_win32_keyed_mutex = extensions.has_VK_KHR_timeline_semaphore &&
                                              extensions.has_VK_KHR_external_semaphore_fd;
#endif

    /* filter out unsupported client device extensions */
#define USE_VK_EXT(x) client_physical_device->extensions.has_ ## x = extensions.has_ ## x;
    ALL_VK_CLIENT_DEVICE_EXTS
#undef USE_VK_EXT

#ifdef __SWITCH__
    {
        struct vulkan_device_extensions bit = {0};
        const unsigned char *raw = (const unsigned char *)&bit;
        unsigned int byte = 0;

        bit.has_VK_KHR_swapchain = 1;
        while (byte < sizeof(bit) && !raw[byte]) byte++;
        nx_vk_trace( "[NXVK] physical device client %p: %u host extensions, VK_KHR_swapchain host %u mapped %u client %u; "
                     "its bit at extensions+%u mask %#x, extensions at client+%u, %u bytes; external_memory_align %u",
                     client_physical_device, count, physical_device->extensions.has_VK_KHR_swapchain,
                     extensions.has_VK_KHR_swapchain, client_physical_device->extensions.has_VK_KHR_swapchain,
                     byte, byte < sizeof(bit) ? raw[byte] : 0, (unsigned)offsetof(struct VkPhysicalDevice_T, extensions),
                     (unsigned)sizeof(bit), physical_device->external_memory_align );
    }
#endif

done:
    free( properties );
    return res;
}

/* Helper function which stores wrapped physical devices in the instance object. */
static VkResult init_physical_devices( struct vulkan_instance *instance, struct vulkan_physical_device *physical_devices )
{
    VkInstance client_instance = instance->client.instance;
    VkPhysicalDevice *host_physical_devices;
    uint32_t physical_device_count;
    unsigned int i;
    VkResult res;

    if ((res = instance->p_vkEnumeratePhysicalDevices( instance->host.instance, &physical_device_count, NULL )))
    {
        ERR( "Failed to enumerate physical devices, res %d\n", res );
        return res;
    }
    if (!physical_device_count) return res;

    if (physical_device_count > client_instance->physical_device_count)
    {
        client_instance->physical_device_count = physical_device_count;
        return VK_ERROR_OUT_OF_POOL_MEMORY;
    }
    client_instance->physical_device_count = physical_device_count;

    if (!(host_physical_devices = calloc( physical_device_count, sizeof(*host_physical_devices) ))) return VK_ERROR_OUT_OF_HOST_MEMORY;
    if ((res = instance->p_vkEnumeratePhysicalDevices( instance->host.instance, &physical_device_count, host_physical_devices ))) goto failed;

    /* Wrap each host physical device handle into a dispatchable object for the ICD loader. */
    for (i = 0; i < physical_device_count; i++)
    {
        VkPhysicalDevice client_physical_device = &client_instance->physical_device[i];
        struct vulkan_physical_device *physical_device = physical_devices + i;
        if ((res = init_physical_device( physical_device, host_physical_devices[i], client_physical_device, instance ))) goto failed;
    }
    instance->physical_device_count = physical_device_count;
    instance->physical_devices = physical_devices;

failed:
    free( host_physical_devices );
    return res;
}

static BOOL add_instance_extension( const char *extension, size_t len, struct vulkan_instance_extensions *extensions )
{
#define USE_VK_EXT(x) \
    if (len == sizeof(#x) - 1 && !strncmp( #x, extension, len ))    \
    {                                                               \
        if (!extensions->has_ ## x) TRACE( "Adding %s\n", #x );     \
        return extensions->has_ ## x = 1;                           \
    }
    ALL_VK_INSTANCE_EXTS
#undef USE_VK_EXT
    WARN( "Extension %s is not supported.\n", debugstr_a(extension) );
    return FALSE;
}

static VkResult win32u_vkCreateInstance( const VkInstanceCreateInfo *client_create_info, const VkAllocationCallbacks *allocator,
                                         VkInstance *client_instance_ptr )
{
    VkInstanceCreateInfo *create_info = (VkInstanceCreateInfo *)client_create_info; /* cast away const, chain has been copied in the thunks */
    VkInstance host_instance = VK_NULL_HANDLE, client_instance = *client_instance_ptr;
    struct vulkan_physical_device *physical_devices;
    struct mempool pool = {0};
    struct instance *instance;
    unsigned int i;
    VkResult res;

    if (!(instance = calloc( 1, sizeof(*instance) + sizeof(*physical_devices) * client_instance->physical_device_count) ))
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    physical_devices = (struct vulkan_physical_device *)(instance + 1);
    instance->obj.extensions = client_instance->extensions;
    list_init( &instance->utils_messengers );
    list_init( &instance->report_callbacks );

    if ((res = convert_instance_create_info( &pool, create_info, instance ))) goto failed;
    if ((res = p_vkCreateInstance( create_info, NULL /* allocator */, &host_instance ))) goto failed;

    vulkan_object_init_ptr( &instance->obj.obj, (UINT_PTR)host_instance, &client_instance->obj );
    instance->obj.p_insert_object = vulkan_instance_insert_object;
    instance->obj.p_remove_object = vulkan_instance_remove_object;
    instance->obj.p_client_handle_from_host = vulkan_instance_client_handle_from_host;

#define USE_VK_FUNC( name )                                                                          \
    instance->obj.p_##name = (void *)p_vkGetInstanceProcAddr( instance->obj.host.instance, #name );  \
    if (!instance->obj.p_##name) TRACE( "Instance proc %s not found.\n", #name );
    ALL_VK_INSTANCE_FUNCS
#undef USE_VK_FUNC

    /* Cache physical devices for vkEnumeratePhysicalDevices within the instance as each vkPhysicalDevice is a dispatchable
     * object, which means we need to wrap the host physical devices and present those to the application.
     */
    if ((res = init_physical_devices( &instance->obj, physical_devices ))) goto failed;

    TRACE( "Created instance %p, host_instance %p.\n", instance, instance->obj.host.instance );
    for (i = 0; i < instance->obj.physical_device_count; i++)
    {
        struct vulkan_physical_device *physical_device = &instance->obj.physical_devices[i];
        vulkan_instance_insert_object( &instance->obj, &physical_device->obj );
    }
    vulkan_instance_insert_object( &instance->obj, &instance->obj.obj );

failed:
    if (res)
    {
        WARN( "Failed to create vulkan instance, res %d\n", res );
        if (host_instance) instance->obj.p_vkDestroyInstance( host_instance, NULL /* allocator */ );
        free_debug_utils_messengers( &instance->utils_messengers );
        free_debug_report_callbacks( &instance->report_callbacks );
        free( instance );
    }
    mem_free( &pool );
    return res;
}

static void win32u_vkDestroyInstance( VkInstance client_instance, const VkAllocationCallbacks *allocator )
{
    struct instance *instance = instance_from_handle( client_instance );

    if (!instance) return;

    instance->obj.p_vkDestroyInstance( instance->obj.host.instance, NULL /* allocator */ );
    for (int i = 0; i < instance->obj.physical_device_count; i++)
        vulkan_instance_remove_object( &instance->obj, &instance->obj.physical_devices[i].obj );
    vulkan_instance_remove_object( &instance->obj, &instance->obj.obj );

    if (instance->objects.compare) pthread_rwlock_destroy( &instance->objects_lock );
    free_debug_utils_messengers( &instance->utils_messengers );
    free_debug_report_callbacks( &instance->report_callbacks );
    free( instance );
}

static VkResult convert_device_create_info( struct vulkan_physical_device *physical_device, VkDeviceCreateInfo *info,
                                            struct mempool *pool, struct vulkan_device *device )
{
    struct vulkan_instance *instance = physical_device->instance;
    const char **extensions;
    uint32_t count = 0;

    /* Should be filtered out by loader as ICDs don't support layers. */
    info->enabledLayerCount = 0;
    info->ppEnabledLayerNames = NULL;

    if (device->extensions.has_VK_KHR_win32_keyed_mutex)
    {
        device->extensions.has_VK_KHR_timeline_semaphore = 1;
        device->extensions.has_VK_KHR_external_semaphore_fd = 1;
        device->extensions.has_VK_KHR_external_semaphore = 1;
    }

    driver_funcs->p_map_device_extensions( &device->extensions );
    device->extensions.has_VK_KHR_win32_keyed_mutex = 0;
    device->extensions.has_VK_KHR_external_memory_win32 = 0;
    device->extensions.has_VK_KHR_external_fence_win32 = 0;
    device->extensions.has_VK_KHR_external_semaphore_win32 = 0;

    if (device->extensions.has_VK_EXT_external_memory_dma_buf)
        device->extensions.has_VK_KHR_external_memory_fd = 1;

    if (physical_device->map_placed_align)
    {
        VkPhysicalDeviceMapMemoryPlacedFeaturesEXT *map_placed_features;

        if (!(map_placed_features = mem_alloc( pool, sizeof(*map_placed_features) ))) return VK_ERROR_OUT_OF_HOST_MEMORY;
        map_placed_features->sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAP_MEMORY_PLACED_FEATURES_EXT;
        map_placed_features->pNext = (void *)info->pNext;
        map_placed_features->memoryMapPlaced = VK_TRUE;
        map_placed_features->memoryMapRangePlaced = VK_FALSE;
        map_placed_features->memoryUnmapReserve = VK_TRUE;
        info->pNext = map_placed_features;

        device->extensions.has_VK_EXT_map_memory_placed = 1;
        device->extensions.has_VK_KHR_map_memory2 = 1;
    }
    else if (physical_device->external_memory_align)
    {
        device->extensions.has_VK_KHR_external_memory = 1;
        device->extensions.has_VK_EXT_external_memory_host = 1;
    }

    /* win32u uses VkSwapchainPresentScalingCreateInfoEXT if available. */
    if (device->extensions.has_VK_KHR_swapchain && instance->extensions.has_VK_EXT_surface_maintenance1 &&
        physical_device->extensions.has_VK_EXT_swapchain_maintenance1)
        device->extensions.has_VK_EXT_swapchain_maintenance1 = 1;

    if (!(extensions = mem_alloc( pool, sizeof(device->extensions) * 8 * sizeof(*extensions) ))) return VK_ERROR_OUT_OF_HOST_MEMORY;
#define USE_VK_EXT(x) if (device->extensions.has_ ## x) extensions[count++] = #x;
    ALL_VK_DEVICE_EXTS
#undef USE_VK_EXT

    TRACE( "Enabling %u host device extensions\n", count );
    for (const char **extension = extensions, **end = extension + count; extension < end; extension++)
        TRACE( "  - %s\n", debugstr_a(*extension) );

    info->ppEnabledExtensionNames = extensions;
    info->enabledExtensionCount = count;
    return VK_SUCCESS;
}

static void init_device_queues( struct vulkan_device *device, const VkDeviceQueueCreateInfo *create_info, VkDevice client_device )
{
    VkDeviceQueueInfo2 info = {.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_INFO_2};
    VkQueue client_queues = client_device->queues + device->queue_count;
    struct vulkan_queue *queues = device->queues + device->queue_count;

    TRACE( "Queue family index %u, queue count %u.\n", create_info->queueFamilyIndex, create_info->queueCount );

    info.flags = create_info->flags;
    info.queueFamilyIndex = create_info->queueFamilyIndex;
    for (info.queueIndex = 0; info.queueIndex < create_info->queueCount; info.queueIndex++)
    {
        VkQueue host_queue, client_queue = client_queues + info.queueIndex;
        struct vulkan_queue *queue = queues + info.queueIndex;

        if (info.flags && device->p_vkGetDeviceQueue2) device->p_vkGetDeviceQueue2( device->host.device, &info, &host_queue );
        else device->p_vkGetDeviceQueue( device->host.device, info.queueFamilyIndex, info.queueIndex, &host_queue );
        vulkan_object_init_ptr( &queue->obj, (UINT_PTR)host_queue, &client_queue->obj );
        queue->device = device;
        queue->info = info;

        TRACE( "Got device %p queue %p, host_queue %p.\n", device, queue, queue->host.queue );
    }

    device->queue_count += create_info->queueCount;
}

static VkResult win32u_vkCreateDevice( VkPhysicalDevice client_physical_device, const VkDeviceCreateInfo *client_create_info,
                                       const VkAllocationCallbacks *allocator, VkDevice *client_device_ptr )
{
    VkDeviceCreateInfo *create_info = (VkDeviceCreateInfo *)client_create_info; /* cast away const, chain has been copied in the thunks */
    struct vulkan_physical_device *physical_device = vulkan_physical_device_from_handle( client_physical_device );
    struct vulkan_instance *instance = physical_device->instance;
    VkDevice host_device, client_device = *client_device_ptr;
    unsigned int queue_count, props_count, i;
    /* create_info may point at this until the host device is created */
    VkPhysicalDeviceFeatures features = {0};
    struct vulkan_device *device;
    struct mempool pool = {0};
#ifdef WINE_NX_MESA_SWITCH
    uint32_t framegen_family = 0, framegen_index = 0;
    VkDeviceCreateInfo framegen_info;
    BOOL framegen = FALSE;
#endif
    VkResult res;

    if (TRACE_ON(vulkan))
    {
        VkPhysicalDeviceProperties properties = {0};
        instance->p_vkGetPhysicalDeviceProperties( physical_device->host.physical_device, &properties );
        TRACE( "Device name: %s.\n", debugstr_a(properties.deviceName) );
        TRACE( "Vendor ID: %#x, Device ID: %#x.\n", properties.vendorID, properties.deviceID );
        TRACE( "Driver version: %#x.\n", properties.driverVersion );
    }

    /* We need to cache all queues within the device as each requires wrapping since queues are dispatchable objects. */
    for (queue_count = 0, i = 0; i < create_info->queueCreateInfoCount; i++) queue_count += create_info->pQueueCreateInfos[i].queueCount;
    instance->p_vkGetPhysicalDeviceQueueFamilyProperties(physical_device->host.physical_device, &props_count, NULL);

    if (!(device = calloc( 1, sizeof(*device) + queue_count * sizeof(*device->queues) + props_count * sizeof(*device->queue_props) ))) return VK_ERROR_OUT_OF_HOST_MEMORY;
    device->extensions = client_device->extensions;
    device->queue_props = (void *)(device->queues + queue_count);

{
        VkPhysicalDeviceFeatures2 *features2;

        /* Enable shaderStorageImageWriteWithoutFormat for fshack
         * This is available on all hardware and driver combinations we care about.
         */
        if (create_info->pEnabledFeatures)
        {
            features = *create_info->pEnabledFeatures;
            features.shaderStorageImageWriteWithoutFormat = VK_TRUE;
            create_info->pEnabledFeatures = &features;
        }
        if ((features2 = (void *)find_next_struct((const void *)create_info, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2)))
        {
            features2->features.shaderStorageImageWriteWithoutFormat = VK_TRUE;
        }
        else if (!create_info->pEnabledFeatures)
        {
            features.shaderStorageImageWriteWithoutFormat = VK_TRUE;
            create_info->pEnabledFeatures = &features;
        }
#ifdef __SWITCH__
        nx_aa_device_features( instance, physical_device->host.physical_device, features2 ? &features2->features : &features );
#endif
#ifdef WINE_NX_LSFG
        wine_nx_lsfg_device_features( instance->host.instance, physical_device->host.physical_device,
                                     features2 ? &features2->features : &features );
#endif
}

    if ((res = convert_device_create_info( physical_device, create_info, &pool, device ))) goto failed;
#ifdef WINE_NX_MESA_SWITCH
    if (nx_framegen_for_device() &&
        nx_framegen_add_queue( physical_device, create_info, &pool, &framegen_info, &framegen_family, &framegen_index ))
    {
        res = instance->p_vkCreateDevice( physical_device->host.physical_device, &framegen_info, NULL, &host_device );
        if (res) nx_vk_trace( "[FRAMEGEN] not on this device: one more queue answered %d", res );
        else framegen = TRUE;
    }
    if (!framegen)
#endif
    if ((res = instance->p_vkCreateDevice( physical_device->host.physical_device, create_info, NULL /* allocator */, &host_device ))) goto failed;

    vulkan_object_init_ptr( &device->obj, (UINT_PTR)host_device, &client_device->obj );
    device->physical_device = physical_device;

#define USE_VK_FUNC( name )                                                          \
    device->p_##name = (void *)p_vkGetDeviceProcAddr( device->host.device, #name );  \
    if (!device->p_##name) TRACE( "Device proc %s not found.\n", #name );
    ALL_VK_DEVICE_FUNCS
#undef USE_VK_FUNC

    for (i = 0; i < create_info->queueCreateInfoCount; i++) init_device_queues( device, create_info->pQueueCreateInfos + i, client_device );
    instance->p_vkGetPhysicalDeviceQueueFamilyProperties( physical_device->host.physical_device, &props_count, device->queue_props );

    TRACE( "Created device %p, host_device %p.\n", device, device->host.device );
    for (struct vulkan_queue *queue = device->queues; queue < device->queues + device->queue_count; queue++)
        instance->p_insert_object( instance, &queue->obj );
    instance->p_insert_object( instance, &device->obj );
#ifdef WINE_NX_MESA_SWITCH
    if ((framegen && __atomic_load_n( &wine_nx_framegen_depth, __ATOMIC_RELAXED )) || nx_ao_on() || nx_far_on() || nx_bump_on())
        nx_depth_device_made( device );
    if (framegen) nx_framegen_device_made( device, framegen_family, framegen_index );
#endif

failed:
    if (res)
    {
#ifdef __SWITCH__
        {
            VkPhysicalDeviceFeatures supported = {0};
            const VkBool32 *want = (const VkBool32 *)create_info->pEnabledFeatures, *have = (const VkBool32 *)&supported;
            char names[160] = "", unsupported[96] = "";
            int len = 0, flen = 0;

            instance->p_vkGetPhysicalDeviceFeatures( physical_device->host.physical_device, &supported );
            for (i = 0; want && i < sizeof(supported) / sizeof(VkBool32); i++)
                if (want[i] && !have[i] && flen < (int)sizeof(unsupported) - 4)
                    flen += snprintf( unsupported + flen, sizeof(unsupported) - flen, " %u", i );
            for (i = 0; i < create_info->enabledExtensionCount && len < (int)sizeof(names) - 2; i++)
                len += snprintf( names + len, sizeof(names) - len, " %s", create_info->ppEnabledExtensionNames[i] );
            nx_vk_trace( "[NXVK] device creation failed, res %d; host extensions:%s; enabled features the GPU lacks (VkPhysicalDeviceFeatures indices):%s",
                         res, names, flen ? unsupported : " none" );
        }
#endif
        WARN( "Failed to create device, res %d\n", res );
        free( device );
    }
    mem_free( &pool );
    return res;
}

static void win32u_vkDestroyDevice( VkDevice client_device, const VkAllocationCallbacks *allocator )
{
    struct vulkan_device *device = vulkan_device_from_handle( client_device );
    struct vulkan_instance *instance = device->physical_device->instance;
    unsigned int i;

    if (!device) return;

#ifdef WINE_NX_MESA_SWITCH
    nx_framegen_device_gone( device );
#endif
    device->p_vkDestroyDevice( device->host.device, NULL /* pAllocator */ );
    for (i = 0; i < device->queue_count; i++)
        instance->p_remove_object( instance, &device->queues[i].obj );
    instance->p_remove_object( instance, &device->obj );

    free( device );
}

static VkQueue device_find_queue( VkDevice client_device, const VkDeviceQueueInfo2 *info )
{
    struct vulkan_device *device = vulkan_device_from_handle( client_device );

    for (struct vulkan_queue *queue = device->queues; queue < device->queues + device->queue_count; queue++)
        if (!memcmp( &queue->info, info, sizeof(*info) )) return queue->client.queue;

    return VK_NULL_HANDLE;
}

static void win32u_vkGetDeviceQueue( VkDevice client_device, uint32_t family_index, uint32_t queue_index, VkQueue *client_queue )
{
    VkDeviceQueueInfo2 info = {.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_INFO_2};
    info.queueFamilyIndex = family_index;
    info.queueIndex = queue_index;

    *client_queue = device_find_queue( client_device, &info );
}

static void win32u_vkGetDeviceQueue2( VkDevice client_device, const VkDeviceQueueInfo2 *client_info, VkQueue *client_queue )
{
    VkDeviceQueueInfo2 info = *client_info;
    if (info.pNext) FIXME( "pNext not implemented\n" );
    info.pNext = NULL;

    *client_queue = device_find_queue( client_device, &info );
}

static VkResult win32u_vkAllocateMemory( VkDevice client_device, const VkMemoryAllocateInfo *client_alloc_info,
                                         const VkAllocationCallbacks *allocator, VkDeviceMemory *ret )
{
    VkImportMemoryFdInfoKHR fd_info = {.sType = VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR};
    VkMemoryAllocateInfo *alloc_info = (VkMemoryAllocateInfo *)client_alloc_info; /* cast away const, chain has been copied in the thunks */
    VkBaseOutStructure **next, *prev = (VkBaseOutStructure *)alloc_info;
    struct vulkan_device *device = vulkan_device_from_handle( client_device );
    struct vulkan_physical_device *physical_device = device->physical_device;
    struct vulkan_instance *instance = device->physical_device->instance;
    VkImportMemoryHostPointerInfoEXT host_pointer_info = {0}, *pointer_info = NULL;
    VkExportMemoryWin32HandleInfoKHR export_win32 = {.dwAccess = GENERIC_ALL};
    VkImportMemoryWin32HandleInfoKHR *import_win32 = NULL;
    VkDeviceMemory host_device_memory = VK_NULL_HANDLE;
    VkExportMemoryAllocateInfo *export_info = NULL;
    VkExternalMemoryHandleTypeFlagBits host_memory_type = get_host_external_memory_type();
    struct device_memory *memory;
    BOOL nt_shared = FALSE;
    BOOL native_shared_request;
    uint32_t shared_nvmap_id = 0;
    uint32_t mem_flags;
    void *mapping = NULL;
    VkResult res;
#ifdef __SWITCH__
    BOOL host_import_retry;
#endif
#ifdef WINE_NX_SWAP_POC
    struct horizon_swap_reclaim_budget reclaim_budget = { .remaining = SIZE_MAX };
    struct timespec alloc_start, alloc_end;
    unsigned int alloc_attempts = 0;
    BOOL reclaim_host_memory;

    clock_gettime( CLOCK_MONOTONIC, &alloc_start );
#endif

    for (next = &prev->pNext; *next; prev = *next, next = &(*next)->pNext)
    {
        switch ((*next)->sType)
        {
        case VK_STRUCTURE_TYPE_DEDICATED_ALLOCATION_MEMORY_ALLOCATE_INFO_NV: break;
        case VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO:
            export_info = (VkExportMemoryAllocateInfo *)*next;
            if (!(export_info->handleTypes & EXTERNAL_MEMORY_WIN32_BITS))
                FIXME( "Unsupported handle types %#x\n", export_info->handleTypes );
            else
            {
                nt_shared = !(export_info->handleTypes & (VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_KMT_BIT |
                                                          VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_KMT_BIT));
                export_info->handleTypes = host_memory_type;
#ifdef __SWITCH__
                if (host_memory_type == VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT)
                {
                    *next = (*next)->pNext; next = &prev;
                }
#endif
            }
            break;
        case VK_STRUCTURE_TYPE_EXPORT_MEMORY_WIN32_HANDLE_INFO_KHR:
            export_win32 = *(VkExportMemoryWin32HandleInfoKHR *)*next;
            *next = (*next)->pNext; next = &prev;
            break;
        case VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT:
            pointer_info = (VkImportMemoryHostPointerInfoEXT *)*next;
            break;
        case VK_STRUCTURE_TYPE_IMPORT_MEMORY_WIN32_HANDLE_INFO_KHR:
            import_win32 = (VkImportMemoryWin32HandleInfoKHR *)*next;
            *next = (*next)->pNext; next = &prev;
            break;
        case VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO: break;
        case VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO: break;
        case VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO_TENSOR_ARM: break;
        case VK_STRUCTURE_TYPE_MEMORY_OPAQUE_CAPTURE_ADDRESS_ALLOCATE_INFO: break;
        case VK_STRUCTURE_TYPE_MEMORY_PRIORITY_ALLOCATE_INFO_EXT: break;
        default: FIXME( "Unhandled sType %u.\n", (*next)->sType ); break;
        }
    }

    native_shared_request = host_memory_type == VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT &&
                            (export_info || import_win32);
    /* For host visible memory, we try to use VK_EXT_external_memory_host on wow64 to ensure that mapped pointer is 32-bit. */
    mem_flags = physical_device->memory_properties.memoryTypes[alloc_info->memoryTypeIndex].propertyFlags;
#ifdef __SWITCH__
    host_import_retry = !export_info && !import_win32 && !pointer_info && physical_device->external_memory_align &&
                        (mem_flags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) && nx_can_import_fragmented_memory( alloc_info );
#endif
    if (!native_shared_request && physical_device->external_memory_align &&
        (mem_flags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) && !pointer_info &&
#ifdef __SWITCH__
        !nx_driver_maps_preferred() &&
#endif
        (res = allocate_external_host_memory( device, alloc_info, mem_flags, &host_pointer_info )))
        return res;
    mapping = host_pointer_info.pHostPointer;

    if (!(memory = calloc( 1, sizeof(*memory) )))
    {
        if (mapping)
        {
            SIZE_T alloc_size = 0;
            NtFreeVirtualMemory( GetCurrentProcess(), &mapping, &alloc_size, MEM_RELEASE );
        }
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }

    if (import_win32)
    {
        switch (import_win32->handleType)
        {
        case VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_KMT_BIT:
        case VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_KMT_BIT:
            memory->global = PtrToUlong( import_win32->handle );
            memory->local = d3dkmt_open_resource( memory->global, NULL, &memory->mutex, &memory->sync );
            break;
        case VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT:
        case VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT:
        case VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_HEAP_BIT:
        case VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_RESOURCE_BIT:
        {
            HANDLE shared = import_win32->handle;
            if (import_win32->name && !(shared = open_shared_resource_from_name( import_win32->name ))) break;
            memory->local = d3dkmt_open_resource( 0, shared, &memory->mutex, &memory->sync );
            if (shared && shared != import_win32->handle) NtClose( shared );
            break;
        }
        default:
            FIXME( "Unsupported handle type %#x\n", import_win32->handleType );
            break;
        }

#if defined(__SWITCH__) && defined(WINE_NX_MESA_SWITCH)
        if (native_shared_request)
        {
            SIZE_T shared_size;

            if (!memory->local || !d3dkmt_resource_get_nvmap( memory->local, &shared_nvmap_id, &shared_size ) ||
                alloc_info->allocationSize > shared_size)
            {
                res = VK_ERROR_INVALID_EXTERNAL_HANDLE;
                goto failed;
            }
            alloc_info->allocationSize = shared_size;
        }
        else
#endif
        {
            if (device->client.device->extensions.has_VK_KHR_win32_keyed_mutex && memory->sync)
            {
                VkSemaphoreTypeCreateInfo semaphore_type = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO};
                VkSemaphoreCreateInfo semaphore_create = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, .pNext = &semaphore_type};
                VkImportSemaphoreFdInfoKHR fd_info = {.sType = VK_STRUCTURE_TYPE_IMPORT_SEMAPHORE_FD_INFO_KHR};

                semaphore_type.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
                if ((res = device->p_vkCreateSemaphore( device->host.device, &semaphore_create, NULL, &memory->semaphore ))) goto failed;

                fd_info.handleType = get_host_external_semaphore_type();
                fd_info.semaphore = memory->semaphore;
                if ((fd_info.fd = d3dkmt_object_get_fd( memory->sync )) < 0)
                {
                    res = VK_ERROR_INVALID_EXTERNAL_HANDLE;
                    goto failed;
                }

                if ((res = device->p_vkImportSemaphoreFdKHR( device->host.device, &fd_info ))) goto failed;
            }

            if ((fd_info.fd = d3dkmt_object_get_fd( memory->local )) < 0)
            {
                res = VK_ERROR_INVALID_EXTERNAL_HANDLE;
                goto failed;
            }

            fd_info.handleType = get_host_external_memory_type();
            fd_info.pNext = alloc_info->pNext;
            alloc_info->pNext = &fd_info;
        }
    }

#ifdef WINE_NX_SWAP_POC
    reclaim_host_memory = !import_win32 && !pointer_info && !mapping && !native_shared_request;
    do
    {
        alloc_attempts++;
        /* Let the driver trim its BO cache before reclaiming guest pages. */
        if (reclaim_host_memory) horizon_swap_native_begin();
#endif
#if defined(__SWITCH__) && defined(WINE_NX_MESA_SWITCH)
    if (native_shared_request)
        res = wine_nx_vk_allocate_shared_memory( device->host.device, alloc_info,
                                                 shared_nvmap_id, &host_device_memory );
    else
#endif
        res = device->p_vkAllocateMemory( device->host.device, alloc_info, NULL, &host_device_memory );
#ifdef WINE_NX_SWAP_POC
        if (reclaim_host_memory) horizon_swap_native_end();
#endif
#ifdef __SWITCH__
    if (res == VK_ERROR_OUT_OF_HOST_MEMORY && host_import_retry)
    {
        VkResult import_res;

        /* Chunked Wine backing can use holes too small for one native allocation. */
        host_import_retry = FALSE;
        import_res = allocate_external_host_memory( device, alloc_info, mem_flags, &host_pointer_info );
        if (!import_res && (mapping = host_pointer_info.pHostPointer))
        {
#ifdef WINE_NX_SWAP_POC
            alloc_attempts++;
            reclaim_host_memory = FALSE;
#endif
            res = device->p_vkAllocateMemory( device->host.device, alloc_info, NULL, &host_device_memory );
        }
        else if (import_res) res = import_res;
    }
#endif
#ifdef WINE_NX_SWAP_POC
    } while (res == VK_ERROR_OUT_OF_HOST_MEMORY && reclaim_host_memory &&
             horizon_swap_native_reclaim( alloc_info->allocationSize, &reclaim_budget ));
    clock_gettime( CLOCK_MONOTONIC, &alloc_end );
    unsigned long long alloc_ms = (alloc_end.tv_sec - alloc_start.tv_sec) * 1000LL +
                                 (alloc_end.tv_nsec - alloc_start.tv_nsec) / 1000000LL;
    if (alloc_attempts > 1 || alloc_ms >= 50 || alloc_info->allocationSize >= 64 * UINT64_C(1048576))
        nx_vk_trace( "[NXVK-ALLOC] size_kb=%llu backing=%s attempts=%u elapsed_ms=%llu result=%d",
                     (unsigned long long)alloc_info->allocationSize >> 10, mapping ? "host" : "native",
                     alloc_attempts, alloc_ms, res );
#endif
    if (res) goto failed;

    if (export_info)
    {
        if (!memory->local)
        {
#if defined(__SWITCH__) && defined(WINE_NX_MESA_SWITCH)
            if (native_shared_request)
            {
                void *reference;

                if (!wine_nx_vk_export_memory( host_device_memory, &shared_nvmap_id, &reference ))
                {
                    res = VK_ERROR_INVALID_EXTERNAL_HANDLE;
                    goto failed;
                }
                memory->local = d3dkmt_create_nvmap_resource( alloc_info->allocationSize,
                                                               shared_nvmap_id, reference,
                                                               nt_shared ? NULL : &memory->global );
                if (!memory->local)
                {
                    res = VK_ERROR_OUT_OF_HOST_MEMORY;
                    goto failed;
                }
            }
            else
#endif
            {
                VkMemoryGetFdInfoKHR get_fd_info = {.sType = VK_STRUCTURE_TYPE_MEMORY_GET_FD_INFO_KHR, .memory = host_device_memory};
                int fd = -1;

                switch ((get_fd_info.handleType = get_host_external_memory_type()))
                {
                case VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT:
                case VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT:
                    if ((res = device->p_vkGetMemoryFdKHR( device->host.device, &get_fd_info, &fd ))) goto failed;
                    break;
                default:
                    FIXME( "Unsupported handle type %#x\n", get_fd_info.handleType );
                    res = VK_ERROR_INVALID_EXTERNAL_HANDLE;
                    break;
                }

                if (fd < 0) goto failed;

                memory->local = d3dkmt_create_resource( fd, nt_shared ? NULL : &memory->global );
                close( fd );

                if (!memory->local)
                {
                    res = VK_ERROR_INVALID_EXTERNAL_HANDLE;
                    goto failed;
                }
            }
        }
        if (nt_shared && !(memory->shared = create_shared_resource_handle( memory->local, &export_win32 )))
        {
            res = VK_ERROR_INVALID_EXTERNAL_HANDLE;
            goto failed;
        }
    }

    vulkan_object_init( &memory->obj.obj, host_device_memory );
    memory->size = alloc_info->allocationSize;
    memory->vm_map = mapping;
    instance->p_insert_object( instance, &memory->obj.obj );
#ifdef __SWITCH__
    nx_memory_note_alloc( memory->size, mapping != NULL );
#endif

    *ret = memory->obj.client.device_memory;
    return VK_SUCCESS;

failed:
    WARN( "Failed to allocate memory, res %d\n", res );
#ifdef __SWITCH__
    if (nx_memory_log_failure())
    {
        nx_vk_trace( "[NXVK] vkAllocateMemory of %llu bytes of memory type %u failed: %d%s",
                     (unsigned long long)alloc_info->allocationSize, alloc_info->memoryTypeIndex, res,
                     mapping ? " (with an imported host mapping)" : "" );
    }
#endif
    if (host_device_memory) device->p_vkFreeMemory( device->host.device, host_device_memory, NULL );
    if (mapping)
    {
        SIZE_T alloc_size = 0;
        NtFreeVirtualMemory( GetCurrentProcess(), &mapping, &alloc_size, MEM_RELEASE );
    }
    if (memory->semaphore) device->p_vkDestroySemaphore( device->host.device, memory->semaphore, NULL );
    d3dkmt_destroy_resource( memory->local );
    d3dkmt_destroy_mutex( memory->mutex );
    d3dkmt_destroy_sync( memory->sync );
    free( memory );
    return res;
}

static void win32u_vkFreeMemory( VkDevice client_device, VkDeviceMemory client_memory, const VkAllocationCallbacks *allocator )
{
    struct vulkan_device *device = vulkan_device_from_handle( client_device );
    struct vulkan_physical_device *physical_device = device->physical_device;
    struct vulkan_instance *instance = device->physical_device->instance;
    struct device_memory *memory;

    if (!client_memory) return;
    memory = device_memory_from_handle( client_memory );

    if (memory->vm_map && !physical_device->external_memory_align)
    {
        const VkMemoryUnmapInfoKHR info =
        {
            .sType = VK_STRUCTURE_TYPE_MEMORY_UNMAP_INFO_KHR,
            .memory = memory->obj.host.device_memory,
            .flags = VK_MEMORY_UNMAP_RESERVE_BIT_EXT,
        };
        device->p_vkUnmapMemory2KHR( device->host.device, &info );
    }

    device->p_vkFreeMemory( device->host.device, memory->obj.host.device_memory, NULL );
    instance->p_remove_object( instance, &memory->obj.obj );
#ifdef __SWITCH__
    __atomic_add_fetch( &nx_memory_frees, 1, __ATOMIC_RELAXED );
    __atomic_add_fetch( &nx_memory_free_bytes, (LONGLONG)memory->size, __ATOMIC_RELAXED );
#endif

    if (memory->vm_map)
    {
        SIZE_T alloc_size = 0;
        NtFreeVirtualMemory( GetCurrentProcess(), &memory->vm_map, &alloc_size, MEM_RELEASE );
    }

    if (memory->semaphore) device->p_vkDestroySemaphore( device->host.device, memory->semaphore, NULL );
    if (memory->shared) NtClose( memory->shared );
    d3dkmt_destroy_resource( memory->local );
    d3dkmt_destroy_mutex( memory->mutex );
    d3dkmt_destroy_sync( memory->sync );
    free( memory );
}

static VkResult win32u_vkGetMemoryWin32HandleKHR( VkDevice client_device, const VkMemoryGetWin32HandleInfoKHR *handle_info, HANDLE *handle )
{
    struct vulkan_device *device = vulkan_device_from_handle( client_device );
    struct device_memory *memory = device_memory_from_handle( handle_info->memory );

    TRACE( "device %p, handle_info %p, handle %p\n", device, handle_info, handle );

    switch (handle_info->handleType)
    {
    case VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_KMT_BIT:
    case VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_KMT_BIT:
        if (!memory->global) return VK_ERROR_INVALID_EXTERNAL_HANDLE;
        TRACE( "Returning global D3DKMT handle %#x\n", memory->global );
        *handle = UlongToPtr( memory->global );
        return VK_SUCCESS;

    case VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT:
    case VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT:
    case VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_HEAP_BIT:
    case VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_RESOURCE_BIT:
        if (!memory->shared || NtDuplicateObject( NtCurrentProcess(), memory->shared, NtCurrentProcess(), handle,
                                                  0, 0, DUPLICATE_SAME_ATTRIBUTES | DUPLICATE_SAME_ACCESS ))
            return VK_ERROR_INVALID_EXTERNAL_HANDLE;
        TRACE( "Returning NT shared handle %p -> %p\n", memory->shared, *handle );
        return VK_SUCCESS;

    default:
        FIXME( "Unsupported handle type %#x\n", handle_info->handleType );
        return VK_ERROR_INCOMPATIBLE_DRIVER;
    }
}

static BOOL is_d3dkmt_global( D3DKMT_HANDLE handle )
{
    return (handle & 0xc0000000) && (handle & 0x3f) == 2;
}

static VkResult win32u_vkGetMemoryWin32HandlePropertiesKHR( VkDevice client_device, VkExternalMemoryHandleTypeFlagBits handle_type, HANDLE handle,
                                                            VkMemoryWin32HandlePropertiesKHR *handle_properties )
{
    static const UINT d3dkmt_type_bits = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_KMT_BIT | VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_KMT_BIT;
    struct vulkan_device *device = vulkan_device_from_handle( client_device );

    TRACE( "device %p, handle_type %#x, handle %p, handle_properties %p\n", device, handle_type, handle, handle_properties );

    if (is_d3dkmt_global( HandleToULong( handle ) )) handle_properties->memoryTypeBits = d3dkmt_type_bits;
    else handle_properties->memoryTypeBits = EXTERNAL_MEMORY_WIN32_BITS & ~d3dkmt_type_bits;

    return VK_SUCCESS;
}

static VkResult win32u_vkMapMemory2KHR( VkDevice client_device, const VkMemoryMapInfoKHR *map_info, void **data )
{
    struct vulkan_device *device = vulkan_device_from_handle( client_device );
    struct vulkan_physical_device *physical_device = device->physical_device;
    struct device_memory *memory = device_memory_from_handle( map_info->memory );
    VkMemoryMapInfoKHR info = *map_info;
    VkMemoryMapPlacedInfoEXT placed_info =
    {
        .sType = VK_STRUCTURE_TYPE_MEMORY_MAP_PLACED_INFO_EXT,
    };
    VkResult res;

    info.memory = memory->obj.host.device_memory;
    if (memory->vm_map)
    {
        *data = (char *)memory->vm_map + info.offset;
        TRACE( "returning %p\n", *data );
        res = VK_SUCCESS;
        goto done;
    }

    if (physical_device->map_placed_align)
    {
        SIZE_T alloc_size = memory->size;

        placed_info.pNext = info.pNext;
        info.pNext = &placed_info;
        info.offset = 0;
        info.size = VK_WHOLE_SIZE;
        info.flags |= VK_MEMORY_MAP_PLACED_BIT_EXT;

        if (NtAllocateVirtualMemory( GetCurrentProcess(), &placed_info.pPlacedAddress, zero_bits,
                                     &alloc_size, MEM_COMMIT, PAGE_READWRITE ))
        {
            ERR( "NtAllocateVirtualMemory failed\n" );
            return VK_ERROR_OUT_OF_HOST_MEMORY;
        }
    }

    if (device->p_vkMapMemory2KHR)
        res = device->p_vkMapMemory2KHR( device->host.device, &info, data );
    else
    {
        if (info.pNext) FIXME( "struct extension chain not implemented!\n" );
        res = device->p_vkMapMemory( device->host.device, info.memory, info.offset, info.size, info.flags, data );
    }

    if (placed_info.pPlacedAddress)
    {
        if (res != VK_SUCCESS)
        {
            SIZE_T alloc_size = 0;
            ERR( "vkMapMemory2EXT failed: %d\n", res );
            NtFreeVirtualMemory( GetCurrentProcess(), &placed_info.pPlacedAddress, &alloc_size, MEM_RELEASE );
            return res;
        }
        memory->vm_map = placed_info.pPlacedAddress;
        *data = (char *)memory->vm_map + map_info->offset;
        TRACE( "Using placed mapping %p\n", memory->vm_map );
    }

#ifdef __SWITCH__
    {
        static LONG map_logs;

        if (res == VK_SUCCESS && !memory->vm_map && __atomic_add_fetch( &map_logs, 1, __ATOMIC_RELAXED ) <= 8)
            nx_vk_trace( "[NXVK] driver mapping %p for %llu bytes", *data, (unsigned long long)memory->size );
    }
#endif
done:
#ifdef _WIN64
    if (NtCurrentTeb()->WowTebOffset && res == VK_SUCCESS &&
        ((UINT_PTR)*data > UINT32_MAX ||
         (map_info->size == VK_WHOLE_SIZE ? memory->size - map_info->offset : map_info->size) >
         0x100000000ULL - (UINT_PTR)*data))
    {
#ifdef __SWITCH__
        nx_vk_trace( "[NXVK] rejected Vulkan mapping %p: range exceeds the Win32 address space", *data );
#endif
        FIXME( "returned mapping %p does not fit 32-bit pointer\n", *data );
        if (!memory->vm_map) device->p_vkUnmapMemory( device->host.device, memory->obj.host.device_memory );
        *data = NULL;
        res = VK_ERROR_MEMORY_MAP_FAILED;
    }
#endif

    return res;
}

static VkResult win32u_vkMapMemory( VkDevice client_device, VkDeviceMemory client_memory, VkDeviceSize offset,
                                    VkDeviceSize size, VkMemoryMapFlags flags, void **data )
{
    const VkMemoryMapInfoKHR info =
    {
        .sType = VK_STRUCTURE_TYPE_MEMORY_MAP_INFO_KHR,
        .flags = flags,
        .memory = client_memory,
        .offset = offset,
        .size = size,
    };

    return win32u_vkMapMemory2KHR( client_device, &info, data );
}

static VkResult win32u_vkUnmapMemory2KHR( VkDevice client_device, const VkMemoryUnmapInfoKHR *unmap_info )
{
    struct vulkan_device *device = vulkan_device_from_handle( client_device );
    struct vulkan_physical_device *physical_device = device->physical_device;
    struct device_memory *memory = device_memory_from_handle( unmap_info->memory );
    VkMemoryUnmapInfoKHR info;
    VkResult res;

    if (memory->vm_map && physical_device->external_memory_align) return VK_SUCCESS;

    if (!device->p_vkUnmapMemory2KHR)
    {
        if (unmap_info->pNext || memory->vm_map) FIXME( "Not implemented\n" );
        device->p_vkUnmapMemory( device->host.device, memory->obj.host.device_memory );
        return VK_SUCCESS;
    }

    info = *unmap_info;
    info.memory = memory->obj.host.device_memory;
    if (memory->vm_map) info.flags |= VK_MEMORY_UNMAP_RESERVE_BIT_EXT;

    res = device->p_vkUnmapMemory2KHR( device->host.device, &info );

    if (res == VK_SUCCESS && memory->vm_map)
    {
        SIZE_T size = 0;
        NtFreeVirtualMemory( GetCurrentProcess(), &memory->vm_map, &size, MEM_RELEASE );
        memory->vm_map = NULL;
    }
    return res;
}

static void win32u_vkUnmapMemory( VkDevice client_device, VkDeviceMemory client_memory )
{
    const VkMemoryUnmapInfoKHR info =
    {
        .sType = VK_STRUCTURE_TYPE_MEMORY_UNMAP_INFO_KHR,
        .memory = client_memory,
    };

    win32u_vkUnmapMemory2KHR( client_device, &info );
}

static VkResult win32u_vkCreateBuffer( VkDevice client_device, const VkBufferCreateInfo *create_info,
                                       const VkAllocationCallbacks *allocator, VkBuffer *buffer )
{
    VkBaseOutStructure **next, *prev = (VkBaseOutStructure *)create_info; /* cast away const, chain has been copied in the thunks */
    struct vulkan_device *device = vulkan_device_from_handle( client_device );
    struct vulkan_physical_device *physical_device = device->physical_device;
    VkExternalMemoryBufferCreateInfo host_external_info, *external_info = NULL;

    for (next = &prev->pNext; *next; prev = *next, next = &(*next)->pNext)
    {
        switch ((*next)->sType)
        {
        case VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_CREATE_INFO_EXT: break;
        case VK_STRUCTURE_TYPE_BUFFER_OPAQUE_CAPTURE_ADDRESS_CREATE_INFO: break;
        case VK_STRUCTURE_TYPE_BUFFER_USAGE_FLAGS_2_CREATE_INFO: break;
        case VK_STRUCTURE_TYPE_DEDICATED_ALLOCATION_BUFFER_CREATE_INFO_NV: break;
        case VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO:
            external_info = (VkExternalMemoryBufferCreateInfo *)*next;
            if (!(external_info->handleTypes & EXTERNAL_MEMORY_WIN32_BITS))
                FIXME( "Unsupported handle types %#x\n", external_info->handleTypes );
            else
                external_info->handleTypes = get_host_external_memory_type();
            break;
        case VK_STRUCTURE_TYPE_OPAQUE_CAPTURE_DESCRIPTOR_DATA_CREATE_INFO_EXT: break;
        case VK_STRUCTURE_TYPE_VIDEO_PROFILE_LIST_INFO_KHR: break;
        default: FIXME( "Unhandled sType %u.\n", (*next)->sType ); break;
        }
    }

    if (physical_device->external_memory_align && !external_info)
    {
        host_external_info.sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO;
        host_external_info.pNext = create_info->pNext;
        host_external_info.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT;
        ((VkBufferCreateInfo *)create_info)->pNext = &host_external_info; /* cast away const, it has been copied in the thunks */
    }

    return device->p_vkCreateBuffer( device->host.device, create_info, NULL, buffer );
}

static void win32u_vkGetDeviceBufferMemoryRequirements( VkDevice client_device, const VkDeviceBufferMemoryRequirements *buffer_requirements,
                                                        VkMemoryRequirements2 *memory_requirements )
{
    VkBaseOutStructure **next, *prev = (VkBaseOutStructure *)buffer_requirements->pCreateInfo; /* cast away const, chain has been copied in the thunks */
    struct vulkan_device *device = vulkan_device_from_handle( client_device );
    VkExternalMemoryBufferCreateInfo *external_info;

    TRACE( "device %p, buffer_requirements %p, memory_requirements %p\n", device, buffer_requirements, memory_requirements );

    for (next = &prev->pNext; *next; prev = *next, next = &(*next)->pNext)
    {
        switch ((*next)->sType)
        {
        case VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_CREATE_INFO_EXT: break;
        case VK_STRUCTURE_TYPE_BUFFER_OPAQUE_CAPTURE_ADDRESS_CREATE_INFO: break;
        case VK_STRUCTURE_TYPE_BUFFER_USAGE_FLAGS_2_CREATE_INFO: break;
        case VK_STRUCTURE_TYPE_DEDICATED_ALLOCATION_BUFFER_CREATE_INFO_NV: break;
        case VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO:
            external_info = (VkExternalMemoryBufferCreateInfo *)*next;
            if (!(external_info->handleTypes & EXTERNAL_MEMORY_WIN32_BITS))
                FIXME( "Unsupported handle types %#x\n", external_info->handleTypes );
            else
                external_info->handleTypes = get_host_external_memory_type();
            break;
        case VK_STRUCTURE_TYPE_OPAQUE_CAPTURE_DESCRIPTOR_DATA_CREATE_INFO_EXT: break;
        case VK_STRUCTURE_TYPE_VIDEO_PROFILE_LIST_INFO_KHR: break;
        default: FIXME( "Unhandled sType %u.\n", (*next)->sType ); break;
        }
    }

    device->p_vkGetDeviceBufferMemoryRequirements( device->host.device, buffer_requirements, memory_requirements );
}

static void get_physical_device_external_buffer_properties( struct vulkan_physical_device *physical_device, const VkPhysicalDeviceExternalBufferInfo *client_buffer_info,
                                                            VkExternalBufferProperties *buffer_properties, PFN_vkGetPhysicalDeviceExternalBufferProperties p_vkGetPhysicalDeviceExternalBufferProperties )
{
    VkPhysicalDeviceExternalBufferInfo *buffer_info = (VkPhysicalDeviceExternalBufferInfo *)client_buffer_info; /* cast away const, it has been copied in the thunks */
    VkExternalMemoryHandleTypeFlagBits handle_type = 0;

    handle_type = buffer_info->handleType;
    if (handle_type & EXTERNAL_MEMORY_WIN32_BITS) buffer_info->handleType = get_host_external_memory_type();

    p_vkGetPhysicalDeviceExternalBufferProperties( physical_device->host.physical_device, buffer_info, buffer_properties );
    map_external_memory_properties( &buffer_properties->externalMemoryProperties, handle_type );
}

static void win32u_vkGetPhysicalDeviceExternalBufferProperties( VkPhysicalDevice client_physical_device, const VkPhysicalDeviceExternalBufferInfo *buffer_info,
                                                                VkExternalBufferProperties *buffer_properties )
{
    struct vulkan_physical_device *physical_device = vulkan_physical_device_from_handle( client_physical_device );
    struct vulkan_instance *instance = physical_device->instance;

    TRACE( "physical_device %p, buffer_info %p, buffer_properties %p\n", physical_device, buffer_info, buffer_properties );

    get_physical_device_external_buffer_properties( physical_device, buffer_info, buffer_properties, instance->p_vkGetPhysicalDeviceExternalBufferProperties );
}

static void win32u_vkGetPhysicalDeviceExternalBufferPropertiesKHR( VkPhysicalDevice client_physical_device, const VkPhysicalDeviceExternalBufferInfo *buffer_info,
                                                                   VkExternalBufferProperties *buffer_properties )
{
    struct vulkan_physical_device *physical_device = vulkan_physical_device_from_handle( client_physical_device );
    struct vulkan_instance *instance = physical_device->instance;

    TRACE( "physical_device %p, buffer_info %p, buffer_properties %p\n", physical_device, buffer_info, buffer_properties );

    get_physical_device_external_buffer_properties( physical_device, buffer_info, buffer_properties, instance->p_vkGetPhysicalDeviceExternalBufferPropertiesKHR );
}

static VkResult win32u_vkCreateImage( VkDevice client_device, const VkImageCreateInfo *create_info,
                                      const VkAllocationCallbacks *allocator, VkImage *image )
{
    VkBaseOutStructure **next, *prev = (VkBaseOutStructure *)create_info; /* cast away const, chain has been copied in the thunks */
    struct vulkan_device *device = vulkan_device_from_handle( client_device );
    struct vulkan_physical_device *physical_device = device->physical_device;
    VkExternalMemoryImageCreateInfo host_external_info, *external_info = NULL;

    for (next = &prev->pNext; *next; prev = *next, next = &(*next)->pNext)
    {
        switch ((*next)->sType)
        {
        case VK_STRUCTURE_TYPE_DEDICATED_ALLOCATION_IMAGE_CREATE_INFO_NV: break;
        case VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO:
            external_info = (VkExternalMemoryImageCreateInfo *)*next;
            if (!(external_info->handleTypes & EXTERNAL_MEMORY_WIN32_BITS))
                FIXME( "Unsupported handle types %#x\n", external_info->handleTypes );
            else
                external_info->handleTypes = get_host_external_memory_type();
            break;
        case VK_STRUCTURE_TYPE_IMAGE_ALIGNMENT_CONTROL_CREATE_INFO_MESA: break;
        case VK_STRUCTURE_TYPE_IMAGE_COMPRESSION_CONTROL_EXT: break;
        case VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO: break;
        case VK_STRUCTURE_TYPE_IMAGE_STENCIL_USAGE_CREATE_INFO: break;
        case VK_STRUCTURE_TYPE_IMAGE_SWAPCHAIN_CREATE_INFO_KHR: break;
        case VK_STRUCTURE_TYPE_OPAQUE_CAPTURE_DESCRIPTOR_DATA_CREATE_INFO_EXT: break;
        case VK_STRUCTURE_TYPE_OPTICAL_FLOW_IMAGE_FORMAT_INFO_NV: break;
        case VK_STRUCTURE_TYPE_VIDEO_PROFILE_LIST_INFO_KHR: break;
        default: FIXME( "Unhandled sType %u.\n", (*next)->sType ); break;
        }
    }

    if (physical_device->external_memory_align && !external_info)
    {
        host_external_info.sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO;
        host_external_info.pNext = create_info->pNext;
        host_external_info.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT;
        ((VkImageCreateInfo *)create_info)->pNext = &host_external_info; /* cast away const, it has been copied in the thunks */
    }

    return device->p_vkCreateImage( device->host.device, create_info, NULL, image );
}

static void win32u_vkGetDeviceImageMemoryRequirements( VkDevice client_device, const VkDeviceImageMemoryRequirements *image_requirements,
                                                       VkMemoryRequirements2 *memory_requirements )
{
    VkBaseOutStructure **next, *prev = (VkBaseOutStructure *)image_requirements->pCreateInfo; /* cast away const, chain has been copied in the thunks */
    struct vulkan_device *device = vulkan_device_from_handle( client_device );
    VkExternalMemoryImageCreateInfo *external_info;

    TRACE( "device %p, image_requirements %p, memory_requirements %p\n", device, image_requirements, memory_requirements );

    for (next = &prev->pNext; *next; prev = *next, next = &(*next)->pNext)
    {
        switch ((*next)->sType)
        {
        case VK_STRUCTURE_TYPE_DEDICATED_ALLOCATION_IMAGE_CREATE_INFO_NV: break;
        case VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO:
            external_info = (VkExternalMemoryImageCreateInfo *)*next;
            if (!(external_info->handleTypes & EXTERNAL_MEMORY_WIN32_BITS))
                FIXME( "Unsupported handle types %#x\n", external_info->handleTypes );
            else
                external_info->handleTypes = get_host_external_memory_type();
            break;
        case VK_STRUCTURE_TYPE_IMAGE_ALIGNMENT_CONTROL_CREATE_INFO_MESA: break;
        case VK_STRUCTURE_TYPE_IMAGE_COMPRESSION_CONTROL_EXT: break;
        case VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO: break;
        case VK_STRUCTURE_TYPE_IMAGE_STENCIL_USAGE_CREATE_INFO: break;
        case VK_STRUCTURE_TYPE_IMAGE_SWAPCHAIN_CREATE_INFO_KHR: break;
        case VK_STRUCTURE_TYPE_OPAQUE_CAPTURE_DESCRIPTOR_DATA_CREATE_INFO_EXT: break;
        case VK_STRUCTURE_TYPE_OPTICAL_FLOW_IMAGE_FORMAT_INFO_NV: break;
        case VK_STRUCTURE_TYPE_VIDEO_PROFILE_LIST_INFO_KHR: break;
        default: FIXME( "Unhandled sType %u.\n", (*next)->sType ); break;
        }
    }

    device->p_vkGetDeviceImageMemoryRequirements( device->host.device, image_requirements, memory_requirements );
}

static VkResult get_physical_device_image_format_properties( struct vulkan_physical_device *physical_device, const VkPhysicalDeviceImageFormatInfo2 *format_info,
                                                             VkImageFormatProperties2 *format_properties, PFN_vkGetPhysicalDeviceImageFormatProperties2 p_vkGetPhysicalDeviceImageFormatProperties2 )
{
    VkBaseOutStructure **next, *prev = (VkBaseOutStructure *)format_info; /* cast away const, chain has been copied in the thunks */
    VkExternalMemoryHandleTypeFlagBits handle_type = 0;
    VkResult res;

    TRACE( "physical_device %p, format_info %p, format_properties %p\n", physical_device, format_info, format_properties );

    for (next = &prev->pNext; *next; prev = *next, next = &(*next)->pNext)
    {
        switch ((*next)->sType)
        {
        case VK_STRUCTURE_TYPE_IMAGE_COMPRESSION_CONTROL_EXT: break;
        case VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO: break;
        case VK_STRUCTURE_TYPE_IMAGE_STENCIL_USAGE_CREATE_INFO: break;
        case VK_STRUCTURE_TYPE_OPTICAL_FLOW_IMAGE_FORMAT_INFO_NV: break;
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_IMAGE_FORMAT_INFO:
        {
            VkPhysicalDeviceExternalImageFormatInfo *external_info = (VkPhysicalDeviceExternalImageFormatInfo *)*next;
            handle_type = external_info->handleType;
            if (handle_type & EXTERNAL_MEMORY_WIN32_BITS) external_info->handleType = get_host_external_memory_type();
            break;
        }
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_VIEW_IMAGE_FORMAT_INFO_EXT: break;
        case VK_STRUCTURE_TYPE_VIDEO_PROFILE_LIST_INFO_KHR: break;
        default: FIXME( "Unhandled sType %u.\n", (*next)->sType ); break;
        }
    }

    res = p_vkGetPhysicalDeviceImageFormatProperties2( physical_device->host.physical_device, format_info, format_properties );
    for (prev = (VkBaseOutStructure *)format_properties, next = &prev->pNext; *next; prev = *next, next = &(*next)->pNext)
    {
        switch ((*next)->sType)
        {
        case VK_STRUCTURE_TYPE_EXTERNAL_IMAGE_FORMAT_PROPERTIES:
        {
            VkExternalImageFormatProperties *props = (VkExternalImageFormatProperties *)*next;
            map_external_memory_properties( &props->externalMemoryProperties, handle_type );
            break;
        }
        case VK_STRUCTURE_TYPE_FILTER_CUBIC_IMAGE_VIEW_IMAGE_FORMAT_PROPERTIES_EXT: break;
        case VK_STRUCTURE_TYPE_HOST_IMAGE_COPY_DEVICE_PERFORMANCE_QUERY: break;
        case VK_STRUCTURE_TYPE_IMAGE_COMPRESSION_PROPERTIES_EXT: break;
        case VK_STRUCTURE_TYPE_SAMPLER_YCBCR_CONVERSION_IMAGE_FORMAT_PROPERTIES: break;
        case VK_STRUCTURE_TYPE_TEXTURE_LOD_GATHER_FORMAT_PROPERTIES_AMD: break;
        default: FIXME( "Unhandled sType %u.\n", (*next)->sType ); break;
        }
    }

    return res;
}

static VkResult win32u_vkGetPhysicalDeviceImageFormatProperties2( VkPhysicalDevice client_physical_device, const VkPhysicalDeviceImageFormatInfo2 *format_info,
                                                                  VkImageFormatProperties2 *format_properties )
{
    struct vulkan_physical_device *physical_device = vulkan_physical_device_from_handle( client_physical_device );
    struct vulkan_instance *instance = physical_device->instance;

    TRACE( "physical_device %p, format_info %p, format_properties %p\n", physical_device, format_info, format_properties );

    return get_physical_device_image_format_properties( physical_device, format_info, format_properties, instance->p_vkGetPhysicalDeviceImageFormatProperties2 );
}

static VkResult win32u_vkGetPhysicalDeviceImageFormatProperties2KHR( VkPhysicalDevice client_physical_device, const VkPhysicalDeviceImageFormatInfo2 *format_info,
                                                                     VkImageFormatProperties2 *format_properties )
{
    struct vulkan_physical_device *physical_device = vulkan_physical_device_from_handle( client_physical_device );
    struct vulkan_instance *instance = physical_device->instance;

    TRACE( "physical_device %p, format_info %p, format_properties %p\n", physical_device, format_info, format_properties );

    return get_physical_device_image_format_properties( physical_device, format_info, format_properties, instance->p_vkGetPhysicalDeviceImageFormatProperties2KHR );
}

static VkResult win32u_vkCreateWin32SurfaceKHR( VkInstance client_instance, const VkWin32SurfaceCreateInfoKHR *create_info,
                                                const VkAllocationCallbacks *allocator, VkSurfaceKHR *ret )
{
    struct vulkan_instance *instance = vulkan_instance_from_handle( client_instance );
    VkSurfaceKHR host_surface;
    struct surface *surface;
    HWND dummy = NULL;
    VkResult res;

    TRACE( "client_instance %p, create_info %p, allocator %p, ret %p\n", client_instance, create_info, allocator, ret );
    if (allocator) FIXME( "Support for allocation callbacks not implemented yet\n" );

    if (!(surface = calloc( 1, sizeof(*surface) ))) return VK_ERROR_OUT_OF_HOST_MEMORY;

    /* Windows allows surfaces to be created with no HWND, they return VK_ERROR_SURFACE_LOST_KHR later */
    if (!(surface->hwnd = create_info->hwnd))
    {
        static const WCHAR staticW[] = {'s','t','a','t','i','c',0};
        UNICODE_STRING static_us = RTL_CONSTANT_STRING( staticW );
        dummy = NtUserCreateWindowEx( 0, &static_us, NULL, &static_us, WS_POPUP, 0, 0, 0, 0,
                                      NULL, NULL, NULL, NULL, 0, NULL, NULL, FALSE );
        WARN( "Created dummy window %p for null surface window\n", dummy );
        surface->hwnd = dummy;
    }

    if (!(surface->client = get_unused_client_surface( surface->hwnd, 0, fshack_enabled )))
        res = VK_ERROR_OUT_OF_HOST_MEMORY;
    else
    {
        res = driver_funcs->p_vulkan_surface_create( surface->client, instance, &host_surface );
        use_window_client_surface( surface->client, !res );
    }
    if (res)
    {
        if (surface->client) client_surface_release( surface->client );
        if (dummy) NtUserDestroyWindow( dummy );
        free( surface );
        return res;
    }
    set_window_pixel_format( surface->hwnd, -1, TRUE );

    vulkan_object_init( &surface->obj.obj, host_surface );
    surface->obj.instance = instance;
    instance->p_insert_object( instance, &surface->obj.obj );

    if (dummy) NtUserDestroyWindow( dummy );

    *ret = surface->obj.client.surface;
    return VK_SUCCESS;
}

static void win32u_vkDestroySurfaceKHR( VkInstance client_instance, VkSurfaceKHR client_surface,
                                        const VkAllocationCallbacks *allocator )
{
    struct vulkan_instance *instance = vulkan_instance_from_handle( client_instance );
    struct surface *surface = surface_from_handle( client_surface );

    if (!surface) return;

    TRACE( "instance %p, handle 0x%s, allocator %p\n", instance, wine_dbgstr_longlong( client_surface ), allocator );
    if (allocator) FIXME( "Support for allocation callbacks not implemented yet\n" );

    instance->p_vkDestroySurfaceKHR( instance->host.instance, surface->obj.host.surface, NULL /* allocator */ );
#if defined(__SWITCH__) && defined(WINE_NX_MESA_SWITCH)
    {
        extern void wine_nx_gl_release_window(void);
        wine_nx_gl_release_window();
    }
#endif
    use_window_client_surface( surface->client, FALSE );
    client_surface_release( surface->client );

    instance->p_remove_object( instance, &surface->obj.obj );

    free( surface );
}

static BOOL get_surface_rect( HWND hwnd, RECT *rect, UINT dpi )
{
    if (!NtUserGetPresentRect( hwnd, rect, dpi ) && !NtUserGetClientRect( hwnd, rect, dpi )) return FALSE;
    OffsetRect( rect, -rect->left, -rect->top );
    return TRUE;
}

static void adjust_surface_capabilities( struct vulkan_instance *instance, struct surface *surface,
                                         VkSurfaceCapabilitiesKHR *capabilities )
{
    VkExtent2D host_max = capabilities->maxImageExtent;
    RECT client_rect = {0};
    UINT width, height;

    /* Many Windows games, for example Strange Brigade, No Man's Sky, Path of Exile
     * and World War Z, do not expect that maxImageCount can be set to 0.
     * A value of 0 means that there is no limit on the number of images.
     * Nvidia reports 8 on Windows, AMD 16.
     * https://vulkan.gpuinfo.org/displayreport.php?id=9122#surface
     * https://vulkan.gpuinfo.org/displayreport.php?id=9121#surface
     */
    if (!capabilities->maxImageCount) capabilities->maxImageCount = max( capabilities->minImageCount, 16 );

    /* Update the image extents to match what the Win32 WSI would provide. */
    /* FIXME: handle DPI scaling, somehow */
    if (!get_surface_rect( surface->hwnd, &client_rect, NtUserGetDpiForWindow( surface->hwnd ) ))
    {
        /* Nothing to take them from: what the driver said stands. Reading them
         * out of the rect anyway takes them from whatever was on the stack,
         * and an extent of millions is a swapchain no device can make. */
        WARN( "surface %p, hwnd %p has no rect to take the extents from\n", surface, surface->hwnd );
        return;
    }
    width = client_rect.right - client_rect.left;
    height = client_rect.bottom - client_rect.top;
    /* Never more than the device can make, whatever the rect said. */
    if (host_max.width && width > host_max.width) width = host_max.width;
    if (host_max.height && height > host_max.height) height = host_max.height;
#ifdef __SWITCH__
    {
        VkExtent2D forced;

        /* A render resolution forced on the program: it is told the smaller
         * size, makes its swapchain at it and draws all of its picture into
         * it, which is enlarged into the screen's images like any swapchain
         * below the screen's (nx_scaled_host_extent). Told the window's size
         * and given smaller images, it would draw past their edges. */
        if (nx_forced_render_extent( width, height, &forced ))
        {
            width = forced.width;
            height = forced.height;
        }
    }
#endif
    capabilities->minImageExtent.width = width;
    capabilities->minImageExtent.height = height;
    capabilities->maxImageExtent.width = width;
    capabilities->maxImageExtent.height = height;
    capabilities->currentExtent.width = width;
    capabilities->currentExtent.height = height;
}

static VkResult win32u_vkGetPhysicalDeviceSurfaceCapabilitiesKHR( VkPhysicalDevice client_physical_device, VkSurfaceKHR client_surface,
                                                                  VkSurfaceCapabilitiesKHR *capabilities )
{
    struct vulkan_physical_device *physical_device = vulkan_physical_device_from_handle( client_physical_device );
    struct surface *surface = surface_from_handle( client_surface );
    struct vulkan_instance *instance = physical_device->instance;
    VkResult res;

    if (!NtUserIsWindow( surface->hwnd )) return VK_ERROR_SURFACE_LOST_KHR;
    res = instance->p_vkGetPhysicalDeviceSurfaceCapabilitiesKHR( physical_device->host.physical_device,
                                                       surface->obj.host.surface, capabilities );
    if (!res) adjust_surface_capabilities( instance, surface, capabilities );
    return res;
}

static VkResult win32u_vkGetPhysicalDeviceSurfaceCapabilities2KHR( VkPhysicalDevice client_physical_device, const VkPhysicalDeviceSurfaceInfo2KHR *surface_info,
                                                                   VkSurfaceCapabilities2KHR *capabilities )
{
    struct vulkan_physical_device *physical_device = vulkan_physical_device_from_handle( client_physical_device );
    struct surface *surface = surface_from_handle( surface_info->surface );
    VkPhysicalDeviceSurfaceInfo2KHR surface_info_host = *surface_info;
    struct vulkan_instance *instance = physical_device->instance;
    VkResult res;

    if (!instance->p_vkGetPhysicalDeviceSurfaceCapabilities2KHR)
    {
        /* Until the loader version exporting this function is common, emulate it using the older non-2 version. */
        if (surface_info->pNext || capabilities->pNext) FIXME( "Emulating vkGetPhysicalDeviceSurfaceCapabilities2KHR, ignoring pNext.\n" );
        return win32u_vkGetPhysicalDeviceSurfaceCapabilitiesKHR( client_physical_device, surface_info->surface,
                                                                 &capabilities->surfaceCapabilities );
    }

    surface_info_host.surface = surface->obj.host.surface;

    if (!NtUserIsWindow( surface->hwnd )) return VK_ERROR_SURFACE_LOST_KHR;
    res = instance->p_vkGetPhysicalDeviceSurfaceCapabilities2KHR( physical_device->host.physical_device,
                                                                     &surface_info_host, capabilities );
    if (!res) adjust_surface_capabilities( instance, surface, &capabilities->surfaceCapabilities );
    return res;
}

static VkResult win32u_vkGetPhysicalDevicePresentRectanglesKHR( VkPhysicalDevice client_physical_device, VkSurfaceKHR client_surface,
                                                                uint32_t *rect_count, VkRect2D *rects )
{
    struct vulkan_physical_device *physical_device = vulkan_physical_device_from_handle( client_physical_device );
    struct surface *surface = surface_from_handle( client_surface );
    struct vulkan_instance *instance = physical_device->instance;

    if (!NtUserIsWindow( surface->hwnd ))
    {
        if (rects && !*rect_count) return VK_INCOMPLETE;
        if (rects) memset( rects, 0, sizeof(VkRect2D) );
        *rect_count = 1;
        return VK_SUCCESS;
    }

    return instance->p_vkGetPhysicalDevicePresentRectanglesKHR( physical_device->host.physical_device,
                                                                   surface->obj.host.surface, rect_count, rects );
}

static void *find_vk_struct( void *s, VkStructureType t )
{
    VkBaseOutStructure *header;

    for (header = s; header; header = header->pNext)
    {
        if (header->sType == t) return header;
    }

    return NULL;
}

static void get_physical_device_properties2( struct vulkan_physical_device *physical_device, VkPhysicalDeviceProperties2 *properties2,
                                             PFN_vkGetPhysicalDeviceProperties2 p_vkGetPhysicalDeviceProperties2 )
{
    VkPhysicalDeviceIDProperties id_host = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES };
    VkPhysicalDeviceProperties2 properties2_host;
    VkPhysicalDeviceVulkan11Properties *vk11;
    VkPhysicalDeviceIDProperties *id;
    VkBool32 device_luid_valid;
    UINT32 node_mask = 0;
    const GUID *uuid;
    LUID luid;

    vk11 = find_vk_struct( properties2, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_PROPERTIES );
    id = find_vk_struct( properties2, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES );

    if (!vk11 && !id)
    {
        properties2_host = *properties2;
        id_host.pNext = properties2->pNext;
        properties2_host.pNext = &id_host;
        p_vkGetPhysicalDeviceProperties2( physical_device->host.physical_device, &properties2_host );
        properties2->properties = properties2_host.properties;
    }
    else p_vkGetPhysicalDeviceProperties2( physical_device->host.physical_device, properties2 );

    if (id)        uuid = (const GUID *)id->deviceUUID;
    else if (vk11) uuid = (const GUID *)vk11->deviceUUID;
    else           uuid = (const GUID *)id_host.deviceUUID;

    device_luid_valid = get_gpu_info_from_uuid( uuid, &luid, &node_mask, properties2->properties.deviceName );
    if (!device_luid_valid) WARN( "luid for %s not found\n", debugstr_guid(uuid) );

    if (id)
    {
        if (device_luid_valid) memcpy( &id->deviceLUID, &luid, sizeof(id->deviceLUID) );
        id->deviceLUIDValid = device_luid_valid;
        id->deviceNodeMask = node_mask;
    }

    if (vk11)
    {
        if (device_luid_valid) memcpy( &vk11->deviceLUID, &luid, sizeof(vk11->deviceLUID) );
        vk11->deviceLUIDValid = device_luid_valid;
        vk11->deviceNodeMask = node_mask;
    }


    TRACE( "deviceName:%s deviceLUIDValid:%d LUID:%08x:%08x.\n",
           properties2->properties.deviceName, device_luid_valid, luid.HighPart, luid.LowPart );
}

static void win32u_vkGetPhysicalDeviceProperties( VkPhysicalDevice client_physical_device, VkPhysicalDeviceProperties *properties )
{
    struct vulkan_physical_device *physical_device = vulkan_physical_device_from_handle( client_physical_device );
    VkPhysicalDeviceProperties2 properties2 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2 };

    if (!physical_device->instance->extensions.has_VK_KHR_get_physical_device_properties2)
    {
        physical_device->instance->p_vkGetPhysicalDeviceProperties( physical_device->host.physical_device, properties );
        return;
    }
    get_physical_device_properties2( physical_device, &properties2,
                                     physical_device->instance->p_vkGetPhysicalDeviceProperties2KHR );
    *properties = properties2.properties;
}

static void win32u_vkGetPhysicalDeviceProperties2( VkPhysicalDevice client_physical_device, VkPhysicalDeviceProperties2 *properties2 )
{
    struct vulkan_physical_device *physical_device = vulkan_physical_device_from_handle( client_physical_device );

    get_physical_device_properties2( physical_device, properties2, physical_device->instance->p_vkGetPhysicalDeviceProperties2 );
}

static void win32u_vkGetPhysicalDeviceProperties2KHR( VkPhysicalDevice client_physical_device, VkPhysicalDeviceProperties2 *properties2 )
{
    struct vulkan_physical_device *physical_device = vulkan_physical_device_from_handle( client_physical_device );

    get_physical_device_properties2( physical_device, properties2, physical_device->instance->p_vkGetPhysicalDeviceProperties2KHR );
}

static VkResult win32u_vkGetPhysicalDeviceSurfaceFormatsKHR( VkPhysicalDevice client_physical_device, VkSurfaceKHR client_surface,
                                                             uint32_t *format_count, VkSurfaceFormatKHR *formats )
{
    struct vulkan_physical_device *physical_device = vulkan_physical_device_from_handle( client_physical_device );
    struct surface *surface = surface_from_handle( client_surface );
    struct vulkan_instance *instance = physical_device->instance;

    return instance->p_vkGetPhysicalDeviceSurfaceFormatsKHR( physical_device->host.physical_device,
                                                                surface->obj.host.surface, format_count, formats );
}

static VkResult win32u_vkGetPhysicalDeviceSurfaceFormats2KHR( VkPhysicalDevice client_physical_device, const VkPhysicalDeviceSurfaceInfo2KHR *surface_info,
                                                              uint32_t *format_count, VkSurfaceFormat2KHR *formats )
{
    struct vulkan_physical_device *physical_device = vulkan_physical_device_from_handle( client_physical_device );
    struct surface *surface = surface_from_handle( surface_info->surface );
    VkPhysicalDeviceSurfaceInfo2KHR surface_info_host = *surface_info;
    struct vulkan_instance *instance = physical_device->instance;
    VkResult res;

    if (!instance->p_vkGetPhysicalDeviceSurfaceFormats2KHR)
    {
        VkSurfaceFormatKHR *surface_formats;
        UINT i;

        /* Until the loader version exporting this function is common, emulate it using the older non-2 version. */
        if (surface_info->pNext) FIXME( "Emulating vkGetPhysicalDeviceSurfaceFormats2KHR, ignoring pNext.\n" );
        if (!formats) return win32u_vkGetPhysicalDeviceSurfaceFormatsKHR( client_physical_device, surface_info->surface, format_count, NULL );

        surface_formats = calloc( *format_count, sizeof(*surface_formats) );
        if (!surface_formats) return VK_ERROR_OUT_OF_HOST_MEMORY;

        res = win32u_vkGetPhysicalDeviceSurfaceFormatsKHR( client_physical_device, surface_info->surface, format_count, surface_formats );
        if (!res || res == VK_INCOMPLETE) for (i = 0; i < *format_count; i++) formats[i].surfaceFormat = surface_formats[i];

        free( surface_formats );
        return res;
    }

    surface_info_host.surface = surface->obj.host.surface;

    return instance->p_vkGetPhysicalDeviceSurfaceFormats2KHR( physical_device->host.physical_device,
                                                                 &surface_info_host, format_count, formats );
}

static VkBool32 win32u_vkGetPhysicalDeviceWin32PresentationSupportKHR( VkPhysicalDevice client_physical_device, uint32_t queue )
{
    struct vulkan_physical_device *physical_device = vulkan_physical_device_from_handle( client_physical_device );
    return driver_funcs->p_get_physical_device_presentation_support( physical_device, queue );
}

static BOOL extents_equals( const VkExtent2D *extents, const RECT *rect )
{
#ifdef __SWITCH__
    VkExtent2D forced;

    /* Under a render resolution the swapchain is the size the surface's
     * capabilities gave, the smaller one (nx_forced_render_extent): it fits
     * the window as well as one of the window's size. */
    if (nx_forced_render_extent( rect->right - rect->left, rect->bottom - rect->top, &forced ) &&
        extents->width == forced.width && extents->height == forced.height)
        return TRUE;
#endif
    return extents->width == rect->right - rect->left && extents->height == rect->bottom - rect->top;
}

/*
#version 460

layout(local_size_x = 8, local_size_y = 8, local_size_z = 1) in;

layout(binding = 0) uniform sampler2D texSampler;
layout(binding = 1) uniform writeonly image2D outImage;
layout(push_constant) uniform pushConstants {
    //both in real image coords
    vec2 offset;
    vec2 extents;
} constants;

void main()
{
    vec2 texcoord = (vec2(gl_GlobalInvocationID.xy) - constants.offset) / constants.extents;
    vec4 c = texture(texSampler, texcoord);

    // Convert linear -> srgb
    bvec3 isLo = lessThanEqual(c.rgb, vec3(0.0031308f));
    vec3 loPart = c.rgb * 12.92f;
    vec3 hiPart = pow(c.rgb, vec3(5.0f / 12.0f)) * 1.055f - 0.055f;
    c.rgb = mix(hiPart, loPart, isLo);

    imageStore(outImage, ivec2(gl_GlobalInvocationID.xy), c);
}

*/
const uint32_t blit_comp_spv[] =
{
    0x07230203, 0x00010000, 0x0008000a, 0x0000005e, 0x00000000, 0x00020011, 0x00000001, 0x00020011,
    0x00000038, 0x0006000b, 0x00000001, 0x4c534c47, 0x6474732e, 0x3035342e, 0x00000000, 0x0003000e,
    0x00000000, 0x00000001, 0x0006000f, 0x00000005, 0x00000004, 0x6e69616d, 0x00000000, 0x0000000d,
    0x00060010, 0x00000004, 0x00000011, 0x00000008, 0x00000008, 0x00000001, 0x00030003, 0x00000002,
    0x000001cc, 0x00040005, 0x00000004, 0x6e69616d, 0x00000000, 0x00050005, 0x00000009, 0x63786574,
    0x64726f6f, 0x00000000, 0x00080005, 0x0000000d, 0x475f6c67, 0x61626f6c, 0x766e496c, 0x7461636f,
    0x496e6f69, 0x00000044, 0x00060005, 0x00000012, 0x68737570, 0x736e6f43, 0x746e6174, 0x00000073,
    0x00050006, 0x00000012, 0x00000000, 0x7366666f, 0x00007465, 0x00050006, 0x00000012, 0x00000001,
    0x65747865, 0x0073746e, 0x00050005, 0x00000014, 0x736e6f63, 0x746e6174, 0x00000073, 0x00030005,
    0x00000021, 0x00000063, 0x00050005, 0x00000025, 0x53786574, 0x6c706d61, 0x00007265, 0x00040005,
    0x0000002d, 0x6f4c7369, 0x00000000, 0x00040005, 0x00000035, 0x61506f6c, 0x00007472, 0x00040005,
    0x0000003a, 0x61506968, 0x00007472, 0x00050005, 0x00000055, 0x4974756f, 0x6567616d, 0x00000000,
    0x00040047, 0x0000000d, 0x0000000b, 0x0000001c, 0x00050048, 0x00000012, 0x00000000, 0x00000023,
    0x00000000, 0x00050048, 0x00000012, 0x00000001, 0x00000023, 0x00000008, 0x00030047, 0x00000012,
    0x00000002, 0x00040047, 0x00000025, 0x00000022, 0x00000000, 0x00040047, 0x00000025, 0x00000021,
    0x00000000, 0x00040047, 0x00000055, 0x00000022, 0x00000000, 0x00040047, 0x00000055, 0x00000021,
    0x00000001, 0x00030047, 0x00000055, 0x00000019, 0x00040047, 0x0000005d, 0x0000000b, 0x00000019,
    0x00020013, 0x00000002, 0x00030021, 0x00000003, 0x00000002, 0x00030016, 0x00000006, 0x00000020,
    0x00040017, 0x00000007, 0x00000006, 0x00000002, 0x00040020, 0x00000008, 0x00000007, 0x00000007,
    0x00040015, 0x0000000a, 0x00000020, 0x00000000, 0x00040017, 0x0000000b, 0x0000000a, 0x00000003,
    0x00040020, 0x0000000c, 0x00000001, 0x0000000b, 0x0004003b, 0x0000000c, 0x0000000d, 0x00000001,
    0x00040017, 0x0000000e, 0x0000000a, 0x00000002, 0x0004001e, 0x00000012, 0x00000007, 0x00000007,
    0x00040020, 0x00000013, 0x00000009, 0x00000012, 0x0004003b, 0x00000013, 0x00000014, 0x00000009,
    0x00040015, 0x00000015, 0x00000020, 0x00000001, 0x0004002b, 0x00000015, 0x00000016, 0x00000000,
    0x00040020, 0x00000017, 0x00000009, 0x00000007, 0x0004002b, 0x00000015, 0x0000001b, 0x00000001,
    0x00040017, 0x0000001f, 0x00000006, 0x00000004, 0x00040020, 0x00000020, 0x00000007, 0x0000001f,
    0x00090019, 0x00000022, 0x00000006, 0x00000001, 0x00000000, 0x00000000, 0x00000000, 0x00000001,
    0x00000000, 0x0003001b, 0x00000023, 0x00000022, 0x00040020, 0x00000024, 0x00000000, 0x00000023,
    0x0004003b, 0x00000024, 0x00000025, 0x00000000, 0x0004002b, 0x00000006, 0x00000028, 0x00000000,
    0x00020014, 0x0000002a, 0x00040017, 0x0000002b, 0x0000002a, 0x00000003, 0x00040020, 0x0000002c,
    0x00000007, 0x0000002b, 0x00040017, 0x0000002e, 0x00000006, 0x00000003, 0x0004002b, 0x00000006,
    0x00000031, 0x3b4d2e1c, 0x0006002c, 0x0000002e, 0x00000032, 0x00000031, 0x00000031, 0x00000031,
    0x00040020, 0x00000034, 0x00000007, 0x0000002e, 0x0004002b, 0x00000006, 0x00000038, 0x414eb852,
    0x0004002b, 0x00000006, 0x0000003d, 0x3ed55555, 0x0006002c, 0x0000002e, 0x0000003e, 0x0000003d,
    0x0000003d, 0x0000003d, 0x0004002b, 0x00000006, 0x00000040, 0x3f870a3d, 0x0004002b, 0x00000006,
    0x00000042, 0x3d6147ae, 0x0004002b, 0x0000000a, 0x00000049, 0x00000000, 0x00040020, 0x0000004a,
    0x00000007, 0x00000006, 0x0004002b, 0x0000000a, 0x0000004d, 0x00000001, 0x0004002b, 0x0000000a,
    0x00000050, 0x00000002, 0x00090019, 0x00000053, 0x00000006, 0x00000001, 0x00000000, 0x00000000,
    0x00000000, 0x00000002, 0x00000000, 0x00040020, 0x00000054, 0x00000000, 0x00000053, 0x0004003b,
    0x00000054, 0x00000055, 0x00000000, 0x00040017, 0x00000059, 0x00000015, 0x00000002, 0x0004002b,
    0x0000000a, 0x0000005c, 0x00000008, 0x0006002c, 0x0000000b, 0x0000005d, 0x0000005c, 0x0000005c,
    0x0000004d, 0x00050036, 0x00000002, 0x00000004, 0x00000000, 0x00000003, 0x000200f8, 0x00000005,
    0x0004003b, 0x00000008, 0x00000009, 0x00000007, 0x0004003b, 0x00000020, 0x00000021, 0x00000007,
    0x0004003b, 0x0000002c, 0x0000002d, 0x00000007, 0x0004003b, 0x00000034, 0x00000035, 0x00000007,
    0x0004003b, 0x00000034, 0x0000003a, 0x00000007, 0x0004003d, 0x0000000b, 0x0000000f, 0x0000000d,
    0x0007004f, 0x0000000e, 0x00000010, 0x0000000f, 0x0000000f, 0x00000000, 0x00000001, 0x00040070,
    0x00000007, 0x00000011, 0x00000010, 0x00050041, 0x00000017, 0x00000018, 0x00000014, 0x00000016,
    0x0004003d, 0x00000007, 0x00000019, 0x00000018, 0x00050083, 0x00000007, 0x0000001a, 0x00000011,
    0x00000019, 0x00050041, 0x00000017, 0x0000001c, 0x00000014, 0x0000001b, 0x0004003d, 0x00000007,
    0x0000001d, 0x0000001c, 0x00050088, 0x00000007, 0x0000001e, 0x0000001a, 0x0000001d, 0x0003003e,
    0x00000009, 0x0000001e, 0x0004003d, 0x00000023, 0x00000026, 0x00000025, 0x0004003d, 0x00000007,
    0x00000027, 0x00000009, 0x00070058, 0x0000001f, 0x00000029, 0x00000026, 0x00000027, 0x00000002,
    0x00000028, 0x0003003e, 0x00000021, 0x00000029, 0x0004003d, 0x0000001f, 0x0000002f, 0x00000021,
    0x0008004f, 0x0000002e, 0x00000030, 0x0000002f, 0x0000002f, 0x00000000, 0x00000001, 0x00000002,
    0x000500bc, 0x0000002b, 0x00000033, 0x00000030, 0x00000032, 0x0003003e, 0x0000002d, 0x00000033,
    0x0004003d, 0x0000001f, 0x00000036, 0x00000021, 0x0008004f, 0x0000002e, 0x00000037, 0x00000036,
    0x00000036, 0x00000000, 0x00000001, 0x00000002, 0x0005008e, 0x0000002e, 0x00000039, 0x00000037,
    0x00000038, 0x0003003e, 0x00000035, 0x00000039, 0x0004003d, 0x0000001f, 0x0000003b, 0x00000021,
    0x0008004f, 0x0000002e, 0x0000003c, 0x0000003b, 0x0000003b, 0x00000000, 0x00000001, 0x00000002,
    0x0007000c, 0x0000002e, 0x0000003f, 0x00000001, 0x0000001a, 0x0000003c, 0x0000003e, 0x0005008e,
    0x0000002e, 0x00000041, 0x0000003f, 0x00000040, 0x00060050, 0x0000002e, 0x00000043, 0x00000042,
    0x00000042, 0x00000042, 0x00050083, 0x0000002e, 0x00000044, 0x00000041, 0x00000043, 0x0003003e,
    0x0000003a, 0x00000044, 0x0004003d, 0x0000002e, 0x00000045, 0x0000003a, 0x0004003d, 0x0000002e,
    0x00000046, 0x00000035, 0x0004003d, 0x0000002b, 0x00000047, 0x0000002d, 0x000600a9, 0x0000002e,
    0x00000048, 0x00000047, 0x00000046, 0x00000045, 0x00050041, 0x0000004a, 0x0000004b, 0x00000021,
    0x00000049, 0x00050051, 0x00000006, 0x0000004c, 0x00000048, 0x00000000, 0x0003003e, 0x0000004b,
    0x0000004c, 0x00050041, 0x0000004a, 0x0000004e, 0x00000021, 0x0000004d, 0x00050051, 0x00000006,
    0x0000004f, 0x00000048, 0x00000001, 0x0003003e, 0x0000004e, 0x0000004f, 0x00050041, 0x0000004a,
    0x00000051, 0x00000021, 0x00000050, 0x00050051, 0x00000006, 0x00000052, 0x00000048, 0x00000002,
    0x0003003e, 0x00000051, 0x00000052, 0x0004003d, 0x00000053, 0x00000056, 0x00000055, 0x0004003d,
    0x0000000b, 0x00000057, 0x0000000d, 0x0007004f, 0x0000000e, 0x00000058, 0x00000057, 0x00000057,
    0x00000000, 0x00000001, 0x0004007c, 0x00000059, 0x0000005a, 0x00000058, 0x0004003d, 0x0000001f,
    0x0000005b, 0x00000021, 0x00040063, 0x00000056, 0x0000005a, 0x0000005b, 0x000100fd, 0x00010038,
};

/* What the blit is told; the FSR passes have their own (fshack_fsr.h). */
struct fs_hack_constants
{
    float offset[2];
    float extents[2];
};

#include "fshack_fsr.h"

/* What a swapchain's scaler is told, and how many groups of 8x8 pixels its
 * first shader is run for; FSR's second is run for all of the screen. */
struct fs_hack_scaler
{
    union
    {
        struct fs_hack_constants blit;
        struct fsr_constants fsr;
    } constants;
    uint32_t size;
    uint32_t groups[2];
};

#ifdef __SWITCH__
/* Places the picture of a swapchain on the screen, and picks what enlarges it. */
static void nx_place_picture( struct swapchain *swapchain )
{
    static const char *const names[] = { "whole", "edges cropped", "stretched", "its own size" };
    const VkExtent2D *extents = &swapchain->extents, *screen = &swapchain->nx_extent;
    const BOOL scaled = extents->width != screen->width || extents->height != screen->height;
    struct nx_picture *picture = &swapchain->nx_picture;
    double width = extents->width, height = extents->height;
    int mode = (&wine_nx_picture_mode) ? wine_nx_picture_mode : PICTURE_WHOLE;
    BOOL whole_steps = nx_upscaling_mode != 1 && fs_hack_is_integer();
    struct picture_scale scale;
    RECT window;

    if (mode < PICTURE_WHOLE || mode > PICTURE_OWN_SIZE) mode = PICTURE_WHOLE;
    if (!swapchain->surface)
    {
        /* OpenGL's frames (winnx_gl_present.h) have another size than the
         * screen's with display mode emulation off only: stretched over it, as
         * the console does without frame generation (winnx_opengl.c,
         * nx_screen_fit). */
        mode = PICTURE_STRETCHED;
        whole_steps = FALSE;
    }
    else if ((!whole_steps || mode == PICTURE_OWN_SIZE) &&
             get_surface_rect( swapchain->surface->hwnd, &window, NtUserGetDpiForWindow( swapchain->surface->hwnd ) ) &&
             extents_equals( extents, &window ))
    {
        /* The place is the window's. Under a render resolution its picture is
         * drawn smaller, and in the window's shape but for the rounding to
         * whole pixels. */
        width = window.right;
        height = window.bottom;
    }
    scale = picture_scale( mode, whole_steps, width, height, screen->width, screen->height );
    width = width * scale.num_x / scale.den_x;
    height = height * scale.num_y / scale.den_y;
    swapchain->fsr = scaled && nx_upscaling_mode == 1 &&
                     picture_is_for_easu( extents->width, extents->height, width, height );
    /* FSR draws whole pixels, and a pixel's edges stay where they are enlarged
     * by a whole number, or not at all. */
    if (swapchain->fsr || whole_steps || mode == PICTURE_OWN_SIZE)
    {
        width = floor( width + 0.5 );
        height = floor( height + 0.5 );
        picture->left = floor( (screen->width - width) / 2 );
        picture->top = floor( (screen->height - height) / 2 );
    }
    else
    {
        picture->left = (screen->width - width) / 2;
        picture->top = (screen->height - height) / 2;
    }
    picture->width = width;
    picture->height = height;
    picture->whole_steps = whole_steps;
    picture->bars[0] = picture->left >= 0.5f;
    picture->bars[1] = picture->top >= 0.5f;
    if (scaled)
        nx_vk_trace( "[NXVK] a picture of %ux%u is shown over %gx%g of the %ux%u screen, from %g,%g: %s, %s", extents->width,
                     extents->height, picture->width, picture->height, screen->width, screen->height, picture->left,
                     picture->top, whole_steps && mode != PICTURE_OWN_SIZE ? names[PICTURE_WHOLE] : names[mode],
                     swapchain->fsr ? "FSR 1.0" : whole_steps ? "whole steps" : "bilinear" );
}
#endif

static void get_fs_hack_scaler( const struct swapchain *swapchain, const VkExtent2D *host_extents,
                                struct fs_hack_scaler *scaler )
{
    const VkExtent2D *extents = &swapchain->extents;
    struct fs_hack_constants *blit = &scaler->constants.blit;
#ifdef __SWITCH__
    const struct nx_picture *picture = &swapchain->nx_picture;
    const float place[4] = { picture->left, picture->top, picture->width, picture->height };
#else
    const float place[4] = { 0, 0, host_extents->width, host_extents->height };
#endif

    if (swapchain->fsr)
    {
        const uint32_t image[2] = { extents->width, extents->height }, screen[2] = { host_extents->width, host_extents->height };

        fsr_set_constants( &scaler->constants.fsr, scaler->groups, image, place, screen, nx_upscaling_sharpness );
#ifdef WINE_NX_MESA_SWITCH
        scaler->constants.fsr.strength = swapchain->nx_strength;
#endif
        scaler->size = sizeof(scaler->constants.fsr);
        return;
    }
#ifdef __SWITCH__
    /* The image where nx_place_picture has it; the sampler's black border
     * fills the bars. texcoord = (id + 0.5 - offset) / extents. */
    blit->offset[0] = place[0] - 0.5f;
    blit->offset[1] = place[1] - 0.5f;
#else
    /* vec2: blit dst offset in real coords */
    /* offset by 0.5f because sampling is relative to pixel center */
    blit->offset[0] = -0.5f * host_extents->width / extents->width;
    blit->offset[1] = -0.5f * host_extents->height / extents->height;
#endif
    /* vec2: blit dst extents in real coords */
    blit->extents[0] = place[2];
    blit->extents[1] = place[3];
    scaler->size = sizeof(*blit);
    /* local sizes in shader are 8 */
    scaler->groups[0] = (host_extents->width + 7) / 8;
    scaler->groups[1] = (host_extents->height + 7) / 8;
}

static VkResult create_pipeline( struct vulkan_device *device, struct swapchain *swapchain, const uint32_t *code,
                                 size_t size, VkPipeline *pipeline )
{
    VkShaderModuleCreateInfo shaderInfo = {0};
    VkShaderModule shaderModule;
    VkComputePipelineCreateInfo pipelineInfo = {0};
    VkResult res;

    shaderInfo.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    shaderInfo.codeSize = size;
    shaderInfo.pCode = code;
    if ((res = device->p_vkCreateShaderModule( device->host.device, &shaderInfo, NULL, &shaderModule )))
    {
        ERR( "vkCreateShaderModule: %d\n", res );
        return res;
    }

    pipelineInfo.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
    pipelineInfo.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    pipelineInfo.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    pipelineInfo.stage.module = shaderModule;
    pipelineInfo.stage.pName = "main";
    pipelineInfo.layout = swapchain->pipeline_layout;
    pipelineInfo.basePipelineHandle = VK_NULL_HANDLE;
    pipelineInfo.basePipelineIndex = -1;

    res = device->p_vkCreateComputePipelines( device->host.device, VK_NULL_HANDLE, 1, &pipelineInfo, NULL, pipeline );
    if (res) ERR( "vkCreateComputePipelines: %d\n", res );
    device->p_vkDestroyShaderModule( device->host.device, shaderModule, NULL );
    return res;
}

static VkResult create_descriptor_set( struct vulkan_device *device, struct swapchain *swapchain, struct fs_hack_image *hack )
{
    VkDescriptorImageInfo userDescriptorImageInfo = {0}, realDescriptorImageInfo = {0};
    VkDescriptorSetAllocateInfo descriptorAllocInfo = {0};
    VkDescriptorImageInfo midDescriptorImageInfo = {0};
    VkWriteDescriptorSet descriptorWrites[4] = {{0}, {0}, {0}, {0}};
    VkResult res;

    descriptorAllocInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    descriptorAllocInfo.descriptorPool = swapchain->descriptor_pool;
    descriptorAllocInfo.descriptorSetCount = 1;
    descriptorAllocInfo.pSetLayouts = &swapchain->descriptor_set_layout;

    if ((res = device->p_vkAllocateDescriptorSets( device->host.device, &descriptorAllocInfo, &hack->descriptor_set )))
    {
        ERR( "vkAllocateDescriptorSets: %d\n", res );
        return res;
    }

    userDescriptorImageInfo.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    userDescriptorImageInfo.imageView = swapchain->fsr ? hack->gamma_view : hack->user_view;
    userDescriptorImageInfo.sampler = swapchain->sampler;

    realDescriptorImageInfo.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
    realDescriptorImageInfo.imageView = hack->blit_view;

    descriptorWrites[0].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    descriptorWrites[0].dstSet = hack->descriptor_set;
    descriptorWrites[0].dstBinding = 0;
    descriptorWrites[0].dstArrayElement = 0;
    descriptorWrites[0].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    descriptorWrites[0].descriptorCount = 1;
    descriptorWrites[0].pImageInfo = &userDescriptorImageInfo;

    descriptorWrites[1].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    descriptorWrites[1].dstSet = hack->descriptor_set;
    descriptorWrites[1].dstBinding = 1;
    descriptorWrites[1].dstArrayElement = 0;
    descriptorWrites[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    descriptorWrites[1].descriptorCount = 1;
    descriptorWrites[1].pImageInfo = &realDescriptorImageInfo;

    midDescriptorImageInfo.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
    midDescriptorImageInfo.imageView = hack->mid_view;
    midDescriptorImageInfo.sampler = swapchain->sampler;

    descriptorWrites[2].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    descriptorWrites[2].dstSet = hack->descriptor_set;
    descriptorWrites[2].dstBinding = 2;
    descriptorWrites[2].dstArrayElement = 0;
    descriptorWrites[2].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    descriptorWrites[2].descriptorCount = 1;
    descriptorWrites[2].pImageInfo = &midDescriptorImageInfo;

    /* EASU writes it, RCAS reads it as a texture */
    descriptorWrites[3] = descriptorWrites[2];
    descriptorWrites[3].dstBinding = 3;
    descriptorWrites[3].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;

    device->p_vkUpdateDescriptorSets( device->host.device, swapchain->fsr ? 4 : 2, descriptorWrites, 0, NULL );
    return VK_SUCCESS;
}

static VkResult init_blit_images( struct vulkan_device *device, struct swapchain *swapchain )
{
    VkResult res;
    VkSamplerCreateInfo samplerInfo = {0};
    VkDescriptorPoolSize poolSizes[2] = {{0}, {0}};
    VkDescriptorPoolCreateInfo poolInfo = {0};
    VkDescriptorSetLayoutBinding layoutBindings[4] = {{0}, {0}, {0}, {0}};
    VkDescriptorSetLayoutCreateInfo descriptorLayoutInfo = {0};
    VkPipelineLayoutCreateInfo pipelineLayoutInfo = {0};
    VkPushConstantRange pushConstants;
    VkImageViewCreateInfo viewInfo = {0};
    uint32_t i;

    samplerInfo.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    samplerInfo.magFilter = samplerInfo.minFilter = fs_hack_is_integer() ? VK_FILTER_NEAREST : VK_FILTER_LINEAR;
    /* The blit's bars are the border; EASU draws its own, and its taps past
     * the image's edge must see the edge, not black. */
    samplerInfo.addressModeU = samplerInfo.addressModeV = samplerInfo.addressModeW =
        swapchain->fsr ? VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE : VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
#ifdef __SWITCH__
    samplerInfo.magFilter = samplerInfo.minFilter = swapchain->nx_picture.whole_steps ? VK_FILTER_NEAREST : VK_FILTER_LINEAR;
    /* Nor does an edge of the picture darken where the screen ends with it. */
    if (!swapchain->nx_picture.bars[0]) samplerInfo.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    if (!swapchain->nx_picture.bars[1]) samplerInfo.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
#endif
    samplerInfo.anisotropyEnable = VK_FALSE;
    samplerInfo.maxAnisotropy = 1;
    samplerInfo.borderColor = VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK;
    samplerInfo.unnormalizedCoordinates = VK_FALSE;
    samplerInfo.compareEnable = VK_FALSE;
    samplerInfo.compareOp = VK_COMPARE_OP_ALWAYS;
    samplerInfo.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
    samplerInfo.mipLodBias = 0.0f;
    samplerInfo.minLod = 0.0f;
    samplerInfo.maxLod = 0.0f;

    if ((res = device->p_vkCreateSampler( device->host.device, &samplerInfo, NULL, &swapchain->sampler )))
    {
        WARN( "vkCreateSampler failed, res=%d\n", res );
        return res;
    }

    poolSizes[0].type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    poolSizes[0].descriptorCount = swapchain->n_images * (swapchain->fsr ? 2 : 1);
    poolSizes[1].type = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    poolSizes[1].descriptorCount = swapchain->n_images * (swapchain->fsr ? 2 : 1);

    poolInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    poolInfo.poolSizeCount = 2;
    poolInfo.pPoolSizes = poolSizes;
    poolInfo.maxSets = swapchain->n_images;

    if ((res = device->p_vkCreateDescriptorPool( device->host.device, &poolInfo, NULL, &swapchain->descriptor_pool )))
    {
        ERR( "vkCreateDescriptorPool: %d\n", res );
        goto fail;
    }

    layoutBindings[0].binding = 0;
    layoutBindings[0].descriptorCount = 1;
    layoutBindings[0].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    layoutBindings[0].pImmutableSamplers = NULL;
    layoutBindings[0].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;

    layoutBindings[1].binding = 1;
    layoutBindings[1].descriptorCount = 1;
    layoutBindings[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    layoutBindings[1].pImmutableSamplers = NULL;
    layoutBindings[1].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;

    layoutBindings[2] = layoutBindings[1];
    layoutBindings[2].binding = 2;
    layoutBindings[3] = layoutBindings[0];
    layoutBindings[3].binding = 3;

    descriptorLayoutInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    descriptorLayoutInfo.bindingCount = swapchain->fsr ? 4 : 2;
    descriptorLayoutInfo.pBindings = layoutBindings;

    if ((res = device->p_vkCreateDescriptorSetLayout( device->host.device, &descriptorLayoutInfo,
                                                      NULL, &swapchain->descriptor_set_layout )))
    {
        ERR( "vkCreateDescriptorSetLayout: %d\n", res );
        goto fail;
    }

    pushConstants.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    pushConstants.offset = 0;
    pushConstants.size = swapchain->fsr ? sizeof(struct fsr_constants) : sizeof(struct fs_hack_constants);

    pipelineLayoutInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    pipelineLayoutInfo.setLayoutCount = 1;
    pipelineLayoutInfo.pSetLayouts = &swapchain->descriptor_set_layout;
    pipelineLayoutInfo.pushConstantRangeCount = 1;
    pipelineLayoutInfo.pPushConstantRanges = &pushConstants;

    if ((res = device->p_vkCreatePipelineLayout( device->host.device, &pipelineLayoutInfo, NULL,
                                                 &swapchain->pipeline_layout )))
    {
        ERR( "vkCreatePipelineLayout: %d\n", res );
        goto fail;
    }

    if (swapchain->fsr)
    {
        if ((res = create_pipeline( device, swapchain, easu_comp_spv, sizeof(easu_comp_spv), &swapchain->pipeline )) ||
            (res = create_pipeline( device, swapchain, rcas_comp_spv, sizeof(rcas_comp_spv), &swapchain->rcas_pipeline )))
            goto fail;
    }
    else if ((res = create_pipeline( device, swapchain, blit_comp_spv, sizeof(blit_comp_spv), &swapchain->pipeline )))
        goto fail;

    for (i = 0; i < swapchain->n_images; ++i)
    {
        struct fs_hack_image *hack = &swapchain->fs_hack_images[i];

        viewInfo.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        viewInfo.image = hack->swapchain_image;
        viewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
        viewInfo.format = VK_FORMAT_B8G8R8A8_UNORM;
        viewInfo.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        viewInfo.subresourceRange.baseMipLevel = 0;
        viewInfo.subresourceRange.levelCount = 1;
        viewInfo.subresourceRange.baseArrayLayer = 0;
        viewInfo.subresourceRange.layerCount = 1;

        if ((res = device->p_vkCreateImageView( device->host.device, &viewInfo, NULL, &hack->blit_view )))
        {
            ERR( "vkCreateImageView(blit): %d\n", res );
            goto fail;
        }

        if ((res = create_descriptor_set( device, swapchain, hack ))) goto fail;
    }

    return VK_SUCCESS;

fail:
    for (i = 0; i < swapchain->n_images; ++i)
    {
        struct fs_hack_image *hack = &swapchain->fs_hack_images[i];

        device->p_vkDestroyImageView( device->host.device, hack->blit_view, NULL );
        hack->blit_view = VK_NULL_HANDLE;
    }

    device->p_vkDestroyPipeline( device->host.device, swapchain->pipeline, NULL );
    swapchain->pipeline = VK_NULL_HANDLE;
    device->p_vkDestroyPipeline( device->host.device, swapchain->rcas_pipeline, NULL );
    swapchain->rcas_pipeline = VK_NULL_HANDLE;

    device->p_vkDestroyPipelineLayout( device->host.device, swapchain->pipeline_layout, NULL );
    swapchain->pipeline_layout = VK_NULL_HANDLE;

    device->p_vkDestroyDescriptorSetLayout( device->host.device, swapchain->descriptor_set_layout, NULL );
    swapchain->descriptor_set_layout = VK_NULL_HANDLE;

    device->p_vkDestroyDescriptorPool( device->host.device, swapchain->descriptor_pool, NULL );
    swapchain->descriptor_pool = VK_NULL_HANDLE;

    device->p_vkDestroySampler( device->host.device, swapchain->sampler, NULL );
    swapchain->sampler = VK_NULL_HANDLE;

    return res;
}

static void destroy_fs_hack_image( struct vulkan_device *device, struct swapchain *swapchain, struct fs_hack_image *hack )
{
    device->p_vkDestroyImageView( device->host.device, hack->user_view, NULL );
    device->p_vkDestroyImageView( device->host.device, hack->blit_view, NULL );
    device->p_vkDestroyImageView( device->host.device, hack->gamma_view, NULL );
    device->p_vkDestroyImageView( device->host.device, hack->mid_view, NULL );
    device->p_vkDestroyImage( device->host.device, hack->user_image, NULL );
    device->p_vkDestroyImage( device->host.device, hack->mid_image, NULL );
    if (hack->cmd) device->p_vkFreeCommandBuffers( device->host.device, swapchain->cmd_pools[hack->cmd_queue_idx], 1, &hack->cmd );
    device->p_vkDestroySemaphore( device->host.device, hack->blit_finished, NULL );
}

/* However much of it was made. */
static void destroy_fs_hack( struct vulkan_device *device, struct swapchain *swapchain )
{
    for (uint32_t i = 0; i < swapchain->n_images; ++i)
        destroy_fs_hack_image( device, swapchain, &swapchain->fs_hack_images[i] );
    for (uint32_t i = 0; swapchain->cmd_pools && i < device->queue_count; ++i)
        if (swapchain->cmd_pools[i])
            device->p_vkDestroyCommandPool( device->host.device, swapchain->cmd_pools[i], NULL );

    device->p_vkDestroyPipeline( device->host.device, swapchain->pipeline, NULL );
    device->p_vkDestroyPipeline( device->host.device, swapchain->rcas_pipeline, NULL );
    device->p_vkDestroyPipelineLayout( device->host.device, swapchain->pipeline_layout, NULL );
    device->p_vkDestroyDescriptorSetLayout( device->host.device, swapchain->descriptor_set_layout, NULL );
    device->p_vkDestroyDescriptorPool( device->host.device, swapchain->descriptor_pool, NULL );
    device->p_vkDestroySampler( device->host.device, swapchain->sampler, NULL );
    device->p_vkFreeMemory( device->host.device, swapchain->user_image_memory, NULL );
    free( swapchain->cmd_pools );
    free( swapchain->fs_hack_images );
}

/* What it made when it fails is destroy_fs_hack's to undo. */
static VkResult init_fs_hack_images( struct vulkan_device *device, struct swapchain *swapchain,
                                     const VkSwapchainCreateInfoKHR *createinfo )
{
    struct vulkan_physical_device *physical_device = device->physical_device;
    struct vulkan_instance *instance = physical_device->instance;
    VkResult res;
    VkImage *real_images = NULL;
    VkDeviceSize userMemTotal = 0, offs;
    VkImageCreateInfo imageInfo = {0};
    VkSemaphoreCreateInfo semaphoreInfo = {0};
    VkMemoryRequirements userMemReq;
    VkMemoryAllocateInfo allocInfo = {0};
    VkPhysicalDeviceMemoryProperties memProperties;
    VkImageViewCreateInfo viewInfo = {0};
    uint32_t count, i = 0, user_memory_type = -1, type_bits = ~0u;

    if ((res = device->p_vkGetSwapchainImagesKHR( device->host.device, swapchain->obj.host.swapchain, &count, NULL )))
    {
        WARN( "vkGetSwapchainImagesKHR failed, res=%d\n", res );
        return res;
    }

    real_images = malloc( count * sizeof(VkImage) );
    swapchain->cmd_pools = calloc( device->queue_count, sizeof(VkCommandPool) );
    swapchain->fs_hack_images = calloc( count, sizeof(struct fs_hack_image) );
    if (!real_images || !swapchain->cmd_pools || !swapchain->fs_hack_images)
    {
        res = VK_ERROR_OUT_OF_HOST_MEMORY;
        goto done;
    }

    if ((res = device->p_vkGetSwapchainImagesKHR( device->host.device, swapchain->obj.host.swapchain, &count, real_images )))
    {
        WARN( "vkGetSwapchainImagesKHR failed, res=%d\n", res );
        goto done;
    }

    /* create user images */
    for (i = 0; i < count; ++i)
    {
        struct fs_hack_image *hack = &swapchain->fs_hack_images[i];

        hack->swapchain_image = real_images[i];
        swapchain->n_images++;

        semaphoreInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
        if ((res = device->p_vkCreateSemaphore( device->host.device, &semaphoreInfo, NULL, &hack->blit_finished )))
        {
            WARN( "vkCreateSemaphore failed, res=%d\n", res );
            goto done;
        }

        imageInfo.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
        imageInfo.imageType = VK_IMAGE_TYPE_2D;
        imageInfo.extent.width = swapchain->extents.width;
        imageInfo.extent.height = swapchain->extents.height;
        imageInfo.extent.depth = 1;
        imageInfo.mipLevels = 1;
        imageInfo.arrayLayers = createinfo->imageArrayLayers;
        imageInfo.format = createinfo->imageFormat;
        imageInfo.tiling = VK_IMAGE_TILING_OPTIMAL;
        imageInfo.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        imageInfo.usage = createinfo->imageUsage | VK_IMAGE_USAGE_SAMPLED_BIT;
        imageInfo.sharingMode = createinfo->imageSharingMode;
        imageInfo.samples = VK_SAMPLE_COUNT_1_BIT;
        imageInfo.queueFamilyIndexCount = createinfo->queueFamilyIndexCount;
        imageInfo.pQueueFamilyIndices = createinfo->pQueueFamilyIndices;

        if (createinfo->flags & VK_SWAPCHAIN_CREATE_MUTABLE_FORMAT_BIT_KHR)
            imageInfo.flags |= VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT | VK_IMAGE_CREATE_EXTENDED_USAGE_BIT;
        else if (createinfo->imageFormat != VK_FORMAT_B8G8R8A8_SRGB || swapchain->fsr)
            imageInfo.flags |= VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;

        if ((res = device->p_vkCreateImage( device->host.device, &imageInfo, NULL, &hack->user_image )))
        {
            ERR( "vkCreateImage failed: %d\n", res );
            goto done;
        }

        device->p_vkGetImageMemoryRequirements( device->host.device, hack->user_image, &userMemReq );

        offs = userMemTotal % userMemReq.alignment;
        if (offs) userMemTotal += userMemReq.alignment - offs;

        userMemTotal += userMemReq.size;
        type_bits &= userMemReq.memoryTypeBits;

        /* What EASU writes and RCAS reads, the size of the screen buffer: one
         * per image, so frames in flight do not share it. */
        if (swapchain->fsr)
        {
            VkImageCreateInfo midInfo = {0};

            midInfo.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
            midInfo.imageType = VK_IMAGE_TYPE_2D;
            midInfo.format = VK_FORMAT_R8G8B8A8_UNORM;
            midInfo.extent.width = swapchain->host_extents.width;
            midInfo.extent.height = swapchain->host_extents.height;
            midInfo.extent.depth = 1;
            midInfo.mipLevels = 1;
            midInfo.arrayLayers = 1;
            midInfo.samples = VK_SAMPLE_COUNT_1_BIT;
            midInfo.tiling = VK_IMAGE_TILING_OPTIMAL;
            midInfo.usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
            midInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
            midInfo.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            if ((res = device->p_vkCreateImage( device->host.device, &midInfo, NULL, &hack->mid_image )))
            {
                ERR( "vkCreateImage(mid) failed: %d\n", res );
                goto done;
            }
            device->p_vkGetImageMemoryRequirements( device->host.device, hack->mid_image, &userMemReq );
            offs = userMemTotal % userMemReq.alignment;
            if (offs) userMemTotal += userMemReq.alignment - offs;
            userMemTotal += userMemReq.size;
            type_bits &= userMemReq.memoryTypeBits;
        }
    }

    /* allocate backing memory */
    instance->p_vkGetPhysicalDeviceMemoryProperties( physical_device->host.physical_device, &memProperties );

    for (i = 0; i < memProperties.memoryTypeCount; i++)
    {
        UINT flag = memProperties.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
        if (flag == VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)
        {
            if (type_bits & (1 << i))
            {
                user_memory_type = i;
                break;
            }
        }
    }

    if (user_memory_type == -1)
    {
        ERR( "unable to find suitable memory type\n" );
        res = VK_ERROR_OUT_OF_HOST_MEMORY;
        goto done;
    }

    allocInfo.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    allocInfo.allocationSize = userMemTotal;
    allocInfo.memoryTypeIndex = user_memory_type;

    if ((res = device->p_vkAllocateMemory( device->host.device, &allocInfo, NULL, &swapchain->user_image_memory )))
    {
        ERR( "vkAllocateMemory: %d\n", res );
        goto done;
    }

    /* bind backing memory and create imageviews */
    userMemTotal = 0;
    for (i = 0; i < count; ++i)
    {
        device->p_vkGetImageMemoryRequirements( device->host.device, swapchain->fs_hack_images[i].user_image, &userMemReq );

        offs = userMemTotal % userMemReq.alignment;
        if (offs) userMemTotal += userMemReq.alignment - offs;

        if ((res = device->p_vkBindImageMemory( device->host.device, swapchain->fs_hack_images[i].user_image,
                                                swapchain->user_image_memory, userMemTotal )))
        {
            ERR( "vkBindImageMemory: %d\n", res );
            goto done;
        }

        userMemTotal += userMemReq.size;

        viewInfo.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        viewInfo.image = swapchain->fs_hack_images[i].user_image;
        viewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
        viewInfo.format = createinfo->imageFormat == VK_FORMAT_R8G8B8A8_UNORM ||
                          createinfo->imageFormat == VK_FORMAT_R8G8B8A8_SRGB
                              ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_B8G8R8A8_SRGB;
        viewInfo.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        viewInfo.subresourceRange.baseMipLevel = 0;
        viewInfo.subresourceRange.levelCount = 1;
        viewInfo.subresourceRange.baseArrayLayer = 0;
        viewInfo.subresourceRange.layerCount = 1;

        if ((res = device->p_vkCreateImageView( device->host.device, &viewInfo, NULL,
                                                &swapchain->fs_hack_images[i].user_view )))
        {
            ERR( "vkCreateImageView(user): %d\n", res );
            goto done;
        }
        if (!swapchain->fsr) continue;

        /* The same bytes without the sRGB decode: FSR filters perceptual values. */
        viewInfo.format = createinfo->imageFormat == VK_FORMAT_R8G8B8A8_UNORM ||
                          createinfo->imageFormat == VK_FORMAT_R8G8B8A8_SRGB
                              ? VK_FORMAT_R8G8B8A8_UNORM : VK_FORMAT_B8G8R8A8_UNORM;
        if ((res = device->p_vkCreateImageView( device->host.device, &viewInfo, NULL,
                                                &swapchain->fs_hack_images[i].gamma_view )))
        {
            ERR( "vkCreateImageView(gamma): %d\n", res );
            goto done;
        }

        device->p_vkGetImageMemoryRequirements( device->host.device, swapchain->fs_hack_images[i].mid_image, &userMemReq );
        offs = userMemTotal % userMemReq.alignment;
        if (offs) userMemTotal += userMemReq.alignment - offs;
        if ((res = device->p_vkBindImageMemory( device->host.device, swapchain->fs_hack_images[i].mid_image,
                                                swapchain->user_image_memory, userMemTotal )))
        {
            ERR( "vkBindImageMemory(mid): %d\n", res );
            goto done;
        }
        userMemTotal += userMemReq.size;

        viewInfo.image = swapchain->fs_hack_images[i].mid_image;
        viewInfo.format = VK_FORMAT_R8G8B8A8_UNORM;
        if ((res = device->p_vkCreateImageView( device->host.device, &viewInfo, NULL,
                                                &swapchain->fs_hack_images[i].mid_view )))
        {
            ERR( "vkCreateImageView(mid): %d\n", res );
            goto done;
        }
    }

done:
    free( real_images );
    return res;
}

static BOOL surface_get_fshack_dpi( struct surface *surface )
{
    UINT dpi = NtUserGetDpiForWindow( surface->hwnd ), raw = NtUserGetWinMonitorDpi( surface->hwnd, MDT_RAW_DPI );
    return fshack_enabled && dpi != raw ? raw : 0;
}

#ifdef __SWITCH__
/* The Switch screen shows buffers of its own size (1280x720 handheld), the only
 * size tico-dolphin gives it. A swapchain of another size, such as 800x600 for a
 * game in full screen, gets host images of the screen's size instead, and the
 * program's images are scaled into them by the fullscreen hack's compute blit.
 * Its host swapchain does not depend on DPI, so it never needs recreating. */
static BOOL nx_scaled_host_extent( const VkSurfaceCapabilitiesKHR *capabilities, const VkExtent2D *extent,
                                   VkExtent2D *host_extent )
{
    const VkExtent2D *screen = &capabilities->currentExtent;

    if (screen->width == 0xffffffff || !screen->width || !screen->height) return FALSE;
    if (screen->width == extent->width && screen->height == extent->height) return FALSE;
    *host_extent = *screen;
    return TRUE;
}
#endif

static BOOL swapchain_fshack_changed( struct swapchain *swapchain, struct surface *surface )
{
#ifdef __SWITCH__
    return FALSE;
#else
    return swapchain->fshack_dpi != surface_get_fshack_dpi( surface );
#endif
}

#if defined(__SWITCH__) && defined(WINE_NX_MESA_SWITCH)
extern void wine_nx_vk_swapchain_made(void) __attribute__((weak));
extern void wine_nx_vk_swapchain_gone(void) __attribute__((weak));

static LONG nx_screen_swapchains;       /* the program's with the screen, one at most but for a moment */

static void nx_swapchain_made(void)
{
    InterlockedIncrement( &nx_screen_swapchains );
    if (wine_nx_vk_swapchain_made) wine_nx_vk_swapchain_made();
}

static void nx_swapchain_gone(void)
{
    if (wine_nx_vk_swapchain_gone) wine_nx_vk_swapchain_gone();
    if (!InterlockedDecrement( &nx_screen_swapchains )) nx_vulkan_shows( NX_VULKAN_NONE, 0, 0 );
}

/* The pointer goes where the picture is. */
static void nx_swapchain_shows( const struct nx_picture *picture )
{
    nx_vulkan_shows( picture->whole_steps ? NX_VULKAN_WHOLE_STEPS : NX_VULKAN_BY_SETTING, picture->width, picture->height );
}

static BOOL nx_swapchain_displaced( const struct swapchain *swapchain )
{
    return swapchain->nx_displaced;
}
#else
static void nx_swapchain_gone(void)
{
}

static BOOL nx_swapchain_displaced( const struct swapchain *swapchain )
{
    return FALSE;
}
#endif

#ifdef WINE_NX_MESA_SWITCH
extern int wine_nx_low_latency_refresh( double *vsync, double *period ) __attribute__((weak));
extern int wine_nx_fps_counter __attribute__((weak));       /* the DXVK HUD setting (runtime.c) */

static VkSemaphore nx_framegen_overlay( void *context, VkQueue host_queue, uint32_t image, VkSemaphore wait );

static int nx_framegen_clock( void *context, double *vsync, double *period )
{
    return wine_nx_low_latency_refresh && wine_nx_low_latency_refresh( vsync, period ) > 0;
}

/* Frame generation, if a swapchain's frames can go through it. */
static struct nx_framegen_device *nx_framegen_for( struct vulkan_device *device, const VkSwapchainCreateInfoKHR *create_info,
                                                   const VkSurfaceCapabilitiesKHR *capabilities )
{
    const VkSwapchainCreateFlagsKHR allowed = VK_SWAPCHAIN_CREATE_MUTABLE_FORMAT_BIT_KHR |
                                              VK_SWAPCHAIN_CREATE_DEFERRED_MEMORY_ALLOCATION_BIT_KHR;
    struct nx_framegen_device *framegen = nx_framegen_find( device->host.device );
    const VkExtent2D *screen = &capabilities->currentExtent;
    const char *why = NULL;

    if (!framegen || framegen->refused) return NULL;
    if (screen->width == 0xffffffff || !screen->width || !screen->height ||
        !(capabilities->supportedUsageFlags & VK_IMAGE_USAGE_STORAGE_BIT))
        why = "the screen's images cannot be written";
    else if (create_info->imageFormat != VK_FORMAT_B8G8R8A8_UNORM && create_info->imageFormat != VK_FORMAT_B8G8R8A8_SRGB &&
             create_info->imageFormat != VK_FORMAT_R8G8B8A8_UNORM && create_info->imageFormat != VK_FORMAT_R8G8B8A8_SRGB)
        why = "its format";
    else if (create_info->imageExtent.width < 320 || create_info->imageExtent.height < 200)
        why = "its size";
    else if (create_info->imageArrayLayers != 1 || create_info->imageSharingMode != VK_SHARING_MODE_EXCLUSIVE ||
             (create_info->flags & ~allowed))
        why = "its layers, sharing or flags";
    /* The program would wait for frames that the host's swapchain never gets. */
    else if (device->extensions.has_VK_KHR_present_wait || device->extensions.has_VK_KHR_present_wait2)
        why = "the program waits for its presents";
    if (!why) return framegen;
    nx_vk_trace( "[FRAMEGEN] not for a swapchain of %ux%u, format %d, flags %#x: %s", create_info->imageExtent.width,
                 create_info->imageExtent.height, create_info->imageFormat, create_info->flags, why );
    return NULL;
}

/* The screen's side of a swapchain with frame generation, from the program's:
 * what it is asked for, and how its images are to be presented. The program
 * draws in images of frame generation's, of its own size and format, and the
 * screen's are written by it alone. With the screen's refreshes to go by it
 * hands each over just before its own, and one that is late must not hold back
 * those after it. */
static VkPresentModeKHR nx_framegen_screen( const VkSurfaceCapabilitiesKHR *capabilities, VkSwapchainCreateInfoKHR *info )
{
    double vsync, period;

    info->imageExtent = capabilities->currentExtent;
    info->imageFormat = VK_FORMAT_B8G8R8A8_UNORM;
    info->imageUsage = VK_IMAGE_USAGE_STORAGE_BIT;
    info->flags &= ~VK_SWAPCHAIN_CREATE_MUTABLE_FORMAT_BIT_KHR;
    return wine_nx_low_latency_refresh && wine_nx_low_latency_refresh( &vsync, &period ) >= 0
           ? VK_PRESENT_MODE_IMMEDIATE_KHR : VK_PRESENT_MODE_FIFO_KHR;
}

/* The program's side of a swapchain whose host's is made for frame generation;
 * pictures are the ones it draws in already, if they are not to be made. */
static VkResult nx_framegen_start( struct nx_framegen_device *framegen, struct swapchain *swapchain,
                                   const VkSwapchainCreateInfoKHR *create_info, BOOL vsync, const VkImage *pictures,
                                   uint32_t picture_count )
{
    const BOOL fsr = swapchain->fsr;
    struct wine_nx_framegen_info info = {0};
    struct fs_hack_scaler scaler;
    VkResult res;

    C_ASSERT( sizeof(scaler.constants) <= 96 );     /* the scanlines are from there on */
    nx_look_strength( swapchain );
    get_fs_hack_scaler( swapchain, &swapchain->nx_extent, &scaler );
    if (fsr)
    {
        info.scale_live = &swapchain->nx_strength;
        info.scale_live_at = offsetof( struct fsr_constants, strength );
    }
    memcpy( info.scale_push, &scaler.constants, scaler.size );
    info.scale_push_size = scaler.size;
    memcpy( info.scale_groups, scaler.groups, sizeof(info.scale_groups) );
    /* As init_blit_images and create_descriptor_set have it for the blit: it
     * reads light from a view in sRGB, the FSR passes what is stored. */
    info.scale_code[0] = fsr ? easu_comp_spv : blit_lines_comp_spv;
    info.scale_size[0] = fsr ? sizeof(easu_comp_spv) : sizeof(blit_lines_comp_spv);
    info.scale_code[1] = fsr ? rcas_lines_comp_spv : NULL;
    info.scale_size[1] = fsr ? sizeof(rcas_lines_comp_spv) : 0;
    info.scale_lines = 96;
    info.scale_linear = !fsr;
    info.scale_nearest = swapchain->nx_picture.whole_steps;
    info.scale_border[0] = !fsr && swapchain->nx_picture.bars[0];
    info.scale_border[1] = !fsr && swapchain->nx_picture.bars[1];
    info.swapchain = swapchain->obj.host.swapchain;
    info.screen = swapchain->nx_extent;
    info.extent = swapchain->extents;
    info.format = create_info->imageFormat;
    info.usage = create_info->imageUsage;
    if (create_info->flags & VK_SWAPCHAIN_CREATE_MUTABLE_FORMAT_BIT_KHR)
        info.flags = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT | VK_IMAGE_CREATE_EXTENDED_USAGE_BIT;
    info.images = create_info->minImageCount;
    info.pictures = pictures;
    info.picture_count = picture_count;
    info.vsync = vsync;
    info.clock = nx_framegen_clock;
    info.overlay = nx_framegen_overlay;
    info.context = swapchain;
    /* DXVK's HUD knows the program's frame rate alone. */
    info.counter = swapchain->nx_osk_usable && &wine_nx_fps_counter && wine_nx_fps_counter;
    swapchain->nx_framegen_device = framegen;
    if ((res = wine_nx_framegen_create( framegen->framegen, &info, &swapchain->nx_framegen )))
    {
        swapchain->nx_framegen_device = NULL;
        return res;
    }
    pthread_mutex_lock( &nx_framegen_lock );
    list_add_tail( &nx_framegen_swapchains, &swapchain->nx_framegen_entry );
    pthread_mutex_unlock( &nx_framegen_lock );
    return VK_SUCCESS;
}

/* The images the program draws in then, as vkGetSwapchainImagesKHR answers. */
static VkResult nx_framegen_images( struct swapchain *swapchain, uint32_t *count, VkImage *images )
{
    VkImage own[WINE_NX_FRAMEGEN_IMAGES];
    const uint32_t own_count = wine_nx_framegen_images( swapchain->nx_framegen, own );

    if (!images) *count = own_count;
    else
    {
        if (*count > own_count) *count = own_count;
        memcpy( images, own, *count * sizeof(*images) );
    }
    return *count == own_count ? VK_SUCCESS : VK_INCOMPLETE;
}

static BOOL nx_surface_has_mode( struct vulkan_physical_device *physical_device, VkSurfaceKHR host_surface, VkPresentModeKHR mode )
{
    struct vulkan_instance *instance = physical_device->instance;
    VkPresentModeKHR *modes;
    uint32_t count = 0;
    BOOL found = FALSE;

    if (instance->p_vkGetPhysicalDeviceSurfacePresentModesKHR( physical_device->host.physical_device, host_surface,
                                                               &count, NULL ) ||
        !count || !(modes = malloc( count * sizeof(*modes) )))
        return FALSE;
    if (!instance->p_vkGetPhysicalDeviceSurfacePresentModesKHR( physical_device->host.physical_device, host_surface,
                                                                &count, modes ))
        for (uint32_t i = 0; i < count; ++i) found |= modes[i] == mode;
    free( modes );
    return found;
}
#endif

#ifdef __SWITCH__
/* The floating keyboard is copied into the images the screen shows, and the
 * menu and the cursor drawn: what those are to be made for. info is the host's
 * swapchain, scaled one whose picture has another size. */
static void nx_overlay_usage( struct swapchain *swapchain, const VkSurfaceCapabilitiesKHR *capabilities, BOOL scaled,
                              VkSwapchainCreateInfoKHR *info )
{
    swapchain->nx_format = info->imageFormat;
    swapchain->nx_extent = info->imageExtent;
    if (!(capabilities->supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT) ||
        (info->imageFormat != VK_FORMAT_B8G8R8A8_UNORM && info->imageFormat != VK_FORMAT_B8G8R8A8_SRGB &&
         info->imageFormat != VK_FORMAT_R8G8B8A8_UNORM && info->imageFormat != VK_FORMAT_R8G8B8A8_SRGB))
        return;
    info->imageUsage |= VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    swapchain->nx_osk_usable = TRUE;
    if (capabilities->supportedUsageFlags & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT)
    {
        info->imageUsage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
        swapchain->nx_menu_drawable = TRUE;
    }
    /* The magnifier reads the image it enlarges; a scaled swapchain already has its own picture size. */
    if (!scaled && (capabilities->supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_SRC_BIT))
    {
        info->imageUsage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        swapchain->nx_loupe_usable = TRUE;
    }
    swapchain->nx_readable = (info->imageUsage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) != 0;
}

/* What was made to draw them, and the magnifier. */
static void nx_overlay_gone( struct vulkan_device *device, struct swapchain *swapchain )
{
    if (swapchain->nx_loupe_usable) wine_nx_loupe_drawable_add( -1 );
    swapchain->nx_loupe_usable = FALSE;
    if (!swapchain->nx_osk && !swapchain->nx_scan && !swapchain->nx_loupe) return;
    nx_overlay_wait_idle( device, swapchain );
    if (swapchain->nx_osk) nx_osk_free( device, swapchain->nx_osk );
    if (swapchain->nx_scan) nx_scan_free( device, swapchain->nx_scan );
    if (swapchain->nx_loupe) nx_loupe_free( device, swapchain->nx_loupe );
    swapchain->nx_osk = NULL;
    swapchain->nx_scan = NULL;
    swapchain->nx_loupe = NULL;
}
#endif

static VkResult win32u_vkCreateSwapchainKHR( VkDevice client_device, const VkSwapchainCreateInfoKHR *create_info,
                                             const VkAllocationCallbacks *allocator, VkSwapchainKHR *ret )
{
    VkSwapchainPresentScalingCreateInfoEXT scaling = {.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_SCALING_CREATE_INFO_EXT};
    struct swapchain *swapchain, *old_swapchain = swapchain_from_handle( create_info->oldSwapchain );
    struct surface *surface = surface_from_handle( create_info->surface );
    struct vulkan_device *device = vulkan_device_from_handle( client_device );
    struct vulkan_physical_device *physical_device = device->physical_device;
    struct vulkan_instance *instance = physical_device->instance;
    VkSwapchainCreateInfoKHR create_info_host = *create_info;
    VkSurfaceCapabilitiesKHR capabilities;
    VkSwapchainKHR host_swapchain;
#ifdef __SWITCH__
    VkSwapchainCreateInfoKHR drawn = *create_info;  /* what the program's images are made for, if not the screen's */
    VkImageUsageFlags aa;
#endif
#ifdef WINE_NX_LSFG
    BOOL lsfg = FALSE;
#endif
#ifdef WINE_NX_MESA_SWITCH
    VkSwapchainPresentModesCreateInfoKHR *present_modes;
    VkPresentModeKHR present_mode = nx_present_mode;
    struct nx_framegen_device *framegen;
#endif
#ifdef __SWITCH__
    BOOL scaled = FALSE;
#endif
    RECT client_rect;
    VkResult res;

    if (!NtUserIsWindow( surface->hwnd ))
    {
        ERR( "surface %p, hwnd %p is invalid!\n", surface, surface->hwnd );
        return VK_ERROR_INITIALIZATION_FAILED;
    }

    if (surface) create_info_host.surface = surface->obj.host.surface;
    if (old_swapchain) create_info_host.oldSwapchain = old_swapchain->obj.host.swapchain;
    if (old_swapchain && nx_swapchain_displaced( old_swapchain )) create_info_host.oldSwapchain = VK_NULL_HANDLE;

    /* Windows allows client rect to be empty, but host Vulkan often doesn't, adjust extents back to the host capabilities */
    res = instance->p_vkGetPhysicalDeviceSurfaceCapabilitiesKHR( physical_device->host.physical_device, surface->obj.host.surface, &capabilities );
    if (res) return res;

    create_info_host.imageExtent.width = max( create_info_host.imageExtent.width, capabilities.minImageExtent.width );
    create_info_host.imageExtent.height = max( create_info_host.imageExtent.height, capabilities.minImageExtent.height );

    /* If the swapchain image size is not equal to the presentation size (e.g. because of DPI virtualization or
     * display mode change emulation), MoltenVK's vkQueuePresentKHR returns VK_SUBOPTIMAL_KHR.
     * Create the swapchain with VkSwapchainPresentScalingCreateInfoEXT to avoid this.
     */
    if (get_surface_rect( surface->hwnd, &client_rect, NtUserGetWinMonitorDpi( surface->hwnd, MDT_RAW_DPI ) ) &&
        !extents_equals( &create_info_host.imageExtent, &client_rect ) &&
        instance->extensions.has_VK_EXT_surface_maintenance1 &&
        physical_device->extensions.has_VK_KHR_swapchain_maintenance1)
    {
        scaling.scalingBehavior = VK_PRESENT_SCALING_STRETCH_BIT_EXT;
        create_info_host.pNext = &scaling;
    }

    if (!(swapchain = calloc( 1, sizeof(*swapchain) ))) return VK_ERROR_OUT_OF_HOST_MEMORY;

#ifdef WINE_NX_MESA_SWITCH
    /* The old one's thread goes before the screen does. */
    if (old_swapchain) wine_nx_framegen_halt( old_swapchain->nx_framegen );
    if ((framegen = nx_framegen_for( device, create_info, &capabilities )))
    {
        scaled = nx_scaled_host_extent( &capabilities, &create_info->imageExtent, &swapchain->host_extents );
        present_mode = nx_framegen_screen( &capabilities, &create_info_host );
    }
    else
#endif
#ifdef __SWITCH__
    if ((scaled = nx_scaled_host_extent( &capabilities, &create_info_host.imageExtent, &swapchain->host_extents )))
    {
        swapchain->fshack_dpi = 1;
        create_info_host.imageExtent = swapchain->host_extents;
        create_info_host.imageFormat = VK_FORMAT_B8G8R8A8_UNORM;
        /* Transfer source for the [NXVK] read-back of the scaled frame. */
        create_info_host.imageUsage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        nx_vk_trace( "[NXVK] swapchain %ux%u format %d scaled into %ux%u screen buffers (%s)",
                     create_info->imageExtent.width, create_info->imageExtent.height, create_info->imageFormat,
                     swapchain->host_extents.width, swapchain->host_extents.height,
                     create_info->presentMode == VK_PRESENT_MODE_IMMEDIATE_KHR ? "immediate" : "fifo" );
    }
    else
#endif
    if ((swapchain->fshack_dpi = surface_get_fshack_dpi( surface )))
    {
        VkSurfaceCapabilitiesKHR caps = {0};

        if ((res = instance->p_vkGetPhysicalDeviceSurfaceCapabilitiesKHR( physical_device->host.physical_device,
                                                                          create_info_host.surface, &caps )))
        {
            TRACE( "vkGetPhysicalDeviceSurfaceCapabilities failed, res=%d\n", res );
            free( swapchain );
            return res;
        }

        if (!(caps.supportedUsageFlags & VK_IMAGE_USAGE_STORAGE_BIT))
            FIXME( "Swapchain does not support required VK_IMAGE_USAGE_STORAGE_BIT\n" );

        swapchain->host_extents = capabilities.minImageExtent;
        create_info_host.imageExtent = capabilities.minImageExtent;
        create_info_host.imageFormat = VK_FORMAT_B8G8R8A8_UNORM;
        create_info_host.imageUsage = VK_IMAGE_USAGE_STORAGE_BIT;

        if (create_info->imageFormat != VK_FORMAT_B8G8R8A8_UNORM && create_info->imageFormat != VK_FORMAT_B8G8R8A8_SRGB)
            FIXME( "swapchain image format is not BGRA8 UNORM/SRGB. Things may go badly. %d\n",
                   create_info_host.imageFormat );
    }

#ifdef WINE_NX_MESA_SWITCH
    create_info_host.presentMode = VK_PRESENT_MODE_FIFO_KHR;
    if (present_mode != VK_PRESENT_MODE_FIFO_KHR &&
        nx_surface_has_mode( physical_device, create_info_host.surface, present_mode ))
        create_info_host.presentMode = present_mode;
#endif
#ifdef __SWITCH__
#ifdef WINE_NX_MESA_SWITCH
    if (framegen) aa = nx_aa_usage( create_info, ~0u );
    else
#endif
    aa = nx_aa_usage( create_info, swapchain->fshack_dpi ? ~0u : capabilities.supportedUsageFlags );
    swapchain->nx_aa_usable = aa != 0;
#ifdef WINE_NX_MESA_SWITCH
    {
        const VkImageUsageFlags can = framegen || swapchain->fshack_dpi ? ~0u : capabilities.supportedUsageFlags;
        const VkImageUsageFlags ao = nx_ao_usage( create_info, can ), bloom = nx_bloom_usage( create_info, can );

        /* Bloom can be turned on at any time. */
        swapchain->nx_ao_usable = ao != 0;
        swapchain->nx_bloom_usable = bloom != 0;
        aa |= ao | bloom;
    }
#endif
    drawn.imageUsage |= aa;
    swapchain->nx_aa_format = create_info->imageFormat;
    swapchain->nx_aa_extent = create_info->imageExtent;
    nx_overlay_usage( swapchain, &capabilities, swapchain->fshack_dpi || scaled, &create_info_host );
    if (!swapchain->fshack_dpi
#ifdef WINE_NX_MESA_SWITCH
        && !framegen
#endif
        )
    {
        create_info_host.imageUsage |= aa;
        swapchain->nx_aa_extent = create_info_host.imageExtent;
    }
#endif
#ifdef WINE_NX_LSFG
#ifdef WINE_NX_MESA_SWITCH
    if (!framegen)
#endif
    lsfg = wine_nx_lsfg_prepare_swapchain( instance->host.instance, physical_device->host.physical_device,
                                          &create_info_host );
#endif
#ifdef WINE_NX_MESA_SWITCH
    swapchain->nx_present_mode = create_info_host.presentMode;
    present_modes = (void *)find_next_struct( (const void *)&create_info_host, VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_MODES_CREATE_INFO_KHR );
    if (present_modes)
    {
        present_modes->presentModeCount = 1;
        present_modes->pPresentModes = &create_info_host.presentMode;
    }
#endif
#if defined(__SWITCH__) && defined(WINE_NX_MESA_SWITCH)
    {
        extern void wine_nx_vk_take_window(void) __attribute__((weak));
        nx_swapchain_made();
        if (wine_nx_vk_take_window) wine_nx_vk_take_window();
    }
#endif
    if ((res = device->p_vkCreateSwapchainKHR( device->host.device, &create_info_host, NULL, &host_swapchain )))
    {
        nx_swapchain_gone();
        free( swapchain );
        return res;
    }

    vulkan_object_init( &swapchain->obj.obj, host_swapchain );
    swapchain->surface = surface;
    swapchain->extents = create_info->imageExtent;
    instance->p_insert_object( instance, &swapchain->obj.obj );
#ifdef __SWITCH__
    nx_place_picture( swapchain );
#endif

    if (swapchain->fshack_dpi)
    {
#ifndef __SWITCH__
        /* EASU is made for enlarging; a game drawing more than the screen
         * holds is scaled down by the blit as before. */
        swapchain->fsr = nx_upscaling_mode == 1 && swapchain->host_extents.width >= swapchain->extents.width &&
                         swapchain->host_extents.height >= swapchain->extents.height;
#endif
#ifdef __SWITCH__
        if ((res = init_fs_hack_images( device, swapchain, &drawn )))
#else
        if ((res = init_fs_hack_images( device, swapchain, create_info )))
#endif
            ERR( "creating fs hack images failed: %d\n", res );
        else if ((res = init_blit_images( device, swapchain )))
            ERR( "creating blit images failed: %d\n", res );
        if (res)
        {
            destroy_fs_hack( device, swapchain );
            device->p_vkDestroySwapchainKHR( device->host.device, swapchain->obj.host.swapchain, NULL );
            nx_swapchain_gone();
            instance->p_remove_object( instance, &swapchain->obj.obj );
            free( swapchain );
            return res;
        }

        WARN( "Enabled fullscreen hack on swapchain %p, scalind from %s -> %s\n", swapchain,
              debugstr_vkextent2d(&swapchain->extents), debugstr_vkextent2d(&swapchain->host_extents) );
    }

#ifdef WINE_NX_MESA_SWITCH
    if (framegen && (res = nx_framegen_start( framegen, swapchain, &drawn, nx_present_mode == VK_PRESENT_MODE_FIFO_KHR,
                                              NULL, 0 )))
    {
        /* The same without it. The program's old swapchain gave the screen to
         * the one made here, and is not to be named again. */
        const BOOL for_good = res == VK_ERROR_FEATURE_NOT_PRESENT;
        VkSwapchainCreateInfoKHR plain = *create_info;

        device->p_vkDestroySwapchainKHR( device->host.device, host_swapchain, NULL );
        nx_swapchain_gone();
        instance->p_remove_object( instance, &swapchain->obj.obj );
        free( swapchain );
        plain.oldSwapchain = VK_NULL_HANDLE;
        framegen->refused = TRUE;
        res = win32u_vkCreateSwapchainKHR( client_device, &plain, allocator, ret );
        framegen->refused = for_good;
        return res;
    }
#endif
#ifdef WINE_NX_LSFG
    if (lsfg)
        swapchain->lsfg = wine_nx_lsfg_create( instance->host.instance, physical_device->host.physical_device,
                                             device->host.device, host_swapchain, &create_info_host );
#endif
#ifdef __SWITCH__
    /* Counted once nothing can fail any more; win32u_vkDestroySwapchainKHR takes it back. */
    if (swapchain->nx_loupe_usable) wine_nx_loupe_drawable_add( 1 );
#ifdef WINE_NX_MESA_SWITCH
    nx_swapchain_shows( &swapchain->nx_picture );
#endif
#endif
    *ret = swapchain->obj.client.swapchain;
    return VK_SUCCESS;
}

void win32u_vkDestroySwapchainKHR( VkDevice client_device, VkSwapchainKHR client_swapchain,
                                   const VkAllocationCallbacks *allocator )
{
    struct vulkan_device *device = vulkan_device_from_handle( client_device );
    struct vulkan_instance *instance = device->physical_device->instance;
    struct swapchain *swapchain = swapchain_from_handle( client_swapchain );

    if (allocator) FIXME( "Support for allocation callbacks not implemented yet\n" );
    if (!swapchain) return;

#ifdef WINE_NX_MESA_SWITCH
    nx_ao_free( device, swapchain->nx_ao );
    nx_bloom_free( device, swapchain->nx_bloom );
    nx_look_free( device, swapchain->nx_look );
#endif
#ifdef __SWITCH__
    nx_aa_free( device, swapchain->nx_aa );
#endif
#ifdef WINE_NX_LSFG
    wine_nx_lsfg_destroy( swapchain->lsfg );
#endif
#ifdef WINE_NX_MESA_SWITCH
    nx_framegen_swapchain_gone( swapchain );
#endif
    if (swapchain->fshack_dpi) destroy_fs_hack( device, swapchain );

#ifdef __SWITCH__
    nx_overlay_gone( device, swapchain );
#endif
    device->p_vkDestroySwapchainKHR( device->host.device, swapchain->obj.host.swapchain, NULL );
    if (!nx_swapchain_displaced( swapchain )) nx_swapchain_gone();
    instance->p_remove_object( instance, &swapchain->obj.obj );

    free( swapchain );
}

static VkResult win32u_vkAcquireNextImage2KHR( VkDevice client_device, const VkAcquireNextImageInfoKHR *acquire_info,
                                               uint32_t *image_index )
{
    struct vulkan_semaphore *semaphore = acquire_info->semaphore ? vulkan_semaphore_from_handle( acquire_info->semaphore ) : NULL;
    struct vulkan_fence *fence = acquire_info->fence ? vulkan_fence_from_handle( acquire_info->fence ) : NULL;
    struct swapchain *swapchain = swapchain_from_handle( acquire_info->swapchain );
    struct vulkan_device *device = vulkan_device_from_handle( client_device );
    VkAcquireNextImageInfoKHR acquire_info_host = *acquire_info;
    struct surface *surface = swapchain->surface;
    RECT client_rect;
    VkResult res;

    acquire_info_host.swapchain = swapchain->obj.host.swapchain;
    acquire_info_host.semaphore = semaphore ? semaphore->host.semaphore : 0;
    acquire_info_host.fence = fence ? fence->host.fence : 0;
#ifdef WINE_NX_LSFG
    if (swapchain->lsfg)
    {
        pthread_mutex_lock( &present_lock );
        ++swapchain->lsfg_acquires;
        pthread_mutex_unlock( &present_lock );
    }
#endif
#ifdef WINE_NX_MESA_SWITCH
    if (swapchain->nx_framegen)
        res = wine_nx_framegen_acquire( swapchain->nx_framegen, acquire_info->timeout, acquire_info_host.semaphore,
                                        acquire_info_host.fence, image_index );
    else
#endif
    res = device->p_vkAcquireNextImage2KHR( device->host.device, &acquire_info_host, image_index );
#ifdef WINE_NX_LSFG
    if (swapchain->lsfg)
    {
        pthread_mutex_lock( &present_lock );
        --swapchain->lsfg_acquires;
        pthread_mutex_unlock( &present_lock );
    }
#endif

    if (!res && swapchain_fshack_changed( swapchain, surface ))
    {
        WARN( "window %p swapchain %p needs fullscreen hack VK_SUBOPTIMAL_KHR\n", surface->hwnd, swapchain );
        return VK_SUBOPTIMAL_KHR;
    }

    if (!res && get_surface_rect( surface->hwnd, &client_rect, NtUserGetDpiForWindow( surface->hwnd ) ) &&
        !extents_equals( &swapchain->extents, &client_rect ))
    {
        WARN( "Swapchain size %dx%d does not match client rect %s, returning VK_SUBOPTIMAL_KHR\n",
              swapchain->extents.width, swapchain->extents.height, wine_dbgstr_rect( &client_rect ) );
        return VK_SUBOPTIMAL_KHR;
    }

    return res;
}

static VkResult win32u_vkAcquireNextImageKHR( VkDevice client_device, VkSwapchainKHR client_swapchain, uint64_t timeout,
                                              VkSemaphore client_semaphore, VkFence client_fence, uint32_t *image_index )
{
    struct vulkan_semaphore *semaphore = client_semaphore ? vulkan_semaphore_from_handle( client_semaphore ) : NULL;
    struct vulkan_fence *fence = client_fence ? vulkan_fence_from_handle( client_fence ) : NULL;
    struct swapchain *swapchain = swapchain_from_handle( client_swapchain );
    struct vulkan_device *device = vulkan_device_from_handle( client_device );
    struct surface *surface = swapchain->surface;
    RECT client_rect;
    VkResult res;

#ifdef WINE_NX_LSFG
    if (swapchain->lsfg)
    {
        pthread_mutex_lock( &present_lock );
        ++swapchain->lsfg_acquires;
        pthread_mutex_unlock( &present_lock );
    }
#endif
#ifdef WINE_NX_MESA_SWITCH
    if (swapchain->nx_framegen)
        res = wine_nx_framegen_acquire( swapchain->nx_framegen, timeout, semaphore ? semaphore->host.semaphore : 0,
                                        fence ? fence->host.fence : 0, image_index );
    else
#endif
    res = device->p_vkAcquireNextImageKHR( device->host.device, swapchain->obj.host.swapchain, timeout,
                                              semaphore ? semaphore->host.semaphore : 0, fence ? fence->host.fence : 0,
                                              image_index );
#ifdef WINE_NX_LSFG
    if (swapchain->lsfg)
    {
        pthread_mutex_lock( &present_lock );
        --swapchain->lsfg_acquires;
        pthread_mutex_unlock( &present_lock );
    }
#endif

    if (!res && swapchain_fshack_changed( swapchain, surface ))
    {
        WARN( "window %p swapchain %p needs fullscreen hack VK_SUBOPTIMAL_KHR\n", surface->hwnd, swapchain );
        return VK_SUBOPTIMAL_KHR;
    }

    if (!res && get_surface_rect( surface->hwnd, &client_rect, NtUserGetDpiForWindow( surface->hwnd ) ) &&
        !extents_equals( &swapchain->extents, &client_rect ))
    {
        WARN( "Swapchain size %dx%d does not match client rect %s, returning VK_SUBOPTIMAL_KHR\n",
              swapchain->extents.width, swapchain->extents.height, wine_dbgstr_rect( &client_rect ) );
        return VK_SUBOPTIMAL_KHR;
    }

    return res;
}

static VkResult win32u_vkGetSwapchainImagesKHR( VkDevice client_device, VkSwapchainKHR client_swapchain,
                                                uint32_t *count, VkImage *images )
{
    struct vulkan_device *device = vulkan_device_from_handle( client_device );
    struct swapchain *swapchain = swapchain_from_handle( client_swapchain );
    uint32_t i;

#ifdef WINE_NX_MESA_SWITCH
    if (swapchain->nx_framegen) return nx_framegen_images( swapchain, count, images );
#endif
    if (images && swapchain->fshack_dpi)
    {
        if (*count > swapchain->n_images) *count = swapchain->n_images;
        for (i = 0; i < *count; ++i) images[i] = swapchain->fs_hack_images[i].user_image;
        return *count == swapchain->n_images ? VK_SUCCESS : VK_INCOMPLETE;
    }

    return device->p_vkGetSwapchainImagesKHR( device->host.device, swapchain->obj.host.swapchain, count, images );
}

static VkCommandBuffer create_hack_cmd( struct vulkan_queue *queue, struct swapchain *swapchain, uint32_t queue_idx )
{
    VkCommandBufferAllocateInfo allocInfo = {0};
    VkCommandBuffer cmd;
    VkResult res;

    if (!swapchain->cmd_pools[queue_idx])
    {
        VkCommandPoolCreateInfo poolInfo = {0};

        poolInfo.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
        poolInfo.queueFamilyIndex = queue_idx;

        if ((res = queue->device->p_vkCreateCommandPool( queue->device->host.device, &poolInfo, NULL,
                                                         &swapchain->cmd_pools[queue_idx] )))
        {
            ERR( "vkCreateCommandPool failed, res=%d\n", res );
            return NULL;
        }
    }

    allocInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    allocInfo.commandPool = swapchain->cmd_pools[queue_idx];
    allocInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    allocInfo.commandBufferCount = 1;

    if ((res = queue->device->p_vkAllocateCommandBuffers( queue->device->host.device, &allocInfo, &cmd )))
    {
        ERR( "vkAllocateCommandBuffers failed, res=%d\n", res );
        return NULL;
    }

    return cmd;
}

static VkResult record_compute_cmd( struct vulkan_device *device, struct swapchain *swapchain, struct fs_hack_image *hack )
{
    VkResult res;
    VkImageMemoryBarrier barriers[3] = {{0}};
    VkCommandBufferBeginInfo beginInfo = {0};
    struct fs_hack_scaler scaler;

    TRACE( "recording compute command\n" );

    beginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    beginInfo.flags = VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT;

    device->p_vkBeginCommandBuffer( hack->cmd, &beginInfo );

    /* for the cs we run... */
    /* transition user image from PRESENT_SRC to SHADER_READ */
    barriers[0].sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    barriers[0].oldLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    barriers[0].newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    barriers[0].srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barriers[0].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barriers[0].image = hack->user_image;
    barriers[0].subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    barriers[0].subresourceRange.baseMipLevel = 0;
    barriers[0].subresourceRange.levelCount = 1;
    barriers[0].subresourceRange.baseArrayLayer = 0;
    barriers[0].subresourceRange.layerCount = 1;
    barriers[0].srcAccessMask = 0;
    barriers[0].dstAccessMask = VK_ACCESS_SHADER_READ_BIT;

    /* storage image... */
    /* transition swapchain image from whatever to GENERAL */
    barriers[1].sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    barriers[1].oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    barriers[1].newLayout = VK_IMAGE_LAYOUT_GENERAL;
    barriers[1].srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barriers[1].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barriers[1].image = hack->swapchain_image;
    barriers[1].subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    barriers[1].subresourceRange.baseMipLevel = 0;
    barriers[1].subresourceRange.levelCount = 1;
    barriers[1].subresourceRange.baseArrayLayer = 0;
    barriers[1].subresourceRange.layerCount = 1;
    barriers[1].srcAccessMask = 0;
    barriers[1].dstAccessMask = VK_ACCESS_SHADER_WRITE_BIT;

    device->p_vkCmdPipelineBarrier( hack->cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                                    0, 0, NULL, 0, NULL, 2, barriers );

    if (swapchain->fsr)
    {
        /* the intermediate image: its old contents are not needed */
        barriers[2].sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        barriers[2].oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        barriers[2].newLayout = VK_IMAGE_LAYOUT_GENERAL;
        barriers[2].srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barriers[2].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barriers[2].image = hack->mid_image;
        barriers[2].subresourceRange = barriers[1].subresourceRange;
        barriers[2].srcAccessMask = 0;
        barriers[2].dstAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
        device->p_vkCmdPipelineBarrier( hack->cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                                        VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, NULL, 0, NULL, 1, &barriers[2] );
    }

    /* perform blit shader */
    device->p_vkCmdBindPipeline( hack->cmd, VK_PIPELINE_BIND_POINT_COMPUTE, swapchain->pipeline );

    device->p_vkCmdBindDescriptorSets( hack->cmd, VK_PIPELINE_BIND_POINT_COMPUTE,
                                       swapchain->pipeline_layout, 0, 1, &hack->descriptor_set, 0, NULL );

    get_fs_hack_scaler( swapchain, &swapchain->host_extents, &scaler );
    device->p_vkCmdPushConstants( hack->cmd, swapchain->pipeline_layout,
                                  VK_SHADER_STAGE_COMPUTE_BIT, 0, scaler.size, &scaler.constants );

    device->p_vkCmdDispatch( hack->cmd, scaler.groups[0], scaler.groups[1], 1 );

    if (swapchain->fsr)
    {
        /* EASU's writes, before RCAS reads them */
        barriers[2].oldLayout = VK_IMAGE_LAYOUT_GENERAL;
        barriers[2].srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
        barriers[2].dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        device->p_vkCmdPipelineBarrier( hack->cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                                        VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, NULL, 0, NULL, 1, &barriers[2] );
        device->p_vkCmdBindPipeline( hack->cmd, VK_PIPELINE_BIND_POINT_COMPUTE, swapchain->rcas_pipeline );
        /* local sizes in shader are 8 */
        device->p_vkCmdDispatch( hack->cmd, ceil( swapchain->host_extents.width / 8. ),
                                 ceil( swapchain->host_extents.height / 8. ), 1 );
    }

    /* transition user image from SHADER_READ back to PRESENT_SRC */
    barriers[0].sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    barriers[0].oldLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    barriers[0].newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    barriers[0].srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barriers[0].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barriers[0].image = hack->user_image;
    barriers[0].subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    barriers[0].subresourceRange.baseMipLevel = 0;
    barriers[0].subresourceRange.levelCount = 1;
    barriers[0].subresourceRange.baseArrayLayer = 0;
    barriers[0].subresourceRange.layerCount = 1;
    barriers[0].srcAccessMask = VK_ACCESS_SHADER_READ_BIT;
    barriers[0].dstAccessMask = 0;

    /* transition swapchain image from GENERAL to PRESENT_SRC */
    barriers[1].sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    barriers[1].oldLayout = VK_IMAGE_LAYOUT_GENERAL;
    barriers[1].newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    barriers[1].srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barriers[1].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barriers[1].image = hack->swapchain_image;
    barriers[1].subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    barriers[1].subresourceRange.baseMipLevel = 0;
    barriers[1].subresourceRange.levelCount = 1;
    barriers[1].subresourceRange.baseArrayLayer = 0;
    barriers[1].subresourceRange.layerCount = 1;
    barriers[1].srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    barriers[1].dstAccessMask = 0;

    device->p_vkCmdPipelineBarrier( hack->cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
                                    0, 0, NULL, 0, NULL, 2, barriers );

    if ((res = device->p_vkEndCommandBuffer( hack->cmd )))
    {
        ERR( "vkEndCommandBuffer: %d\n", res );
        return res;
    }

    return VK_SUCCESS;
}

#ifdef __SWITCH__
/* Counted in the runtime's [PROGRESS] frames. */
unsigned int wine_nx_vk_presents;
static LONG nx_present_logs;
/* The runtime's [FRAMES] line (horizon-wine/source/frame_pacing.h). */
extern void wine_nx_frame_presented( unsigned int tid, unsigned long long present_100ns ) __attribute__((weak));
extern int wine_nx_runtime_verbose __attribute__((weak));

static unsigned long long nx_present_clock( void )
{
    struct timespec now;

    if (clock_gettime( CLOCK_MONOTONIC, &now )) return 0;
    return (unsigned long long)now.tv_sec * 10000000ull + now.tv_nsec / 100;
}

static void nx_vk_note_present( const VkSwapchainKHR *client_swapchains, uint32_t count, VkResult res )
{
    const unsigned int presents = __atomic_add_fetch( &wine_nx_vk_presents, 1, __ATOMIC_RELAXED );
    struct swapchain *swapchain;
    RECT client_rect = {0};
    HWND hwnd;

    if (res == VK_SUCCESS && presents > 4 && presents % 1800) return;
    if (res != VK_SUCCESS && __atomic_add_fetch( &nx_present_logs, 1, __ATOMIC_RELAXED ) > 32) return;
    if (!count) return;
    swapchain = swapchain_from_handle( client_swapchains[0] );
    hwnd = swapchain->surface->hwnd;
    get_surface_rect( hwnd, &client_rect, NtUserGetDpiForWindow( hwnd ) );
    nx_vk_trace( "[NXVK] present %u: result %d, swapchain %ux%u, hwnd %p client %s, style %#x%s, foreground %p",
                 presents, res, swapchain->extents.width, swapchain->extents.height, hwnd,
                 wine_dbgstr_rect( &client_rect ), (int)get_window_long( hwnd, GWL_STYLE ),
                 is_iconic( hwnd ) ? " (minimized)" : "", NtUserGetForegroundWindow() );
}

static LONG nx_scaled_presents;

static void nx_window_picture_submitted(void)
{
    extern void wine_nx_window_picture_presented(void) __attribute__((weak));

    if (wine_nx_window_picture_presented) wine_nx_window_picture_presented();
}

/* Submits the scaling blit. On a few presents it also copies the scaled screen
 * buffer back and logs what reaches the screen: the centre, a bar pixel, and
 * how many samples are not black or are white (pe32-d3d9's triangle). That
 * waits for the GPU, which the game feels: past the first two only a verbose
 * run does it. */
static void nx_submit_scaled( struct vulkan_queue *queue, VkSubmitInfo *submit_info, struct swapchain *swapchain,
                              struct fs_hack_image *hack, struct mempool *pool )
{
    const LONG presents = __atomic_add_fetch( &nx_scaled_presents, 1, __ATOMIC_RELAXED );
    struct vulkan_device *device = queue->device;
    const VkExtent2D extent = swapchain->host_extents;
    VkBufferCreateInfo buffer_info = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    VkMemoryAllocateInfo alloc_info = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    VkCommandBufferAllocateInfo cmd_info = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    VkCommandBufferBeginInfo begin_info = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    VkFenceCreateInfo fence_info = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VkImageMemoryBarrier barrier = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    VkBufferImageCopy copy = {0};
    VkPhysicalDeviceMemoryProperties properties;
    VkMemoryRequirements requirements;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkBuffer buffer = VK_NULL_HANDLE;
    VkCommandBuffer cmd = VK_NULL_HANDLE, *cmds;
    VkFence fence = VK_NULL_HANDLE;
    unsigned int x, y, samples = 0, lit = 0, white = 0;
    const DWORD *pixels;
    VkResult res;
    void *map;

    if (presents != 30 && presents != 90 &&
        (presents % 1800 || !&wine_nx_runtime_verbose || !wine_nx_runtime_verbose))
    {
        if (!device->p_vkQueueSubmit( queue->host.queue, 1, submit_info, VK_NULL_HANDLE ))
            nx_window_picture_submitted();
        return;
    }

    buffer_info.size = (VkDeviceSize)extent.width * extent.height * 4;
    buffer_info.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    if ((res = device->p_vkCreateBuffer( device->host.device, &buffer_info, NULL, &buffer ))) goto failed;
    device->p_vkGetBufferMemoryRequirements( device->host.device, buffer, &requirements );
    device->physical_device->instance->p_vkGetPhysicalDeviceMemoryProperties( device->physical_device->host.physical_device,
                                                                             &properties );
    for (alloc_info.memoryTypeIndex = 0; alloc_info.memoryTypeIndex < properties.memoryTypeCount; alloc_info.memoryTypeIndex++)
        if ((requirements.memoryTypeBits & (1u << alloc_info.memoryTypeIndex)) &&
            (properties.memoryTypes[alloc_info.memoryTypeIndex].propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT))
            break;
    alloc_info.allocationSize = requirements.size;
    if ((res = device->p_vkAllocateMemory( device->host.device, &alloc_info, NULL, &memory ))) goto failed;
    if ((res = device->p_vkBindBufferMemory( device->host.device, buffer, memory, 0 ))) goto failed;

    cmd_info.commandPool = swapchain->cmd_pools[hack->cmd_queue_idx];
    cmd_info.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cmd_info.commandBufferCount = 1;
    if ((res = device->p_vkAllocateCommandBuffers( device->host.device, &cmd_info, &cmd ))) goto failed;
    device->p_vkBeginCommandBuffer( cmd, &begin_info );
    barrier.oldLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = hack->swapchain_image;
    barrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    barrier.subresourceRange.levelCount = 1;
    barrier.subresourceRange.layerCount = 1;
    barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    device->p_vkCmdPipelineBarrier( cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                    0, 0, NULL, 0, NULL, 1, &barrier );
    copy.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    copy.imageSubresource.layerCount = 1;
    copy.imageExtent.width = extent.width;
    copy.imageExtent.height = extent.height;
    copy.imageExtent.depth = 1;
    device->p_vkCmdCopyImageToBuffer( cmd, hack->swapchain_image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buffer, 1, &copy );
    barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    barrier.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    barrier.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    barrier.dstAccessMask = 0;
    device->p_vkCmdPipelineBarrier( cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
                                    0, 0, NULL, 0, NULL, 1, &barrier );
    if ((res = device->p_vkEndCommandBuffer( cmd ))) goto failed;
    if ((res = device->p_vkCreateFence( device->host.device, &fence_info, NULL, &fence ))) goto failed;

    if (!(cmds = mem_alloc( pool, (submit_info->commandBufferCount + 1) * sizeof(*cmds) ))) { res = VK_ERROR_OUT_OF_HOST_MEMORY; goto failed; }
    memcpy( cmds, submit_info->pCommandBuffers, submit_info->commandBufferCount * sizeof(*cmds) );
    cmds[submit_info->commandBufferCount] = cmd;
    submit_info->pCommandBuffers = cmds;
    submit_info->commandBufferCount++;
    if ((res = device->p_vkQueueSubmit( queue->host.queue, 1, submit_info, fence ))) goto done;
    nx_window_picture_submitted();
    if ((res = device->p_vkWaitForFences( device->host.device, 1, &fence, VK_TRUE, 5000000000ull )))
    {
        /* Still queued: leave its objects alive rather than free them under the GPU. */
        nx_vk_trace( "[NXVK] scaled present %d read back failed: %d", (int)presents, res );
        return;
    }
    if ((res = device->p_vkMapMemory( device->host.device, memory, 0, VK_WHOLE_SIZE, 0, &map ))) goto done;

    pixels = map;
    for (y = 0; y < extent.height; y += 8)
        for (x = 0; x < extent.width; x += 8)
        {
            const DWORD pixel = pixels[y * extent.width + x] & 0xffffff;
            samples++;
            if (pixel) lit++;
            if ((pixel & 0xf0f0f0) == 0xf0f0f0) white++;
        }
    nx_vk_trace( "[NXVK] scaled present %d read back %ux%u: centre %06x, left bar %06x, %u of %u samples lit, %u white",
                 (int)presents, extent.width, extent.height,
                 (unsigned int)(pixels[extent.height / 2 * extent.width + extent.width / 2] & 0xffffff),
                 (unsigned int)(pixels[extent.height / 2 * extent.width + 4] & 0xffffff), lit, samples, white );
    device->p_vkUnmapMemory( device->host.device, memory );
    goto done;

failed:
    if (!device->p_vkQueueSubmit( queue->host.queue, 1, submit_info, VK_NULL_HANDLE ))
        nx_window_picture_submitted();
done:
    if (res) nx_vk_trace( "[NXVK] scaled present %d read back failed: %d", (int)presents, res );
    if (fence) device->p_vkDestroyFence( device->host.device, fence, NULL );
    if (cmd) device->p_vkFreeCommandBuffers( device->host.device, swapchain->cmd_pools[hack->cmd_queue_idx], 1, &cmd );
    if (buffer) device->p_vkDestroyBuffer( device->host.device, buffer, NULL );
    if (memory) device->p_vkFreeMemory( device->host.device, memory, NULL );
}
#endif

#ifdef __SWITCH__
/* Until the GPU is done with what was drawn over a swapchain's frames. */
static void nx_overlay_wait_idle( struct vulkan_device *device, struct swapchain *swapchain )
{
#ifdef WINE_NX_MESA_SWITCH
    /* On frame generation's queue. This is its thread, or that has ended: the
     * other queues are the program's, which draws on them meanwhile. */
    if (swapchain->nx_framegen_device)
    {
        wine_nx_framegen_device_lock( swapchain->nx_framegen_device->framegen );
        device->p_vkQueueWaitIdle( swapchain->nx_framegen_device->queue );
        wine_nx_framegen_device_unlock( swapchain->nx_framegen_device->framegen );
        return;
    }
#endif
    device->p_vkDeviceWaitIdle( device->host.device );
}

/* The floating keyboard (horizon-wine/source/osk.c), copied into the image
 * about to be shown, on the present's own queue: after everything drawn into
 * it, before the presentation engine takes it. Each image has its own staging
 * buffer, command buffer and semaphore. An image only comes back to the
 * program once it has been shown, which is after the copy into it finished,
 * so its buffer is free to fill again by then. */
struct nx_osk_image
{
    VkCommandBuffer cmd;
    VkSemaphore done;
    VkBuffer buffer;
    VkDeviceMemory memory;
    void *pixels;
    unsigned int generation;
};

/* What a frame has over it: the menu or the see-through keyboard, which take
 * the screen, or beside each other the hotbar and the cursor. */
#define NX_DRAW_MENU   1
#define NX_DRAW_CURSOR 2
#define NX_DRAW_BAR    4

struct nx_menu_draw_state
{
    int mode;
    int cx, cy, cw, ch;
    int bx, by, bw, bh;
};

struct nx_menu_gpu
{
    BOOL ready, failed, uploading, cursor_uploaded;
    uint32_t family;
    unsigned int generation, bar_generation;    /* the texture holds one of the two, the hotbar in its corner */
    int bar_width, bar_height;                  /* what bar_upload copies */
    VkCommandPool pool;
    VkRenderPass pass;
    VkImageView *views;
    VkFramebuffer *framebuffers;
    VkCommandBuffer *draws;
    VkSemaphore *done;
    VkFence *draw_fences;
    struct nx_menu_draw_state *draw_state;
    VkImage texture;
    VkDeviceMemory texture_memory;
    VkImageView texture_view;
    VkImage cursor_texture;
    VkDeviceMemory cursor_memory;
    VkImageView cursor_view;
    VkSampler sampler;
    VkBuffer staging;
    VkDeviceMemory staging_memory;
    void *pixels;
    VkBuffer cursor_staging;
    VkDeviceMemory cursor_staging_memory;
    VkCommandBuffer upload;
    VkCommandBuffer cursor_upload;
    VkCommandBuffer bar_upload;
    VkFence upload_fence;
    VkDescriptorSetLayout set_layout;
    VkDescriptorPool descriptor_pool;
    VkDescriptorSet set;
    VkDescriptorSet cursor_set;
    VkPipelineLayout layout;
    VkPipeline pipeline;
};

struct nx_osk_overlay
{
    uint32_t count, family;
    VkImage *images;
    struct nx_osk_image *per;
    VkCommandPool pool;
    int x, y, width, height;   /* what the command buffers copy, and where */
    BOOL failed;
    struct nx_menu_gpu menu;
};

extern int wine_nx_osk_translucent( void ) __attribute__((weak));
extern int wine_nx_osk_opaque( void ) __attribute__((weak));
extern int wine_nx_cursor_state( int *x, int *y, int *visible ) __attribute__((weak));
extern void wine_nx_cursor_bitmap( uint32_t *rgba ) __attribute__((weak));

static void nx_menu_release( struct vulkan_device *device, struct nx_osk_overlay *osk );

static void nx_osk_release( struct vulkan_device *device, struct nx_osk_overlay *osk )
{
    uint32_t i;

    for (i = 0; osk->per && i < osk->count; i++)
    {
        struct nx_osk_image *per = &osk->per[i];

        device->p_vkDestroySemaphore( device->host.device, per->done, NULL );
        device->p_vkDestroyBuffer( device->host.device, per->buffer, NULL );
        device->p_vkFreeMemory( device->host.device, per->memory, NULL );
    }
    if (osk->pool) device->p_vkDestroyCommandPool( device->host.device, osk->pool, NULL );
    osk->pool = VK_NULL_HANDLE;
    if (osk->per) memset( osk->per, 0, osk->count * sizeof(*osk->per) );
    osk->width = osk->height = 0;
}

static void nx_osk_free( struct vulkan_device *device, struct nx_osk_overlay *osk )
{
    nx_menu_release( device, osk );
    nx_osk_release( device, osk );
    free( osk->per );
    free( osk->images );
    free( osk );
}

static VkResult nx_osk_record( struct vulkan_device *device, struct nx_osk_overlay *osk, uint32_t i )
{
    VkCommandBufferBeginInfo begin = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    VkImageMemoryBarrier barrier = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    VkBufferImageCopy region = {0};
    VkCommandBuffer cmd = osk->per[i].cmd;

    begin.flags = VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT;
    device->p_vkBeginCommandBuffer( cmd, &begin );
    /* Whatever wrote the image before, in this queue or waited for, is done:
     * the program's frame stays, the keyboard goes over it. */
    barrier.oldLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    barrier.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
    barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = osk->images[i];
    barrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    barrier.subresourceRange.levelCount = barrier.subresourceRange.layerCount = 1;
    device->p_vkCmdPipelineBarrier( cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                    0, 0, NULL, 0, NULL, 1, &barrier );
    region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    region.imageSubresource.layerCount = 1;
    region.imageOffset.x = osk->x;
    region.imageOffset.y = osk->y;
    region.imageExtent.width = osk->width;
    region.imageExtent.height = osk->height;
    region.imageExtent.depth = 1;
    device->p_vkCmdCopyBufferToImage( cmd, osk->per[i].buffer, osk->images[i],
                                      VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region );
    barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    barrier.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    barrier.dstAccessMask = 0;
    device->p_vkCmdPipelineBarrier( cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
                                    0, 0, NULL, 0, NULL, 1, &barrier );
    return device->p_vkEndCommandBuffer( cmd );
}

/* Buffers, command buffers and semaphores for a keyboard of that size there,
 * made again when it moves, grows or the queue family changes. */
static BOOL nx_osk_prepare( struct vulkan_device *device, struct swapchain *swapchain, uint32_t family,
                            const struct wine_nx_osk_frame *frame )
{
    struct vulkan_physical_device *physical_device = device->physical_device;
    struct nx_osk_overlay *osk = swapchain->nx_osk;
    VkPhysicalDeviceMemoryProperties props;
    uint32_t i, t;

    if (!osk)
    {
        if (!(osk = swapchain->nx_osk = calloc( 1, sizeof(*osk) ))) return FALSE;
        if (device->p_vkGetSwapchainImagesKHR( device->host.device, swapchain->obj.host.swapchain, &osk->count, NULL ) ||
            !(osk->images = calloc( osk->count, sizeof(*osk->images) )) ||
            !(osk->per = calloc( osk->count, sizeof(*osk->per) )) ||
            device->p_vkGetSwapchainImagesKHR( device->host.device, swapchain->obj.host.swapchain, &osk->count, osk->images ))
            osk->failed = TRUE;
    }
    if (osk->failed) return FALSE;
    if (osk->pool && osk->family == family && osk->x == frame->x && osk->y == frame->y &&
        osk->width == frame->width && osk->height == frame->height)
        return TRUE;

    if (osk->pool) nx_overlay_wait_idle( device, swapchain );
    nx_osk_release( device, osk );
    physical_device->instance->p_vkGetPhysicalDeviceMemoryProperties( physical_device->host.physical_device, &props );
    {
        VkCommandPoolCreateInfo pool_info = {.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};

        pool_info.queueFamilyIndex = family;
        if (device->p_vkCreateCommandPool( device->host.device, &pool_info, NULL, &osk->pool )) goto failed;
    }
    osk->family = family;
    osk->x = frame->x;
    osk->y = frame->y;
    osk->width = frame->width;
    osk->height = frame->height;
    for (i = 0; i < osk->count; i++)
    {
        struct nx_osk_image *per = &osk->per[i];
        VkBufferCreateInfo buffer_info = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        VkMemoryAllocateInfo alloc = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        VkCommandBufferAllocateInfo cmd_info = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        VkSemaphoreCreateInfo semaphore_info = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        VkMemoryRequirements req;

        buffer_info.size = (VkDeviceSize)frame->width * frame->height * 4;
        buffer_info.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
        if (device->p_vkCreateBuffer( device->host.device, &buffer_info, NULL, &per->buffer )) goto failed;
        device->p_vkGetBufferMemoryRequirements( device->host.device, per->buffer, &req );
        for (t = 0; t < props.memoryTypeCount; t++)
            if ((req.memoryTypeBits & (1u << t)) &&
                (props.memoryTypes[t].propertyFlags & (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) ==
                    (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT))
                break;
        if (t == props.memoryTypeCount) goto failed;
        alloc.allocationSize = req.size;
        alloc.memoryTypeIndex = t;
        if (device->p_vkAllocateMemory( device->host.device, &alloc, NULL, &per->memory ) ||
            device->p_vkBindBufferMemory( device->host.device, per->buffer, per->memory, 0 ) ||
            device->p_vkMapMemory( device->host.device, per->memory, 0, buffer_info.size, 0, &per->pixels ) ||
            device->p_vkCreateSemaphore( device->host.device, &semaphore_info, NULL, &per->done ))
            goto failed;
        cmd_info.commandPool = osk->pool;
        cmd_info.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        cmd_info.commandBufferCount = 1;
        if (device->p_vkAllocateCommandBuffers( device->host.device, &cmd_info, &per->cmd ) ||
            nx_osk_record( device, osk, i ))
            goto failed;
    }
    nx_vk_trace( "[NXVK] floating keyboard %dx%d at %d,%d on %u images", frame->width, frame->height,
                 frame->x, frame->y, osk->count );
    return TRUE;

failed:
    nx_vk_trace( "[NXVK] floating keyboard: could not set up its copy into the swapchain images" );
    nx_osk_release( device, osk );
    osk->failed = TRUE;
    return FALSE;
}

static const uint32_t nx_menu_vert_spv[] = {
    0x07230203,0x00010000,0x0008000b,0x0000002e,0x00000000,0x00020011,0x00000001,0x0006000b,
    0x00000001,0x4c534c47,0x6474732e,0x3035342e,0x00000000,0x0003000e,0x00000000,0x00000001,
    0x0008000f,0x00000000,0x00000004,0x6e69616d,0x00000000,0x0000000c,0x00000018,0x00000020,
    0x00030003,0x00000002,0x000001c2,0x00040005,0x00000004,0x6e69616d,0x00000000,0x00040005,
    0x00000009,0x6e726f63,0x00007265,0x00060005,0x0000000c,0x565f6c67,0x65747265,0x646e4978,
    0x00007865,0x00040005,0x00000018,0x726f6f63,0x00000064,0x00060005,0x0000001e,0x505f6c67,
    0x65567265,0x78657472,0x00000000,0x00060006,0x0000001e,0x00000000,0x505f6c67,0x7469736f,
    0x006e6f69,0x00070006,0x0000001e,0x00000001,0x505f6c67,0x746e696f,0x657a6953,0x00000000,
    0x00070006,0x0000001e,0x00000002,0x435f6c67,0x4470696c,0x61747369,0x0065636e,0x00070006,
    0x0000001e,0x00000003,0x435f6c67,0x446c6c75,0x61747369,0x0065636e,0x00030005,0x00000020,
    0x00000000,0x00040047,0x0000000c,0x0000000b,0x0000002a,0x00040047,0x00000018,0x0000001e,
    0x00000000,0x00050048,0x0000001e,0x00000000,0x0000000b,0x00000000,0x00050048,0x0000001e,
    0x00000001,0x0000000b,0x00000001,0x00050048,0x0000001e,0x00000002,0x0000000b,0x00000003,
    0x00050048,0x0000001e,0x00000003,0x0000000b,0x00000004,0x00030047,0x0000001e,0x00000002,
    0x00020013,0x00000002,0x00030021,0x00000003,0x00000002,0x00030016,0x00000006,0x00000020,
    0x00040017,0x00000007,0x00000006,0x00000002,0x00040020,0x00000008,0x00000007,0x00000007,
    0x00040015,0x0000000a,0x00000020,0x00000001,0x00040020,0x0000000b,0x00000001,0x0000000a,
    0x0004003b,0x0000000b,0x0000000c,0x00000001,0x0004002b,0x0000000a,0x0000000e,0x00000001,
    0x0004002b,0x0000000a,0x00000010,0x00000002,0x00040020,0x00000017,0x00000003,0x00000007,
    0x0004003b,0x00000017,0x00000018,0x00000003,0x00040017,0x0000001a,0x00000006,0x00000004,
    0x00040015,0x0000001b,0x00000020,0x00000000,0x0004002b,0x0000001b,0x0000001c,0x00000001,
    0x0004001c,0x0000001d,0x00000006,0x0000001c,0x0006001e,0x0000001e,0x0000001a,0x00000006,
    0x0000001d,0x0000001d,0x00040020,0x0000001f,0x00000003,0x0000001e,0x0004003b,0x0000001f,
    0x00000020,0x00000003,0x0004002b,0x0000000a,0x00000021,0x00000000,0x0004002b,0x00000006,
    0x00000023,0x40000000,0x0004002b,0x00000006,0x00000025,0x3f800000,0x0004002b,0x00000006,
    0x00000028,0x00000000,0x00040020,0x0000002c,0x00000003,0x0000001a,0x00050036,0x00000002,
    0x00000004,0x00000000,0x00000003,0x000200f8,0x00000005,0x0004003b,0x00000008,0x00000009,
    0x00000007,0x0004003d,0x0000000a,0x0000000d,0x0000000c,0x000500c4,0x0000000a,0x0000000f,
    0x0000000d,0x0000000e,0x000500c7,0x0000000a,0x00000011,0x0000000f,0x00000010,0x0004006f,
    0x00000006,0x00000012,0x00000011,0x0004003d,0x0000000a,0x00000013,0x0000000c,0x000500c7,
    0x0000000a,0x00000014,0x00000013,0x00000010,0x0004006f,0x00000006,0x00000015,0x00000014,
    0x00050050,0x00000007,0x00000016,0x00000012,0x00000015,0x0003003e,0x00000009,0x00000016,
    0x0004003d,0x00000007,0x00000019,0x00000009,0x0003003e,0x00000018,0x00000019,0x0004003d,
    0x00000007,0x00000022,0x00000009,0x0005008e,0x00000007,0x00000024,0x00000022,0x00000023,
    0x00050050,0x00000007,0x00000026,0x00000025,0x00000025,0x00050083,0x00000007,0x00000027,
    0x00000024,0x00000026,0x00050051,0x00000006,0x00000029,0x00000027,0x00000000,0x00050051,
    0x00000006,0x0000002a,0x00000027,0x00000001,0x00070050,0x0000001a,0x0000002b,0x00000029,
    0x0000002a,0x00000028,0x00000025,0x00050041,0x0000002c,0x0000002d,0x00000020,0x00000021,
    0x0003003e,0x0000002d,0x0000002b,0x000100fd,0x00010038
};
static const uint32_t nx_menu_frag_spv[] = {
    0x07230203,0x00010000,0x0008000b,0x00000014,0x00000000,0x00020011,0x00000001,0x0006000b,
    0x00000001,0x4c534c47,0x6474732e,0x3035342e,0x00000000,0x0003000e,0x00000000,0x00000001,
    0x0007000f,0x00000004,0x00000004,0x6e69616d,0x00000000,0x00000009,0x00000011,0x00030010,
    0x00000004,0x00000007,0x00030003,0x00000002,0x000001c2,0x00040005,0x00000004,0x6e69616d,
    0x00000000,0x00040005,0x00000009,0x6f6c6f63,0x00000072,0x00040005,0x0000000d,0x756e656d,
    0x00000000,0x00040005,0x00000011,0x726f6f63,0x00000064,0x00040047,0x00000009,0x0000001e,
    0x00000000,0x00040047,0x0000000d,0x00000022,0x00000000,0x00040047,0x0000000d,0x00000021,
    0x00000000,0x00040047,0x00000011,0x0000001e,0x00000000,0x00020013,0x00000002,0x00030021,
    0x00000003,0x00000002,0x00030016,0x00000006,0x00000020,0x00040017,0x00000007,0x00000006,
    0x00000004,0x00040020,0x00000008,0x00000003,0x00000007,0x0004003b,0x00000008,0x00000009,
    0x00000003,0x00090019,0x0000000a,0x00000006,0x00000001,0x00000000,0x00000000,0x00000000,
    0x00000001,0x00000000,0x0003001b,0x0000000b,0x0000000a,0x00040020,0x0000000c,0x00000000,
    0x0000000b,0x0004003b,0x0000000c,0x0000000d,0x00000000,0x00040017,0x0000000f,0x00000006,
    0x00000002,0x00040020,0x00000010,0x00000001,0x0000000f,0x0004003b,0x00000010,0x00000011,
    0x00000001,0x00050036,0x00000002,0x00000004,0x00000000,0x00000003,0x000200f8,0x00000005,
    0x0004003d,0x0000000b,0x0000000e,0x0000000d,0x0004003d,0x0000000f,0x00000012,0x00000011,
    0x00050057,0x00000007,0x00000013,0x0000000e,0x00000012,0x0003003e,0x00000009,0x00000013,
    0x000100fd,0x00010038
};

static void nx_menu_release( struct vulkan_device *device, struct nx_osk_overlay *osk )
{
    struct nx_menu_gpu *menu = &osk->menu;
    uint32_t i;

    if (menu->uploading)
        device->p_vkWaitForFences( device->host.device, 1, &menu->upload_fence, VK_TRUE, 1000000000ull );
    for (i = 0; i < osk->count; i++)
    {
        if (menu->draw_fences && menu->draw_fences[i])
        {
            device->p_vkWaitForFences( device->host.device, 1, &menu->draw_fences[i], VK_TRUE, 1000000000ull );
            device->p_vkDestroyFence( device->host.device, menu->draw_fences[i], NULL );
        }
        if (menu->framebuffers) device->p_vkDestroyFramebuffer( device->host.device, menu->framebuffers[i], NULL );
        if (menu->views) device->p_vkDestroyImageView( device->host.device, menu->views[i], NULL );
        if (menu->done) device->p_vkDestroySemaphore( device->host.device, menu->done[i], NULL );
    }
    free( menu->draw_fences );
    free( menu->draw_state );
    free( menu->framebuffers );
    free( menu->views );
    free( menu->done );
    free( menu->draws );
    device->p_vkDestroyPipeline( device->host.device, menu->pipeline, NULL );
    device->p_vkDestroyPipelineLayout( device->host.device, menu->layout, NULL );
    device->p_vkDestroyDescriptorPool( device->host.device, menu->descriptor_pool, NULL );
    device->p_vkDestroyDescriptorSetLayout( device->host.device, menu->set_layout, NULL );
    device->p_vkDestroySampler( device->host.device, menu->sampler, NULL );
    device->p_vkDestroyImageView( device->host.device, menu->cursor_view, NULL );
    device->p_vkDestroyImage( device->host.device, menu->cursor_texture, NULL );
    device->p_vkFreeMemory( device->host.device, menu->cursor_memory, NULL );
    device->p_vkDestroyBuffer( device->host.device, menu->cursor_staging, NULL );
    device->p_vkFreeMemory( device->host.device, menu->cursor_staging_memory, NULL );
    device->p_vkDestroyImageView( device->host.device, menu->texture_view, NULL );
    device->p_vkDestroyImage( device->host.device, menu->texture, NULL );
    device->p_vkFreeMemory( device->host.device, menu->texture_memory, NULL );
    device->p_vkDestroyBuffer( device->host.device, menu->staging, NULL );
    device->p_vkFreeMemory( device->host.device, menu->staging_memory, NULL );
    device->p_vkDestroyFence( device->host.device, menu->upload_fence, NULL );
    device->p_vkDestroyRenderPass( device->host.device, menu->pass, NULL );
    if (menu->pool) device->p_vkDestroyCommandPool( device->host.device, menu->pool, NULL );
    memset( menu, 0, sizeof(*menu) );
}

static BOOL nx_menu_memory( struct vulkan_device *device, VkMemoryRequirements *req, VkMemoryPropertyFlags wanted,
                            VkDeviceMemory *memory )
{
    struct vulkan_physical_device *physical_device = device->physical_device;
    VkMemoryAllocateInfo alloc = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    VkPhysicalDeviceMemoryProperties props;
    uint32_t t;

    physical_device->instance->p_vkGetPhysicalDeviceMemoryProperties( physical_device->host.physical_device, &props );
    for (t = 0; t < props.memoryTypeCount; t++)
        if ((req->memoryTypeBits & (1u << t)) && (props.memoryTypes[t].propertyFlags & wanted) == wanted) break;
    if (t == props.memoryTypeCount)
    {
        if (wanted & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) return FALSE;
        for (t = 0; t < props.memoryTypeCount; t++)
            if (req->memoryTypeBits & (1u << t)) break;
        if (t == props.memoryTypeCount) return FALSE;
    }
    alloc.allocationSize = req->size;
    alloc.memoryTypeIndex = t;
    return !device->p_vkAllocateMemory( device->host.device, &alloc, NULL, memory );
}

static void nx_menu_record_draw( struct vulkan_device *device, struct nx_menu_gpu *menu, VkCommandBuffer cmd,
                                 const VkDescriptorSet *set, int x, int y, int width, int height, const VkRect2D *scissor )
{
    VkViewport viewport = {x, y, width, height, 0.0f, 1.0f};

    device->p_vkCmdSetViewport( cmd, 0, 1, &viewport );
    device->p_vkCmdSetScissor( cmd, 0, 1, scissor );
    device->p_vkCmdBindDescriptorSets( cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, menu->layout, 0, 1, set, 0, NULL );
    device->p_vkCmdDraw( cmd, 3, 1, 0, 0 );
}

static VkResult nx_menu_record( struct vulkan_device *device, struct swapchain *swapchain, struct nx_menu_gpu *menu,
                                uint32_t i, const struct nx_menu_draw_state *state )
{
    VkCommandBufferBeginInfo begin = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    VkRenderPassBeginInfo pass = {.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    const VkRect2D screen = {{0, 0}, swapchain->nx_extent};
    VkCommandBuffer cmd = menu->draws[i];

    begin.flags = VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT;
    if (device->p_vkBeginCommandBuffer( cmd, &begin )) return VK_ERROR_OUT_OF_HOST_MEMORY;
    pass.renderPass = menu->pass;
    pass.framebuffer = menu->framebuffers[i];
    pass.renderArea = screen;
    device->p_vkCmdBeginRenderPass( cmd, &pass, VK_SUBPASS_CONTENTS_INLINE );
    device->p_vkCmdBindPipeline( cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, menu->pipeline );
    if (state->mode & NX_DRAW_MENU)
        nx_menu_record_draw( device, menu, cmd, &menu->set, 0, 0, screen.extent.width, screen.extent.height, &screen );
    if (state->mode & NX_DRAW_BAR)
    {
        /* In the corner of a texture as large as the screen: that corner goes
         * to its place, and nothing else of the texture is drawn. */
        const VkRect2D bar = {{state->bx, state->by}, {state->bw, state->bh}};

        nx_menu_record_draw( device, menu, cmd, &menu->set, state->bx, state->by, screen.extent.width,
                             screen.extent.height, &bar );
    }
    if (state->mode & NX_DRAW_CURSOR)
        nx_menu_record_draw( device, menu, cmd, &menu->cursor_set, state->cx, state->cy, state->cw, state->ch, &screen );
    device->p_vkCmdEndRenderPass( cmd );
    return device->p_vkEndCommandBuffer( cmd );
}

static VkResult nx_menu_record_image_upload( struct vulkan_device *device, VkCommandBuffer cmd,
                                             VkBuffer staging, VkImage image, uint32_t width, uint32_t height )
{
    VkCommandBufferBeginInfo begin = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    VkImageMemoryBarrier barrier = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    VkBufferImageCopy region = {0};

    begin.flags = VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT;
    device->p_vkBeginCommandBuffer( cmd, &begin );
    barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    barrier.srcAccessMask = 0;
    barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = image;
    barrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    barrier.subresourceRange.levelCount = barrier.subresourceRange.layerCount = 1;
    device->p_vkCmdPipelineBarrier( cmd, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                    0, 0, NULL, 0, NULL, 1, &barrier );
    region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    region.imageSubresource.layerCount = 1;
    region.imageExtent.width = width;
    region.imageExtent.height = height;
    region.imageExtent.depth = 1;
    device->p_vkCmdCopyBufferToImage( cmd, staging, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region );
    barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    barrier.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    device->p_vkCmdPipelineBarrier( cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                                    0, 0, NULL, 0, NULL, 1, &barrier );
    return device->p_vkEndCommandBuffer( cmd );
}

static VkResult nx_menu_shader( struct vulkan_device *device, const uint32_t *code, size_t size,
                                VkShaderModule *module )
{
    VkShaderModuleCreateInfo info = {.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};

    info.codeSize = size;
    info.pCode = code;
    return device->p_vkCreateShaderModule( device->host.device, &info, NULL, module );
}

static BOOL nx_menu_pipeline( struct vulkan_device *device, struct swapchain *swapchain, struct nx_menu_gpu *menu )
{
    VkPipelineShaderStageCreateInfo stages[2] = {{0}, {0}};
    VkPipelineVertexInputStateCreateInfo vertex = {.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo assembly = {.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    VkPipelineViewportStateCreateInfo viewport_state = {.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    VkPipelineRasterizationStateCreateInfo raster = {.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    VkPipelineMultisampleStateCreateInfo multisample = {.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    VkPipelineColorBlendAttachmentState blend = {0};
    VkPipelineColorBlendStateCreateInfo blend_state = {.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    VkDynamicState dyn_states[] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
    VkPipelineDynamicStateCreateInfo dyn_state = {.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    VkGraphicsPipelineCreateInfo info = {.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    VkViewport viewport = {0};
    VkRect2D scissor = {{0, 0}, swapchain->nx_extent};
    VkShaderModule vert = VK_NULL_HANDLE, frag = VK_NULL_HANDLE;
    VkResult res;

    if (nx_menu_shader( device, nx_menu_vert_spv, sizeof(nx_menu_vert_spv), &vert ) ||
        nx_menu_shader( device, nx_menu_frag_spv, sizeof(nx_menu_frag_spv), &frag ))
    {
        device->p_vkDestroyShaderModule( device->host.device, vert, NULL );
        return FALSE;
    }
    stages[0].sType = stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = vert;
    stages[0].pName = "main";
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = frag;
    stages[1].pName = "main";
    assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    viewport.width = (float)swapchain->nx_extent.width;
    viewport.height = (float)swapchain->nx_extent.height;
    viewport.maxDepth = 1.0f;
    viewport_state.viewportCount = 1;
    viewport_state.pViewports = &viewport;
    viewport_state.scissorCount = 1;
    viewport_state.pScissors = &scissor;
    dyn_state.dynamicStateCount = ARRAY_SIZE(dyn_states);
    dyn_state.pDynamicStates = dyn_states;
    raster.polygonMode = VK_POLYGON_MODE_FILL;
    raster.cullMode = VK_CULL_MODE_NONE;
    raster.lineWidth = 1.0f;
    multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    blend.blendEnable = VK_TRUE;
    blend.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
    blend.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    blend.colorBlendOp = VK_BLEND_OP_ADD;
    blend.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
    blend.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    blend.alphaBlendOp = VK_BLEND_OP_ADD;
    blend.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT |
                           VK_COLOR_COMPONENT_A_BIT;
    blend_state.attachmentCount = 1;
    blend_state.pAttachments = &blend;
    info.stageCount = 2;
    info.pStages = stages;
    info.pVertexInputState = &vertex;
    info.pInputAssemblyState = &assembly;
    info.pViewportState = &viewport_state;
    info.pRasterizationState = &raster;
    info.pMultisampleState = &multisample;
    info.pColorBlendState = &blend_state;
    info.pDynamicState = &dyn_state;
    info.layout = menu->layout;
    info.renderPass = menu->pass;
    res = device->p_vkCreateGraphicsPipelines( device->host.device, VK_NULL_HANDLE, 1, &info, NULL, &menu->pipeline );
    device->p_vkDestroyShaderModule( device->host.device, vert, NULL );
    device->p_vkDestroyShaderModule( device->host.device, frag, NULL );
    return !res;
}

static BOOL nx_menu_prepare( struct vulkan_device *device, struct swapchain *swapchain, uint32_t family )
{
    struct nx_osk_overlay *osk = swapchain->nx_osk;
    struct nx_menu_gpu *menu;
    VkCommandPoolCreateInfo pool_info = {.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    VkAttachmentDescription attachment = {0};
    VkAttachmentReference reference = {0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkSubpassDescription subpass = {0};
    VkSubpassDependency dependencies[2] = {{0}, {0}};
    VkRenderPassCreateInfo pass_info = {.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    VkImageCreateInfo image_info = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    VkImageViewCreateInfo view_info = {.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    VkSamplerCreateInfo sampler_info = {.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    VkBufferCreateInfo buffer_info = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    VkDescriptorSetLayoutBinding binding = {0};
    VkDescriptorSetLayoutCreateInfo set_layout_info = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    VkDescriptorPoolSize pool_size = {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 2};
    VkDescriptorPoolCreateInfo descriptor_pool_info = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    VkDescriptorSetLayout set_layouts[2];
    VkDescriptorSet sets[2];
    VkDescriptorSetAllocateInfo set_info = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    VkDescriptorImageInfo image_descriptors[2] = {{0}, {0}};
    VkWriteDescriptorSet writes[2] = {{.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET},
                                      {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET}};
    VkPipelineLayoutCreateInfo layout_info = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    VkCommandBufferAllocateInfo cmd_info = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    VkSemaphoreCreateInfo semaphore_info = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    VkFenceCreateInfo fence_info = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VkFenceCreateInfo fence_sig = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, .flags = VK_FENCE_CREATE_SIGNALED_BIT};
    VkMemoryRequirements req;
    VkFormat texture_format;
    void *cursor_map = NULL;
    uint32_t cursor_pixels[12 * 19] = {0};
    uint32_t i;

    if (!osk)
    {
        if (!(osk = swapchain->nx_osk = calloc( 1, sizeof(*osk) ))) return FALSE;
        if (device->p_vkGetSwapchainImagesKHR( device->host.device, swapchain->obj.host.swapchain, &osk->count, NULL ) ||
            !(osk->images = calloc( osk->count, sizeof(*osk->images) )) ||
            !(osk->per = calloc( osk->count, sizeof(*osk->per) )) ||
            device->p_vkGetSwapchainImagesKHR( device->host.device, swapchain->obj.host.swapchain, &osk->count, osk->images ))
            osk->failed = TRUE;
    }
    if (osk->failed) return FALSE;
    menu = &osk->menu;
    if (menu->failed) return FALSE;
    if (menu->ready && menu->family == family) return TRUE;
    if (menu->ready) nx_overlay_wait_idle( device, swapchain );
    nx_menu_release( device, osk );
    menu->family = family;
    texture_format = swapchain->nx_format == VK_FORMAT_B8G8R8A8_SRGB || swapchain->nx_format == VK_FORMAT_R8G8B8A8_SRGB ?
                     VK_FORMAT_B8G8R8A8_SRGB : VK_FORMAT_B8G8R8A8_UNORM;

    pool_info.queueFamilyIndex = family;
    pool_info.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    attachment.format = swapchain->nx_format;
    attachment.samples = VK_SAMPLE_COUNT_1_BIT;
    attachment.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    attachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    attachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    attachment.initialLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    attachment.finalLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 1;
    subpass.pColorAttachments = &reference;
    dependencies[0].srcSubpass = VK_SUBPASS_EXTERNAL;
    dependencies[0].dstSubpass = 0;
    dependencies[0].srcStageMask = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    dependencies[0].dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
    dependencies[0].srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
    dependencies[0].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
                                    VK_ACCESS_SHADER_READ_BIT;
    dependencies[1].srcSubpass = 0;
    dependencies[1].dstSubpass = VK_SUBPASS_EXTERNAL;
    dependencies[1].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dependencies[1].dstStageMask = VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT;
    dependencies[1].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    dependencies[1].dstAccessMask = 0;
    pass_info.attachmentCount = 1;
    pass_info.pAttachments = &attachment;
    pass_info.subpassCount = 1;
    pass_info.pSubpasses = &subpass;
    pass_info.dependencyCount = 2;
    pass_info.pDependencies = dependencies;
    if (device->p_vkCreateCommandPool( device->host.device, &pool_info, NULL, &menu->pool ) ||
        device->p_vkCreateRenderPass( device->host.device, &pass_info, NULL, &menu->pass ))
        goto failed;

    image_info.imageType = VK_IMAGE_TYPE_2D;
    image_info.format = texture_format;
    image_info.extent.width = swapchain->nx_extent.width;
    image_info.extent.height = swapchain->nx_extent.height;
    image_info.extent.depth = 1;
    image_info.mipLevels = image_info.arrayLayers = 1;
    image_info.samples = VK_SAMPLE_COUNT_1_BIT;
    image_info.tiling = VK_IMAGE_TILING_OPTIMAL;
    image_info.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    image_info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (device->p_vkCreateImage( device->host.device, &image_info, NULL, &menu->texture )) goto failed;
    device->p_vkGetImageMemoryRequirements( device->host.device, menu->texture, &req );
    if (!nx_menu_memory( device, &req, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &menu->texture_memory ) ||
        device->p_vkBindImageMemory( device->host.device, menu->texture, menu->texture_memory, 0 ))
        goto failed;
    view_info.image = menu->texture;
    view_info.viewType = VK_IMAGE_VIEW_TYPE_2D;
    view_info.format = texture_format;
    view_info.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    view_info.subresourceRange.levelCount = view_info.subresourceRange.layerCount = 1;
    if (device->p_vkCreateImageView( device->host.device, &view_info, NULL, &menu->texture_view )) goto failed;

    image_info.extent.width = 12;
    image_info.extent.height = 19;
    if (device->p_vkCreateImage( device->host.device, &image_info, NULL, &menu->cursor_texture )) goto failed;
    device->p_vkGetImageMemoryRequirements( device->host.device, menu->cursor_texture, &req );
    if (!nx_menu_memory( device, &req, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &menu->cursor_memory ) ||
        device->p_vkBindImageMemory( device->host.device, menu->cursor_texture, menu->cursor_memory, 0 ))
        goto failed;
    view_info.image = menu->cursor_texture;
    if (device->p_vkCreateImageView( device->host.device, &view_info, NULL, &menu->cursor_view )) goto failed;

    sampler_info.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    sampler_info.magFilter = sampler_info.minFilter = VK_FILTER_NEAREST;
    sampler_info.addressModeU = sampler_info.addressModeV = sampler_info.addressModeW =
        VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sampler_info.maxAnisotropy = 1.0f;
    if (device->p_vkCreateSampler( device->host.device, &sampler_info, NULL, &menu->sampler )) goto failed;

    buffer_info.size = (VkDeviceSize)swapchain->nx_extent.width * swapchain->nx_extent.height * 4;
    buffer_info.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    if (device->p_vkCreateBuffer( device->host.device, &buffer_info, NULL, &menu->staging )) goto failed;
    device->p_vkGetBufferMemoryRequirements( device->host.device, menu->staging, &req );
    if (!nx_menu_memory( device, &req, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                         &menu->staging_memory ) ||
        device->p_vkBindBufferMemory( device->host.device, menu->staging, menu->staging_memory, 0 ) ||
        device->p_vkMapMemory( device->host.device, menu->staging_memory, 0, buffer_info.size, 0, &menu->pixels ))
        goto failed;

    buffer_info.size = sizeof(cursor_pixels);
    if (device->p_vkCreateBuffer( device->host.device, &buffer_info, NULL, &menu->cursor_staging )) goto failed;
    device->p_vkGetBufferMemoryRequirements( device->host.device, menu->cursor_staging, &req );
    if (!nx_menu_memory( device, &req, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                         &menu->cursor_staging_memory ) ||
        device->p_vkBindBufferMemory( device->host.device, menu->cursor_staging, menu->cursor_staging_memory, 0 ) ||
        device->p_vkMapMemory( device->host.device, menu->cursor_staging_memory, 0, sizeof(cursor_pixels), 0, &cursor_map ))
        goto failed;
    if (wine_nx_cursor_bitmap) wine_nx_cursor_bitmap( cursor_pixels );
    memcpy( cursor_map, cursor_pixels, sizeof(cursor_pixels) );
    device->p_vkUnmapMemory( device->host.device, menu->cursor_staging_memory );

    binding.binding = 0;
    binding.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    binding.descriptorCount = 1;
    binding.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    set_layout_info.bindingCount = 1;
    set_layout_info.pBindings = &binding;
    descriptor_pool_info.maxSets = 2;
    descriptor_pool_info.poolSizeCount = 1;
    descriptor_pool_info.pPoolSizes = &pool_size;
    if (device->p_vkCreateDescriptorSetLayout( device->host.device, &set_layout_info, NULL, &menu->set_layout ) ||
        device->p_vkCreateDescriptorPool( device->host.device, &descriptor_pool_info, NULL, &menu->descriptor_pool ))
        goto failed;
    set_layouts[0] = set_layouts[1] = menu->set_layout;
    set_info.descriptorPool = menu->descriptor_pool;
    set_info.descriptorSetCount = 2;
    set_info.pSetLayouts = set_layouts;
    if (device->p_vkAllocateDescriptorSets( device->host.device, &set_info, sets )) goto failed;
    menu->set = sets[0];
    menu->cursor_set = sets[1];
    image_descriptors[0].sampler = menu->sampler;
    image_descriptors[0].imageView = menu->texture_view;
    image_descriptors[0].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    image_descriptors[1].sampler = menu->sampler;
    image_descriptors[1].imageView = menu->cursor_view;
    image_descriptors[1].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    writes[0].dstSet = menu->set;
    writes[0].descriptorCount = 1;
    writes[0].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    writes[0].pImageInfo = &image_descriptors[0];
    writes[1].dstSet = menu->cursor_set;
    writes[1].descriptorCount = 1;
    writes[1].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    writes[1].pImageInfo = &image_descriptors[1];
    device->p_vkUpdateDescriptorSets( device->host.device, 2, writes, 0, NULL );
    layout_info.setLayoutCount = 1;
    layout_info.pSetLayouts = &menu->set_layout;
    if (device->p_vkCreatePipelineLayout( device->host.device, &layout_info, NULL, &menu->layout ) ||
        !nx_menu_pipeline( device, swapchain, menu ))
        goto failed;

    if (!(menu->views = calloc( osk->count, sizeof(*menu->views) )) ||
        !(menu->framebuffers = calloc( osk->count, sizeof(*menu->framebuffers) )) ||
        !(menu->draws = calloc( osk->count, sizeof(*menu->draws) )) ||
        !(menu->done = calloc( osk->count, sizeof(*menu->done) )) ||
        !(menu->draw_fences = calloc( osk->count, sizeof(*menu->draw_fences) )) ||
        !(menu->draw_state = calloc( osk->count, sizeof(*menu->draw_state) )))
        goto failed;
    cmd_info.commandPool = menu->pool;
    cmd_info.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cmd_info.commandBufferCount = 1;
    if (device->p_vkAllocateCommandBuffers( device->host.device, &cmd_info, &menu->upload ) ||
        device->p_vkAllocateCommandBuffers( device->host.device, &cmd_info, &menu->cursor_upload ) ||
        device->p_vkAllocateCommandBuffers( device->host.device, &cmd_info, &menu->bar_upload ) ||
        nx_menu_record_image_upload( device, menu->upload, menu->staging, menu->texture,
                                     swapchain->nx_extent.width, swapchain->nx_extent.height ) ||
        nx_menu_record_image_upload( device, menu->cursor_upload, menu->cursor_staging, menu->cursor_texture, 12, 19 ) ||
        device->p_vkCreateFence( device->host.device, &fence_info, NULL, &menu->upload_fence ))
        goto failed;
    for (i = 0; i < osk->count; i++)
    {
        VkFramebufferCreateInfo framebuffer_info = {.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};

        view_info.image = osk->images[i];
        view_info.format = swapchain->nx_format;
        if (device->p_vkCreateImageView( device->host.device, &view_info, NULL, &menu->views[i] )) goto failed;
        framebuffer_info.renderPass = menu->pass;
        framebuffer_info.attachmentCount = 1;
        framebuffer_info.pAttachments = &menu->views[i];
        framebuffer_info.width = swapchain->nx_extent.width;
        framebuffer_info.height = swapchain->nx_extent.height;
        framebuffer_info.layers = 1;
        if (device->p_vkCreateFramebuffer( device->host.device, &framebuffer_info, NULL, &menu->framebuffers[i] ) ||
            device->p_vkCreateSemaphore( device->host.device, &semaphore_info, NULL, &menu->done[i] ) ||
            device->p_vkCreateFence( device->host.device, &fence_sig, NULL, &menu->draw_fences[i] ) ||
            device->p_vkAllocateCommandBuffers( device->host.device, &cmd_info, &menu->draws[i] ))
            goto failed;
    }
    menu->ready = TRUE;
    nx_vk_trace( "[NXVK] settings menu drawn by the GPU over %u images", osk->count );
    return TRUE;

failed:
    nx_vk_trace( "[NXVK] settings menu: the GPU cannot draw it; it is copied over the frame instead" );
    nx_menu_release( device, osk );
    menu->failed = TRUE;
    return FALSE;
}

/* The staging buffer and the uploads are free to be used again. */
static void nx_menu_uploaded( struct vulkan_device *device, struct nx_menu_gpu *menu )
{
    if (!menu->uploading) return;
    device->p_vkWaitForFences( device->host.device, 1, &menu->upload_fence, VK_TRUE, 1000000000ull );
    device->p_vkResetFences( device->host.device, 1, &menu->upload_fence );
    menu->uploading = FALSE;
}

/* frame is the menu's, or the hotbar's: what want says is over the image. */
static BOOL nx_menu_present( struct vulkan_queue *queue, VkPresentInfoKHR *present_info, struct swapchain *swapchain,
                             const struct nx_menu_draw_state *want, const struct wine_nx_osk_frame *frame, struct mempool *pool )
{
    struct vulkan_device *device = queue->device;
    VkSubmitInfo submits[2] = {{.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO}, {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO}};
    VkCommandBuffer uploads[2];
    struct nx_menu_gpu *menu;
    VkPipelineStageFlags *stages;
    uint32_t index, i, count = 0, upload_count = 0;
    BOOL cursor = FALSE;

    if (!nx_menu_prepare( device, swapchain, queue->info.queueFamilyIndex )) return FALSE;
    menu = &swapchain->nx_osk->menu;
    index = present_info->pImageIndices[0];
    if (index >= swapchain->nx_osk->count) return FALSE;
    if (device->p_vkWaitForFences( device->host.device, 1, &menu->draw_fences[index], VK_TRUE, 1000000000ull ))
        return FALSE;
    if (memcmp( &menu->draw_state[index], want, sizeof(*want) ))
    {
        memset( &menu->draw_state[index], 0, sizeof(*want) );
        if (nx_menu_record( device, swapchain, menu, index, want )) return FALSE;
        menu->draw_state[index] = *want;
    }
    if ((want->mode & NX_DRAW_MENU) && menu->generation != frame->generation)
    {
        nx_menu_uploaded( device, menu );
        menu->bar_generation = 0;
        if (!(menu->generation = wine_nx_osk_copy( swapchain->nx_extent.width, swapchain->nx_extent.height,
                                                   menu->pixels, swapchain->nx_extent.width * 4, 0 )))
            return FALSE;
        uploads[upload_count++] = menu->upload;
    }
    if ((want->mode & NX_DRAW_BAR) && menu->bar_generation != frame->generation)
    {
        nx_menu_uploaded( device, menu );
        menu->generation = 0;
        if (!(menu->bar_generation = wine_nx_hotbar_copy( swapchain->nx_extent.width, swapchain->nx_extent.height,
                                                          menu->pixels, frame->width * 4, 0 )))
            return FALSE;
        if (menu->bar_width != frame->width || menu->bar_height != frame->height)
        {
            menu->bar_width = menu->bar_height = 0;
            if (nx_menu_record_image_upload( device, menu->bar_upload, menu->staging, menu->texture, frame->width,
                                             frame->height ))
            {
                menu->bar_generation = 0;
                return FALSE;
            }
            menu->bar_width = frame->width;
            menu->bar_height = frame->height;
        }
        uploads[upload_count++] = menu->bar_upload;
    }
    if ((want->mode & NX_DRAW_CURSOR) && !menu->cursor_uploaded)
    {
        nx_menu_uploaded( device, menu );
        uploads[upload_count++] = menu->cursor_upload;
        cursor = TRUE;
    }
    if (upload_count)
    {
        submits[count].commandBufferCount = upload_count;
        submits[count].pCommandBuffers = uploads;
        count++;
    }
    if (!(stages = mem_alloc( pool, sizeof(*stages) * (present_info->waitSemaphoreCount + 1) )))
    {
        if (upload_count) menu->generation = menu->bar_generation = 0;
        return FALSE;
    }
    for (i = 0; i < present_info->waitSemaphoreCount; i++) stages[i] = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    submits[count].waitSemaphoreCount = present_info->waitSemaphoreCount;
    submits[count].pWaitSemaphores = present_info->pWaitSemaphores;
    submits[count].pWaitDstStageMask = stages;
    submits[count].commandBufferCount = 1;
    submits[count].pCommandBuffers = &menu->draws[index];
    submits[count].signalSemaphoreCount = 1;
    submits[count].pSignalSemaphores = &menu->done[index];
    count++;
    if (upload_count)
    {
        if (device->p_vkQueueSubmit( queue->host.queue, 1, &submits[0], menu->upload_fence ))
        {
            menu->generation = menu->bar_generation = 0;
            return FALSE;
        }
        menu->uploading = TRUE;
        if (cursor) menu->cursor_uploaded = TRUE;
        if (device->p_vkResetFences( device->host.device, 1, &menu->draw_fences[index] ) ||
            device->p_vkQueueSubmit( queue->host.queue, 1, &submits[1], menu->draw_fences[index] ))
        {
            menu->failed = TRUE;
            return FALSE;
        }
    }
    else if (device->p_vkResetFences( device->host.device, 1, &menu->draw_fences[index] ) ||
             device->p_vkQueueSubmit( queue->host.queue, 1, &submits[0], menu->draw_fences[index] ))
    {
        menu->failed = TRUE;
        return FALSE;
    }
    present_info->waitSemaphoreCount = 1;
    present_info->pWaitSemaphores = &menu->done[index];
    return TRUE;
}

/* The keyboard over the image this present shows, when it is up. The present
 * then waits for the copy, which waits for what the present waited for. */
static void nx_osk_present( struct vulkan_queue *queue, VkPresentInfoKHR *present_info,
                            const VkSwapchainKHR *client_swapchains, struct mempool *pool )
{
    struct vulkan_device *device = queue->device;
    VkSubmitInfo submit = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO};
    struct wine_nx_osk_frame frame = {0};
    struct nx_osk_image *per;
    struct swapchain *swapchain;
    VkPipelineStageFlags *stages;
    uint32_t index, i;
    BOOL overlay_visible, has_frame = FALSE;
    struct nx_menu_draw_state want = {0};
    int cx, cy, cvis = 0;

    if (present_info->swapchainCount != 1) return;
    swapchain = swapchain_from_handle( client_swapchains[0] );
    if (!swapchain->nx_osk_usable) return;
    overlay_visible = wine_nx_osk_visible() || wine_nx_osk_map_visible();
    if (overlay_visible)
        has_frame = wine_nx_osk_frame( swapchain->nx_extent.width, swapchain->nx_extent.height, &frame );
    if (has_frame && wine_nx_osk_translucent && wine_nx_osk_translucent() &&
        !frame.x && !frame.y && frame.width == (int)swapchain->nx_extent.width &&
        frame.height == (int)swapchain->nx_extent.height)
    {
        want.mode = NX_DRAW_MENU;
    }
    else if (!overlay_visible)
    {
        const int width = swapchain->nx_extent.width, height = swapchain->nx_extent.height;

        if (swapchain->nx_menu_drawable && wine_nx_hotbar_frame( width, height, &frame ) && frame.width > 0 && frame.height > 0 &&
            frame.x >= 0 && frame.y >= 0 && frame.x + frame.width <= width && frame.y + frame.height <= height)
        {
            want.mode |= NX_DRAW_BAR;
            want.bx = frame.x;
            want.by = frame.y;
            want.bw = frame.width;
            want.bh = frame.height;
        }
        if (wine_nx_cursor_state && wine_nx_cursor_bitmap && wine_nx_cursor_state( &cx, &cy, &cvis ) && cvis)
        {
            want.mode |= NX_DRAW_CURSOR;
            want.cw = width > 1280 ? (12 * width + 640) / 1280 : 12;
            want.ch = height > 720 ? (19 * height + 360) / 720 : 19;
            want.cx = cx * width / 1280;
            want.cy = cy * height / 720;
        }
    }
    if (swapchain->nx_menu_drawable && want.mode)
    {
        if (nx_menu_present( queue, present_info, swapchain, &want, &frame, pool )) return;
    }
    else if (overlay_visible && swapchain->nx_osk && swapchain->nx_osk->menu.ready)
    {
        device->p_vkQueueWaitIdle( queue->host.queue );
        nx_menu_release( device, swapchain->nx_osk );
    }
    if (!has_frame) return;
    /* A see-through keyboard only the blended way can show: it is whole from
     * the next frame on. */
    if (wine_nx_osk_opaque && wine_nx_osk_opaque()) return;
    if (frame.x < 0 || frame.y < 0 || frame.x + frame.width > (int)swapchain->nx_extent.width ||
        frame.y + frame.height > (int)swapchain->nx_extent.height)
        return;
    if (!nx_osk_prepare( device, swapchain, queue->info.queueFamilyIndex, &frame )) return;
    index = present_info->pImageIndices[0];
    if (index >= swapchain->nx_osk->count) return;
    per = &swapchain->nx_osk->per[index];
    if (per->generation != frame.generation &&
        !(per->generation = wine_nx_osk_copy( swapchain->nx_extent.width, swapchain->nx_extent.height, per->pixels,
                                              frame.width * 4, swapchain->nx_format == VK_FORMAT_R8G8B8A8_UNORM ||
                                                               swapchain->nx_format == VK_FORMAT_R8G8B8A8_SRGB )))
        return;  /* hidden meanwhile */

    if (!(stages = mem_alloc( pool, sizeof(*stages) * (present_info->waitSemaphoreCount + 1) ))) return;
    for (i = 0; i < present_info->waitSemaphoreCount; i++) stages[i] = VK_PIPELINE_STAGE_TRANSFER_BIT;
    submit.waitSemaphoreCount = present_info->waitSemaphoreCount;
    submit.pWaitSemaphores = present_info->pWaitSemaphores;
    submit.pWaitDstStageMask = stages;
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &per->cmd;
    submit.signalSemaphoreCount = 1;
    submit.pSignalSemaphores = &per->done;
    if (device->p_vkQueueSubmit( queue->host.queue, 1, &submit, VK_NULL_HANDLE )) return;
    present_info->waitSemaphoreCount = 1;
    present_info->pWaitSemaphores = &per->done;
}

#include "winnx_aa.h"

/* Scanlines and the screen's edges, a vignette and round corners
 * (horizon-wine/source/scanlines.h), over the image this present shows. Drawn over a finished picture, so they need nothing but the image
 * itself: a command buffer for each, recorded once and again when the setting
 * changes, and a semaphore, which is free again when the image comes back.
 *
 * Film grain is not as strong everywhere, so its shader has to see the picture:
 * that is copied, and written again with both. Its noise is another one in each
 * picture: an image has several command buffers then, and they take turns. */
#define NX_GRAIN_TURNS 8

struct nx_scan_image
{
    VkImage image;
    VkImageView view;
    VkFramebuffer framebuffer;
    VkCommandBuffer cmds[NX_GRAIN_TURNS];
    VkSemaphore done;
};

struct nx_scan_overlay
{
    uint32_t count, family;
    int setting, grain, edges;  /* what the command buffers draw */
    unsigned int turn;
    BOOL ready, failed;
    struct nx_aa_texture copy;  /* with grain: the picture, and the shader's way to it */
    VkDescriptorSetLayout set_layout;
    VkDescriptorPool sets;
    VkDescriptorSet set;
    VkCommandPool pool;
    VkRenderPass pass;
    VkPipelineLayout layout;
    VkPipeline pipeline;
    struct nx_scan_image *per;
};

/* Nothing uses it any more. It stays, empty. */
static void nx_scan_release( struct vulkan_device *device, struct nx_scan_overlay *scan )
{
    uint32_t i;

    for (i = 0; scan->per && i < scan->count; i++)
    {
        device->p_vkDestroySemaphore( device->host.device, scan->per[i].done, NULL );
        device->p_vkDestroyFramebuffer( device->host.device, scan->per[i].framebuffer, NULL );
        device->p_vkDestroyImageView( device->host.device, scan->per[i].view, NULL );
    }
    free( scan->per );
    device->p_vkDestroyPipeline( device->host.device, scan->pipeline, NULL );
    device->p_vkDestroyPipelineLayout( device->host.device, scan->layout, NULL );
    device->p_vkDestroyRenderPass( device->host.device, scan->pass, NULL );
    device->p_vkDestroyDescriptorPool( device->host.device, scan->sets, NULL );
    device->p_vkDestroyDescriptorSetLayout( device->host.device, scan->set_layout, NULL );
    device->p_vkDestroyImageView( device->host.device, scan->copy.view, NULL );
    device->p_vkDestroyImage( device->host.device, scan->copy.image, NULL );
    device->p_vkFreeMemory( device->host.device, scan->copy.memory, NULL );
    if (scan->pool) device->p_vkDestroyCommandPool( device->host.device, scan->pool, NULL );
    memset( scan, 0, sizeof(*scan) );
}

static void nx_scan_free( struct vulkan_device *device, struct nx_scan_overlay *scan )
{
    nx_scan_release( device, scan );
    free( scan );
}

static BOOL nx_scan_pipeline( struct vulkan_device *device, struct swapchain *swapchain, struct nx_scan_overlay *scan )
{
    VkPipelineShaderStageCreateInfo stages[2] = {{0}, {0}};
    VkPipelineVertexInputStateCreateInfo vertex = {.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo assembly = {.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    VkPipelineViewportStateCreateInfo viewport_state = {.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    VkPipelineRasterizationStateCreateInfo raster = {.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    VkPipelineMultisampleStateCreateInfo multisample = {.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    VkPipelineColorBlendAttachmentState blend = {0};
    VkPipelineColorBlendStateCreateInfo blend_state = {.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    VkGraphicsPipelineCreateInfo info = {.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    VkViewport viewport = {0};
    VkRect2D scissor = {{0, 0}, swapchain->nx_extent};
    VkShaderModule vert = VK_NULL_HANDLE, frag = VK_NULL_HANDLE;
    VkResult res = VK_ERROR_UNKNOWN;

    if (!nx_menu_shader( device, nx_menu_vert_spv, sizeof(nx_menu_vert_spv), &vert ) &&
        !(scan->grain ? nx_menu_shader( device, film_grain_frag_spv, sizeof(film_grain_frag_spv), &frag )
                      : nx_menu_shader( device, scanlines_frag_spv, sizeof(scanlines_frag_spv), &frag )))
    {
        stages[0].sType = stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
        stages[0].module = vert;
        stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
        stages[1].module = frag;
        stages[0].pName = stages[1].pName = "main";
        assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        viewport.width = (float)swapchain->nx_extent.width;
        viewport.height = (float)swapchain->nx_extent.height;
        viewport.maxDepth = 1.0f;
        viewport_state.viewportCount = viewport_state.scissorCount = 1;
        viewport_state.pViewports = &viewport;
        viewport_state.pScissors = &scissor;
        raster.polygonMode = VK_POLYGON_MODE_FILL;
        raster.cullMode = VK_CULL_MODE_NONE;
        raster.lineWidth = 1.0f;
        multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
        /* 2 * the shader's * the picture's; its alpha is left alone. With grain it is all in the shader. */
        blend.blendEnable = !scan->grain;
        blend.srcColorBlendFactor = VK_BLEND_FACTOR_DST_COLOR;
        blend.dstColorBlendFactor = VK_BLEND_FACTOR_SRC_COLOR;
        blend.colorBlendOp = blend.alphaBlendOp = VK_BLEND_OP_ADD;
        blend.srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
        blend.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        blend.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT;
        blend_state.attachmentCount = 1;
        blend_state.pAttachments = &blend;
        info.stageCount = 2;
        info.pStages = stages;
        info.pVertexInputState = &vertex;
        info.pInputAssemblyState = &assembly;
        info.pViewportState = &viewport_state;
        info.pRasterizationState = &raster;
        info.pMultisampleState = &multisample;
        info.pColorBlendState = &blend_state;
        info.layout = scan->layout;
        info.renderPass = scan->pass;
        res = device->p_vkCreateGraphicsPipelines( device->host.device, VK_NULL_HANDLE, 1, &info, NULL, &scan->pipeline );
    }
    device->p_vkDestroyShaderModule( device->host.device, vert, NULL );
    device->p_vkDestroyShaderModule( device->host.device, frag, NULL );
    return !res;
}

/* The picture's copy, and what the shader reads it by. */
static BOOL nx_scan_copy( struct vulkan_device *device, struct swapchain *swapchain, struct nx_scan_overlay *scan )
{
    VkDescriptorSetLayoutBinding binding = {0};
    VkDescriptorSetLayoutCreateInfo layout_info = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    VkDescriptorPoolSize size = {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1};
    VkDescriptorPoolCreateInfo pool_info = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    VkDescriptorSetAllocateInfo set_info = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    VkDescriptorImageInfo image = {0};
    VkWriteDescriptorSet write = {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};

    binding.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    binding.descriptorCount = 1;
    binding.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    layout_info.bindingCount = 1;
    layout_info.pBindings = &binding;
    pool_info.maxSets = 1;
    pool_info.poolSizeCount = 1;
    pool_info.pPoolSizes = &size;
    if (nx_aa_texture( device, nx_aa_plain( swapchain->nx_format ), swapchain->nx_extent.width, swapchain->nx_extent.height,
                       VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, 0, &scan->copy ) ||
        device->p_vkCreateDescriptorSetLayout( device->host.device, &layout_info, NULL, &scan->set_layout ) ||
        device->p_vkCreateDescriptorPool( device->host.device, &pool_info, NULL, &scan->sets ))
        return FALSE;
    set_info.descriptorPool = scan->sets;
    set_info.descriptorSetCount = 1;
    set_info.pSetLayouts = &scan->set_layout;
    if (device->p_vkAllocateDescriptorSets( device->host.device, &set_info, &scan->set )) return FALSE;
    image.imageView = scan->copy.view;
    image.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    write.dstSet = scan->set;
    write.descriptorCount = 1;
    write.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    write.pImageInfo = &image;
    device->p_vkUpdateDescriptorSets( device->host.device, 1, &write, 0, NULL );
    return TRUE;
}

static BOOL nx_scan_make( struct vulkan_device *device, struct swapchain *swapchain, struct nx_scan_overlay *scan,
                          uint32_t family, int grain )
{
    VkCommandPoolCreateInfo pool_info = {.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    VkAttachmentDescription attachment = {0};
    VkAttachmentReference reference = {0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkSubpassDescription subpass = {0};
    VkSubpassDependency dependencies[2] = {{0}, {0}};
    VkRenderPassCreateInfo pass_info = {.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    VkPushConstantRange range = {VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(struct scanlines)};
    VkPipelineLayoutCreateInfo layout_info = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    VkCommandBufferAllocateInfo cmd_info = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    VkSemaphoreCreateInfo semaphore_info = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    VkImageViewCreateInfo view_info = {.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    VkFramebufferCreateInfo framebuffer_info = {.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    VkImage *images = NULL;
    BOOL ret = FALSE;
    uint32_t i;

    scan->family = family;
    scan->grain = grain;
    pool_info.queueFamilyIndex = family;
    pool_info.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    attachment.format = swapchain->nx_format;
    attachment.samples = VK_SAMPLE_COUNT_1_BIT;
    attachment.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    attachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    attachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    attachment.initialLayout = attachment.finalLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 1;
    subpass.pColorAttachments = &reference;
    dependencies[0].srcSubpass = VK_SUBPASS_EXTERNAL;
    dependencies[0].srcStageMask = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    dependencies[0].dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dependencies[0].srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
    dependencies[0].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    dependencies[1].dstSubpass = VK_SUBPASS_EXTERNAL;
    dependencies[1].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dependencies[1].dstStageMask = VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT;
    dependencies[1].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    pass_info.attachmentCount = 1;
    pass_info.pAttachments = &attachment;
    pass_info.subpassCount = 1;
    pass_info.pSubpasses = &subpass;
    pass_info.dependencyCount = 2;
    pass_info.pDependencies = dependencies;
    layout_info.pushConstantRangeCount = 1;
    layout_info.pPushConstantRanges = &range;
    if (grain)
    {
        if (!nx_scan_copy( device, swapchain, scan )) return FALSE;
        layout_info.setLayoutCount = 1;
        layout_info.pSetLayouts = &scan->set_layout;
    }
    if (device->p_vkCreateCommandPool( device->host.device, &pool_info, NULL, &scan->pool ) ||
        device->p_vkCreateRenderPass( device->host.device, &pass_info, NULL, &scan->pass ) ||
        device->p_vkCreatePipelineLayout( device->host.device, &layout_info, NULL, &scan->layout ) ||
        !nx_scan_pipeline( device, swapchain, scan ) ||
        device->p_vkGetSwapchainImagesKHR( device->host.device, swapchain->obj.host.swapchain, &scan->count, NULL ) ||
        !(images = calloc( scan->count, sizeof(*images) )) || !(scan->per = calloc( scan->count, sizeof(*scan->per) )) ||
        device->p_vkGetSwapchainImagesKHR( device->host.device, swapchain->obj.host.swapchain, &scan->count, images ))
        goto done;
    cmd_info.commandPool = scan->pool;
    cmd_info.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cmd_info.commandBufferCount = grain ? NX_GRAIN_TURNS : 1;
    view_info.viewType = VK_IMAGE_VIEW_TYPE_2D;
    view_info.format = swapchain->nx_format;
    view_info.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    view_info.subresourceRange.levelCount = view_info.subresourceRange.layerCount = 1;
    framebuffer_info.renderPass = scan->pass;
    framebuffer_info.attachmentCount = 1;
    framebuffer_info.width = swapchain->nx_extent.width;
    framebuffer_info.height = swapchain->nx_extent.height;
    framebuffer_info.layers = 1;
    for (i = 0; i < scan->count; i++)
    {
        view_info.image = scan->per[i].image = images[i];
        framebuffer_info.pAttachments = &scan->per[i].view;
        if (device->p_vkCreateImageView( device->host.device, &view_info, NULL, &scan->per[i].view ) ||
            device->p_vkCreateFramebuffer( device->host.device, &framebuffer_info, NULL, &scan->per[i].framebuffer ) ||
            device->p_vkCreateSemaphore( device->host.device, &semaphore_info, NULL, &scan->per[i].done ) ||
            device->p_vkAllocateCommandBuffers( device->host.device, &cmd_info, scan->per[i].cmds ))
            goto done;
    }
    ret = TRUE;
done:
    free( images );
    return ret;
}

/* The picture into the copy, from where the shader reads it. The copy is the
 * same for each image: the frame before is done with it first. */
static void nx_scan_record_copy( struct vulkan_device *device, struct swapchain *swapchain, struct nx_scan_overlay *scan,
                                 VkImage image, VkCommandBuffer cmd )
{
    VkImageCopy region = {0};

    region.srcSubresource.aspectMask = region.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    region.srcSubresource.layerCount = region.dstSubresource.layerCount = 1;
    region.extent.width = swapchain->nx_extent.width;
    region.extent.height = swapchain->nx_extent.height;
    region.extent.depth = 1;
    nx_aa_barrier( device, cmd, image, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_MEMORY_WRITE_BIT,
                   VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT,
                   VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL );
    nx_aa_barrier( device, cmd, scan->copy.image, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, VK_IMAGE_LAYOUT_UNDEFINED,
                   VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL );
    device->p_vkCmdCopyImage( cmd, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, scan->copy.image,
                              VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region );
    nx_aa_barrier( device, cmd, scan->copy.image, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                   VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT,
                   VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL );
    nx_aa_barrier( device, cmd, image, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                   VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
                   VK_IMAGE_LAYOUT_PRESENT_SRC_KHR );
}

static BOOL nx_scan_record( struct vulkan_device *device, struct swapchain *swapchain, struct nx_scan_overlay *scan,
                            struct scanlines lines )
{
    VkCommandBufferBeginInfo begin = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    VkRenderPassBeginInfo pass = {.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    uint32_t i;

    begin.flags = VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT;
    pass.renderPass = scan->pass;
    pass.renderArea.extent = swapchain->nx_extent;
    for (i = 0; i < scan->count * (scan->grain ? NX_GRAIN_TURNS : 1); i++)
    {
        const struct nx_scan_image *per = &scan->per[i % scan->count];
        const VkCommandBuffer cmd = per->cmds[i / scan->count];

        if (device->p_vkBeginCommandBuffer( cmd, &begin )) return FALSE;
        if (scan->grain)
        {
            film_grain_for( scan->grain, i, &lines );
            nx_scan_record_copy( device, swapchain, scan, per->image, cmd );
        }
        pass.framebuffer = per->framebuffer;
        device->p_vkCmdBeginRenderPass( cmd, &pass, VK_SUBPASS_CONTENTS_INLINE );
        device->p_vkCmdBindPipeline( cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, scan->pipeline );
        if (scan->grain)
            device->p_vkCmdBindDescriptorSets( cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, scan->layout, 0, 1, &scan->set, 0, NULL );
        device->p_vkCmdPushConstants( cmd, scan->layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(lines), &lines );
        device->p_vkCmdDraw( cmd, 3, 1, 0, 0 );
        device->p_vkCmdEndRenderPass( cmd );
        if (device->p_vkEndCommandBuffer( cmd )) return FALSE;
    }
    return TRUE;
}

/* The present then waits for the lines and the grain, which wait for what it waited for. */
static void nx_scan_present( struct vulkan_queue *queue, VkPresentInfoKHR *present_info,
                             const VkSwapchainKHR *client_swapchains, struct mempool *pool )
{
    const int setting = __atomic_load_n( &wine_nx_scanlines, __ATOMIC_RELAXED );
    int grain = __atomic_load_n( &wine_nx_film_grain, __ATOMIC_RELAXED );
    const int vignette = __atomic_load_n( &wine_nx_vignette, __ATOMIC_RELAXED );
    const int corners = __atomic_load_n( &wine_nx_round_corners, __ATOMIC_RELAXED ), edges = vignette | corners << 4;
    struct vulkan_device *device = queue->device;
    const uint32_t family = queue->info.queueFamilyIndex;
    VkSubmitInfo submit = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO};
    VkPipelineStageFlags *stages;
    struct swapchain *swapchain;
    struct nx_scan_overlay *scan;
    struct scanlines lines;
    uint32_t index, i;
    BOOL light;

    if ((!setting && !grain && !edges) || present_info->swapchainCount != 1) return;
    swapchain = swapchain_from_handle( client_swapchains[0] );
    if (!swapchain->nx_menu_drawable) return;
    if (!swapchain->nx_readable) grain = 0;
    light = swapchain->nx_format != nx_aa_plain( swapchain->nx_format );
    /* with grain the lines too go over what is stored */
    if (!scanlines_for( setting, swapchain->nx_extent.height, light && !grain, &lines ) && !grain && !edges) return;
    screen_edges_for( vignette, corners, swapchain->nx_extent.width, swapchain->nx_extent.height, &lines );
    lines.linear = light;
    if (!swapchain->nx_scan && !(swapchain->nx_scan = calloc( 1, sizeof(*swapchain->nx_scan) ))) return;
    scan = swapchain->nx_scan;
    if (scan->failed) return;
    if (!scan->ready || scan->family != family || scan->setting != setting || scan->grain != grain ||
        scan->edges != edges)
    {
        BOOL good = TRUE;

        if (scan->ready) nx_overlay_wait_idle( device, swapchain );
        if (!scan->ready || scan->family != family || !scan->grain != !grain)
        {
            nx_scan_release( device, scan );
            good = nx_scan_make( device, swapchain, scan, family, grain );
        }
        scan->grain = grain;
        if (!good || !nx_scan_record( device, swapchain, scan, lines ))
        {
            nx_vk_trace( "[NXVK] scanlines, film grain and the screen's edges: they could not be set up, the picture stays without" );
            nx_scan_release( device, scan );
            scan->failed = TRUE;
            return;
        }
        scan->ready = TRUE;
        scan->setting = setting;
        scan->edges = edges;
        if (setting)
            nx_vk_trace( "[NXVK] scanlines over the finished picture, %ux%u: a dark line every %d, %d %% as bright",
                         swapchain->nx_extent.width, swapchain->nx_extent.height, (int)lines.period,
                         (int)(lines.dark * 100.0f + 0.5f) );
        if (grain)
            nx_vk_trace( "[NXVK] film grain over the finished picture, %ux%u, strength %d", swapchain->nx_extent.width,
                         swapchain->nx_extent.height, grain );
        if (edges)
            nx_vk_trace( "[NXVK] vignette of %d pixels and corners of %d over the finished picture, %ux%u",
                         (int)lines.reach, (int)lines.radius, swapchain->nx_extent.width, swapchain->nx_extent.height );
    }
    index = present_info->pImageIndices[0];
    if (index >= scan->count) return;
    if (!(stages = mem_alloc( pool, sizeof(*stages) * (present_info->waitSemaphoreCount + 1) ))) return;
    for (i = 0; i < present_info->waitSemaphoreCount; i++)
        stages[i] = grain ? VK_PIPELINE_STAGE_ALL_COMMANDS_BIT : VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    submit.waitSemaphoreCount = present_info->waitSemaphoreCount;
    submit.pWaitSemaphores = present_info->pWaitSemaphores;
    submit.pWaitDstStageMask = stages;
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &scan->per[index].cmds[grain ? scan->turn++ % NX_GRAIN_TURNS : 0];
    submit.signalSemaphoreCount = 1;
    submit.pSignalSemaphores = &scan->per[index].done;
    if (device->p_vkQueueSubmit( queue->host.queue, 1, &submit, VK_NULL_HANDLE )) return;
    present_info->waitSemaphoreCount = 1;
    present_info->pWaitSemaphores = &scan->per[index].done;
}

/* The finger's magnifier (horizon-wine/source/touch_loupe.h): while the runtime
 * says it is up, the part of the image around the finger is enlarged into an
 * image of its own and copied back above the finger, with a border and a
 * crosshair on the finger's place, both made of regions of a buffer of two lines
 * of pixels. It runs before the keyboard. The finger moves between presents, so
 * an image's command buffer is recorded again for each present, after its fence
 * says the last one is done. */
#define NX_LOUPE_FENCE_WAIT_NS 100000000ull
#define NX_LOUPE_BORDER_COLOR 0xffffffffu  /* both are the same with red and blue swapped */
#define NX_LOUPE_CROSS_COLOR  0xffff00ffu
#define NX_LOUPE_CROSS_GAP    4            /* from the finger's place to the crosshair's arms */
#define NX_LOUPE_CROSS_ARM    14
#define NX_LOUPE_CROSS_WIDTH  2
#define NX_LOUPE_MAX_REGIONS  8

/* A memory type of the types allowed that has all of the wanted flags, or else
 * any of them; props->memoryTypeCount when none is allowed. */
static uint32_t nx_loupe_memory_type( const VkPhysicalDeviceMemoryProperties *props, uint32_t allowed,
                                     VkMemoryPropertyFlags wanted )
{
    uint32_t t, any = props->memoryTypeCount;

    for (t = 0; t < props->memoryTypeCount; t++)
    {
        if (!(allowed & (1u << t))) continue;
        if ((props->memoryTypes[t].propertyFlags & wanted) == wanted) return t;
        if (any == props->memoryTypeCount) any = t;
    }
    return any;
}

static VkImageMemoryBarrier nx_loupe_barrier( VkImage image, VkImageLayout old_layout, VkImageLayout new_layout,
                                             VkAccessFlags src_access, VkAccessFlags dst_access )
{
    VkImageMemoryBarrier barrier = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};

    barrier.oldLayout = old_layout;
    barrier.newLayout = new_layout;
    barrier.srcAccessMask = src_access;
    barrier.dstAccessMask = dst_access;
    barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = image;
    barrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    barrier.subresourceRange.levelCount = barrier.subresourceRange.layerCount = 1;
    return barrier;
}

struct nx_loupe_image
{
    VkCommandBuffer cmd;
    VkSemaphore done;
    VkFence fence;
};

struct nx_loupe_overlay
{
    uint32_t count, family;
    VkImage *images;
    struct nx_loupe_image *per;
    VkCommandPool pool;
    VkImage image;               /* the enlarged part, as large as it is shown */
    VkDeviceMemory memory;
    VkBuffer buffer;             /* the border's line of pixels, then the crosshair's */
    VkDeviceMemory buffer_memory;
    BOOL failed;
};

static void nx_loupe_release( struct vulkan_device *device, struct nx_loupe_overlay *loupe )
{
    uint32_t i;

    for (i = 0; loupe->per && i < loupe->count; i++)
    {
        device->p_vkDestroySemaphore( device->host.device, loupe->per[i].done, NULL );
        device->p_vkDestroyFence( device->host.device, loupe->per[i].fence, NULL );
    }
    if (loupe->pool) device->p_vkDestroyCommandPool( device->host.device, loupe->pool, NULL );
    device->p_vkDestroyImage( device->host.device, loupe->image, NULL );
    device->p_vkFreeMemory( device->host.device, loupe->memory, NULL );
    device->p_vkDestroyBuffer( device->host.device, loupe->buffer, NULL );
    device->p_vkFreeMemory( device->host.device, loupe->buffer_memory, NULL );
    loupe->pool = VK_NULL_HANDLE;
    loupe->image = VK_NULL_HANDLE;
    loupe->memory = VK_NULL_HANDLE;
    loupe->buffer = VK_NULL_HANDLE;
    loupe->buffer_memory = VK_NULL_HANDLE;
    if (loupe->per) memset( loupe->per, 0, loupe->count * sizeof(*loupe->per) );
}

static void nx_loupe_free( struct vulkan_device *device, struct nx_loupe_overlay *loupe )
{
    nx_loupe_release( device, loupe );
    free( loupe->per );
    free( loupe->images );
    free( loupe );
}

/* The enlarged image and the buffer of lines, and a command buffer, semaphore
 * and fence per swapchain image, made again when the present's queue family
 * changes. */
static BOOL nx_loupe_prepare( struct vulkan_device *device, struct swapchain *swapchain, uint32_t family )
{
    struct vulkan_physical_device *physical_device = device->physical_device;
    struct nx_loupe_overlay *loupe = swapchain->nx_loupe;
    VkPhysicalDeviceMemoryProperties props;
    VkImageCreateInfo image_info = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    VkBufferCreateInfo buffer_info = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    VkMemoryAllocateInfo alloc = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    VkCommandPoolCreateInfo pool_info = {.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    VkMemoryRequirements req;
    uint32_t *pixels, i;
    void *mapped;

    if (!loupe)
    {
        if (!(loupe = swapchain->nx_loupe = calloc( 1, sizeof(*loupe) ))) return FALSE;
        if (device->p_vkGetSwapchainImagesKHR( device->host.device, swapchain->obj.host.swapchain, &loupe->count, NULL ) ||
            !(loupe->images = calloc( loupe->count, sizeof(*loupe->images) )) ||
            !(loupe->per = calloc( loupe->count, sizeof(*loupe->per) )) ||
            device->p_vkGetSwapchainImagesKHR( device->host.device, swapchain->obj.host.swapchain, &loupe->count, loupe->images ))
            loupe->failed = TRUE;
    }
    if (loupe->failed) return FALSE;
    if (loupe->pool && loupe->family == family) return TRUE;

    if (loupe->pool) nx_overlay_wait_idle( device, swapchain );
    nx_loupe_release( device, loupe );
    physical_device->instance->p_vkGetPhysicalDeviceMemoryProperties( physical_device->host.physical_device, &props );
    pool_info.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pool_info.queueFamilyIndex = family;
    if (device->p_vkCreateCommandPool( device->host.device, &pool_info, NULL, &loupe->pool )) goto failed;
    loupe->family = family;

    image_info.imageType = VK_IMAGE_TYPE_2D;
    image_info.format = swapchain->nx_format;
    image_info.extent.width = TOUCH_LOUPE_DST_W;
    image_info.extent.height = TOUCH_LOUPE_DST_H;
    image_info.extent.depth = 1;
    image_info.mipLevels = image_info.arrayLayers = 1;
    image_info.samples = VK_SAMPLE_COUNT_1_BIT;
    image_info.tiling = VK_IMAGE_TILING_OPTIMAL;
    image_info.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    image_info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    image_info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (device->p_vkCreateImage( device->host.device, &image_info, NULL, &loupe->image )) goto failed;
    device->p_vkGetImageMemoryRequirements( device->host.device, loupe->image, &req );
    alloc.allocationSize = req.size;
    alloc.memoryTypeIndex = nx_loupe_memory_type( &props, req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT );
    if (alloc.memoryTypeIndex == props.memoryTypeCount) goto failed;
    if (device->p_vkAllocateMemory( device->host.device, &alloc, NULL, &loupe->memory ) ||
        device->p_vkBindImageMemory( device->host.device, loupe->image, loupe->memory, 0 ))
        goto failed;

    buffer_info.size = 2 * TOUCH_LOUPE_DST_W * 4;
    buffer_info.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    if (device->p_vkCreateBuffer( device->host.device, &buffer_info, NULL, &loupe->buffer )) goto failed;
    device->p_vkGetBufferMemoryRequirements( device->host.device, loupe->buffer, &req );
    alloc.allocationSize = req.size;
    alloc.memoryTypeIndex = nx_loupe_memory_type( &props, req.memoryTypeBits,
                                                 VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT );
    if (alloc.memoryTypeIndex == props.memoryTypeCount) goto failed;
    if (device->p_vkAllocateMemory( device->host.device, &alloc, NULL, &loupe->buffer_memory ) ||
        device->p_vkBindBufferMemory( device->host.device, loupe->buffer, loupe->buffer_memory, 0 ) ||
        device->p_vkMapMemory( device->host.device, loupe->buffer_memory, 0, buffer_info.size, 0, &mapped ))
        goto failed;
    pixels = mapped;
    for (i = 0; i < TOUCH_LOUPE_DST_W; i++)
    {
        pixels[i] = NX_LOUPE_BORDER_COLOR;
        pixels[TOUCH_LOUPE_DST_W + i] = NX_LOUPE_CROSS_COLOR;
    }
    device->p_vkUnmapMemory( device->host.device, loupe->buffer_memory );

    for (i = 0; i < loupe->count; i++)
    {
        struct nx_loupe_image *per = &loupe->per[i];
        VkCommandBufferAllocateInfo cmd_info = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        VkSemaphoreCreateInfo semaphore_info = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        VkFenceCreateInfo fence_info = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};

        cmd_info.commandPool = loupe->pool;
        cmd_info.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        cmd_info.commandBufferCount = 1;
        fence_info.flags = VK_FENCE_CREATE_SIGNALED_BIT;
        if (device->p_vkAllocateCommandBuffers( device->host.device, &cmd_info, &per->cmd ) ||
            device->p_vkCreateSemaphore( device->host.device, &semaphore_info, NULL, &per->done ) ||
            device->p_vkCreateFence( device->host.device, &fence_info, NULL, &per->fence ))
            goto failed;
    }
    nx_vk_trace( "[NXVK] touch magnifier %dx%d on %u images", TOUCH_LOUPE_DST_W, TOUCH_LOUPE_DST_H, loupe->count );
    return TRUE;

failed:
    nx_vk_trace( "[NXVK] touch magnifier: could not set up its images" );
    nx_loupe_release( device, loupe );
    loupe->failed = TRUE;
    return FALSE;
}

/* One rectangle of a line of the buffer (0 the border's, 1 the crosshair's), cut
 * to the magnifier less inset pixels all round; none when nothing is left of it. */
static int nx_loupe_region( VkBufferImageCopy *out, const struct touch_loupe_rect *r, int line, int inset,
                            int x, int y, int width, int height )
{
    int left = r->dst_x + inset, top = r->dst_y + inset;
    int x1 = min( x + width, r->dst_x + r->dst_w - inset ), y1 = min( y + height, r->dst_y + r->dst_h - inset );

    x = max( x, left );
    y = max( y, top );
    if (x >= x1 || y >= y1) return 0;
    memset( out, 0, sizeof(*out) );
    out->bufferOffset = (VkDeviceSize)line * TOUCH_LOUPE_DST_W * 4;
    out->bufferRowLength = x1 - x;
    out->imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    out->imageSubresource.layerCount = 1;
    out->imageOffset.x = x;
    out->imageOffset.y = y;
    out->imageExtent.width = x1 - x;
    out->imageExtent.height = y1 - y;
    out->imageExtent.depth = 1;
    return 1;
}

/* The border and the crosshair: four arms around the finger's place, with a gap
 * in the middle so that the place itself stays in view. The regions of one
 * vkCmdCopyBufferToImage must not overlap, so the border's sides do not share
 * their corners and the arms stay inside the border. */
static int nx_loupe_regions( VkBufferImageCopy *out, const struct touch_loupe_rect *r )
{
    int cx = r->cross_x + r->zoom / 2, cy = r->cross_y + r->zoom / 2;
    const int gap = NX_LOUPE_CROSS_GAP, arm = NX_LOUPE_CROSS_ARM, w = NX_LOUPE_CROSS_WIDTH;
    int n = 0;

    n += nx_loupe_region( out + n, r, 0, 0, r->dst_x, r->dst_y, r->dst_w, 1 );
    n += nx_loupe_region( out + n, r, 0, 0, r->dst_x, r->dst_y + r->dst_h - 1, r->dst_w, 1 );
    n += nx_loupe_region( out + n, r, 0, 0, r->dst_x, r->dst_y + 1, 1, r->dst_h - 2 );
    n += nx_loupe_region( out + n, r, 0, 0, r->dst_x + r->dst_w - 1, r->dst_y + 1, 1, r->dst_h - 2 );
    n += nx_loupe_region( out + n, r, 1, 1, cx - gap - arm, cy - w / 2, arm, w );
    n += nx_loupe_region( out + n, r, 1, 1, cx + gap, cy - w / 2, arm, w );
    n += nx_loupe_region( out + n, r, 1, 1, cx - w / 2, cy - gap - arm, w, arm );
    n += nx_loupe_region( out + n, r, 1, 1, cx - w / 2, cy + gap, w, arm );
    return n;
}

static void nx_loupe_present( struct vulkan_queue *queue, VkPresentInfoKHR *present_info,
                              const VkSwapchainKHR *client_swapchains, struct mempool *pool )
{
    struct vulkan_device *device = queue->device;
    VkCommandBufferBeginInfo begin = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    VkSubmitInfo submit = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO};
    VkImageSubresourceLayers layers = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    VkBufferImageCopy regions[NX_LOUPE_MAX_REGIONS];
    struct touch_loupe_rect rect;
    struct nx_loupe_overlay *loupe;
    struct nx_loupe_image *per;
    struct swapchain *swapchain;
    VkPipelineStageFlags *stages;
    VkImageMemoryBarrier barriers[2];
    VkImageBlit blit = {0};
    VkImageCopy copy = {0};
    int x, y, screen_width, screen_height, zoom, count;
    uint32_t index, i;
    VkImage target;

    if (present_info->swapchainCount != 1) return;
    swapchain = swapchain_from_handle( client_swapchains[0] );
    if (!swapchain->nx_loupe_usable) return;
    if (!wine_nx_loupe_state( &x, &y, &screen_width, &screen_height, &zoom )) return;
    if (screen_width <= 0 || screen_height <= 0) return;
    /* The finger's place on the screen, in the swapchain's own pixels. */
    x = (int)((int64_t)x * swapchain->nx_extent.width / screen_width);
    y = (int)((int64_t)y * swapchain->nx_extent.height / screen_height);
    if (!touch_loupe_layout( swapchain->nx_extent.width, swapchain->nx_extent.height, x, y, zoom, &rect )) return;
    if (!nx_loupe_prepare( device, swapchain, queue->info.queueFamilyIndex )) return;
    loupe = swapchain->nx_loupe;
    index = present_info->pImageIndices[0];
    if (index >= loupe->count) return;
    per = &loupe->per[index];
    target = loupe->images[index];
    /* The image's last submit has finished long before the game gets it back. */
    if (device->p_vkWaitForFences( device->host.device, 1, &per->fence, VK_TRUE, NX_LOUPE_FENCE_WAIT_NS )) return;
    count = nx_loupe_regions( regions, &rect );

    if (device->p_vkResetCommandBuffer( per->cmd, 0 )) return;
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if (device->p_vkBeginCommandBuffer( per->cmd, &begin )) return;
    barriers[0] = nx_loupe_barrier( target, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                   VK_ACCESS_MEMORY_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT );
    barriers[1] = nx_loupe_barrier( loupe->image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                   0, VK_ACCESS_TRANSFER_WRITE_BIT );
    device->p_vkCmdPipelineBarrier( per->cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                    0, 0, NULL, 0, NULL, 2, barriers );

    blit.srcSubresource = blit.dstSubresource = layers;
    blit.srcOffsets[0].x = rect.src_x;
    blit.srcOffsets[0].y = rect.src_y;
    blit.srcOffsets[1].x = rect.src_x + rect.src_w;
    blit.srcOffsets[1].y = rect.src_y + rect.src_h;
    blit.srcOffsets[1].z = 1;
    blit.dstOffsets[1].x = rect.dst_w;
    blit.dstOffsets[1].y = rect.dst_h;
    blit.dstOffsets[1].z = 1;
    /* Nearest: the enlargement is a whole number of times, so the program's
     * pixels stay sharp. */
    device->p_vkCmdBlitImage( per->cmd, target, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, loupe->image,
                              VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, VK_FILTER_NEAREST );

    barriers[0] = nx_loupe_barrier( target, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                   VK_ACCESS_TRANSFER_READ_BIT, VK_ACCESS_TRANSFER_WRITE_BIT );
    barriers[1] = nx_loupe_barrier( loupe->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                   VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT );
    device->p_vkCmdPipelineBarrier( per->cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                    0, 0, NULL, 0, NULL, 2, barriers );

    copy.srcSubresource = copy.dstSubresource = layers;
    copy.dstOffset.x = rect.dst_x;
    copy.dstOffset.y = rect.dst_y;
    copy.extent.width = rect.dst_w;
    copy.extent.height = rect.dst_h;
    copy.extent.depth = 1;
    device->p_vkCmdCopyImage( per->cmd, loupe->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, target,
                              VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy );

    /* The border lies on the copy's own pixels, so the copy has to be done. */
    barriers[0] = nx_loupe_barrier( target, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                   VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_WRITE_BIT );
    device->p_vkCmdPipelineBarrier( per->cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                    0, 0, NULL, 0, NULL, 1, barriers );
    device->p_vkCmdCopyBufferToImage( per->cmd, loupe->buffer, target, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                      count, regions );

    barriers[0] = nx_loupe_barrier( target, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
                                   VK_ACCESS_TRANSFER_WRITE_BIT, 0 );
    device->p_vkCmdPipelineBarrier( per->cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
                                    0, 0, NULL, 0, NULL, 1, barriers );
    if (device->p_vkEndCommandBuffer( per->cmd )) return;

    if (!(stages = mem_alloc( pool, sizeof(*stages) * (present_info->waitSemaphoreCount + 1) ))) return;
    for (i = 0; i < present_info->waitSemaphoreCount; i++) stages[i] = VK_PIPELINE_STAGE_TRANSFER_BIT;
    submit.waitSemaphoreCount = present_info->waitSemaphoreCount;
    submit.pWaitSemaphores = present_info->pWaitSemaphores;
    submit.pWaitDstStageMask = stages;
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &per->cmd;
    submit.signalSemaphoreCount = 1;
    submit.pSignalSemaphores = &per->done;
    if (device->p_vkResetFences( device->host.device, 1, &per->fence )) return;
    if (device->p_vkQueueSubmit( queue->host.queue, 1, &submit, per->fence ))
    {
        /* The fence stays unsignalled, so this image could never be waited
         * for again: stop rather than skip it forever. */
        nx_vk_trace( "[NXVK] touch magnifier: could not submit it" );
        loupe->failed = TRUE;
        return;
    }
    present_info->waitSemaphoreCount = 1;
    present_info->pWaitSemaphores = &per->done;
}
#endif

#ifdef __SWITCH__
#ifdef WINE_NX_MESA_SWITCH
#include "winnx_ao.h"
#include "winnx_bloom.h"
#include "winnx_look.h"
#endif

/* All that goes over a finished picture, in its order: nothing after it changes
 * the picture any more. */
static void nx_overlays_present( struct vulkan_queue *queue, VkPresentInfoKHR *present_info,
                                 const VkSwapchainKHR *client_swapchains, struct mempool *pool )
{
    /* Frame generation writes its pictures with the lines in them. */
    if (present_info->swapchainCount && !swapchain_from_handle( client_swapchains[0] )->nx_framegen)
        nx_scan_present( queue, present_info, client_swapchains, pool );
    nx_loupe_present( queue, present_info, client_swapchains, pool );
    nx_osk_present( queue, present_info, client_swapchains, pool );
}
#endif

#ifdef WINE_NX_LSFG
/* The same over each picture LSFG-VK shows, its own and the program's: drawn
 * before it, they were taken for a part of the scene and bent with it. */
struct nx_lsfg_overlay
{
    struct vulkan_queue *queue;
    const VkSwapchainKHR *client_swapchains;
    struct mempool *pool;
};

static VkSemaphore nx_lsfg_overlay( void *context, uint32_t image, VkSemaphore wait )
{
    struct nx_lsfg_overlay *over = context;
    VkPresentInfoKHR present_info = {.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};

    present_info.waitSemaphoreCount = 1;
    present_info.pWaitSemaphores = &wait;
    present_info.swapchainCount = 1;
    present_info.pImageIndices = &image;
    nx_overlays_present( over->queue, &present_info, over->client_swapchains, over->pool );
    return present_info.pWaitSemaphores[0];
}
#endif

#ifdef WINE_NX_MESA_SWITCH
/* What goes over the program's frames, into an image that frame generation is
 * about to present: called by its thread, on its queue. That is no thread of
 * Wine's: nothing here may take a user lock or trace the usual way. */
static VkSemaphore nx_framegen_overlay( void *context, VkQueue host_queue, uint32_t image, VkSemaphore wait )
{
    struct swapchain *swapchain = context;
    struct nx_framegen_device *framegen = swapchain->nx_framegen_device;
    VkPresentInfoKHR present_info = {.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
    struct vulkan_queue queue = {0};
    struct mempool pool = {0};

    queue.host.queue = host_queue;
    queue.device = framegen->device;
    queue.info.queueFamilyIndex = framegen->family;
    present_info.waitSemaphoreCount = 1;
    present_info.pWaitSemaphores = &wait;
    present_info.swapchainCount = 1;
    present_info.pImageIndices = &image;
    wine_nx_framegen_device_lock( framegen->framegen );
    nx_overlays_present( &queue, &present_info, &swapchain->obj.client.swapchain, &pool );
    wine_nx_framegen_device_unlock( framegen->framegen );
    wait = present_info.pWaitSemaphores[0];
    mem_free( &pool );
    return wait;
}

/* The same for an OpenGL program. */
#include "winnx_gl_present.h"
#endif

static VkResult win32u_vkQueuePresentKHR( VkQueue client_queue, const VkPresentInfoKHR *client_present_info )
{
    VkPresentInfoKHR *present_info = (VkPresentInfoKHR *)client_present_info; /* cast away const, it has been copied in the thunks */
    struct vulkan_queue *queue = vulkan_queue_from_handle( client_queue );
    struct vulkan_device *device = queue->device;
    VkResult res = VK_ERROR_OUT_OF_HOST_MEMORY;
    const VkSwapchainKHR *client_swapchains;
    VkSwapchainKHR *swapchains;
    VkCommandBuffer *blit_cmds;
    struct mempool pool = {0};
    uint32_t blit_count = 0;
    VkSemaphore blit_sema;
#ifdef __SWITCH__
    struct swapchain *blit_swapchain = NULL;
    struct fs_hack_image *blit_hack = NULL;
    unsigned long long nx_present_time = 0;
#endif

    TRACE( "queue %p, present_info %p\n", queue, present_info );

    if (!(swapchains = mem_alloc( &pool, present_info->swapchainCount * sizeof(*swapchains) ))) return VK_ERROR_OUT_OF_HOST_MEMORY;
    if (!(blit_cmds = mem_alloc( &pool, present_info->swapchainCount * sizeof(blit_cmds) ))) goto failed;

    for (uint32_t i = 0; i < present_info->swapchainCount; ++i)
    {
        struct swapchain *swapchain = swapchain_from_handle( present_info->pSwapchains[i] );
        struct fs_hack_image *hack = &swapchain->fs_hack_images[present_info->pImageIndices[i]];

#ifdef WINE_NX_MESA_SWITCH
        nx_look_strength( swapchain );
#endif
        if (!swapchain->fshack_dpi) continue;
        blit_sema = hack->blit_finished;
#ifdef __SWITCH__
        blit_swapchain = swapchain;
        blit_hack = hack;
#endif

#ifdef WINE_NX_MESA_SWITCH
        if (hack->cmd && swapchain->fsr && hack->strength != swapchain->nx_strength)
        {
            /* Another sharpness is chosen, a few times while the program runs: the one recorded may still be at work. */
            device->p_vkQueueWaitIdle( queue->host.queue );
            device->p_vkFreeCommandBuffers( device->host.device, swapchain->cmd_pools[hack->cmd_queue_idx], 1, &hack->cmd );
            hack->cmd = NULL;
        }
        hack->strength = swapchain->nx_strength;
#endif
        if (!hack->cmd || hack->cmd_queue_idx != queue->info.queueFamilyIndex)
        {
            if (hack->cmd) device->p_vkFreeCommandBuffers( queue->device->host.device, swapchain->cmd_pools[hack->cmd_queue_idx], 1, &hack->cmd );
            if (!(queue->device->queue_props[queue->info.queueFamilyIndex].queueFlags & VK_QUEUE_COMPUTE_BIT)) goto failed; /* TODO */

            if (!(hack->cmd = create_hack_cmd( queue, swapchain, queue->info.queueFamilyIndex )) || record_compute_cmd( queue->device, swapchain, hack ))
            {
                device->p_vkFreeCommandBuffers( queue->device->host.device, swapchain->cmd_pools[hack->cmd_queue_idx], 1, &hack->cmd );
                hack->cmd = NULL;
                goto failed;
            }

            hack->cmd_queue_idx = queue->info.queueFamilyIndex;
        }

        blit_cmds[blit_count++] = hack->cmd;
    }

    for (uint32_t i = 0; i < present_info->waitSemaphoreCount; i++)
    {
        VkSemaphore *semaphores = (VkSemaphore *)present_info->pWaitSemaphores; /* cast away const, it has been copied in the thunks */
        struct vulkan_semaphore *semaphore = vulkan_semaphore_from_handle( semaphores[i] );
        semaphores[i] = semaphore->host.semaphore;
    }

    for (uint32_t i = 0; i < present_info->swapchainCount; i++)
    {
        struct swapchain *swapchain = swapchain_from_handle( present_info->pSwapchains[i] );
        swapchains[i] = swapchain->obj.host.swapchain;
    }

    client_swapchains = present_info->pSwapchains;
    present_info->pSwapchains = swapchains;

    for (uint32_t i = 0; i < present_info->swapchainCount; i++)
    {
        struct swapchain *swapchain = swapchain_from_handle( client_swapchains[i] );
        struct surface *surface = swapchain->surface;
        client_surface_update( surface->client );
    }

#ifdef __SWITCH__
    /* Before the scaling, frame generation and all that is drawn over it. */
    if (present_info->swapchainCount == 1)
    {
#ifdef WINE_NX_MESA_SWITCH
        const BOOL asked = nx_ao_present( queue, present_info, swapchain_from_handle( client_swapchains[0] ), &pool );

        nx_bloom_present( queue, present_info, swapchain_from_handle( client_swapchains[0] ), &pool );
#endif
        nx_aa_present( queue, present_info, swapchain_from_handle( client_swapchains[0] ), &pool );
#ifdef WINE_NX_MESA_SWITCH
        nx_look_present( queue, present_info, swapchain_from_handle( client_swapchains[0] ), asked, &pool );
#endif
    }
#endif
    if (blit_count)
    {
        VkSubmitInfo submit_info = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO};
        VkPipelineStageFlags *stages;

        if (!(stages = mem_alloc( &pool, sizeof(VkPipelineStageFlags) * present_info->waitSemaphoreCount ))) goto failed;
        for (uint32_t i = 0; i < present_info->waitSemaphoreCount; ++i) stages[i] = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;

        /* blit user image to real image */
        submit_info.waitSemaphoreCount = present_info->waitSemaphoreCount;
        submit_info.pWaitSemaphores = present_info->pWaitSemaphores;
        submit_info.pWaitDstStageMask = stages;
        submit_info.commandBufferCount = blit_count;
        submit_info.pCommandBuffers = blit_cmds;
        submit_info.signalSemaphoreCount = 1;
        submit_info.pSignalSemaphores = &blit_sema;
#ifdef __SWITCH__
        nx_submit_scaled( queue, &submit_info, blit_swapchain, blit_hack, &pool );
#else
        device->p_vkQueueSubmit( queue->host.queue, 1, &submit_info, VK_NULL_HANDLE );
#endif

        present_info->waitSemaphoreCount = 1;
        present_info->pWaitSemaphores = &blit_sema;
    }

#ifdef WINE_NX_MESA_SWITCH
    if (present_info->swapchainCount && swapchain_from_handle( client_swapchains[0] )->nx_framegen)
    {
        /* It is one of frame generation's images, whose thread shows it with
         * what goes over it: the program's frame limit is all there is to do. */
        const VkSwapchainPresentFenceInfoKHR *fences = find_next_struct( (const void *)present_info,
                                                                         VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_FENCE_INFO_KHR );
        struct swapchain *swapchain = swapchain_from_handle( client_swapchains[0] );

        nx_pace_present( &swapchain->nx_last_present, VK_PRESENT_MODE_IMMEDIATE_KHR );
        nx_present_time = nx_present_clock();
        res = wine_nx_framegen_present( swapchain->nx_framegen, queue->host.queue, present_info->pImageIndices[0],
                                        present_info->waitSemaphoreCount, present_info->pWaitSemaphores,
                                        fences && fences->swapchainCount ? fences->pFences[0] : VK_NULL_HANDLE );
        nx_present_time = nx_present_clock() - nx_present_time;
        if (!res) nx_window_picture_submitted();
        if (present_info->pResults) present_info->pResults[0] = res;
        goto presented;
    }
#endif
    pthread_mutex_lock( &present_lock );
#ifdef __SWITCH__
    if (!blit_count && present_info->swapchainCount) nx_window_picture_submitted();
#ifdef WINE_NX_LSFG
    if (!present_info->swapchainCount || !swapchain_from_handle( client_swapchains[0] )->lsfg)
#endif
        nx_overlays_present( queue, present_info, client_swapchains, &pool );
#endif
#ifdef WINE_NX_MESA_SWITCH
    if (present_info->swapchainCount)
    {
        VkSwapchainPresentModeInfoKHR *modes;
        VkPresentModeKHR *values;

        nx_pace_present( &swapchain_from_handle( client_swapchains[0] )->nx_last_present,
                         swapchain_from_handle( client_swapchains[0] )->nx_present_mode );
        modes = (void *)find_next_struct( (const void *)present_info, VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_MODE_INFO_KHR );
        if (modes)
        {
            if (!(values = mem_alloc( &pool, present_info->swapchainCount * sizeof(*values) )))
            {
                pthread_mutex_unlock( &present_lock );
                goto failed;
            }
            for (uint32_t i = 0; i < present_info->swapchainCount; ++i)
                values[i] = swapchain_from_handle( client_swapchains[i] )->nx_present_mode;
            modes->pPresentModes = values;
        }
    }
#endif
#ifdef __SWITCH__
    nx_present_time = nx_present_clock();
#endif
#ifdef WINE_NX_LSFG
    if (present_info->swapchainCount && swapchain_from_handle( client_swapchains[0] )->lsfg)
    {
        struct swapchain *swapchain = swapchain_from_handle( client_swapchains[0] );
        struct nx_lsfg_overlay over = { queue, client_swapchains, &pool };

        if (!wine_nx_lsfg_present( swapchain->lsfg, queue->host.queue, queue->info.queueFamilyIndex,
                                   !swapchain->lsfg_acquires, present_info, nx_lsfg_overlay, &over, &res ))
        {
            nx_overlays_present( queue, present_info, client_swapchains, &pool );
            res = device->p_vkQueuePresentKHR( queue->host.queue, present_info );
        }
    }
    else
#endif
    res = device->p_vkQueuePresentKHR( queue->host.queue, present_info );
#ifdef __SWITCH__
    {
        unsigned long long end = nx_present_clock();

        nx_present_time = end > nx_present_time ? end - nx_present_time : 0;
    }
#endif
    pthread_mutex_unlock( &present_lock );

#ifdef WINE_NX_MESA_SWITCH
presented:
#endif
    for (uint32_t i = 0; i < present_info->swapchainCount; i++)
    {
        struct swapchain *swapchain = swapchain_from_handle( client_swapchains[i] );
        VkResult swapchain_res = present_info->pResults ? present_info->pResults[i] : res;
        struct surface *surface = swapchain->surface;
        RECT client_rect;

        client_surface_present( surface->client );

        if (swapchain_res < VK_SUCCESS) continue;
        if (!get_surface_rect( surface->hwnd, &client_rect, NtUserGetDpiForWindow( surface->hwnd ) ))
        {
            WARN( "Swapchain window %p is invalid, returning VK_ERROR_OUT_OF_DATE_KHR\n", surface->hwnd );
            if (present_info->pResults) present_info->pResults[i] = VK_ERROR_OUT_OF_DATE_KHR;
            if (res >= VK_SUCCESS) res = VK_ERROR_OUT_OF_DATE_KHR;
        }
        else if (swapchain_res)
            WARN( "Present returned status %d for swapchain %p\n", swapchain_res, swapchain );
        else if (!extents_equals( &swapchain->extents, &client_rect ))
        {
            WARN( "Swapchain size %dx%d does not match client rect %s, returning VK_SUBOPTIMAL_KHR\n",
                  swapchain->extents.width, swapchain->extents.height, wine_dbgstr_rect( &client_rect ) );
            if (present_info->pResults) present_info->pResults[i] = VK_SUBOPTIMAL_KHR;
            if (!res) res = VK_SUBOPTIMAL_KHR;
        }
    }
#ifdef __SWITCH__
    nx_vk_note_present( client_swapchains, present_info->swapchainCount, res );
    if (wine_nx_frame_presented && present_info->swapchainCount && res >= VK_SUCCESS)
        wine_nx_frame_presented( GetCurrentThreadId(), nx_present_time );
#endif

    if (TRACE_ON( fps ))
    {
        static unsigned long frames, frames_total;
        static long prev_time, start_time;
        DWORD time;

        time = NtGetTickCount();
        frames++;
        frames_total++;

        if (time - prev_time > 1500)
        {
            TRACE_(fps)( "%p @ approx %.2ffps, total %.2ffps\n", queue, 1000.0 * frames / (time - prev_time),
                         1000.0 * frames_total / (time - start_time) );
            prev_time = time;
            frames = 0;

            if (!start_time) start_time = time;
        }
    }

failed:
    mem_free( &pool );
    return res;
}

static LARGE_INTEGER *get_nt_timeout( LARGE_INTEGER *time, DWORD timeout )
{
    if (timeout == INFINITE) return NULL;
    time->QuadPart = (ULONGLONG)timeout * -10000;
    return time;
}

static VkResult acquire_keyed_mutexes( VkWin32KeyedMutexAcquireReleaseInfoKHR *mutex_info, struct mempool *pool,
                                       const VkSemaphoreSubmitInfo **semaphores, UINT *semaphores_count )
{
    UINT i, count = *semaphores_count;
    VkSemaphoreSubmitInfo *submits;
    NTSTATUS status;

    if (!(submits = mem_alloc( pool, (count + mutex_info->acquireCount) * sizeof(*submits) ))) return VK_ERROR_OUT_OF_HOST_MEMORY;
    memcpy( submits, *semaphores, count * sizeof(*submits) );
    memset( submits + count, 0, mutex_info->acquireCount * sizeof(*submits) );

    for (i = 0; i < mutex_info->acquireCount; i++)
    {
        LARGE_INTEGER timeout;
        struct device_memory *memory = device_memory_from_handle( mutex_info->pAcquireSyncs[i] );
        D3DKMT_ACQUIREKEYEDMUTEX acquire =
        {
            .hKeyedMutex = memory->mutex,
            .Key = mutex_info->pAcquireKeys[i],
            .pTimeout = get_nt_timeout( &timeout, mutex_info->pAcquireTimeouts[i] ),
        };
        VkSemaphoreSubmitInfo submit =
        {
            .sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
            .semaphore = memory->semaphore,
            .stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
            .deviceIndex = 0,
        };

        if ((status = NtGdiDdDDIAcquireKeyedMutex( &acquire ))) goto error;
        submit.value = memory->semaphore_value = acquire.FenceValue;
        submits[count++] = submit;
    }

    *semaphores = submits;
    *semaphores_count = count;
    return VK_SUCCESS;

error:
    WARN( "Failed to acquire keyed mutex 0x%s key 0x%s, status %#x\n", wine_dbgstr_longlong( mutex_info->pAcquireSyncs[i] ),
          wine_dbgstr_longlong( mutex_info->pAcquireKeys[i] ), status );

    while (i--)
    {
        struct device_memory *memory = device_memory_from_handle( mutex_info->pAcquireSyncs[i] );
        D3DKMT_RELEASEKEYEDMUTEX release =
        {
            .hKeyedMutex = memory->mutex,
            .Key = mutex_info->pAcquireKeys[i],
            .FenceValue = memory->semaphore_value,
        };
        NtGdiDdDDIReleaseKeyedMutex( &release );
    }
    return status == STATUS_TIMEOUT ? VK_TIMEOUT : VK_ERROR_UNKNOWN;
}

static VkResult release_keyed_mutexes( VkWin32KeyedMutexAcquireReleaseInfoKHR *mutex_info, struct mempool *pool,
                                       const VkSemaphoreSubmitInfo **semaphores, UINT *semaphores_count )
{
    UINT i, count = *semaphores_count;
    VkSemaphoreSubmitInfo *submits;
    NTSTATUS status;

    if (!(submits = mem_alloc( pool, (count + mutex_info->releaseCount) * sizeof(*submits) ))) return VK_ERROR_OUT_OF_HOST_MEMORY;
    memcpy( submits, *semaphores, count * sizeof(*submits) );
    memset( submits + count, 0, mutex_info->releaseCount * sizeof(*submits) );

    for (i = 0; i < mutex_info->releaseCount; i++)
    {
        struct device_memory *memory = device_memory_from_handle( mutex_info->pReleaseSyncs[i] );
        D3DKMT_RELEASEKEYEDMUTEX release =
        {
            .hKeyedMutex = memory->mutex,
            .Key = mutex_info->pReleaseKeys[i],
            .FenceValue = memory->semaphore_value + 1,
        };
        VkSemaphoreSubmitInfo submit =
        {
            .sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
            .semaphore = memory->semaphore,
            .stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
            .deviceIndex = 0,
        };

        if ((status = NtGdiDdDDIReleaseKeyedMutex( &release ))) goto failed;
        submit.value = memory->semaphore_value + 1;
        submits[count++] = submit;
    }

    *semaphores = submits;
    *semaphores_count = count;
    return VK_SUCCESS;

failed:
    WARN( "Failed to release keyed mutex 0x%s key 0x%s, status %#x\n", wine_dbgstr_longlong( mutex_info->pReleaseSyncs[i] ),
          wine_dbgstr_longlong( mutex_info->pReleaseKeys[i] ), status );
    return VK_ERROR_UNKNOWN;
}

static VkResult win32u_vkQueueSubmit( VkQueue client_queue, uint32_t count, const VkSubmitInfo *submits, VkFence client_fence )
{
    struct vulkan_fence *fence = client_fence ? vulkan_fence_from_handle( client_fence ) : NULL;
    struct vulkan_queue *queue = vulkan_queue_from_handle( client_queue );
    struct vulkan_device *device = queue->device;
    VkResult res = VK_ERROR_OUT_OF_HOST_MEMORY;
    VkTimelineSemaphoreSubmitInfo *timelines;
    struct mempool pool = {0};

    TRACE( "queue %p, count %u, submits %p, fence %p\n", queue, count, submits, fence );

    if (!(timelines = mem_alloc( &pool, count * sizeof(*timelines) ))) return VK_ERROR_OUT_OF_HOST_MEMORY;
    memset( timelines, 0, count * sizeof(*timelines) );

    for (uint32_t i = 0; i < count; i++)
    {
        VkSubmitInfo *submit = (VkSubmitInfo *)submits + i; /* cast away const, chain has been copied in the thunks */
        const VkSemaphoreSubmitInfo *wait_infos = NULL, *signal_infos = NULL;
        VkBaseOutStructure **next, *prev = (VkBaseOutStructure *)submit;
        VkTimelineSemaphoreSubmitInfo *timeline = timelines + i;
        VkSemaphore *wait_semaphores, *signal_semaphores;
        VkDeviceGroupSubmitInfo *device_group = NULL;
        UINT wait_count = 0, signal_count = 0;
        VkPipelineStageFlags *wait_stages;
        uint32_t *indexes;
        uint64_t *values;

        for (uint32_t j = 0; j < submit->commandBufferCount; j++)
        {
            VkCommandBuffer *command_buffers = (VkCommandBuffer *)submit->pCommandBuffers; /* cast away const, chain has been copied in the thunks */
            struct vulkan_command_buffer *command_buffer = vulkan_command_buffer_from_handle( command_buffers[j] );
            command_buffers[j] = command_buffer->host.command_buffer;
        }

        for (uint32_t j = 0; j < submit->waitSemaphoreCount; j++)
        {
            VkSemaphore *semaphores = (VkSemaphore *)submit->pWaitSemaphores; /* cast away const, it has been copied in the thunks */
            struct vulkan_semaphore *semaphore = vulkan_semaphore_from_handle( semaphores[j] );
            semaphores[j] = semaphore->host.semaphore;
        }

        for (uint32_t j = 0; j < submit->signalSemaphoreCount; j++)
        {
            VkSemaphore *semaphores = (VkSemaphore *)submit->pSignalSemaphores; /* cast away const, it has been copied in the thunks */
            struct vulkan_semaphore *semaphore = vulkan_semaphore_from_handle( semaphores[j] );
            semaphores[j] = semaphore->host.semaphore;
        }

        for (next = &prev->pNext; *next; prev = *next, next = &(*next)->pNext)
        {
            switch ((*next)->sType)
            {
            case VK_STRUCTURE_TYPE_D3D12_FENCE_SUBMIT_INFO_KHR:
                FIXME( "VK_STRUCTURE_TYPE_D3D12_FENCE_SUBMIT_INFO_KHR not implemented!\n" );
                *next = (*next)->pNext; next = &prev;
                break;
            case VK_STRUCTURE_TYPE_DEVICE_GROUP_SUBMIT_INFO:
                device_group = (VkDeviceGroupSubmitInfo *)*next;
                break;
            case VK_STRUCTURE_TYPE_FRAME_BOUNDARY_EXT: break;
            case VK_STRUCTURE_TYPE_FRAME_BOUNDARY_TENSORS_ARM: break;
            case VK_STRUCTURE_TYPE_LATENCY_SUBMISSION_PRESENT_ID_NV: break;
            case VK_STRUCTURE_TYPE_PERFORMANCE_QUERY_SUBMIT_INFO_KHR: break;
            case VK_STRUCTURE_TYPE_PROTECTED_SUBMIT_INFO: break;
            case VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO:
                if (timeline->sType) ERR( "Duplicated timeline semaphore submit info!\n" );
                *timeline = *(VkTimelineSemaphoreSubmitInfo *)*next;
                *next = (*next)->pNext; next = &prev; /* remove it from the chain, we'll add it back below */
                break;
            case VK_STRUCTURE_TYPE_WIN32_KEYED_MUTEX_ACQUIRE_RELEASE_INFO_KHR:
            {
                VkWin32KeyedMutexAcquireReleaseInfoKHR *mutex_info = (VkWin32KeyedMutexAcquireReleaseInfoKHR *)*next;
                if ((res = acquire_keyed_mutexes( mutex_info, &pool, &wait_infos, &wait_count ))) goto failed;
                if ((res = release_keyed_mutexes( mutex_info, &pool, &signal_infos, &signal_count ))) goto failed;
                *next = (*next)->pNext; next = &prev;
                break;
            }
            default: FIXME( "Unhandled sType %u.\n", (*next)->sType ); break;
            }
        }

        if (wait_count) /* extra wait semaphores, need to update arrays and counts */
        {
            if (!(wait_semaphores = mem_alloc( &pool, (submit->waitSemaphoreCount + wait_count) * sizeof(*wait_semaphores) ))) goto failed;
            memcpy( wait_semaphores, submit->pWaitSemaphores, submit->waitSemaphoreCount * sizeof(*wait_semaphores) );
            submit->pWaitSemaphores = wait_semaphores;

            if (!(wait_stages = mem_alloc( &pool, (submit->waitSemaphoreCount + wait_count) * sizeof(*wait_stages) ))) goto failed;
            memcpy( wait_stages, submit->pWaitDstStageMask, submit->waitSemaphoreCount * sizeof(*wait_stages) );
            submit->pWaitDstStageMask = wait_stages;

            for (uint32_t j = 0; j < wait_count; j++)
            {
                wait_semaphores[submit->waitSemaphoreCount + j] = wait_infos[j].semaphore;
                wait_stages[submit->waitSemaphoreCount + j] = wait_infos[j].stageMask;
            }
            submit->waitSemaphoreCount += wait_count;

            if (!(values = mem_alloc( &pool, (timeline->waitSemaphoreValueCount + wait_count) * sizeof(*values) ))) goto failed;
            memcpy( values, timeline->pWaitSemaphoreValues, timeline->waitSemaphoreValueCount * sizeof(*values) );
            for (uint32_t j = 0; j < wait_count; j++) values[submit->waitSemaphoreCount + j] = wait_infos[j].value;
            timeline->waitSemaphoreValueCount = submit->waitSemaphoreCount;
            timeline->pWaitSemaphoreValues = values;

            if (device_group)
            {
                if (!(indexes = mem_alloc( &pool, submit->waitSemaphoreCount * sizeof(*indexes) ))) goto failed;
                memcpy( indexes, device_group->pWaitSemaphoreDeviceIndices, device_group->waitSemaphoreCount * sizeof(*indexes) );
                for (uint32_t j = 0; j < wait_count; j++) indexes[device_group->waitSemaphoreCount + j] = wait_infos[j].deviceIndex;
                device_group->waitSemaphoreCount = submit->waitSemaphoreCount;
                device_group->pWaitSemaphoreDeviceIndices = indexes;
            }
        }

        if (signal_count) /* extra signal semaphores, need to update arrays and counts */
        {
            if (!(signal_semaphores = mem_alloc( &pool, (submit->signalSemaphoreCount + signal_count) * sizeof(*signal_semaphores) ))) goto failed;
            memcpy( signal_semaphores, submit->pSignalSemaphores, submit->signalSemaphoreCount * sizeof(*signal_semaphores) );
            for (uint32_t j = 0; j < signal_count; j++) signal_semaphores[submit->signalSemaphoreCount + j] = signal_infos[j].semaphore;
            submit->signalSemaphoreCount += signal_count;
            submit->pSignalSemaphores = signal_semaphores;

            if (!(values = mem_alloc( &pool, submit->signalSemaphoreCount * sizeof(*values) ))) goto failed;
            memcpy( values, timeline->pSignalSemaphoreValues, timeline->signalSemaphoreValueCount * sizeof(*values) );
            for (uint32_t j = 0; j < signal_count; j++) values[submit->signalSemaphoreCount + j] = signal_infos[j].value;
            timeline->signalSemaphoreValueCount = submit->signalSemaphoreCount;
            timeline->pSignalSemaphoreValues = values;

            if (device_group)
            {
                if (!(indexes = mem_alloc( &pool, submit->signalSemaphoreCount * sizeof(*indexes) ))) goto failed;
                memcpy( indexes, device_group->pSignalSemaphoreDeviceIndices, device_group->signalSemaphoreCount * sizeof(*indexes) );
                for (uint32_t j = 0; j < signal_count; j++) indexes[device_group->signalSemaphoreCount + j] = signal_infos[j].deviceIndex;
                device_group->signalSemaphoreCount = submit->signalSemaphoreCount;
                device_group->pSignalSemaphoreDeviceIndices = indexes;
            }
        }

        /* insert the timeline semaphore values in the chain if it was there or has been created */
        if (timeline->sType || wait_count || signal_count)
        {
            timeline->sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO;
            timeline->pNext = submit->pNext;
            submit->pNext = timeline;
        }
    }

    res = device->p_vkQueueSubmit( queue->host.queue, count, submits, fence ? fence->host.fence : 0 );

failed:
    mem_free( &pool );
    return res;
}

static VkResult queue_submit( struct vulkan_queue *queue, uint32_t count, const VkSubmitInfo2 *submits, VkFence client_fence, PFN_vkQueueSubmit2 p_vkQueueSubmit2 )
{
    struct vulkan_fence *fence = client_fence ? vulkan_fence_from_handle( client_fence ) : NULL;
    struct mempool pool = {0};
    VkResult res;

    for (uint32_t i = 0; i < count; i++)
    {
        VkSubmitInfo2 *submit = (VkSubmitInfo2 *)submits + i; /* cast away const, chain has been copied in the thunks */
        VkBaseOutStructure **next, *prev = (VkBaseOutStructure *)submit;

        for (uint32_t j = 0; j < submit->commandBufferInfoCount; j++)
        {
            VkCommandBufferSubmitInfoKHR *command_buffer_infos = (VkCommandBufferSubmitInfoKHR *)submit->pCommandBufferInfos; /* cast away const, chain has been copied in the thunks */
            struct vulkan_command_buffer *command_buffer = vulkan_command_buffer_from_handle( command_buffer_infos[j].commandBuffer );
            command_buffer_infos[j].commandBuffer = command_buffer->host.command_buffer;
            if (command_buffer_infos->pNext) FIXME( "Unhandled struct chain\n" );
        }

        for (uint32_t j = 0; j < submit->waitSemaphoreInfoCount; j++)
        {
            VkSemaphoreSubmitInfo *semaphore_infos = (VkSemaphoreSubmitInfo *)submit->pWaitSemaphoreInfos; /* cast away const, it has been copied in the thunks */
            struct vulkan_semaphore *semaphore = vulkan_semaphore_from_handle( semaphore_infos[j].semaphore );
            semaphore_infos[j].semaphore = semaphore->host.semaphore;
            if (semaphore_infos->pNext) FIXME( "Unhandled struct chain\n" );
        }

        for (uint32_t j = 0; j < submit->signalSemaphoreInfoCount; j++)
        {
            VkSemaphoreSubmitInfo *semaphore_infos = (VkSemaphoreSubmitInfo *)submit->pSignalSemaphoreInfos; /* cast away const, it has been copied in the thunks */
            struct vulkan_semaphore *semaphore = vulkan_semaphore_from_handle( semaphore_infos[j].semaphore );
            semaphore_infos[j].semaphore = semaphore->host.semaphore;
            if (semaphore_infos->pNext) FIXME( "Unhandled struct chain\n" );
        }

        for (next = &prev->pNext; *next; prev = *next, next = &(*next)->pNext)
        {
            switch ((*next)->sType)
            {
            case VK_STRUCTURE_TYPE_FRAME_BOUNDARY_EXT: break;
            case VK_STRUCTURE_TYPE_FRAME_BOUNDARY_TENSORS_ARM: break;
            case VK_STRUCTURE_TYPE_LATENCY_SUBMISSION_PRESENT_ID_NV: break;
            case VK_STRUCTURE_TYPE_PERFORMANCE_QUERY_SUBMIT_INFO_KHR: break;
            case VK_STRUCTURE_TYPE_WIN32_KEYED_MUTEX_ACQUIRE_RELEASE_INFO_KHR:
            {
                VkWin32KeyedMutexAcquireReleaseInfoKHR *mutex_info = (VkWin32KeyedMutexAcquireReleaseInfoKHR *)*next;
                if ((res = acquire_keyed_mutexes( mutex_info, &pool, &submit->pWaitSemaphoreInfos, &submit->waitSemaphoreInfoCount ))) goto failed;
                if ((res = release_keyed_mutexes( mutex_info, &pool, &submit->pSignalSemaphoreInfos, &submit->signalSemaphoreInfoCount ))) goto failed;
                *next = (*next)->pNext; next = &prev;
                break;
            }
            default: FIXME( "Unhandled sType %u.\n", (*next)->sType ); break;
            }
        }
    }

    res = p_vkQueueSubmit2( queue->host.queue, count, submits, fence ? fence->host.fence : 0 );

failed:
    mem_free( &pool );
    return res;
}

static VkResult win32u_vkQueueSubmit2( VkQueue client_queue, uint32_t count, const VkSubmitInfo2 *submits, VkFence client_fence )
{
    struct vulkan_fence *fence = client_fence ? vulkan_fence_from_handle( client_fence ) : NULL;
    struct vulkan_queue *queue = vulkan_queue_from_handle( client_queue );
    struct vulkan_device *device = queue->device;

    TRACE( "queue %p, count %u, submits %p, fence %p\n", queue, count, submits, fence );

    return queue_submit( queue, count, submits, client_fence, device->p_vkQueueSubmit2 );
}

static VkResult win32u_vkQueueSubmit2KHR( VkQueue client_queue, uint32_t count, const VkSubmitInfo2 *submits, VkFence client_fence )
{
    struct vulkan_fence *fence = client_fence ? vulkan_fence_from_handle( client_fence ) : NULL;
    struct vulkan_queue *queue = vulkan_queue_from_handle( client_queue );
    struct vulkan_device *device = queue->device;

    TRACE( "queue %p, count %u, submits %p, fence %p\n", queue, count, submits, fence );

    return queue_submit( queue, count, submits, client_fence, device->p_vkQueueSubmit2KHR );
}

static HANDLE create_shared_semaphore_handle( D3DKMT_HANDLE local, const VkExportSemaphoreWin32HandleInfoKHR *info )
{
    SECURITY_DESCRIPTOR *security = info->pAttributes ? info->pAttributes->lpSecurityDescriptor : NULL;
    WCHAR bufferW[MAX_PATH * 2];
    UNICODE_STRING name = {.Buffer = bufferW};
    OBJECT_ATTRIBUTES attr;
    NTSTATUS status;
    HANDLE shared;

    if (info->name) init_shared_resource_path( info->name, &name );
    InitializeObjectAttributes( &attr, info->name ? &name : NULL, OBJ_CASE_INSENSITIVE, NULL, security );

    if (!(status = NtGdiDdDDIShareObjects( 1, &local, &attr, info->dwAccess, &shared ))) return shared;
    WARN( "Failed to share resource %#x, status %#x\n", local, status );
    return NULL;
}

HANDLE open_shared_semaphore_from_name( const WCHAR *name )
{
    D3DKMT_OPENSYNCOBJECTNTHANDLEFROMNAME open_name = {0};
    WCHAR bufferW[MAX_PATH * 2];
    UNICODE_STRING name_str = {.Buffer = bufferW};
    OBJECT_ATTRIBUTES attr;
    NTSTATUS status;

    init_shared_resource_path( name, &name_str );
    InitializeObjectAttributes( &attr, &name_str, OBJ_OPENIF, NULL, NULL );

    open_name.dwDesiredAccess = GENERIC_ALL;
    open_name.pObjAttrib = &attr;
    status = NtGdiDdDDIOpenSyncObjectNtHandleFromName( &open_name );
    if (status) WARN( "Failed to open %s, status %#x\n", debugstr_w( name ), status );
    return open_name.hNtHandle;
}

static VkResult win32u_vkCreateSemaphore( VkDevice client_device, const VkSemaphoreCreateInfo *client_create_info,
                                          const VkAllocationCallbacks *allocator, VkSemaphore *ret )
{
    VkSemaphoreCreateInfo *create_info = (VkSemaphoreCreateInfo *)client_create_info; /* cast away const, chain has been copied in the thunks */
    VkExportSemaphoreWin32HandleInfoKHR export_win32 = {.dwAccess = GENERIC_ALL};
    struct vulkan_device *device = vulkan_device_from_handle( client_device );
    VkBaseOutStructure **next, *prev = (VkBaseOutStructure *)create_info;
    struct vulkan_instance *instance = device->physical_device->instance;
    VkExportSemaphoreCreateInfoKHR *export_info = NULL;
    struct semaphore *semaphore;
    VkSemaphore host_semaphore;
    BOOL nt_shared = FALSE;
    VkResult res;

    TRACE( "device %p, create_info %p, allocator %p, ret %p\n", device, create_info, allocator, ret );

    for (next = &prev->pNext; *next; prev = *next, next = &(*next)->pNext)
    {
        switch ((*next)->sType)
        {
        case VK_STRUCTURE_TYPE_EXPORT_SEMAPHORE_CREATE_INFO:
            export_info = (VkExportSemaphoreCreateInfoKHR *)*next;
            if (!(export_info->handleTypes & EXTERNAL_SEMAPHORE_WIN32_BITS))
                FIXME( "Unsupported handle types %#x\n", export_info->handleTypes );
            else
            {
                nt_shared = !(export_info->handleTypes & VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_WIN32_KMT_BIT);
                export_info->handleTypes = get_host_external_semaphore_type();
            }
            break;
        case VK_STRUCTURE_TYPE_EXPORT_SEMAPHORE_WIN32_HANDLE_INFO_KHR:
            export_win32 = *(VkExportSemaphoreWin32HandleInfoKHR *)*next;
            *next = (*next)->pNext; next = &prev;
            break;
        case VK_STRUCTURE_TYPE_QUERY_LOW_LATENCY_SUPPORT_NV: break;
        case VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO: break;
        default: FIXME( "Unhandled sType %u.\n", (*next)->sType ); break;
        }
    }

    if (!(semaphore = calloc( 1, sizeof(*semaphore) ))) return VK_ERROR_OUT_OF_HOST_MEMORY;

    if ((res = device->p_vkCreateSemaphore( device->host.device, create_info, NULL /* allocator */, &host_semaphore )))
    {
        free( semaphore );
        return res;
    }

    if (export_info)
    {
        VkSemaphoreGetFdInfoKHR fd_info = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_GET_FD_INFO_KHR, .semaphore = host_semaphore};
        int fd = -1;

        switch ((fd_info.handleType = get_host_external_semaphore_type()))
        {
        case VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_FD_BIT:
            if ((res = device->p_vkGetSemaphoreFdKHR( device->host.device, &fd_info, &fd ))) goto failed;
            break;
        default:
            FIXME( "Unsupported handle type %#x\n", fd_info.handleType );
            break;
        }

        semaphore->local = d3dkmt_create_sync( fd, nt_shared ? NULL : &semaphore->global );
        close( fd );

        if (!semaphore->local) goto failed;
        if (nt_shared && !(semaphore->shared = create_shared_semaphore_handle( semaphore->local, &export_win32 ))) goto failed;
    }

    vulkan_object_init( &semaphore->obj.obj, host_semaphore );
    instance->p_insert_object( instance, &semaphore->obj.obj );

    *ret = semaphore->obj.client.semaphore;
    return res;

failed:
    WARN( "Failed to create semaphore, res %d\n", res );
    device->p_vkDestroySemaphore( device->host.device, host_semaphore, NULL );
    d3dkmt_destroy_sync( semaphore->local );
    free( semaphore );
    return VK_ERROR_OUT_OF_HOST_MEMORY;
}

static void win32u_vkDestroySemaphore( VkDevice client_device, VkSemaphore client_semaphore, const VkAllocationCallbacks *allocator )
{
    struct vulkan_device *device = vulkan_device_from_handle( client_device );
    struct semaphore *semaphore = semaphore_from_handle( client_semaphore );
    struct vulkan_instance *instance = device->physical_device->instance;

    TRACE( "device %p, semaphore %p, allocator %p\n", device, semaphore, allocator );

    if (!client_semaphore) return;

    device->p_vkDestroySemaphore( device->host.device, semaphore->obj.host.semaphore, NULL /* allocator */ );
    instance->p_remove_object( instance, &semaphore->obj.obj );

    if (semaphore->shared) NtClose( semaphore->shared );
    d3dkmt_destroy_sync( semaphore->local );
    free( semaphore );
}

static VkResult win32u_vkGetSemaphoreWin32HandleKHR( VkDevice client_device, const VkSemaphoreGetWin32HandleInfoKHR *handle_info, HANDLE *handle )
{
    struct vulkan_device *device = vulkan_device_from_handle( client_device );
    struct semaphore *semaphore = semaphore_from_handle( handle_info->semaphore );

    TRACE( "device %p, handle_info %p, handle %p\n", device, handle_info, handle );

    switch (handle_info->handleType)
    {
    case VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_WIN32_KMT_BIT:
        TRACE( "Returning global D3DKMT handle %#x\n", semaphore->global );
        *handle = UlongToPtr( semaphore->global );
        return VK_SUCCESS;

    case VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_WIN32_BIT:
    case VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_D3D12_FENCE_BIT:
        NtDuplicateObject( NtCurrentProcess(), semaphore->shared, NtCurrentProcess(), handle, 0, 0, DUPLICATE_SAME_ATTRIBUTES | DUPLICATE_SAME_ACCESS );
        TRACE( "Returning NT shared handle %p -> %p\n", semaphore->shared, *handle );
        return VK_SUCCESS;

    default:
        FIXME( "Unsupported handle type %#x\n", handle_info->handleType );
        return VK_ERROR_INCOMPATIBLE_DRIVER;
    }
}

static VkResult win32u_vkImportSemaphoreWin32HandleKHR( VkDevice client_device, const VkImportSemaphoreWin32HandleInfoKHR *handle_info )
{
    VkImportSemaphoreFdInfoKHR fd_info = {.sType = VK_STRUCTURE_TYPE_IMPORT_SEMAPHORE_FD_INFO_KHR};
    struct vulkan_device *device = vulkan_device_from_handle( client_device );
    struct semaphore *semaphore = semaphore_from_handle( handle_info->semaphore );
    D3DKMT_HANDLE local, global = 0;
    VkResult res = VK_SUCCESS;
    HANDLE shared = NULL;

    TRACE( "device %p, handle_info %p\n", device, handle_info );

    switch (handle_info->handleType)
    {
    case VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_WIN32_KMT_BIT:
        global = PtrToUlong( handle_info->handle );
        if (!(local = d3dkmt_open_sync( global, NULL ))) return VK_ERROR_INVALID_EXTERNAL_HANDLE;
        break;
    case VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_WIN32_BIT:
    case VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_D3D12_FENCE_BIT:
        if (handle_info->name && !(shared = open_shared_semaphore_from_name( handle_info->name )))
            return VK_ERROR_INVALID_EXTERNAL_HANDLE;
        else if (!(shared = handle_info->handle) || NtDuplicateObject( NtCurrentProcess(), shared, NtCurrentProcess(), &shared,
                                                                       0, 0, DUPLICATE_SAME_ATTRIBUTES | DUPLICATE_SAME_ACCESS ))
            return VK_ERROR_INVALID_EXTERNAL_HANDLE;

        if (!(local = d3dkmt_open_sync( 0, shared )))
        {
            NtClose( shared );
            return VK_ERROR_INVALID_EXTERNAL_HANDLE;
        }
        break;
    default:
        FIXME( "Unsupported handle type %#x\n", handle_info->handleType );
        return VK_ERROR_INVALID_EXTERNAL_HANDLE;
    }

    if ((fd_info.fd = d3dkmt_object_get_fd( local )) < 0) res = VK_ERROR_INVALID_EXTERNAL_HANDLE;
    else
    {
        fd_info.handleType = get_host_external_semaphore_type();
        fd_info.semaphore = semaphore->obj.host.semaphore;
        fd_info.flags = handle_info->flags;
        res = device->p_vkImportSemaphoreFdKHR( device->host.device, &fd_info );
    }

    if (res || handle_info->flags & VK_SEMAPHORE_IMPORT_TEMPORARY_BIT)
    {
        /* FIXME: Should we still keep the temporary handles for vkGetSemaphoreWin32HandleKHR? */
        if (shared) NtClose( shared );
        d3dkmt_destroy_sync( local );
    }
    else
    {
        if (semaphore->shared) NtClose( semaphore->shared );
        d3dkmt_destroy_sync( semaphore->local );
        semaphore->shared = shared;
        semaphore->global = global;
        semaphore->local = local;
    }
    return res;
}

static void get_physical_device_external_semaphore_properties( struct vulkan_physical_device *physical_device, const VkPhysicalDeviceExternalSemaphoreInfo *client_semaphore_info,
                                                               VkExternalSemaphoreProperties *semaphore_properties, PFN_vkGetPhysicalDeviceExternalSemaphoreProperties p_vkGetPhysicalDeviceExternalSemaphoreProperties )
{
    VkPhysicalDeviceExternalSemaphoreInfo *semaphore_info = (VkPhysicalDeviceExternalSemaphoreInfo *)client_semaphore_info; /* cast away const, it has been copied in the thunks */
    VkExternalSemaphoreHandleTypeFlagBits handle_type;

    handle_type = semaphore_info->handleType;
    if (semaphore_info->handleType & EXTERNAL_SEMAPHORE_WIN32_BITS) semaphore_info->handleType = get_host_external_semaphore_type();

    p_vkGetPhysicalDeviceExternalSemaphoreProperties( physical_device->host.physical_device, semaphore_info, semaphore_properties );
    semaphore_properties->compatibleHandleTypes = handle_type;
    semaphore_properties->exportFromImportedHandleTypes = handle_type;
}

static void win32u_vkGetPhysicalDeviceExternalSemaphoreProperties( VkPhysicalDevice client_physical_device, const VkPhysicalDeviceExternalSemaphoreInfo *semaphore_info,
                                                                   VkExternalSemaphoreProperties *semaphore_properties )
{
    struct vulkan_physical_device *physical_device = vulkan_physical_device_from_handle( client_physical_device );
    struct vulkan_instance *instance = physical_device->instance;

    TRACE( "physical_device %p, semaphore_info %p, semaphore_properties %p\n", physical_device, semaphore_info, semaphore_properties );

    get_physical_device_external_semaphore_properties( physical_device, semaphore_info, semaphore_properties, instance->p_vkGetPhysicalDeviceExternalSemaphoreProperties );
}

static void win32u_vkGetPhysicalDeviceExternalSemaphorePropertiesKHR( VkPhysicalDevice client_physical_device, const VkPhysicalDeviceExternalSemaphoreInfo *semaphore_info,
                                                                      VkExternalSemaphoreProperties *semaphore_properties )
{
    struct vulkan_physical_device *physical_device = vulkan_physical_device_from_handle( client_physical_device );
    struct vulkan_instance *instance = physical_device->instance;

    TRACE( "physical_device %p, semaphore_info %p, semaphore_properties %p\n", physical_device, semaphore_info, semaphore_properties );

    get_physical_device_external_semaphore_properties( physical_device, semaphore_info, semaphore_properties, instance->p_vkGetPhysicalDeviceExternalSemaphorePropertiesKHR );
}

static VkResult win32u_vkCreateFence( VkDevice client_device, const VkFenceCreateInfo *client_create_info, const VkAllocationCallbacks *allocator, VkFence *ret )
{
    VkFenceCreateInfo *create_info = (VkFenceCreateInfo *)client_create_info; /* cast away const, chain has been copied in the thunks */
    struct vulkan_device *device = vulkan_device_from_handle( client_device );
    VkExportSemaphoreWin32HandleInfoKHR export_win32 = {.dwAccess = GENERIC_ALL};
    VkBaseOutStructure **next, *prev = (VkBaseOutStructure *)create_info;
    struct vulkan_instance *instance = device->physical_device->instance;
    VkExportFenceCreateInfoKHR *export_info = NULL;
    BOOL nt_shared = FALSE;
    struct fence *fence;
    VkFence host_fence;
    VkResult res;

    TRACE( "device %p, create_info %p, allocator %p, ret %p\n", device, create_info, allocator, ret );

    for (next = &prev->pNext; *next; prev = *next, next = &(*next)->pNext)
    {
        switch ((*next)->sType)
        {
        case VK_STRUCTURE_TYPE_EXPORT_FENCE_CREATE_INFO:
            export_info = (VkExportFenceCreateInfoKHR *)*next;
            if (!(export_info->handleTypes & EXTERNAL_FENCE_WIN32_BITS))
                FIXME( "Unsupported handle types %#x\n", export_info->handleTypes );
            else
            {
                nt_shared = !(export_info->handleTypes & VK_EXTERNAL_FENCE_HANDLE_TYPE_OPAQUE_WIN32_KMT_BIT);
                export_info->handleTypes = get_host_external_fence_type();
            }
            break;
        case VK_STRUCTURE_TYPE_EXPORT_FENCE_WIN32_HANDLE_INFO_KHR:
        {
            VkExportFenceWin32HandleInfoKHR *fence_win32 = (VkExportFenceWin32HandleInfoKHR *)*next;
            export_win32.pAttributes = fence_win32->pAttributes;
            export_win32.dwAccess = fence_win32->dwAccess;
            export_win32.name = fence_win32->name;
            *next = (*next)->pNext; next = &prev;
            break;
        }
        default: FIXME( "Unhandled sType %u.\n", (*next)->sType ); break;
        }
    }

    if (!(fence = calloc( 1, sizeof(*fence) ))) return VK_ERROR_OUT_OF_HOST_MEMORY;

    if ((res = device->p_vkCreateFence( device->host.device, create_info, NULL /* allocator */, &host_fence )))
    {
        free( fence );
        return res;
    }

    if (export_info)
    {
        VkFenceGetFdInfoKHR fd_info = {.sType = VK_STRUCTURE_TYPE_FENCE_GET_FD_INFO_KHR, .fence = host_fence};
        int fd = -1;

        switch ((fd_info.handleType = get_host_external_fence_type()))
        {
        case VK_EXTERNAL_FENCE_HANDLE_TYPE_OPAQUE_FD_BIT:
            if ((res = device->p_vkGetFenceFdKHR( device->host.device, &fd_info, &fd ))) goto failed;
            break;
        default:
            FIXME( "Unsupported handle type %#x\n", fd_info.handleType );
            break;
        }

        fence->local = d3dkmt_create_sync( fd, nt_shared ? NULL : &fence->global );
        close( fd );

        if (!fence->local) goto failed;
        if (nt_shared && !(fence->shared = create_shared_semaphore_handle( fence->local, &export_win32 ))) goto failed;
    }

    vulkan_object_init( &fence->obj.obj, host_fence );
    instance->p_insert_object( instance, &fence->obj.obj );

    *ret = fence->obj.client.fence;
    return res;

failed:
    WARN( "Failed to create fence, res %d\n", res );
    device->p_vkDestroyFence( device->host.device, host_fence, NULL );
    d3dkmt_destroy_sync( fence->local );
    free( fence );
    return VK_ERROR_OUT_OF_HOST_MEMORY;
}

static void win32u_vkDestroyFence( VkDevice client_device, VkFence client_fence, const VkAllocationCallbacks *allocator )
{
    struct vulkan_device *device = vulkan_device_from_handle( client_device );
    struct fence *fence = fence_from_handle( client_fence );
    struct vulkan_instance *instance = device->physical_device->instance;

    TRACE( "device %p, fence %p, allocator %p\n", device, fence, allocator );

    if (!client_fence) return;

    device->p_vkDestroyFence( device->host.device, fence->obj.host.fence, NULL /* allocator */ );
    instance->p_remove_object( instance, &fence->obj.obj );

    if (fence->shared) NtClose( fence->shared );
    d3dkmt_destroy_sync( fence->local );
    free( fence );
}

static VkResult win32u_vkGetFenceWin32HandleKHR( VkDevice client_device, const VkFenceGetWin32HandleInfoKHR *handle_info, HANDLE *handle )
{
    struct vulkan_device *device = vulkan_device_from_handle( client_device );
    struct fence *fence = fence_from_handle( handle_info->fence );

    TRACE( "device %p, handle_info %p, handle %p\n", device, handle_info, handle );

    switch (handle_info->handleType)
    {
    case VK_EXTERNAL_FENCE_HANDLE_TYPE_OPAQUE_WIN32_KMT_BIT:
        TRACE( "Returning global D3DKMT handle %#x\n", fence->global );
        *handle = UlongToPtr( fence->global );
        return VK_SUCCESS;

    case VK_EXTERNAL_FENCE_HANDLE_TYPE_OPAQUE_WIN32_BIT:
        NtDuplicateObject( NtCurrentProcess(), fence->shared, NtCurrentProcess(), handle, 0, 0, DUPLICATE_SAME_ATTRIBUTES | DUPLICATE_SAME_ACCESS );
        TRACE( "Returning NT shared handle %p -> %p\n", fence->shared, *handle );
        return VK_SUCCESS;

    default:
        FIXME( "Unsupported handle type %#x\n", handle_info->handleType );
        return VK_ERROR_INCOMPATIBLE_DRIVER;
    }
}

static VkResult win32u_vkImportFenceWin32HandleKHR( VkDevice client_device, const VkImportFenceWin32HandleInfoKHR *handle_info )
{
    VkImportFenceFdInfoKHR fd_info = {.sType = VK_STRUCTURE_TYPE_IMPORT_FENCE_FD_INFO_KHR};
    struct vulkan_device *device = vulkan_device_from_handle( client_device );
    struct fence *fence = fence_from_handle( handle_info->fence );
    D3DKMT_HANDLE local, global = 0;
    HANDLE shared = NULL;
    VkResult res;

    TRACE( "device %p, handle_info %p\n", device, handle_info );

    switch (handle_info->handleType)
    {
    case VK_EXTERNAL_FENCE_HANDLE_TYPE_OPAQUE_WIN32_KMT_BIT:
        global = PtrToUlong( handle_info->handle );
        if (!(local = d3dkmt_open_sync( global, NULL ))) return VK_ERROR_INVALID_EXTERNAL_HANDLE;
        break;
    case VK_EXTERNAL_FENCE_HANDLE_TYPE_OPAQUE_WIN32_BIT:
        if (handle_info->name && !(shared = open_shared_semaphore_from_name( handle_info->name )))
            return VK_ERROR_INVALID_EXTERNAL_HANDLE;
        else if (!(shared = handle_info->handle) || NtDuplicateObject( NtCurrentProcess(), shared, NtCurrentProcess(), &shared,
                                                                       0, 0, DUPLICATE_SAME_ATTRIBUTES | DUPLICATE_SAME_ACCESS ))
            return VK_ERROR_INVALID_EXTERNAL_HANDLE;

        if (!(local = d3dkmt_open_sync( 0, shared )))
        {
            NtClose( shared );
            return VK_ERROR_INVALID_EXTERNAL_HANDLE;
        }
        break;
    default:
        FIXME( "Unsupported handle type %#x\n", handle_info->handleType );
        return VK_ERROR_INVALID_EXTERNAL_HANDLE;
    }

    if ((fd_info.fd = d3dkmt_object_get_fd( local )) < 0) res = VK_ERROR_INVALID_EXTERNAL_HANDLE;
    else
    {
        fd_info.handleType = get_host_external_fence_type();
        fd_info.fence = fence->obj.host.fence;
        fd_info.flags = handle_info->flags;
        res = device->p_vkImportFenceFdKHR( device->host.device, &fd_info );
    }

    if (res || handle_info->flags & VK_FENCE_IMPORT_TEMPORARY_BIT)
    {
        /* FIXME: Should we still keep the temporary handles for vkGetFenceWin32HandleKHR? */
        if (shared) NtClose( shared );
        d3dkmt_destroy_sync( local );
    }
    else
    {
        if (fence->shared) NtClose( fence->shared );
        if (fence->local) d3dkmt_destroy_sync( fence->local );
        fence->shared = shared;
        fence->global = global;
        fence->local = local;
    }
    return VK_SUCCESS;
}

static void get_physical_device_external_fence_properties( struct vulkan_physical_device *physical_device, const VkPhysicalDeviceExternalFenceInfo *client_fence_info,
                                                           VkExternalFenceProperties *fence_properties, PFN_vkGetPhysicalDeviceExternalFenceProperties p_vkGetPhysicalDeviceExternalFenceProperties )
{
    VkPhysicalDeviceExternalFenceInfo *fence_info = (VkPhysicalDeviceExternalFenceInfo *)client_fence_info; /* cast away const, it has been copied in the thunks */
    VkExternalFenceHandleTypeFlagBits handle_type;

    handle_type = fence_info->handleType;
    if (fence_info->handleType & EXTERNAL_FENCE_WIN32_BITS) fence_info->handleType = get_host_external_fence_type();

    p_vkGetPhysicalDeviceExternalFenceProperties( physical_device->host.physical_device, fence_info, fence_properties );
    fence_properties->compatibleHandleTypes = handle_type;
    fence_properties->exportFromImportedHandleTypes = handle_type;
}

static void win32u_vkGetPhysicalDeviceExternalFenceProperties( VkPhysicalDevice client_physical_device, const VkPhysicalDeviceExternalFenceInfo *fence_info,
                                                               VkExternalFenceProperties *fence_properties )
{
    struct vulkan_physical_device *physical_device = vulkan_physical_device_from_handle( client_physical_device );
    struct vulkan_instance *instance = physical_device->instance;

    TRACE( "physical_device %p, fence_info %p, fence_properties %p\n", physical_device, fence_info, fence_properties );

    get_physical_device_external_fence_properties( physical_device, fence_info, fence_properties, instance->p_vkGetPhysicalDeviceExternalFenceProperties );
}

static void win32u_vkGetPhysicalDeviceExternalFencePropertiesKHR( VkPhysicalDevice client_physical_device, const VkPhysicalDeviceExternalFenceInfo *fence_info,
                                                                  VkExternalFenceProperties *fence_properties )
{
    struct vulkan_physical_device *physical_device = vulkan_physical_device_from_handle( client_physical_device );
    struct vulkan_instance *instance = physical_device->instance;

    TRACE( "physical_device %p, fence_info %p, fence_properties %p\n", physical_device, fence_info, fence_properties );

    get_physical_device_external_fence_properties( physical_device, fence_info, fence_properties, instance->p_vkGetPhysicalDeviceExternalFencePropertiesKHR );
}

#if defined(__SWITCH__) && defined(WINE_NX_MESA_SWITCH)
static pthread_mutex_t nx_screen_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t nx_screen_idle = PTHREAD_COND_INITIALIZER;
static unsigned int nx_screen_users;
static BOOL nx_screen_waiting;
static struct swapchain *nx_screen_swapchain;

static BOOL nx_screen_enter( struct swapchain *swapchain )
{
    BOOL usable;

    pthread_mutex_lock( &nx_screen_lock );
    while (nx_screen_waiting) pthread_cond_wait( &nx_screen_idle, &nx_screen_lock );
    if ((usable = !swapchain->nx_displaced)) nx_screen_users++;
    pthread_mutex_unlock( &nx_screen_lock );
    return usable;
}

static void nx_screen_leave( void )
{
    pthread_mutex_lock( &nx_screen_lock );
    if (!--nx_screen_users) pthread_cond_broadcast( &nx_screen_idle );
    pthread_mutex_unlock( &nx_screen_lock );
}

/* Takes the window from a swapchain and leaves it its images. The program may
 * be drawing in the one it acquired, and the GPU in those before, until it has
 * heard that the swapchain is out of date and destroys it. The driver does that
 * for a swapchain which is replaced, even by one that cannot be made; the one
 * asked for here is destroyed at once and nothing ever used it. */
static void nx_retire_swapchain( struct vulkan_device *device, struct swapchain *swapchain )
{
    VkSwapchainCreateInfoKHR info = {.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
    VkSwapchainKHR next = VK_NULL_HANDLE;
    VkResult res;

    info.surface = swapchain->surface->obj.host.surface;
    info.minImageCount = 3;     /* the window's */
    info.imageFormat = swapchain->nx_format;
    info.imageExtent = swapchain->nx_extent;
    info.imageArrayLayers = 1;
    info.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    info.preTransform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
    info.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    info.presentMode = VK_PRESENT_MODE_FIFO_KHR;
    info.oldSwapchain = swapchain->obj.host.swapchain;
    if ((res = device->p_vkCreateSwapchainKHR( device->host.device, &info, NULL, &next )))
        nx_vk_trace( "[NXVK] the swapchain that loses the screen was replaced by none: %d", res );
    else device->p_vkDestroySwapchainKHR( device->host.device, next, NULL );
}

static void nx_displace_swapchain( struct swapchain *swapchain )
{
    nx_screen_waiting = TRUE;
    while (nx_screen_users) pthread_cond_wait( &nx_screen_idle, &nx_screen_lock );
    /* Frame generation's thread is another user of the screen's images. */
    wine_nx_framegen_halt( swapchain->nx_framegen );
    nx_retire_swapchain( swapchain->nx_device, swapchain );
    if (swapchain->nx_loupe_usable) wine_nx_loupe_drawable_add( -1 );
    swapchain->nx_loupe_usable = FALSE;
    swapchain->nx_displaced = TRUE;
    nx_swapchain_gone();
    nx_screen_waiting = FALSE;
    pthread_cond_broadcast( &nx_screen_idle );
}

void wine_nx_vk_displace_screen(void)
{
    struct swapchain *swapchain;
    BOOL displaced = FALSE;

    pthread_mutex_lock( &nx_screen_lock );
    swapchain = nx_screen_swapchain;
    if (swapchain && !swapchain->nx_displaced && !swapchain->nx_device->extensions.has_VK_KHR_present_wait &&
        !swapchain->nx_device->extensions.has_VK_KHR_present_wait2)
    {
        nx_displace_swapchain( swapchain );
        displaced = TRUE;
    }
    pthread_mutex_unlock( &nx_screen_lock );
    if (displaced)
        nx_vk_trace( "[NXVK] a window was drawn with GDI over the Vulkan swapchain; the compositor shows the windows "
                     "until the program presents again" );
}

static VkResult nx_vkCreateSwapchainKHR( VkDevice client_device, const VkSwapchainCreateInfoKHR *create_info,
                                         const VkAllocationCallbacks *allocator, VkSwapchainKHR *ret )
{
    struct swapchain *swapchain;
    VkResult res;

    pthread_mutex_lock( &nx_screen_lock );
    while (nx_screen_waiting) pthread_cond_wait( &nx_screen_idle, &nx_screen_lock );
    if (!(res = win32u_vkCreateSwapchainKHR( client_device, create_info, allocator, ret )))
    {
        swapchain = swapchain_from_handle( *ret );
        swapchain->nx_device = vulkan_device_from_handle( client_device );
        nx_screen_swapchain = swapchain;
    }
    pthread_mutex_unlock( &nx_screen_lock );
    return res;
}

static void nx_vkDestroySwapchainKHR( VkDevice client_device, VkSwapchainKHR client_swapchain,
                                      const VkAllocationCallbacks *allocator )
{
    pthread_mutex_lock( &nx_screen_lock );
    while (nx_screen_waiting) pthread_cond_wait( &nx_screen_idle, &nx_screen_lock );
    if (client_swapchain && nx_screen_swapchain == swapchain_from_handle( client_swapchain ))
        nx_screen_swapchain = NULL;
    pthread_mutex_unlock( &nx_screen_lock );
    win32u_vkDestroySwapchainKHR( client_device, client_swapchain, allocator );
}

/* An acquire that waits holds the screen for a slice at a time. A program
 * that acquires on one thread and presents on another (DXVK before 2.0, as
 * DXVK-Sarek) can wait in the acquire for the image a present will give back;
 * a window drawn with GDI meanwhile displaces the swapchain, which waits for
 * the acquire to leave and holds the present back, and neither the picture
 * nor the compositor moved again. Between slices the displacement goes ahead:
 * the acquire then answers VK_ERROR_OUT_OF_DATE_KHR, and the present is
 * refused, as for any displaced swapchain. */
#define NX_ACQUIRE_SLICE_NS 2000000ull

static uint64_t nx_acquire_deadline( uint64_t timeout )
{
    struct timespec now;
    uint64_t current;

    if (timeout == UINT64_MAX || clock_gettime( CLOCK_MONOTONIC, &now )) return UINT64_MAX;
    current = (uint64_t)now.tv_sec * 1000000000ull + now.tv_nsec;
    return timeout > UINT64_MAX - current ? UINT64_MAX : current + timeout;
}

/* The next slice to wait, 0 once the deadline is past. */
static uint64_t nx_acquire_slice( uint64_t deadline )
{
    struct timespec now;
    uint64_t current;

    if (deadline == UINT64_MAX || clock_gettime( CLOCK_MONOTONIC, &now )) return NX_ACQUIRE_SLICE_NS;
    current = (uint64_t)now.tv_sec * 1000000000ull + now.tv_nsec;
    if (current >= deadline) return 0;
    return deadline - current < NX_ACQUIRE_SLICE_NS ? deadline - current : NX_ACQUIRE_SLICE_NS;
}

static VkResult nx_vkAcquireNextImageKHR( VkDevice client_device, VkSwapchainKHR client_swapchain, uint64_t timeout,
                                          VkSemaphore client_semaphore, VkFence client_fence, uint32_t *image_index )
{
    struct swapchain *swapchain = swapchain_from_handle( client_swapchain );
    uint64_t deadline = nx_acquire_deadline( timeout ), slice = timeout;
    VkResult res;

    for (;;)
    {
        if (!nx_screen_enter( swapchain )) return VK_ERROR_OUT_OF_DATE_KHR;
        if (timeout) slice = nx_acquire_slice( deadline );
        if (timeout && !slice)
        {
            nx_screen_leave();
            return VK_TIMEOUT;
        }
        res = win32u_vkAcquireNextImageKHR( client_device, client_swapchain, slice, client_semaphore, client_fence,
                                            image_index );
        nx_screen_leave();
        if (res != VK_TIMEOUT || !timeout) return res;
    }
}

static VkResult nx_vkAcquireNextImage2KHR( VkDevice client_device, const VkAcquireNextImageInfoKHR *acquire_info,
                                           uint32_t *image_index )
{
    struct swapchain *swapchain = swapchain_from_handle( acquire_info->swapchain );
    VkAcquireNextImageInfoKHR info = *acquire_info;
    uint64_t deadline = nx_acquire_deadline( acquire_info->timeout );
    VkResult res;

    for (;;)
    {
        if (!nx_screen_enter( swapchain )) return VK_ERROR_OUT_OF_DATE_KHR;
        if (acquire_info->timeout) info.timeout = nx_acquire_slice( deadline );
        if (acquire_info->timeout && !info.timeout)
        {
            nx_screen_leave();
            return VK_TIMEOUT;
        }
        res = win32u_vkAcquireNextImage2KHR( client_device, &info, image_index );
        nx_screen_leave();
        if (res != VK_TIMEOUT || !acquire_info->timeout) return res;
    }
}

/* The program's present is not shown: its semaphores are waited for and its
 * fences signalled, as if it had been. The semaphores are still the program's
 * handles; the thunks have made the fences the host's. */
static VkResult nx_present_refused( VkQueue client_queue, const VkPresentInfoKHR *present_info )
{
    const VkSwapchainPresentFenceInfoKHR *fences = find_next_struct( (const void *)present_info,
                                                                     VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_FENCE_INFO_KHR );
    struct vulkan_queue *queue = vulkan_queue_from_handle( client_queue );
    struct vulkan_device *device = queue->device;
    VkSubmitInfo submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO };
    VkPipelineStageFlags stack_stages[16], *stages = stack_stages;
    VkSemaphore stack_waits[16], *waits = stack_waits;
    uint32_t count = present_info->waitSemaphoreCount;

    if (count > ARRAY_SIZE(stack_waits))
    {
        waits = malloc( count * sizeof(*waits) );
        stages = malloc( count * sizeof(*stages) );
        if (!waits || !stages)
        {
            free( waits );
            free( stages );
            count = 0;
            waits = stack_waits;
            stages = stack_stages;
        }
    }
    submit.waitSemaphoreCount = count;
    for (uint32_t i = 0; i < count; ++i)
    {
        waits[i] = vulkan_semaphore_from_handle( present_info->pWaitSemaphores[i] )->host.semaphore;
        stages[i] = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    }
    submit.pWaitSemaphores = waits;
    submit.pWaitDstStageMask = stages;
    device->p_vkQueueSubmit( queue->host.queue, 1, &submit,
                             fences && fences->swapchainCount ? fences->pFences[0] : VK_NULL_HANDLE );
    if (waits != stack_waits)
    {
        free( waits );
        free( stages );
    }
    for (uint32_t i = 1; fences && i < fences->swapchainCount; ++i)
        if (fences->pFences[i]) device->p_vkQueueSubmit( queue->host.queue, 0, NULL, fences->pFences[i] );
    for (uint32_t i = 0; present_info->pResults && i < present_info->swapchainCount; ++i)
        present_info->pResults[i] = VK_ERROR_OUT_OF_DATE_KHR;
    return VK_ERROR_OUT_OF_DATE_KHR;
}

/* Whether a present fits frame generation, when a swapchain of it goes through
 * that: one swapchain, on a queue of the family its commands were made for.
 * If not the program is to make its swapchains again, which go without it. */
static BOOL nx_framegen_presentable( VkQueue client_queue, const VkPresentInfoKHR *present_info )
{
    struct vulkan_queue *queue = vulkan_queue_from_handle( client_queue );

    for (uint32_t i = 0; i < present_info->swapchainCount; ++i)
    {
        struct swapchain *swapchain = swapchain_from_handle( present_info->pSwapchains[i] );

        if (!swapchain->nx_framegen) continue;
        if (present_info->swapchainCount == 1 && queue->info.queueFamilyIndex == swapchain->nx_framegen_device->family)
            continue;
        if (!swapchain->nx_framegen_device->refused)
            nx_vk_trace( "[FRAMEGEN] not for this program: it presents %u swapchains at once, on queue family %u",
                         present_info->swapchainCount, queue->info.queueFamilyIndex );
        swapchain->nx_framegen_device->refused = TRUE;
        return FALSE;
    }
    return TRUE;
}

static VkResult nx_vkQueuePresentKHR( VkQueue client_queue, const VkPresentInfoKHR *present_info )
{
    uint32_t entered = 0;
    VkResult res;

    while (entered < present_info->swapchainCount &&
           nx_screen_enter( swapchain_from_handle( present_info->pSwapchains[entered] ) ))
        entered++;
    if (entered == present_info->swapchainCount && nx_framegen_presentable( client_queue, present_info ))
        res = win32u_vkQueuePresentKHR( client_queue, present_info );
    else res = nx_present_refused( client_queue, present_info );
    while (entered--) nx_screen_leave();
    return res;
}
#else
#define nx_vkAcquireNextImage2KHR win32u_vkAcquireNextImage2KHR
#define nx_vkAcquireNextImageKHR win32u_vkAcquireNextImageKHR
#define nx_vkCreateSwapchainKHR win32u_vkCreateSwapchainKHR
#define nx_vkDestroySwapchainKHR win32u_vkDestroySwapchainKHR
#define nx_vkQueuePresentKHR win32u_vkQueuePresentKHR
#endif

static struct vulkan_funcs vulkan_funcs =
{
    .p_vkAcquireNextImage2KHR = nx_vkAcquireNextImage2KHR,
    .p_vkAcquireNextImageKHR = nx_vkAcquireNextImageKHR,
    .p_vkAllocateMemory = win32u_vkAllocateMemory,
    .p_vkCreateBuffer = win32u_vkCreateBuffer,
    .p_vkCreateDevice = win32u_vkCreateDevice,
    .p_vkCreateFence = win32u_vkCreateFence,
    .p_vkCreateImage = win32u_vkCreateImage,
    .p_vkCreateInstance = win32u_vkCreateInstance,
    .p_vkCreateSemaphore = win32u_vkCreateSemaphore,
    .p_vkCreateSwapchainKHR = nx_vkCreateSwapchainKHR,
    .p_vkCreateWin32SurfaceKHR = win32u_vkCreateWin32SurfaceKHR,
    .p_vkDestroyDevice = win32u_vkDestroyDevice,
    .p_vkDestroyFence = win32u_vkDestroyFence,
    .p_vkDestroyInstance = win32u_vkDestroyInstance,
    .p_vkDestroySemaphore = win32u_vkDestroySemaphore,
    .p_vkDestroySurfaceKHR = win32u_vkDestroySurfaceKHR,
    .p_vkDestroySwapchainKHR = nx_vkDestroySwapchainKHR,
    .p_vkFreeMemory = win32u_vkFreeMemory,
    .p_vkGetDeviceBufferMemoryRequirements = win32u_vkGetDeviceBufferMemoryRequirements,
    .p_vkGetDeviceBufferMemoryRequirementsKHR = win32u_vkGetDeviceBufferMemoryRequirements,
    .p_vkGetDeviceImageMemoryRequirements = win32u_vkGetDeviceImageMemoryRequirements,
    .p_vkGetDeviceQueue = win32u_vkGetDeviceQueue,
    .p_vkGetDeviceQueue2 = win32u_vkGetDeviceQueue2,
    .p_vkGetFenceWin32HandleKHR = win32u_vkGetFenceWin32HandleKHR,
    .p_vkGetMemoryWin32HandleKHR = win32u_vkGetMemoryWin32HandleKHR,
    .p_vkGetMemoryWin32HandlePropertiesKHR = win32u_vkGetMemoryWin32HandlePropertiesKHR,
    .p_vkGetPhysicalDeviceExternalBufferProperties = win32u_vkGetPhysicalDeviceExternalBufferProperties,
    .p_vkGetPhysicalDeviceExternalBufferPropertiesKHR = win32u_vkGetPhysicalDeviceExternalBufferPropertiesKHR,
    .p_vkGetPhysicalDeviceExternalFenceProperties = win32u_vkGetPhysicalDeviceExternalFenceProperties,
    .p_vkGetPhysicalDeviceExternalFencePropertiesKHR = win32u_vkGetPhysicalDeviceExternalFencePropertiesKHR,
    .p_vkGetPhysicalDeviceExternalSemaphoreProperties = win32u_vkGetPhysicalDeviceExternalSemaphoreProperties,
    .p_vkGetPhysicalDeviceExternalSemaphorePropertiesKHR = win32u_vkGetPhysicalDeviceExternalSemaphorePropertiesKHR,
    .p_vkGetPhysicalDeviceImageFormatProperties2 = win32u_vkGetPhysicalDeviceImageFormatProperties2,
    .p_vkGetPhysicalDeviceImageFormatProperties2KHR = win32u_vkGetPhysicalDeviceImageFormatProperties2KHR,
    .p_vkGetPhysicalDevicePresentRectanglesKHR = win32u_vkGetPhysicalDevicePresentRectanglesKHR,
    .p_vkGetPhysicalDeviceProperties = win32u_vkGetPhysicalDeviceProperties,
    .p_vkGetPhysicalDeviceProperties2 = win32u_vkGetPhysicalDeviceProperties2,
    .p_vkGetPhysicalDeviceProperties2KHR = win32u_vkGetPhysicalDeviceProperties2KHR,
    .p_vkGetPhysicalDeviceSurfaceCapabilities2KHR = win32u_vkGetPhysicalDeviceSurfaceCapabilities2KHR,
    .p_vkGetPhysicalDeviceSurfaceCapabilitiesKHR = win32u_vkGetPhysicalDeviceSurfaceCapabilitiesKHR,
    .p_vkGetPhysicalDeviceSurfaceFormats2KHR = win32u_vkGetPhysicalDeviceSurfaceFormats2KHR,
    .p_vkGetPhysicalDeviceSurfaceFormatsKHR = win32u_vkGetPhysicalDeviceSurfaceFormatsKHR,
    .p_vkGetPhysicalDeviceWin32PresentationSupportKHR = win32u_vkGetPhysicalDeviceWin32PresentationSupportKHR,
    .p_vkGetSemaphoreWin32HandleKHR = win32u_vkGetSemaphoreWin32HandleKHR,
    .p_vkGetSwapchainImagesKHR = win32u_vkGetSwapchainImagesKHR,
    .p_vkImportFenceWin32HandleKHR = win32u_vkImportFenceWin32HandleKHR,
    .p_vkImportSemaphoreWin32HandleKHR = win32u_vkImportSemaphoreWin32HandleKHR,
    .p_vkMapMemory = win32u_vkMapMemory,
    .p_vkMapMemory2KHR = win32u_vkMapMemory2KHR,
    .p_vkQueuePresentKHR = nx_vkQueuePresentKHR,
    .p_vkQueueSubmit = win32u_vkQueueSubmit,
    .p_vkQueueSubmit2 = win32u_vkQueueSubmit2,
    .p_vkQueueSubmit2KHR = win32u_vkQueueSubmit2KHR,
    .p_vkUnmapMemory = win32u_vkUnmapMemory,
    .p_vkUnmapMemory2KHR = win32u_vkUnmapMemory2KHR,
};

static VkResult nulldrv_vulkan_surface_create( struct client_surface *client, const struct vulkan_instance *instance,
                                               VkSurfaceKHR *surface )
{
    VkHeadlessSurfaceCreateInfoEXT create_info = {.sType = VK_STRUCTURE_TYPE_HEADLESS_SURFACE_CREATE_INFO_EXT};
    return instance->p_vkCreateHeadlessSurfaceEXT( instance->host.instance, &create_info, NULL, surface );
}

static VkBool32 nulldrv_get_physical_device_presentation_support( struct vulkan_physical_device *physical_device, uint32_t queue )
{
    return VK_TRUE;
}

static void nulldrv_map_instance_extensions( struct vulkan_instance_extensions *extensions )
{
    if (extensions->has_VK_KHR_win32_surface) extensions->has_VK_EXT_headless_surface = 1;
    if (extensions->has_VK_EXT_headless_surface) extensions->has_VK_KHR_win32_surface = 1;
}

static void nulldrv_map_device_extensions( struct vulkan_device_extensions *extensions )
{
    if (extensions->has_VK_KHR_external_memory_win32) extensions->has_VK_KHR_external_memory_fd = 1;
    if (extensions->has_VK_KHR_external_memory_fd) extensions->has_VK_KHR_external_memory_win32 = 1;
    if (extensions->has_VK_KHR_external_semaphore_win32) extensions->has_VK_KHR_external_semaphore_fd = 1;
    if (extensions->has_VK_KHR_external_semaphore_fd) extensions->has_VK_KHR_external_semaphore_win32 = 1;
    if (extensions->has_VK_KHR_external_fence_win32) extensions->has_VK_KHR_external_fence_fd = 1;
    if (extensions->has_VK_KHR_external_fence_fd) extensions->has_VK_KHR_external_fence_win32 = 1;
}

static const struct vulkan_driver_funcs nulldrv_funcs =
{
    .p_vulkan_surface_create = nulldrv_vulkan_surface_create,
    .p_get_physical_device_presentation_support = nulldrv_get_physical_device_presentation_support,
    .p_map_instance_extensions = nulldrv_map_instance_extensions,
    .p_map_device_extensions = nulldrv_map_device_extensions,
};

static void vulkan_driver_init(void)
{
    UINT status;

    if ((status = user_driver->pVulkanInit( WINE_VULKAN_DRIVER_VERSION, vulkan_handle, &driver_funcs )) &&
        status != STATUS_NOT_IMPLEMENTED)
    {
        ERR( "Failed to initialize the driver vulkan functions, status %#x\n", status );
        return;
    }

    if (status == STATUS_NOT_IMPLEMENTED) driver_funcs = &nulldrv_funcs;
}

static void vulkan_driver_load(void)
{
    static pthread_once_t init_once = PTHREAD_ONCE_INIT;
    pthread_once( &init_once, vulkan_driver_init );
}

static VkResult lazydrv_vulkan_surface_create( struct client_surface *client, const struct vulkan_instance *instance,
                                               VkSurfaceKHR *surface )
{
    vulkan_driver_load();
    return driver_funcs->p_vulkan_surface_create( client, instance, surface );
}

static VkBool32 lazydrv_get_physical_device_presentation_support( struct vulkan_physical_device *physical_device, uint32_t queue )
{
    vulkan_driver_load();
    return driver_funcs->p_get_physical_device_presentation_support( physical_device, queue );
}

static void lazydrv_map_instance_extensions( struct vulkan_instance_extensions *extensions )
{
    vulkan_driver_load();
    return driver_funcs->p_map_instance_extensions( extensions );
}

static void lazydrv_map_device_extensions( struct vulkan_device_extensions *extensions )
{
    vulkan_driver_load();
    return driver_funcs->p_map_device_extensions( extensions );
}

static const struct vulkan_driver_funcs lazydrv_funcs =
{
    .p_vulkan_surface_create = lazydrv_vulkan_surface_create,
    .p_get_physical_device_presentation_support = lazydrv_get_physical_device_presentation_support,
    .p_map_instance_extensions = lazydrv_map_instance_extensions,
    .p_map_device_extensions = lazydrv_map_device_extensions,
};

static void vulkan_init_once(void)
{
    struct vulkan_instance_extensions extensions = {0};
    VkExtensionProperties *properties = NULL;
    uint32_t count = 0;
    VkResult res;

    const char *env = getenv( "WINE_DISABLE_FULLSCREEN_HACK" );
    fshack_enabled = !env || !atoi( env );

#if defined(__SWITCH__) && defined(WINE_NX_MESA_SWITCH)
    {
        static int static_vulkan;

        vulkan_handle = &static_vulkan;
        p_vkGetDeviceProcAddr = wine_nx_vkGetDeviceProcAddr;
        p_vkGetInstanceProcAddr = wine_nx_vkGetInstanceProcAddr;
    }
#else
#ifdef SONAME_LIBVULKAN
    vulkan_handle = dlopen( SONAME_LIBVULKAN, RTLD_NOW );
    if (!vulkan_handle) ERR( "Failed to load %s\n", SONAME_LIBVULKAN );
#else
    ERR( "Wine was built without Vulkan support.\n" );
#endif
    if (!vulkan_handle) return;

#define LOAD_FUNCPTR( f )                                                                          \
    if (!(p_##f = dlsym( vulkan_handle, #f )))                                                     \
    {                                                                                              \
        ERR( "Failed to find " #f "\n" );                                                          \
        dlclose( vulkan_handle );                                                                  \
        vulkan_handle = NULL;                                                                      \
        return;                                                                                    \
    }

    LOAD_FUNCPTR( vkGetDeviceProcAddr );
    LOAD_FUNCPTR( vkGetInstanceProcAddr );
#undef LOAD_FUNCPTR
#endif

    driver_funcs = &lazydrv_funcs;
    vulkan_funcs.p_vkGetInstanceProcAddr = p_vkGetInstanceProcAddr;
    vulkan_funcs.p_vkGetDeviceProcAddr = p_vkGetDeviceProcAddr;

#define LOAD_FUNCPTR( f ) p_##f = (PFN_##f)p_vkGetInstanceProcAddr( NULL, #f );
    LOAD_FUNCPTR( vkCreateInstance );
    LOAD_FUNCPTR( vkEnumerateInstanceExtensionProperties );
#undef LOAD_FUNCPTR

    do
    {
        free( properties );
        properties = NULL;
        if ((res = p_vkEnumerateInstanceExtensionProperties( NULL, &count, NULL ))) goto failed;
        if (!count || !(properties = malloc( count * sizeof(*properties) ))) goto failed;
    } while ((res = p_vkEnumerateInstanceExtensionProperties( NULL, &count, properties ) == VK_INCOMPLETE));
    if (res) goto failed;

    TRACE( "Host instance extensions:\n" );
    for (uint32_t i = 0; i < count; i++)
    {
        const char *extension = properties[i].extensionName;
#define USE_VK_EXT(x)                           \
        if (!strcmp( extension, #x ))           \
        {                                       \
            extensions.has_ ## x = 1;           \
            TRACE( "  - %s\n", extension );     \
        } else
        ALL_VK_INSTANCE_EXTS
#undef USE_VK_EXT
        WARN( "Extension %s is not supported.\n", debugstr_a(extension) );
    }
    vulkan_funcs.host_extensions = extensions;

    /* map host instance extensions for VK_KHR_win32_surface */
    driver_funcs->p_map_instance_extensions( &extensions );

    /* filter out unsupported client instance extensions */
#define USE_VK_EXT(x) vulkan_funcs.client_extensions.has_ ## x = extensions.has_ ## x;
    ALL_VK_CLIENT_INSTANCE_EXTS
#undef USE_VK_EXT

failed:
    if (res) ERR( "Failed to initialize instance extensions, res %d\n", res );
    free( properties );
}

/***********************************************************************
 *      __wine_get_vulkan_driver  (win32u.so)
 */
const struct vulkan_funcs *__wine_get_vulkan_driver( UINT version )
{
    static pthread_once_t init_once = PTHREAD_ONCE_INIT;

    if (version != WINE_VULKAN_DRIVER_VERSION)
    {
        ERR( "version mismatch, vulkan wants %u but win32u has %u\n", version, WINE_VULKAN_DRIVER_VERSION );
        return NULL;
    }

    pthread_once( &init_once, vulkan_init_once );
    if (!vulkan_handle) return NULL;
    return &vulkan_funcs;
}

/* unix side client-like instance wrapper to fit with the vulkan wrapping infrastructure */
struct instance_wrapper
{
    struct VkInstance_T client;
};

struct vulkan_instance *vulkan_instance_create( const struct vulkan_instance_extensions *extensions )
{
    const struct vulkan_funcs *funcs = __wine_get_vulkan_driver( WINE_VULKAN_DRIVER_VERSION );
    VkInstanceCreateInfo create_info = {.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    const char *extension_names[sizeof(*extensions) * 8];
    struct instance_wrapper *wrapper;
    UINT device_count = 8;
    VkResult res;

    if (!funcs) return NULL;

    create_info.ppEnabledExtensionNames = extension_names;
#define USE_VK_EXT(x) if (extensions->has_ ## x) extension_names[create_info.enabledExtensionCount++] = #x;
    ALL_VK_INSTANCE_EXTS
#undef USE_VK_EXT

    for (;;)
    {
        VkInstance instance;

        if (!(wrapper = calloc( 1, offsetof(struct instance_wrapper, client.physical_device[device_count]) ))) return NULL;
        wrapper->client.physical_device_count = device_count;
        wrapper->client.extensions = *extensions;
        instance = &wrapper->client;

        if ((res = funcs->p_vkCreateInstance( &create_info, NULL, &instance ))) break;
        if ((wrapper->client.physical_device_count <= device_count)) break;
        device_count = wrapper->client.physical_device_count;
        free( wrapper );
    }

    if (!res) return vulkan_instance_from_handle( &wrapper->client );
    WARN( "Failed to create instance, res %d\n", res );
    free( wrapper );
    return NULL;
}
