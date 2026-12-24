#!/usr/bin/env python3
"""The Vulkan swapchain's hold on the screen (dlls/win32u/vulkan.c): an
acquire that waits for an image, a present on another thread that would give
one back, and a window drawn with GDI that displaces the swapchain meanwhile.
DXVK before 2.0 (DXVK-Sarek) acquires on its CS thread and presents on its
submission thread, and has no VK_KHR_present_wait, so it is displaced: the
displacement waited for the acquire to leave the screen and held the present
back, and the picture and the compositor's cursor stopped while the sound went
on. The acquire waits a slice at a time now. Run against the real
nx_screen_enter, nx_screen_leave, nx_displace_swapchain,
wine_nx_vk_displace_screen, the acquires and nx_vkQueuePresentKHR, with a
host swapchain that hands out an image only when one is presented."""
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
    'static BOOL nx_screen_enter(', 'static void nx_screen_leave(', 'static void nx_displace_swapchain(',
    'void wine_nx_vk_displace_screen(', 'static void nx_note_acquired(', 'static uint64_t nx_acquire_deadline(',
    'static uint64_t nx_acquire_slice(', 'static VkResult nx_vkAcquireNextImageKHR(',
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
       VK_ERROR_OUT_OF_DATE_KHR = -1000001004 };
enum { VK_STRUCTURE_TYPE_RELEASE_SWAPCHAIN_IMAGES_INFO_EXT = 1000275005 };
typedef struct swapchain *VkSwapchainKHR;
typedef void *VkDevice, *VkQueue, *VkSemaphore, *VkFence, *VkImageView;
#define VK_NULL_HANDLE NULL
typedef struct { int sType; const void *pNext; uint32_t waitSemaphoreCount; const VkSemaphore *pWaitSemaphores;
                 uint32_t swapchainCount; const VkSwapchainKHR *pSwapchains; const uint32_t *pImageIndices;
                 VkResult *pResults; } VkPresentInfoKHR;
typedef struct { int sType; const void *pNext; VkSwapchainKHR swapchain; uint64_t timeout; VkSemaphore semaphore;
                 VkFence fence; uint32_t deviceMask; } VkAcquireNextImageInfoKHR;
typedef struct { int sType; const void *pNext; VkSwapchainKHR swapchain; uint32_t imageIndexCount;
                 const uint32_t *pImageIndices; } VkReleaseSwapchainImagesInfoEXT;

struct vulkan_device
{
    struct { BOOL has_VK_KHR_present_wait, has_VK_KHR_present_wait2; } extensions;
    struct { VkDevice device; } host;
    void (*p_vkReleaseSwapchainImagesEXT)( VkDevice, const VkReleaseSwapchainImagesInfoEXT * );
    void (*p_vkDestroyImageView)( VkDevice, VkImageView, const void * );
    void (*p_vkDeviceWaitIdle)( VkDevice );
    void (*p_vkDestroySwapchainKHR)( VkDevice, VkSwapchainKHR, const void * );
};
struct swapchain
{
    struct { struct { VkSwapchainKHR swapchain; } host; } obj;
    struct vulkan_device *nx_device;
    BOOL nx_displaced;
    uint64_t nx_acquired;
    struct { VkImageView blit_view; } *fs_hack_images;
    uint32_t n_images;
    void *nx_osk, *nx_scan, *nx_aa;
    struct wine_nx_framegen *nx_framegen;
};
static struct swapchain *swapchain_from_handle( VkSwapchainKHR handle ) { return handle; }
static void nx_vk_trace( const char *format, ... ) { (void)format; }
/* Frame generation, whose own images the program holds then; what it does with
 * a present is check_vulkan_framegen.py's. */
static unsigned halted, halted_before_destroy, destroyed, released;
static void wine_nx_framegen_halt( struct wine_nx_framegen *framegen ) { halted += framegen != NULL; }
static BOOL nx_framegen_presentable( VkQueue queue, const VkPresentInfoKHR *info )
{ (void)queue; (void)info; return TRUE; }
static void nx_overlay_wait_idle( struct vulkan_device *device, struct swapchain *swapchain )
{ (void)device; (void)swapchain; }
static void nx_osk_free( struct vulkan_device *device, void *osk ) { (void)device; (void)osk; }
static void nx_scan_free( struct vulkan_device *device, void *scan ) { (void)device; (void)scan; }
static void nx_aa_free( struct vulkan_device *device, void *aa ) { (void)device; (void)aa; }
static unsigned gone;
static void nx_swapchain_gone( void ) { gone++; }
static void destroy_swapchain( VkDevice device, VkSwapchainKHR swapchain, const void *allocator )
{ (void)device; (void)swapchain; (void)allocator; destroyed++; halted_before_destroy = halted; }
static void release_images( VkDevice device, const VkReleaseSwapchainImagesInfoEXT *info )
{ (void)device; released += info->imageIndexCount; }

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
static struct vulkan_device device = { .p_vkDestroySwapchainKHR = destroy_swapchain };
static struct swapchain chain = { .nx_device = &device };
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

    nx_screen_swapchain = &chain;

    /* An image that is there is handed out at once and noted as acquired. */
    free_images = 1;
    assert( nx_vkAcquireNextImageKHR( NULL, &chain, UINT64_MAX, NULL, NULL, &index ) == VK_SUCCESS );
    assert( index == 1 && chain.nx_acquired == 2 && !nx_screen_users );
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
    /* The acquire learns the swapchain is out of date, as the present did
     * (refused) unless it got in before the displacement. */
    assert( acquired_result == VK_ERROR_OUT_OF_DATE_KHR || acquired_result == VK_SUCCESS );
    assert( presented_result == VK_ERROR_OUT_OF_DATE_KHR || presented_result == VK_SUCCESS );
    assert( nx_vkAcquireNextImageKHR( NULL, &chain, UINT64_MAX, NULL, NULL, &index ) == VK_ERROR_OUT_OF_DATE_KHR );

    /* What the program holds of a displaced swapchain is given back to the
     * screen; with frame generation it holds none of the screen's images, and
     * the thread that does ends before the swapchain goes. */
    device.p_vkReleaseSwapchainImagesEXT = release_images;
    chain.nx_displaced = FALSE;
    chain.nx_acquired = 5;
    destroyed = 0;
    nx_screen_swapchain = &chain;
    wine_nx_vk_displace_screen();
    assert( chain.nx_displaced && destroyed == 1 && released == 2 && !halted );
    chain.nx_displaced = FALSE;
    chain.nx_framegen = (struct wine_nx_framegen *)&chain;
    chain.nx_acquired = 5;
    nx_screen_swapchain = &chain;
    wine_nx_vk_displace_screen();
    assert( chain.nx_displaced && destroyed == 2 && released == 2 && halted_before_destroy == 1 );
    puts( "Vulkan screen: acquires that wait in slices, a timeout, an acquire, a present and a GDI displacement "
          "on three threads that all end, and what a displaced swapchain gives back passed" );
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
