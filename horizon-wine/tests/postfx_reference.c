/* A picture smoothed by OpenGL's FXAA or CMAA2 (source/gl_postfx.h) over Mesa's
 * llvmpipe, for vulkan_framegen.c to hold Vulkan's to. The lines go in and come
 * out from the top: the shaders are the same, and so is which way is down. */
#include "../source/gl_postfx.h"

#include <dlfcn.h>
#include <stdlib.h>
#include <string.h>

typedef void *(*get_proc)( const char *name );

/* pixels: width x height of 4 bytes, blue first or red. 0 when this machine has
 * no OpenGL to ask. */
int postfx_reference( unsigned char *pixels, int width, int height, int blue_first, int aa, float threshold,
                      int color_edges, int sharpening, int fxaa_preset )
{
    static const int config_attribs[] = { 0x3033, 1, 0x3024, 8, 0x3023, 8, 0x3022, 8, 0x3021, 8, 0x3040, 8, 0x3038 };
    const int surface_attribs[] = { 0x3057, width, 0x3056, height, 0x3038 };
    const unsigned int order = blue_first ? 0x80E1 : 0x1908;
    void *egl = dlopen( "libEGL.so.1", RTLD_NOW ), *display, *config, *surface, *context;
    get_proc get = egl ? (get_proc)dlsym( egl, "eglGetProcAddress" ) : NULL;
    void *(*platform_display)( unsigned int, void *, const int * ) = get ? get( "eglGetPlatformDisplayEXT" ) : NULL;
    struct gl_postfx_funcs funcs;
    struct gl_postfx fx = {0};
    char error[512];
    int count = 0, done;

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
        !gl_postfx_load( &funcs, get ))
        return 0;
    ((void (*)( int, int, int, int ))get( "glViewport" ))( 0, 0, width, height );
    ((void (*)( float, float ))get( "glRasterPos2f" ))( -1.0f, -1.0f );
    ((void (*)( int, int, unsigned int, unsigned int, const void * ))get( "glDrawPixels" ))( width, height, order, 0x1401, pixels );
    fx.aa_edge_threshold = threshold;
    fx.aa_color_edges = color_edges;
    fx.aa_sharpening = sharpening;
    fx.fxaa_preset = fxaa_preset;
    done = gl_postfx_apply( &funcs, &fx, width, height, aa, 0, error, sizeof(error) );
    if (!done || fx.aa != aa || error[0]) fprintf( stderr, "OpenGL's own: %s\n", error );
    ((void (*)( int, int, int, int, unsigned int, unsigned int, void * ))get( "glReadPixels" ))( 0, 0, width, height, order,
                                                                                                 0x1401, pixels );
    done = done && fx.aa == aa && !((unsigned int (*)( void ))get( "glGetError" ))();
    ((unsigned int (*)( void *, void *, void *, void * ))get( "eglMakeCurrent" ))( display, NULL, NULL, NULL );
    ((unsigned int (*)( void *, void * ))get( "eglDestroyContext" ))( display, context );
    ((unsigned int (*)( void *, void * ))get( "eglDestroySurface" ))( display, surface );
    return done;
}
