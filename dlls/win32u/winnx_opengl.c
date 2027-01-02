/*
 * OpenGL for the Switch display driver
 *
 * Copyright 2026 Wine-NX contributors
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 */

#if 0
#pragma makedep unix
#endif

#include "config.h"

#ifdef __SWITCH__

#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <pthread.h>

#include "ntstatus.h"
#define WIN32_NO_STATUS
#include "win32u_private.h"
#include "wine/opengl_driver.h"
#include "wine/debug.h"
#include "../../horizon-wine/source/osk.h"
#include "winnx_fps.h"
#include "../../horizon-wine/source/fpslocker.h"
#define SCANLINES_GL
#include "../../horizon-wine/source/gl_postfx.h"
#include "../../horizon-wine/source/gl_framegen.h"
#include "../../horizon-wine/source/gl_depth.h"
#include "../../horizon-wine/source/gl_bloom.h"
#include "../../horizon-wine/source/gl_fog.h"
#include "../../horizon-wine/source/gl_look.h"
#include "../../horizon-wine/source/gl_bump.h"
#include "../../horizon-wine/source/framegen_depth_keys.h"
#include "../../horizon-wine/source/picture_place.h"
#include "../../horizon-wine/source/scanlines.h"

WINE_DEFAULT_DEBUG_CHANNEL(wgl);

/* The runtime hands the screen's NWindow to one OpenGL surface at a time
 * (horizon-wine/source/runtime.c). */
extern void *wine_nx_gl_acquire_window( void );
extern int wine_nx_dxvk_wraps_ddraw __attribute__((weak));  /* runtime.c */
extern int wine_nx_vk_served __attribute__((weak));         /* winnx_vulkan.c */
extern void wine_nx_gl_release_window( void );
extern void wine_nx_runtime_trace( const char *msg ) __attribute__((weak));
extern int  wine_nx_osk_translucent( void ) __attribute__((weak));
extern int  wine_nx_osk_opaque( void ) __attribute__((weak));
extern int  wine_nx_cursor_state( int *x, int *y, int *visible ) __attribute__((weak));
extern void wine_nx_cursor_bitmap( uint32_t *rgba ) __attribute__((weak));
/* The program's DXVK HUD setting is on: Autorun draws the frame rate over its
 * OpenGL frames, which DXVK's HUD never sees (runtime.c, winnx_fps.h). */
extern int wine_nx_fps_counter __attribute__((weak));
/* FPSLocker's target and the panel's rate (saltynx.c). */
extern int wine_nx_fps_lock_target __attribute__((weak));
extern int wine_nx_fps_lock_panel __attribute__((weak));

static const struct egl_platform *egl;
static const struct opengl_funcs *funcs;
static const struct opengl_drawable_funcs nx_drawable_funcs;

/* Vulkan's frame generation, for the frames of Mesa's two drivers as well
 * (winnx_gl_present.h, with a mesa-switch's Vulkan): before Mesa's display is
 * opened; when the screen is a program's OpenGL's and when it no longer is;
 * and what becomes of the frame it draws now, 2 when frame generation shows
 * it, 1 when one of the next will be such, 0 when none is going to be. */
extern void wine_nx_gl_present_init( void ) __attribute__((weak));
extern void wine_nx_gl_present_screen( int has ) __attribute__((weak));
extern int wine_nx_gl_present_state( void ) __attribute__((weak));

struct nx_gl_drawable
{
    struct opengl_drawable base;
    BOOL screen;  /* this drawable shares the screen's EGL surface */
    LONG generation;
};

struct nx_client_surface
{
    struct client_surface base;
    SIZE size;
    LONG generation;
};

static void nx_client_surface_destroy( struct client_surface *client )
{
}

static void nx_client_surface_update( struct client_surface *client )
{
    struct nx_client_surface *surface = CONTAINING_RECORD( client, struct nx_client_surface, base );
    const RECT *rect = client->raw ? &client->monitor_rect : &client->virtual_rect;
    SIZE size;
    BOOL offscreen, changed;

    if (!client->format) return; /* Vulkan clients have no WGL pixel format. */
    size = (SIZE){ max( 1, rect->right - rect->left ), max( 1, rect->bottom - rect->top ) };
    offscreen = !(get_window_long( client->hwnd, GWL_STYLE ) & WS_VISIBLE);
    if (!offscreen && client->hwnd != client->toplevel) offscreen = !is_window_visible( client->hwnd );
    /* DXVK's own ddraw.dll over Wine's: the screen is for its Vulkan surface. */
    if (!offscreen && &wine_nx_dxvk_wraps_ddraw && wine_nx_dxvk_wraps_ddraw &&
        &wine_nx_vk_served && __atomic_load_n( &wine_nx_vk_served, __ATOMIC_ACQUIRE ))
    {
        static LONG logged;

        offscreen = TRUE;
        if (!InterlockedExchange( &logged, 1 ) && &wine_nx_runtime_trace)
            wine_nx_runtime_trace( "[NXGL] an OpenGL surface stays offscreen: the screen is left to DXVK's Vulkan surface" );
    }
    changed = InterlockedExchange( &client->offscreen, offscreen ) != offscreen;

    if (changed || (offscreen && (size.cx != surface->size.cx || size.cy != surface->size.cy)))
        InterlockedIncrement( &surface->generation );
    surface->size = size;
}

static void nx_client_surface_present( struct client_surface *client, HDC hdc )
{
}

static const struct client_surface_funcs nx_client_surface_funcs =
{
    .size = sizeof(struct nx_client_surface),
    .destroy = nx_client_surface_destroy,
    .detach = nx_client_surface_destroy,
    .update = nx_client_surface_update,
    .present = nx_client_surface_present,
};

struct client_surface *wine_nx_drv_CreateClientSurface( HWND hwnd, int format, BOOL raw )
{
    struct client_surface *client = client_surface_create( &nx_client_surface_funcs, hwnd, format, raw );

    if (client) nx_client_surface_update( client );
    return client;
}

/* The one EGL surface on the screen's NWindow, and the drawables sharing it.
 * win32u gives a window a second drawable whenever another context is made
 * current on it while the first is still in use - wined3d does exactly that
 * when it replaces its caps context with a versioned one - so the drawables
 * of a window share the surface rather than each asking for the screen. */
static pthread_mutex_t nx_screen_mutex = PTHREAD_MUTEX_INITIALIZER;
static EGLSurface nx_screen_surface;
static unsigned int nx_screen_refs;
static int nx_screen_format;

static struct nx_gl_drawable *impl_from_opengl_drawable( struct opengl_drawable *base )
{
    return CONTAINING_RECORD( base, struct nx_gl_drawable, base );
}

BOOL wine_nx_gl_drawable_matches_window( struct opengl_drawable *base )
{
    struct nx_client_surface *client;

    if (base->funcs != &nx_drawable_funcs) return TRUE;
    if (!base->client || base->client->funcs != &nx_client_surface_funcs) return TRUE;
    client = CONTAINING_RECORD( base->client, struct nx_client_surface, base );
    return impl_from_opengl_drawable( base )->generation ==
           InterlockedCompareExchange( &client->generation, 0, 0 );
}

static void nx_log( const char *format, ... )
{
    char buffer[256];
    va_list args;

    if (!&wine_nx_runtime_trace) return;
    va_start( args, format );
    vsnprintf( buffer, sizeof(buffer), format, args );
    va_end( args );
    wine_nx_runtime_trace( buffer );
}

/* The EGL config of a pixel format, as win32u's egldrv chooses it for pbuffers. */
static EGLConfig nx_config_for_format( int format )
{
    return egl->configs[(format - 1) % egl->config_count];
}

static void nx_drawable_destroy( struct opengl_drawable *base )
{
    struct nx_gl_drawable *gl = impl_from_opengl_drawable( base );
    EGLSurface surface = NULL;

    if (!gl->screen)
    {
        /* win32u destroys the EGL surface after this callback. */
        return;
    }

    /* The screen's surface outlives this drawable while another one shares it;
     * take it away from win32u either way, so the framebuffer only gets the
     * NWindow back once the surface is really gone. */
    base->surface = NULL;

    pthread_mutex_lock( &nx_screen_mutex );
    if (nx_screen_refs && !--nx_screen_refs)
    {
        surface = nx_screen_surface;
        nx_screen_surface = NULL;
    }
    pthread_mutex_unlock( &nx_screen_mutex );

    if (!surface) return;
    funcs->p_eglDestroySurface( egl->display, surface );
    if (wine_nx_gl_present_screen) wine_nx_gl_present_screen( 0 );
    wine_nx_gl_release_window();
}

/* The swap interval of the screen's surface as last set: the program's, or
 * the one FPSLocker's target asks for (nx_fps_lock_frame); -1 for a new surface. */
static EGLint nx_swap_interval_set = -1;

/* The program's VSync setting (runtime.c): 1 on, 0 off; none, the game's. */
extern int wine_nx_vsync __attribute__((weak));

/* The swap interval the screen has for the game's own (-1 when it never set
 * one: EGL's 1): with VSync on, at least one refresh, a game asking for every
 * second keeping it; with VSync off, none. wined3d's interval is the game's
 * Direct3D one, so its frames have it too. */
static EGLint nx_vsync_interval( EGLint game )
{
    int vsync = &wine_nx_vsync ? __atomic_load_n( &wine_nx_vsync, __ATOMIC_RELAXED ) : -1;

    if (!vsync) return 0;
    if (vsync > 0 && game < 1) return 1;
    return game;
}

static void nx_drawable_flush( struct opengl_drawable *base, UINT flags )
{
    TRACE( "drawable %s, flags %#x\n", debugstr_opengl_drawable( base ), flags );

    if (impl_from_opengl_drawable( base )->screen && (flags & GL_FLUSH_INTERVAL))
    {
        EGLint interval = nx_vsync_interval( abs( base->interval ) );

        funcs->p_eglSwapInterval( egl->display, interval );
        nx_swap_interval_set = interval;
    }
    if (flags & GL_FLUSH_UPDATED)
    {
        static int told_cx, told_cy, told_mx, told_my;

        if (base->virtual_size.cx != told_cx || base->virtual_size.cy != told_cy ||
            base->monitor_size.cx != told_mx || base->monitor_size.cy != told_my)
        {
            told_cx = base->virtual_size.cx;
            told_cy = base->virtual_size.cy;
            told_mx = base->monitor_size.cx;
            told_my = base->monitor_size.cy;
            nx_log( "[NXGL] the window's surface is %dx%d, the monitor %dx%d%s",
                    told_cx, told_cy, told_mx, told_my,
                    impl_from_opengl_drawable( base )->screen ? "" : ", offscreen" );
        }
    }
}

/* Frames presented and the time inside eglSwapBuffers, for [PROGRESS]. */
extern unsigned long long horizon_interrupt_time(void);
unsigned int wine_nx_gl_swaps;
unsigned long long wine_nx_gl_swap_time;  /* 100 ns */
/* The runtime's [FRAMES] line (horizon-wine/source/frame_pacing.h). */
extern void wine_nx_frame_presented( unsigned int tid, unsigned long long present_100ns ) __attribute__((weak));

/* The floating keyboard (horizon-wine/source/osk.c), put into the back
 * buffer just before it is shown: its picture in a texture of each context's
 * own, blitted from a framebuffer of its own onto the window's. Everything
 * the blit and the upload depend on is put back as the program left it. */
struct nx_osk_gl
{
    EGLContext context;
    GLuint texture, framebuffer;
    GLuint menu_program, menu_array;
    GLuint cursor_texture;
    GLuint fps_texture;
    unsigned int fps_shown;  /* the rate the texture holds, plus one; 0 for none */
    unsigned int fps_shown_made;  /* and the rate of frames shown with it, made ones too; 0 for none */
    BOOL menu_failed;
    GLuint scan_program;
    GLint scan_lines, scan_edge, scan_height;
    BOOL scan_failed;
    int width, height;
    unsigned int generation;
    BOOL bar;               /* the texture holds the hotbar, not the keyboard, a panel or the menu */
    void *pixels;
    struct gl_postfx postfx;  /* the program's own names for its post-processing */
    struct gl_framegen framegen;  /* and for frame generation, with the frames it keeps */
    struct gl_depth depth;  /* and for what Vulkan's is told of the depth */
    struct gl_depth world;  /* and for sharpening by it */
    struct gl_look look;    /* and for clarity and trails */
    struct look_trail trail;
    int look_said;          /* of them, a bit for each that was logged */
    BOOL look_said_cost, far_said;
};
static struct nx_osk_gl nx_osk_gl[8];
static unsigned int nx_osk_gl_next;
static pthread_mutex_t nx_osk_gl_lock = PTHREAD_MUTEX_INITIALIZER;
static PFN_glGenFramebuffers p_glGenFramebuffers;
static PFN_glBindFramebuffer p_glBindFramebuffer;
static PFN_glFramebufferTexture2D p_glFramebufferTexture2D;
static PFN_glBlitFramebuffer p_glBlitFramebuffer;
static PFN_glIsFramebuffer p_glIsFramebuffer;
static PFN_glBindBuffer p_glBindBuffer;
static PFN_glCreateShader p_glCreateShader;
static PFN_glShaderSource p_glShaderSource;
static PFN_glCompileShader p_glCompileShader;
static PFN_glGetShaderiv p_glGetShaderiv;
static PFN_glDeleteShader p_glDeleteShader;
static PFN_glCreateProgram p_glCreateProgram;
static PFN_glAttachShader p_glAttachShader;
static PFN_glLinkProgram p_glLinkProgram;
static PFN_glGetProgramiv p_glGetProgramiv;
static PFN_glDeleteProgram p_glDeleteProgram;
static PFN_glUseProgram p_glUseProgram;
static PFN_glIsProgram p_glIsProgram;
static PFN_glActiveTexture p_glActiveTexture;
static PFN_glBlendFuncSeparate p_glBlendFuncSeparate;
static PFN_glBlendEquationSeparate p_glBlendEquationSeparate;
static PFN_glGenVertexArrays p_glGenVertexArrays;
static PFN_glBindVertexArray p_glBindVertexArray;
static PFN_glIsVertexArray p_glIsVertexArray;
static PFN_glBindSampler p_glBindSampler;
static PFN_glClipControl p_glClipControl;
static PFN_glGetUniformLocation p_glGetUniformLocation;
static PFN_glUniform1f p_glUniform1f;
static PFN_glUniform4f p_glUniform4f;
static BOOL nx_menu_gl_loaded, nx_menu_gl_usable, nx_menu_gl_logged;
#define NX_SCREEN_CLEARS 8
static BOOL nx_osk_shown;
static BOOL nx_bar_shown;       /* the hotbar, on a thread the program's need not wait for */
static unsigned int nx_screen_clears;

static const char nx_menu_gl_vertex[] =
    "#version 130\n"
    "out vec2 coord;\n"
    "void main()\n"
    "{\n"
    "    vec2 c = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);\n"
    "    coord = vec2(c.x, 1.0 - c.y);\n"
    "    gl_Position = vec4(c * 2.0 - 1.0, 0.0, 1.0);\n"
    "}\n";

static const char nx_menu_gl_fragment[] =
    "#version 130\n"
    "in vec2 coord;\n"
    "out vec4 color;\n"
    "uniform sampler2D menu;\n"
    "void main()\n"
    "{\n"
    "    color = texture(menu, coord);\n"
    "}\n";

static BOOL nx_menu_gl_load( void )
{
    if (nx_menu_gl_loaded) return nx_menu_gl_usable;
    nx_menu_gl_loaded = TRUE;
    p_glCreateShader = (void *)funcs->p_eglGetProcAddress( "glCreateShader" );
    p_glShaderSource = (void *)funcs->p_eglGetProcAddress( "glShaderSource" );
    p_glCompileShader = (void *)funcs->p_eglGetProcAddress( "glCompileShader" );
    p_glGetShaderiv = (void *)funcs->p_eglGetProcAddress( "glGetShaderiv" );
    p_glDeleteShader = (void *)funcs->p_eglGetProcAddress( "glDeleteShader" );
    p_glCreateProgram = (void *)funcs->p_eglGetProcAddress( "glCreateProgram" );
    p_glAttachShader = (void *)funcs->p_eglGetProcAddress( "glAttachShader" );
    p_glLinkProgram = (void *)funcs->p_eglGetProcAddress( "glLinkProgram" );
    p_glGetProgramiv = (void *)funcs->p_eglGetProcAddress( "glGetProgramiv" );
    p_glDeleteProgram = (void *)funcs->p_eglGetProcAddress( "glDeleteProgram" );
    p_glUseProgram = (void *)funcs->p_eglGetProcAddress( "glUseProgram" );
    p_glIsProgram = (void *)funcs->p_eglGetProcAddress( "glIsProgram" );
    p_glActiveTexture = (void *)funcs->p_eglGetProcAddress( "glActiveTexture" );
    p_glBlendFuncSeparate = (void *)funcs->p_eglGetProcAddress( "glBlendFuncSeparate" );
    p_glBlendEquationSeparate = (void *)funcs->p_eglGetProcAddress( "glBlendEquationSeparate" );
    p_glGenVertexArrays = (void *)funcs->p_eglGetProcAddress( "glGenVertexArrays" );
    p_glBindVertexArray = (void *)funcs->p_eglGetProcAddress( "glBindVertexArray" );
    p_glIsVertexArray = (void *)funcs->p_eglGetProcAddress( "glIsVertexArray" );
    p_glBindSampler = (void *)funcs->p_eglGetProcAddress( "glBindSampler" );
    p_glClipControl = (void *)funcs->p_eglGetProcAddress( "glClipControl" );
    p_glGetUniformLocation = (void *)funcs->p_eglGetProcAddress( "glGetUniformLocation" );
    p_glUniform1f = (void *)funcs->p_eglGetProcAddress( "glUniform1f" );
    p_glUniform4f = (void *)funcs->p_eglGetProcAddress( "glUniform4f" );
    nx_menu_gl_usable = p_glCreateShader && p_glShaderSource && p_glCompileShader && p_glGetShaderiv &&
                        p_glDeleteShader && p_glCreateProgram && p_glAttachShader && p_glLinkProgram &&
                        p_glGetProgramiv && p_glDeleteProgram && p_glUseProgram && p_glIsProgram &&
                        p_glActiveTexture && p_glBlendFuncSeparate && p_glBlendEquationSeparate &&
                        p_glGenVertexArrays && p_glBindVertexArray && p_glIsVertexArray;
    return nx_menu_gl_usable;
}

static GLuint nx_menu_gl_shader( GLenum type, const char *source )
{
    GLuint shader = p_glCreateShader( type );
    GLint compiled = 0;

    if (!shader) return 0;
    p_glShaderSource( shader, 1, &source, NULL );
    p_glCompileShader( shader );
    p_glGetShaderiv( shader, GL_COMPILE_STATUS, &compiled );
    if (compiled) return shader;
    p_glDeleteShader( shader );
    return 0;
}

/* A program that draws source over the viewport; 0 when it cannot be built. */
static GLuint nx_menu_gl_program( const char *source )
{
    GLuint vertex, fragment, program;
    GLint linked = 0;

    vertex = nx_menu_gl_shader( GL_VERTEX_SHADER, nx_menu_gl_vertex );
    fragment = nx_menu_gl_shader( GL_FRAGMENT_SHADER, source );
    program = vertex && fragment ? p_glCreateProgram() : 0;
    if (program)
    {
        p_glAttachShader( program, vertex );
        p_glAttachShader( program, fragment );
        p_glLinkProgram( program );
        p_glGetProgramiv( program, GL_LINK_STATUS, &linked );
        if (!linked) p_glDeleteProgram( program );
    }
    if (vertex) p_glDeleteShader( vertex );
    if (fragment) p_glDeleteShader( fragment );
    return linked ? program : 0;
}

static BOOL nx_menu_gl_prepare( struct nx_osk_gl *osk )
{
    GLuint program;

    if (osk->menu_failed || !nx_menu_gl_load()) return FALSE;
    if (osk->menu_program && p_glIsProgram( osk->menu_program ) && osk->menu_array &&
        p_glIsVertexArray( osk->menu_array ))
        return TRUE;
    osk->menu_program = osk->menu_array = 0;
    if ((program = nx_menu_gl_program( nx_menu_gl_fragment ))) p_glGenVertexArrays( 1, &osk->menu_array );
    if (!program || !osk->menu_array)
    {
        osk->menu_failed = TRUE;
        nx_log( "[NXGL] settings menu: the blending program could not be built, it is shown opaque" );
        return FALSE;
    }
    osk->menu_program = program;
    if (!nx_menu_gl_logged)
    {
        nx_menu_gl_logged = TRUE;
        nx_log( "[NXGL] settings menu drawn by the GPU over the frame" );
    }
    return TRUE;
}

/* The menu and the cursor are drawn in the program's own context, at its swap:
 * as GL has it, from the bottom of the window up. wined3d draws to its
 * render targets the other way up (glClipControl(GL_UPPER_LEFT), with
 * ARB_clip_control) and leaves it so when it presents with a blit, so with
 * display mode emulation off, where the program's context draws the window
 * itself, the menu came out upside down. With emulation on it was drawn in
 * win32u's own context, which never turns it. The origin is put back after. */
static GLint nx_quad_gl_clip_origin( void )
{
    GLint origin = 0;

    if (!p_glClipControl) return 0;
    funcs->p_glGetIntegerv( GL_CLIP_ORIGIN, &origin );
    if (!origin) funcs->p_glGetError();  /* a context without clip control: the query's error is ours */
    return origin;
}

/* tex blended over the place, or with lines those (scanlines.h) and no texture. */
static BOOL nx_quad_gl_draw( struct nx_osk_gl *osk, GLuint tex, const struct scanlines *lines, int x, int y, int w, int h,
                             EGLint height )
{
    GLint program, array, active, texture, sampler = 0, viewport[4];
    GLint src_rgb, dst_rgb, src_alpha, dst_alpha, equation_rgb, equation_alpha;
    GLint clip_origin, clip_depth = 0;
    GLboolean blend, depth, stencil, cull, discard, alpha, mask[4];

    if (!nx_menu_gl_prepare( osk )) return FALSE;

    if ((clip_origin = nx_quad_gl_clip_origin()) == GL_UPPER_LEFT)
    {
        funcs->p_glGetIntegerv( GL_CLIP_DEPTH_MODE, &clip_depth );
        p_glClipControl( GL_LOWER_LEFT, clip_depth );
    }

    funcs->p_glGetIntegerv( GL_CURRENT_PROGRAM, &program );
    funcs->p_glGetIntegerv( GL_VERTEX_ARRAY_BINDING, &array );
    funcs->p_glGetIntegerv( GL_ACTIVE_TEXTURE, &active );
    funcs->p_glGetIntegerv( GL_VIEWPORT, viewport );
    funcs->p_glGetIntegerv( GL_BLEND_SRC_RGB, &src_rgb );
    funcs->p_glGetIntegerv( GL_BLEND_DST_RGB, &dst_rgb );
    funcs->p_glGetIntegerv( GL_BLEND_SRC_ALPHA, &src_alpha );
    funcs->p_glGetIntegerv( GL_BLEND_DST_ALPHA, &dst_alpha );
    funcs->p_glGetIntegerv( GL_BLEND_EQUATION_RGB, &equation_rgb );
    funcs->p_glGetIntegerv( GL_BLEND_EQUATION_ALPHA, &equation_alpha );
    funcs->p_glGetBooleanv( GL_COLOR_WRITEMASK, mask );
    blend = funcs->p_glIsEnabled( GL_BLEND );
    depth = funcs->p_glIsEnabled( GL_DEPTH_TEST );
    stencil = funcs->p_glIsEnabled( GL_STENCIL_TEST );
    cull = funcs->p_glIsEnabled( GL_CULL_FACE );
    discard = funcs->p_glIsEnabled( GL_RASTERIZER_DISCARD );
    alpha = gl_postfx_has_alpha_test( funcs->p_glGetString( GL_VERSION ) ) && funcs->p_glIsEnabled( GL_ALPHA_TEST );
    p_glActiveTexture( GL_TEXTURE0 );
    funcs->p_glGetIntegerv( GL_TEXTURE_BINDING_2D, &texture );
    if (p_glBindSampler) funcs->p_glGetIntegerv( GL_SAMPLER_BINDING, &sampler );

    p_glUseProgram( lines ? osk->scan_program : osk->menu_program );
    if (lines)
    {
        p_glUniform4f( osk->scan_lines, lines->period, lines->dark, lines->light, lines->top );
        p_glUniform4f( osk->scan_edge, lines->reach, lines->radius, lines->width, lines->height );
        p_glUniform1f( osk->scan_height, height );
    }
    p_glBindVertexArray( osk->menu_array );
    funcs->p_glBindTexture( GL_TEXTURE_2D, tex );
    if (p_glBindSampler) p_glBindSampler( 0, 0 );
    funcs->p_glViewport( x, height - y - h, w, h );
    funcs->p_glEnable( GL_BLEND );
    if (lines) p_glBlendFuncSeparate( GL_DST_COLOR, GL_SRC_COLOR, GL_ZERO, GL_ONE );
    else p_glBlendFuncSeparate( GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA );
    p_glBlendEquationSeparate( GL_FUNC_ADD, GL_FUNC_ADD );
    funcs->p_glColorMask( GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE );
    funcs->p_glDisable( GL_DEPTH_TEST );
    funcs->p_glDisable( GL_STENCIL_TEST );
    funcs->p_glDisable( GL_CULL_FACE );
    funcs->p_glDisable( GL_RASTERIZER_DISCARD );
    if (alpha) funcs->p_glDisable( GL_ALPHA_TEST );
    funcs->p_glDrawArrays( GL_TRIANGLES, 0, 3 );

    if (alpha) funcs->p_glEnable( GL_ALPHA_TEST );
    if (discard) funcs->p_glEnable( GL_RASTERIZER_DISCARD );
    if (cull) funcs->p_glEnable( GL_CULL_FACE );
    if (stencil) funcs->p_glEnable( GL_STENCIL_TEST );
    if (depth) funcs->p_glEnable( GL_DEPTH_TEST );
    if (!blend) funcs->p_glDisable( GL_BLEND );
    funcs->p_glColorMask( mask[0], mask[1], mask[2], mask[3] );
    p_glBlendEquationSeparate( equation_rgb, equation_alpha );
    p_glBlendFuncSeparate( src_rgb, dst_rgb, src_alpha, dst_alpha );
    funcs->p_glViewport( viewport[0], viewport[1], viewport[2], viewport[3] );
    if (p_glBindSampler) p_glBindSampler( 0, sampler );
    funcs->p_glBindTexture( GL_TEXTURE_2D, texture );
    p_glActiveTexture( active );
    p_glBindVertexArray( array );
    p_glUseProgram( program );
    if (clip_origin == GL_UPPER_LEFT) p_glClipControl( GL_UPPER_LEFT, clip_depth );
    return TRUE;
}

static BOOL nx_menu_gl_draw( struct nx_osk_gl *osk, const struct wine_nx_osk_frame *frame, EGLint height )
{
    return nx_quad_gl_draw( osk, osk->texture, NULL, frame->x, frame->y, frame->width, frame->height, height );
}

/* Scanlines and the screen's edges over the finished picture in the window's framebuffer, which is
 * bound, without scissor or sRGB. */
static void nx_scan_gl_draw( struct nx_osk_gl *osk, const struct scanlines *lines, EGLint width, EGLint height )
{
    static struct scanlines logged;
    static EGLint logged_height;

    if (osk->scan_failed || !nx_menu_gl_prepare( osk )) return;
    if (!osk->scan_program || !p_glIsProgram( osk->scan_program ))
    {
        osk->scan_program = p_glGetUniformLocation && p_glUniform1f && p_glUniform4f ?
                            nx_menu_gl_program( scanlines_gl_fragment ) : 0;
        if (!osk->scan_program)
        {
            osk->scan_failed = TRUE;
            nx_log( "[NXGL] scanlines: they could not be set up, the picture stays without" );
            return;
        }
        osk->scan_lines = p_glGetUniformLocation( osk->scan_program, "lines" );
        osk->scan_edge = p_glGetUniformLocation( osk->scan_program, "edge" );
        osk->scan_height = p_glGetUniformLocation( osk->scan_program, "height" );
    }
    if (!nx_quad_gl_draw( osk, 0, lines, 0, 0, width, height, height )) return;
    if (!lines->period || (!memcmp( &logged, lines, sizeof(logged) ) && logged_height == height)) return;
    logged = *lines;
    logged_height = height;
    nx_log( "[NXGL] scanlines over the finished picture, %dx%d: a dark line every %d, %d %% as bright", (int)width,
            (int)height, (int)lines->period, (int)(lines->dark * 100.0f + 0.5f) );
}

static void nx_cursor_gl_draw( struct nx_osk_gl *osk, int cx, int cy, EGLint width, EGLint height )
{
    int draw_x, draw_y, draw_w, draw_h;

    if (!wine_nx_cursor_bitmap || !nx_menu_gl_prepare( osk )) return;
    if (!osk->cursor_texture || !funcs->p_glIsTexture( osk->cursor_texture ))
    {
        uint32_t pixels[12 * 19];

        wine_nx_cursor_bitmap( pixels );
        funcs->p_glGenTextures( 1, &osk->cursor_texture );
        funcs->p_glBindTexture( GL_TEXTURE_2D, osk->cursor_texture );
        funcs->p_glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST );
        funcs->p_glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST );
        funcs->p_glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE );
        funcs->p_glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE );
        funcs->p_glTexImage2D( GL_TEXTURE_2D, 0, GL_RGBA8, 12, 19, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels );
    }
    draw_x = cx * (int)width / 1280;
    draw_y = cy * (int)height / 720;
    draw_w = width > 1280 ? (12 * (int)width + 640) / 1280 : 12;
    draw_h = height > 720 ? (19 * (int)height + 360) / 720 : 19;
    nx_quad_gl_draw( osk, osk->cursor_texture, NULL, draw_x, draw_y, draw_w, draw_h, height );
}

/* The frame rate over the last half second, from the screen's swaps, and with
 * frame generation the rate of the frames shown, made ones too; all of it
 * under nx_osk_gl_lock. */
static unsigned long long nx_fps_since;
static unsigned int nx_fps_frames, nx_fps_value, nx_fps_presents, nx_fps_shown;
static BOOL nx_fps_logged;

/* A swap of the program's, which showed presents frames (2 with one made). */
static void nx_fps_count( unsigned int presents )
{
    unsigned long long now = horizon_interrupt_time(), half;

    if (!nx_fps_since) nx_fps_since = now;
    nx_fps_frames++;
    nx_fps_presents += presents;
    if (now - nx_fps_since < 5000000) return;
    half = (now - nx_fps_since) / 2;
    nx_fps_value = (unsigned int)((nx_fps_frames * 10000000ull + half) / (now - nx_fps_since));
    /* Shown only while it differs: "30/60 FPS". */
    nx_fps_shown = nx_fps_presents != nx_fps_frames ?
                   (unsigned int)((nx_fps_presents * 10000000ull + half) / (now - nx_fps_since)) : 0;
    nx_fps_frames = nx_fps_presents = 0;
    nx_fps_since = now;
}

/* The label in the top-left corner, as tall on the screen whatever the
 * surface's size (it is 720 lines tall at most); the window's framebuffer is
 * bound, without scissor or sRGB. */
static void nx_fps_gl_draw( struct nx_osk_gl *osk, EGLint height )
{
    static uint32_t pixels[WINE_NX_FPS_W * WINE_NX_FPS_H];
    int h = WINE_NX_FPS_H * (int)height / 720, margin = 8 * (int)height / 720;

    if (!osk->fps_texture || !funcs->p_glIsTexture( osk->fps_texture ))
    {
        funcs->p_glGenTextures( 1, &osk->fps_texture );
        funcs->p_glBindTexture( GL_TEXTURE_2D, osk->fps_texture );
        funcs->p_glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR );
        funcs->p_glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR );
        funcs->p_glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE );
        funcs->p_glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE );
        funcs->p_glTexImage2D( GL_TEXTURE_2D, 0, GL_RGBA8, WINE_NX_FPS_W, WINE_NX_FPS_H, 0, GL_RGBA,
                               GL_UNSIGNED_BYTE, NULL );
        osk->fps_shown = 0;
    }
    if (osk->fps_shown != nx_fps_value + 1 || osk->fps_shown_made != nx_fps_shown)
    {
        wine_nx_fps_draw( nx_fps_value, nx_fps_shown, pixels );
        funcs->p_glBindTexture( GL_TEXTURE_2D, osk->fps_texture );
        funcs->p_glTexSubImage2D( GL_TEXTURE_2D, 0, 0, 0, WINE_NX_FPS_W, WINE_NX_FPS_H, GL_RGBA,
                                  GL_UNSIGNED_BYTE, pixels );
        osk->fps_shown = nx_fps_value + 1;
        osk->fps_shown_made = nx_fps_shown;
    }
    if (h < 1) h = 1;
    if (nx_quad_gl_draw( osk, osk->fps_texture, NULL, margin, margin, WINE_NX_FPS_W * h / WINE_NX_FPS_H, h, height ) &&
        !nx_fps_logged)
    {
        nx_fps_logged = TRUE;
        nx_log( "[NXGL] frame rate drawn over the game's OpenGL frames (its DXVK HUD setting)" );
    }
}

/* Where the overlays go: the program's context and its surface's size, as
 * the program's thread has them at its swap. */
struct nx_osk_target
{
    EGLContext context;
    EGLint width, height;
    struct gl_postfx_picture picture;  /* FSR's upscaling: the program's; empty for all of the surface */
    BOOL render_scaled;  /* the picture is drawn smaller under a render resolution: EASU enlarges it anyway */
    BOOL gamma;  /* the program's gamma ramp goes over the picture */
    int framegen;  /* NX_FRAME_KEPT: kept for frame generation; NX_FRAME_MADE: a frame made goes first */
    struct gl_depth_own own;  /* where the program's world and its depth are, if not in the window */
    BOOL no_depth;  /* they are nowhere that is known */
    pthread_t thread;  /* the program's */
    unsigned long long now;  /* when it showed the frame, in 100 ns */
};

/* win32u's opengl.c: the render resolution forced on the program (gl_render_scale.h). */
extern SIZE wine_nx_gl_render_size( SIZE size );
extern void wine_nx_gl_set_render_size( struct opengl_drawable *drawable, SIZE render, const char *enlarged );
/* EASU could not enlarge a picture: none is left for it any more. The screen's
 * scaler or win32u's own draw enlarges a smaller display mode's, and with
 * display mode emulation off a program under a render resolution draws at its
 * own size again. */
static BOOL nx_easu_failed;

static void nx_osk_draw_gl( const struct nx_osk_target *target );

/* An OpenGL program's post-processing (gl_postfx.h), from its settings
 * (runtime.c): FXAA or CMAA2, and with Upscaling on FSR 1.0 FSR's upscaling (EASU) of
 * a picture smaller than the screen and its sharpening (RCAS), over its frame
 * at the swap, under the overlays. */
static int nx_postfx_aa, nx_postfx_upscale;
static float nx_postfx_rcas;
static float nx_postfx_threshold;
static int nx_postfx_color_edges, nx_postfx_sharpening, nx_postfx_fxaa_preset;
static struct gl_postfx_funcs nx_postfx_funcs;
static int nx_postfx_loaded;  /* 1 loaded, -1 the driver lacks an entry point */
/* The picture FSR's upscaling is to enlarge at the next swap. With display
 * mode emulation on the program draws into a framebuffer of win32u's, and
 * EASU takes it from there to its place on the screen (wine_nx_gl_easu_takes).
 * With it off a program in a display mode below the screen's draws into the
 * bottom-left corner of a surface kept at the screen's size, and EASU enlarges
 * that over the whole of it (nx_screen_fit). Empty for none: the surface is
 * the picture. The swapping thread's. */
static struct gl_postfx_picture nx_easu_picture;

void wine_nx_gl_postfx_configure( int anti_aliasing, int upscaling, float sharpness, float edge_threshold,
                                  int color_edges, int sharpening, int fxaa_preset )
{
    nx_postfx_aa = anti_aliasing > 0 && anti_aliasing < GL_POSTFX_AA_COUNT ? anti_aliasing : GL_POSTFX_AA_OFF;
    nx_postfx_upscale = upscaling == 1;
    nx_postfx_rcas = upscaling == 1 ? gl_postfx_rcas_strength( sharpness ) : 0;
    nx_postfx_threshold = edge_threshold > 0 ? edge_threshold : 0.07f;
    nx_postfx_color_edges = color_edges != 0;
    nx_postfx_sharpening = sharpening != 0;
    nx_postfx_fxaa_preset = fxaa_preset > 0 ? fxaa_preset : 12;
}

/* The sharpening alone, while the program runs (Carafe's menu). */
void wine_nx_gl_sharpness_configure( float sharpness )
{
    if (nx_postfx_upscale) nx_postfx_rcas = gl_postfx_rcas_strength( sharpness );
}

/* Clarity and trails over the program's picture (gl_look.h), and that what is
 * far away in it is sharpened less, from its settings (runtime.c). */
extern int wine_nx_clarity __attribute__((weak)), wine_nx_trails __attribute__((weak));     /* look_mode */
extern int wine_nx_sharpness_by_depth __attribute__((weak));
extern int wine_nx_framegen_depth_adjusts[] __attribute__((weak));  /* framegen_depth.c: what was said of the depth by hand */

static BOOL nx_look_wanted( void )
{
    return __atomic_load_n( &wine_nx_clarity, __ATOMIC_RELAXED ) || __atomic_load_n( &wine_nx_trails, __ATOMIC_RELAXED );
}

static BOOL nx_far_wanted( void )
{
    return nx_postfx_rcas > 0 && __atomic_load_n( &wine_nx_sharpness_by_depth, __ATOMIC_RELAXED );
}

static BOOL nx_postfx_wanted( void )
{
    return nx_postfx_aa != GL_POSTFX_AA_OFF || nx_postfx_rcas > 0 || (nx_postfx_upscale && nx_easu_picture.width);
}

/* Display mode emulation shows the picture in a framebuffer's bottom-left
 * corner over size of the screen's surface from origin, both from its bottom
 * left (opengl.c): whether FSR is to do it instead, when the surface is
 * swapped next. framebuffer 0: the picture will be in the surface's own
 * corner then, which has to hold it. */
BOOL wine_nx_gl_easu_takes( struct opengl_drawable *base, SIZE surface, GLuint framebuffer, SIZE picture, POINT origin,
                            SIZE size )
{
    if (!nx_postfx_upscale || !impl_from_opengl_drawable( base )->screen) return FALSE;
    memset( &nx_easu_picture, 0, sizeof(nx_easu_picture) );
    if (__atomic_load_n( &nx_easu_failed, __ATOMIC_RELAXED )) return FALSE;
    if (!framebuffer && (picture.cx > surface.cx || picture.cy > surface.cy)) return FALSE;
    if ((picture.cx == size.cx && picture.cy == size.cy) ||
        !picture_is_for_easu( picture.cx, picture.cy, size.cx, size.cy ))
        return FALSE;
    nx_easu_picture.framebuffer = framebuffer;
    nx_easu_picture.width = picture.cx;
    nx_easu_picture.height = picture.cy;
    nx_easu_picture.x = origin.x;
    nx_easu_picture.y = origin.y;
    nx_easu_picture.place_width = size.cx;
    nx_easu_picture.place_height = size.cy;
    return TRUE;
}

/* This frame has the program's gamma ramp over it: said by opengl.c's
 * blit_framebuffer_surface with display mode emulation, by the swap itself
 * without. The swapping thread's. */
static BOOL nx_gamma_wanted;

void wine_nx_gl_gamma_over(void)
{
    nx_gamma_wanted = TRUE;
}

static void *nx_postfx_get( const char *name )
{
    return (void *)funcs->p_eglGetProcAddress( name );
}

/* This frame shows what the surface holds; the next has no picture for EASU. */
static void nx_easu_fails( BOOL render_scaled, const char *why )
{
    if (__atomic_exchange_n( &nx_easu_failed, TRUE, __ATOMIC_RELAXED )) return;
    nx_log( "[NXGL] %s off: FSR's EASU, which enlarges the smaller picture, %s",
            render_scaled ? "render resolution" : "FSR upscaling", why );
}

/* With nx_osk_gl_lock held, the program's context current. EASU enlarges a
 * picture drawn smaller under a render resolution whatever the upscaling
 * setting says. */
static void nx_postfx_draw( struct nx_osk_gl *osk, const struct nx_osk_target *target )
{
    static SIZE logged, logged_over;
    static int logged_aa;
    const struct gl_postfx_picture *picture = &target->picture;
    EGLint width = target->width, height = target->height;
    BOOL easu = (nx_postfx_upscale || target->render_scaled) && picture->width > 0 && picture->height > 0;
    SIZE from = { width, height }, over = from;
    char error[256], where[64] = "";

    if (!nx_postfx_loaded)
    {
        nx_postfx_loaded = gl_postfx_load( &nx_postfx_funcs, nx_postfx_get ) ? 1 : -1;
        if (nx_postfx_loaded < 0) nx_log( "[NXGL] post-processing off: the OpenGL driver lacks what it needs" );
    }
    if (nx_postfx_loaded < 0)
    {
        if (easu) nx_easu_fails( target->render_scaled, "is not to be had" );
        return;
    }
    if (easu)
    {
        from.cx = picture->width;
        from.cy = picture->height;
        if (picture->place_width) over.cx = picture->place_width;
        if (picture->place_height) over.cy = picture->place_height;
    }
    osk->postfx.aa_edge_threshold = nx_postfx_threshold;
    osk->postfx.aa_color_edges = nx_postfx_color_edges;
    osk->postfx.aa_sharpening = nx_postfx_sharpening;
    osk->postfx.fxaa_preset = nx_postfx_fxaa_preset;
    osk->postfx.far_depth = 0;
    if (nx_far_wanted() && !target->no_depth && gl_depth_take( &nx_postfx_funcs, &osk->world, width, height, easu ? picture : NULL,
                                                               &target->own, error, sizeof(error) ))
    {
        const int *said = wine_nx_framegen_depth_adjusts;
        struct gl_ao_lens lens;

        gl_ao_lens_guess( said[WINE_NX_DEPTH_REVERSED] == 2, said[WINE_NX_DEPTH_VALUES],
                          look_far( said[WINE_NX_DEPTH_VALUES], said[WINE_NX_DEPTH_FAR] ), width, height, &lens );
        osk->postfx.far_depth = osk->world.texture;
        osk->postfx.far_depths[0] = lens.scale;
        osk->postfx.far_depths[1] = lens.base;
        osk->postfx.far_depths[2] = lens.values;
        osk->postfx.far_depths[3] = lens.far_plane;
        if (!osk->far_said) nx_log( "[NXGL] sharpening goes by the depth of the game's %s, format %x",
                                    target->own.framebuffer ? "own framebuffer" : "window", gl_depth_formats[osk->world.format].internal );
        osk->far_said = TRUE;
    }
    if (gl_postfx_apply_scaled( &nx_postfx_funcs, &osk->postfx, width, height, picture, nx_postfx_aa, easu,
                                nx_postfx_rcas, error, sizeof(error) ))
    {
        /* Once for the context: why CMAA2 gave way to FXAA. */
        if (error[0]) nx_log( "[NXGL] %s", error );
        /* Once, and again for each picture of another size or anti-aliasing. */
        if (logged.cx != from.cx || logged.cy != from.cy || logged_over.cx != over.cx || logged_over.cy != over.cy ||
            logged_aa != osk->postfx.aa)
        {
            logged = from;
            logged_over = over;
            logged_aa = osk->postfx.aa;
            if (over.cx != width || over.cy != height)
                snprintf( where, sizeof(where), " of the screen's %dx%d, from %d,%d", (int)width, (int)height, picture->x,
                          picture->y );
            nx_log( "[NXGL] post-processing over the frame at its swap: %s%s%s%s%s, %dx%d to %dx%d%s",
                    gl_postfx_aa_name( osk->postfx.aa ),
                    osk->postfx.aa != GL_POSTFX_AA_OFF && (easu || nx_postfx_rcas > 0) ? " then " : "",
                    easu ? "FSR upscaling (EASU)" : "", easu && nx_postfx_rcas > 0 ? " then " : "",
                    nx_postfx_rcas > 0 ? "FSR sharpening (RCAS)" : "", (int)from.cx, (int)from.cy, (int)over.cx,
                    (int)over.cy, where );
        }
    }
    else
    {
        if (error[0]) nx_log( "[NXGL] post-processing off for this context: %s", error );
        /* Nothing enlarged the smaller picture: from the next frame on there is none. */
        if (easu) nx_easu_fails( target->render_scaled, "could not" );
    }
}

/* How bright three rows of the picture about to be shown are, for the log. The
 * program's own framebuffer is still the one bound to be read. */
static void nx_gamma_measure( EGLint width, EGLint height, unsigned int *brightest, unsigned int *mean )
{
    unsigned int sum = 0, count = 0, i, row;
    unsigned char *pixels;
    GLint read_fb = 0;

    *brightest = *mean = 0;
    if (!(pixels = malloc( width * 4 ))) return;
    memset( pixels, 0, width * 4 );
    funcs->p_glGetIntegerv( GL_READ_FRAMEBUFFER_BINDING, &read_fb );
    p_glBindFramebuffer( GL_READ_FRAMEBUFFER, 0 );
    funcs->p_glReadBuffer( GL_BACK );
    for (row = 1; row <= 3; row++)
    {
        funcs->p_glReadPixels( 0, height * row / 4, width, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixels );
        for (i = 0; i < width * 4; i++)
        {
            if (i % 4 == 3) continue;
            if (pixels[i] > *brightest) *brightest = pixels[i];
            sum += pixels[i];
            count++;
        }
    }
    p_glBindFramebuffer( GL_READ_FRAMEBUFFER, read_fb );
    *mean = count ? sum / count : 0;
    free( pixels );
}

/* With nx_osk_gl_lock held, win32u's own context current: the program's gamma
 * ramp over its picture. */
static void nx_gamma_draw( struct nx_osk_gl *osk, const struct nx_osk_target *target )
{
    static unsigned int frames;
    unsigned int before = 0, before_mean = 0, after = 0, after_mean = 0;
    BOOL measured, drawn;
    float ramp[256 * 4];
    char error[256];
    LONG serial = 0;

    if (!nx_postfx_loaded) nx_postfx_loaded = gl_postfx_load( &nx_postfx_funcs, nx_postfx_get ) ? 1 : -1;
    if (nx_postfx_loaded < 0) return;
    get_float_gamma_ramp( ramp, &serial );
    /* Twice in a run, a few seconds and half a minute in: a black picture's
     * log says whether the program drew it so. */
    measured = ++frames == 300 || frames == 1800;
    if (measured) nx_gamma_measure( target->width, target->height, &before, &before_mean );
    drawn = gl_postfx_gamma( &nx_postfx_funcs, &osk->postfx, target->width, target->height, ramp, error, sizeof(error) );
    if (error[0]) nx_log( "[GAMMA] the ramp is left out: %s", error );
    if (!measured) return;
    nx_gamma_measure( target->width, target->height, &after, &after_mean );
    nx_log( "[GAMMA] frame %u: brightest %u, mean %u of 255 before the ramp; brightest %u, mean %u after it%s", frames,
            before, before_mean, after, after_mean, drawn ? "" : ", which was not drawn" );
}

/* Frame generation, from the program's setting (runtime.c), which Carafe's
 * menu changes while it runs. It is the one Vulkan and Direct3D programs have
 * (horizon-wine/source/framegen.c): the program's frames go through it instead
 * of to the screen (winnx_gl_present.h), and its thread shows them, those made
 * between them and the overlays. What is left to do here is the program's
 * pace (NX_FRAME_PACED).
 *
 * The rest is for when they cannot, OpenGL's own (gl_framegen.h): between each
 * two frames of the screen, a frame of the moment halfway, made from the
 * motion between them, presented a refresh ahead of the later one. A game kept
 * at half the screen's rate, 30 frames a second on its 60 Hz, is shown at 60.
 * Drawn in the swap's hook after the post-processing, the overlays over both
 * frames (nx_osk_draw_gl), and presented from the hook (mesa-switch's
 * horizon_egl_present_from_hook). The swap interval is then 1 whatever VSync
 * says, each frame of the program's being shown for two refreshes
 * (nx_fps_lock_frame), and low latency takes the two as one, its turns two
 * refreshes apart: the hook says which frame queued is the made one
 * (wine_nx_low_latency_made).
 *
 * Two modes (enum below): locked makes a frame for every one of the
 * program's, which holds it at half the screen's rate; adaptive makes them
 * only while the program cannot keep up with the screen (its own time for a
 * frame, outside the swap, above 1.25 refreshes, until it is below 1.1), and
 * otherwise shows the program's frames as they come, up to the screen's rate,
 * low latency at work. The frames are kept either way, so the first one made
 * has the one before. */
enum { NX_FRAMEGEN_OFF, NX_FRAMEGEN_LOCKED, NX_FRAMEGEN_ADAPTIVE };
int wine_nx_gl_framegen;
extern int horizon_egl_present_from_hook( void ) __attribute__((weak));
extern void wine_nx_low_latency_made( int made ) __attribute__((weak));
extern void horizon_egl_next_swap_hook( void (*hook)(void *), void *data ) __attribute__((weak));

void wine_nx_gl_framegen_configure( int mode )
{
    __atomic_store_n( &wine_nx_gl_framegen, mode == NX_FRAMEGEN_LOCKED || mode == NX_FRAMEGEN_ADAPTIVE ?
                      mode : NX_FRAMEGEN_OFF, __ATOMIC_RELAXED );
}

/* What the screen's next frame gets (nx_osk_draw), for nx_fps_lock_frame to
 * pace: NX_FRAME_KEPT, frame generation on and the frame only kept;
 * NX_FRAME_MADE, a frame made ahead of it; or NX_FRAME_PACED, Vulkan's frame
 * generation shows it. The swapping thread's, as are the program's own time
 * for a frame and the adaptive mode's state. */
enum { NX_FRAME_PLAIN, NX_FRAME_KEPT, NX_FRAME_MADE, NX_FRAME_PACED };
static int nx_framegen_frame;
static unsigned long long nx_frame_work;  /* the program's time for a frame outside the swap, smoothed; 100 ns */
/* The same in microseconds, for the automatic refresh rate (the runtime's
 * saltynx.c, refresh_auto.h): a game held to the panel's rate says by it how
 * much faster it could go. */
unsigned int wine_nx_gl_frame_work_us;
static BOOL nx_framegen_adapting;           /* the adaptive mode makes frames now */

/* The screen's refresh, from the panel's rate FPSLocker's bridge reads; 60 Hz
 * without it. 100 ns. */
static unsigned long long nx_refresh_period( void )
{
    int panel = &wine_nx_fps_lock_panel ? __atomic_load_n( &wine_nx_fps_lock_panel, __ATOMIC_RELAXED ) : 0;

    return 10000000ull / (panel >= 30 && panel <= 240 ? panel : 60);
}

/* What frame generation does for the screen's next frame: Vulkan's, if it is
 * to have the frames; or OpenGL's own by the setting, and an EGL that presents
 * from its swap hook (said once when it cannot). */
static int nx_framegen_wanted( void )
{
    static BOOL told;
    static int was;
    const int state = wine_nx_gl_present_state ? wine_nx_gl_present_state() : 0;
    int mode = state ? NX_FRAMEGEN_OFF : __atomic_load_n( &wine_nx_gl_framegen, __ATOMIC_RELAXED );

    if (mode != was)
    {
        was = mode;
        nx_framegen_adapting = FALSE;
        nx_log( "[NXGL] OpenGL's own frame generation %s", mode == NX_FRAMEGEN_LOCKED ? "locked: a frame made for each of the "
                "program's, a swap interval of 1, two refreshes for each, low latency's turns two refreshes apart" :
                mode == NX_FRAMEGEN_ADAPTIVE ? "adaptive: frames made while the program is slower than the screen "
                "(each then shown for two refreshes, low latency's turns two apart), its own frames as they come otherwise" :
                "off" );
    }
    if (mode == NX_FRAMEGEN_OFF) return state == 2 ? NX_FRAME_PACED : NX_FRAME_PLAIN;
    if (!horizon_egl_next_swap_hook || !horizon_egl_present_from_hook)
    {
        if (!told)
        {
            told = TRUE;
            nx_log( "[NXGL] frame generation off: this runtime's Mesa cannot present from its swap hook" );
        }
        return NX_FRAME_PLAIN;
    }
    if (mode == NX_FRAMEGEN_LOCKED) return NX_FRAME_MADE;
    /* Adaptive: by the program's own time, which the swap's wait leaves out,
     * so frames made at two refreshes each do not keep themselves going. */
    if (nx_frame_work)
    {
        unsigned long long refresh = nx_refresh_period();
        BOOL slow = nx_framegen_adapting ? nx_frame_work * 10 > refresh * 11 : nx_frame_work * 4 > refresh * 5;

        if (slow != nx_framegen_adapting)
        {
            nx_framegen_adapting = slow;
            nx_log( "[NXGL] adaptive frame generation %s: the program takes %.1f ms a frame of its own",
                    slow ? "makes frames" : "shows the program's frames as they come", nx_frame_work / 10000.0 );
        }
    }
    return nx_framegen_adapting ? NX_FRAME_MADE : NX_FRAME_KEPT;
}

/* With nx_osk_gl_lock held in the swap's hook, the program's context current,
 * after the post-processing: the frame in the back buffer kept, and with one
 * before it and make, the frame halfway drawn in its place, for the caller to draw the
 * overlays over and present. TRUE when the back buffer holds a made frame. */
static BOOL nx_framegen_draw( struct nx_osk_gl *osk, EGLint width, EGLint height, BOOL make )
{
    static BOOL logged, failed_logged;
    char error[256];

    if (nx_postfx_loaded < 0) return FALSE;
    if (!nx_postfx_loaded)
    {
        nx_postfx_loaded = gl_postfx_load( &nx_postfx_funcs, nx_postfx_get ) ? 1 : -1;
        if (nx_postfx_loaded < 0)
        {
            nx_log( "[NXGL] frame generation off: the OpenGL driver lacks what it needs" );
            return FALSE;
        }
    }
    if (gl_framegen_generate( &nx_postfx_funcs, &osk->framegen, width, height, make, error, sizeof(error) ))
    {
        if (!logged)
        {
            logged = TRUE;
            nx_log( "[NXGL] frame generation: a frame made between each two of the program's, %dx%d, shown a "
                    "refresh ahead of the later one", (int)width, (int)height );
        }
        return TRUE;
    }
    if (error[0] && !failed_logged)
    {
        failed_logged = TRUE;
        nx_log( "[NXGL] frame generation off for this context: %s", error );
    }
    return FALSE;
}

static void nx_osk_draw_hook( void *data )
{
    nx_osk_draw_gl( data );
}

/* mesa-switch's EGL call (egl_switch.c, the commit build-mesa-switch.sh
 * pins): what to
 * draw into the back buffer at the thread's next swap, called where the swap
 * is made. With Mesa's glthread that is the GL thread, after the frame's
 * commands: the program's state the overlays read and put back (a dozen glGet
 * and glIsEnabled) is read there at once, where from the program's thread the
 * first query waited for the GL thread to run the whole frame, some 20% of
 * Doom 3's main thread with the frame rate shown. A Mesa without it, such as
 * the switch-dev image's mesa-switch, has the overlays drawn here. */
extern void horizon_egl_next_swap_hook( void (*hook)(void *), void *data ) __attribute__((weak));

/* Whether a swap interval above 1 is kept: nvc0's EGL hands it to the
 * NWindow, but Zink presents through the Switch's Vulkan WSI, whose FIFO is
 * an interval of 1 whatever EGL was given (mesa-switch's zink_kopper.c and
 * wsi_common_switch.c), so a game set to Zink with FPSLocker at 30 on the
 * 60 Hz panel ran at whatever it could. There the target is kept by waiting
 * instead. -1 until looked at: the runtime sets MESA_SWITCH_GL_DRIVER before
 * the first frame. */
static int nx_swap_interval_multiples = -1;

static BOOL nx_swap_interval_kept( void )
{
    if (nx_swap_interval_multiples < 0)
    {
        const char *driver = getenv( "MESA_SWITCH_GL_DRIVER" );

        nx_swap_interval_multiples = !driver || strcmp( driver, "zink" );
    }
    return nx_swap_interval_multiples;
}

/* Vulkan's frame generation shows the program's frames and is to know how near
 * things are in them (framegen_depth.h). Under Zink it sees the program's depth
 * buffers itself, and is only told where in the window's the picture was drawn;
 * nvc0's go into the frame. After all else that is drawn in it. */
extern int wine_nx_framegen_depth __attribute__((weak));
extern void wine_nx_framegen_depth_part( const float from[2], const float size[2] ) __attribute__((weak));
extern void wine_nx_framegen_depth_written( void ) __attribute__((weak));

static BOOL nx_depth_wanted( void )
{
    return &wine_nx_framegen_depth && __atomic_load_n( &wine_nx_framegen_depth, __ATOMIC_RELAXED );
}

/* Of the program's thread, which knows how the next frame is shown. */
static void nx_depth_part( const struct nx_osk_target *target )
{
    const struct gl_postfx_picture *picture = &target->picture;
    float from[2] = { 0.0f, 0.0f }, size[2] = { 1.0f, 1.0f };

    if (picture->width > 0 && picture->height > 0 && !picture->framebuffer)
    {
        const BOOL placed = picture->place_width > 0 && picture->place_height > 0;
        const float width = target->width, height = target->height;

        /* The surface's first row is its top, places are counted from its bottom. */
        size[0] = picture->width / (placed ? picture->place_width : width);
        size[1] = picture->height / (placed ? picture->place_height : height);
        from[0] = -(placed ? picture->x : 0) * size[0] / width;
        from[1] = 1.0f - (height - (placed ? picture->y : 0)) * size[1] / height;
    }
    wine_nx_framegen_depth_part( from, size );
}

/* Ambient occlusion (gl_ao.h), bump mapping (gl_bump.h), distance fog
 * (gl_fog.h) and then bloom (gl_bloom.h) over the program's world, before its status bar and menus are drawn over that: opengl32 says
 * when that is (unix_wgl.c), on the program's thread, with the context current. */
extern int wine_nx_bloom __attribute__((weak));                     /* runtime.c: gl_bloom_mode */
extern int wine_nx_distance_fog __attribute__((weak));              /* runtime.c: gl_fog_mode */
extern int wine_nx_bump_mapping __attribute__((weak));              /* runtime.c: look_mode */
extern int wine_nx_ambient_occlusion __attribute__((weak));         /* runtime.c: gl_ao_mode, */
extern int wine_nx_ambient_occlusion_view __attribute__((weak));    /* and gl_ao_show */
extern int wine_nx_framegen_depth_view_left( void ) __attribute__((weak));  /* and that it is to be shown here */

struct nx_ao
{
    struct gl_ao ao;    /* the names they have in the context, gone with that */
    struct gl_fog fog;
    struct gl_bloom bloom;
    struct gl_bump bump;
    BOOL late;          /* the last frame was at its end when it got them */
    int mode;       /* of ambient occlusion's, that said and said_cost are for */
    BOOL said[3], said_cost, bloom_said[3], bloom_said_cost, fog_said[3], fog_said_cost, bump_said[3], bump_said_cost;  /* for each place in a frame, */
    unsigned int lenses;    /* told of so far, */
    float slope, range[2];  /* the last of them, */
    int more;               /* and how many views with a perspective followed it */
};

/* which is one of these. */
static const char *nx_ao_place( const struct gl_scene *scene, BOOL last, int *which )
{
    static const char *const names[3] = { "before its 2D", "at the end of the frame",
                                          "at the end of the frame, its matrices unknown" };

    *which = !scene ? 2 : last ? 1 : 0;
    return names[*which];
}

static struct gl_ao_funcs nx_ao_funcs;
static struct gl_postfx_funcs nx_ao_postfx_funcs;  /* the swap's may be loading on Mesa's thread */

static BOOL nx_ao_ready( void )
{
    static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
    static int loaded;

    if (!__atomic_load_n( &loaded, __ATOMIC_ACQUIRE ))
    {
        pthread_mutex_lock( &lock );
        if (!loaded)
        {
            const int all = gl_ao_load( &nx_ao_funcs, nx_postfx_get ) && gl_postfx_load( &nx_ao_postfx_funcs, nx_postfx_get );

            if (!all) nx_log( "[NXGL] ambient occlusion, bump mapping, distance fog, bloom, clarity and trails off: the OpenGL driver lacks what they need" );
            __atomic_store_n( &loaded, all ? 1 : -1, __ATOMIC_RELEASE );
        }
        pthread_mutex_unlock( &lock );
    }
    return loaded > 0;
}

/* What the program saw its world through: FALSE for nothing that is one. */
static BOOL nx_ao_lens( const struct gl_scene *scene, float wide, struct gl_ao_lens *lens )
{
    if (!gl_ao_lens_of( scene->seen, scene->range[0], scene->range[1], lens )) return FALSE;
    if (wide > 0.0f)
    {
        lens->slope[0] *= wide;
        lens->middle[0] /= wide;
    }
    return TRUE;
}

/* TRUE when it is there, and with it the frame's depth in state->ao. */
static BOOL nx_ao_shade( struct nx_ao *state, int mode, int show, const struct gl_scene *scene, const GLint view[4], float wide,
                         BOOL last )
{
    const float range[2] = { scene ? scene->range[0] : 0.0f, scene ? scene->range[1] : 1.0f };
    struct gl_ao_lens lens;
    char error[256];
    const char *place;
    int which;

    if (scene)
    {
        if (!nx_ao_lens( scene, wide, &lens )) return FALSE;
    }
    else
    {
        const int *said = wine_nx_framegen_depth_adjusts;

        gl_ao_lens_guess( said[WINE_NX_DEPTH_REVERSED] == 2, said[WINE_NX_DEPTH_VALUES], said[WINE_NX_DEPTH_FAR], view[2], view[3],
                          &lens );
    }
    if (gl_ao_draw( &nx_ao_postfx_funcs, &nx_ao_funcs, &state->ao, mode, show, scene != NULL, view[0], view[1], view[2], view[3],
                    &lens, error, sizeof(error) ))
    {
        if (state->mode != mode)    /* switched in the menu: said and its cost asked again */
        {
            memset( state->said, 0, sizeof(state->said) );
            state->said_cost = FALSE;
            state->mode = mode;
        }
        place = nx_ao_place( scene, last, &which );
        /* Another lens, as of a menu's scene and then the game's, a few times. */
        if (!state->said[which] || (state->lenses < 12 && (fabsf( lens.slope[1] - state->slope ) > 0.05f * state->slope ||
                                                           range[0] != state->range[0] || range[1] != state->range[1] ||
                                                           (scene && scene->before != state->more))))
        {
            nx_log( "[NXGL] ambient occlusion (%s) over the game's world, %dx%d at %d,%d, %s: %.0f by %.0f degrees, depths %.4f to "
                    "%.4f of format %x, %d views after it", gl_ao_mode_name( mode ), view[2], view[3], view[0], view[1], place,
                    2.0 * atan( lens.slope[0] ) * 57.29578, 2.0 * atan( lens.slope[1] ) * 57.29578, range[0], range[1],
                    gl_depth_formats[state->ao.format].internal, scene ? scene->before : 0 );
            state->lenses++;
            state->more = scene ? scene->before : 0;
            state->slope = lens.slope[1];
            memcpy( state->range, range, sizeof(state->range) );
        }
        state->said[which] = TRUE;
        if (!state->said_cost && state->ao.cost.told == GL_AO_TOLD)
        {
            nx_log( "[NXGL] ambient occlusion (%s) takes the GPU %.2f ms a frame", gl_ao_mode_name( mode ),
                    state->ao.cost.cost / GL_AO_TOLD );
            state->said_cost = TRUE;
        }
        return TRUE;
    }
    if (error[0]) nx_log( "[NXGL] ambient occlusion off: %s", error );
    return FALSE;
}

/* TRUE when the frame's depth is in state->ao after it. */
static BOOL nx_bump_raise( struct nx_ao *state, BOOL taken, int mode, const struct gl_scene *scene, const GLint view[4], float wide,
                           BOOL last )
{
    struct gl_ao_lens lens;
    const BOOL known = scene && nx_ao_lens( scene, wide, &lens );
    const char *place;
    char error[256];
    int which;

    if (gl_bump_draw( &nx_ao_postfx_funcs, &nx_ao_funcs, &state->bump, &state->ao, &taken, mode, scene != NULL, view[0], view[1],
                      view[2], view[3], known ? &lens : NULL, error, sizeof(error) ))
    {
        place = nx_ao_place( scene, last, &which );
        if (!state->bump_said[which])
            nx_log( "[NXGL] bump mapping (%s) over the game's world, %dx%d at %d,%d, %s, %s", look_mode_name( mode ), view[2], view[3],
                    view[0], view[1], place, known && taken ? "by its depth" : "without its depth" );
        state->bump_said[which] = TRUE;
        if (!state->bump_said_cost && state->bump.cost.told == GL_AO_TOLD)
        {
            nx_log( "[NXGL] bump mapping takes the GPU %.2f ms a frame", state->bump.cost.cost / GL_AO_TOLD );
            state->bump_said_cost = TRUE;
        }
    }
    else if (error[0]) nx_log( "[NXGL] bump mapping off: %s", error );
    return taken;
}

static void nx_fog_lay( struct nx_ao *state, BOOL taken, int mode, const struct gl_scene *scene, const GLint view[4], float wide,
                        BOOL last )
{
    struct gl_ao_lens lens;
    const char *place;
    char error[256];
    int which;

    if (!nx_ao_lens( scene, wide, &lens )) return;
    if (gl_fog_draw( &nx_ao_postfx_funcs, &nx_ao_funcs, &state->fog, &state->ao, taken, mode, TRUE, view[0], view[1], view[2],
                     view[3], &lens, error, sizeof(error) ))
    {
        place = nx_ao_place( scene, last, &which );
        if (!state->fog_said[which])
            nx_log( "[NXGL] distance fog (%s) over the game's world, %dx%d at %d,%d, %s: its far plane is %.0f near planes away",
                    gl_fog_mode_name( mode ), view[2], view[3], view[0], view[1], place,
                    1.0f / max( lens.base + lens.scale * scene->range[1], 1e-6f ) );
        state->fog_said[which] = TRUE;
        if (!state->fog_said_cost && state->fog.cost.told == GL_AO_TOLD)
        {
            nx_log( "[NXGL] distance fog takes the GPU %.2f ms a frame", state->fog.cost.cost / GL_AO_TOLD );
            state->fog_said_cost = TRUE;
        }
    }
    else if (error[0]) nx_log( "[NXGL] distance fog off: %s", error );
}

static void nx_bloom_shine( struct nx_ao *state, int mode, const struct gl_scene *scene, const GLint view[4], BOOL last )
{
    const char *place;
    char error[256];
    int which;

    if (gl_bloom_draw( &nx_ao_postfx_funcs, &nx_ao_funcs, &state->bloom, mode, scene != NULL, view[0], view[1], view[2], view[3],
                       error, sizeof(error) ))
    {
        place = nx_ao_place( scene, last, &which );
        if (!state->bloom_said[which])
            nx_log( "[NXGL] bloom (%s) over the game's picture, %dx%d at %d,%d, %s", gl_bloom_mode_name( mode ), view[2], view[3],
                    view[0], view[1], place );
        state->bloom_said[which] = TRUE;
        if (!state->bloom_said_cost && state->bloom.cost.told == GL_AO_TOLD)
        {
            nx_log( "[NXGL] bloom takes the GPU %.2f ms a frame", state->bloom.cost.cost / GL_AO_TOLD );
            state->bloom_said_cost = TRUE;
        }
    }
    else if (error[0]) nx_log( "[NXGL] bloom off: %s", error );
}

/* scene says what the program saw its world through, NULL that nobody knows;
 * view is where in the framebuffer that is, wide how much wider than the
 * program knows it was drawn (gl_widescreen.h). last: the frame is shown next.
 * Mesa's GL thread is not waited for where the program's matrices are known,
 * unless frames begin to end in the world: such a one may have been shown
 * between glBegin and glEnd, where nothing can be drawn. */
void wine_nx_gl_ao_draw( struct opengl_context *context, const struct gl_scene *scene, const GLint view[4], float wide, BOOL last )
{
    const int mode = __atomic_load_n( &wine_nx_ambient_occlusion, __ATOMIC_RELAXED );
    const int asked = __atomic_load_n( &wine_nx_ambient_occlusion_view, __ATOMIC_RELAXED );
    const int show = !asked && wine_nx_framegen_depth_view_left() ? GL_AO_DISTANCE : asked;
    /* Without a scene the window's depth buffer may not have been drawn with. */
    const BOOL shaded = mode > GL_AO_OFF && (scene || context->scene.cleared);
    const int bloom = shaded && show != GL_AO_PICTURE ? GL_BLOOM_OFF : __atomic_load_n( &wine_nx_bloom, __ATOMIC_RELAXED );
    /* Over a finished picture it would lie on texts too. */
    const int fog = !scene || (shaded && show != GL_AO_PICTURE) ? GL_FOG_OFF : __atomic_load_n( &wine_nx_distance_fog, __ATOMIC_RELAXED );
    const int bump = shaded && show != GL_AO_PICTURE ? LOOK_OFF : __atomic_load_n( &wine_nx_bump_mapping, __ATOMIC_RELAXED );
    struct nx_ao *state = context->shade;
    BOOL late, taken;

    if ((!shaded && bloom <= GL_BLOOM_OFF && fog <= GL_FOG_OFF && bump <= LOOK_OFF) || !nx_ao_ready()) return;
    if (!state && !(state = context->shade = calloc( 1, sizeof(*state) ))) return;
    late = state->late;
    state->late = last;
    if (last && (!late || !scene) && !gl_postfx_takes_calls( (void (*)( unsigned int, int * ))funcs->p_glGetIntegerv )) return;
    taken = shaded && nx_ao_shade( state, mode, show, scene, view, wide, last );
    if (bump > LOOK_OFF) taken = nx_bump_raise( state, taken, bump, scene, view, wide, last );
    if (fog > GL_FOG_OFF) nx_fog_lay( state, taken, fog, scene, view, wide, last );
    if (bloom > GL_BLOOM_OFF) nx_bloom_shine( state, bloom, scene, view, last );
}

/* Clarity and trails (gl_look.h) over the program's picture, where that is. */
static void nx_look_draw( struct nx_osk_gl *osk, const struct nx_osk_target *target )
{
    const int clarity = __atomic_load_n( &wine_nx_clarity, __ATOMIC_RELAXED ), trails = __atomic_load_n( &wine_nx_trails, __ATOMIC_RELAXED );
    const struct gl_postfx_picture *picture = &target->picture;
    const BOOL easu = (nx_postfx_upscale || target->render_scaled) && picture->width > 0 && picture->height > 0;
    const int width = easu ? picture->width : target->width, height = easu ? picture->height : target->height;
    const float keeps = look_trail_keeps( &osk->trail, target->now, trails );
    const int say = (clarity > LOOK_OFF ? 1 << clarity : 0) | (trails > LOOK_OFF ? 16 << trails : 0);
    char error[256];

    if (!nx_ao_ready()) return;
    if (!gl_look_draw( &nx_ao_postfx_funcs, &nx_ao_funcs, &osk->look, clarity, trails > LOOK_OFF, keeps, easu ? picture->framebuffer : 0,
                       width, height, error, sizeof(error) ))
    {
        if (error[0]) nx_log( "[NXGL] clarity and trails off: %s", error );
        return;
    }
    if ((osk->look_said & say) != say)
        nx_log( "[NXGL] clarity (%s) and trails (%s) over the game's picture, %dx%d", look_mode_name( clarity ), look_mode_name( trails ),
                width, height );
    osk->look_said |= say;
    if (!osk->look_said_cost && osk->look.cost.told == GL_AO_TOLD)
    {
        nx_log( "[NXGL] clarity and trails take the GPU %.2f ms a frame", osk->look.cost.cost / GL_AO_TOLD );
        osk->look_said_cost = TRUE;
    }
}

static void nx_osk_draw( struct opengl_drawable *base )
{
    /* One swap may still be drawing while the next is set up: two targets, in turn. */
    static struct nx_osk_target targets[2];
    static unsigned int next_target;
    struct nx_osk_target target = {0};
    BOOL overlay_visible = wine_nx_osk_visible() || wine_nx_osk_map_visible();
    int cursor_x = 0, cursor_y = 0, cursor_visible = 0;
    BOOL cursor_on = !overlay_visible && wine_nx_cursor_state && wine_nx_cursor_bitmap &&
                     wine_nx_cursor_state( &cursor_x, &cursor_y, &cursor_visible ) && cursor_visible;
    BOOL fps_on = &wine_nx_fps_counter && wine_nx_fps_counter;
    BOOL scan_on = __atomic_load_n( &wine_nx_scanlines, __ATOMIC_RELAXED ) || __atomic_load_n( &wine_nx_film_grain, __ATOMIC_RELAXED ) ||
                   __atomic_load_n( &wine_nx_vignette, __ATOMIC_RELAXED ) || __atomic_load_n( &wine_nx_round_corners, __ATOMIC_RELAXED );
    int framegen = nx_framegen_wanted();
    BOOL depth_on = framegen == NX_FRAME_PACED && nx_depth_wanted(), zink = !nx_swap_interval_kept();
    BOOL bar_on = !overlay_visible && wine_nx_hotbar_visible();

    nx_framegen_frame = NX_FRAME_PLAIN;
    if (framegen == NX_FRAME_PACED)
    {
        nx_framegen_frame = framegen;
        framegen = NX_FRAME_PLAIN;
    }
    target.gamma = nx_gamma_wanted;
    nx_gamma_wanted = FALSE;
    /* Gone, and still where a program does not draw: cleared as the keyboard's
     * place is. Not with Mesa's GL thread, which that would wait for, in the
     * middle of a fight: the engines it is for draw all of the window. */
    if (!bar_on && __atomic_exchange_n( &nx_bar_shown, FALSE, __ATOMIC_ACQ_REL ))
        __atomic_store_n( &nx_osk_shown, TRUE, __ATOMIC_RELEASE );
    target.thread = pthread_self();
    target.now = horizon_interrupt_time();
    if (!overlay_visible && !bar_on && !cursor_on && !fps_on && !scan_on && !nx_postfx_wanted() && !nx_look_wanted() &&
        !base->render_size.cx && !framegen && !target.gamma && (!depth_on || zink))
    {
        if (depth_on) nx_depth_part( &target );
        return;
    }
    if (!funcs->p_eglQuerySurface( egl->display, base->surface, EGL_WIDTH, &target.width ) ||
        !funcs->p_eglQuerySurface( egl->display, base->surface, EGL_HEIGHT, &target.height ) ||
        !(target.context = funcs->p_eglGetCurrentContext()))
        return;
    target.picture = nx_easu_picture;
    /* A render resolution forced on the program: this frame was drawn in the
     * corner of its size (nx_screen_fit gave it, opengl32 scaled the frame
     * into it), and EASU enlarges that over the surface. */
    if (base->render_size.cx > 0 && base->render_size.cy > 0)
    {
        memset( &target.picture, 0, sizeof(target.picture) );
        target.picture.width = base->render_size.cx;
        target.picture.height = base->render_size.cy;
        target.render_scaled = TRUE;
    }
    if (depth_on && zink) nx_depth_part( &target );
    if ((depth_on && !zink) || nx_far_wanted())
    {
        const struct opengl_context *context = NtCurrentTeb()->glContext;

        /* A program that draws its world into a framebuffer of its own, and
         * that into the window, leaves the window's depth as it was. */
        if (context && !context->scene.cleared && context->scene.aside)
        {
            target.own.framebuffer = context->scene.own;
            target.own.width = base->virtual_size.cx;
            target.own.height = base->virtual_size.cy;
            target.no_depth = !context->scene.own;
        }
    }
    target.framegen = framegen;  /* only with the hook: nx_framegen_wanted */
    if (horizon_egl_next_swap_hook)
    {
        struct nx_osk_target *slot = &targets[next_target++ % ARRAY_SIZE(targets)];

        *slot = target;
        horizon_egl_next_swap_hook( nx_osk_draw_hook, slot );
        if (framegen) nx_framegen_frame = framegen;
        return;
    }
    nx_osk_draw_gl( &target );
}

static void nx_depth_draw( struct nx_osk_gl *osk, const struct nx_osk_target *target )
{
    static int logged;
    char error[256];

    if (target->no_depth) return;
    if (!nx_postfx_loaded) nx_postfx_loaded = gl_postfx_load( &nx_postfx_funcs, nx_postfx_get ) ? 1 : -1;
    if (nx_postfx_loaded < 0) return;
    if (gl_depth_write( &nx_postfx_funcs, &osk->depth, target->width, target->height, &target->picture,
                        &target->own, error, sizeof(error) ))
    {
        const int from = target->own.framebuffer ? 2 : 1;

        wine_nx_framegen_depth_written();
        if (!(logged & from)) nx_log( "[NXGL] the depth of the game's %s goes to frame generation, format %x",
                                      from == 2 ? "own framebuffer" : "window", gl_depth_formats[osk->depth.format].internal );
        logged |= from;
    }
    else if (error[0]) nx_log( "[NXGL] frame generation goes without the game's depth: %s", error );
}

/* Film grain over the finished picture, with the scanlines in it if there are any. */
static BOOL nx_grain_draw( struct nx_osk_gl *osk, int strength, struct scanlines *lines, EGLint width, EGLint height )
{
    static unsigned int turn;
    static int logged;
    char error[256];

    if (!nx_postfx_loaded) nx_postfx_loaded = gl_postfx_load( &nx_postfx_funcs, nx_postfx_get ) ? 1 : -1;
    if (nx_postfx_loaded < 0 || !film_grain_for( strength, turn++, lines )) return FALSE;
    if (!gl_postfx_grain( &nx_postfx_funcs, &osk->postfx, width, height, lines, error, sizeof(error) ))
    {
        if (error[0]) nx_log( "[NXGL] film grain is left out: %s", error );
        return FALSE;
    }
    if (logged != strength) nx_log( "[NXGL] film grain over the finished picture, %dx%d, strength %d", (int)width, (int)height,
                                    strength );
    logged = strength;
    return TRUE;
}

/* The keyboard's picture, a panel's or the menu's, or the hotbar's, in the
 * overlay's texture, which stays bound; osk->generation is 0 without one. The
 * unpacking is as a texture's of 32 bits a pixel. */
static void nx_overlay_gl_texture( struct nx_osk_gl *osk, const struct wine_nx_osk_frame *frame, EGLint width, EGLint height,
                                   BOOL bar )
{
    /* Names the program deleted, or a context that took an old one's place. */
    if (!osk->texture || !funcs->p_glIsTexture( osk->texture ) || !p_glIsFramebuffer( osk->framebuffer ))
    {
        funcs->p_glGenTextures( 1, &osk->texture );
        p_glGenFramebuffers( 1, &osk->framebuffer );
        osk->width = osk->height = 0;
    }
    if (osk->bar != bar) osk->generation = 0;
    osk->bar = bar;
    funcs->p_glBindTexture( GL_TEXTURE_2D, osk->texture );
    if (osk->width != frame->width || osk->height != frame->height)
    {
        free( osk->pixels );
        osk->pixels = malloc( (size_t)frame->width * frame->height * 4 );
        funcs->p_glTexImage2D( GL_TEXTURE_2D, 0, GL_RGBA8, frame->width, frame->height, 0, GL_BGRA,
                               GL_UNSIGNED_BYTE, NULL );
        funcs->p_glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST );
        funcs->p_glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST );
        osk->width = frame->width;
        osk->height = frame->height;
        osk->generation = 0;
    }
    if (osk->pixels && osk->generation != frame->generation &&
        (osk->generation = bar ? wine_nx_hotbar_copy( width, height, osk->pixels, frame->width * 4, 0 )
                               : wine_nx_osk_copy( width, height, osk->pixels, frame->width * 4, 0 )))
        funcs->p_glTexSubImage2D( GL_TEXTURE_2D, 0, 0, 0, frame->width, frame->height, GL_BGRA, GL_UNSIGNED_BYTE,
                                  osk->pixels );
}

static void nx_osk_draw_gl( const struct nx_osk_target *target )
{
    struct wine_nx_osk_frame frame;
    struct nx_osk_gl *osk = NULL;
    EGLint width = target->width, height = target->height;
    EGLContext context = target->context;
    GLint read_fb, draw_fb, texture, unpack_buffer, row_length, skip_pixels, skip_rows, alignment;
    GLboolean scissor, srgb;
    /* Vulkan's frame generation shows this frame, and draws the overlays over
     * every picture of its own: in the program's they would be taken for its
     * motion, and come twice. Asked again here, where the frame is known: with
     * Mesa's GL thread the program's is ahead of it. */
    BOOL paced = wine_nx_gl_present_state && wine_nx_gl_present_state() == 2;
    BOOL overlay_visible = !paced && (wine_nx_osk_visible() || wine_nx_osk_map_visible());
    int cursor_x = 0, cursor_y = 0, cursor_visible = 0;
    BOOL cursor_on = !paced && !overlay_visible && wine_nx_cursor_state && wine_nx_cursor_bitmap &&
                     wine_nx_cursor_state( &cursor_x, &cursor_y, &cursor_visible ) && cursor_visible;
    BOOL fps_on = !paced && &wine_nx_fps_counter && wine_nx_fps_counter;
    BOOL bar_on = !paced && !overlay_visible && wine_nx_hotbar_frame( width, height, &frame );
    struct scanlines lines = { 0 };
    BOOL scan_on = !paced && scanlines_for( __atomic_load_n( &wine_nx_scanlines, __ATOMIC_RELAXED ), height, 0, &lines );
    int vignette = __atomic_load_n( &wine_nx_vignette, __ATOMIC_RELAXED );
    int corners = __atomic_load_n( &wine_nx_round_corners, __ATOMIC_RELAXED );
    BOOL edges_on = !paced && screen_edges_for( vignette, corners, width, height, &lines );
    int grain = paced ? 0 : __atomic_load_n( &wine_nx_film_grain, __ATOMIC_RELAXED );
    /* The picture to enlarge is the one the program's thread saw at its swap. */
    BOOL postfx_on = nx_postfx_aa != GL_POSTFX_AA_OFF || nx_postfx_rcas > 0 ||
                     (nx_postfx_upscale && target->picture.width) || target->render_scaled;
    BOOL look_on = nx_look_wanted();
    int framegen = paced ? NX_FRAME_PLAIN : target->framegen;
    static int edges_logged;
    BOOL depth_on = paced && nx_depth_wanted() && nx_swap_interval_kept();
    BOOL made = FALSE;
    unsigned int i;

    if (!overlay_visible && !bar_on && !cursor_on && !fps_on && !scan_on && !edges_on && !grain && !postfx_on && !look_on &&
        !target->gamma && !framegen && !depth_on)
        return;
    if (overlay_visible && !wine_nx_osk_frame( width, height, &frame ))
    {
        overlay_visible = FALSE;
        cursor_on = wine_nx_cursor_state && wine_nx_cursor_bitmap &&
                    wine_nx_cursor_state( &cursor_x, &cursor_y, &cursor_visible ) && cursor_visible;
    }
    if (!overlay_visible && !bar_on && !cursor_on && !fps_on && !scan_on && !edges_on && !grain && !postfx_on && !look_on &&
        !target->gamma && !framegen && !depth_on)
        return;
    /* Shown between glBegin and glEnd: nothing of ours can be drawn, and every
     * name of ours would look deleted. This frame goes without; the next is as
     * always. */
    if (!gl_postfx_takes_calls( (void (*)( unsigned int, int * ))funcs->p_glGetIntegerv ))
    {
        static BOOL said;

        if (!said) nx_log( "[NXGL] a frame shown between glBegin and glEnd: the overlays and the post-processing leave it "
                           "as it is" );
        said = TRUE;
        return;
    }

    pthread_mutex_lock( &nx_osk_gl_lock );
    if (edges_on && edges_logged != (vignette | corners << 4))
    {
        edges_logged = vignette | corners << 4;
        nx_log( "[NXGL] vignette of %d pixels and corners of %d over the finished picture, %dx%d",
                (int)lines.reach, (int)lines.radius, (int)width, (int)height );
    }
    if (!__atomic_load_n( &p_glBlitFramebuffer, __ATOMIC_ACQUIRE ))
    {
        PFN_glBindFramebuffer bind_fb;
        PFN_glBlitFramebuffer blit;

        p_glGenFramebuffers = (void *)funcs->p_eglGetProcAddress( "glGenFramebuffers" );
        bind_fb = (void *)funcs->p_eglGetProcAddress( "glBindFramebuffer" );
        p_glFramebufferTexture2D = (void *)funcs->p_eglGetProcAddress( "glFramebufferTexture2D" );
        p_glIsFramebuffer = (void *)funcs->p_eglGetProcAddress( "glIsFramebuffer" );
        p_glBindBuffer = (void *)funcs->p_eglGetProcAddress( "glBindBuffer" );
        blit = (void *)funcs->p_eglGetProcAddress( "glBlitFramebuffer" );
        if (!p_glGenFramebuffers || !bind_fb || !p_glFramebufferTexture2D || !p_glIsFramebuffer ||
            !p_glBindBuffer || !blit)
        {
            pthread_mutex_unlock( &nx_osk_gl_lock );
            return;
        }
        __atomic_store_n( &p_glBindFramebuffer, bind_fb, __ATOMIC_RELEASE );
        __atomic_store_n( &p_glBlitFramebuffer, blit, __ATOMIC_RELEASE );
    }
    for (i = 0; i < ARRAY_SIZE(nx_osk_gl) && !osk; i++)
        if (nx_osk_gl[i].context == context) osk = &nx_osk_gl[i];
    if (!osk)
    {
        /* A context not seen before: its names are its own, so the slot's
         * old ones are only forgotten, never deleted from here. */
        osk = &nx_osk_gl[nx_osk_gl_next++ % ARRAY_SIZE(nx_osk_gl)];
        free( osk->pixels );
        memset( osk, 0, sizeof(*osk) );
        osk->context = context;
    }
    /* The game's picture first; the overlays go over it untouched. */
    if (look_on) nx_look_draw( osk, target );
    else osk->look.shown = 0;
    if (postfx_on) nx_postfx_draw( osk, target );
    if (target->gamma) nx_gamma_draw( osk, target );
    if (depth_on) nx_depth_draw( osk, target );
    /* With frame generation the frame made halfway takes its place, and the
     * program's, kept, follows it. Off, the frames kept are let go of, and
     * turned on again it starts over. */
    if (framegen) made = nx_framegen_draw( osk, width, height, framegen == NX_FRAME_MADE );
    else if (osk->framegen.frames) gl_framegen_reset( &osk->framegen );
    /* Every swap counts, and the frames it showed. */
    if (fps_on) nx_fps_count( made ? 2 : 1 );

    /* The overlays over the frame made, if there is one, and over the
     * program's after it. */
    for (;;)
    {
        funcs->p_glGetIntegerv( GL_READ_FRAMEBUFFER_BINDING, &read_fb );
        funcs->p_glGetIntegerv( GL_DRAW_FRAMEBUFFER_BINDING, &draw_fb );
        funcs->p_glGetIntegerv( GL_TEXTURE_BINDING_2D, &texture );
        funcs->p_glGetIntegerv( GL_PIXEL_UNPACK_BUFFER_BINDING, &unpack_buffer );
        funcs->p_glGetIntegerv( GL_UNPACK_ROW_LENGTH, &row_length );
        funcs->p_glGetIntegerv( GL_UNPACK_SKIP_PIXELS, &skip_pixels );
        funcs->p_glGetIntegerv( GL_UNPACK_SKIP_ROWS, &skip_rows );
        funcs->p_glGetIntegerv( GL_UNPACK_ALIGNMENT, &alignment );
        scissor = funcs->p_glIsEnabled( GL_SCISSOR_TEST );
        srgb = funcs->p_glIsEnabled( GL_FRAMEBUFFER_SRGB );

        /* Over the finished picture, made or the program's, and under all else. */
        if (grain && nx_grain_draw( osk, grain, &lines, width, height )) { /* the lines are in it */ }
        else if (scan_on || edges_on)
        {
            p_glBindFramebuffer( GL_DRAW_FRAMEBUFFER, 0 );
            if (scissor) funcs->p_glDisable( GL_SCISSOR_TEST );
            if (srgb) funcs->p_glDisable( GL_FRAMEBUFFER_SRGB );
            nx_scan_gl_draw( osk, &lines, width, height );
            if (scissor) funcs->p_glEnable( GL_SCISSOR_TEST );
            if (srgb) funcs->p_glEnable( GL_FRAMEBUFFER_SRGB );
        }

        p_glBindBuffer( GL_PIXEL_UNPACK_BUFFER, 0 );
        funcs->p_glPixelStorei( GL_UNPACK_ROW_LENGTH, 0 );
        funcs->p_glPixelStorei( GL_UNPACK_SKIP_PIXELS, 0 );
        funcs->p_glPixelStorei( GL_UNPACK_SKIP_ROWS, 0 );
        funcs->p_glPixelStorei( GL_UNPACK_ALIGNMENT, 4 );

        if (overlay_visible)
        {
            nx_overlay_gl_texture( osk, &frame, width, height, FALSE );
            if (osk->generation)
            {
                BOOL drawn;

                p_glBindFramebuffer( GL_READ_FRAMEBUFFER, osk->framebuffer );
                p_glFramebufferTexture2D( GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, osk->texture, 0 );
                p_glBindFramebuffer( GL_DRAW_FRAMEBUFFER, 0 );
                if (scissor) funcs->p_glDisable( GL_SCISSOR_TEST );
                if (srgb) funcs->p_glDisable( GL_FRAMEBUFFER_SRGB );
                drawn = wine_nx_osk_translucent && wine_nx_osk_translucent() && nx_menu_gl_draw( osk, &frame, height );
                /* The picture's first row is its top; the window's first is its bottom. */
                if (!drawn && !(wine_nx_osk_opaque && wine_nx_osk_opaque()))
                    p_glBlitFramebuffer( 0, 0, frame.width, frame.height, frame.x, height - frame.y,
                                         frame.x + frame.width, height - frame.y - frame.height, GL_COLOR_BUFFER_BIT, GL_NEAREST );
                if (scissor) funcs->p_glEnable( GL_SCISSOR_TEST );
                if (srgb) funcs->p_glEnable( GL_FRAMEBUFFER_SRGB );
                __atomic_store_n( &nx_osk_shown, TRUE, __ATOMIC_RELEASE );
            }
        }
        if (bar_on)
        {
            nx_overlay_gl_texture( osk, &frame, width, height, TRUE );
            p_glBindFramebuffer( GL_DRAW_FRAMEBUFFER, 0 );
            if (scissor) funcs->p_glDisable( GL_SCISSOR_TEST );
            if (srgb) funcs->p_glDisable( GL_FRAMEBUFFER_SRGB );
            if (osk->generation && nx_menu_gl_draw( osk, &frame, height ) && pthread_equal( target->thread, pthread_self() ))
                __atomic_store_n( &nx_bar_shown, TRUE, __ATOMIC_RELEASE );
            if (scissor) funcs->p_glEnable( GL_SCISSOR_TEST );
            if (srgb) funcs->p_glEnable( GL_FRAMEBUFFER_SRGB );
        }
        if (!overlay_visible && cursor_on)
        {
            p_glBindFramebuffer( GL_DRAW_FRAMEBUFFER, 0 );
            if (scissor) funcs->p_glDisable( GL_SCISSOR_TEST );
            if (srgb) funcs->p_glDisable( GL_FRAMEBUFFER_SRGB );
            nx_cursor_gl_draw( osk, cursor_x, cursor_y, width, height );
            if (scissor) funcs->p_glEnable( GL_SCISSOR_TEST );
            if (srgb) funcs->p_glEnable( GL_FRAMEBUFFER_SRGB );
        }
        /* The label stays out of the way of a menu or the keyboard. */
        if (fps_on && !overlay_visible)
        {
            p_glBindFramebuffer( GL_DRAW_FRAMEBUFFER, 0 );
            if (scissor) funcs->p_glDisable( GL_SCISSOR_TEST );
            if (srgb) funcs->p_glDisable( GL_FRAMEBUFFER_SRGB );
            nx_fps_gl_draw( osk, height );
            if (scissor) funcs->p_glEnable( GL_SCISSOR_TEST );
            if (srgb) funcs->p_glEnable( GL_FRAMEBUFFER_SRGB );
        }

        p_glBindFramebuffer( GL_READ_FRAMEBUFFER, read_fb );
        p_glBindFramebuffer( GL_DRAW_FRAMEBUFFER, draw_fb );
        funcs->p_glBindTexture( GL_TEXTURE_2D, texture );
        p_glBindBuffer( GL_PIXEL_UNPACK_BUFFER, unpack_buffer );
        funcs->p_glPixelStorei( GL_UNPACK_ROW_LENGTH, row_length );
        funcs->p_glPixelStorei( GL_UNPACK_SKIP_PIXELS, skip_pixels );
        funcs->p_glPixelStorei( GL_UNPACK_SKIP_ROWS, skip_rows );
        funcs->p_glPixelStorei( GL_UNPACK_ALIGNMENT, alignment );
        if (!made) break;
        made = FALSE;
        /* The made frame goes to the screen, and the program's into the back
         * buffer the present left; a present that failed loses the surface,
         * which the swap says. */
        if (wine_nx_low_latency_made) wine_nx_low_latency_made( 1 );
        if (!horizon_egl_present_from_hook())
        {
            if (wine_nx_low_latency_made) wine_nx_low_latency_made( 0 );
            break;
        }
        gl_framegen_restore( &nx_postfx_funcs, &osk->framegen );
    }
    pthread_mutex_unlock( &nx_osk_gl_lock );
}

static void nx_screen_clear( void )
{
    GLint draw_fb, draw_buffer;
    GLfloat color[4];
    GLboolean mask[4], scissor;

    funcs->p_glGetIntegerv( GL_DRAW_FRAMEBUFFER_BINDING, &draw_fb );
    funcs->p_glGetFloatv( GL_COLOR_CLEAR_VALUE, color );
    funcs->p_glGetBooleanv( GL_COLOR_WRITEMASK, mask );
    scissor = funcs->p_glIsEnabled( GL_SCISSOR_TEST );
    p_glBindFramebuffer( GL_DRAW_FRAMEBUFFER, 0 );
    funcs->p_glGetIntegerv( GL_DRAW_BUFFER, &draw_buffer );
    funcs->p_glDrawBuffer( GL_BACK );
    if (scissor) funcs->p_glDisable( GL_SCISSOR_TEST );
    funcs->p_glColorMask( GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE );
    funcs->p_glClearColor( 0.0f, 0.0f, 0.0f, 1.0f );
    funcs->p_glClear( GL_COLOR_BUFFER_BIT );
    funcs->p_glClearColor( color[0], color[1], color[2], color[3] );
    funcs->p_glColorMask( mask[0], mask[1], mask[2], mask[3] );
    if (scissor) funcs->p_glEnable( GL_SCISSOR_TEST );
    funcs->p_glDrawBuffer( draw_buffer );
    p_glBindFramebuffer( GL_DRAW_FRAMEBUFFER, draw_fb );
}

/* FPSLocker's target, before a frame of the screen goes (fpslocker.h): with
 * the panel at the target or a multiple of it (display sync puts it there),
 * the swap interval that many refreshes; otherwise the frame waits for its
 * time. With no target the program's own interval is back (INT_MIN until Wine
 * first set one: the surface's is left as it is), as the VSync setting has it
 * (nx_vsync_interval); under Zink, which keeps no interval above 1
 * (nx_swap_interval_kept), the frame waits for its time. With frame
 * generation the swap interval is 1 whatever
 * VSync says, and each of the program's frames takes two refreshes, the made
 * frame's and its own: no target, or one of half the panel's rate, is kept
 * by those; a lower one by waiting. Vulkan's has a picture for every refresh,
 * and of an interval it knows only whether there is one: a target, and an
 * interval above 1, are kept by waiting. Returns the refreshes the frame takes,
 * its swap interval (1 when it was never set: EGL's own) or 2 with frame
 * generation, or 0 when it had to wait for its time. */
static uint64_t nx_fps_lock_due;  /* 100 ns */

static int nx_fps_lock_frame( struct opengl_drawable *base )
{
    int target = &wine_nx_fps_lock_target ? __atomic_load_n( &wine_nx_fps_lock_target, __ATOMIC_ACQUIRE ) : 0;
    int panel = &wine_nx_fps_lock_panel ? __atomic_load_n( &wine_nx_fps_lock_panel, __ATOMIC_RELAXED ) : 0;
    int multiple = fpslocker_swap_interval( target, panel );
    EGLint interval;
    unsigned long long wait;

    if (multiple > 1 && !nx_framegen_frame && !nx_swap_interval_kept()) multiple = 0;
    if (nx_framegen_frame == NX_FRAME_PACED)
    {
        interval = nx_vsync_interval( base->interval != INT_MIN ? abs( base->interval ) : nx_swap_interval_set );
        if (interval > 1)
        {
            const int own = 10000000ull / nx_refresh_period() / interval;

            if (target <= 0 || target > own) target = own;
            multiple = 0;
            interval = 1;
        }
        else multiple = target <= 0 || (multiple == 1 && interval);
    }
    else if (nx_framegen_frame == NX_FRAME_MADE)
    {
        interval = 1;
        multiple = target <= 0 || multiple == 2;
    }
    else if (nx_framegen_frame == NX_FRAME_KEPT)
    {
        /* Adaptive frame generation between frames made: the same interval,
         * so the screen's present mode stays, and a target kept by waiting. */
        interval = 1;
        multiple = target <= 0 || multiple == 1;
    }
    else interval = multiple ? multiple
                  : nx_vsync_interval( base->interval != INT_MIN ? abs( base->interval ) : nx_swap_interval_set );
    if (interval >= 0 && interval != nx_swap_interval_set)
    {
        funcs->p_eglSwapInterval( egl->display, interval );
        nx_swap_interval_set = interval;
    }
    if (target <= 0 || multiple)
    {
        nx_fps_lock_due = 0;
        return interval < 0 ? 1 : interval;
    }
    if ((wait = fpslocker_pace( &nx_fps_lock_due, horizon_interrupt_time(), 10000000ull / target )))
    {
        struct timespec delay = { wait / 10000000ull, (wait % 10000000ull) * 100 };

        nanosleep( &delay, NULL );
    }
    return 0;
}

/* Low latency (the runtime's low_latency.c): after a frame went to the screen,
 * the program's thread waits for the frame after it to have its turn. */
extern void wine_nx_low_latency_frame( int interval, int frames ) __attribute__((weak));

static void nx_screen_fit( struct opengl_drawable *base );
static void nx_screen_wide( struct opengl_drawable *base );

/* When the program's thread left the last swap of the screen, for its own
 * time for a frame (nx_frame_work); 0 none yet. 100 ns. */
static unsigned long long nx_swap_left;

static BOOL nx_drawable_swap( struct opengl_drawable *base )
{
    unsigned long long start;
    int interval;
    BOOL ret;

    if (!impl_from_opengl_drawable( base )->screen)
        return funcs->p_eglSwapBuffers( egl->display, base->surface );
    start = horizon_interrupt_time();
    if (nx_swap_left && start > nx_swap_left)
    {
        unsigned long long work = start - nx_swap_left;

        /* A pause (a load, the HOME menu) says nothing of the frames. */
        if (work < 2000000)
        {
            nx_frame_work = nx_frame_work ? nx_frame_work + ((long long)(work - nx_frame_work) >> 2) : work;
            __atomic_store_n( &wine_nx_gl_frame_work_us, (unsigned int)(nx_frame_work / 10), __ATOMIC_RELAXED );
        }
    }
    /* Quake II's engine leaves its picture dark for the ramp to brighten. */
    if (!emulate_modeset && !use_default_gamma_ramp()) wine_nx_gl_gamma_over();
    nx_osk_draw( base );
    interval = nx_fps_lock_frame( base );
    start = horizon_interrupt_time();
    ret = funcs->p_eglSwapBuffers( egl->display, base->surface );
    start = horizon_interrupt_time() - start;
    __atomic_add_fetch( &wine_nx_gl_swap_time, start, __ATOMIC_RELAXED );
    __atomic_add_fetch( &wine_nx_gl_swaps, 1, __ATOMIC_RELAXED );
    if (ret && wine_nx_frame_presented) wine_nx_frame_presented( GetCurrentThreadId(), start );
    /* Taken, not just read: with glthread the keyboard is drawn on the GL thread
     * (nx_osk_draw), which may say so only after this swap returned. */
    if (__atomic_exchange_n( &nx_osk_shown, FALSE, __ATOMIC_ACQ_REL ))
        __atomic_store_n( &nx_screen_clears, NX_SCREEN_CLEARS, __ATOMIC_RELAXED );
    if (ret && __atomic_load_n( &p_glBindFramebuffer, __ATOMIC_ACQUIRE ))
    {
        unsigned int clears = __atomic_load_n( &nx_screen_clears, __ATOMIC_RELAXED );

        while (clears && !__atomic_compare_exchange_n( &nx_screen_clears, &clears, clears - 1, 1,
                                                       __ATOMIC_RELAXED, __ATOMIC_RELAXED ))
            ;
        if (clears) nx_screen_clear();
    }
    if (ret) nx_screen_fit( base );
    if (ret) nx_screen_wide( base );
    if (ret && wine_nx_low_latency_frame)
        wine_nx_low_latency_frame( interval, nx_framegen_frame == NX_FRAME_MADE ? 2 : 1 );
    nx_swap_left = horizon_interrupt_time();
    return ret;
}

/* With display mode emulation off a program draws straight into the screen's
 * surface, which was always 1280x720: a game in 800x600 drew into a corner of
 * it, at its own size. The surface takes the size of the program's display
 * mode instead and the console's own scaler stretches it over the screen, with
 * no framebuffer object of win32u's in between (that path is what breaks nvc0
 * for some games; winnx_opengl.c, nx_screen_first_frame). mesa-switch does the
 * resize (EGL_MESA_horizon_surface_resize: the surface must be the calling
 * thread's draw surface, which it is after a swap). The picture is stretched,
 * and win32u's mapping of a finger's points says the same
 * (source_virt_to_raw_ratios); own size leaves it as it was. The overlays
 * (keyboard, menu, cursor, frame rate) already measure the surface.
 *
 * With FSR's upscaling the surface keeps the screen's size instead, for a
 * mode below it: the program draws into its bottom-left corner, at its own
 * size, as it did before the resize, and FSR's EASU stretches that over the
 * whole surface at the swap (nx_postfx_draw), where the console's scaler
 * would have stretched it bilinearly. The picture and the mapping of a
 * finger's points are the same either way. */
extern int wine_nx_picture_mode __attribute__((weak));  /* runtime.c */
typedef EGLBoolean (*PFN_eglResizeSurfaceMESA)( EGLDisplay display, EGLSurface surface, EGLint width, EGLint height );
static SIZE nx_screen_size = { 1280, 720 };    /* of the screen's surface; the swapping thread's */
static SIZE nx_screen_refused;                 /* a size the driver would not give */

/* Whether the window covers the display mode the program is in. Its
 * monitor_size does not say so: win32u scales that by the smaller of the two
 * ratios, so a 4:3 mode's is 960x720, whatever the mode. */
static BOOL nx_covers_mode( struct opengl_drawable *base )
{
    HWND hwnd = base->client ? base->client->hwnd : NULL;
    RECT mode;

    if (!hwnd) return FALSE;
    if (base->virtual_size.cx == 1280 && base->virtual_size.cy == 720) return TRUE;  /* the same either way */
    mode = get_primary_monitor_rect( get_dpi_for_window( hwnd ) );
    return mode.right > mode.left && mode.bottom > mode.top &&
           base->virtual_size.cx >= mode.right - mode.left && base->virtual_size.cy >= mode.bottom - mode.top;
}

static void nx_screen_fit( struct opengl_drawable *base )
{
    static PFN_eglResizeSurfaceMESA resize;
    static BOOL looked;
    SIZE want = { 1280, 720 }, screen = { 1280, 720 }, picture = { 0, 0 }, render = { 0, 0 };

    /* A render resolution forced on the program, for the next frame: drawn
     * smaller in the corner (opengl32), enlarged by EASU at its swap
     * (nx_osk_draw). With display mode emulation on the program draws to a
     * framebuffer of win32u's, which has its own (opengl.c). */
    if (!emulate_modeset && !__atomic_load_n( &nx_easu_failed, __ATOMIC_RELAXED ))
        render = wine_nx_gl_render_size( base->virtual_size );
    wine_nx_gl_set_render_size( base, render, "by FSR's EASU at its swap" );
    memset( &nx_easu_picture, 0, sizeof(nx_easu_picture) );
    if (emulate_modeset) return;
    if (&wine_nx_picture_mode && wine_nx_picture_mode == 3) return;
    /* A window over the whole screen in a mode of its own; anything else
     * draws at the screen's size, as before. */
    if (base->virtual_size.cx >= 320 && base->virtual_size.cy >= 200 &&
        base->virtual_size.cx <= 4096 && base->virtual_size.cy <= 4096 &&
        nx_covers_mode( base ))
        want = base->virtual_size;
    /* FSR's upscaling: a mode below the screen's is drawn in a corner of a
     * surface of the screen's size, and EASU enlarges it there. */
    if (base->monitor_size.cx >= 1280 && base->monitor_size.cy >= 720 &&
        base->monitor_size.cx <= 4096 && base->monitor_size.cy <= 4096)
        screen = base->monitor_size;
    if (nx_postfx_upscale && want.cx <= screen.cx && want.cy <= screen.cy &&
        (want.cx < screen.cx || want.cy < screen.cy) && !__atomic_load_n( &nx_easu_failed, __ATOMIC_RELAXED ))
    {
        picture = want;
        want = screen;
    }
    /* The surface already has the size, or will after the resize below:
     * the next frame is drawn into its corner. One it refused keeps the
     * picture its size, and nothing is enlarged. */
    if (picture.cx && !(want.cx == nx_screen_refused.cx && want.cy == nx_screen_refused.cy))
    {
        nx_easu_picture.width = picture.cx;
        nx_easu_picture.height = picture.cy;
    }
    if (want.cx == nx_screen_size.cx && want.cy == nx_screen_size.cy) return;
    if (want.cx == nx_screen_refused.cx && want.cy == nx_screen_refused.cy) return;
    if (!looked)
    {
        resize = (void *)funcs->p_eglGetProcAddress( "eglResizeSurfaceMESA" );
        looked = TRUE;
        if (!resize) nx_log( "[NXGL] this Mesa cannot resize the screen's surface: a program's picture stays at its own size" );
    }
    if (!resize)
    {
        memset( &nx_easu_picture, 0, sizeof(nx_easu_picture) );
        return;
    }
    if (resize( egl->display, base->surface, want.cx, want.cy ))
    {
        if (picture.cx)
            nx_log( "[NXGL] the screen's surface is %dx%d, was %dx%d: the program draws %dx%d into its corner and FSR "
                    "enlarges it over the screen", (int)want.cx, (int)want.cy, (int)nx_screen_size.cx,
                    (int)nx_screen_size.cy, (int)picture.cx, (int)picture.cy );
        else
            nx_log( "[NXGL] the screen's surface is %dx%d, was %dx%d: the console stretches the program's picture over the screen",
                    (int)want.cx, (int)want.cy, (int)nx_screen_size.cx, (int)nx_screen_size.cy );
        nx_screen_size = want;
        nx_screen_refused.cx = nx_screen_refused.cy = 0;
    }
    else
    {
        nx_log( "[NXGL] the screen's surface stays %dx%d: resizing it to %dx%d failed, error 0x%x",
                (int)nx_screen_size.cx, (int)nx_screen_size.cy, (int)want.cx, (int)want.cy,
                (unsigned int)funcs->p_eglGetError() );
        nx_screen_refused = want;
        memset( &nx_easu_picture, 0, sizeof(nx_easu_picture) );
    }
}

/* After nx_screen_fit: whether the picture is over the whole screen, for a
 * program set to widescreen. */
extern void wine_nx_gl_set_wide( struct opengl_drawable *drawable, int shown_width, int shown_height );

static void nx_screen_wide( struct opengl_drawable *base )
{
    BOOL whole;

    if (emulate_modeset) return;    /* the program draws to win32u's framebuffer: opengl.c */
    /* Its picture is over the whole of the screen, in the surface or its corner. */
    whole = (nx_screen_size.cx == base->virtual_size.cx && nx_screen_size.cy == base->virtual_size.cy) ||
            (nx_easu_picture.width == base->virtual_size.cx && nx_easu_picture.height == base->virtual_size.cy);
    if (whole) wine_nx_gl_set_wide( base, 1280, 720 );
    else wine_nx_gl_set_wide( base, base->virtual_size.cx, base->virtual_size.cy );
}

/* The first frame of a surface that takes the screen while the loading screen
 * or the floating keyboard is up: drawn with the context this thread has
 * current, the program's, and skipped when it has none, so that no context
 * that drew is made and destroyed for it while a program runs: on mesa-switch
 * every context of the screen shares the screen's one nvc0 pushbuffer. It used
 * to be drawn with a context of its own, which was suspected of Vampire: The
 * Masquerade - Redemption's freeze on "corrupt or oversized bufctx list"; the
 * freeze stayed without it, and went with display mode emulation off
 * (runtime.c, wine_nx_emulate_modeset). This fork's loading screen
 * (carafe_loading.c) shows through the floating keyboard, so every program
 * that takes the screen while it is up gets this frame. The program's context
 * is left as it was found: nx_screen_clear and nx_osk_draw put back what they
 * change. */
static void nx_screen_first_frame( struct nx_gl_drawable *gl, int format )
{
    EGLContext context = funcs->p_eglGetCurrentContext();
    EGLSurface draw = funcs->p_eglGetCurrentSurface( EGL_DRAW ), read = funcs->p_eglGetCurrentSurface( EGL_READ );
    PFN_glBindFramebuffer bind_fb;

    (void)format;
    if (!wine_nx_osk_visible()) return;
    if (!context)
    {
        nx_log( "[NXGL] first frame: no context current on this thread; the screen keeps its last picture" );
        return;
    }
    if (!__atomic_load_n( &p_glBindFramebuffer, __ATOMIC_ACQUIRE ) &&
        (bind_fb = (void *)funcs->p_eglGetProcAddress( "glBindFramebuffer" )))
        __atomic_store_n( &p_glBindFramebuffer, bind_fb, __ATOMIC_RELEASE );
    if (!__atomic_load_n( &p_glBindFramebuffer, __ATOMIC_ACQUIRE ) ||
        !funcs->p_eglMakeCurrent( egl->display, gl->base.surface, gl->base.surface, context ))
    {
        nx_log( "[NXGL] first frame: the thread's context cannot draw to the new surface, error %#x",
                funcs->p_eglGetError() );
        return;
    }
    nx_screen_clear();
    nx_osk_draw( &gl->base );
    nx_log( "[NXGL] first frame: the floating keyboard's picture, drawn with the thread's context, swap %s",
            funcs->p_eglSwapBuffers( egl->display, gl->base.surface ) ? "done" : "failed" );
    if (!funcs->p_eglMakeCurrent( egl->display, draw, read, context ))
        nx_log( "[NXGL] first frame: the thread's context could not be made current again, error %#x",
                funcs->p_eglGetError() );
}

static const struct opengl_drawable_funcs nx_drawable_funcs =
{
    .size = sizeof(struct nx_gl_drawable),
    .destroy = nx_drawable_destroy,
    .flush = nx_drawable_flush,
    .swap = nx_drawable_swap,
};

/* Visible OpenGL windows share the screen; hidden windows render offscreen. */
static BOOL nx_surface_create( struct client_surface *client, int format, struct opengl_drawable **drawable )
{
    HWND hwnd = client->hwnd;
    struct opengl_drawable *previous;
    struct nx_gl_drawable *gl;
    struct nx_client_surface *nx_client = CONTAINING_RECORD( client, struct nx_client_surface, base );
    LONG generation = client->funcs == &nx_client_surface_funcs ?
                      InterlockedCompareExchange( &nx_client->generation, 0, 0 ) : 0;
    void *window;

    TRACE( "hwnd %p, format %d\n", hwnd, format );

    if ((previous = *drawable) && previous->format == format && wine_nx_gl_drawable_matches_window( previous ))
        return TRUE;
    /* A previous surface may hold the screen: let it go first. */
    if (previous)
    {
        opengl_drawable_release( previous );
        *drawable = NULL;
    }

    gl = opengl_drawable_create( &nx_drawable_funcs, format, client, NULL );
    if (!gl) return FALSE;
    gl->generation = generation;
    gl->base.buffer_map[0] = GL_BACK_LEFT;
    gl->base.buffer_map[1] = GL_BACK_RIGHT;
    gl->base.buffer_map[GL_FRONT - GL_FRONT_LEFT] = GL_BACK;
    gl->base.buffer_map[GL_FRONT_AND_BACK - GL_FRONT_LEFT] = GL_BACK;

    if (InterlockedCompareExchange( &client->offscreen, 0, 0 ))
    {
        /* Capability probes must not take the screen away from Vulkan. */
        SIZE size = client->raw ? gl->base.monitor_size : gl->base.virtual_size;
        const EGLint attribs[] = { EGL_WIDTH, size.cx, EGL_HEIGHT, size.cy, EGL_NONE };

        if (!(gl->base.surface = funcs->p_eglCreatePbufferSurface( egl->display, nx_config_for_format( format ), attribs )))
        {
            ERR( "hwnd %p: eglCreatePbufferSurface failed, error %#x\n", hwnd, funcs->p_eglGetError() );
            goto err;
        }
        TRACE( "hwnd %p: offscreen surface %p, size %s\n", hwnd, gl->base.surface,
               wine_dbgstr_point( (POINT *)&size ) );
        *drawable = &gl->base;
        return TRUE;
    }

    pthread_mutex_lock( &nx_screen_mutex );
    if (nx_screen_surface && nx_screen_format == format)
    {
        /* Another drawable of this window still has the screen; share it. */
        gl->base.surface = nx_screen_surface;
        gl->screen = TRUE;
        nx_screen_refs++;
        pthread_mutex_unlock( &nx_screen_mutex );
        TRACE( "hwnd %p: sharing the screen surface %p\n", hwnd, nx_screen_surface );
        *drawable = &gl->base;
        return TRUE;
    }
    if (nx_screen_surface)
    {
        pthread_mutex_unlock( &nx_screen_mutex );
        ERR( "hwnd %p: the screen has a format %d surface, cannot serve format %d\n",
             hwnd, nx_screen_format, format );
        goto err;
    }
    pthread_mutex_unlock( &nx_screen_mutex );

    if (!(window = wine_nx_gl_acquire_window()))
    {
        ERR( "hwnd %p: the screen already has an OpenGL surface\n", hwnd );
        goto err;
    }
    gl->screen = TRUE;
    if (wine_nx_gl_present_screen) wine_nx_gl_present_screen( 1 );
    if (!(gl->base.surface = funcs->p_eglCreateWindowSurface( egl->display, nx_config_for_format( format ),
                                                              (EGLNativeWindowType)window, NULL )))
    {
        ERR( "hwnd %p: eglCreateWindowSurface failed, error %#x\n", hwnd, funcs->p_eglGetError() );
        /* nothing is sharing the screen yet, so give it back here */
        gl->screen = FALSE;
        if (wine_nx_gl_present_screen) wine_nx_gl_present_screen( 0 );
        wine_nx_gl_release_window();
        goto err;
    }

    pthread_mutex_lock( &nx_screen_mutex );
    nx_screen_surface = gl->base.surface;
    nx_screen_format = format;
    nx_screen_refs = 1;
    pthread_mutex_unlock( &nx_screen_mutex );
    nx_swap_interval_set = -1;  /* a new surface: its interval is set again before its first frame */
    nx_screen_size.cx = 1280;   /* and it is the screen's size (wine_nx_gl_acquire_window) */
    nx_screen_size.cy = 720;
    nx_screen_refused.cx = nx_screen_refused.cy = 0;
    memset( &nx_easu_picture, 0, sizeof(nx_easu_picture) );  /* its first frame is its own size */
    if (!previous) nx_screen_first_frame( gl, format );

    TRACE( "created drawable %s with EGL surface %p\n", debugstr_opengl_drawable( &gl->base ), gl->base.surface );
    {
        static BOOL logged;
        const char *vendor = funcs->p_eglQueryString( egl->display, EGL_VENDOR );
        const char *version = funcs->p_eglQueryString( egl->display, EGL_VERSION );

        EGLConfig config = nx_config_for_format( format );
        EGLint id = 0, r = 0, g = 0, b = 0, a = 0, depth = 0, stencil = 0, samples = 0;

        /* raw 0: win32u draws through its framebuffer surface (DPI scaling or gamma).
         * What the format has, too: a game that draws in passes over an equal
         * depth, as Doom 3 does, shows stripes and patches on a shallow depth
         * buffer, and the log is the only place that says which one it got. */
        if (!logged)
        {
            funcs->p_eglGetConfigAttrib( egl->display, config, EGL_CONFIG_ID, &id );
            funcs->p_eglGetConfigAttrib( egl->display, config, EGL_RED_SIZE, &r );
            funcs->p_eglGetConfigAttrib( egl->display, config, EGL_GREEN_SIZE, &g );
            funcs->p_eglGetConfigAttrib( egl->display, config, EGL_BLUE_SIZE, &b );
            funcs->p_eglGetConfigAttrib( egl->display, config, EGL_ALPHA_SIZE, &a );
            funcs->p_eglGetConfigAttrib( egl->display, config, EGL_DEPTH_SIZE, &depth );
            funcs->p_eglGetConfigAttrib( egl->display, config, EGL_STENCIL_SIZE, &stencil );
            funcs->p_eglGetConfigAttrib( egl->display, config, EGL_SAMPLES, &samples );
            nx_log( "[NXGL] EGL %s %s, %u configs; window surface for format %d, raw %u; "
                    "config %d: rgba %d%d%d%d, depth %d, stencil %d, samples %d",
                    vendor ? vendor : "?", version ? version : "?", egl->config_count, format, client->raw,
                    id, r, g, b, a, depth, stencil, samples );
        }
        logged = TRUE;
    }
    *drawable = &gl->base;
    return TRUE;

err:
    opengl_drawable_release( &gl->base );
    return FALSE;
}

/* win32u's egldrv creates contexts without a config, but switch-mesa 20.1's EGL
 * driver lacks EGL_KHR_no_config_context (such a context fails with
 * EGL_BAD_CONFIG) and EGL_KHR_create_context_no_error. A context gets the config
 * of its pixel format, the one this format's window surfaces and pbuffers use,
 * so EGL lets them be made current together. */
static struct opengl_context *nx_context_create( int format, struct opengl_context *share,
                                                  const int *attribs, BOOL *shared )
{
    EGLint egl_attribs[16], *end = egl_attribs, error;
    struct opengl_context *context;

    TRACE( "format %d, share %p, attribs %p\n", format, share, attribs );

    for (; attribs && attribs[0]; attribs += 2)
    {
        EGLint name, *dst;

        switch (attribs[0])
        {
        case WGL_CONTEXT_MAJOR_VERSION_ARB:
            name = EGL_CONTEXT_MAJOR_VERSION_KHR;
            break;
        case WGL_CONTEXT_MINOR_VERSION_ARB:
            name = EGL_CONTEXT_MINOR_VERSION_KHR;
            break;
        case WGL_CONTEXT_FLAGS_ARB:
            name = EGL_CONTEXT_FLAGS_KHR;
            break;
        case WGL_CONTEXT_PROFILE_MASK_ARB:
            if (attribs[1] & WGL_CONTEXT_ES2_PROFILE_BIT_EXT)
            {
                ERR( "OpenGL ES contexts are not supported\n" );
                return NULL;
            }
            name = EGL_CONTEXT_OPENGL_PROFILE_MASK_KHR;
            break;
        case WGL_CONTEXT_OPENGL_NO_ERROR_ARB:
            FIXME( "no-error contexts are unavailable, ignoring %#x\n", attribs[1] );
            continue;
        default:
            FIXME( "unhandled attribute %#x %#x\n", attribs[0], attribs[1] );
            continue;
        }

        /* A repeated attribute replaces the earlier one. */
        for (dst = egl_attribs; dst != end && *dst != name; dst += 2) continue;
        if (dst == end)
        {
            if (end - egl_attribs >= (int)ARRAY_SIZE(egl_attribs) - 2) continue;
            end += 2;
        }
        dst[0] = name;
        dst[1] = attribs[1];
    }
    *end = EGL_NONE;

    if (!(context = calloc( 1, sizeof(*context) ))) return NULL;
    funcs->p_eglBindAPI( EGL_OPENGL_API );
    context->host_context = funcs->p_eglCreateContext( egl->display, nx_config_for_format( format ),
                                                        share ? share->host_context : NULL,
                                                        end != egl_attribs ? egl_attribs : NULL );
    if ((error = funcs->p_eglGetError()) != EGL_SUCCESS || !context->host_context)
    {
        ERR( "context creation failed for format %d, share %p, error %#x\n", format, share, error );
        free( context );
        return NULL;
    }
    TRACE( "created context %p\n", context );
    return context;
}

/* Mesa's Switch platform is the default display; its windows are NWindows. */
static void nx_init_egl_platform( struct egl_platform *platform )
{
    platform->type = 0;
    platform->native_display = 0;
    egl = platform;
    if (wine_nx_gl_present_init) wine_nx_gl_present_init();
}

static struct opengl_driver_funcs nx_driver_funcs =
{
    .p_init_egl_platform = nx_init_egl_platform,
    .p_surface_create = nx_surface_create,
    .p_context_create = nx_context_create,
};

UINT wine_nx_drv_OpenGLInit( UINT version, const struct opengl_funcs *opengl_funcs,
                             const struct opengl_driver_funcs **driver_funcs )
{
    if (version != WINE_OPENGL_DRIVER_VERSION)
    {
        ERR( "version mismatch, opengl32 wants %u but the driver has %u\n", version, WINE_OPENGL_DRIVER_VERSION );
        return STATUS_INVALID_PARAMETER;
    }
    if (!opengl_funcs->egl_handle) return STATUS_NOT_SUPPORTED;
    funcs = opengl_funcs;

    nx_driver_funcs.p_get_proc_address = (*driver_funcs)->p_get_proc_address;
    nx_driver_funcs.p_init_pixel_formats = (*driver_funcs)->p_init_pixel_formats;
    nx_driver_funcs.p_describe_pixel_format = (*driver_funcs)->p_describe_pixel_format;
    nx_driver_funcs.p_init_extensions = (*driver_funcs)->p_init_extensions;
    nx_driver_funcs.p_context_destroy = (*driver_funcs)->p_context_destroy;
    nx_driver_funcs.p_context_activate = (*driver_funcs)->p_context_activate;
    nx_driver_funcs.p_pbuffer_create = (*driver_funcs)->p_pbuffer_create;
    nx_driver_funcs.p_pbuffer_updated = (*driver_funcs)->p_pbuffer_updated;
    nx_driver_funcs.p_pbuffer_bind = (*driver_funcs)->p_pbuffer_bind;
    nx_driver_funcs.p_null_surface_create = (*driver_funcs)->p_null_surface_create;
    nx_driver_funcs.p_cleanup_thread = (*driver_funcs)->p_cleanup_thread;

    *driver_funcs = &nx_driver_funcs;
    return STATUS_SUCCESS;
}

#endif /* __SWITCH__ */
