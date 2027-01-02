/* Clarity and trails over an OpenGL program's picture (source/gl_look.h), and
 * FSR's sharpening by how far away things are (gl_postfx.h), over Mesa on the
 * host in a pbuffer of the surfaceless platform. Held is that what is flat stays
 * as it is, that an edge gets no wide rim and a colour stays one, that trails
 * fall behind what moves by the time between frames and not one of them stays
 * for good, that the program's state is as it was, and that what is near is
 * sharpened as ever and what is far away is not.
 *
 *   cc -std=gnu11 -Wall -Wextra -Werror -O1 -g -I source tests/gl_look.c -lEGL -lGL -lm -o /tmp/gl_look
 *   /tmp/gl_look out.ppm clarity trails ms in.ppm...   pictures ms apart through it, to look at
 *
 * Vulkan's picture is tests/vulkan_framegen.c's ("look"). Without a GL driver it
 * says so and passes: the host may have none.
 */
#define GL_GLEXT_PROTOTYPES
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GL/gl.h>
#include <GL/glext.h>

#include "gl_look.h"
#include "gl_depth.h"

#define W 1280
#define H 720

typedef unsigned char image[H][W][4];

static struct gl_postfx_funcs f;
static struct gl_ao_funcs g;
static struct gl_look look;
static image before, after;

static void *get( const char *name )
{
    return (void *)eglGetProcAddress( name );
}

static void fill( int x, int y, int width, int height, int r, int green, int b )
{
    for (int j = y; j < y + height; j++)
        for (int i = x; i < x + width; i++)
        {
            before[j][i][0] = r;
            before[j][i][1] = green;
            before[j][i][2] = b;
            before[j][i][3] = 77;
        }
}

static void put( void )
{
    glWindowPos2i( 0, 0 );
    glDrawPixels( W, H, GL_RGBA, GL_UNSIGNED_BYTE, before );
}

static void take( void )
{
    glReadPixels( 0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, after );
    assert( !glGetError() );
}

static void draw( int clarity, int trails, float keeps, unsigned int framebuffer, int width, int height )
{
    char error[400];

    glBindFramebuffer( GL_FRAMEBUFFER, framebuffer );
    put();
    if (!gl_look_draw( &f, &g, &look, clarity, trails, keeps, framebuffer, width, height, error, sizeof(error) ))
    {
        printf( "gl_look: %s\n", error );
        abort();
    }
    take();
}

static EGLContext context;
static EGLSurface surface;

static void open_gl( EGLDisplay display )
{
    static const EGLint attribs[] = { EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8,
                                      EGL_ALPHA_SIZE, 8, EGL_DEPTH_SIZE, 24, EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT, EGL_NONE };
    static const EGLint surface_attribs[] = { EGL_WIDTH, W, EGL_HEIGHT, H, EGL_NONE };
    EGLConfig config;
    EGLint count;

    assert( eglChooseConfig( display, attribs, &config, 1, &count ) && count );
    surface = eglCreatePbufferSurface( display, config, surface_attribs );
    context = eglCreateContext( display, config, EGL_NO_CONTEXT, NULL );
    assert( eglMakeCurrent( display, surface, surface, context ) );
    assert( gl_postfx_load( &f, get ) && gl_ao_load( &g, get ) );
}

static void test_clarity( unsigned int framebuffer )
{
    int most[LOOK_COUNT] = {0};

    for (int mode = LOOK_LIGHT; mode < LOOK_COUNT; mode++)
    {
        /* Flat, whatever its colour: it stays, and black and white do. */
        for (int c = 0; c < 256; c += 51)
        {
            fill( 0, 0, W, H, c, 255 - c, c / 2 );
            draw( mode, 0, 0.0f, framebuffer, W, H );
            for (int y = 0; y < H; y += 7)
                for (int x = 0; x < W; x += 7)
                    for (int i = 0; i < 4; i++) assert( abs( after[y][x][i] - before[y][x][i] ) <= (i < 3 ? 1 : 0) );
        }
        /* Stones of 24 pixels, a little lighter and darker than each other: they differ more. */
        for (int y = 0; y < H; y++)
            for (int x = 0; x < W; x++)
            {
                const int c = 110 + ((x / 24 ^ y / 24) & 1) * 20;

                fill( x, y, 1, 1, c, c, c );
            }
        draw( mode, 0, 0.0f, framebuffer, W, H );
        most[mode] = after[24 * 10 + 12][24 * 20 + 36][0] - after[24 * 10 + 12][24 * 20 + 12][0];
        assert( most[mode] > most[mode - 1] + 2 && most[mode] >= 24 && most[mode] < 60 );
        /* An edge from dark to light: each side goes away from the other by little, and evenly. */
        fill( 0, 0, W, H, 70, 70, 70 );
        fill( W / 2, 0, W / 2, H, 190, 190, 190 );
        draw( mode, 0, 0.0f, framebuffer, W, H );
        for (int x = 1; x < W; x++)
        {
            const int off = after[H / 2][x][0] - before[H / 2][x][0], last = after[H / 2][x - 1][0] - before[H / 2][x - 1][0];

            assert( x < W / 2 ? off <= 1 && off >= -11 * mode : off >= -1 && off <= 11 * mode );
            assert( x == W / 2 || abs( off - last ) <= 3 );
        }
        /* Red stays as red: what it has of the others goes with it. */
        fill( 0, 0, W, H, 40, 40, 40 );
        fill( 600, 300, 80, 80, 160, 80, 40 );
        draw( mode, 0, 0.0f, framebuffer, W, H );
        assert( after[340][640][0] > 160 && abs( after[340][640][0] - 2 * after[340][640][1] ) <= 3 &&
                abs( after[340][640][1] - 2 * after[340][640][2] ) <= 3 );
    }
    printf( "gl_look: stones 20 of 255 apart are %d, %d and %d with clarity\n", most[1], most[2], most[3] );
}

static void test_trails( unsigned int framebuffer )
{
    for (int mode = LOOK_LIGHT; mode < LOOK_COUNT; mode++)
    {
        struct look_trail at60 = {0}, at30 = {0};
        float keeps = 1.0f, half = 1.0f;
        int gone = 0;

        assert( look_trail_keeps( &at60, 1000, mode ) == 0.0f && look_trail_keeps( &at30, 1000, mode ) == 0.0f );
        for (int i = 1; i <= 6; i++) keeps *= look_trail_keeps( &at60, 1000 + i * 166667ull, mode );
        for (int i = 1; i <= 3; i++) half *= look_trail_keeps( &at30, 1000 + i * 333333ull, mode );
        assert( fabsf( keeps - half ) < 0.01f );
        /* After a loading screen there is none, nor after none were wanted. */
        assert( look_trail_keeps( &at60, 1000 + 6 * 166667ull + 5000000, mode ) == 0.0f );
        keeps = look_trail_keeps( &at60, 1000 + 7 * 166667ull + 5000000, mode );
        assert( keeps > 0.3f && keeps < 0.9f );
        look_trail_keeps( &at60, 1000 + 8 * 166667ull + 5000000, LOOK_OFF );
        assert( look_trail_keeps( &at60, 1000 + 9 * 166667ull + 5000000, mode ) == 0.0f );

        /* A lamp goes to the right by its own width. */
        memset( &look, 0, sizeof(look) );
        for (int i = 0; i < 8; i++)
        {
            fill( 0, 0, W, H, 20, 20, 20 );
            fill( 200 + 40 * i, 300, 40, 40, 250, 200, 20 );
            draw( LOOK_OFF, 1, keeps, framebuffer, W, H );
            if (!i) assert( !memcmp( before, after, sizeof(after) ) );  /* the first has none before it */
        }
        assert( after[320][500][0] >= 250 * (1.0f - keeps) );       /* where it is */
        for (int i = 1; i < 7; i++)
        {
            const int here = after[320][500 - 40 * i][0] - 20, last = i > 1 ? after[320][540 - 40 * i][0] - 20 : 256;

            assert( here <= last && here <= 230 * (1.0f - keeps) * powf( keeps, i ) + 2 );
            assert( i > 2 || here > 230 * (1.0f - keeps) * powf( keeps, i ) - 8 );
            assert( after[320][500 - 40 * i][2] == 20 );
        }
        assert( after[200][500][0] == 20 );
        /* It is gone, and nothing of it stays. */
        fill( 0, 0, W, H, 20, 20, 20 );
        for (; gone < 200; gone++)
        {
            draw( LOOK_OFF, 1, keeps, framebuffer, W, H );
            if (!memcmp( before, after, sizeof(after) )) break;
        }
        printf( "gl_look: %s trails keep %.0f of 100 at 60 frames a second, and are gone after %d frames\n", look_mode_name( mode ),
                keeps * 100.0f, gone + 1 );
        assert( gone < 40 );
    }
}

/* The program's state and its alpha, in a part of the window. */
static void test_state( void )
{
    static const unsigned int asked[] = { GL_CURRENT_PROGRAM, GL_VERTEX_ARRAY_BINDING, GL_ACTIVE_TEXTURE, GL_READ_FRAMEBUFFER_BINDING,
                                          GL_DRAW_FRAMEBUFFER_BINDING, GL_READ_BUFFER, GL_TEXTURE_BINDING_2D, GL_BLEND, GL_SCISSOR_TEST,
                                          GL_DEPTH_TEST, GL_CULL_FACE, GL_DEPTH_WRITEMASK, GL_BLEND_SRC_RGB };
    int was[13], is, view[4], mask[4];
    unsigned int textures[4];
    char error[400];

    fill( 0, 0, W, H, 200, 100, 50 );
    for (int x = 0; x < W; x += 2) fill( x, 0, 1, H, 20, 30, 60 );
    put();
    glGenTextures( 4, textures );
    for (int i = 3; i >= 0; i--)
    {
        glActiveTexture( GL_TEXTURE0 + i );
        glBindTexture( GL_TEXTURE_2D, textures[i] );
    }
    glActiveTexture( GL_TEXTURE0 + 2 );
    glEnable( GL_BLEND );
    glBlendFunc( GL_ONE, GL_ONE );
    glEnable( GL_SCISSOR_TEST );
    glScissor( 3, 4, 5, 6 );
    glEnable( GL_DEPTH_TEST );
    glViewport( 7, 8, 90, 100 );
    glColorMask( 1, 0, 1, 0 );
    for (int i = 0; i < 13; i++) glGetIntegerv( asked[i], &was[i] );
    assert( gl_look_draw( &f, &g, &look, LOOK_STRONG, 1, 0.5f, 0, 641, 479, error, sizeof(error) ) );
    for (int i = 0; i < 13; i++)
    {
        glGetIntegerv( asked[i], &is );
        assert( is == was[i] );
    }
    glGetIntegerv( GL_VIEWPORT, view );
    assert( view[0] == 7 && view[1] == 8 && view[2] == 90 && view[3] == 100 );
    glGetIntegerv( GL_COLOR_WRITEMASK, mask );
    assert( mask[0] && !mask[1] && mask[2] && !mask[3] );
    for (int i = 0; i < 4; i++)
    {
        glActiveTexture( GL_TEXTURE0 + i );
        glGetIntegerv( GL_TEXTURE_BINDING_2D, &is );
        assert( is == (int)textures[i] );
        glBindTexture( GL_TEXTURE_2D, 0 );
    }
    glActiveTexture( GL_TEXTURE0 );
    glDisable( GL_BLEND );
    glDisable( GL_SCISSOR_TEST );
    glDisable( GL_DEPTH_TEST );
    glColorMask( 1, 1, 1, 1 );
    glViewport( 0, 0, W, H );
    take();
    is = 0;
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++)
        {
            assert( after[y][x][3] == 77 );
            if (x >= 641 || y >= 479) assert( !memcmp( before[y][x], after[y][x], 4 ) );
            else is += !!memcmp( before[y][x], after[y][x], 3 );
        }
    assert( is > 641 * 479 / 2 );
}

/* Sharpening by depth: the left half near, the right one far away, the same
 * stripes in both, over a picture of the surface's size or a smaller one. */
static void test_far( int width, int height, int cleared )
{
    const struct gl_postfx_picture shown = { 0, width, height, 0, 0, W, H };
    const int small = width != W;
    static image plain;
    struct gl_postfx fx;
    struct gl_depth d;
    struct gl_ao_lens lens;
    char error[400];
    int all, near, far;

    memset( &fx, 0, sizeof(fx) );
    memset( &d, 0, sizeof(d) );
    for (int pass = 0; pass < 2; pass++)
    {
        for (int y = 0; y < H; y++)
            for (int x = 0; x < W; x++) fill( x, y, 1, 1, 110 + x / 2 % 2 * 30, 110 + x / 2 % 2 * 30, 110 );
        put();
        glClearDepth( 1.0 );
        glClear( GL_DEPTH_BUFFER_BIT );
        if (!cleared)
        {
            /* A wall 10 near planes away in the left half, one 6000 away in the right. */
            glEnable( GL_SCISSOR_TEST );
            glScissor( 0, 0, width / 2, height );
            glClearDepth( 1.0 - 1.0 / 10.0 );
            glClear( GL_DEPTH_BUFFER_BIT );
            glScissor( width / 2, 0, width - width / 2, height );
            glClearDepth( 1.0 - 1.0 / 6000.0 );
            glClear( GL_DEPTH_BUFFER_BIT );
            glDisable( GL_SCISSOR_TEST );
        }
        if (pass)
        {
            assert( gl_depth_take( &f, &d, W, H, small ? &shown : NULL, NULL, error, sizeof(error) ) );
            assert( d.width == width / 2 && d.height == height / 2 );
            gl_ao_lens_guess( 0, 0, look_far( 0, 0.0f ), width, height, &lens );
            fx.far_depth = d.texture;
            fx.far_depths[0] = lens.scale;
            fx.far_depths[1] = lens.base;
        }
        assert( gl_postfx_apply_scaled( &f, &fx, W, H, small ? &shown : NULL, 0, small, 1.0f, error, sizeof(error) ) );
        assert( !fx.far_depth && !fx.far_failed );
        take();
        if (!pass) memcpy( plain, after, sizeof(after) );
    }
    if (cleared)
    {
        assert( !memcmp( plain, after, sizeof(after) ) );
        return;
    }
    near = far = 0;
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++)
        {
            if (x < W / 2 - 4) near += abs( after[y][x][0] - plain[y][x][0] ) > 1;
            if (x > W / 2 + 4) far += abs( after[y][x][0] - plain[y][x][0] ) > 1;
        }
    all = W * H / 2;
    printf( "gl_look: sharpened by depth, %dx%d: %d of %d near values are others, %d far ones\n", width, height, near, all, far );
    assert( !near && far > all / (small ? 8 : 3) );
    if (!small)
        for (int x = W / 2 + 4; x < W - 4; x++) assert( abs( after[H / 2][x][0] - before[H / 2][x][0] ) <= 1 );
}

static void run( EGLDisplay display )
{
    unsigned int framebuffer, buffer;

    open_gl( display );
    test_clarity( 0 );
    test_trails( 0 );
    /* A framebuffer as the one display mode emulation gives a program. */
    glGenFramebuffers( 1, &framebuffer );
    glBindFramebuffer( GL_FRAMEBUFFER, framebuffer );
    glGenRenderbuffers( 1, &buffer );
    glBindRenderbuffer( GL_RENDERBUFFER, buffer );
    glRenderbufferStorage( GL_RENDERBUFFER, GL_RGBA8, W, H );
    glFramebufferRenderbuffer( GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, buffer );
    test_clarity( framebuffer );
    test_trails( framebuffer );
    glBindFramebuffer( GL_FRAMEBUFFER, 0 );
    test_state();
    test_far( W, H, 0 );
    test_far( W, H, 1 );
    test_far( 800, 600, 0 );
    test_far( 800, 600, 1 );
}

/* Binary PPMs of the window's size or smaller. */
static int pictures( EGLDisplay display, int count, char **argv )
{
    const int clarity = atoi( argv[1] ), trails = atoi( argv[2] );
    const float ms = atof( argv[3] );
    struct look_trail trail = {0};
    int width = 0, height = 0, rgb[3];
    FILE *file;

    open_gl( display );
    for (int i = 4; i < count; i++)
    {
        if (!(file = fopen( argv[i], "rb" )) || fscanf( file, "P6 %d %d 255", &width, &height ) != 2 || width > W || height > H) return 1;
        fgetc( file );
        for (int y = height - 1; y >= 0; y--)
            for (int x = 0; x < width; x++)
            {
                for (int c = 0; c < 3; c++) rgb[c] = fgetc( file );
                fill( x, y, 1, 1, rgb[0], rgb[1], rgb[2] );
            }
        fclose( file );
        draw( clarity, trails > 0, look_trail_keeps( &trail, 1 + (i - 3) * ms * 10000.0f, trails ), 0, width, height );
    }
    if (!(file = fopen( argv[0], "wb" ))) return 1;
    fprintf( file, "P6\n%d %d\n255\n", width, height );
    for (int y = height - 1; y >= 0; y--)
        for (int x = 0; x < width; x++) fwrite( after[y][x], 3, 1, file );
    return fclose( file );
}

int main( int argc, char **argv )
{
    EGLDisplay display;

    setvbuf( stdout, NULL, _IOLBF, 0 );
    (void)gl_ao_draw;       /* which are not for here */
    (void)gl_depth_write;
    (void)gl_bloom_draw;
    display = eglGetPlatformDisplay( EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, NULL );
    if (!display || !eglInitialize( display, NULL, NULL ) || !eglBindAPI( EGL_OPENGL_API ))
    {
        puts( "gl_look: no OpenGL here to try it with" );
        return 0;
    }
    if (argc > 5) return pictures( display, argc - 1, argv + 1 );
    run( display );
    puts( "gl_look: clear, trailing, and sharp where it is near" );
    return 0;
}
