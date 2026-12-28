/* A 4:3 OpenGL program widened to 16:9 (source/gl_widescreen.h), run over
 * Mesa on the host as opengl32 runs it: the calls of a Quake II like program
 * through the hooks, and the pixels they give. Run by
 * tests/check_gl_widescreen.py.
 *
 *   cc -std=gnu11 -Wall -Wextra -Werror -O1 -g tests/gl_widescreen.c -lEGL -lGL -lm -o /tmp/gl_widescreen
 *
 * Without a GL driver the arithmetic is checked alone, and it says so.
 */
#define GL_GLEXT_PROTOTYPES
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GL/gl.h>
#include <GL/glext.h>

#define GL_WIDE_ARITHMETIC_ONLY
#include "../source/gl_widescreen.h"
#undef GL_WIDE_ARITHMETIC_ONLY

static struct gl_wide state;
#define GL_WIDE_STATE() (&state)
#define GL_WIDE_CALL( f ) gl ## f
#include "../source/gl_widescreen.h"

/* All that go into a program's table. */
#define X( f ) (void *)gl_wide_ ## f,
static void *const hooks[] = { GL_WIDE_HOOKS( X ) };
#undef X

#define W 960
#define H 720
#define K (4.0f / 3.0f)
#define SIDE 120    /* of the picture, at each side of its middle 4:3 */

static unsigned char pixels[H][W][4];

/* The program's viewport as unix_wgl.c puts it. */
static void viewport( int x, int y, int w, int h )
{
    gl_wide_viewport( state.k, state.width, &x, &w );
    glViewport( x, y, w, h );
}

static void shown( void )
{
    assert( !glGetError() );
    glReadPixels( 0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, pixels );
}

/* The first and last column of row y where channel c is lit; -1 for none. */
static void lit( int y, int c, int *first, int *last )
{
    *first = *last = -1;
    for (int x = 0; x < W; x++)
        if (pixels[y][x][c] > 128) { if (*first < 0) *first = x; *last = x; }
}

static void lit_is( const char *what, int y, int c, int first, int last )
{
    int a, b;

    lit( y, c, &a, &b );
    if (abs( a - first ) > 1 || abs( b - last ) > 1)
    {
        fprintf( stderr, "%s: columns %d to %d, wanted %d to %d\n", what, a, b, first, last );
        exit( 1 );
    }
}

/* Quake II's: R_SetupGL and R_SetGL2D, with 90 degrees across. */
static void world( int x, int y, int w, int h )
{
    viewport( x, y, w, h );
    gl_wide_MatrixMode( GL_PROJECTION );
    gl_wide_LoadIdentity();
    gl_wide_Frustum( -4.0, 4.0, -4.0 * h / w, 4.0 * h / w, 4.0, 4096.0 );
    gl_wide_MatrixMode( GL_MODELVIEW );
    gl_wide_LoadIdentity();
}

static void flat( void )
{
    viewport( 0, 0, W, H );
    gl_wide_MatrixMode( GL_PROJECTION );
    gl_wide_LoadIdentity();
    gl_wide_Ortho( 0, W, H, 0, -99999, 99999 );
    gl_wide_MatrixMode( GL_MODELVIEW );
    gl_wide_LoadIdentity();
}

/* A square 100 away, at x and of half size r in the world's units. */
static void square( float x, float r )
{
    glBegin( GL_QUADS );
    glVertex3f( x - r, -r, -100 );
    glVertex3f( x + r, -r, -100 );
    glVertex3f( x + r, r, -100 );
    glVertex3f( x - r, r, -100 );
    glEnd();
}

static void rectangle( float x, float y, float w, float h, int textured )
{
    gl_wide_Begin( GL_QUADS );
    if (textured) gl_wide_TexCoord2f( 0, 0 );
    gl_wide_Vertex2f( x, y );
    if (textured) gl_wide_TexCoord2f( 1, 0 );
    gl_wide_Vertex2f( x + w, y );
    if (textured) gl_wide_TexCoord2f( 1, 1 );
    gl_wide_Vertex2f( x + w, y + h );
    if (textured) gl_wide_TexCoord2f( 0, 1 );
    gl_wide_Vertex2f( x, y + h );
    gl_wide_End();
}

static void clear( void )
{
    glClearColor( 0, 0, 0, 1 );
    glClear( GL_COLOR_BUFFER_BIT );
}

static void arithmetic( void )
{
    int x, w;

    assert( fabsf( gl_wide_factor( 960, 720, 1280, 720 ) - K ) < 1e-5 );
    assert( fabsf( gl_wide_factor( 1280, 960, 1280, 720 ) - K ) < 1e-5 );
    assert( fabsf( gl_wide_factor( 1280, 1024, 1920, 1080 ) - 1.4222f ) < 1e-3 );
    /* Already as wide, shown with bars, taller than wide, too small. */
    assert( !gl_wide_factor( 1280, 720, 1280, 720 ) && !gl_wide_factor( 854, 480, 1280, 720 ) );
    assert( !gl_wide_factor( 960, 720, 960, 720 ) && !gl_wide_factor( 640, 480, 720, 720 ) );
    assert( !gl_wide_factor( 256, 192, 1280, 720 ) && !gl_wide_factor( 640, 480, 0, 0 ) );

    x = 0, w = W; gl_wide_viewport( K, W, &x, &w ); assert( x == 0 && w == W );
    x = 0, w = W; gl_wide_viewport( 0, W, &x, &w ); assert( x == 0 && w == W );
    /* A small one's middle: 240 from the middle, now 180. */
    x = 180, w = 120; gl_wide_viewport( K, W, &x, &w ); assert( x == 240 && w == 120 );
    x = 0, w = W; gl_wide_scissor( K, W, &x, &w ); assert( x == 0 && w == W );
    x = 100, w = 200; gl_wide_scissor( K, W, &x, &w ); assert( x == 195 && w == 150 );
    x = 0, w = 480; gl_wide_scissor( K, W, &x, &w ); assert( x == 0 && w == 480 );
    x = 480, w = 480; gl_wide_scissor( K, W, &x, &w ); assert( x == 480 && w == 480 );
    x = 10, w = 0; gl_wide_scissor( K, W, &x, &w ); assert( w == 0 );
    assert( gl_wide_side( K, W ) == SIDE && gl_wide_side( 0, W ) == 0 );
}

int main( void )
{
    static const EGLint config_attribs[] = { EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT,
                                             EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8, EGL_NONE };
    static const EGLint surface_attribs[] = { EGL_WIDTH, W, EGL_HEIGHT, H, EGL_NONE };
    static const GLfloat own[16] = { 2, 0, 0, 0,  0, 3, 0, 0,  0.5f, 0, 1, 0,  0.25f, 0, 0, 1 };
    static const GLfloat own_turned[16] = { 2, 0, 0.5f, 0.25f,  0, 3, 0, 0,  0, 0, 1, 0,  0, 0, 0, 1 };
    GLfloat m[16];
    GLdouble d[16];
    GLint mode, box[4];
    EGLDisplay display;
    EGLSurface surface;
    EGLContext context;
    EGLConfig config;
    EGLint count = 0;

    for (unsigned int i = 0; i < sizeof(hooks) / sizeof(hooks[0]); i++) assert( hooks[i] );
    arithmetic();
    display = eglGetPlatformDisplay( EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, NULL );
    if (!display || !eglInitialize( display, NULL, NULL ) || !eglBindAPI( EGL_OPENGL_API ) ||
        !eglChooseConfig( display, config_attribs, &config, 1, &count ) || !count)
    {
        puts( "gl_widescreen: the arithmetic passed; no GL driver here for the rest" );
        return 0;
    }
    surface = eglCreatePbufferSurface( display, config, surface_attribs );
    context = eglCreateContext( display, config, EGL_NO_CONTEXT, NULL );
    assert( eglMakeCurrent( display, surface, surface, context ) );

    /* Not widened, the hooks change nothing: a square at the edge of 90
     * degrees is cut there, one further out is not seen. */
    clear();
    world( 0, 0, W, H );
    glColor3f( 1, 0, 0 );
    square( 0, 25 );
    glColor3f( 0, 1, 0 );
    square( 120, 5 );
    shown();
    lit_is( "4:3, middle", H / 2, 0, 360, 599 );
    lit_is( "4:3, outside", H / 2, 1, -1, -1 );

    /* Widened while a projection is loaded: that one is widened too. */
    gl_wide_set( &state, K, W );
    glGetIntegerv( GL_MATRIX_MODE, &mode );
    assert( mode == GL_MODELVIEW && state.k == K );
    for (int again = 0; again < 2; again++)
    {
        clear();
        if (again) world( 0, 0, W, H );
        glColor3f( 1, 0, 0 );
        square( 0, 25 );
        glColor3f( 0, 1, 0 );
        square( 120, 5 );
        glColor3f( 0, 0, 1 );
        square( -120, 5 );
        shown();
        /* 180 wide and 240 high here is a square when shown 4/3 as wide, and
         * what is 50.2 degrees to the side is in the picture. */
        lit_is( "16:9, middle", H / 2, 0, 390, 569 );
        lit_is( "16:9, right", H / 2, 1, 480 + 414, 480 + 449 );
        lit_is( "16:9, left", H / 2, 2, 480 - 450, 480 - 415 );
        assert( pixels[H / 2 - 118][480][0] > 128 && pixels[H / 2 - 122][480][0] < 128 );
    }

    /* 2D over it: a menu's picture as wide as the program's is its middle
     * 4:3; one in its corner is in the corner of that. */
    clear();
    flat();
    glColor3f( 1, 0, 0 );
    rectangle( 0, 0, W, 100, 1 );
    glColor3f( 0, 1, 0 );
    rectangle( 0, 200, 96, 96, 1 );
    /* A plain one from edge to edge goes on to the screen's; one inside, and a
     * plain one after a picture in the same place, are told apart. */
    glColor3f( 0, 0, 1 );
    rectangle( 0, 400, W, 100, 0 );
    glColor3f( 1, 1, 0 );
    rectangle( 96, 600, 96, 50, 0 );
    shown();
    lit_is( "a menu's picture", H - 50, 0, SIDE, W - SIDE - 1 );
    lit_is( "a corner's", H - 250, 1, SIDE, SIDE + 71 );
    lit_is( "a fade", H - 450, 2, 0, W - 1 );
    lit_is( "a plain part", H - 625, 0, SIDE + 72, SIDE + 143 );

    /* However the corners are given. */
    for (int how = 0; how < 7; how++)
    {
        static const GLfloat zero[2];
        const GLfloat corners[4][2] = { { 0, 0 }, { W, 0 }, { W, 100 }, { 0, 100 } };

        clear();
        flat();
        gl_wide_Begin( GL_QUADS );
        for (int i = 0; i < 4; i++)
        {
            const GLfloat *v = corners[i];

            if (how == 4) gl_wide_TexCoord2d( 0, 0 );
            if (how == 5) gl_wide_TexCoord2i( 0, 0 );
            if (how == 6) gl_wide_TexCoord2fv( zero );
            if (how == 1) gl_wide_Vertex2d( v[0], v[1] );
            else if (how == 2) gl_wide_Vertex2i( v[0], v[1] );
            else if (how == 3) gl_wide_Vertex2fv( v );
            else gl_wide_Vertex2f( v[0], v[1] );
        }
        gl_wide_End();
        shown();
        lit_is( "a corner's kind", H - 50, 0, how < 4 ? 0 : SIDE, how < 4 ? W - 1 : W - SIDE - 1 );
    }
    gl_wide_MatrixMode( GL_PROJECTION );
    glPushMatrix();
    gl_wide_PopMatrix();
    assert( !state.ortho );

    /* 3D after 2D has no edges to move; a character in a menu, 240 x 240 at
     * 600,240 of the program's, is where the menu is and in its shape. */
    clear();
    world( 600, 240, 240, 240 );
    assert( !state.ortho );
    glColor3f( 1, 0, 0 );
    square( 0, 50 );
    shown();
    lit_is( "a character", 360, 0, 480 + 180 - 45, 480 + 180 + 44 );

    /* The program's own matrix is what it is told, whole and turned, and one
     * it takes and puts back stays. */
    gl_wide_MatrixMode( GL_PROJECTION );
    gl_wide_LoadMatrixf( own );
    gl_wide_GetFloatv( GL_PROJECTION_MATRIX, m );
    for (int i = 0; i < 16; i++) assert( fabsf( m[i] - own[i] ) < 1e-5 );
    glGetFloatv( GL_PROJECTION_MATRIX, m );
    assert( fabsf( m[0] - 1.5f ) < 1e-5 && m[5] == 3 && fabsf( m[8] - 0.375f ) < 1e-5 && fabsf( m[12] - 0.1875f ) < 1e-5 );
    gl_wide_LoadTransposeMatrixf( own_turned );
    gl_wide_GetDoublev( GL_PROJECTION_MATRIX, d );
    for (int i = 0; i < 16; i++) assert( fabs( d[i] - own[i] ) < 1e-5 );
    gl_wide_GetDoublev( GL_TRANSPOSE_PROJECTION_MATRIX, d );
    for (int i = 0; i < 16; i++) assert( fabs( d[i] - own_turned[i] ) < 1e-5 );
    gl_wide_LoadTransposeMatrixd( d );
    gl_wide_GetDoublev( GL_PROJECTION_MATRIX, d );
    gl_wide_LoadMatrixd( d );
    gl_wide_GetFloatv( GL_PROJECTION_MATRIX, m );
    for (int i = 0; i < 16; i++) assert( fabsf( m[i] - own[i] ) < 1e-5 );

    /* The modelview is left alone, also when only the attribute stack knows
     * that it is the one. */
    gl_wide_MatrixMode( GL_MODELVIEW );
    gl_wide_LoadMatrixf( own );
    glGetFloatv( GL_MODELVIEW_MATRIX, m );
    for (int i = 0; i < 16; i++) assert( m[i] == own[i] );
    glPushAttrib( GL_TRANSFORM_BIT );
    gl_wide_MatrixMode( GL_PROJECTION );
    gl_wide_PopAttrib();
    gl_wide_LoadIdentity();
    glGetFloatv( GL_MODELVIEW_MATRIX, m );
    assert( m[0] == 1.0f );

    /* The sides of the next frame are black, the middle is as it was, and so
     * is what the program set. */
    glClearColor( 0, 1, 0, 1 );
    glClear( GL_COLOR_BUFFER_BIT );
    glColorMask( 0, 1, 0, 1 );
    glScissor( 1, 2, 3, 4 );
    gl_wide_clear_sides( &state, W, H );
    glGetIntegerv( GL_SCISSOR_BOX, box );
    assert( !glIsEnabled( GL_SCISSOR_TEST ) && box[0] == 1 && box[1] == 2 && box[2] == 3 && box[3] == 4 );
    glGetFloatv( GL_COLOR_CLEAR_VALUE, m );
    assert( m[0] == 0 && m[1] == 1 );
    glColorMask( 1, 1, 1, 1 );
    shown();
    lit_is( "the middle kept", 0, 1, SIDE, W - SIDE - 1 );
    lit_is( "the middle kept", H - 1, 1, SIDE, W - SIDE - 1 );

    /* And off again: a framebuffer of the program's own, its 4:3. */
    world( 0, 0, W, H );
    gl_wide_set( &state, 0, W );
    clear();
    viewport( 0, 0, W, H );
    glColor3f( 1, 0, 0 );
    square( 0, 25 );
    shown();
    lit_is( "off", H / 2, 0, 360, 599 );
    assert( !glGetError() );
    puts( "gl_widescreen: a 4:3 program's world seen wider in its shape, menus in the middle, fades to the edges, "
          "its own matrices told, the sides black" );
    return 0;
}
