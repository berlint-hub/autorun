#!/usr/bin/env python3
"""The Vulkan swapchain's hold on the screen (dlls/win32u/vulkan.c): an
acquire that waits for an image, a present on another thread that would give
one back, and a window drawn with GDI that displaces the swapchain meanwhile.
DXVK before 2.0 (DXVK-Sarek) acquires on its CS thread and presents on its
submission thread, and has no VK_KHR_present_wait, so it is displaced: the
displacement waited for the acquire to leave the screen and held the present
back, and the picture and the compositor's cursor stopped while the sound went
on. The acquire waits a slice at a time now. Run against the real
nx_screen_enter, nx_screen_leave, nx_displace_swapchain with
nx_retire_swapchain, wine_nx_vk_displace_screen, the acquires and
nx_vkQueuePresentKHR, with a host swapchain that hands out an image only when
one is presented."""
from pathlib import Path
import os
import re
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
source = (root / 'dlls/win32u/vulkan.c').read_text()


def block(name):
    start = source.index(name)
    brace = source.index('{', start)
    depth, end = 1, brace + 1
    while depth:
        depth += (source[end] == '{') - (source[end] == '}')
        end += 1
    return source[start:end]


screen = source[source.index('#if defined(__SWITCH__) && defined(WINE_NX_MESA_SWITCH)\nstatic pthread_mutex_t nx_screen_lock'):]
state = '\n'.join(re.findall(r'^static (?:pthread_mutex_t nx_screen_lock|pthread_cond_t nx_screen_idle|'
                             r'unsigned int nx_screen_users|BOOL nx_screen_waiting|'
                             r'struct swapchain \*nx_screen_swapchain)\b.*;$', screen, re.M))
assert state.count(';') == 5, state
slice_define = re.search(r'^#define NX_ACQUIRE_SLICE_NS .*$', source, re.M).group(0)
functions = '\n\n'.join(block(name) for name in (
    'static BOOL nx_screen_enter(', 'static void nx_screen_leave(', 'static void nx_retire_swapchain(',
    'static void nx_displace_swapchain(', 'void wine_nx_vk_displace_screen(',
    'static uint64_t nx_acquire_deadline(', 'static uint64_t nx_acquire_slice(', 'static VkResult nx_vkAcquireNextImageKHR(',
    'static VkResult nx_vkAcquireNextImage2KHR(', 'static VkResult nx_vkQueuePresentKHR('))

fixture = r'''
#include <assert.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

typedef int BOOL;
#define TRUE 1
#define FALSE 0
typedef int VkResult;
enum { VK_SUCCESS = 0, VK_NOT_READY = 1, VK_TIMEOUT = 2, VK_SUBOPTIMAL_KHR = 1000001003,
       VK_ERROR_OUT_OF_DATE_KHR = -1000001004, VK_ERROR_OUT_OF_DEVICE_MEMORY = -2 };
enum { VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR = 1000001000, VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR = 1,
       VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR = 1, VK_PRESENT_MODE_FIFO_KHR = 2, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT = 0x10 };
typedef struct swapchain *VkSwapchainKHR;
typedef void *VkDevice, *VkQueue, *VkSemaphore, *VkFence, *VkSurfaceKHR;
typedef struct { uint32_t width, height; } VkExtent2D;
#define VK_NULL_HANDLE NULL
typedef struct { int sType; const void *pNext; uint32_t waitSemaphoreCount; const VkSemaphore *pWaitSemaphores;
                 uint32_t swapchainCount; const VkSwapchainKHR *pSwapchains; const uint32_t *pImageIndices;
                 VkResult *pResults; } VkPresentInfoKHR;
typedef struct { int sType; const void *pNext; VkSwapchainKHR swapchain; uint64_t timeout; VkSemaphore semaphore;
                 VkFence fence; uint32_t deviceMask; } VkAcquireNextImageInfoKHR;
typedef struct { int sType; const void *pNext; uint32_t flags; VkSurfaceKHR surface; uint32_t minImageCount; int imageFormat,
                 imageColorSpace; VkExtent2D imageExtent; uint32_t imageArrayLayers, imageUsage; int imageSharingMode;
                 uint32_t queueFamilyIndexCount; const uint32_t *pQueueFamilyIndices; int preTransform, compositeAlpha,
                 presentMode; uint32_t clipped; VkSwapchainKHR oldSwapchain; } VkSwapchainCreateInfoKHR;

struct vulkan_device
{
    struct { BOOL has_VK_KHR_present_wait, has_VK_KHR_present_wait2; } extensions;
    struct { VkDevice device; } host;
    VkResult (*p_vkCreateSwapchainKHR)( VkDevice, const VkSwapchainCreateInfoKHR *, const void *, VkSwapchainKHR * );
    void (*p_vkDestroySwapchainKHR)( VkDevice, VkSwapchainKHR, const void * );
};
struct surface { struct { struct { VkSurfaceKHR surface; } host; } obj; };
struct swapchain
{
    struct { struct { VkSwapchainKHR swapchain; } host; } obj;
    struct surface *surface;
    struct vulkan_device *nx_device;
    int nx_format;
    VkExtent2D nx_extent;
    BOOL nx_displaced, nx_loupe_usable;
    struct wine_nx_framegen *nx_framegen;
};
static struct swapchain *swapchain_from_handle( VkSwapchainKHR handle ) { return handle; }
static void nx_vk_trace( const char *format, ... ) { (void)format; }
/* Frame generation, whose own images the program holds then; what it does with
 * a present is check_vulkan_framegen.py's. */
static unsigned halted, halted_before, gone;
static int loupes = 1;
static void wine_nx_framegen_halt( struct wine_nx_framegen *framegen ) { halted += framegen != NULL; }
static BOOL nx_framegen_presentable( VkQueue queue, const VkPresentInfoKHR *info )
{ (void)queue; (void)info; return TRUE; }
static void nx_swapchain_gone( void ) { gone++; }
static void wine_nx_loupe_drawable_add( int delta ) { loupes += delta; }
/* The driver: one that is replaced lets go of the window and keeps its images
 * until it is destroyed itself, whatever becomes of the other. */
static struct swapchain replacement, *retired;
static VkSurfaceKHR window;
static unsigned made, destroyed;
static VkResult create_result;
static VkResult create_swapchain( VkDevice device, const VkSwapchainCreateInfoKHR *info, const void *allocator,
                                  VkSwapchainKHR *ret )
{
    (void)device; (void)allocator;
    assert( info->sType == VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR && info->surface == window && info->oldSwapchain );
    assert( info->minImageCount == 3 && info->imageArrayLayers == 1 && info->imageUsage && info->imageFormat == 44 );
    assert( info->imageExtent.width == 1280 && info->imageExtent.height == 720 );
    retired = info->oldSwapchain;
    halted_before = halted;
    if (create_result) return create_result;
    made++;
    *ret = &replacement;
    return VK_SUCCESS;
}
static void destroy_swapchain( VkDevice device, VkSwapchainKHR swapchain, const void *allocator )
{ (void)device; (void)allocator; assert( swapchain == &replacement ); destroyed++; }

/* The host swapchain: an image is free only once one was presented. */
static pthread_mutex_t host_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t host_cond = PTHREAD_COND_INITIALIZER;
static unsigned free_images, host_acquires, presents, refused;
static uint64_t now_ns( void )
{
    struct timespec ts;
    clock_gettime( CLOCK_MONOTONIC, &ts );
    return (uint64_t)ts.tv_sec * 1000000000ull + ts.tv_nsec;
}
static VkResult host_acquire( uint64_t timeout, uint32_t *index )
{
    VkResult res = VK_SUCCESS;
    struct timespec until;
    uint64_t end;

    pthread_mutex_lock( &host_lock );
    host_acquires++;
    if (!free_images && !timeout) res = VK_NOT_READY;
    else
    {
        end = timeout == UINT64_MAX ? UINT64_MAX : now_ns() + timeout;
        while (!free_images && res == VK_SUCCESS)
        {
            if (end == UINT64_MAX) pthread_cond_wait( &host_cond, &host_lock );
            else
            {
                clock_gettime( CLOCK_REALTIME, &until );
                uint64_t left = end > now_ns() ? end - now_ns() : 0;
                if (!left) { res = VK_TIMEOUT; break; }
                until.tv_sec += left / 1000000000ull;
                until.tv_nsec += left % 1000000000ull;
                if (until.tv_nsec >= 1000000000) { until.tv_sec++; until.tv_nsec -= 1000000000; }
                pthread_cond_timedwait( &host_cond, &host_lock, &until );
            }
        }
    }
    if (res == VK_SUCCESS) { free_images--; *index = 1; }
    pthread_mutex_unlock( &host_lock );
    return res;
}
static VkResult win32u_vkAcquireNextImageKHR( VkDevice device, VkSwapchainKHR swapchain, uint64_t timeout,
                                              VkSemaphore semaphore, VkFence fence, uint32_t *index )
{
    (void)device; (void)swapchain; (void)semaphore; (void)fence;
    return host_acquire( timeout, index );
}
static VkResult win32u_vkAcquireNextImage2KHR( VkDevice device, const VkAcquireNextImageInfoKHR *info, uint32_t *index )
{
    (void)device;
    return host_acquire( info->timeout, index );
}
static VkResult win32u_vkQueuePresentKHR( VkQueue queue, const VkPresentInfoKHR *info )
{
    (void)queue; (void)info;
    pthread_mutex_lock( &host_lock );
    presents++;
    free_images++;
    pthread_cond_broadcast( &host_cond );
    pthread_mutex_unlock( &host_lock );
    return VK_SUCCESS;
}
static VkResult nx_present_refused( VkQueue queue, const VkPresentInfoKHR *info )
{
    (void)queue; (void)info;
    __atomic_add_fetch( &refused, 1, __ATOMIC_RELAXED );
    return VK_ERROR_OUT_OF_DATE_KHR;
}
'''

tests = r'''
static struct vulkan_device device = { .p_vkCreateSwapchainKHR = create_swapchain,
                                       .p_vkDestroySwapchainKHR = destroy_swapchain };
static struct surface surface = { .obj.host.surface = &window };
static struct swapchain chain = { .obj.host.swapchain = &chain, .surface = &surface, .nx_device = &device, .nx_format = 44,
                                  .nx_extent = { 1280, 720 }, .nx_loupe_usable = TRUE };
static VkResult acquired_result, presented_result;

static void *acquire_thread( void *arg )
{
    uint32_t index = 0;
    (void)arg;
    acquired_result = nx_vkAcquireNextImageKHR( NULL, &chain, UINT64_MAX, NULL, NULL, &index );
    return NULL;
}
static void *present_thread( void *arg )
{
    VkSwapchainKHR chains[1] = { &chain };
    uint32_t indices[1] = { 0 };
    VkPresentInfoKHR info = { .swapchainCount = 1, .pSwapchains = chains, .pImageIndices = indices };
    (void)arg;
    /* The submission thread gets to its present after the window was drawn. */
    while (!__atomic_load_n( &nx_screen_waiting, __ATOMIC_ACQUIRE ) &&
           !__atomic_load_n( &chain.nx_displaced, __ATOMIC_ACQUIRE )) usleep( 100 );
    presented_result = nx_vkQueuePresentKHR( NULL, &info );
    return NULL;
}
static void *displace_thread( void *arg )
{
    (void)arg;
    wine_nx_vk_displace_screen();
    return NULL;
}

int main( void )
{
    pthread_t a, p, d;
    uint32_t index = 0;
    uint64_t start;
    VkAcquireNextImageInfoKHR info = { .swapchain = &chain };

    window = &window;
    nx_screen_swapchain = &chain;

    /* An image that is there is handed out at once. */
    free_images = 1;
    assert( nx_vkAcquireNextImageKHR( NULL, &chain, UINT64_MAX, NULL, NULL, &index ) == VK_SUCCESS );
    assert( index == 1 && !nx_screen_users );
    /* No wait asked: one try. A wait asked: VK_TIMEOUT at its end, in slices. */
    host_acquires = 0;
    assert( nx_vkAcquireNextImageKHR( NULL, &chain, 0, NULL, NULL, &index ) == VK_NOT_READY && host_acquires == 1 );
    start = now_ns();
    host_acquires = 0;
    assert( nx_vkAcquireNextImageKHR( NULL, &chain, 20000000, NULL, NULL, &index ) == VK_TIMEOUT );
    assert( now_ns() - start >= 20000000 && host_acquires >= 5 && !nx_screen_users );
    info.timeout = 10000000;
    assert( nx_vkAcquireNextImage2KHR( NULL, &info, &index ) == VK_TIMEOUT && !nx_screen_users );

    /* The acquire waits with no image free, the window is drawn, then the
     * present comes: all three end, the swapchain displaced. */
    assert( !pthread_create( &a, NULL, acquire_thread, NULL ) );
    while (!host_acquires) usleep( 100 );
    usleep( 5000 );
    assert( !pthread_create( &d, NULL, displace_thread, NULL ) );
    assert( !pthread_create( &p, NULL, present_thread, NULL ) );
    start = now_ns();
    for (;;)
    {
        if (__atomic_load_n( &chain.nx_displaced, __ATOMIC_ACQUIRE ) && acquired_result && presented_result) break;
        if (now_ns() - start > 5000000000ull)
        {
            fprintf( stderr, "deadlock: users %u, waiting %d, displaced %d, presents %u\n",
                     nx_screen_users, nx_screen_waiting, chain.nx_displaced, presents );
            _exit( 1 );
        }
        usleep( 1000 );
    }
    pthread_join( a, NULL );
    pthread_join( d, NULL );
    pthread_join( p, NULL );
    assert( chain.nx_displaced && gone == 1 && !nx_screen_waiting && !nx_screen_users );
    /* It has lost the window and the magnifier's pictures, and is there still:
     * the driver was asked to destroy the one that replaced it alone. */
    assert( retired == &chain && made == 1 && destroyed == 1 && !loupes && !halted );
    /* The acquire learns the swapchain is out of date, as the present did
     * (refused) unless it got in before the displacement. */
    assert( acquired_result == VK_ERROR_OUT_OF_DATE_KHR || acquired_result == VK_SUCCESS );
    assert( presented_result == VK_ERROR_OUT_OF_DATE_KHR || presented_result == VK_SUCCESS );
    assert( nx_vkAcquireNextImageKHR( NULL, &chain, UINT64_MAX, NULL, NULL, &index ) == VK_ERROR_OUT_OF_DATE_KHR );

    /* It is displaced once. */
    wine_nx_vk_displace_screen();
    assert( made == 1 && gone == 1 );
    /* With frame generation the thread that has the screen's images ends
     * first, and one that nothing can replace loses the window as well. */
    chain.nx_displaced = FALSE;
    chain.nx_framegen = (struct wine_nx_framegen *)&chain;
    retired = NULL;
    create_result = VK_ERROR_OUT_OF_DEVICE_MEMORY;
    wine_nx_vk_displace_screen();
    assert( chain.nx_displaced && retired == &chain && halted_before == 1 && made == 1 && destroyed == 1 && gone == 2 );
    /* A program that waits for its presents is left alone. */
    chain.nx_displaced = FALSE;
    device.extensions.has_VK_KHR_present_wait2 = TRUE;
    wine_nx_vk_displace_screen();
    assert( !chain.nx_displaced && gone == 2 );
    puts( "Vulkan screen: acquires that wait in slices, a timeout, an acquire, a present and a GDI displacement "
          "on three threads that all end, and what a displaced swapchain keeps passed" );
    return 0;
}
'''

with tempfile.TemporaryDirectory(prefix='wine-nx-vk-screen-') as tmp:
    c, exe = Path(tmp) / 'test.c', Path(tmp) / 'test'
    c.write_text(fixture + state + '\n' + slice_define + '\n' + functions + '\n' + tests)
    subprocess.run([os.environ.get('WINE_NX_HOST_CC', 'clang'), '-std=gnu11', '-Wall', '-Wextra', '-Werror',
                    '-Wno-unused-function', '-fsanitize=address,undefined', '-pthread', str(c), '-o', str(exe)],
                   check=True)
    subprocess.run([str(exe)], check=True, timeout=60)
