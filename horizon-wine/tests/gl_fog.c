/* Distance fog over an OpenGL program's world (source/gl_fog.h), over Mesa on
 * the host in a pbuffer of the surfaceless platform: striped boards nearer and
 * further off in front of a sky, which is a box round the eye as id's engines
 * draw it, and what becomes of them. Held is that what is near and the sky stay
 * as they are, that there is more of it the further off a board is and none
 * that depends on where on the screen that is, that its colour comes from what
 * is far away, and that black stays black.
 *
 *   cc -std=gnu11 -Wall -Wextra -Werror -O1 -g -I source tests/gl_fog.c -lEGL -lGL -lm -o /tmp/gl_fog
 *
 * Its state is tests/gl_ao.c's. Without a GL driver it says so and passes: the
 * host may have none.
 */
#define GL_GLEXT_PROTOTYPES
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GL/gl.h>
#include <GL/glext.h>

#include "gl_fog.h"

#define W 1280
#define H 720
#define NEAR 4.0        /* id Tech's, in its units */
#define SKY 2300.0f

typedef unsigned char image[H][W][4];

static struct gl_postfx_funcs f;
static struct gl_ao_funcs g;
static struct gl_ao ao;
static struct gl_fog fog;
static image before, after;
static unsigned int many;       /* a framebuffer of several samples a pixel, if it is one */
static float light = 1.0f;      /* the world's */
static double far_plane = 8192;

static void *get( const char *name )
{
    return (void *)eglGetProcAddress( name );
}

static void read_back( image to )
{
    if (many)
    {
        glBindFramebuffer( GL_DRAW_FRAMEBUFFER, 0 );
        glBlitFramebuffer( 0, 0, W, H, 0, 0, W, H, GL_COLOR_BUFFER_BIT, GL_NEAREST );
        glBindFramebuffer( GL_READ_FRAMEBUFFER, 0 );
    }
    glReadPixels( 0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, to );
    if (many) glBindFramebuffer( GL_FRAMEBUFFER, many );
    assert( !glGetError() );
}

/* A face of the box round the eye, striped, as i says which. */
static void sky_face( int i, float r, float green, float b )
{
    const int axis = i / 2, u = (axis + 1) % 3, v = (axis + 2) % 3;

    for (int k = 0; k < 16; k++)
    {
        const float from = SKY * (k / 8.0f - 1.0f), to = SKY * ((k + 1) / 8.0f - 1.0f), dim = k & 1 ? 0.9f : 1.0f;
        float p[3];

        p[axis] = i & 1 ? SKY : -SKY;
        glColor4f( r * dim, green * dim, b * dim, 0.3f );
        p[u] = from; p[v] = -SKY; glVertex3fv( p );
        p[u] = to; glVertex3fv( p );
        p[v] = SKY; glVertex3fv( p );
        p[u] = from; glVertex3fv( p );
    }
}

/* Light and dark stripes, 0.15 of the way to them wide each, so far off. */
static void board( float x, float away )
{
    for (int k = 0; k < 8; k++)
    {
        const float unit = away * 0.03f, left = x * away + (k - 4) * unit, c = light * (k & 1 ? 0.8f : 0.1f);

        glColor4f( c, c, c, 0.3f );
        glVertex3f( left, -0.4f * away, -away );
        glVertex3f( left + unit, -0.4f * away, -away );
        glVertex3f( left + unit, 0.4f * away, -away );
        glVertex3f( left, 0.4f * away, -away );
    }
}

/* Boards of the view at -0.75, -0.25, 0.25 and 0.75, so far away, turned by so many degrees. */
static void draw( const float away[4], float turned, float pitch, int box )
{
    glBindFramebuffer( GL_FRAMEBUFFER, many );
    glViewport( 0, 0, W, H );
    glClearColor( 0.3f * light, 0.4f * light, 0.7f * light, 0.3f );
    glClear( GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT );
    glEnable( GL_DEPTH_TEST );
    glMatrixMode( GL_PROJECTION );
    glLoadIdentity();
    glFrustum( -NEAR, NEAR, -NEAR * H / W, NEAR * H / W, NEAR, far_plane );
    glMatrixMode( GL_MODELVIEW );
    glLoadIdentity();
    glRotatef( pitch, 1, 0, 0 );
    glRotatef( turned, 0, 1, 0 );
    glBegin( GL_QUADS );
    if (box) for (int i = 0; i < 6; i++) sky_face( i, 0.3f * light, 0.4f * light, 0.7f * light );
    for (int i = 0; i < 4; i++) if (away[i] > 0.0f) board( -0.75f + 0.5f * i, away[i] );
    glEnd();
}

static void lay( int mode, int quick, int taken )
{
    struct gl_ao_lens lens;
    float m[16];
    char error[400];

    glGetFloatv( GL_PROJECTION_MATRIX, m );
    assert( gl_ao_lens_of( m, 0.0f, 1.0f, &lens ) );
    if (!gl_fog_draw( &f, &g, &fog, &ao, taken, mode, quick, 0, 0, W, H, &lens, error, sizeof(error) ))
    {
        printf( "gl_fog: %s\n", error );
        abort();
    }
}

/* How much lighter the light stripes are than the dark ones, of what they
 * were, over a square round a place, whose way through the air is the same but
 * for some hundredths; and how light it is there. */
static double contrast( int x, int y, double *middle )
{
    double was[2] = { 0 }, is[2] = { 0 }, all = 0.0;
    int count[2] = { 0 };

    for (int j = -8; j < 8; j++)
        for (int i = -40; i < 40; i++)
        {
            const int bright = before[y + j][x + i][1] > 115 * light;

            count[bright]++;
            was[bright] += before[y + j][x + i][1];
            is[bright] += after[y + j][x + i][1];
            all += after[y + j][x + i][1];
        }
    assert( count[0] > 200 && count[1] > 200 );
    if (middle) *middle = all / 1280.0;
    return (is[1] / count[1] - is[0] / count[0]) / (was[1] / count[1] - was[0] / count[0]);
}

/* Where the middle of a board is, as x from the view's middle to its edge. */
static int column( float x )
{
    return (int)((x + 1.0f) * 0.5f * W);
}

static void run( EGLDisplay display, int depth, int samples )
{
    const EGLint config_attribs[] = { EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8,
                                      EGL_ALPHA_SIZE, 8, EGL_DEPTH_SIZE, depth, EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT, EGL_NONE };
    static const EGLint surface_attribs[] = { EGL_WIDTH, W, EGL_HEIGHT, H, EGL_NONE };
    static const float boards[4] = { 40, 400, 1000, 1700 }, none[4] = { 0 };
    static image again;
    EGLConfig configs[256], config = NULL;
    EGLint count = 0, has, i;
    EGLSurface surface;
    EGLContext context;
    double last[4] = { 2, 2, 2, 2 };

    eglChooseConfig( display, config_attribs, configs, 256, &count );
    for (i = 0; i < count && !config; i++)
        if (eglGetConfigAttrib( display, configs[i], EGL_DEPTH_SIZE, &has ) && has == depth) config = configs[i];
    if (!config)
    {
        printf( "gl_fog: no window with %d bits of depth here\n", depth );
        return;
    }
    surface = eglCreatePbufferSurface( display, config, surface_attribs );
    context = eglCreateContext( display, config, EGL_NO_CONTEXT, NULL );
    assert( eglMakeCurrent( display, surface, surface, context ) );
    assert( gl_postfx_load( &f, get ) && gl_ao_load( &g, get ) );
    glPixelStorei( GL_PACK_ALIGNMENT, 1 );
    memset( &ao, 0, sizeof(ao) );
    memset( &fog, 0, sizeof(fog) );
    many = 0;
    if (samples)
    {
        unsigned int buffers[2];

        glGenFramebuffers( 1, &many );
        glBindFramebuffer( GL_FRAMEBUFFER, many );
        glGenRenderbuffers( 2, buffers );
        glBindRenderbuffer( GL_RENDERBUFFER, buffers[0] );
        glRenderbufferStorageMultisample( GL_RENDERBUFFER, samples, GL_RGBA8, W, H );
        glFramebufferRenderbuffer( GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, buffers[0] );
        glBindRenderbuffer( GL_RENDERBUFFER, buffers[1] );
        glRenderbufferStorageMultisample( GL_RENDERBUFFER, samples, GL_DEPTH24_STENCIL8, W, H );
        glFramebufferRenderbuffer( GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, buffers[1] );
        assert( glCheckFramebufferStatus( GL_FRAMEBUFFER ) == GL_FRAMEBUFFER_COMPLETE );
    }

    for (int mode = GL_FOG_LIGHT; mode < GL_FOG_COUNT; mode++)
    {
        double kept[4];

        draw( boards, 0, 0, 1 );
        read_back( before );
        lay( mode, 1, 0 );
        read_back( after );
        for (i = 0; i < 4; i++) kept[i] = contrast( column( -0.75f + 0.5f * i ), H / 2, NULL );
        printf( "gl_fog: %s, %d bits of depth, %d samples: of their contrast boards 10, 100, 250 and 425 near planes off keep "
                "%.2f %.2f %.2f %.2f\n", gl_fog_mode_name( mode ), depth, samples, kept[0], kept[1], kept[2], kept[3] );
        assert( kept[0] > 0.98 && kept[1] < 0.98 && kept[2] < kept[1] - 0.02 && kept[3] < kept[2] - 0.02 && kept[3] > 0.2 );
        for (i = 1; i < 4; i++) assert( kept[i] < last[i] - 0.02 );
        memcpy( last, kept, sizeof(last) );
        for (int y = 0; y < H; y++)
            for (int x = 0; x < W; x++)
            {
                assert( after[y][x][3] == before[y][x][3] );
                /* over the boards, clear of their edges, is the sky */
                if (y > H / 2 + 280 || y < H / 2 - 280) assert( !memcmp( after[y][x], before[y][x], 4 ) );
            }
        /* A frame later, with the depth that was taken for something else, and by an
         * array's draw, it is the same. */
        for (int k = 0; k < 2; k++)
        {
            draw( boards, 0, 0, 1 );
            lay( mode, !k, !k );
            read_back( again );
            for (int y = 0; y < H; y++)
                for (int x = 0; x < W; x++)
                    for (int c = 0; c < 3; c++) assert( abs( again[y][x][c] - after[y][x][c] ) <= 2 );
        }
    }

    /* The box has none wherever the eye looks, but a trace in some pixels of
     * its corners, where three of its planes meet. */
    if (depth > 16 && !samples)
        for (float turn = 0; turn < 90; turn += 15)
        {
            int count = 0;

            draw( none, turn, 25, 1 );
            read_back( before );
            lay( GL_FOG_STRONG, 1, 0 );
            read_back( after );
            for (int y = 0; y < H; y++)
                for (int x = 0; x < W; x++)
                {
                    const int more = abs( after[y][x][2] - before[y][x][2] );

                    count += more > 0;
                    if (more > 10) printf( "gl_fog: turned by %.0f the sky at %d,%d is %d lighter\n", turn, x, y, more );
                    assert( more <= 10 );
                }
            assert( count < 100 );
        }

    /* Nor has a sky that is not drawn at all, however near the view's end. */
    far_plane = 1300;
    draw( (const float[4]){ 40, 400, 1000, 0 }, 0, 0, 0 );
    read_back( before );
    lay( GL_FOG_STRONG, 1, 0 );
    read_back( after );
    for (int y = 0; y < H; y++)
        for (int x = column( 0.5f ); x < W; x++) assert( !memcmp( after[y][x], before[y][x], 4 ) );
    assert( contrast( column( 0.25f ), H / 2, NULL ) < 0.7 );
    far_plane = 8192;

    /* Turning the eye does not change how much of it there is before a board. */
    {
        static const float one[4] = { 0, 1200, 0, 0 };
        double least = 2.0, most = 0.0;

        for (float turn = -45; turn <= 20; turn += 13)
        {
            const float at = tanf( atanf( -0.25f ) - turn * 0.01745329f );
            double here;

            draw( one, turn, 0, 1 );
            read_back( before );
            lay( GL_FOG_STRONG, 1, 0 );
            read_back( after );
            here = contrast( column( at ), H / 2, NULL );
            least = here < least ? here : least;
            most = here > most ? here : most;
        }
        printf( "gl_fog: a board keeps %.3f to %.3f of its contrast as the eye turns\n", least, most );
        assert( most - least < (depth > 16 ? 0.02 : 0.05) && most < 0.7 );
    }

    /* The colour is the far things': it follows them, slowly, and none comes
     * out of the dark. */
    {
        double first = 0.0, now = 0.0;

        draw( boards, 0, 0, 1 );
        for (i = 0; i < 90; i++) lay( GL_FOG_STRONG, 1, i > 0 );
        light = 0.2f;
        for (i = 0; i < 90; i++)
        {
            draw( boards, 0, 0, 1 );
            read_back( before );
            lay( GL_FOG_STRONG, 1, 0 );
            read_back( after );
            contrast( column( 0.75f ), H / 2, &now );
            if (!i) first = now;
        }
        printf( "gl_fog: when the light goes out the far board is %.0f of 255, and %.0f when the air has followed\n", first, now );
        assert( first > now + 20.0 && now < 40.0 );
        light = 0.0f;
        for (i = 0; i < 200; i++)
        {
            draw( boards, 0, 0, 1 );
            lay( GL_FOG_STRONG, 1, 0 );
        }
        read_back( after );
        for (int y = 0; y < H; y++)
            for (int x = 0; x < W; x++) assert( !after[y][x][0] && !after[y][x][1] && !after[y][x][2] );
        light = 1.0f;
    }
    assert( !glGetError() );
    eglMakeCurrent( display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT );
    eglDestroyContext( display, context );
    eglDestroySurface( display, surface );
}

int main( void )
{
    EGLDisplay display = eglGetPlatformDisplay( EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, NULL );

    if (display == EGL_NO_DISPLAY || !eglInitialize( display, NULL, NULL ) || !eglBindAPI( EGL_OPENGL_API ))
    {
        puts( "gl_fog: no OpenGL here, nothing tested" );
        return 0;
    }
    (void)gl_ao_draw;           /* which are not for here */
    (void)gl_depth_write;
    (void)gl_depth_take;
    run( display, 24, 0 );
    run( display, 24, 4 );
    run( display, 16, 0 );
    eglTerminate( display );
    puts( "gl_fog: what is near and the sky stay as they are, black stays black, and further off there is more of it" );
    return 0;
}
