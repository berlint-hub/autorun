/* Bump mapping over an OpenGL program's picture (source/gl_bump.h, source/look.h),
 * over Mesa on the host in a pbuffer of the surfaceless platform. Held is that
 * what is even, black or white stays as it was, that what stands out is lit from
 * the upper left and in the shade on the other side, that no place gets more of
 * it than is meant, that the picture is as bright as before, and that with a
 * depth buffer the edge between two things and what is far away get none.
 *
 *   cc -std=gnu11 -Wall -Wextra -Werror -O1 -g -I source tests/gl_bump.c -lEGL -lGL -lm -o /tmp/gl_bump
 *   /tmp/gl_bump [in.ppm out.ppm mode]       a picture through it, to look at
 *
 * Its state is tests/gl_ao.c's, Vulkan's picture tests/vulkan_framegen.c's
 * ("bump"). Without a GL driver it says so and passes: the host may have none.
 */
#define GL_GLEXT_PROTOTYPES
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GL/gl.h>
#include <GL/glext.h>

#include "gl_bump.h"

#define W 640
#define H 360

typedef unsigned char image[720][1280][4];

static struct gl_postfx_funcs f;
static struct gl_ao_funcs g;
static struct gl_bump bump;
static struct gl_ao ao;
static image before, after;
static float depths[H][W];
static int width = W, height = H;
static unsigned int many;       /* a framebuffer of several samples a pixel, if it is one */

static void *get( const char *name )
{
    return (void *)eglGetProcAddress( name );
}

static void dot( int x, int y, int r, int green, int b )
{
    before[y][x][0] = r;
    before[y][x][1] = green;
    before[y][x][2] = b;
    before[y][x][3] = 77;
}

static void fill( int x, int y, int across, int up, int c )
{
    for (int j = y; j < y + up; j++)
        for (int i = x; i < x + across; i++) dot( i, j, c, c, c );
}

/* A round stone, a little brighter in its middle. */
static void stone( int x, int y, int radius, int more )
{
    for (int j = y - radius; j <= y + radius; j++)
        for (int i = x - radius; i <= x + radius; i++)
        {
            const double away = sqrt( (i - x) * (i - x) + (j - y) * (j - y) ) / radius;

            if (away < 1.0)
                for (int c = 0; c < 3; c++) before[j][i][c] += more * 0.5 * (1.0 + cos( away * M_PI ));
        }
}

static void raise_it( int mode, int quick, int x, int y, int across, int up, const struct gl_ao_lens *lens )
{
    char error[400];
    int taken = 0;

    glBindFramebuffer( GL_FRAMEBUFFER, many );
    glPixelStorei( GL_UNPACK_ROW_LENGTH, 1280 );
    glPixelStorei( GL_PACK_ROW_LENGTH, 1280 );
    glWindowPos2i( 0, 0 );
    glDrawPixels( width, height, GL_RGBA, GL_UNSIGNED_BYTE, before );
    if (lens)
    {
        glPixelStorei( GL_UNPACK_ROW_LENGTH, 0 );
        glEnable( GL_DEPTH_TEST );
        glDepthFunc( GL_ALWAYS );
        glColorMask( 0, 0, 0, 0 );
        glDrawPixels( W, H, GL_DEPTH_COMPONENT, GL_FLOAT, depths );
        glColorMask( 1, 1, 1, 1 );
        glDisable( GL_DEPTH_TEST );
    }
    if (!gl_bump_draw( &f, &g, &bump, &ao, &taken, mode, quick, x, y, across, up, lens, error, sizeof(error) ))
    {
        printf( "gl_bump: %s\n", error );
        abort();
    }
    assert( taken == !!lens && !bump.flat );
    if (many)
    {
        glBindFramebuffer( GL_DRAW_FRAMEBUFFER, 0 );
        glBlitFramebuffer( 0, 0, W, H, 0, 0, W, H, GL_COLOR_BUFFER_BIT, GL_NEAREST );
        glBindFramebuffer( GL_READ_FRAMEBUFFER, 0 );
    }
    glReadPixels( 0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, after );
    assert( !glGetError() );
}

static int added( int x, int y )
{
    return after[y][x][1] - before[y][x][1];
}

static void stones( int quick, int samples )
{
    int last = 0;

    for (int mode = 1; mode < LOOK_COUNT; mode++)
    {
        double all = 0.0, was = 0.0;
        int lit, shade;

        fill( 0, 0, W, H, 90 );
        for (int y = 40; y < H - 30; y += 40)
            for (int x = 40; x < W - 30; x += 40) stone( x, y, 12, 40 );
        raise_it( mode, quick, 0, 0, W, H, NULL );
        /* y goes up: the upper left of one is before it in x and after it in y. */
        lit = added( 200 - 4, 200 + 5 );
        shade = added( 200 + 4, 200 - 5 );
        assert( lit > last && lit > 3 * mode && shade < -3 * mode && abs( lit + shade ) <= 2 + lit / 4 );
        /* Across the light there is no slope to it. */
        assert( abs( added( 200 + 5, 200 + 4 ) ) <= 1 + lit / 4 && abs( added( 200 - 5, 200 - 4 ) ) <= 1 + lit / 4 );
        assert( !added( 220, 220 ) );           /* between them it is even */
        for (int y = 0; y < H; y++)
            for (int x = 0; x < W; x++)
            {
                all += after[y][x][1];
                was += before[y][x][1];
                assert( after[y][x][3] == 77 );
            }
        assert( fabs( all / was - 1.0 ) < 0.005 );
        printf( "gl_bump: %s, %s, %d samples: a stone is lit by %d of 255 and shaded by %d\n", look_mode_name( mode ),
                quick ? "between a program's calls" : "at its frame's end", samples, lit, -shade );
        last = lit;
    }
}

static void edges( void )
{
    /* Letters, and noise of every kind: none gets more than is meant. */
    srand( 5 );
    for (int mode = 1; mode < LOOK_COUNT; mode++)
    {
        const double most = look_bump( mode ) * 0.178;

        fill( 0, 0, W, H, 20 );
        for (int i = 0; i < 40; i++) fill( 20 + 15 * i, 100, 3, 20, 255 );
        for (int y = 200; y < H; y++)
            for (int x = 0; x < W; x++) dot( x, y, rand() & 255, rand() & 255, rand() & 255 );
        raise_it( mode, 1, 0, 0, W, H, NULL );
        for (int y = 0; y < H; y++)
            for (int x = 0; x < W; x++)
                for (int c = 0; c < 3; c++)
                    assert( abs( after[y][x][c] - before[y][x][c] ) <= before[y][x][c] * most + 1.0 );
        /* A letter is as bright as it was, to the eye. */
        assert( abs( added( 21, 110 ) ) < 255 * 0.1 * mode );
    }
}

/* Through a lens with its near plane at 1 and the far one at 4096: a wall near by
 * with another thing before half of it, and a wall ever further away. */
static void depth( void )
{
    const float n = 1.0f, far_plane = 4096.0f;
    const float m[16] = { 1, 0, 0, 0, 0, 1.78f, 0, 0, 0, 0, -(far_plane + n) / (far_plane - n), -1,
                          0, 0, -2 * far_plane * n / (far_plane - n), 0 };
    struct gl_ao_lens lens;
    double near = 0.0, far_off = 0.0, edge = 0.0, slope = 0.0;

#define DEPTH( away ) (far_plane * ((away) - n) / ((away) * (far_plane - n)))
    assert( gl_ao_lens_of( m, 0.0f, 1.0f, &lens ) );
    /* The same pattern all over, steps of light from the upper left. */
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++)
        {
            const int c = 100 + 30 * sin( (x * 0.6 - y * 0.8) * 0.7 );

            dot( x, y, c, c, c );
            /* Of a wall that is seen from the side nearness goes on evenly. */
            depths[y][x] = y < 120 ? DEPTH( x < 320 ? 20.0f : 30.0f ) : y < 240 ? DEPTH( 1.0f / (0.02f + 0.0001f * x) ) : DEPTH( 2000.0f );
        }
    raise_it( LOOK_STRONG, 1, 0, 0, W, H, &lens );
    for (int y = 20; y < 100; y++)
    {
        for (int x = 20; x < 300; x++) near += abs( added( x, y ) ) / (80.0 * 280.0);
        for (int x = 319; x < 321; x++) edge += abs( added( x, y ) ) / (80.0 * 2.0);
        for (int x = 20; x < W - 20; x++)
        {
            slope += abs( added( x, y + 140 ) ) / (80.0 * (W - 40));
            far_off += abs( added( x, y + 250 ) ) / (80.0 * (W - 40));
        }
    }
    printf( "gl_bump: by depth: %.1f of 255 on a wall, %.1f on one seen from the side, %.2f at an edge, %.2f far away\n", near, slope,
            edge, far_off );
    assert( near > 8.0 && fabs( slope / near - 1.0 ) < 0.05 && edge < 0.1 && far_off == 0.0 );
}

static void run( EGLDisplay display, int samples )
{
    static const EGLint attribs[] = { EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8,
                                      EGL_ALPHA_SIZE, 8, EGL_DEPTH_SIZE, 24, EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT, EGL_NONE };
    static const EGLint surface_attribs[] = { EGL_WIDTH, W, EGL_HEIGHT, H, EGL_NONE };
    EGLSurface surface;
    EGLContext context;
    EGLConfig config;
    EGLint count;

    assert( eglChooseConfig( display, attribs, &config, 1, &count ) && count );
    surface = eglCreatePbufferSurface( display, config, surface_attribs );
    context = eglCreateContext( display, config, EGL_NO_CONTEXT, NULL );
    assert( eglMakeCurrent( display, surface, surface, context ) );
    assert( gl_postfx_load( &f, get ) && gl_ao_load( &g, get ) );
    memset( &bump, 0, sizeof(bump) );
    memset( &ao, 0, sizeof(ao) );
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
        stones( 1, samples );
        goto done;
    }
    stones( 1, 0 );
    stones( 0, 0 );
    edges();
    depth();

    /* What is even stays, whatever its colour, and so does what hardly changes; white is no whiter. */
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) dot( x, y, 130, y < 100 ? 0 : 200, 60 );
    fill( 0, 200, W, H - 200, 0 );
    raise_it( LOOK_STRONG, 1, 0, 0, W, H, NULL );
    for (int y = 0; y < H; y++)
        if (abs( y - 100 ) > 4 && abs( y - 200 ) > 4) assert( !memcmp( before[y], after[y], 4 * W ) );
    for (int y = 205; y < H; y++)
        for (int x = 0; x < W; x++) assert( !after[y][x][0] );

    /* In a part of the window the rest is left alone. */
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) fill( x, y, 1, 1, 80 + 40 * ((x / 6 ^ y / 6) & 1) );
    raise_it( LOOK_MEDIUM, 1, 40, 30, 401, 241, NULL );
    assert( added( 41 + 200, 31 + 100 ) || added( 41 + 203, 31 + 100 ) );
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++)
            if (x < 40 || y < 30 || x >= 40 + 401 || y >= 30 + 241) assert( !memcmp( before[y][x], after[y][x], 4 ) );

done:
    eglMakeCurrent( display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT );
    eglDestroyContext( display, context );
    eglDestroySurface( display, surface );
}

/* A binary PPM of 1280 x 720 or smaller. */
static int picture( EGLDisplay display, char **argv )
{
    static const EGLint attribs[] = { EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_ALPHA_SIZE, 8, EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT, EGL_NONE };
    static const EGLint surface_attribs[] = { EGL_WIDTH, 1280, EGL_HEIGHT, 720, EGL_NONE };
    FILE *file = fopen( argv[1], "rb" );
    int rgb[3];
    EGLSurface surface;
    EGLConfig config;
    EGLint count;

    if (!file || fscanf( file, "P6 %d %d 255", &width, &height ) != 2 || width > 1280 || height > 720) return 1;
    fgetc( file );
    for (int y = height - 1; y >= 0; y--)
        for (int x = 0; x < width; x++)
        {
            for (int c = 0; c < 3; c++) rgb[c] = fgetc( file );
            dot( x, y, rgb[0], rgb[1], rgb[2] );
        }
    fclose( file );
    eglChooseConfig( display, attribs, &config, 1, &count );
    surface = eglCreatePbufferSurface( display, config, surface_attribs );
    eglMakeCurrent( display, surface, surface, eglCreateContext( display, config, EGL_NO_CONTEXT, NULL ) );
    if (!gl_postfx_load( &f, get ) || !gl_ao_load( &g, get )) return 1;
    raise_it( atoi( argv[3] ), 1, 0, 0, width, height, NULL );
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
        puts( "gl_bump: no OpenGL here to try it with" );
        return 0;
    }
    if (argc == 4) return picture( display, argv );
    run( display, 0 );
    run( display, 4 );
    puts( "gl_bump: what stands out is lit from the upper left, what is even stays" );
    return 0;
}
