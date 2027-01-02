/* What an OpenGL frame says of how near things are (source/gl_depth.h), over
 * Mesa on the host, in a pbuffer of the surfaceless platform: a compatibility
 * context, as old games make, with each depth format there is. What is read
 * back out of the finished frame is held against the depth drawn, and the frame
 * against itself before.
 *
 *   cc -std=gnu11 -Wall -Wextra -Werror -O1 -g -I source tests/gl_depth.c -lEGL -lm -o /tmp/gl_depth
 *
 * Without a GL driver it says so and passes: the host may have none.
 */
#include <assert.h>
#include <stdlib.h>
#include <EGL/egl.h>
#include <EGL/eglext.h>

#include "gl_depth.h"

#define W 320
#define H 180

static struct gl_postfx_funcs f;
static void (*glReadPixels_)( int, int, int, int, unsigned int, unsigned int, void * );
static void (*glClear_)( unsigned int );
static void (*glDepthFunc_)( unsigned int );

static void *get( const char *name )
{
    return (void *)eglGetProcAddress( name );
}

/* Depth and colour that are others everywhere. */
static const char scene_fragment[] =
    "#version 130\n"
    "uniform vec2 size;\n"
    "out vec4 color;\n"
    "void main()\n"
    "{\n"
    "    vec2 p = gl_FragCoord.xy / size;\n"
    "    gl_FragDepth = 1.0 - 0.9 * p.y * p.y - 0.05 * p.x;\n"
    "    color = vec4(p.x, p.y, fract(3.7 * p.x + 5.3 * p.y), 0.6);\n"
    "}\n";

static double depth_at( double x, double y )
{
    return 1.0 - 0.9 * y * y - 0.05 * x;
}

static unsigned int scene;

static void draw( int width, int height )
{
    f.UseProgram( scene );
    f.Uniform2f( f.GetUniformLocation( scene, "size" ), width, height );
    f.Viewport( 0, 0, width, height );
    f.Enable( GLPFX_DEPTH_TEST );
    glDepthFunc_( 0x0207 /* GL_ALWAYS */ );
    f.DrawArrays( GLPFX_TRIANGLES, 0, 3 );
}

typedef unsigned char image[H][W][4];

/* The value of the four by four pixels at column x and row y of them from the
 * top, 0 to 1: what framegen.c is told. */
static double told( image pixels, int x, int y )
{
    unsigned int its = 0;

    for (int k = 0; k < 16; k++) its |= (unsigned int)(pixels[H - 1 - 4 * y - k / 4][4 * x + k % 4][2] & 1) << k;
    return (its / 65535.0) * (its / 65535.0);
}

static image before, after;

/* The frame says what picture, drawn in the bottom left corner, showed at
 * place in the window. */
static void check( struct gl_depth *d, const struct gl_postfx_picture *shown, const struct gl_depth_own *own, int width, int height, int x0, int y0, int w, int h )
{
    double worst = 0.0;
    int blue = 0, inside = 0;
    char error[400];

    glReadPixels_( 0, 0, W, H, GLPFX_RGBA, GLPFX_UNSIGNED_BYTE, before );
    if (!gl_depth_write( &f, d, W, H, shown, own, error, sizeof(error) ))
    {
        printf( "gl_depth: %s\n", error );
        abort();
    }
    glReadPixels_( 0, 0, W, H, GLPFX_RGBA, GLPFX_UNSIGNED_BYTE, after );
    assert( !f.GetError() );
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++)
        {
            assert( before[y][x][0] == after[y][x][0] && before[y][x][1] == after[y][x][1] && before[y][x][3] == after[y][x][3] );
            assert( (before[y][x][2] ^ after[y][x][2]) < 2 );
            blue += before[y][x][2] != after[y][x][2];
        }
    for (int y = 0; y < H / 4; y++)
        for (int x = 0; x < W / 4; x++)
        {
            const double px = (4 * x + 2.0 - x0) / w, py = (H - 4 * y - 2.0 - y0) / h;
            double off;

            if (px < 0.0 || py < 0.0 || px >= 1.0 || py >= 1.0)
            {
                assert( told( after, x, y ) == 0.0 );
                continue;
            }
            /* It is of one pixel somewhere in the four by four. */
            off = fabs( told( after, x, y ) - (1.0 - depth_at( px, py )) );
            if (off > worst) worst = off;
            inside++;
        }
    printf( "gl_depth: %dx%d shown at %d,%d over %dx%d: %.4f off at most in %d places, %d blues changed\n",
            width, height, x0, y0, w, h, worst, inside, blue );
    assert( worst < 0.035 && inside > 100 );
}

/* A context whose window has a depth buffer of so many bits. */
static void run( EGLDisplay display, int depth, int stencil )
{
    const EGLint config_attribs[] = { EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8,
                                      EGL_DEPTH_SIZE, depth, EGL_STENCIL_SIZE, stencil, EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT,
                                      EGL_NONE };
    static const EGLint surface_attribs[] = { EGL_WIDTH, W, EGL_HEIGHT, H, EGL_NONE };
    const struct gl_postfx_picture smaller = { 0, 200, 120, 40, 20, 240, 144 };
    struct gl_depth d = { 0 };
    EGLConfig configs[256], config = NULL;
    EGLint count = 0, has, i, value, viewport[4];
    EGLSurface surface;
    EGLContext context;
    unsigned int texture, array;
    char error[400];

    eglChooseConfig( display, config_attribs, configs, 256, &count );
    for (i = 0; i < count && !config; i++)
        if (eglGetConfigAttrib( display, configs[i], EGL_DEPTH_SIZE, &has ) && has == depth &&
            eglGetConfigAttrib( display, configs[i], EGL_STENCIL_SIZE, &has ) && has == stencil &&
            /* eight bits of blue is the least that was asked for; nvc0's windows shown by framegen.c have no more */
            eglGetConfigAttrib( display, configs[i], EGL_BLUE_SIZE, &has ) && has == 8) config = configs[i];
    if (!config)
    {
        printf( "gl_depth: no window with %d bits of depth and %d of stencil here\n", depth, stencil );
        return;
    }
    surface = eglCreatePbufferSurface( display, config, surface_attribs );
    context = eglCreateContext( display, config, EGL_NO_CONTEXT, NULL );
    assert( surface != EGL_NO_SURFACE && context != EGL_NO_CONTEXT );
    if (!eglMakeCurrent( display, surface, surface, context ) || !gl_postfx_load( &f, get )) abort();
    glReadPixels_ = get( "glReadPixels" );
    glClear_ = get( "glClear" );
    glDepthFunc_ = get( "glDepthFunc" );
    if (!(scene = gl_postfx_program( &f, scene_fragment, error, sizeof(error) ))) abort();
    f.GenVertexArrays( 1, &array );
    f.BindVertexArray( array );
    draw( W, H );
    if (!depth)
    {
        /* None: a copy of it does nothing, or fails, which is said once; the program finds no error of ours. */
        for (i = 0; i < 2; i++) gl_depth_write( &f, &d, W, H, NULL, NULL, error, sizeof(error) );
        printf( "gl_depth: no depth buffer\n" );
        assert( !error[0] && !f.GetError() );
    }
    else
    {
        printf( "gl_depth: %d bits of depth, %d of stencil\n", depth, stencil );
        /* What the program has set, and finds again. */
        f.GenTextures( 1, &texture );
        f.BindTexture( GLPFX_TEXTURE_2D, texture );
        f.Enable( GLPFX_BLEND );
        f.Enable( GLPFX_ALPHA_TEST );
        f.Enable( GLPFX_SCISSOR_TEST );
        f.Enable( GLPFX_FRAMEBUFFER_SRGB );
        f.LogicOp( 0x1506 /* GL_XOR */ );
        f.ColorMask( 1, 0, 1, 0 );
        f.Viewport( 3, 5, 40, 30 );
        check( &d, NULL, NULL, W, H, 0, 0, W, H );
        assert( f.IsEnabled( GLPFX_BLEND ) && f.IsEnabled( GLPFX_DEPTH_TEST ) && f.IsEnabled( GLPFX_ALPHA_TEST ) &&
                f.IsEnabled( GLPFX_SCISSOR_TEST ) && f.IsEnabled( GLPFX_FRAMEBUFFER_SRGB ) && f.IsEnabled( GLDEPTH_DITHER ) &&
                !f.IsEnabled( GLPFX_COLOR_LOGIC_OP ) );
        f.GetIntegerv( GLDEPTH_LOGIC_OP_MODE, &value );
        assert( value == 0x1506 );
        f.GetIntegerv( GLPFX_TEXTURE_BINDING_2D, &value );
        assert( (unsigned int)value == texture );
        f.GetIntegerv( GLPFX_VIEWPORT, viewport );
        assert( viewport[0] == 3 && viewport[1] == 5 && viewport[2] == 40 && viewport[3] == 30 );
        f.GetIntegerv( GLPFX_DRAW_FRAMEBUFFER_BINDING, &value );
        assert( !value );
        /* An error the program is yet to ask for is still there, once the format is known. */
        f.Enable( 0xffff );
        gl_depth_write( &f, &d, W, H, NULL, NULL, error, sizeof(error) );
        assert( f.GetError() == 0x0500 && !f.GetError() );
        /* A smaller picture that was made larger: its depth is still where it was drawn. */
        f.Disable( GLPFX_SCISSOR_TEST );
        f.Disable( GLPFX_ALPHA_TEST );
        f.Disable( GLPFX_BLEND );
        f.ColorMask( 1, 1, 1, 1 );
        draw( smaller.width, smaller.height );
        check( &d, &smaller, NULL, smaller.width, smaller.height, smaller.x, smaller.y, smaller.place_width, smaller.place_height );
        /* The world in a framebuffer of the program's own, with depth of
         * another format, of which the window's knows nothing. */
        {
            struct gl_depth_own own = { 0, W, H };
            unsigned int textures[2];

            f.GenFramebuffers( 1, &own.framebuffer );
            f.GenTextures( 2, textures );
            for (i = 0; i < 2; i++)
            {
                const int format = i ? 1 : 2;     /* DEPTH_COMPONENT24, 32F */

                f.BindFramebuffer( GLPFX_READ_FRAMEBUFFER, own.framebuffer );
                f.BindFramebuffer( GLPFX_DRAW_FRAMEBUFFER, own.framebuffer );
                f.BindTexture( GLPFX_TEXTURE_2D, textures[0] );
                gl_postfx_filter( &f, GLPFX_NEAREST );
                f.TexImage2D( GLPFX_TEXTURE_2D, 0, GLPFX_RGBA8, W, H, 0, GLPFX_RGBA, GLPFX_UNSIGNED_BYTE, NULL );
                f.FramebufferTexture2D( GLPFX_DRAW_FRAMEBUFFER, GLPFX_COLOR_ATTACHMENT0, GLPFX_TEXTURE_2D, textures[0], 0 );
                f.BindTexture( GLPFX_TEXTURE_2D, textures[1] );
                gl_postfx_filter( &f, GLPFX_NEAREST );
                f.TexImage2D( GLPFX_TEXTURE_2D, 0, gl_depth_formats[format].internal, W, H, 0, gl_depth_formats[format].format,
                              gl_depth_formats[format].type, NULL );
                f.FramebufferTexture2D( GLPFX_DRAW_FRAMEBUFFER, gl_depth_formats[format].attachment, GLPFX_TEXTURE_2D, textures[1], 0 );
                draw( W, H );
                f.BindFramebuffer( GLPFX_READ_FRAMEBUFFER, 0 );
                f.BindFramebuffer( GLPFX_DRAW_FRAMEBUFFER, 0 );
                glClear_( 0x4100 /* colour and depth */ );
                check( &d, NULL, &own, W, H, 0, 0, W, H );
                /* Mesa may keep the other as the window's. */
                assert( i || d.format == format );
                /* and in the window again */
                draw( W, H );
                check( &d, NULL, NULL, W, H, 0, 0, W, H );
            }
            printf( "gl_depth: also out of a framebuffer of the program's own\n" );
        }
        /* Names the program deleted are made again. */
        f.DeleteTextures( 1, &d.texture );
        draw( W, H );
        check( &d, NULL, NULL, W, H, 0, 0, W, H );
    }
    eglMakeCurrent( display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT );
    eglDestroyContext( display, context );
    eglDestroySurface( display, surface );
}

int main( void )
{
    PFNEGLGETPLATFORMDISPLAYEXTPROC get_display = (void *)eglGetProcAddress( "eglGetPlatformDisplayEXT" );
    EGLDisplay display = get_display ? get_display( EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, NULL )
                                     : EGL_NO_DISPLAY;

    setvbuf( stdout, NULL, _IONBF, 0 );
    (void)gl_depth_take;        /* which tests/gl_look.c has */
    if (display == EGL_NO_DISPLAY || !eglInitialize( display, NULL, NULL ) || !eglBindAPI( EGL_OPENGL_API ))
    {
        printf( "gl_depth: no OpenGL driver on this host, nothing run\n" );
        return 0;
    }
    run( display, 24, 8 );
    run( display, 24, 0 );
    run( display, 32, 0 );
    run( display, 16, 0 );
    run( display, 0, 0 );
    printf( "gl_depth: how near things are, in the frame's lowest blue bits, passed\n" );
    return 0;
}
