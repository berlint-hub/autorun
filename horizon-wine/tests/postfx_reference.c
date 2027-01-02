/* A picture smoothed by OpenGL's FXAA or CMAA2 (source/gl_postfx.h), or with
 * its ambient occlusion (source/gl_ao.h), bloom (source/gl_bloom.h), clarity
 * (source/gl_look.h) or bump mapping (source/gl_bump.h), over Mesa's llvmpipe, for
 * vulkan_framegen.c to hold Vulkan's to. The lines go in and come out from the
 * top: the shaders are the same, and so is which way is down. */
#include "../source/gl_postfx.h"
#include "../source/gl_bloom.h"
#include "../source/gl_look.h"
#include "../source/gl_bump.h"

#include <dlfcn.h>
#include <stdlib.h>
#include <string.h>

typedef void *(*get_proc)( const char *name );

struct context
{
    void *display, *surface, *context;
    get_proc get;
    struct gl_postfx_funcs funcs;
};

/* 0 when this machine has no OpenGL to ask. */
static int context_open( struct context *c, int width, int height )
{
    static const int config_attribs[] = { 0x3033, 1, 0x3024, 8, 0x3023, 8, 0x3022, 8, 0x3021, 8, 0x3040, 8, 0x3038 };
    const int surface_attribs[] = { 0x3057, width, 0x3056, height, 0x3038 };
    void *egl = dlopen( "libEGL.so.1", RTLD_NOW ), *display, *config, *surface, *context;
    get_proc get = egl ? (get_proc)dlsym( egl, "eglGetProcAddress" ) : NULL;
    void *(*platform_display)( unsigned int, void *, const int * ) = get ? get( "eglGetPlatformDisplayEXT" ) : NULL;
    int count = 0;

    if (!platform_display || !(display = platform_display( 0x31DD, NULL, NULL )) ||
        !((unsigned int (*)( void *, int *, int * ))get( "eglInitialize" ))( display, NULL, NULL ) ||
        !((unsigned int (*)( unsigned int ))get( "eglBindAPI" ))( 0x30A2 ) ||
        !((unsigned int (*)( void *, const int *, void **, int, int * ))get( "eglChooseConfig" ))( display, config_attribs,
                                                                                                     &config, 1, &count ) ||
        !count ||
        !(surface = ((void *(*)( void *, void *, const int * ))get( "eglCreatePbufferSurface" ))( display, config,
                                                                                                    surface_attribs )) ||
        !(context = ((void *(*)( void *, void *, void *, const int * ))get( "eglCreateContext" ))( display, config, NULL,
                                                                                                     NULL )) ||
        !((unsigned int (*)( void *, void *, void *, void * ))get( "eglMakeCurrent" ))( display, surface, surface, context ) ||
        !gl_postfx_load( &c->funcs, get ))
        return 0;
    c->display = display;
    c->surface = surface;
    c->context = context;
    c->get = get;
    return 1;
}

static int context_close( struct context *c )
{
    const get_proc get = c->get;
    const unsigned int error = ((unsigned int (*)( void ))get( "glGetError" ))();

    ((unsigned int (*)( void *, void *, void *, void * ))get( "eglMakeCurrent" ))( c->display, NULL, NULL, NULL );
    ((unsigned int (*)( void *, void * ))get( "eglDestroyContext" ))( c->display, c->context );
    ((unsigned int (*)( void *, void * ))get( "eglDestroySurface" ))( c->display, c->surface );
    return !error;
}

/* pixels: width x height of 4 bytes, blue first or red. */
int postfx_reference( unsigned char *pixels, int width, int height, int blue_first, int aa, float threshold,
                      int color_edges, int sharpening, int fxaa_preset )
{
    const unsigned int order = blue_first ? 0x80E1 : 0x1908;
    struct context c;
    struct gl_postfx fx = {0};
    char error[512];
    get_proc get;
    int done;

    if (!context_open( &c, width, height )) return 0;
    get = c.get;
    ((void (*)( int, int, int, int ))get( "glViewport" ))( 0, 0, width, height );
    ((void (*)( float, float ))get( "glRasterPos2f" ))( -1.0f, -1.0f );
    ((void (*)( int, int, unsigned int, unsigned int, const void * ))get( "glDrawPixels" ))( width, height, order, 0x1401, pixels );
    fx.aa_edge_threshold = threshold;
    fx.aa_color_edges = color_edges;
    fx.aa_sharpening = sharpening;
    fx.fxaa_preset = fxaa_preset;
    done = gl_postfx_apply( &c.funcs, &fx, width, height, aa, 0, error, sizeof(error) );
    if (!done || fx.aa != aa || error[0]) fprintf( stderr, "OpenGL's own: %s\n", error );
    ((void (*)( int, int, int, int, unsigned int, unsigned int, void * ))get( "glReadPixels" ))( 0, 0, width, height, order,
                                                                                                 0x1401, pixels );
    return context_close( &c ) && done && fx.aa == aa;
}

/* The same with ambient occlusion out of depth, a value for each pixel, seen
 * through the lens that is taken where nothing is known of one. */
int ao_reference( unsigned char *pixels, const float *depth, int width, int height, int blue_first, int mode, int show,
                  int turned, int values, float far_plane )
{
    const unsigned int order = blue_first ? 0x80E1 : 0x1908;
    unsigned int textures[2], framebuffer;
    struct gl_ao_funcs own;
    struct gl_ao_lens lens;
    struct gl_ao ao = {0};
    struct context c;
    char error[512];
    int done;

    (void)gl_depth_write;       /* which is not for here */
    if (!context_open( &c, width, height ) || !gl_ao_load( &own, c.get )) return 0;
    c.funcs.GenTextures( 2, textures );
    c.funcs.BindTexture( 0x0DE1, textures[0] );
    c.funcs.TexImage2D( 0x0DE1, 0, 0x8058 /* RGBA8 */, width, height, 0, order, 0x1401, pixels );
    c.funcs.BindTexture( 0x0DE1, textures[1] );
    c.funcs.TexImage2D( 0x0DE1, 0, 0x8CAC /* DEPTH_COMPONENT32F */, width, height, 0, 0x1902, 0x1406, depth );
    c.funcs.GenFramebuffers( 1, &framebuffer );
    c.funcs.BindFramebuffer( 0x8D40, framebuffer );
    c.funcs.FramebufferTexture2D( 0x8D40, 0x8CE0, 0x0DE1, textures[0], 0 );
    c.funcs.FramebufferTexture2D( 0x8D40, 0x8D00, 0x0DE1, textures[1], 0 );
    gl_ao_lens_guess( turned, values, far_plane, width, height, &lens );
    done = gl_ao_draw( &c.funcs, &own, &ao, mode, show, 0, 0, 0, width, height, &lens, error, sizeof(error) );
    if (!done) fprintf( stderr, "OpenGL's own: %s\n", error );
    ((void (*)( int, int, int, int, unsigned int, unsigned int, void * ))c.get( "glReadPixels" ))( 0, 0, width, height, order,
                                                                                                   0x1401, pixels );
    return context_close( &c ) && done;
}

/* And with bloom. */
int bloom_reference( unsigned char *pixels, int width, int height, int blue_first, int mode )
{
    const unsigned int order = blue_first ? 0x80E1 : 0x1908;
    struct gl_bloom bloom = {0};
    struct gl_ao_funcs own;
    struct context c;
    char error[512];
    int done;

    if (!context_open( &c, width, height ) || !gl_ao_load( &own, c.get )) return 0;
    ((void (*)( int, int, int, int ))c.get( "glViewport" ))( 0, 0, width, height );
    ((void (*)( float, float ))c.get( "glRasterPos2f" ))( -1.0f, -1.0f );
    ((void (*)( int, int, unsigned int, unsigned int, const void * ))c.get( "glDrawPixels" ))( width, height, order, 0x1401, pixels );
    done = gl_bloom_draw( &c.funcs, &own, &bloom, mode, 0, 0, 0, width, height, error, sizeof(error) );
    if (!done) fprintf( stderr, "OpenGL's own: %s\n", error );
    ((void (*)( int, int, int, int, unsigned int, unsigned int, void * ))c.get( "glReadPixels" ))( 0, 0, width, height, order,
                                                                                                   0x1401, pixels );
    return context_close( &c ) && done;
}

/* And sharpened by how far away things are, depth a value for each pixel, as
 * strong as the setting's sharpness says, NULL for not at all; then with clarity. */
int look_reference( unsigned char *pixels, const float *depth, int width, int height, int blue_first, int clarity, int turned,
                    float sharpness )
{
    const unsigned int order = blue_first ? 0x80E1 : 0x1908;
    struct gl_look look = {0};
    struct gl_postfx fx = {0};
    struct gl_ao_funcs own;
    struct gl_ao_lens lens;
    struct context c;
    char error[512];
    int done = 1;

    (void)gl_depth_take;        /* which is not for here */
    if (!context_open( &c, width, height ) || !gl_ao_load( &own, c.get )) return 0;
    ((void (*)( int, int, int, int ))c.get( "glViewport" ))( 0, 0, width, height );
    ((void (*)( float, float ))c.get( "glRasterPos2f" ))( -1.0f, -1.0f );
    ((void (*)( int, int, unsigned int, unsigned int, const void * ))c.get( "glDrawPixels" ))( width, height, order, 0x1401, pixels );
    if (depth)
    {
        c.funcs.GenTextures( 1, &fx.far_depth );
        c.funcs.BindTexture( 0x0DE1, fx.far_depth );
        c.funcs.TexImage2D( 0x0DE1, 0, 0x8CAC /* DEPTH_COMPONENT32F */, width, height, 0, 0x1902, 0x1406, depth );
        c.funcs.TexParameteri( 0x0DE1, 0x2801, 0x2600 );        /* its nearest value */
        c.funcs.TexParameteri( 0x0DE1, 0x2800, 0x2600 );
        c.funcs.BindTexture( 0x0DE1, 0 );
        gl_ao_lens_guess( turned, 0, look_far( 0, 0.0f ), width, height, &lens );
        fx.far_depths[0] = lens.scale;
        fx.far_depths[1] = lens.base;
        done = gl_postfx_apply( &c.funcs, &fx, width, height, 0, gl_postfx_rcas_strength( sharpness ), error, sizeof(error) ) &&
               !fx.far_failed;
    }
    if (done && clarity) done = gl_look_draw( &c.funcs, &own, &look, clarity, 0, 0.0f, 0, width, height, error, sizeof(error) );
    if (!done) fprintf( stderr, "OpenGL's own: %s\n", error );
    ((void (*)( int, int, int, int, unsigned int, unsigned int, void * ))c.get( "glReadPixels" ))( 0, 0, width, height, order,
                                                                                                   0x1401, pixels );
    return context_close( &c ) && done;
}

/* Bump mapping, of a picture whose first row is its top one; by depth, a value
 * for each pixel, NULL for none. */
int bump_reference( unsigned char *pixels, const float *depth, int width, int height, int blue_first, int mode, int turned )
{
    const unsigned int order = blue_first ? 0x80E1 : 0x1908;
    unsigned char *rows = malloc( 4 * width * height );
    float *depths = malloc( 4 * width * height );
    struct gl_bump bump = {0};
    struct gl_ao ao = {0};
    struct gl_ao_funcs own;
    struct gl_ao_lens lens;
    struct context c;
    char error[512];
    int done, y, taken = depth != NULL;

    for (y = 0; y < height; y++)
    {
        memcpy( rows + 4 * width * y, pixels + 4 * width * (height - 1 - y), 4 * width );
        if (depth) memcpy( depths + width * y, depth + width * (height - 1 - y), 4 * width );
    }
    if (!context_open( &c, width, height ) || !gl_ao_load( &own, c.get )) return 0;
    ((void (*)( int, int, int, int ))c.get( "glViewport" ))( 0, 0, width, height );
    ((void (*)( float, float ))c.get( "glRasterPos2f" ))( -1.0f, -1.0f );
    ((void (*)( int, int, unsigned int, unsigned int, const void * ))c.get( "glDrawPixels" ))( width, height, order, 0x1401, rows );
    if (depth)
    {
        c.funcs.GenTextures( 1, &ao.depth );
        c.funcs.BindTexture( 0x0DE1, ao.depth );
        c.funcs.TexImage2D( 0x0DE1, 0, 0x8CAC /* DEPTH_COMPONENT32F */, width, height, 0, 0x1902, 0x1406, depths );
        c.funcs.TexParameteri( 0x0DE1, 0x2801, 0x2600 );        /* its nearest value */
        c.funcs.TexParameteri( 0x0DE1, 0x2800, 0x2600 );
        c.funcs.TexParameteri( 0x0DE1, 0x2802, 0x812F );        /* and nothing beside it, as gl_ao_take has it */
        c.funcs.TexParameteri( 0x0DE1, 0x2803, 0x812F );
        c.funcs.BindTexture( 0x0DE1, 0 );
        gl_ao_lens_guess( turned, 0, look_far( 0, 0.0f ), width, height, &lens );
    }
    done = gl_bump_draw( &c.funcs, &own, &bump, &ao, &taken, mode, 0, 0, 0, width, height, depth ? &lens : NULL, error, sizeof(error) );
    if (!done) fprintf( stderr, "OpenGL's own: %s\n", error );
    ((void (*)( int, int, int, int, unsigned int, unsigned int, void * ))c.get( "glReadPixels" ))( 0, 0, width, height, order,
                                                                                                   0x1401, rows );
    for (y = 0; y < height; y++) memcpy( pixels + 4 * width * y, rows + 4 * width * (height - 1 - y), 4 * width );
    free( rows );
    free( depths );
    return context_close( &c ) && done;
}
