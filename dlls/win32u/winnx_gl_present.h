/* Copyright 2026 Wine-NX contributors. LGPL-2.1-or-later.
 *
 * Frame generation (horizon-wine/source/framegen.c) for OpenGL programs, the
 * same as Vulkan's and Direct3D's: vulkan.c includes this file, and what is
 * drawn over the frames, the keyboard, the menu and the cursor, is its own.
 *
 * Both of Mesa's drivers present behind win32u's back, so it is there that
 * their frames are taken:
 *
 * - Zink draws with Vulkan, and has a swapchain like any other program that
 *   does. It gets its Vulkan functions from here (horizon_zink_set_vulkan),
 *   and those of devices and swapchains are the ones below. The setting can
 *   be switched while the program runs: a present answers then that the
 *   swapchain does not fit any more, and Zink makes another.
 * - nvc0 draws in buffers of the window's own. A surface that is to have its
 *   frames shown here draws in seven others (horizon_egl_set_presenter), which
 *   are pictures of a device of NVK's as well: the two drivers lay them out
 *   alike in the same memory. A surface goes over to them and back between two
 *   frames.
 *
 * The compositor draws the desktop with OpenGL too, on the same window and
 * with the same Zink device: only what is made while a program's OpenGL has the
 * screen (wine_nx_gl_present_screen) is meant here.
 *
 * With Mesa's GL thread all of this is called by that thread, which is none of
 * Wine's: nothing here may take a user lock or trace the usual way.
 */
#include "winnx_egl_presenter.h"

extern void horizon_zink_set_vulkan( PFN_vkGetInstanceProcAddr instance_proc,
                                     PFN_vkGetDeviceProcAddr device_proc ) __attribute__((weak));

/* winnx_vulkan.c */
extern VkResult wine_nx_vk_create_surface( VkInstance host_instance, void *window, VkSurfaceKHR *host_surface );

/* A device that is no program's Vulkan: Zink's, or the one nvc0's pictures are
 * shown with. */
struct nx_gl_device
{
    struct list entry;                      /* under nx_framegen_lock */
    struct vulkan_instance instance;
    struct vulkan_physical_device physical;
    struct vulkan_device device;            /* the last, for its array of no queues */
};

static struct list nx_gl_devices = LIST_INIT( nx_gl_devices );

/* All of these are atomic: they are set and read by different threads. */
static int nx_gl_screen;        /* a program's OpenGL has the screen, */
static int nx_gl_possible;      /* with a driver whose frames can go through frame generation */
/* The picture its next frame is drawn in: */
enum
{
    NX_GL_PLAIN,                /* made while frame generation was not wanted, or not made yet; */
    NX_GL_REFUSED,              /* made without it though it was; */
    NX_GL_FRAMES                /* frame generation's */
};
static int nx_gl_picture;

static BOOL nx_gl_framegen_wanted(void)
{
    return __atomic_load_n( &wine_nx_framegen, __ATOMIC_RELAXED ) && __atomic_load_n( &nx_gl_screen, __ATOMIC_ACQUIRE ) &&
           __atomic_load_n( &nx_gl_possible, __ATOMIC_ACQUIRE ) && !wine_nx_framegen_stopped();
}

static void nx_gl_set_picture( int picture )
{
    if (__atomic_load_n( &nx_gl_screen, __ATOMIC_ACQUIRE )) __atomic_store_n( &nx_gl_picture, picture, __ATOMIC_RELEASE );
}

/* For winnx_opengl.c: the program's OpenGL gets the screen, or its surface is
 * gone. Zink can keep the swapchain it had until the program's context draws
 * somewhere else: the screen is given back without waiting for that. */
void wine_nx_gl_present_screen( int has )
{
    struct swapchain *swapchain;
    struct nx_gl_device *gl;

    __atomic_store_n( &nx_gl_picture, NX_GL_PLAIN, __ATOMIC_RELEASE );
    __atomic_store_n( &nx_gl_screen, has, __ATOMIC_RELEASE );
    if (has || wine_nx_framegen_stopped()) return;
    pthread_mutex_lock( &nx_framegen_lock );
    LIST_FOR_EACH_ENTRY( gl, &nx_gl_devices, struct nx_gl_device, entry )
        LIST_FOR_EACH_ENTRY( swapchain, &nx_framegen_swapchains, struct swapchain, nx_framegen_entry )
        {
            if (swapchain->nx_device != &gl->device) continue;
            wine_nx_framegen_halt( swapchain->nx_framegen );
            nx_overlay_gone( &gl->device, swapchain );
            gl->device.p_vkDestroySwapchainKHR( gl->device.host.device, swapchain->obj.host.swapchain, NULL );
            swapchain->obj.host.swapchain = VK_NULL_HANDLE;
        }
    pthread_mutex_unlock( &nx_framegen_lock );
}

/* What becomes of the frame the program draws now: 2 when it is one of frame
 * generation's, which shows it and draws over it itself; 1 when it is not yet,
 * and one of the next will be; 0 when none is going to be. */
int wine_nx_gl_present_state(void)
{
    const int picture = __atomic_load_n( &nx_gl_picture, __ATOMIC_ACQUIRE );

    if (picture == NX_GL_FRAMES) return 2;
    return picture == NX_GL_PLAIN && nx_gl_framegen_wanted();
}

static void nx_gl_device_init( struct nx_gl_device *gl, VkInstance host_instance )
{
    vulkan_object_init( &gl->instance.obj, (UINT_PTR)host_instance );
    gl->physical.instance = &gl->instance;
    gl->device.physical_device = &gl->physical;
#define USE_VK_FUNC( name ) gl->instance.p_##name = (void *)wine_nx_vkGetInstanceProcAddr( host_instance, #name );
    ALL_VK_INSTANCE_FUNCS
#undef USE_VK_FUNC
}

/* The device create_info asks for, with a queue for frame generation if one is
 * to be had. */
static VkResult nx_gl_device_create( struct nx_gl_device *gl, const VkDeviceCreateInfo *create_info,
                                     const VkAllocationCallbacks *allocator )
{
    const VkPhysicalDeviceFeatures2 *features2 = find_next_struct( (const void *)create_info,
                                                                   VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 );
    const VkPhysicalDeviceFeatures *features = features2 ? &features2->features : create_info->pEnabledFeatures;
    VkPhysicalDevice host_physical = gl->physical.host.physical_device;
    uint32_t family = 0, index = 0;
    VkDevice host_device = NULL;
    struct mempool pool = {0};
    VkDeviceCreateInfo with;
    VkResult res;

    if (!features || !features->shaderStorageImageWriteWithoutFormat)
        nx_vk_trace( "[FRAMEGEN] not on OpenGL's device: it is not to write the screen's images" );
    else if (nx_framegen_add_queue( &gl->physical, create_info, &pool, &with, &family, &index ))
    {
        res = gl->instance.p_vkCreateDevice( host_physical, &with, allocator, &host_device );
        if (res)
        {
            nx_vk_trace( "[FRAMEGEN] not on OpenGL's device: one more queue answered %d", res );
            host_device = NULL;
            index = 0;
        }
    }
    mem_free( &pool );
    res = host_device ? VK_SUCCESS : gl->instance.p_vkCreateDevice( host_physical, create_info, allocator, &host_device );
    if (res) return res;

    vulkan_object_init( &gl->device.obj, (UINT_PTR)host_device );
#define USE_VK_FUNC( name ) gl->device.p_##name = (void *)wine_nx_vkGetDeviceProcAddr( host_device, #name );
    ALL_VK_DEVICE_FUNCS
#undef USE_VK_FUNC
    if (index) nx_framegen_device_made( &gl->device, family, index );
    pthread_mutex_lock( &nx_framegen_lock );
    list_add_tail( &nx_gl_devices, &gl->entry );
    pthread_mutex_unlock( &nx_framegen_lock );
    return VK_SUCCESS;
}

static struct nx_gl_device *nx_gl_find( VkDevice host_device )
{
    struct nx_gl_device *gl, *found = NULL;

    pthread_mutex_lock( &nx_framegen_lock );
    LIST_FOR_EACH_ENTRY( gl, &nx_gl_devices, struct nx_gl_device, entry )
        if (gl->device.host.device == host_device) found = gl;
    pthread_mutex_unlock( &nx_framegen_lock );
    return found;
}

/* The screen's swapchain, and frame generation in front of it. create_info is
 * for the program's images, of the host's surface, and names the host's old
 * swapchain; pictures are nvc0's, count of them, where the program's are not to
 * be made. */
static VkResult nx_gl_framegen_create( struct nx_gl_device *gl, struct nx_framegen_device *framegen,
                                       const VkSwapchainCreateInfoKHR *create_info, const VkSurfaceCapabilitiesKHR *capabilities,
                                       const VkImage *pictures, uint32_t count, struct swapchain **ret )
{
    struct vulkan_device *device = &gl->device;
    VkSwapchainCreateInfoKHR info = *create_info;
    VkSwapchainKHR host_swapchain;
    struct swapchain *swapchain;
    VkPresentModeKHR mode;
    VkResult res;

    if (!(swapchain = calloc( 1, sizeof(*swapchain) ))) return VK_ERROR_OUT_OF_HOST_MEMORY;
    info.pNext = NULL;
    mode = nx_framegen_screen( capabilities, &info );
    /* The pictures are all there is on the screen, whatever alpha the program leaves in its own. */
    if (capabilities->supportedCompositeAlpha & VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR)
        info.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    info.presentMode = nx_surface_has_mode( &gl->physical, info.surface, mode ) ? mode : VK_PRESENT_MODE_FIFO_KHR;
    nx_overlay_usage( swapchain, capabilities, create_info->imageExtent.width != info.imageExtent.width ||
                                               create_info->imageExtent.height != info.imageExtent.height, &info );
    swapchain->nx_device = device;
    swapchain->nx_present_mode = info.presentMode;
    swapchain->extents = create_info->imageExtent;
    if ((res = device->p_vkCreateSwapchainKHR( device->host.device, &info, NULL, &host_swapchain )))
    {
        nx_vk_trace( "[FRAMEGEN] the screen's swapchain for OpenGL, %ux%u: %d", info.imageExtent.width,
                     info.imageExtent.height, res );
        free( swapchain );
        return res;
    }
    vulkan_object_init( &swapchain->obj.obj, host_swapchain );
    nx_place_picture( swapchain );
    if ((res = nx_framegen_start( framegen, swapchain, create_info, create_info->presentMode == VK_PRESENT_MODE_FIFO_KHR,
                                  pictures, count )))
    {
        device->p_vkDestroySwapchainKHR( device->host.device, host_swapchain, NULL );
        free( swapchain );
        return res;
    }
    if (swapchain->nx_loupe_usable) wine_nx_loupe_drawable_add( 1 );
    *ret = swapchain;
    return VK_SUCCESS;
}

static void nx_gl_swapchain_destroy( struct vulkan_device *device, struct swapchain *swapchain )
{
    /* At the program's end only the screen is given back: the rest stays as
     * its threads left it, and goes with the driver. */
    const BOOL over = wine_nx_framegen_stopped();

    if (!over)
    {
        nx_framegen_swapchain_gone( swapchain );
        nx_overlay_gone( device, swapchain );
    }
    device->p_vkDestroySwapchainKHR( device->host.device, swapchain->obj.host.swapchain, NULL );
    if (!over) free( swapchain );
}

/* Zink's swapchains (zink_kopper.c in mesa-switch) */

static VkInstance nx_zink_instance;     /* the one its latest functions are of; atomic */

static VkResult nx_zink_create_device( VkPhysicalDevice host_physical, const VkDeviceCreateInfo *create_info,
                                       const VkAllocationCallbacks *allocator, VkDevice *ret )
{
    struct nx_gl_device *gl;
    VkResult res;

    if (!(gl = calloc( 1, sizeof(*gl) ))) return VK_ERROR_OUT_OF_HOST_MEMORY;
    nx_gl_device_init( gl, __atomic_load_n( &nx_zink_instance, __ATOMIC_ACQUIRE ) );
    vulkan_object_init( &gl->physical.obj, (UINT_PTR)host_physical );
    /* Whether the setting is on or not: it can be switched on later, and a
     * device gets no more queues then. */
    if ((res = nx_gl_device_create( gl, create_info, allocator )))
    {
        free( gl );
        return res;
    }
    *ret = gl->device.host.device;
    __atomic_store_n( &nx_gl_possible, nx_framegen_find( *ret ) != NULL, __ATOMIC_RELEASE );
    return VK_SUCCESS;
}

static void nx_zink_destroy_device( VkDevice host_device, const VkAllocationCallbacks *allocator )
{
    struct nx_gl_device *gl = nx_gl_find( host_device );
    PFN_vkDestroyDevice destroy;

    if (!gl) return;
    __atomic_store_n( &nx_gl_possible, 0, __ATOMIC_RELEASE );
    pthread_mutex_lock( &nx_framegen_lock );
    list_remove( &gl->entry );
    pthread_mutex_unlock( &nx_framegen_lock );
    destroy = gl->device.p_vkDestroyDevice;
    /* NVK waits for the queues, and lets go of what is left on the device. */
    if (!wine_nx_framegen_stopped())
    {
        nx_framegen_device_gone( &gl->device );
        free( gl );
    }
    destroy( host_device, allocator );
}

static VkResult nx_zink_device_wait_idle( VkDevice host_device )
{
    struct nx_gl_device *gl = nx_gl_find( host_device );

    return gl ? gl->device.p_vkDeviceWaitIdle( host_device ) : VK_ERROR_DEVICE_LOST;
}

static VkResult nx_zink_create_swapchain( VkDevice host_device, const VkSwapchainCreateInfoKHR *create_info,
                                          const VkAllocationCallbacks *allocator, VkSwapchainKHR *ret )
{
    struct swapchain *swapchain, *old_swapchain = swapchain_from_handle( create_info->oldSwapchain );
    struct nx_gl_device *gl = nx_gl_find( host_device );
    VkSwapchainCreateInfoKHR create_info_host = *create_info;
    struct nx_framegen_device *framegen = NULL;
    const BOOL wanted = nx_gl_framegen_wanted();
    VkSurfaceCapabilitiesKHR capabilities;
    VkSwapchainKHR host_swapchain;
    VkResult res;

    if (!gl) return VK_ERROR_DEVICE_LOST;
    if (old_swapchain)
    {
        /* Its thread goes before the screen does. */
        wine_nx_framegen_halt( old_swapchain->nx_framegen );
        create_info_host.oldSwapchain = old_swapchain->obj.host.swapchain;
    }
    if (wanted && !gl->instance.p_vkGetPhysicalDeviceSurfaceCapabilitiesKHR( gl->physical.host.physical_device,
                                                                             create_info->surface, &capabilities ))
        framegen = nx_framegen_for( &gl->device, create_info, &capabilities );
    if (framegen)
    {
        res = nx_gl_framegen_create( gl, framegen, &create_info_host, &capabilities, NULL, 0, &swapchain );
        if (!res)
        {
            swapchain->nx_gl_wanted = TRUE;
            nx_gl_set_picture( NX_GL_FRAMES );
            *ret = swapchain->obj.client.swapchain;
            return VK_SUCCESS;
        }
        /* The same without it. The old one gave the screen to the one that did
         * not come to be, and is not to be named again. */
        create_info_host.oldSwapchain = VK_NULL_HANDLE;
        if (res == VK_ERROR_FEATURE_NOT_PRESENT) __atomic_store_n( &nx_gl_possible, 0, __ATOMIC_RELEASE );
    }

    if (!(swapchain = calloc( 1, sizeof(*swapchain) ))) return VK_ERROR_OUT_OF_HOST_MEMORY;
    if ((res = gl->device.p_vkCreateSwapchainKHR( host_device, &create_info_host, NULL, &host_swapchain )))
    {
        free( swapchain );
        return res;
    }
    vulkan_object_init( &swapchain->obj.obj, host_swapchain );
    swapchain->nx_device = &gl->device;
    swapchain->nx_gl_wanted = wanted && __atomic_load_n( &nx_gl_possible, __ATOMIC_ACQUIRE );
    nx_gl_set_picture( wanted ? NX_GL_REFUSED : NX_GL_PLAIN );
    *ret = swapchain->obj.client.swapchain;
    return VK_SUCCESS;
}

static void nx_zink_destroy_swapchain( VkDevice host_device, VkSwapchainKHR client_swapchain,
                                       const VkAllocationCallbacks *allocator )
{
    struct swapchain *swapchain = swapchain_from_handle( client_swapchain );

    if (swapchain) nx_gl_swapchain_destroy( swapchain->nx_device, swapchain );
}

static VkResult nx_zink_get_swapchain_images( VkDevice host_device, VkSwapchainKHR client_swapchain, uint32_t *count,
                                              VkImage *images )
{
    struct swapchain *swapchain = swapchain_from_handle( client_swapchain );

    if (swapchain->nx_framegen) return nx_framegen_images( swapchain, count, images );
    return swapchain->nx_device->p_vkGetSwapchainImagesKHR( host_device, swapchain->obj.host.swapchain, count, images );
}

static VkResult nx_zink_acquire_next_image( VkDevice host_device, VkSwapchainKHR client_swapchain, uint64_t timeout,
                                            VkSemaphore semaphore, VkFence fence, uint32_t *image )
{
    /* Zink asks again after a timeout, for four microseconds longer each time,
     * and takes a millisecond of them for a driver that is lost. */
    const uint64_t least = 100000000;
    struct swapchain *swapchain = swapchain_from_handle( client_swapchain );

    if (swapchain->nx_framegen)
        return wine_nx_framegen_acquire( swapchain->nx_framegen, timeout && timeout < least ? least : timeout,
                                         semaphore, fence, image );
    return swapchain->nx_device->p_vkAcquireNextImageKHR( host_device, swapchain->obj.host.swapchain, timeout, semaphore,
                                                          fence, image );
}

static VkResult nx_zink_queue_present( VkQueue host_queue, const VkPresentInfoKHR *present_info )
{
    struct swapchain *swapchain = swapchain_from_handle( present_info->pSwapchains[0] );
    VkPresentInfoKHR present_info_host = *present_info;
    VkResult res;

    /* Zink presents one swapchain at a time. */
    if (present_info->swapchainCount != 1) return VK_ERROR_FEATURE_NOT_PRESENT;
    if (swapchain->nx_framegen)
        res = wine_nx_framegen_present( swapchain->nx_framegen, host_queue, present_info->pImageIndices[0],
                                        present_info->waitSemaphoreCount, present_info->pWaitSemaphores, VK_NULL_HANDLE );
    else
    {
        present_info_host.pSwapchains = &swapchain->obj.host.swapchain;
        present_info_host.pResults = NULL;
        res = swapchain->nx_device->p_vkQueuePresentKHR( host_queue, &present_info_host );
    }
    /* The setting is another than when this one was made. */
    if (!res && swapchain->nx_gl_wanted != nx_gl_framegen_wanted()) res = VK_SUBOPTIMAL_KHR;
    if (present_info->pResults) present_info->pResults[0] = res;
    return res;
}

static PFN_vkVoidFunction nx_zink_get_instance_proc( VkInstance instance, const char *name );
static PFN_vkVoidFunction nx_zink_get_device_proc( VkDevice device, const char *name );

static const struct { const char *name; void *func; } nx_zink_funcs[] =
{
    { "vkGetInstanceProcAddr", nx_zink_get_instance_proc },
    { "vkGetDeviceProcAddr", nx_zink_get_device_proc },
    { "vkCreateDevice", nx_zink_create_device },
    { "vkDestroyDevice", nx_zink_destroy_device },
    { "vkDeviceWaitIdle", nx_zink_device_wait_idle },
    { "vkCreateSwapchainKHR", nx_zink_create_swapchain },
    { "vkDestroySwapchainKHR", nx_zink_destroy_swapchain },
    { "vkGetSwapchainImagesKHR", nx_zink_get_swapchain_images },
    { "vkAcquireNextImageKHR", nx_zink_acquire_next_image },
    { "vkQueuePresentKHR", nx_zink_queue_present },
};

static PFN_vkVoidFunction nx_zink_get_instance_proc( VkInstance instance, const char *name )
{
    if (instance) __atomic_store_n( &nx_zink_instance, instance, __ATOMIC_RELEASE );
    for (unsigned int i = 0; i < ARRAY_SIZE(nx_zink_funcs); i++)
        if (!strcmp( name, nx_zink_funcs[i].name )) return (PFN_vkVoidFunction)nx_zink_funcs[i].func;
    return wine_nx_vkGetInstanceProcAddr( instance, name );
}

static PFN_vkVoidFunction nx_zink_get_device_proc( VkDevice device, const char *name )
{
    PFN_vkVoidFunction func, watched;

    for (unsigned int i = 0; i < ARRAY_SIZE(nx_zink_funcs); i++)
        if (!strcmp( name, nx_zink_funcs[i].name )) return (PFN_vkVoidFunction)nx_zink_funcs[i].func;
    func = wine_nx_vkGetDeviceProcAddr( device, name );
    /* The ones that tell which its depth buffer is, as nx_framegen_device_made has them for the others. */
    if (func && __atomic_load_n( &wine_nx_framegen_depth, __ATOMIC_RELAXED ) && nx_framegen_find( device ) &&
        (watched = wine_nx_framegen_depth_proc( device, wine_nx_vkGetDeviceProcAddr, name, func, TRUE )))
        return watched;
    return func;
}

/* nvc0's buffers */

/* As many as a Vulkan program with a swapchain of three gets (framegen.c). */
#define NX_NVC0_BUFFERS 7

/* mesa-switch's NVK (src/nouveau/vulkan/nvk_switch_wsi.h). */
struct nvk_switch_scanout_layout
{
    uint32_t nvmap_id;
    uint32_t offset_B, size_B;
    uint32_t row_stride_B, row_stride_px;
    uint8_t  block_height_log2;
    uint8_t  pte_kind;
};
extern VkResult nvk_switch_get_scanout_layout( VkImage image, VkDeviceMemory memory,
                                               struct nvk_switch_scanout_layout *layout ) __attribute__((weak));
extern VkResult nvk_switch_semaphore_import_nvmultifence( VkDevice device, VkSemaphore semaphore,
                                                          const struct nx_gpu_fences *fences ) __attribute__((weak));

static struct nx_gl_device *nx_nvc0_device;     /* made for the first surface, and kept */
static VkQueue nx_nvc0_queue;                   /* the work on the program's frames */
static BOOL nx_nvc0_refused;                    /* for good */
static BOOL nx_nvc0_lost;                       /* a frame was, and wanted is to answer 0 next */

struct nx_nvc0_surface
{
    struct swapchain *swapchain;
    VkSurfaceKHR host_surface;
    uint32_t count, next;
    BOOL lost;
    struct { VkImage image; VkDeviceMemory memory; VkSemaphore drawn; } pictures[NX_NVC0_BUFFERS];
};

/* A device of NVK's, for what frame generation and its overlays need. */
static struct nx_gl_device *nx_nvc0_get_device(void)
{
    static const char *const instance_extensions[] = { "VK_KHR_surface", "VK_NN_vi_surface" };
    static const char *const device_extensions[] = { "VK_KHR_swapchain" };
    static const float priority = 1.0f;
    const VkQueueFlags needed = VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT;
    VkApplicationInfo application = {.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO};
    VkInstanceCreateInfo instance_info = {.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    VkDeviceQueueCreateInfo queue_info = {.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    VkDeviceCreateInfo device_info = {.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    PFN_vkCreateInstance create_instance = (void *)wine_nx_vkGetInstanceProcAddr( NULL, "vkCreateInstance" );
    VkPhysicalDeviceFeatures features = {0};
    VkQueueFamilyProperties families[16];
    uint32_t count = 1, family_count = ARRAY_SIZE(families);
    VkPhysicalDevice host_physical = NULL;
    VkInstance host_instance = NULL;
    struct nx_gl_device *gl;
    VkResult res;

    if (nx_nvc0_device) return nx_nvc0_device;
    if (!(gl = calloc( 1, sizeof(*gl) ))) return NULL;
    application.apiVersion = VK_API_VERSION_1_1;
    instance_info.pApplicationInfo = &application;
    instance_info.enabledExtensionCount = ARRAY_SIZE(instance_extensions);
    instance_info.ppEnabledExtensionNames = instance_extensions;
    if ((res = create_instance( &instance_info, NULL, &host_instance )))
    {
        nx_vk_trace( "[FRAMEGEN] not for nvc0's frames: a Vulkan instance for them answered %d", res );
        free( gl );
        return NULL;
    }
    nx_gl_device_init( gl, host_instance );
    if ((res = gl->instance.p_vkEnumeratePhysicalDevices( host_instance, &count, &host_physical )) < 0 || !count) goto failed;
    vulkan_object_init( &gl->physical.obj, (UINT_PTR)host_physical );

    gl->instance.p_vkGetPhysicalDeviceQueueFamilyProperties( host_physical, &family_count, families );
    for (count = 0; count + 1 < family_count && (families[count].queueFlags & needed) != needed; count++) {}
    queue_info.queueFamilyIndex = count;
    queue_info.queueCount = 1;
    queue_info.pQueuePriorities = &priority;
    features.shaderStorageImageWriteWithoutFormat = VK_TRUE;
    device_info.queueCreateInfoCount = 1;
    device_info.pQueueCreateInfos = &queue_info;
    device_info.enabledExtensionCount = ARRAY_SIZE(device_extensions);
    device_info.ppEnabledExtensionNames = device_extensions;
    device_info.pEnabledFeatures = &features;
    if ((res = nx_gl_device_create( gl, &device_info, NULL ))) goto failed;
    gl->device.p_vkGetDeviceQueue( gl->device.host.device, queue_info.queueFamilyIndex, 0, &nx_nvc0_queue );
    nx_nvc0_device = gl;
    return gl;

failed:
    nx_vk_trace( "[FRAMEGEN] not for nvc0's frames: a Vulkan device for them answered %d", res );
    gl->instance.p_vkDestroyInstance( host_instance, NULL );
    free( gl );
    return NULL;
}

/* One of nvc0's buffers as a picture of NVK's. */
static VkResult nx_nvc0_import( struct vulkan_device *device, struct nx_nvc0_surface *surface, uint32_t i,
                                const struct nx_gpu_buffer *buffer )
{
    const struct nx_gpu_plane *plane = &buffer->planes[0];
    VkMemoryDedicatedAllocateInfo dedicated = {.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO};
    VkMemoryAllocateInfo allocate_info = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    VkSemaphoreCreateInfo semaphore_info = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    VkImageCreateInfo image_info = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    struct nvk_switch_scanout_layout layout = {0};
    VkDevice host_device = device->host.device;
    VkMemoryRequirements need;
    VkResult res;

    image_info.flags = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
    image_info.imageType = VK_IMAGE_TYPE_2D;
    image_info.format = VK_FORMAT_R8G8B8A8_UNORM;
    image_info.extent.width = plane->width;
    image_info.extent.height = plane->height;
    image_info.extent.depth = 1;
    image_info.mipLevels = image_info.arrayLayers = 1;
    image_info.samples = VK_SAMPLE_COUNT_1_BIT;
    image_info.tiling = VK_IMAGE_TILING_OPTIMAL;
    image_info.usage = VK_IMAGE_USAGE_SAMPLED_BIT;
    if ((res = device->p_vkCreateImage( host_device, &image_info, NULL, &surface->pictures[i].image ))) return res;
    device->p_vkGetImageMemoryRequirements( host_device, surface->pictures[i].image, &need );

    dedicated.image = surface->pictures[i].image;
    allocate_info.pNext = &dedicated;
    allocate_info.allocationSize = need.size;
    res = VK_ERROR_INVALID_EXTERNAL_HANDLE;
    /* Only the type that is cached the way the buffer is takes it. */
    for (uint32_t type = 0; type < 32 && res; type++)
    {
        if (!(need.memoryTypeBits & (1u << type))) continue;
        allocate_info.memoryTypeIndex = type;
        res = wine_nx_vk_allocate_shared_memory( host_device, &allocate_info, buffer->nvmap_id, &surface->pictures[i].memory );
    }
    if (res)
    {
        surface->pictures[i].memory = VK_NULL_HANDLE;
        nx_vk_trace( "[FRAMEGEN] not for nvc0's frames: NVK answered %d to a buffer of %u bytes, %ux%u, for a picture of %u "
                     "bytes, types %#x", res, buffer->total_size, plane->width, plane->height, (unsigned int)need.size,
                     need.memoryTypeBits );
        return res;
    }
    if ((res = device->p_vkBindImageMemory( host_device, surface->pictures[i].image, surface->pictures[i].memory, 0 )) ||
        (res = nvk_switch_get_scanout_layout( surface->pictures[i].image, surface->pictures[i].memory, &layout )))
        return res;
    /* Read with another layout it would be noise. */
    if (layout.offset_B != plane->offset || layout.row_stride_B != plane->pitch ||
        layout.block_height_log2 != plane->block_height_log2 || layout.pte_kind != plane->kind)
    {
        nx_vk_trace( "[FRAMEGEN] not for nvc0's frames: its %ux%u has rows of %u bytes in blocks of 2^%u, kind %#x, at %u, NVK's "
                     "%u, 2^%u, %#x, %u", plane->width, plane->height, plane->pitch, plane->block_height_log2, plane->kind,
                     plane->offset, layout.row_stride_B, layout.block_height_log2, layout.pte_kind, layout.offset_B );
        return VK_ERROR_INVALID_EXTERNAL_HANDLE;
    }
    return device->p_vkCreateSemaphore( host_device, &semaphore_info, NULL, &surface->pictures[i].drawn );
}

static void nx_nvc0_close( void *presenter )
{
    struct vulkan_device *device = &nx_nvc0_device->device;
    struct nx_nvc0_surface *surface = presenter;
    VkDevice host_device = device->host.device;

    if (surface->swapchain) nx_gl_swapchain_destroy( device, surface->swapchain );
    if (surface->host_surface)
        nx_nvc0_device->instance.p_vkDestroySurfaceKHR( nx_nvc0_device->instance.host.instance, surface->host_surface, NULL );
    /* The work on the program's frames reads them as well. */
    device->p_vkQueueWaitIdle( nx_nvc0_queue );
    for (uint32_t i = 0; i < surface->count && !wine_nx_framegen_stopped(); i++)
    {
        device->p_vkDestroySemaphore( host_device, surface->pictures[i].drawn, NULL );
        device->p_vkDestroyImage( host_device, surface->pictures[i].image, NULL );
        device->p_vkFreeMemory( host_device, surface->pictures[i].memory, NULL );
    }
    nx_gl_set_picture( surface->lost ? NX_GL_REFUSED : NX_GL_PLAIN );
    free( surface );
}

static uint32_t nx_nvc0_wanted( void *window, uint32_t width, uint32_t height )
{
    if (!__atomic_load_n( &nx_gl_screen, __ATOMIC_ACQUIRE )) return 0;      /* the compositor's */
    if (nx_nvc0_lost)
    {
        nx_nvc0_lost = FALSE;
        return 0;
    }
    __atomic_store_n( &nx_gl_possible, !nx_nvc0_refused, __ATOMIC_RELEASE );
    if (!nx_gl_framegen_wanted())
    {
        nx_gl_set_picture( NX_GL_PLAIN );
        return 0;
    }
    /* Without the memory for so many Mesa does not come to nx_nvc0_open, which
     * says otherwise. */
    if (__atomic_load_n( &nx_gl_picture, __ATOMIC_ACQUIRE ) == NX_GL_PLAIN) nx_gl_set_picture( NX_GL_REFUSED );
    return width >= 320 && height >= 200 ? NX_NVC0_BUFFERS : 0;     /* as nx_framegen_for has it */
}

static void *nx_nvc0_open( void *window, uint32_t width, uint32_t height, const struct nx_gpu_buffer *buffers, uint32_t count,
                           uint32_t interval )
{
    VkSwapchainCreateInfoKHR create_info = {.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
    VkSurfaceCapabilitiesKHR capabilities;
    struct nx_framegen_device *framegen;
    VkImage images[NX_NVC0_BUFFERS];
    struct nx_nvc0_surface *surface;
    struct nx_gl_device *gl;
    VkResult res = VK_SUCCESS;

    nx_gl_set_picture( NX_GL_REFUSED );
    if (count > NX_NVC0_BUFFERS || (buffers[0].format != NX_GPU_FORMAT_RGBA_8888 && buffers[0].format != NX_GPU_FORMAT_RGBX_8888))
    {
        nx_vk_trace( "[FRAMEGEN] not for nvc0's frames of %ux%u: %u buffers of format %u", width, height, count, buffers[0].format );
        return NULL;
    }
    if (!nvk_switch_get_scanout_layout || !nvk_switch_semaphore_import_nvmultifence ||
        !(gl = nx_nvc0_get_device()) || !(framegen = nx_framegen_find( gl->device.host.device )))
    {
        nx_nvc0_refused = TRUE;
        return NULL;
    }
    if (!(surface = calloc( 1, sizeof(*surface) ))) return NULL;
    surface->count = count;
    for (uint32_t i = 0; i < count && !res; i++)
    {
        res = nx_nvc0_import( &gl->device, surface, i, &buffers[i] );
        images[i] = surface->pictures[i].image;
    }
    if (!res) res = wine_nx_vk_create_surface( gl->instance.host.instance, window, &surface->host_surface );
    if (!res) res = gl->instance.p_vkGetPhysicalDeviceSurfaceCapabilitiesKHR( gl->physical.host.physical_device,
                                                                              surface->host_surface, &capabilities );
    if (res)
    {
        nx_vk_trace( "[FRAMEGEN] not for nvc0's frames of %ux%u: %d", width, height, res );
        nx_nvc0_close( surface );
        nx_gl_set_picture( NX_GL_REFUSED );
        return NULL;
    }
    /* Without buffers the window has let go of its size, too. */
    capabilities.currentExtent.width = width;
    capabilities.currentExtent.height = height;
    create_info.surface = surface->host_surface;
    create_info.minImageCount = capabilities.minImageCount;
    create_info.imageFormat = VK_FORMAT_R8G8B8A8_UNORM;
    create_info.imageColorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
    create_info.imageExtent = capabilities.currentExtent;
    create_info.imageArrayLayers = 1;
    create_info.imageUsage = VK_IMAGE_USAGE_SAMPLED_BIT;
    create_info.preTransform = capabilities.currentTransform;
    create_info.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    create_info.presentMode = interval ? VK_PRESENT_MODE_FIFO_KHR : VK_PRESENT_MODE_IMMEDIATE_KHR;
    create_info.clipped = VK_TRUE;
    res = VK_ERROR_FORMAT_NOT_SUPPORTED;
    if (nx_framegen_for( &gl->device, &create_info, &capabilities ))
        res = nx_gl_framegen_create( gl, framegen, &create_info, &capabilities, images, count, &surface->swapchain );
    if (res)
    {
        if (res == VK_ERROR_FEATURE_NOT_PRESENT) nx_nvc0_refused = TRUE;
        nx_nvc0_close( surface );
        nx_gl_set_picture( NX_GL_REFUSED );
        return NULL;
    }
    nx_gl_set_picture( NX_GL_FRAMES );
    return surface;
}

static bool nx_nvc0_dequeue( void *presenter, int32_t *slot, struct nx_gpu_fences *fences )
{
    struct nx_nvc0_surface *surface = presenter;
    uint32_t image;

    fences->count = 0;
    if (!surface->lost && !wine_nx_framegen_acquire( surface->swapchain->nx_framegen, UINT64_MAX, VK_NULL_HANDLE,
                                                     VK_NULL_HANDLE, &image ))
        *slot = image;
    else
    {
        /* The program has to draw somewhere: the frame is lost when it is
         * done, and the surface goes back to the window then. */
        surface->lost = TRUE;
        *slot = surface->next++ % surface->count;
    }
    return true;
}

static void nx_nvc0_cancel( void *presenter, int32_t slot, const struct nx_gpu_fences *fences )
{
    struct nx_nvc0_surface *surface = presenter;
    const uint32_t image = slot;

    if (!surface->lost) wine_nx_framegen_release( surface->swapchain->nx_framegen, 1, &image );
}

static bool nx_nvc0_queue_buffer( void *presenter, int32_t slot, const struct nx_gpu_fences *fences )
{
    struct vulkan_device *device = &nx_nvc0_device->device;
    struct nx_nvc0_surface *surface = presenter;
    VkSemaphore drawn = VK_NULL_HANDLE;
    VkResult res = VK_SUCCESS;

    if (!surface->lost && fences->count)
    {
        drawn = surface->pictures[slot].drawn;
        res = nvk_switch_semaphore_import_nvmultifence( device->host.device, drawn, fences );
        if (res) nx_vk_trace( "[FRAMEGEN] ended for nvc0's frames: their fence answered %d", res );
    }
    if (!surface->lost && !res)
        res = wine_nx_framegen_present( surface->swapchain->nx_framegen, nx_nvc0_queue, slot, drawn != VK_NULL_HANDLE, &drawn,
                                        VK_NULL_HANDLE );
    if (res) surface->lost = TRUE;
    if (surface->lost) nx_nvc0_lost = TRUE;
    return !surface->lost;
}

static void nx_nvc0_interval( void *presenter, uint32_t interval )
{
    struct nx_nvc0_surface *surface = presenter;

    wine_nx_framegen_set_vsync( surface->swapchain->nx_framegen, interval != 0 );
}

static const struct nx_egl_presenter nx_nvc0_presenter =
{
    .size = sizeof(struct nx_egl_presenter),
    .wanted = nx_nvc0_wanted,
    .open = nx_nvc0_open,
    .close = nx_nvc0_close,
    .dequeue = nx_nvc0_dequeue,
    .cancel = nx_nvc0_cancel,
    .queue = nx_nvc0_queue_buffer,
    .interval = nx_nvc0_interval,
};

/* Before anyone opens Mesa's display: the compositor does as it starts, and a
 * program's OpenGL. */
void wine_nx_gl_present_init(void)
{
    static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
    static BOOL done;

    pthread_mutex_lock( &lock );
    if (!done)
    {
        if (horizon_zink_set_vulkan) horizon_zink_set_vulkan( nx_zink_get_instance_proc, nx_zink_get_device_proc );
        else nx_vk_trace( "[FRAMEGEN] not for Zink's frames: this Mesa takes its Vulkan from nobody" );
        if (!horizon_egl_set_presenter || !horizon_egl_set_presenter( &nx_nvc0_presenter ))
            nx_vk_trace( "[FRAMEGEN] not for nvc0's frames: this Mesa shows them itself" );
        done = TRUE;
    }
    pthread_mutex_unlock( &lock );
}
