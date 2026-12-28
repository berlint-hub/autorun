/* Copyright 2026 Wine-NX contributors. LGPL-2.1-or-later.
 *
 * The depth buffer of a Vulkan program, of Direct3D's or of OpenGL's through
 * Zink, for frame generation (framegen.c): how near what a frame shows is.
 *
 * The program's calls that make depth buffers, draw into them and clear them
 * go through here on their way to the driver. The draws themselves do not:
 * nothing is done for each of them.
 */
#ifndef WINE_NX_FRAMEGEN_DEPTH_H
#define WINE_NX_FRAMEGEN_DEPTH_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The setting. A device made without it has none, whatever it is later; with
 * it off again the buffers are watched, but not used. */
extern int wine_nx_framegen_depth;
void wine_nx_framegen_depth_configure( int on );

/* What can be said of the buffer by hand, for a game where what is found out
 * here is wrong, as ReShade has it said; 0 finds it out, or is the usual.
 * Followed from the next frame on. */
enum
{
    WINE_NX_DEPTH_BUFFER,       /* which one, from 1, in the order the game made them */
    WINE_NX_DEPTH_FLIP,         /* 1 it is as the picture, 2 upside down */
    WINE_NX_DEPTH_REVERSED,     /* 1 what is far away is 1 in it, 2 it is 0 */
    WINE_NX_DEPTH_VALUES,       /* 0 as a projection makes them, 1 logarithms, 2 in proportion to the distance */
    WINE_NX_DEPTH_FAR,          /* the far plane, in near ones; 0 is 1000 */
    WINE_NX_DEPTH_VIEW,         /* shown instead of the picture: 1 how far away things are, 2 what is made of it */
    WINE_NX_DEPTH_ADJUSTS
};
extern int wine_nx_framegen_depth_adjusts[WINE_NX_DEPTH_ADJUSTS];
void wine_nx_framegen_depth_adjust( int what, int value );

/* What the program is to call instead of the driver's function of that name;
 * NULL for those that are nothing to do with it. All devices are the one
 * driver's: driver is the same for all of them. The device's functions that
 * are used here come from device_proc. zink: it is Mesa's, for OpenGL, whose
 * viewports tell which way up it draws. */
PFN_vkVoidFunction wine_nx_framegen_depth_proc( VkDevice device, PFN_vkGetDeviceProcAddr device_proc, const char *name,
                                                PFN_vkVoidFunction driver, int zink );
/* The device goes, and all its images with it. */
void wine_nx_framegen_depth_device_gone( VkDevice device );

struct wine_nx_framegen_depth
{
    VkImage image;
    VkImageView view;
    int inside;                 /* it is in the lowest bits of the frame itself (gl_depth.h) */
    int turned;                 /* 0 is far away in it */
    int values;                 /* WINE_NX_DEPTH_VALUES, */
    float far_plane;            /* and how far they go */
    int another;                /* not the buffer it was the time before, or not taken as it was then */
    float from[2], size[2];     /* where the frame's top left is in it, and how much of it the frame is, as parts of it */
};

/* The frames' picture is only a part of the buffer drawn with: what OpenGL's
 * swap made larger (winnx_opengl.c). Of a buffer of the frame's size. */
void wine_nx_framegen_depth_part( const float from[2], const float size[2] );
/* OpenGL's swap wrote how near things are into the frame it shows next
 * (gl_depth.h), which is one of those framegen.c is given (nvc0's). */
void wine_nx_framegen_depth_written( void );
int wine_nx_framegen_depth_was_written( void );     /* and has not been asked for since */
/* What was said by hand goes into depth, whose turned and size say what was
 * found out; begin does so by itself. */
void wine_nx_framegen_depth_adjusted( struct wine_nx_framegen_depth *depth );

/* framegen.c's: the buffer the frame about to be shown was drawn with, of
 * width x height; 0 without one. sure: 1 if the last one was of use, 0 if not,
 * -1 if it could not be told, as nothing moved. Then
 * nothing is destroyed until wine_nx_framegen_depth_end, which is told what is
 * signalled when it has been read; it is called either way. */
int wine_nx_framegen_depth_begin( VkDevice device, uint32_t width, uint32_t height, int sure,
                                  struct wine_nx_framegen_depth *depth );
void wine_nx_framegen_depth_end( VkFence read );
/* No fence of that swapchain's is there any more. */
void wine_nx_framegen_depth_forget( VkDevice device );
/* For the log: the buffer in use, or why there is none, and all there are. */
void wine_nx_framegen_depth_report( char *text, size_t size );
/* The same for the screen, in a few capitals. */
void wine_nx_framegen_depth_label( char *text, size_t size );

#ifdef __cplusplus
}
#endif
#endif
