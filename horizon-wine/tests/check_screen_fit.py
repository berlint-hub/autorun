#!/usr/bin/env python3
"""Display mode emulation off: the screen's surface takes the program's mode.

A program then draws straight into the screen's EGL surface. That surface was
always 1280x720, so a game in 800x600 drew into a corner of it at its own size.
nx_screen_fit resizes it to the mode (mesa-switch's eglResizeSurfaceMESA) and
the console's scaler stretches it; win32u's pointer mapping says stretched too.

And with FSR's upscaling, which picture EASU enlarges at the next swap: there
the one in the surface's corner, and with display mode emulation on the one in
the framebuffer the program drew in (wine_nx_gl_easu_takes)."""
import pathlib
import subprocess
import tempfile

root = pathlib.Path(__file__).resolve().parents[2]
nx = (root / 'dlls/win32u/winnx_opengl.c').read_text()
sysparams = (root / 'dlls/win32u/sysparams.c').read_text()
runtime = (root / 'horizon-wine/source/runtime.c').read_text()

def body(text, head):
    start = text.index(head + '\n{')
    return text[start:text.index('\n}\n', start) + 3]


covers = body(nx, 'static BOOL nx_covers_mode( struct opengl_drawable *base )')
fit = body(nx, 'static void nx_screen_fit( struct opengl_drawable *base )')
takes = body(nx, 'BOOL wine_nx_gl_easu_takes( struct opengl_drawable *base, SIZE surface, GLuint framebuffer, SIZE picture, POINT origin,\n'
                 '                            SIZE size )')
postfx = (root / 'horizon-wine/source/gl_postfx.h').read_text()
picture = postfx[postfx.index('struct gl_postfx_picture\n{'):]
picture = picture[:picture.index('\n};\n') + 4]

harness = r'''
#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include "picture_place.h"
typedef int BOOL, EGLint, EGLBoolean;
typedef unsigned int GLuint;
typedef void *EGLDisplay, *EGLSurface;
typedef struct { int cx, cy; } SIZE;
typedef struct { int x, y; } POINT;
typedef struct { int left, top, right, bottom; } RECT;
typedef void *HWND;
#define TRUE 1
#define FALSE 0
struct client_surface { HWND hwnd; };
struct opengl_drawable { struct client_surface *client; EGLSurface surface; SIZE virtual_size, monitor_size, render_size; };
struct nx_gl_drawable { struct opengl_drawable base; BOOL screen; };
static struct nx_gl_drawable *impl_from_opengl_drawable( struct opengl_drawable *base ) { return (struct nx_gl_drawable *)base; }
/* The render resolution (win32u's opengl.c): forced_* the setting, 0 none. */
static int forced_w, forced_h;
static BOOL nx_easu_failed;
static SIZE wine_nx_gl_render_size( SIZE size )
{
    SIZE render = { 0, 0 };
    if (forced_w && (size.cx > forced_w || size.cy > forced_h)) render.cx = forced_w, render.cy = forced_h;
    return render;
}
static void wine_nx_gl_set_render_size( struct opengl_drawable *drawable, SIZE render, const char *enlarged )
{
    (void)enlarged;
    drawable->render_size = render;
}
static struct { EGLDisplay display; } egl_data, *egl = &egl_data;
static int resizes, refuse, have = 1, lookups, width = 1280, height = 720;
static EGLBoolean mock_resize( EGLDisplay display, EGLSurface surface, EGLint w, EGLint h )
{
    resizes++;
    if (refuse) return 0;
    width = w; height = h;
    return 1;
}
static void *mock_proc( const char *name )
{
    lookups++;
    assert( !strcmp( name, "eglResizeSurfaceMESA" ) );
    return have ? (void *)mock_resize : NULL;
}
static EGLint mock_error( void ) { return 0x3003; }
static struct { void *(*p_eglGetProcAddress)( const char * ); EGLint (*p_eglGetError)( void ); }
    functions = { mock_proc, mock_error }, *funcs = &functions;
static char last[256];
static void nx_log( const char *format, ... )
{
    va_list args; va_start( args, format ); vsnprintf( last, sizeof(last), format, args ); va_end( args );
}
static BOOL emulate_modeset;
/* The display mode, and the screen it is shown on. */
static SIZE mode = { 1280, 720 }, screen = { 1280, 720 };
static struct client_surface window = { &window };
static int get_dpi_for_window( HWND hwnd ) { assert( hwnd == window.hwnd ); return 96; }
static RECT get_primary_monitor_rect( int dpi ) { assert( dpi == 96 ); return (RECT){ 0, 0, mode.cx, mode.cy }; }
int wine_nx_picture_mode __attribute__((weak));
typedef EGLBoolean (*PFN_eglResizeSurfaceMESA)( EGLDisplay display, EGLSurface surface, EGLint width, EGLint height );
static SIZE nx_screen_size = { 1280, 720 };
static SIZE nx_screen_refused;
static int nx_postfx_upscale;
''' + picture + 'static struct gl_postfx_picture nx_easu_picture;\n' + takes + covers + fit + r'''
static const SIZE surface_size = { 1280, 720 };

/* Display mode emulation shows a picture of width x height over place_width x
 * place_height of the screen: whether EASU does that, from framebuffer. */
static BOOL takes( struct nx_gl_drawable *d, GLuint framebuffer, int width, int height, int x, int y, int place_width,
                   int place_height )
{
    return wine_nx_gl_easu_takes( &d->base, surface_size, framebuffer, (SIZE){ width, height }, (POINT){ x, y },
                                  (SIZE){ place_width, place_height } );
}

/* A window of width x height in the display mode, with the monitor_size win32u
 * gives it: by the smaller ratio (sysparams.c, monitor_get_dpi). */
static void size_window( struct opengl_drawable *d, int width, int height )
{
    double x = (double)screen.cx / mode.cx, y = (double)screen.cy / mode.cy, scale = x < y ? x : y;

    d->virtual_size = (SIZE){ width, height };
    d->monitor_size = (SIZE){ width * scale + 0.5, height * scale + 0.5 };
}

/* The program takes a display mode, its window over all of it. */
static void full_screen( struct opengl_drawable *d, int width, int height )
{
    mode = (SIZE){ width, height };
    size_window( d, width, height );
}

static void test_takes( void )
{
    struct nx_gl_drawable d = { { &window, NULL, { 640, 480 }, { 1280, 720 }, { 0, 0 } }, TRUE }, offscreen = d;
    const struct gl_postfx_picture whole = { 5, 640, 480, 160, 0, 960, 720 }, none = { 0 };

    offscreen.screen = FALSE;
    emulate_modeset = 1;
    /* Upscaling is not on FSR: win32u draws it, as before. */
    assert( !takes( &d, 5, 640, 480, 160, 0, 960, 720 ) && !nx_easu_picture.width );
    nx_postfx_upscale = 1;
    /* Whole, between its bars; what is offscreen, another thread's perhaps,
     * leaves that as it is; after the swap it is over. */
    assert( takes( &d, 5, 640, 480, 160, 0, 960, 720 ) && !memcmp( &nx_easu_picture, &whole, sizeof(whole) ) );
    assert( !takes( &offscreen, 6, 640, 480, 0, 0, 1280, 720 ) && !memcmp( &nx_easu_picture, &whole, sizeof(whole) ) );
    nx_screen_fit( &d.base );
    assert( !memcmp( &nx_easu_picture, &none, sizeof(none) ) && !resizes );
    /* Stretched, and with its edges cropped, past the surface. */
    assert( takes( &d, 5, 640, 480, 0, 0, 1280, 720 ) && nx_easu_picture.place_width == 1280 );
    assert( takes( &d, 5, 640, 480, 0, -120, 1280, 960 ) && nx_easu_picture.y == -120 && nx_easu_picture.place_height == 960 );
    /* One higher than the surface comes from its framebuffer only: a gamma
     * ramp has it drawn into the surface's corner, which cannot hold it. */
    assert( takes( &d, 5, 1024, 768, 0, 0, 1280, 720 ) && nx_easu_picture.framebuffer == 5 );
    assert( takes( &d, 5, 1024, 768, 0, -120, 1280, 960 ) && nx_easu_picture.height == 768 );
    assert( !takes( &d, 0, 1024, 768, 0, 0, 1280, 720 ) && !nx_easu_picture.width );
    assert( takes( &d, 0, 800, 600, 0, 0, 1280, 720 ) && !nx_easu_picture.framebuffer && nx_easu_picture.width == 800 );
    /* Nothing to enlarge: its own size, or a larger mode shown smaller. */
    assert( !takes( &d, 5, 1280, 720, 0, 0, 1280, 720 ) && !nx_easu_picture.width );
    assert( !takes( &d, 5, 640, 480, 320, 120, 640, 480 ) );
    assert( !takes( &d, 5, 1024, 768, 160, 0, 960, 720 ) );
    assert( !takes( &d, 5, 1600, 1200, 0, 0, 1280, 720 ) );
    assert( !takes( &d, 5, 1280, 1024, 0, 0, 1280, 720 ) );
    /* EASU could not be had: win32u draws every one again. */
    assert( takes( &d, 5, 640, 480, 0, 0, 1280, 720 ) );
    nx_easu_failed = 1;
    assert( !takes( &d, 5, 640, 480, 0, 0, 1280, 720 ) && !nx_easu_picture.width );
    nx_easu_failed = 0;
    emulate_modeset = 0;
    nx_postfx_upscale = 0;
}

int main( void )
{
    struct opengl_drawable d = { &window, NULL, { 1280, 720 }, { 1280, 720 }, { 0, 0 } };

    test_takes();
    /* The screen's own size: nothing to do, the driver is not even asked. */
    nx_screen_fit( &d );
    assert( !resizes && !lookups );

    /* A render resolution: the drawable is given it for the next frame, with
     * emulation off only, and not after EASU failed to enlarge it. */
    forced_w = 960, forced_h = 540;
    nx_screen_fit( &d );
    assert( d.render_size.cx == 960 && d.render_size.cy == 540 && !resizes );
    emulate_modeset = 1;
    nx_screen_fit( &d );
    assert( !d.render_size.cx && !d.render_size.cy );
    emulate_modeset = 0;
    nx_easu_failed = 1;
    nx_screen_fit( &d );
    assert( !d.render_size.cx );
    nx_easu_failed = 0;
    forced_w = forced_h = 0;
    nx_screen_fit( &d );
    assert( !d.render_size.cx && !resizes && !lookups );

    /* Emulation on: win32u's framebuffer object does it. */
    full_screen( &d, 800, 600 );
    emulate_modeset = 1;
    nx_screen_fit( &d );
    assert( !resizes );
    emulate_modeset = 0;

    /* Own size: left where it was. */
    wine_nx_picture_mode = 3;
    nx_screen_fit( &d );
    assert( !resizes );
    wine_nx_picture_mode = 0;

    /* A mode of the program's own over the whole screen: once. */
    nx_screen_fit( &d );
    assert( resizes == 1 && width == 800 && height == 600 && strstr( last, "800x600, was 1280x720" ) );
    nx_screen_fit( &d );
    assert( resizes == 1 && lookups == 1 );

    /* Every mode Quake II and its kin know, most of them 4:3, whose monitor
     * size is 960x720 and never the screen's. */
    {
        static const SIZE modes[] = { { 640, 480 }, { 960, 720 }, { 1024, 768 }, { 1152, 864 }, { 1280, 960 }, { 800, 600 } };
        unsigned int i;

        for (i = 0; i < sizeof(modes) / sizeof(modes[0]); i++)
        {
            full_screen( &d, modes[i].cx, modes[i].cy );
            assert( d.monitor_size.cx == 960 && d.monitor_size.cy == 720 );
            nx_screen_fit( &d );
            assert( width == modes[i].cx && height == modes[i].cy );
        }
        resizes = 1;
    }

    /* A larger mode than the screen is scaled down the same way. */
    full_screen( &d, 1600, 1200 );
    nx_screen_fit( &d );
    assert( resizes == 2 && width == 1600 && height == 1200 );

    /* A window that is not the whole screen draws at the screen's size. */
    mode = (SIZE){ 1280, 720 };
    size_window( &d, 640, 480 );
    nx_screen_fit( &d );
    assert( resizes == 3 && width == 1280 && height == 720 );
    size_window( &d, 960, 720 );
    nx_screen_fit( &d );
    window.hwnd = NULL;  /* and one that is gone is not asked about */
    nx_screen_fit( &d );
    window.hwnd = &window;
    assert( resizes == 3 );

    /* Sizes nobody means are not asked for. */
    screen = (SIZE){ 1280, 720 };
    full_screen( &d, 1, 1 );
    nx_screen_fit( &d );
    full_screen( &d, 5000, 3000 );
    nx_screen_fit( &d );
    assert( resizes == 3 );

    /* A refusal is reported and not asked for again every frame, but another
     * size is tried, and after a success the refused one may be again. */
    refuse = 1;
    full_screen( &d, 1024, 768 );
    nx_screen_fit( &d );
    nx_screen_fit( &d );
    assert( resizes == 4 && width == 1280 && strstr( last, "resizing it to 1024x768 failed" ) );
    refuse = 0;
    full_screen( &d, 640, 480 );
    nx_screen_fit( &d );
    assert( resizes == 5 && width == 640 );
    full_screen( &d, 1024, 768 );
    nx_screen_fit( &d );
    assert( resizes == 6 && width == 1024 );
    assert( !nx_easu_picture.width );

    /* FSR's upscaling: a mode below the screen's keeps a surface of the
     * screen's size, its picture in the corner for EASU to enlarge. */
    nx_postfx_upscale = 1;
    full_screen( &d, 800, 600 );
    nx_screen_fit( &d );
    assert( resizes == 7 && width == 1280 && height == 720 );
    assert( nx_easu_picture.width == 800 && nx_easu_picture.height == 600 && strstr( last, "draws 800x600 into its corner" ) );
    nx_screen_fit( &d );
    assert( resizes == 7 && nx_easu_picture.width == 800 );
    /* One as wide as the screen and lower is enlarged too; one of its size,
     * or larger either way, is not. */
    full_screen( &d, 1280, 600 );
    nx_screen_fit( &d );
    assert( resizes == 7 && nx_easu_picture.width == 1280 && nx_easu_picture.height == 600 );
    full_screen( &d, 1280, 720 );
    nx_screen_fit( &d );
    assert( resizes == 7 && !nx_easu_picture.width );
    full_screen( &d, 1600, 1200 );
    nx_screen_fit( &d );
    assert( resizes == 8 && width == 1600 && !nx_easu_picture.width );
    /* Docked, on a screen of 1920x1080: a 720p mode drawn in its corner. */
    screen = (SIZE){ 1920, 1080 };
    full_screen( &d, 1280, 720 );
    nx_screen_fit( &d );
    assert( resizes == 9 && width == 1920 && height == 1080 && nx_easu_picture.width == 1280 && nx_easu_picture.height == 720 );
    /* Refused: the surface stays as it is, and nothing is enlarged. */
    screen = (SIZE){ 1280, 720 };
    full_screen( &d, 640, 480 );
    refuse = 1;
    nx_screen_fit( &d );
    assert( resizes == 10 && width == 1920 && !nx_easu_picture.width );
    nx_screen_fit( &d );
    assert( resizes == 10 && !nx_easu_picture.width );
    refuse = 0;
    /* The refused size is asked for again once another one was given. */
    nx_postfx_upscale = 0;
    full_screen( &d, 800, 600 );
    nx_screen_fit( &d );
    assert( resizes == 11 && width == 800 && !nx_easu_picture.width );
    nx_postfx_upscale = 1;
    nx_screen_fit( &d );
    assert( resizes == 12 && width == 1280 && nx_easu_picture.width == 800 );
    /* EASU failed: the console stretches it after all, from the next frame on. */
    nx_easu_failed = 1;
    nx_screen_fit( &d );
    assert( resizes == 13 && width == 800 && height == 600 && !nx_easu_picture.width );
    nx_easu_failed = 0;
    nx_screen_fit( &d );
    assert( resizes == 14 && width == 1280 && nx_easu_picture.width == 800 );
    /* Emulation on, or own size: none either. */
    emulate_modeset = 1;
    nx_screen_fit( &d );
    assert( !nx_easu_picture.width );
    emulate_modeset = 0;
    wine_nx_picture_mode = 3;
    nx_screen_fit( &d );
    assert( !nx_easu_picture.width );
    wine_nx_picture_mode = 0;
    /* FSR off again: the surface takes the mode, as before. */
    nx_postfx_upscale = 0;
    nx_screen_fit( &d );
    assert( resizes == 15 && width == 800 && !nx_easu_picture.width );
    return 0;
}
'''
with tempfile.TemporaryDirectory(prefix='autorun-screen-fit-') as tmp:
    source = pathlib.Path(tmp) / 'screen_fit.c'
    source.write_text(harness)
    binary = pathlib.Path(tmp) / 'screen_fit'
    subprocess.run(['cc', '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter', '-Wno-address',
                    '-I', str(root / 'horizon-wine/source'), '-fsanitize=address,undefined', str(source), '-o', str(binary)],
                   check=True)
    subprocess.run([str(binary)], check=True)

# After a swap, when the surface is the thread's draw surface, and only the screen's.
swap = nx[nx.index('static BOOL nx_drawable_swap( struct opengl_drawable *base )\n{'):]
swap = swap[:swap.index('\n}\n')]
assert swap.index('ret = funcs->p_eglSwapBuffers( egl->display, base->surface );') < swap.index('if (ret) nx_screen_fit( base );')
# A new surface is the screen's size again, and the window is when it goes back.
create = nx[nx.index('static BOOL nx_surface_create('):]
assert 'nx_screen_size.cx = 1280;' in create and 'nx_screen_refused.cx = nx_screen_refused.cy = 0;' in create
release = runtime[runtime.index('void wine_nx_gl_release_window(void)'):]
release = release[:release.index('\n}\n')]
assert release.index('nwindowSetDimensions( nwindowGetDefault(), WINE_NX_FB_W, WINE_NX_FB_H );') < release.index('wine_nx_compositor_resume();')
# Quake II's gl_mode 5 is offered: refused, it falls back to 640x480 (Anachronox).
assert '{ 960,  720},' in sysparams[sysparams.index('static SIZE *get_screen_sizes('):sysparams.index('static DEVMODEW *get_virtual_modes(')]
# A finger lands where the picture is (check_picture_place.py runs it).
ratios = sysparams[sysparams.index('static void source_virt_to_raw_ratios('):]
assert ratios.index('if (!emulate_modeset && nx_vulkan.picture == NX_VULKAN_NONE && mode != PICTURE_OWN_SIZE) '
                    'mode = PICTURE_STRETCHED;') < ratios.index('scale = picture_scale( mode, 0, cur_w, cur_h, phys_w, phys_h );')
assert 'memset( &nx_easu_picture, 0, sizeof(nx_easu_picture) );' in create
print('screen surface at the program\'s mode, or at the screen\'s for FSR to enlarge: ok')
