/* Copyright 2026 Wine-NX contributors. LGPL-2.1-or-later.
 *
 * Frame generation (framegen.c), for a Vulkan or Direct3D program and for an
 * OpenGL one. The program is given pictures of its own to draw in instead of
 * the screen's, and a thread here shows each of the screen's refreshes the
 * moment that is its: one of the program's frames, or one made between two of
 * them.
 *
 * The Vulkan header comes before this one, win32u's own or Khronos': the types
 * are the same.
 */
#ifndef WINE_NX_FRAMEGEN_H
#define WINE_NX_FRAMEGEN_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The setting: made for a program held to half the screen's rate, for one
 * that is slower than the screen, or not at all. The program's own frames
 * go through framegen.c all the same while its swapchain was made for it. */
enum { WINE_NX_FRAMEGEN_OFF, WINE_NX_FRAMEGEN_LOCKED, WINE_NX_FRAMEGEN_ADAPTIVE };
extern int wine_nx_framegen;
void wine_nx_framegen_configure( int mode );
/* Motion blur of every picture shown, along the motion the frames are made
 * from: as if each were looked at for half of a refresh of the screen, for all
 * of it, or for two. With frame generation off too: the program's frames go through
 * here then as they come, and none are made. May change at any time. */
enum { WINE_NX_FRAMEGEN_BLUR_OFF, WINE_NX_FRAMEGEN_BLUR_LIGHT, WINE_NX_FRAMEGEN_BLUR_MEDIUM,
       WINE_NX_FRAMEGEN_BLUR_STRONG };
extern int wine_nx_framegen_blur;
void wine_nx_framegen_blur_configure( int strength );
/* Whether a program's frames are to go through here: for either of the two. */
int wine_nx_framegen_wanted( void );

/* The most images a program's swapchain gets. */
#define WINE_NX_FRAMEGEN_IMAGES 8

struct wine_nx_framegen_device;
struct wine_nx_framegen;

/* What is to be known of a device, once it is made. queue: one more than the
 * program asked for, in the family it draws and presents with, for frame
 * generation alone. */
struct wine_nx_framegen_device_info
{
    VkInstance instance;
    VkPhysicalDevice physical;
    VkDevice device;
    PFN_vkGetInstanceProcAddr instance_proc;
    PFN_vkGetDeviceProcAddr device_proc;
    uint32_t family;
    VkQueue queue;
};

struct wine_nx_framegen_device *wine_nx_framegen_device_create( const struct wine_nx_framegen_device_info *info );
void wine_nx_framegen_device_destroy( struct wine_nx_framegen_device *device );
/* Round anything else that uses that queue: what is drawn over the frames,
 * and waits for the whole device. The same thread may take it twice. */
void wine_nx_framegen_device_lock( struct wine_nx_framegen_device *device );
void wine_nx_framegen_device_unlock( struct wine_nx_framegen_device *device );

/* What a swapchain is to be. */
struct wine_nx_framegen_info
{
    /* The screen's: its images are B8G8R8A8_UNORM and storage images. */
    VkSwapchainKHR swapchain;
    VkExtent2D screen;
    /* The program's images. */
    VkExtent2D extent;
    VkFormat format;
    VkImageUsageFlags usage;
    VkImageCreateFlags flags;
    uint32_t images;            /* as many as it asked for */
    /* Or pictures that are there already, so many of them, and what the three
     * before this one say is not looked at: another driver's, for OpenGL (dlls/
     * win32u/winnx_gl_present.h), who knows nothing of layouts. They stay in
     * the general one, nothing here writes to them, and they are not
     * destroyed with the rest. */
    const VkImage *pictures;
    uint32_t picture_count;
    int vsync;                  /* it is held to the screen's rate even when no frames are made */
    /* How a picture of another size gets into the screen's image (win32u's
     * scalers): one compute shader, or two with an image of the screen's size
     * between them; the picture at binding 0, the screen's image at 1, the
     * one between at 2 to write and at 3 to read. Not used for a picture of
     * the screen's size. */
    const uint32_t *scale_code[2];
    size_t scale_size[2];       /* in bytes; the second 0 for one shader */
    uint32_t scale_push[32];    /* their push constants, */
    uint32_t scale_push_size;   /* so many bytes */
    const float *scale_live;    /* and a value among them that may change from picture to picture, NULL for none, */
    uint32_t scale_live_at;     /* at so many bytes */
    uint32_t scale_lines;       /* where in them the last shader has the scanlines (scanlines.h), 0 when it has not */
    uint32_t scale_groups[2];   /* the first is run for so many groups; a second for the screen's, of 8x8 pixels */
    int scale_linear;           /* the picture is read as sRGB, as light */
    int scale_nearest;          /* and its nearest pixel, */
    int scale_border[2];        /* with black at its sides; above and below */
    /* The screen: when it last refreshed and how far apart its refreshes are,
     * in milliseconds of wine_nx_framegen_now; 0 when that cannot be had. */
    int (*clock)( void *context, double *vsync, double *period );
    /* Draws what goes over every frame into the screen's image, in the layout
     * it is presented in, after wait; returns what to wait for then. May be
     * NULL. On frame generation's thread, which is not one of Wine's. */
    VkSemaphore (*overlay)( void *context, VkQueue queue, uint32_t image, VkSemaphore wait );
    void *context;
    /* The program's frame rate and the one shown go in the top right corner of
     * the screen, whose images can be copied into. */
    int counter;
};

double wine_nx_framegen_now( void );

VkResult wine_nx_framegen_create( struct wine_nx_framegen_device *device, const struct wine_nx_framegen_info *info,
                                  struct wine_nx_framegen **ret );
/* Before the screen's swapchain goes, or another takes its place: nothing uses
 * it from then on, and the program's calls answer VK_ERROR_OUT_OF_DATE_KHR. */
void wine_nx_framegen_halt( struct wine_nx_framegen *fg );
void wine_nx_framegen_destroy( struct wine_nx_framegen *fg );

/* The program's calls. */
uint32_t wine_nx_framegen_images( const struct wine_nx_framegen *fg, VkImage images[WINE_NX_FRAMEGEN_IMAGES] );
VkResult wine_nx_framegen_acquire( struct wine_nx_framegen *fg, uint64_t timeout, VkSemaphore semaphore, VkFence fence,
                                   uint32_t *image );
/* fence is signalled once the semaphores have been waited for. */
VkResult wine_nx_framegen_present( struct wine_nx_framegen *fg, VkQueue queue, uint32_t image, uint32_t wait_count,
                                   const VkSemaphore *waits, VkFence fence );
void wine_nx_framegen_release( struct wine_nx_framegen *fg, uint32_t count, const uint32_t *images );
/* vsync of the info it was made with is another now. */
void wine_nx_framegen_set_vsync( struct wine_nx_framegen *fg, int vsync );

/* At Direct3D's present or OpenGL's swap on the program's thread: waits until
 * its next frame's turn, when frames are generated for it (framegen_turn.h
 * says when that is). Returns 0 when they are not. */
int wine_nx_framegen_turn( int direct3d );
/* Whether a swapchain goes through here now. */
int wine_nx_framegen_active( void );
/* Whether what the calling thread hands to the GPU is frame generation's own
 * work, for a queue the program does not use (gpu_priority.c). */
int wine_nx_framegen_own_work( void );
/* The frames shown in the last second, made ones among them; 0 without. */
unsigned int wine_nx_framegen_shown( void );
/* The [FRAMEGEN] lines since the last, into line, apart by \n; 0 without
 * anything to say. */
int wine_nx_framegen_report( char *line, size_t size );
/* At the program's end, its threads gone: the threads here end, and nothing
 * more is done. What is asked for from then on, by a thread of Mesa's that
 * still draws or by who takes OpenGL down, waits for nothing a thread of the
 * program's may have left locked: the calls above answer that the swapchain is
 * out of date, no other is made, and what there is stays as it is. */
void wine_nx_framegen_stop( void );
int wine_nx_framegen_stopped( void );

#ifdef __cplusplus
}
#endif
#endif
