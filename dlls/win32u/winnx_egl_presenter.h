/* Copyright 2026 Wine-NX contributors. LGPL-2.1-or-later.
 *
 * What mesa-switch's OpenGL asks of who shows its frames in its place: nvc0's
 * side of it (horizon_egl_set_presenter in src/egl/drivers/switch/egl_switch.c)
 * with libnx's types written out. win32u cannot include libnx's header beside
 * Windows' own (winnx_gl_present.h); horizon-wine/source/framegen.c can, and
 * compares the two when it is compiled.
 */
#ifndef WINE_NX_EGL_PRESENTER_H
#define WINE_NX_EGL_PRESENTER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* NvMultiFence: points the GPU's work reaches, all to be waited for. */
struct nx_gpu_fences
{
    uint32_t count;
    struct { uint32_t id, value; } fences[4];
};

/* NvSurface */
struct nx_gpu_plane
{
    uint32_t width, height;
    uint64_t color_format;
    uint32_t layout;
    uint32_t pitch;             /* bytes from one row to the next */
    uint32_t unused;
    uint32_t offset;
    uint32_t kind;
    uint32_t block_height_log2;
    uint32_t scan;
    uint32_t second_field_offset;
    uint64_t flags;
    uint64_t size;
    uint32_t compression[6];
};

/* NvGraphicBuffer: one of the pictures a window surface draws in. */
struct nx_gpu_buffer
{
    uint32_t header[3];
    int32_t  unk0;
    int32_t  nvmap_id;
    uint32_t unk2;
    uint32_t magic;
    uint32_t pid;
    uint32_t type;
    uint32_t usage;
    uint32_t format;            /* NX_GPU_FORMAT_*, or RGB565 */
    uint32_t ext_format;
    uint32_t stride;            /* pixels */
    uint32_t total_size;
    uint32_t plane_count;
    uint32_t unk12;
    struct nx_gpu_plane planes[3];
    uint64_t unused;
};

#define NX_GPU_FORMAT_RGBA_8888 1   /* PIXEL_FORMAT_* */
#define NX_GPU_FORMAT_RGBX_8888 2

/* struct horizon_egl_presenter, which has the whole description. Everything is
 * called by the thread that presents the surface's frames, Mesa's or the
 * program's, one call at a time. */
struct nx_egl_presenter
{
    uint32_t size;
    /* How many pictures the surface is to have, more than the window's three;
     * 0 leaves it to the window. Asked when a surface is made or changes its
     * size, and after each of its frames. */
    uint32_t (*wanted)( void *window, uint32_t width, uint32_t height );
    /* They are there: NULL when it cannot, and the window has none of them. */
    void *(*open)( void *window, uint32_t width, uint32_t height, const struct nx_gpu_buffer *buffers, uint32_t count,
                   uint32_t interval );
    /* Returns once nothing reads them any more. */
    void (*close)( void *presenter );
    /* The picture for the next frame; false loses the program its surface. */
    bool (*dequeue)( void *presenter, int32_t *slot, struct nx_gpu_fences *fences );
    void (*cancel)( void *presenter, int32_t slot, const struct nx_gpu_fences *fences );
    /* It is drawn once the fences are reached. false: the frame is lost, and
     * the surface goes back to the window if wanted answers 0 next. */
    bool (*queue)( void *presenter, int32_t slot, const struct nx_gpu_fences *fences );
    void (*interval)( void *presenter, uint32_t interval );
};

/* Before the first surface; false when Mesa's is of another size. */
extern bool horizon_egl_set_presenter( const struct nx_egl_presenter *presenter ) __attribute__((weak));

#endif
