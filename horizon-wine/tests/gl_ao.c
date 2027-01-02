/* Ambient occlusion over an OpenGL program's world (source/gl_ao.h) before its
 * 2D (source/gl_scene.h), over Mesa on the host in a pbuffer of the surfaceless
 * platform: a program of the fixed pipeline whose calls go through the hooks as
 * opengl32's do, a room it draws, and what becomes of that. Held is where
 * shadows are and where none may be, that the 2D drawn after stays as it is,
 * that every state of the program's is as it was, and when a world is over.
 *
 *   cc -std=gnu11 -Wall -Wextra -Werror -O1 -g -I source tests/gl_ao.c -lEGL -lGL -lm -o /tmp/gl_ao
 *
 * Without a GL driver it says so and passes: the host may have none.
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
#include "gl_fog.h"
#include "gl_bump.h"

static struct gl_scene followed;
static void world_over( void );
#define GL_SCENE_STATE() (&followed)
#define GL_SCENE_CALL( f ) gl ## f
#define GL_SCENE_OVER() world_over()
#include "gl_scene.h"

/* All that go into a program's table. */
#define X( f ) (void *)gl_scene_ ## f,
static void *const hooks[] = { GL_SCENE_HOOKS( X ) };
#undef X

#define W 640
#define H 360

static struct gl_postfx_funcs f;
static struct gl_ao_funcs g;
static struct gl_ao ao;
static struct gl_bloom bloom;
static struct gl_fog fog;
static struct gl_bump bump;
static int shines;                  /* so are bump mapping (gl_bump.h), distance fog (gl_fog.h) and bloom (gl_bloom.h) */
static int mode, show, overs;       /* what is asked for; worlds that were over */
static float over_seen[16];
static float over_range[2];         /* and what the last one was seen through */
static int over_view[4];

static void *get( const char *name )
{
    return (void *)eglGetProcAddress( name );
}

static void shade( int quick )
{
    int taken = shines == GL_BLOOM_STRONG;
    struct gl_ao_lens lens;
    char error[400];

    if (quick) assert( gl_ao_lens_of( followed.seen, followed.range[0], followed.range[1], &lens ) );
    else gl_ao_lens_guess( 0, 0, 0.0f, W, H, &lens );
    if (!gl_ao_draw( &f, &g, &ao, mode, show, quick, quick ? followed.view[0] : 0, quick ? followed.view[1] : 0,
                     quick ? followed.view[2] : W, quick ? followed.view[3] : H, &lens, error, sizeof(error) ))
    {
        printf( "gl_ao: %s\n", error );
        abort();
    }
    if (shines && !gl_bump_draw( &f, &g, &bump, &ao, &taken, LOOK_STRONG, quick, 0, 0, W, H, &lens, error, sizeof(error) ))
    {
        printf( "gl_ao: bump mapping: %s\n", error );
        abort();
    }
    if (shines) assert( taken && !bump.flat );
    if (shines && !gl_fog_draw( &f, &g, &fog, &ao, shines == GL_BLOOM_STRONG, GL_FOG_STRONG, quick, 0, 0, W, H, &lens, error, sizeof(error) ))
    {
        printf( "gl_ao: distance fog: %s\n", error );
        abort();
    }
    if (shines && !gl_bloom_draw( &f, &g, &bloom, shines, quick, 0, 0, W, H, error, sizeof(error) ))
    {
        printf( "gl_ao: bloom: %s\n", error );
        abort();
    }
}

static void world_over( void )
{
    overs++;
    followed.done = 1;
    memcpy( over_seen, followed.seen, sizeof(over_seen) );
    memcpy( over_view, followed.view, sizeof(over_view) );
    memcpy( over_range, followed.range, sizeof(over_range) );
    if (mode) shade( 1 );
}

/* The program's glViewport as unix_wgl.c takes it. */
static void viewport( int x, int y, int width, int height )
{
    if (gl_scene_viewport( &followed, x, y, width, height )) world_over();
    gl_scene_settle( &followed );
    glViewport( x, y, width, height );
}

static void frame( void )
{
    if (gl_scene_last( &followed )) world_over();
    gl_scene_frame( &followed );
    overs = 0;
}

/* ------------------------------------------------------------------------- */
/* When a world is over */

static const float ahead[16] = { 1, 0, 0, 0,  0, 1.7777778f, 0, 0,  0, 0, -1.002f, -1,  0, 0, -8.008f, 0 };
static const float weapon[16] = { 1.2f, 0, 0, 0,  0, 2.1f, 0, 0,  0, 0, -1.002f, -1,  0, 0, -2.002f, 0 };
/* glFrustum( -4, 4, -2.25, 2.25, 4, 4096 ) */
static const float frustum[16] = { 1, 0, 0, 0,  0, 1.7777778f, 0, 0,  0, 0, -4100.0f / 4092.0f, -1,  0, 0, -32768.0f / 4092.0f, 0 };
static const float flat[16] = { 2.0f / W, 0, 0, 0,  0, 2.0f / H, 0, 0,  0, 0, -1, 0,  -1, -1, 0, 1 };

static void expect_over( const char *what, int times, const float *through )
{
    if (overs != times || (times && through && memcmp( over_seen, through, sizeof(over_seen) )))
    {
        printf( "gl_ao: %s: a world is over %d times, not %d, or seen through another lens\n", what, overs, times );
        abort();
    }
}

/* The matrix the driver has is the one that is followed. */
static void expect_followed( void )
{
    float its[16];

    glGetFloatv( GL_PROJECTION_MATRIX, its );
    for (int i = 0; i < 16; i++) assert( fabsf( its[i] - followed.now[i] ) < 1e-4f * (1.0f + fabsf( its[i] )) );
}

static void sequences( void )
{
    double doubles[16];
    float across[16];
    int list;

    mode = 0;
    gl_scene_init( &followed );
    for (int i = 0; i < 16; i++) doubles[i] = ahead[i];
    for (int i = 0; i < 16; i++) across[i / 4 + i % 4 * 4] = ahead[i];

    /* Quake's: glLoadIdentity and glFrustum, glOrtho. */
    for (int k = 0; k < 2; k++)
    {
        viewport( 0, 0, W, H );
        gl_scene_MatrixMode( GL_PROJECTION );
        gl_scene_LoadIdentity();
        gl_scene_Frustum( -4, 4, -2.25, 2.25, 4, 4096 );
        expect_followed();
        gl_scene_MatrixMode( GL_MODELVIEW );
        gl_scene_LoadIdentity();
        expect_over( "a perspective", 0, NULL );
        gl_scene_MatrixMode( GL_PROJECTION );
        gl_scene_LoadIdentity();
        expect_over( "what comes after is not known yet", 0, NULL );
        gl_scene_Ortho( 0, W, H, 0, -99999, 99999 );
        expect_followed();
        expect_over( "Quake", 1, NULL );
        assert( over_view[2] == W && over_view[3] == H && over_seen[5] > 1.77f && over_seen[5] < 1.78f && over_seen[11] == -1.0f );
        gl_scene_MatrixMode( GL_MODELVIEW );
        /* A head in the status bar is not another world of this frame. */
        gl_scene_MatrixMode( GL_PROJECTION );
        gl_scene_LoadMatrixf( weapon );
        viewport( 20, 20, 60, 60 );
        gl_scene_LoadMatrixf( flat );
        expect_over( "one a frame", 1, NULL );
        frame();
    }

    /* id Tech 4's: matrices loaded, another one for the weapon, which comes
     * and goes; the last that was there is the world's. */
    viewport( 0, 0, W, H );
    gl_scene_LoadMatrixf( ahead );
    gl_scene_LoadMatrixf( weapon );
    gl_scene_LoadMatrixf( ahead );
    expect_over( "a weapon", 0, NULL );
    gl_scene_LoadMatrixd( (const double[16]){ 1, 0, 0, 0,  0, 1, 0, 0,  0, 0, 1, 0,  0, 0, 0, 1 } );
    expect_over( "id Tech 4", 1, ahead );
    frame();

    /* The other calls a matrix is loaded with. */
    gl_scene_LoadTransposeMatrixf( across );
    expect_followed();
    gl_scene_LoadIdentity();
    gl_scene_MultMatrixf( flat );
    expect_over( "transposed", 1, ahead );
    frame();
    gl_scene_LoadIdentity();
    gl_scene_MultTransposeMatrixf( across );
    expect_followed();
    gl_scene_LoadIdentity();
    gl_scene_MatrixMode( GL_MODELVIEW );
    expect_over( "nothing at all is flat", 1, ahead );
    gl_scene_MatrixMode( GL_PROJECTION );
    frame();
    gl_scene_LoadMatrixd( doubles );
    gl_scene_LoadIdentity();
    gl_scene_MultMatrixd( doubles );
    expect_over( "loaded again", 0, NULL );

    /* 2D between a push and a pop: the world goes on after, but it has its
     * shadows. A program that pushes more than is kept is still followed. */
    gl_scene_PushMatrix();
    gl_scene_LoadMatrixf( flat );
    expect_over( "pushed", 1, ahead );
    gl_scene_PopMatrix();
    expect_followed();
    expect_over( "popped", 1, ahead );
    frame();
    gl_scene_LoadMatrixf( flat );
    for (int i = 0; i < 3; i++) gl_scene_PushMatrix();
    gl_scene_LoadMatrixf( ahead );
    for (int i = 0; i < 3; i++) gl_scene_PopMatrix();
    expect_over( "popped to 2D", 1, ahead );
    expect_followed();
    frame();

    /* A small view after it ends it as well, whether it is set before the
     * matrix or after; one as large does not. */
    for (int k = 0; k < 2; k++)
    {
        viewport( 0, 0, W, H );
        gl_scene_LoadMatrixf( ahead );
        if (k) viewport( 500, 10, 80, 80 );
        gl_scene_LoadMatrixf( weapon );
        if (!k) viewport( 500, 10, 80, 80 );
        expect_over( "a small view", 1, ahead );
        assert( over_view[2] == W );
        frame();
        viewport( 0, 0, W, H );
        gl_scene_LoadMatrixf( ahead );
        if (k) viewport( 0, 40, W, H - 40 );
        gl_scene_LoadMatrixf( weapon );
        if (!k) viewport( 0, 40, W, H - 40 );
        expect_over( "a large one", 0, NULL );
        frame();
    }

    /* A world that goes on to the frame's end is over then, once. */
    viewport( 0, 0, W, H );
    gl_scene_LoadMatrixf( ahead );
    assert( gl_scene_last( &followed ) );
    followed.done = 1;
    assert( !gl_scene_last( &followed ) );
    frame();
    /* The next frame has the matrix still: with nothing cleared nothing is known to be drawn. */
    assert( !gl_scene_last( &followed ) );
    followed.cleared = 1;
    assert( gl_scene_last( &followed ) );
    followed.done = 1;
    frame();

    /* The world has a part of the depths, and what lies over it another, said
     * with the viewport and before the matrix, as Warcraft III does, or after
     * it. In between the player's hands have theirs. */
    for (int before = 0; before < 2; before++)
    {
        gl_scene_LoadMatrixf( flat );
        frame();
        viewport( 0, 0, W, H );
        gl_scene_DepthRange( 0.4, 0.9 );
        gl_scene_LoadMatrixf( ahead );
        gl_scene_DepthRange( 0.4, 0.5 );
        gl_scene_DepthRange( 0.4, 0.9 );
        if (before)
        {
            viewport( 0, 0, W, H );
            gl_scene_DepthRange( 0.0, 1.0 );
        }
        gl_scene_LoadMatrixf( flat );
        gl_scene_DepthRange( 0.0, 1.0 );
        expect_over( "layers of depth", 1, ahead );
        /* A face in the status bar is a view more. */
        viewport( 0, 0, 96, 96 );
        gl_scene_LoadMatrixf( weapon );
        gl_scene_LoadMatrixf( flat );
        expect_over( "a face after them", 1, ahead );
        assert( followed.more == 1 );
        assert( over_range[0] == 0.4f && over_range[1] == 0.9f );
    }
    frame();

    /* What goes into a display list is not drawn, and glPushAttrib may bring
     * another matrix mode back. */
    list = glGenLists( 1 );
    gl_scene_NewList( list, GL_COMPILE );
    gl_scene_MatrixMode( GL_PROJECTION );
    gl_scene_LoadMatrixf( flat );
    gl_scene_EndList();
    expect_over( "a list", 0, NULL );
    glDeleteLists( list, 1 );
    gl_scene_MatrixMode( GL_PROJECTION );
    glPushAttrib( GL_TRANSFORM_BIT );
    gl_scene_MatrixMode( GL_MODELVIEW );
    gl_scene_PopAttrib();
    gl_scene_LoadMatrixf( ahead );
    expect_followed();
    gl_scene_LoadMatrixf( flat );
    expect_over( "after glPopAttrib", 1, ahead );
    frame();
    gl_scene_MatrixMode( GL_MODELVIEW );
    gl_scene_LoadIdentity();
    assert( !glGetError() );
    puts( "gl_ao: a world is over when the program's 2D begins, a small view follows, or the frame ends" );
}

/* Which framebuffer the world is in, by the calls alone. */
static void framebuffers( void )
{
    static const int all[4] = { 0, 0, W, H }, letterbox[4] = { 0, 40, W, H - 80 }, square[4] = { 0, 0, 512, 512 };
    struct gl_scene s;

    #define PERSPECTIVE( fb, port ) \
        ( s.target = (fb), gl_scene_viewport( &s, (port)[0], (port)[1], (port)[2], (port)[3] ), \
          memcpy( s.now, ahead, sizeof(s.now) ), gl_scene_changed( &s ), gl_scene_settle( &s ), gl_scene_clear( &s, (port), W, H ) )
    /* A shadow's first, then the world, both in the program's own: RealRTCW with r_fbo. */
    gl_scene_init( &s );
    PERSPECTIVE( 7, square );
    assert( s.aside && !s.own && !gl_scene_here( &s, W, H ) && !gl_scene_leaves( &s, W, H ) );
    PERSPECTIVE( 3, letterbox );
    assert( s.own == 3 && !s.cleared && gl_scene_here( &s, W, H ) && gl_scene_leaves( &s, W, H ) );
    /* The window has none of it, nor a framebuffer it is copied into. */
    s.target = 0;
    assert( !gl_scene_here( &s, W, H ) );
    s.target = 4;
    assert( !gl_scene_here( &s, W, H ) );
    s.target = 3;
    memcpy( s.now, flat, sizeof(s.now) );
    assert( gl_scene_changed( &s ) && gl_scene_here( &s, W, H ) );
    s.done = 1;
    s.done_in = 3;
    assert( !gl_scene_leaves( &s, W, H ) );
    /* A mirror's was dealt with, and the world follows in the window. */
    s.target = 0;
    gl_scene_clear( &s, all, W, H );
    assert( !s.done && s.cleared );
    gl_scene_frame( &s );
    assert( !s.own && !s.aside && !s.cleared );
    /* A shadow's and then the window, as before: what was cleared last does not matter. */
    PERSPECTIVE( 7, square );
    PERSPECTIVE( 0, all );
    assert( gl_scene_here( &s, W, H ) && !s.in );
    s.done = 1;
    s.done_in = 0;
    s.target = 7;
    gl_scene_clear( &s, square, W, H );
    s.target = 0;
    gl_scene_clear( &s, all, W, H );
    assert( s.done );
    #undef PERSPECTIVE
    puts( "gl_ao: a world in the program's own framebuffer is found, a shadow's or a mirror's is not taken for it" );
}

/* ------------------------------------------------------------------------- */
/* What it looks like */

typedef unsigned char image[H][W][4];
static image plain, shaded;

static unsigned int many;   /* the framebuffer of several samples a pixel, which stands for the window then */

static void read_back( image to )
{
    assert( !glGetError() );
    glPixelStorei( GL_PACK_ALIGNMENT, 1 );
    if (many)
    {
        glBindFramebuffer( GL_DRAW_FRAMEBUFFER, 0 );
        glBlitFramebuffer( 0, 0, W, H, 0, 0, W, H, GL_COLOR_BUFFER_BIT, GL_NEAREST );
        glBindFramebuffer( GL_READ_FRAMEBUFFER, 0 );
    }
    glReadPixels( 0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, to );
    if (many) glBindFramebuffer( GL_FRAMEBUFFER, many );
}

static void quad( float ax, float ay, float az, float bx, float by, float bz, float cx, float cy, float cz )
{
    glVertex3f( ax, ay, az );
    glVertex3f( bx, by, bz );
    glVertex3f( cx, cy, cz );
    glVertex3f( ax + cx - bx, ay + cy - by, az + cz - bz );
}

/* A floor 50 below the eye, a wall 500 ahead and one 300 to the right, a box
 * on the floor, a hole for the sky, and a hand quite near. */
static void room( void )
{
    glEnable( GL_DEPTH_TEST );
    glBegin( GL_QUADS );
    glColor4f( 0.5f, 0.4f, 0.3f, 0.6f );
    quad( -2000, -50, 0, 300, -50, 0, 300, -50, -500 );
    quad( -2000, -50, -500, 300, -50, -500, 300, 150, -500 );
    quad( 300, -50, -500, 300, -50, 0, 300, 150, 0 );
    glColor4f( 0.3f, 0.4f, 0.5f, 0.6f );
    quad( -60, -50, -300, 20, -50, -300, 20, 10, -300 );
    quad( 20, -50, -300, 20, -50, -400, 20, 10, -400 );
    quad( -60, 10, -300, 20, 10, -300, 20, 10, -400 );
    glColor4f( 0.6f, 0.5f, 0.4f, 0.6f );
    quad( 1, -4, -6, 5, -4, -6, 5, -1, -6 );
    glEnd();
}

static void draw_world( int x, int y, int width, int height )
{
    glClearColor( 0.2f, 0.3f, 0.5f, 1.0f );
    glClear( GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT );
    viewport( x, y, width, height );
    gl_scene_MatrixMode( GL_PROJECTION );
    gl_scene_LoadIdentity();
    gl_scene_Frustum( -4, 4, -2.25, 2.25, 4, 4096 );
    gl_scene_MatrixMode( GL_MODELVIEW );
    gl_scene_LoadIdentity();
    room();
}

/* A bar at the bottom, over everything. */
static void draw_flat( void )
{
    glDisable( GL_DEPTH_TEST );
    glViewport( 0, 0, W, H );
    gl_scene_MatrixMode( GL_PROJECTION );
    gl_scene_LoadIdentity();
    gl_scene_Ortho( 0, W, 0, H, -1, 1 );
    glColor3f( 0.45f, 0.45f, 0.45f );
    glRectf( 0, 0, W, 30 );
}

/* How much of its light a place has kept, over nine by nine pixels: where a
 * point of the room is seen in the view. */
static double kept( const int view[4], float x, float y, float z, int shift_x, int shift_y )
{
    const int column = view[0] + (int)((x / -z + 1.0f) * 0.5f * view[2]) + shift_x;
    const int row = view[1] + (int)((y / -z * 16.0f / 9.0f + 1.0f) * 0.5f * view[3]) + shift_y;
    double before = 0.0, after = 0.0;

    assert( column > 4 && column < W - 5 && row > 4 && row < H - 5 );
    for (int j = -4; j <= 4; j++)
        for (int i = -4; i <= 4; i++)
        {
            before += plain[row + j][column + i][1];
            after += shaded[row + j][column + i][1];
        }
    return after / before;
}

static void check_room( const char *what, const int view[4], int coarse )
{
    const double floor = kept( view, -70, -50, -110, 0, 0 ), wall = kept( view, -200, 60, -500, 0, 0 );
    const double corner = kept( view, -200, -50, -500, 0, 0 ), far_corner = kept( view, 300, 60, -500, 0, 0 );
    const double foot = kept( view, -40, -50, -300, 0, -5 ), box = kept( view, -20, -10, -300, 0, 0 );
    const double sky = kept( view, -200, 230, -500, 0, 0 ), hand = kept( view, 3, -2, -6, 0, 0 );

    printf( "gl_ao: %s: of its light the floor keeps %.2f, a wall %.2f, the corner between them %.2f, two walls' %.2f, "
            "a box %.2f, the floor at its foot %.2f, the sky %.2f, the hand %.2f\n",
            what, floor, wall, corner, far_corner, box, foot, sky, hand );
    assert( floor > 0.95 && wall > 0.95 && box > 0.93 && sky == 1.0 && hand > 0.99 );
    /* So far away 16 bits say too little: none, rather than wrong ones. */
    if (coarse) assert( corner > 0.99 && far_corner > 0.99 && foot > 0.99 );
    else assert( corner < 0.95 && far_corner < 0.86 && foot < 0.95 && corner > 0.3 && far_corner > 0.3 && foot > 0.3 );
    /* And nothing is left on the floor of how the samples are spread, or of where a
     * smaller picture's pixels lie in the whole one. */
    for (int y = -4; y <= 4; y++)
        for (int x = -4; x <= 4; x++)
        {
            const int column = view[0] + (int)((-70 / 110.0f + 1.0f) * 0.5f * view[2]) + x;
            const int row = view[1] + (int)((-50 / 110.0f * 16.0f / 9.0f + 1.0f) * 0.5f * view[3]) + y;

            assert( abs( shaded[row][column][1] - shaded[row - y][column - x][1] ) <= 2 );
        }
    /* Nothing is made lighter, and what alpha says stays. */
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++)
        {
            for (int c = 0; c < 3; c++) assert( shaded[y][x][c] <= plain[y][x][c] + 1 );
            assert( shaded[y][x][3] == plain[y][x][3] );
        }
}

/* How dark the corner between the floor and the far wall is changes with where
 * it comes to lie among the pixels, as it does while the player looks up and
 * down: the less, the larger the picture is that it is worked out in. */
static void corners( void )
{
    double apart[GL_AO_COUNT] = {0};

    for (int m = GL_AO_MEDIUM; m < GL_AO_COUNT; m++)
    {
        double least = 1.0, most = 0.0, all = 0.0;

        for (int i = 0; i < 20; i++)
        {
            const int view[4] = { 0, i, W, H - 24 - i % 5 };
            double corner;

            mode = 0;
            draw_world( view[0], view[1], view[2], view[3] );
            read_back( plain );
            frame();
            mode = m;
            draw_world( view[0], view[1], view[2], view[3] );
            shade( 1 );
            read_back( shaded );
            frame();
            corner = kept( view, -200, -50, -500, 0, 0 );
            least = fmin( least, corner );
            most = fmax( most, corner );
            all += corner / 20;
        }
        apart[m] = most - least;
        printf( "gl_ao: %s: wherever it lies the corner keeps %.2f to %.2f, %.2f on average\n", gl_ao_mode_name( m ), least, most, all );
        assert( all < 0.9 && all > 0.7 );
    }
    assert( apart[GL_AO_HIGH] < 0.8 * apart[GL_AO_MEDIUM] && apart[GL_AO_ULTRA] < 0.8 * apart[GL_AO_HIGH] );
    mode = 0;
}

/* ------------------------------------------------------------------------- */
/* The program's state */

static const unsigned int state_names[] =
{
    GL_BLEND, GL_SCISSOR_TEST, GL_DEPTH_TEST, GL_STENCIL_TEST, GL_CULL_FACE, GL_ALPHA_TEST, GL_POLYGON_OFFSET_FILL,
    GL_COLOR_LOGIC_OP, GL_CLIP_PLANE0, GL_CLIP_PLANE3, GL_LIGHTING, GL_FOG, GL_TEXTURE_2D, GL_POLYGON_STIPPLE,
    GL_FRAMEBUFFER_SRGB, GL_DITHER, GL_SAMPLE_ALPHA_TO_COVERAGE, GL_BLEND_SRC_RGB, GL_BLEND_DST_RGB, GL_BLEND_SRC_ALPHA,
    GL_BLEND_DST_ALPHA, GL_BLEND_EQUATION_RGB, GL_BLEND_EQUATION_ALPHA, GL_DEPTH_FUNC, GL_DEPTH_WRITEMASK, GL_COLOR_WRITEMASK,
    GL_VIEWPORT, GL_SCISSOR_BOX, GL_POLYGON_MODE, GL_MATRIX_MODE, GL_CURRENT_PROGRAM, GL_ACTIVE_TEXTURE, GL_CLIENT_ACTIVE_TEXTURE,
    GL_TEXTURE_BINDING_2D, GL_PIXEL_UNPACK_BUFFER_BINDING, GL_ARRAY_BUFFER_BINDING, GL_READ_FRAMEBUFFER_BINDING,
    GL_DRAW_FRAMEBUFFER_BINDING, GL_VERTEX_ARRAY_BINDING, GL_READ_BUFFER, GL_DRAW_BUFFER, GL_VERTEX_ARRAY, GL_COLOR_ARRAY,
    GL_FRONT_FACE, GL_CULL_FACE_MODE, GL_UNPACK_ALIGNMENT, GL_UNPACK_ROW_LENGTH, GL_ATTRIB_STACK_DEPTH, GL_SHADE_MODEL,
};
#define STATES (sizeof(state_names) / sizeof(state_names[0]))

static void state_read( int state[STATES + 3][4] )
{
    memset( state, 0, sizeof(int[STATES + 3][4]) );
    for (unsigned int i = 0; i < STATES; i++) glGetIntegerv( state_names[i], state[i] );
    glActiveTexture( GL_TEXTURE1 );
    glGetIntegerv( GL_TEXTURE_BINDING_2D, state[STATES] );
    glActiveTexture( GL_TEXTURE24 );
    glGetIntegerv( GL_TEXTURE_BINDING_2D, state[STATES + 1] );
    glActiveTexture( state[31][0] );
    glGetIntegerv( GL_CURRENT_COLOR, state[STATES + 2] );
    assert( state_names[31] == GL_ACTIVE_TEXTURE && !glGetError() );
}

/* Drawn over in a state nobody would think of, which is there again after,
 * with the same picture as in a plain one. */
static void check_state( int quick )
{
    static const unsigned char stipple[128] = { 0xaa, 0x55 };
    static const double plane[4] = { 1, 0, 0, 0 };
    int before[STATES + 3][4], after[STATES + 3][4], view[4] = { 0, 0, W, H };
    unsigned int buffer, texture;
    static image other;

    memcpy( other, shaded, sizeof(other) );
    draw_world( 0, 0, W, H );
    glGenBuffers( 1, &buffer );
    glGenTextures( 1, &texture );
    glPushAttrib( GL_ALL_ATTRIB_BITS );
    glPushClientAttrib( GL_CLIENT_ALL_ATTRIB_BITS );
    glEnable( GL_BLEND );
    glBlendFuncSeparate( GL_ONE, GL_ONE, GL_SRC_ALPHA, GL_DST_COLOR );
    glBlendEquationSeparate( GL_MAX, GL_FUNC_SUBTRACT );
    glEnable( GL_SCISSOR_TEST );
    glScissor( 11, 12, 100, 90 );
    glEnable( GL_STENCIL_TEST );
    glStencilFunc( GL_NEVER, 1, 1 );
    glEnable( GL_CULL_FACE );
    glCullFace( GL_FRONT_AND_BACK );
    glEnable( GL_ALPHA_TEST );
    glAlphaFunc( GL_GREATER, 0.99f );
    glEnable( GL_POLYGON_OFFSET_FILL );
    glEnable( GL_COLOR_LOGIC_OP );
    glLogicOp( GL_INVERT );
    glClipPlane( GL_CLIP_PLANE0, plane );
    glEnable( GL_CLIP_PLANE0 );
    glEnable( GL_LIGHTING );
    glEnable( GL_FOG );
    glEnable( GL_POLYGON_STIPPLE );
    glPolygonStipple( stipple );
    glPolygonMode( GL_FRONT_AND_BACK, GL_LINE );
    glDepthMask( 0 );
    glDepthFunc( GL_GREATER );
    glColorMask( 1, 0, 1, 0 );
    glActiveTexture( GL_TEXTURE1 );
    glBindTexture( GL_TEXTURE_2D, texture );
    glEnable( GL_TEXTURE_2D );
    glBindBuffer( GL_PIXEL_UNPACK_BUFFER, buffer );
    glPixelStorei( GL_UNPACK_ROW_LENGTH, 77 );
    glEnableClientState( GL_VERTEX_ARRAY );
    glVertexPointer( 3, GL_FLOAT, 0, (void *)16 );      /* gone long ago */
    if (!quick) glDisable( GL_POLYGON_STIPPLE );        /* such a program has none of the fixed pipeline's */
    if (!quick) for (int i = 0; i < 6; i++) glDisable( GL_CLIP_PLANE0 + i );
    state_read( before );
    shade( quick );
    state_read( after );
    for (unsigned int i = 0; i < STATES + 3; i++)
        if (memcmp( before[i], after[i], sizeof(before[i]) ))
        {
            printf( "gl_ao: state %x was %d %d and is %d %d\n", i < STATES ? state_names[i] : i, before[i][0], before[i][1],
                    after[i][0], after[i][1] );
            abort();
        }
    glPopClientAttrib();
    glPopAttrib();
    glDeleteBuffers( 1, &buffer );
    glDeleteTextures( 1, &texture );
    read_back( shaded );
    if (shines) assert( memcmp( other, shaded, sizeof(other) ) );
    else if (quick) assert( !memcmp( other, shaded, sizeof(other) ) );
    else check_room( "through a guessed lens", view, 0 );
    printf( "gl_ao: %s: every state of the program's is as it was%s\n", quick ? "between a program's calls" : "at its frame's end",
            shines ? " after distance fog and bloom" : "" );
}

/* ------------------------------------------------------------------------- */

static void run( EGLDisplay display, int depth, int stencil, int samples )
{
    const EGLint config_attribs[] = { EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8,
                                      EGL_ALPHA_SIZE, 8, EGL_DEPTH_SIZE, depth, EGL_STENCIL_SIZE, stencil, EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT,
                                      EGL_NONE };
    static const EGLint surface_attribs[] = { EGL_WIDTH, W, EGL_HEIGHT, H, EGL_NONE };
    static const int whole[4] = { 0, 0, W, H }, part[4] = { 40, 30, 560, 316 };
    static image bar;
    EGLConfig configs[256], config = NULL;
    EGLint count = 0, has, i;
    EGLSurface surface;
    EGLContext context;
    char what[80];

    eglChooseConfig( display, config_attribs, configs, 256, &count );
    for (i = 0; i < count && !config; i++)
        if (eglGetConfigAttrib( display, configs[i], EGL_DEPTH_SIZE, &has ) && has == depth)
            config = configs[i];
    if (!config)
    {
        printf( "gl_ao: no window with %d bits of depth here\n", depth );
        return;
    }
    surface = eglCreatePbufferSurface( display, config, surface_attribs );
    context = eglCreateContext( display, config, EGL_NO_CONTEXT, NULL );
    assert( eglMakeCurrent( display, surface, surface, context ) );
    assert( gl_postfx_load( &f, get ) && gl_ao_load( &g, get ) );
    memset( &ao, 0, sizeof(ao) );
    memset( &bloom, 0, sizeof(bloom) );
    memset( &fog, 0, sizeof(fog) );
    memset( &bump, 0, sizeof(bump) );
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
    if (depth == 24 && !samples)
    {
        sequences();
        framebuffers();
    }
    gl_scene_init( &followed );
    if (depth == 24 && !samples) corners();

    for (int part_of = 0; part_of < 2; part_of++)
    {
        const int *view = part_of ? part : whole;

        mode = 0;
        draw_world( view[0], view[1], view[2], view[3] );
        read_back( plain );
        draw_flat();
        read_back( bar );
        frame();
        for (mode = GL_AO_LOW; mode < GL_AO_COUNT; mode++)
        {
            /* The world as it is when the 2D begins, */
            draw_world( view[0], view[1], view[2], view[3] );
            shade( 1 );
            read_back( shaded );
            snprintf( what, sizeof(what), "%s, %d bits of depth, %d samples%s", gl_ao_mode_name( mode ), depth, samples,
                      part_of ? ", in a part of the window" : "" );
            check_room( what, view, depth == 16 );
            for (int y = 0; y < H; y++)
                for (int x = 0; x < W; x++)
                    if (x < view[0] || y < view[1] || x >= view[0] + view[2] || y >= view[1] + view[3])
                        assert( !memcmp( plain[y][x], shaded[y][x], 4 ) );
            /* and in a frame of the program's, whose bar has none of it. */
            frame();
            draw_world( view[0], view[1], view[2], view[3] );
            draw_flat();
            assert( overs == 1 );
            {
                static image all;

                read_back( all );
                for (int y = 0; y < H; y++)
                    assert( !memcmp( all[y], y < 30 ? bar[y] : shaded[y], sizeof(all[y]) ) );
            }
            frame();
        }
    }
    /* A world with a part of the depths, whose end is said by the next one's
     * viewport and part before its matrix, keeps the shadows it has with all. */
    for (int before = 0; before < 2 && depth != 16; before++)
    {
        mode = 0;
        draw_world( 0, 0, W, H );
        read_back( plain );
        frame();
        mode = GL_AO_MEDIUM;
        gl_scene_LoadMatrixf( flat );
        glDepthRange( 0.4, 0.9 );
        glClear( GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT );
        viewport( 0, 0, W, H );
        gl_scene_DepthRange( 0.4, 0.9 );
        gl_scene_MatrixMode( GL_PROJECTION );
        gl_scene_LoadMatrixf( frustum );
        gl_scene_MatrixMode( GL_MODELVIEW );
        gl_scene_LoadIdentity();
        room();
        if (before)
        {
            viewport( 0, 0, W, H );
            gl_scene_DepthRange( 0.0, 1.0 );
        }
        gl_scene_MatrixMode( GL_PROJECTION );
        gl_scene_LoadMatrixf( flat );
        gl_scene_DepthRange( 0.0, 1.0 );
        assert( overs == 1 );
        read_back( shaded );
        snprintf( what, sizeof(what), "with a part of the depths, %d bits, %d samples%s", depth, samples,
                  before ? ", the next one's said early" : "" );
        check_room( what, whole, 0 );
        frame();
    }
    /* Shadows alone, and how far away things are. */
    mode = GL_AO_MEDIUM;
    show = GL_AO_ALONE;
    draw_world( 0, 0, W, H );
    shade( 1 );
    read_back( shaded );
    assert( shaded[H - 20][W / 4][0] == 255 && shaded[40][20][0] == shaded[40][20][1] && shaded[40][20][0] > 240 );
    show = GL_AO_DISTANCE;
    draw_world( 0, 0, W, H );
    shade( 1 );
    read_back( shaded );
    assert( shaded[H - 20][W / 4][0] == 255 && shaded[H / 2 - 90][W / 2 + 160][1] < 30 && shaded[H / 2 + 20][W / 2 - 150][1] > 150 &&
            shaded[H / 2 + 20][W / 2 - 150][1] < 200 );
    show = GL_AO_PICTURE;

    if (!samples)
    {
        draw_world( 0, 0, W, H );
        mode = 0;
        read_back( plain );
        mode = GL_AO_MEDIUM;
        shade( 1 );
        read_back( shaded );
        check_state( 1 );
        if (depth != 16) check_state( 0 );
        /* The fog with the shadows' depth, and with one it takes itself. */
        for (shines = GL_BLOOM_STRONG; shines >= GL_BLOOM_MEDIUM; shines--)
        {
            check_state( 1 );
            if (depth != 16) check_state( 0 );
        }
        shines = 0;
    }
    /* A framebuffer of the program's own, with depth of another format, and the window again. */
    if (!samples)
    {
        static const int formats[] = { GL_DEPTH_COMPONENT32F, GL_DEPTH24_STENCIL8, GL_DEPTH_COMPONENT16 };
        static image window;
        unsigned int buffers[2];

        mode = GL_AO_MEDIUM;
        draw_world( 0, 0, W, H );
        shade( 1 );
        read_back( window );
        glGenFramebuffers( 1, &many );
        glGenRenderbuffers( 2, buffers );
        for (i = 0; i < 3; i++)
        {
            const unsigned int own = many;

            glBindFramebuffer( GL_FRAMEBUFFER, own );
            glBindRenderbuffer( GL_RENDERBUFFER, buffers[0] );
            glRenderbufferStorage( GL_RENDERBUFFER, GL_RGBA8, W, H );
            glFramebufferRenderbuffer( GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, buffers[0] );
            glBindRenderbuffer( GL_RENDERBUFFER, buffers[1] );
            glRenderbufferStorage( GL_RENDERBUFFER, formats[i], W, H );
            glFramebufferRenderbuffer( GL_FRAMEBUFFER, GL_STENCIL_ATTACHMENT, GL_RENDERBUFFER, 0 );
            glFramebufferRenderbuffer( GL_FRAMEBUFFER, i == 1 ? GL_DEPTH_STENCIL_ATTACHMENT : GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, buffers[1] );
            assert( glCheckFramebufferStatus( GL_FRAMEBUFFER ) == GL_FRAMEBUFFER_COMPLETE );
            draw_world( 0, 0, W, H );
            shade( 1 );
            read_back( shaded );
            snprintf( what, sizeof(what), "in a framebuffer of its own, depth format %x", formats[i] );
            check_room( what, whole, i == 2 );
            assert( gl_depth_formats[ao.format].internal == formats[i] );
            many = 0;
            glBindFramebuffer( GL_FRAMEBUFFER, 0 );
            draw_world( 0, 0, W, H );
            shade( 1 );
            read_back( shaded );
            assert( !memcmp( window, shaded, sizeof(window) ) );
            many = own;
        }
        many = 0;
        frame();
    }
    assert( !glGetError() );
    frame();
    eglMakeCurrent( display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT );
    eglDestroyContext( display, context );
    eglDestroySurface( display, surface );
}

/* What a matrix says of how near things are and how wide the view is. */
static void lenses( void )
{
    static const float ranges[][2] = { { 0.0f, 1.0f }, { 0.0f, 0.3f }, { 1.0f, 0.0f }, { 0.5f, 1.0f } };
    struct gl_ao_lens lens;
    float m[16] = { 0 };

    /* glFrustum( -1, 3, -2, 2, 4, 1000 ): the middle is to the left. */
    m[0] = 2.0f * 4.0f / 4.0f;
    m[5] = 2.0f * 4.0f / 4.0f;
    m[8] = (3.0f - 1.0f) / 4.0f;
    m[10] = -(1000.0f + 4.0f) / (1000.0f - 4.0f);
    m[11] = -1.0f;
    m[14] = -2.0f * 1000.0f * 4.0f / (1000.0f - 4.0f);
    for (unsigned int i = 0; i < sizeof(ranges) / sizeof(ranges[0]); i++)
    {
        assert( gl_ao_lens_of( m, ranges[i][0], ranges[i][1], &lens ) );
        assert( fabsf( lens.slope[0] - 0.5f ) < 1e-6f && fabsf( lens.slope[1] - 0.5f ) < 1e-6f && fabsf( lens.middle[0] - 0.5f ) < 1e-6f );
        for (float z = 4.0f; z < 1000.0f; z *= 1.5f)
        {
            const float clip = (m[10] * -z + m[14]) / z;
            const float value = ranges[i][0] + (ranges[i][1] - ranges[i][0]) * (clip * 0.5f + 0.5f);

            assert( fabsf( value * lens.scale + lens.base - 4.0f / z ) < 1e-4f );
        }
    }
    m[11] = 0.0f;
    m[15] = 1.0f;
    assert( !gl_ao_lens_of( m, 0.0f, 1.0f, &lens ) );
    gl_ao_lens_guess( 1, 0, 0.0f, 1280, 720, &lens );
    assert( fabsf( 1.0f * lens.scale + lens.base - 1.0f ) < 1e-6f && fabsf( lens.base - 0.001f ) < 1e-6f && lens.slope[0] > lens.slope[1] );
    gl_ao_lens_guess( 0, 0, 300.0f, 1280, 720, &lens );
    assert( fabsf( lens.base - 1.0f ) < 1e-6f && fabsf( lens.scale + lens.base - 1.0f / 300.0f ) < 1e-6f );
    /* A quarter's lens is as wide as the program's, wherever the view is. */
}

int main( void )
{
    EGLDisplay display;

    setvbuf( stdout, NULL, _IOLBF, 0 );
    (void)gl_depth_write;       /* which are not for here */
    (void)gl_depth_take;
    lenses();
    for (unsigned int i = 0; i < sizeof(hooks) / sizeof(hooks[0]); i++) assert( hooks[i] );
    display = eglGetPlatformDisplay( EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, NULL );
    if (!display || !eglInitialize( display, NULL, NULL ) || !eglBindAPI( EGL_OPENGL_API ))
    {
        puts( "gl_ao: no OpenGL here to try it with" );
        return 0;
    }
    run( display, 24, 8, 0 );
    run( display, 16, 0, 0 );
    run( display, 24, 8, 4 );
    puts( "gl_ao: shadows where there are any, none on the program's 2D" );
    return 0;
}
