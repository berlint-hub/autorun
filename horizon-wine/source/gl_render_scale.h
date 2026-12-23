/* Copyright 2026 Wine-NX contributors. LGPL-2.1-or-later. */
/*
 * A render resolution forced on an OpenGL program (render-resolution in its
 * settings, runtime.c): whatever resolution the program set in its own
 * menu, it draws its default framebuffer smaller, and the picture is
 * enlarged to the program's size when it is shown.
 *
 * How:
 * - The program keeps drawing in its own coordinates. While the default
 *   framebuffer is bound, the viewport and scissor box it sets are scaled
 *   down into the framebuffer's bottom-left corner (opengl32's unix_wgl.c),
 *   and so are the rectangles of its blits from and to it and of its copies
 *   from it into textures. What it reads back with glReadPixels is the corner
 *   enlarged to the size it asked for. Asked for its viewport or scissor box,
 *   it is told what it set.
 * - A copy of the framebuffer into a texture keeps one texel a pixel: the
 *   texture holds the smaller picture at the smaller offset, where effects
 *   that look it up by the fragment's window position (Doom 3's heat haze,
 *   glass and other distortions) find it. Effects that look it up by the
 *   texture coordinates of a whole picture see it in a corner instead: the
 *   setting's risk, said in the launcher.
 * - When the frame is shown the corner is enlarged over the whole picture:
 *   by FSR's EASU at the swap of the screen's surface (winnx_opengl.c), or,
 *   with display mode emulation on and the upscaling not on FSR, by the
 *   bilinear draw that shows an emulated display mode's framebuffer
 *   (win32u's opengl.c).
 * - Only a window's drawable is scaled, of 320x200 or more; pbuffers and the
 *   framebuffers a program makes itself never are. The scale keeps the
 *   program's shape: the forced size is a bound, the picture as large as fits
 *   inside it.
 *
 * Pure arithmetic, so tests/gl_render_scale.c checks it on a computer and
 * runs it over Mesa.
 */
#ifndef WINE_NX_GL_RENDER_SCALE_H
#define WINE_NX_GL_RENDER_SCALE_H

#include <string.h>

/* The size a program of width x height draws at under a forced width x
 * height: the largest of its shape that fits inside, at least a pixel each
 * way. 0 when nothing is forced, the program's picture is smaller than
 * 320x200, or it already fits (the program is never drawn larger). */
static inline int gl_render_size( int forced_width, int forced_height, int width, int height,
                                  int *render_width, int *render_height )
{
    long long w, h;

    if (forced_width <= 0 || forced_height <= 0 || width < 320 || height < 200) return 0;
    if (width <= forced_width && height <= forced_height) return 0;
    if ((long long)forced_width * height <= (long long)forced_height * width)
    {
        w = forced_width;
        h = ((long long)height * forced_width * 2 + width) / (2LL * width);
    }
    else
    {
        h = forced_height;
        w = ((long long)width * forced_height * 2 + height) / (2LL * height);
    }
    if (w < 1) w = 1;
    if (h < 1) h = 1;
    if (w >= width && h >= height) return 0;
    *render_width = (int)w;
    *render_height = (int)h;
    return 1;
}

/* A coordinate of the program's, v of from, where it falls in to: rounded
 * to the nearest, halves up, the same way for both edges of a rectangle so
 * that rectangles that meet still meet. */
static inline int gl_render_scale_at( long long v, int from, int to )
{
    long long n = v * to * 2 + from, d = 2LL * from;

    return (int)(n >= 0 ? n / d : -((-n + d - 1) / d));
}

/* A rectangle at x, y of width x height in the program's coordinates
 * (from_width x from_height), in the smaller picture's (to_width x
 * to_height). A negative size is the program's error to raise: left as is. */
static inline void gl_render_scale_rect( int from_width, int from_height, int to_width, int to_height,
                                         int *x, int *y, int *width, int *height )
{
    int x0, y0;

    if (*width < 0 || *height < 0) return;
    x0 = gl_render_scale_at( *x, from_width, to_width );
    y0 = gl_render_scale_at( *y, from_height, to_height );
    *width = gl_render_scale_at( (long long)*x + *width, from_width, to_width ) - x0;
    *height = gl_render_scale_at( (long long)*y + *height, from_height, to_height ) - y0;
    *x = x0;
    *y = y0;
}

/* A blit's corners, x0 y0 to x1 y1 (either way round), likewise. */
static inline void gl_render_scale_corners( int from_width, int from_height, int to_width, int to_height,
                                            int *x0, int *y0, int *x1, int *y1 )
{
    *x0 = gl_render_scale_at( *x0, from_width, to_width );
    *x1 = gl_render_scale_at( *x1, from_width, to_width );
    *y0 = gl_render_scale_at( *y0, from_height, to_height );
    *y1 = gl_render_scale_at( *y1, from_height, to_height );
}

/* Whether a copy of width x height at x, y out of the program's
 * width x height picture grabs (nearly) all of it, as a fullscreen effect's
 * pass does before it draws the copy back over the screen. 1 when it does.
 *
 * Such a copy is of the whole picture, and the effect draws the texture it
 * went into on a quad sampled with 0..1. Left one texel a pixel that texture
 * would hold the smaller picture in its corner and whatever it held before
 * everywhere else, which the quad shows as a smaller picture surrounded by
 * that: Doom 3's artifact (the heart) did exactly that. Such a copy is
 * stretched over the whole of the texture instead, at the size the program
 * asked for (render_scale_copy_image), so the quad shows the picture. Copies
 * of a part of the picture (Doom 3's heat haze, glass) keep one texel a
 * pixel, where they look a copy up by the fragment's window position. */
static inline int gl_render_scale_grab_full( int width, int height, int x, int y, int copy_width, int copy_height )
{
    long long x0, x1, y0, y1;

    if (width <= 0 || height <= 0 || copy_width <= 0 || copy_height <= 0) return 0;
    /* What of the picture the copy takes: its rectangle, cut to the
     * picture's own edges. */
    x0 = x > 0 ? x : 0;
    y0 = y > 0 ? y : 0;
    x1 = (long long)x + copy_width;
    y1 = (long long)y + copy_height;
    if (x1 > width) x1 = width;
    if (y1 > height) y1 = height;
    /* Seven eighths each way: a copy of a picture a pixel or two smaller, as
     * a program with an odd client size makes, still counts. */
    return (x1 - x0) * 8 >= (long long)width * 7 && (y1 - y0) * 8 >= (long long)height * 7;
}

/* Where the smaller picture of a whole-picture copy goes when it is stretched
 * over a texture of width x height (the size the program asked for): the
 * whole of it, from its corner. The smaller picture is what the program's
 * viewport and scissor box were scaled into, so it is at 0,0 of the
 * framebuffer and as large as the render resolution has it. Nothing to
 * compute for a copy that is not the whole picture: render_scale_copy_rect's
 * own rectangle, one texel a pixel, stands. 1 when the whole of the texture
 * is taken, 0 when the copy keeps what it has. */
static inline int gl_render_scale_copy_whole( int width, int height, int *dx, int *dy,
                                             int *dwidth, int *dheight )
{
    if (width <= 0 || height <= 0) return 0;
    *dx = 0;
    *dy = 0;
    *dwidth = width;
    *dheight = height;
    return 1;
}

/* The resolution a program's settings name: "960x540" and the like, or off,
 * 0, empty for its own. 1 with the size, 0 for its own, -1 for anything
 * else (a typing error to report). */
static inline int gl_render_resolution_parse( const char *text, int *width, int *height )
{
    long w = 0, h = 0;
    const char *p = text;

    *width = *height = 0;
    if (!p || !*p || !strcmp( p, "0" ) || !strcmp( p, "off" ) || !strcmp( p, "-" )) return 0;
    while (*p >= '0' && *p <= '9' && w < 100000) w = w * 10 + (*p++ - '0');
    if (*p != 'x' && *p != 'X') return -1;
    p++;
    while (*p >= '0' && *p <= '9' && h < 100000) h = h * 10 + (*p++ - '0');
    if (*p || w < 64 || h < 64 || w > 8192 || h > 8192) return -1;
    *width = (int)w;
    *height = (int)h;
    return 1;
}

#endif
