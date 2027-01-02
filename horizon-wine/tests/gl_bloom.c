/* Bloom over an OpenGL program's picture (source/gl_bloom.h), over Mesa on the
 * host in a pbuffer of the surfaceless platform: lamps in the dark, a grey room
 * and a day, and what becomes of them. Held is that black stays black and what
 * is not bright as it was, that the glow has its lamp's colour, falls away
 * evenly and is not cut off, that it does not flicker as a lamp moves by single
 * pixels and that daylight does not turn to fog.
 *
 *   cc -std=gnu11 -Wall -Wextra -Werror -O1 -g -I source tests/gl_bloom.c -lEGL -lGL -lm -o /tmp/gl_bloom
 *   /tmp/gl_bloom [in.ppm out.ppm mode]      a picture through it, to look at
 *
 * Its state is tests/gl_ao.c's, Vulkan's picture tests/vulkan_framegen.c's
 * ("bloom"). Without a GL driver it says so and passes: the host may have none.
 */
#define GL_GLEXT_PROTOTYPES
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GL/gl.h>
#include <GL/glext.h>

#include "gl_bloom.h"

#define W 1280
#define H 720

typedef unsigned char image[H][W][4];

static struct gl_postfx_funcs f;
static struct gl_ao_funcs g;
static struct gl_bloom bloom;
static image before, after;
static unsigned int many;       /* a framebuffer of several samples a pixel, if it is one */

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

static void shine( int mode, int quick, int x, int y, int width, int height )
{
    char error[400];

    glBindFramebuffer( GL_FRAMEBUFFER, many );
    glWindowPos2i( 0, 0 );
    glDrawPixels( W, H, GL_RGBA, GL_UNSIGNED_BYTE, before );
    if (!gl_bloom_draw( &f, &g, &bloom, mode, quick, x, y, width, height, error, sizeof(error) ))
    {
        printf( "gl_bloom: %s\n", error );
        abort();
    }
    if (many)
    {
        glBindFramebuffer( GL_DRAW_FRAMEBUFFER, 0 );
        glBlitFramebuffer( 0, 0, W, H, 0, 0, W, H, GL_COLOR_BUFFER_BIT, GL_NEAREST );
        glBindFramebuffer( GL_READ_FRAMEBUFFER, 0 );
    }
    glReadPixels( 0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, after );
    assert( !glGetError() );
}

static int added( int x, int y, int c )
{
    return after[y][x][c] - before[y][x][c];
}

/* The mean over a small square, which has no more of the noise. */
static double glow( int x, int y, int c )
{
    int all = 0;

    for (int j = -4; j < 4; j++)
        for (int i = -4; i < 4; i++) all += added( x + i, y + j, c );
    return all / 64.0;
}

static void lamps( int mode, int quick, int samples )
{
    double last = 256.0, near, up, down, left;

    /* A white lamp in the dark, and far from it a red one. */
    fill( 0, 0, W, H, 0, 0, 0 );
    fill( 300, 340, 40, 40, 255, 255, 255 );
    fill( 1000, 340, 40, 40, 255, 20, 20 );
    shine( mode, quick, 0, 0, W, H );
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++)
        {
            assert( after[y][x][3] == 77 );
            for (int c = 0; c < 3; c++) assert( added( x, y, c ) >= 0 );
            if (abs( x - 320 ) > 260 && abs( x - 1020 ) > 220) assert( !after[y][x][0] );
        }
    near = glow( 350, 360, 0 );
    for (int x = 346; x < 500; x += 6)
    {
        const double here = glow( x, 360, 0 );

        assert( here <= last + 0.2 && last - here < (last > 255.0 ? 256.0 : 0.35 * near + 1.0) );
        assert( fabs( here - glow( x, 360, 1 ) ) < 0.3 && fabs( here - glow( x, 360, 2 ) ) < 0.3 );
        last = here;
    }
    /* As far to each side of it. */
    up = glow( 320, 400, 0 );
    down = glow( 320, 320, 0 );
    left = glow( 280, 360, 0 );
    assert( fabs( up - down ) < 0.05 * up && fabs( up - left ) < 0.05 * up );
    assert( glow( 1050, 360, 0 ) > 0.6 * near && glow( 1050, 360, 1 ) < 0.12 * near );
    printf( "gl_bloom: %s, %s, %d samples: beside a lamp %.1f of 255, 60 pixels off %.1f, 120 off %.1f\n", gl_bloom_mode_name( mode ),
            quick ? "between a program's calls" : "at its frame's end", samples, near, glow( 400, 360, 0 ), glow( 460, 360, 0 ) );
    assert( near > 8.0 * mode && near < 153.0 );
}

static double mean( void )
{
    double all = 0.0;

    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) all += added( x, y, 1 );
    return all / (W * H);
}

static void run( EGLDisplay display, int samples )
{
    static const EGLint attribs[] = { EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8,
                                      EGL_ALPHA_SIZE, 8, EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT, EGL_NONE };
    static const EGLint surface_attribs[] = { EGL_WIDTH, W, EGL_HEIGHT, H, EGL_NONE };
    double least = 1e9, most = 0.0, day[4];
    EGLSurface surface;
    EGLContext context;
    EGLConfig config;
    EGLint count;

    assert( eglChooseConfig( display, attribs, &config, 1, &count ) && count );
    surface = eglCreatePbufferSurface( display, config, surface_attribs );
    context = eglCreateContext( display, config, EGL_NO_CONTEXT, NULL );
    assert( eglMakeCurrent( display, surface, surface, context ) );
    assert( gl_postfx_load( &f, get ) && gl_ao_load( &g, get ) );
    memset( &bloom, 0, sizeof(bloom) );
    many = 0;
    if (samples)
    {
        unsigned int buffer;

        glGenFramebuffers( 1, &many );
        glBindFramebuffer( GL_FRAMEBUFFER, many );
        glGenRenderbuffers( 1, &buffer );
        glBindRenderbuffer( GL_RENDERBUFFER, buffer );
        glRenderbufferStorageMultisample( GL_RENDERBUFFER, samples, GL_RGBA8, W, H );
        glFramebufferRenderbuffer( GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, buffer );
        assert( glCheckFramebufferStatus( GL_FRAMEBUFFER ) == GL_FRAMEBUFFER_COMPLETE );
        for (int mode = 1; mode < GL_BLOOM_COUNT; mode++) lamps( mode, mode & 1, samples );
        goto done;
    }

    /* Nothing bright: not one value is another. */
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) fill( x, y, 1, 1, x * 114 / W, y * 114 / H, (x ^ y) % 115 );
    for (int mode = 1; mode < GL_BLOOM_COUNT; mode++)
    {
        shine( mode, mode & 1, 0, 0, W, H );
        assert( !memcmp( before, after, sizeof(after) ) );
    }
    for (int mode = 1; mode < GL_BLOOM_COUNT; mode++)
    {
        lamps( mode, 0, 0 );
        lamps( mode, 1, 0 );
    }

    /* A lamp of eight pixels that moves by single ones. */
    for (int i = 0; i < 9; i++)
    {
        double all = 0.0;

        fill( 0, 0, W, H, 0, 0, 0 );
        fill( 600 + i, 300 + i / 2, 8, 8, 255, 255, 255 );
        shine( GL_BLOOM_STRONG, 1, 0, 0, W, H );
        for (int y = 200; y < 400; y++)
            for (int x = 500; x < 700; x++) all += added( x, y, 0 );
        least = fmin( least, all );
        most = fmax( most, all );
    }
    printf( "gl_bloom: a lamp of eight pixels gives %.0f to %.0f as it moves\n", least, most );
    assert( least > 0.0 && most < 1.35 * least );

    /* A white wall in half of the picture, and a day: a road as bright as sand. */
    fill( 0, 0, W, H, 60, 60, 60 );
    fill( 0, 0, W / 2, H, 255, 255, 255 );
    shine( GL_BLOOM_STRONG, 1, 0, 0, W, H );
    assert( added( W - 40, H / 2, 0 ) < 12 );
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++)
        {
            const int c = 150 + ((x / 8 ^ y / 8) & 1) * 50;

            fill( x, y, 1, 1, c, c, c );
        }
    for (int mode = 1; mode < GL_BLOOM_COUNT; mode++)
    {
        shine( mode, 1, 0, 0, W, H );
        day[mode] = mean();
    }
    printf( "gl_bloom: a day is brighter by %.1f, %.1f and %.1f of 255\n", day[1], day[2], day[3] );
    assert( day[1] < 10.0 && day[2] < 18.0 && day[3] < 28.0 );

    /* In a part of the window the rest is left alone. */
    fill( 0, 0, W, H, 255, 255, 255 );
    fill( 80, 60, 961, 541, 10, 10, 10 );
    fill( 300, 200, 60, 60, 255, 255, 200 );
    shine( GL_BLOOM_MEDIUM, 1, 80, 60, 961, 541 );
    assert( added( 380, 230, 0 ) > 10 && added( 900, 500, 0 ) == 0 );
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++)
            if (x < 80 || y < 60 || x >= 80 + 961 || y >= 60 + 541) assert( !memcmp( before[y][x], after[y][x], 4 ) );

done:
    eglMakeCurrent( display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT );
    eglDestroyContext( display, context );
    eglDestroySurface( display, surface );
}

/* A binary PPM of the window's size or smaller. */
static int picture( EGLDisplay display, char **argv )
{
    static const EGLint attribs[] = { EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_ALPHA_SIZE, 8, EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT, EGL_NONE };
    static const EGLint surface_attribs[] = { EGL_WIDTH, W, EGL_HEIGHT, H, EGL_NONE };
    FILE *file = fopen( argv[1], "rb" );
    int width, height, rgb[3];
    EGLSurface surface;
    EGLConfig config;
    EGLint count;

    if (!file || fscanf( file, "P6 %d %d 255", &width, &height ) != 2 || width > W || height > H) return 1;
    fgetc( file );
    for (int y = height - 1; y >= 0; y--)
        for (int x = 0; x < width; x++)
        {
            for (int c = 0; c < 3; c++) rgb[c] = fgetc( file );
            fill( x, y, 1, 1, rgb[0], rgb[1], rgb[2] );
        }
    fclose( file );
    eglChooseConfig( display, attribs, &config, 1, &count );
    surface = eglCreatePbufferSurface( display, config, surface_attribs );
    eglMakeCurrent( display, surface, surface, eglCreateContext( display, config, EGL_NO_CONTEXT, NULL ) );
    if (!gl_postfx_load( &f, get ) || !gl_ao_load( &g, get )) return 1;
    shine( atoi( argv[3] ), 1, 0, 0, width, height );
    if (!(file = fopen( argv[2], "wb" ))) return 1;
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
    (void)gl_depth_take;
    display = eglGetPlatformDisplay( EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, NULL );
    if (!display || !eglInitialize( display, NULL, NULL ) || !eglBindAPI( EGL_OPENGL_API ))
    {
        puts( "gl_bloom: no OpenGL here to try it with" );
        return 0;
    }
    if (argc == 4) return picture( display, argv );
    run( display, 0 );
    run( display, 4 );
    puts( "gl_bloom: what is bright shines, black stays black" );
    return 0;
}
