/* Frame generation for an OpenGL program (source/gl_framegen.h), run over
 * Mesa on the host: a compatibility context, as old games make, in a pbuffer
 * of the surfaceless platform. Frames are cut from a larger made-up scene of
 * shapes and shades, moved between two frames as a camera's turn or a thing's
 * motion moves them; the frame made halfway is held against the scene cut
 * halfway, and against the plain mean of the two frames, which is what a
 * frame made without the motion would show.
 *
 *   cc -std=gnu11 -Wall -Wextra -Werror -O1 -g -I source tests/gl_framegen.c -lEGL -lm -o /tmp/gl_framegen
 *
 * Without a GL driver (no EGL display, or no pbuffer config) it says so and
 * passes: the host may have none.
 */
#include <assert.h>
#include <stdlib.h>
#include <EGL/egl.h>
#include <EGL/eglext.h>

#include "gl_framegen.h"

#define W 320
#define H 180
#define SCENE_W 720
#define SCENE_H 480

static struct gl_postfx_funcs f;
static void (*glReadPixels_)( int, int, int, int, unsigned int, unsigned int, void * );
static void (*glTexSubImage2D_)( unsigned int, int, int, int, int, int, unsigned int, unsigned int, const void * );
static void (*glGenSamplers_)( int, unsigned int * );
static void (*glFinish_)( void );

static void *get( const char *name )
{
    return (void *)eglGetProcAddress( name );
}

typedef unsigned char image[H][W][4];

static unsigned char scene[SCENE_H][SCENE_W][4], other_scene[SCENE_H][SCENE_W][4];
static unsigned int upload_texture, upload_framebuffer;

static unsigned int seed = 12345;

static unsigned int next_random( void )
{
    seed = seed * 1103515245u + 12345u;
    return seed >> 8;
}

static int random_range( int low, int high )
{
    return low + (int)(next_random() % (unsigned int)(high - low + 1));
}

/* A scene with something to see everywhere, as a game's has: shaded walls,
 * boxes and discs of many sizes and colours, and a fine grain over it. */
static void make_scene( unsigned char (*s)[SCENE_W][4] )
{
    for (int y = 0; y < SCENE_H; y++)
        for (int x = 0; x < SCENE_W; x++)
        {
            s[y][x][0] = (unsigned char)(40 + 30 * sinf( x * 0.031f ) + 20 * sinf( y * 0.047f ));
            s[y][x][1] = (unsigned char)(50 + 25 * sinf( (x + y) * 0.023f ));
            s[y][x][2] = (unsigned char)(60 + 30 * cosf( y * 0.019f - x * 0.011f ));
            s[y][x][3] = 255;
        }
    for (int i = 0; i < 700; i++)
    {
        int w = random_range( 4, 48 ), h = random_range( 4, 48 ), x0 = random_range( 0, SCENE_W - w ),
            y0 = random_range( 0, SCENE_H - h ), disc = next_random() & 1;
        unsigned char c[3] = { (unsigned char)random_range( 0, 255 ), (unsigned char)random_range( 0, 255 ),
                               (unsigned char)random_range( 0, 255 ) };

        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++)
            {
                float dx = (x + 0.5f) / w - 0.5f, dy = (y + 0.5f) / h - 0.5f;

                if (disc && dx * dx + dy * dy > 0.25f) continue;
                for (int k = 0; k < 3; k++)
                    s[y0 + y][x0 + x][k] = (unsigned char)(c[k] * (0.7f + 0.3f * (float)y / h));
            }
    }
    for (int y = 0; y < SCENE_H; y++)
        for (int x = 0; x < SCENE_W; x++)
            for (int k = 0; k < 3; k++)
            {
                int v = s[y][x][k] + (int)(next_random() % 9) - 4;

                s[y][x][k] = (unsigned char)(v < 0 ? 0 : v > 255 ? 255 : v);
            }
}

/* The frame of the scene whose bottom-left corner is at x0, y0. */
static void cut( image out, unsigned char (*s)[SCENE_W][4], int x0, int y0 )
{
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++)
            memcpy( out[y][x], s[y0 + y][x0 + x], 4 );
}

/* A still thing over the frame, as a game's heads-up display is: a box with
 * bars in it, in the bottom-left corner. */
static void draw_hud( image out )
{
    for (int y = 8; y < 40; y++)
        for (int x = 8; x < 104; x++)
        {
            int bar = (x / 6) & 1, edge = y < 10 || y > 37 || x < 10 || x > 101;
            unsigned char v = edge ? 250 : bar ? 230 : 20;

            out[y][x][0] = v;
            out[y][x][1] = edge ? 250 : bar ? 40 : 20;
            out[y][x][2] = edge ? 250 : 30;
        }
}

/* A crosshair in the middle of the frame: lines two pixels wide. */
static void draw_cross( image out )
{
    for (int i = -10; i <= 10; i++)
        for (int t = 0; t < 2; t++)
        {
            memset( out[90 + t][160 + i], 255, 3 );
            memset( out[90 + i][160 + t], 255, 3 );
        }
}

/* A thing moving over the scene: a box of 40x40 at x0, y0, of patches of
 * colour as a monster's skin is (a pattern that repeats, a checkerboard
 * moving by more than half its period, has no one motion to be seen near). */
static void draw_box( image out, int x0, int y0 )
{
    unsigned int s = 777;

    for (int by = 0; by < 40; by += 5)
        for (int bx = 0; bx < 40; bx += 5)
        {
            unsigned char c[3];

            s = s * 1103515245u + 12345u;
            c[0] = (unsigned char)(150 + (s >> 24) % 106);
            c[1] = (unsigned char)((s >> 16) & 0xff);
            c[2] = (unsigned char)((s >> 8) & 0x7f);
            for (int y = by; y < by + 5; y++)
                for (int x = bx; x < bx + 5; x++) memcpy( out[y0 + y][x0 + x], c, 3 );
        }
}

/* The frame, as the program would have drawn it, into the back buffer; the
 * texture bound to the active unit is left as it was. */
static void show( image in )
{
    int bound;

    f.GetIntegerv( GLPFX_TEXTURE_BINDING_2D, &bound );
    if (!upload_texture)
    {
        f.GenTextures( 1, &upload_texture );
        f.BindTexture( GLPFX_TEXTURE_2D, upload_texture );
        f.TexImage2D( GLPFX_TEXTURE_2D, 0, GLPFX_RGBA8, W, H, 0, GLPFX_RGBA, GLPFX_UNSIGNED_BYTE, NULL );
        f.GenFramebuffers( 1, &upload_framebuffer );
        f.BindFramebuffer( GLPFX_READ_FRAMEBUFFER, upload_framebuffer );
        f.FramebufferTexture2D( GLPFX_READ_FRAMEBUFFER, GLPFX_COLOR_ATTACHMENT0, GLPFX_TEXTURE_2D, upload_texture, 0 );
    }
    f.BindTexture( GLPFX_TEXTURE_2D, upload_texture );
    glTexSubImage2D_( GLPFX_TEXTURE_2D, 0, 0, 0, W, H, GLPFX_RGBA, GLPFX_UNSIGNED_BYTE, in );
    f.BindTexture( GLPFX_TEXTURE_2D, (unsigned int)bound );
    f.BindFramebuffer( GLPFX_READ_FRAMEBUFFER, upload_framebuffer );
    f.BindFramebuffer( GLPFX_DRAW_FRAMEBUFFER, 0 );
    f.BlitFramebuffer( 0, 0, W, H, 0, 0, W, H, GLPFX_COLOR_BUFFER_BIT, GLPFX_NEAREST );
    f.BindFramebuffer( GLPFX_READ_FRAMEBUFFER, 0 );
}

static void read_back( image out )
{
    f.BindFramebuffer( GLPFX_READ_FRAMEBUFFER, 0 );
    f.ReadBuffer( GLPFX_BACK );
    glReadPixels_( 0, 0, W, H, GLPFX_RGBA, GLPFX_UNSIGNED_BYTE, out );
}

static void no_error( void )
{
    unsigned int error = f.GetError();

    if (error) fprintf( stderr, "GL error 0x%x\n", error );
    assert( !error );
}

/* The mean difference of a and b in x0 <= x < x1, y0 <= y < y1, over red,
 * green and blue, out of 255. */
static double difference( image a, image b, int x0, int y0, int x1, int y1 )
{
    double sum = 0;

    for (int y = y0; y < y1; y++)
        for (int x = x0; x < x1; x++)
            for (int k = 0; k < 3; k++) sum += abs( a[y][x][k] - b[y][x][k] );
    return sum / ((double)(x1 - x0) * (y1 - y0) * 3);
}

/* GL_FRAMEGEN_DUMP=dir writes each test's frames there, to look at. */
static void dump( const char *name, image img )
{
    const char *dir = getenv( "GL_FRAMEGEN_DUMP" );
    char path[512];
    FILE *file;

    if (!dir) return;
    snprintf( path, sizeof(path), "%s/%s.ppm", dir, name );
    if (!(file = fopen( path, "wb" ))) return;
    fprintf( file, "P6\n%d %d\n255\n", W, H );
    for (int y = H - 1; y >= 0; y--)
        for (int x = 0; x < W; x++) fwrite( img[y][x], 1, 3, file );
    fclose( file );
}

static void mean_of( image out, image a, image b )
{
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++)
            for (int k = 0; k < 4; k++) out[y][x][k] = (unsigned char)((a[y][x][k] + b[y][x][k] + 1) / 2);
}


/* One frame through frame generation, which is to have made one (or not). */
static void generate( struct gl_framegen *fg, int width, int height, int expect )
{
    char error[512];
    int made_one = gl_framegen_generate( &f, fg, width, height, 1, error, sizeof(error) );

    if (error[0]) fprintf( stderr, "%s\n", error );
    assert( !error[0] );
    assert( made_one == expect );
}

/* A measure of the frames made: fails the test, or with GL_FRAMEGEN_SOFT set
 * only says so, to compare settings. */
static int quality_failures;

static void quality( int good, const char *what, int line )
{
    if (good) return;
    fprintf( stderr, "quality check failed at line %d: %s\n", line, what );
    quality_failures++;
    if (!getenv( "GL_FRAMEGEN_SOFT" )) abort();
}
#define QUALITY(x) quality( (x), #x, __LINE__ )


/* GL_FRAMEGEN_FIELDS=1 also prints the mean cost at the coarsest level and
 * the verdict on a change of scene. */
static void print_cut( struct gl_framegen *fg, const char *what )
{
    static float data[128 * 128 * 4];
    float sum = 0, fine = 0, verdict[4];
    int w = fg->level_width[GLFG_LEVELS - 1], h = fg->level_height[GLFG_LEVELS - 1];
    int fw = fg->level_width[0], fh = fg->level_height[0];

    if (!getenv( "GL_FRAMEGEN_FIELDS" )) return;
    f.BindFramebuffer( GLPFX_READ_FRAMEBUFFER, fg->field_fb[GLFG_LEVELS - 1] );
    glReadPixels_( 0, 0, w, h, GLPFX_RGBA, GLFG_FLOAT, data );
    for (int i = 0; i < w * h; i++) sum += data[i * 4 + 2];
    f.BindFramebuffer( GLPFX_READ_FRAMEBUFFER, fg->field_fb[fg->field_newest ? GLFG_LEVELS : 0] );
    glReadPixels_( 0, 0, fw, fh, GLPFX_RGBA, GLFG_FLOAT, data );
    for (int i = 0; i < fw * fh; i++) fine += data[i * 4 + 2];
    f.BindFramebuffer( GLPFX_READ_FRAMEBUFFER, fg->cut_fb );
    glReadPixels_( 0, 0, 1, 1, GLPFX_RGBA, GLFG_FLOAT, verdict );
    f.BindFramebuffer( GLPFX_READ_FRAMEBUFFER, 0 );
    printf( "  %s: mean cost at the coarsest level %.3f, at the finest %.3f, verdict %.2f\n", what, sum / (w * h),
            fine / (fw * fh), verdict[0] );
}

static image earlier, later, truth, made, mean, kept;

/* GL_FRAMEGEN_FIELDS=1 prints each level's motion along a row, in pixels. */
static void print_fields( struct gl_framegen *fg, int row )
{
    static float data[256 * 256 * 4];

    if (!getenv( "GL_FRAMEGEN_FIELDS" )) return;
    for (int level = GLFG_LEVELS; level >= 0; level--)
    {
        int at = level == GLFG_LEVELS ? 0 : level, w = fg->level_width[at], h = fg->level_height[at];
        int y = row * h / H;
        unsigned int framebuffer = level == GLFG_LEVELS ? fg->field_fb[GLFG_LEVELS] : fg->field_fb[level];

        if (level == GLFG_LEVELS && !fg->field_newest) continue;
        if (level == 0 && fg->field_newest) continue;
        f.BindFramebuffer( GLPFX_READ_FRAMEBUFFER, framebuffer );
        glReadPixels_( 0, 0, w, h, GLPFX_RGBA, GLFG_FLOAT, data );
        printf( "level %d (%dx%d) row %d:", at, w, h, y );
        for (int x = 0; x < w && x < 48; x++)
            printf( " %.1f,%.1f/%.2f", data[(y * w + x) * 4] * W, data[(y * w + x) * 4 + 1] * H,
                    data[(y * w + x) * 4 + 2] );
        printf( "\n" );
    }
    f.BindFramebuffer( GLPFX_READ_FRAMEBUFFER, 0 );
}


/* Two frames through frame generation, the first having nothing before it:
 * the frame made between them is read into made. */
static void make_between( struct gl_framegen *fg, image a, image b )
{

    gl_framegen_reset( fg );
    show( a );
    generate( fg, W, H, 0 );
    no_error();
    show( b );
    generate( fg, W, H, 1 );
    no_error();
    read_back( made );
    print_cut( fg, "these two" );
}

/* A turn of the camera: the scene moves by dx, dy between the frames. The
 * frame made halfway is the scene cut halfway, but for the edges where what
 * comes into view is in one frame only. */
static double test_pan( struct gl_framegen *fg, int dx, int dy, double limit )
{
    int x0 = 200, y0 = 150, margin = (abs( dx ) > abs( dy ) ? abs( dx ) : abs( dy )) / 2 + 6;
    double with, without;

    cut( earlier, scene, x0, y0 );
    cut( later, scene, x0 + dx, y0 + dy );
    cut( truth, scene, x0 + dx / 2, y0 + dy / 2 );
    make_between( fg, earlier, later );
    mean_of( mean, earlier, later );
    with = difference( made, truth, margin, margin, W - margin, H - margin );
    without = difference( mean, truth, margin, margin, W - margin, H - margin );
    printf( "pan %+d,%+d: %.2f off the frame halfway, the plain mean %.2f\n", dx, dy, with, without );
    QUALITY( with < limit );
    if (dx || dy) QUALITY( with < 0.15 * without );
    return with;
}

/* The camera turning on through three frames: the second frame made also has
 * the motion found for the first to go on from. */
static void test_steady_pan( struct gl_framegen *fg )
{
    image third;
    double first, second;

    cut( earlier, scene, 100, 100 );
    cut( later, scene, 124, 110 );
    cut( third, scene, 148, 120 );
    make_between( fg, earlier, later );
    cut( truth, scene, 112, 105 );
    first = difference( made, truth, 20, 20, W - 20, H - 20 );
    show( third );
    generate( fg, W, H, 1 );
    no_error();
    read_back( made );
    cut( truth, scene, 136, 115 );
    second = difference( made, truth, 20, 20, W - 20, H - 20 );
    printf( "steady pan: %.2f and then %.2f off the frames halfway\n", first, second );
    QUALITY( first < 4.0 && second < 3.0 );
}

/* The heads-up display stays where it is while the scene turns under it:
 * still in the frame made halfway, not dragged along. */
static void test_hud( struct gl_framegen *fg )
{
    int last = GLFG_STILL_FRAMES + 2;
    double hud, rest, first_hud;

    cut( earlier, scene, 200, 150 );
    cut( later, scene, 230, 140 );
    cut( truth, scene, 215, 145 );
    draw_hud( earlier );
    draw_hud( later );
    draw_hud( truth );
    make_between( fg, earlier, later );
    first_hud = difference( made, truth, 8, 8, 104, 40 );
    /* Seen for long enough, as a game's always is. */
    gl_framegen_reset( fg );
    for (int i = 0; i <= last; i++)
    {
        cut( later, scene, 100 + 10 * i, 200 - 4 * i );
        draw_hud( later );
        show( later );
        generate( fg, W, H, i > 0 );
        no_error();
    }
    read_back( made );
    cut( truth, scene, 100 + 10 * last - 5, 200 - 4 * last + 2 );
    draw_hud( truth );
    dump( "hud-later", later );
    dump( "hud-made", made );
    dump( "hud-truth", truth );
    hud = difference( made, truth, 8, 8, 104, 40 );
    rest = difference( made, truth, 120, 30, W - 30, H - 30 );
    printf( "heads-up display over a turn: %.2f off over it at first, then %.2f, %.2f over the scene\n", first_hud,
            hud, rest );
    QUALITY( first_hud < 6.0 && hud < 1.0 && rest < 3.0 );
}

/* A crosshair too thin for any patch to see over a turning scene: once it
 * has stayed still for long enough, it stays in the frames made too, rather
 * than being dragged along or lost every other frame. */
static void test_crosshair( struct gl_framegen *fg )
{
    int last = GLFG_STILL_FRAMES + 2;
    double cross, rest;

    gl_framegen_reset( fg );
    for (int i = 0; i <= last; i++)
    {
        cut( later, scene, 100 + 6 * i, 100 + 2 * i );
        draw_cross( later );
        show( later );
        generate( fg, W, H, i > 0 );
        no_error();
    }
    read_back( made );
    cut( truth, scene, 100 + 6 * last - 3, 100 + 2 * last - 1 );
    draw_cross( truth );
    dump( "cross-later", later );
    dump( "cross-made", made );
    dump( "cross-truth", truth );
    cut( earlier, scene, 100 + 6 * (last - 1), 100 + 2 * (last - 1) );
    draw_cross( earlier );
    mean_of( mean, earlier, later );
    cross = difference( made, truth, 150, 80, 172, 102 );
    rest = difference( made, truth, 20, 20, 140, 70 );
    printf( "a crosshair over a turn, after %d frames: %.2f off around it (the plain mean %.2f), %.2f over the "
            "scene, %.2f over the crosshair itself\n", last + 1, cross, difference( mean, truth, 150, 80, 172, 102 ),
            rest, difference( made, truth, 160, 80, 162, 101 ) );
    QUALITY( cross < 6.0 && rest < 3.0 && difference( made, truth, 160, 80, 162, 101 ) < 1.0 );
}

/* A thing moving over a still scene: halfway, it is halfway. What it covers
 * and uncovers on its way is in one frame only, and around its edges the
 * frame made may show both, as the plain mean does everywhere. */
static void test_moving_thing( struct gl_framegen *fg, int step )
{
    double thing, around, around_mean, still;

    cut( earlier, scene, 300, 200 );
    memcpy( later, earlier, sizeof(image) );
    memcpy( truth, earlier, sizeof(image) );
    draw_box( earlier, 100, 70 );
    draw_box( later, 100 + step, 70 );
    draw_box( truth, 100 + step / 2, 70 );
    make_between( fg, earlier, later );
    mean_of( mean, earlier, later );
    if (step == 40)
    {
        print_fields( fg, 90 );
        dump( "thing-earlier", earlier );
        dump( "thing-later", later );
        dump( "thing-made", made );
        dump( "thing-truth", truth );
    }
    thing = difference( made, truth, 104 + step / 2, 74, 136 + step / 2, 106 );
    around = difference( made, truth, 90, 60, 150 + step, 120 );
    around_mean = difference( mean, truth, 90, 60, 150 + step, 120 );
    still = difference( made, truth, 0, 130, W, H );
    printf( "a thing moving %d pixels: %.2f off over it, %.2f around it (the plain mean %.2f), %.2f over the still "
            "scene\n", step, thing, around, around_mean, still );
    QUALITY( thing < 8.0 && around < 0.75 * around_mean && still < 1.5 );
}

/* A change of scene: nothing in one frame is in the other, and the frame made
 * is, near enough, the plain mean of the two, never anything else. */
static void test_cut( struct gl_framegen *fg )
{
    double off;

    cut( earlier, scene, 50, 50 );
    cut( later, other_scene, 300, 200 );
    make_between( fg, earlier, later );
    mean_of( mean, earlier, later );
    off = difference( made, mean, 0, 0, W, H );
    printf( "change of scene: %.2f off the plain mean of the two\n", off );
    QUALITY( off < 8.0 );
}

/* Frames only kept (make 0, as the adaptive mode keeps them while the game is
 * fast enough): the back buffer keeps the program's frame, and the next frame
 * made comes from the two before it. */
static void test_kept_only( struct gl_framegen *fg )
{
    char error[512];
    int made_one;

    cut( earlier, scene, 200, 150 );
    cut( later, scene, 208, 154 );
    gl_framegen_reset( fg );
    show( earlier );
    generate( fg, W, H, 0 );
    show( later );
    made_one = gl_framegen_generate( &f, fg, W, H, 0, error, sizeof(error) );
    assert( !made_one && !error[0] );
    no_error();
    read_back( kept );
    assert( !memcmp( kept, later, sizeof(image) ) );
    cut( earlier, scene, 216, 158 );
    show( earlier );
    generate( fg, W, H, 1 );
    read_back( made );
    cut( truth, scene, 212, 156 );
    printf( "kept without making, then made: %.2f off the frame halfway\n", difference( made, truth, 10, 10, W - 10, H - 10 ) );
    QUALITY( difference( made, truth, 10, 10, W - 10, H - 10 ) < 3.0 );
}

/* The program's frame back into the back buffer after the made one went. */
static void test_restore( struct gl_framegen *fg )
{
    cut( earlier, scene, 0, 0 );
    cut( later, scene, 10, 6 );
    make_between( fg, earlier, later );
    show( earlier );  /* what a present leaves in the back buffer is not to be counted on */
    gl_framegen_restore( &f, fg );
    no_error();
    read_back( kept );
    assert( !memcmp( kept, later, sizeof(image) ) );
}

/* Everything the passes set is put back, units 1 to 3 included, and the
 * program's own error is left for it to find. */
static void test_state( struct gl_framegen *fg )
{
    unsigned int textures[4], samplers[4], framebuffer, array, program;
    int viewport[4], value;
    unsigned char mask[4];
    char error[512];

    f.GenTextures( 4, textures );
    glGenSamplers_( 4, samplers );
    for (unsigned int i = 0; i < 4; i++)
    {
        f.ActiveTexture( GLPFX_TEXTURE0 + i );
        f.BindTexture( GLPFX_TEXTURE_2D, textures[i] );
        f.TexImage2D( GLPFX_TEXTURE_2D, 0, GLPFX_RGBA8, 4, 4, 0, GLPFX_RGBA, GLPFX_UNSIGNED_BYTE, NULL );
        f.BindSampler( i, samplers[i] );
    }
    f.ActiveTexture( GLPFX_TEXTURE0 + 2 );
    f.GenFramebuffers( 1, &framebuffer );
    f.BindFramebuffer( GLPFX_READ_FRAMEBUFFER, framebuffer );
    f.FramebufferTexture2D( GLPFX_READ_FRAMEBUFFER, GLPFX_COLOR_ATTACHMENT0, GLPFX_TEXTURE_2D, textures[0], 0 );
    f.GenVertexArrays( 1, &array );
    f.BindVertexArray( array );
    program = gl_postfx_program( &f, gl_postfx_rcas, error, sizeof(error) );
    f.UseProgram( program );
    f.Viewport( 3, 5, 40, 30 );
    f.ColorMask( 1, 0, 1, 0 );
    f.Enable( GLPFX_BLEND );
    f.Enable( GLPFX_DEPTH_TEST );
    f.Enable( GLPFX_SCISSOR_TEST );
    f.Enable( GLPFX_CULL_FACE );
    f.Enable( GLPFX_FRAMEBUFFER_SRGB );
    f.ReadBuffer( GLPFX_COLOR_ATTACHMENT0 );

    cut( earlier, scene, 0, 0 );
    cut( later, scene, 4, 2 );
    gl_framegen_reset( fg );
    show( earlier );
    f.BindFramebuffer( GLPFX_READ_FRAMEBUFFER, framebuffer );
    generate( fg, W, H, 0 );
    show( later );
    f.BindFramebuffer( GLPFX_READ_FRAMEBUFFER, framebuffer );
    /* The game's own error, waiting for it to ask: left there. */
    f.Enable( 0xffff );
    generate( fg, W, H, 1 );
    gl_framegen_restore( &f, fg );
    assert( f.GetError() == 0x0500 /* GL_INVALID_ENUM */ );
    no_error();

    f.GetIntegerv( GLPFX_READ_FRAMEBUFFER_BINDING, &value ); assert( value == (int)framebuffer );
    f.GetIntegerv( GLPFX_READ_BUFFER, &value ); assert( value == GLPFX_COLOR_ATTACHMENT0 );
    f.GetIntegerv( GLPFX_DRAW_FRAMEBUFFER_BINDING, &value ); assert( value == 0 );
    f.GetIntegerv( GLPFX_VERTEX_ARRAY_BINDING, &value ); assert( value == (int)array );
    f.GetIntegerv( GLPFX_CURRENT_PROGRAM, &value ); assert( value == (int)program );
    f.GetIntegerv( GLPFX_ACTIVE_TEXTURE, &value ); assert( value == GLPFX_TEXTURE0 + 2 );
    for (unsigned int i = 0; i < 4; i++)
    {
        f.ActiveTexture( GLPFX_TEXTURE0 + i );
        f.GetIntegerv( GLPFX_TEXTURE_BINDING_2D, &value ); assert( value == (int)textures[i] );
        f.GetIntegerv( GLPFX_SAMPLER_BINDING, &value ); assert( value == (int)samplers[i] );
    }
    f.GetIntegerv( GLPFX_VIEWPORT, viewport );
    assert( viewport[0] == 3 && viewport[1] == 5 && viewport[2] == 40 && viewport[3] == 30 );
    f.GetBooleanv( GLPFX_COLOR_WRITEMASK, mask );
    assert( mask[0] && !mask[1] && mask[2] && !mask[3] );
    assert( f.IsEnabled( GLPFX_BLEND ) && f.IsEnabled( GLPFX_DEPTH_TEST ) && f.IsEnabled( GLPFX_SCISSOR_TEST ) &&
            f.IsEnabled( GLPFX_CULL_FACE ) && f.IsEnabled( GLPFX_FRAMEBUFFER_SRGB ) &&
            !f.IsEnabled( GLPFX_STENCIL_TEST ) );
    no_error();

    /* Back to a plain state for what follows. */
    for (unsigned int i = 0; i < 4; i++)
    {
        f.ActiveTexture( GLPFX_TEXTURE0 + i );
        f.BindSampler( i, 0 );
        f.BindTexture( GLPFX_TEXTURE_2D, 0 );
    }
    f.ActiveTexture( GLPFX_TEXTURE0 );
    f.BindFramebuffer( GLPFX_READ_FRAMEBUFFER, 0 );
    f.UseProgram( 0 );
    f.BindVertexArray( 0 );
    f.Viewport( 0, 0, W, H );
    f.ColorMask( 1, 1, 1, 1 );
    f.Disable( GLPFX_BLEND );
    f.Disable( GLPFX_DEPTH_TEST );
    f.Disable( GLPFX_SCISSOR_TEST );
    f.Disable( GLPFX_CULL_FACE );
    f.Disable( GLPFX_FRAMEBUFFER_SRGB );
}

/* Fixed function's alpha test, left on by the game: the frame made is the one
 * made without it. */
static void test_alpha_test( struct gl_framegen *fg )
{
    void (*glAlphaFunc_)( unsigned int, float ) = get( "glAlphaFunc" );

    cut( earlier, scene, 0, 0 );
    cut( later, scene, 4, 2 );
    make_between( fg, earlier, later );
    memcpy( kept, made, sizeof(kept) );
    glAlphaFunc_( 0x0200 /* GL_NEVER */, 0 );
    f.Enable( GLPFX_ALPHA_TEST );
    make_between( fg, earlier, later );
    assert( f.IsEnabled( GLPFX_ALPHA_TEST ) );
    f.Disable( GLPFX_ALPHA_TEST );
    glAlphaFunc_( 0x0207 /* GL_ALWAYS */, 0 );
    assert( !memcmp( kept, made, sizeof(kept) ) );
}

/* Names the program deleted are made again, a new size starts the frames
 * over, and a frame too small gets nothing made. */
static void test_names_and_sizes( struct gl_framegen *fg )
{

    cut( earlier, scene, 0, 0 );
    cut( later, scene, 6, 0 );
    make_between( fg, earlier, later );
    f.DeleteProgram( fg->search );
    f.DeleteTextures( 2, fg->color );
    show( earlier );
    generate( fg, W, H, 0 );  /* the frame before was lost with it */
    show( later );
    generate( fg, W, H, 1 );
    no_error();
    show( earlier );
    generate( fg, W - 32, H - 20, 0 );  /* a new size */
    show( later );
    generate( fg, W - 32, H - 20, 1 );
    generate( fg, 48, 40, 0 );  /* too small */
    no_error();
}

int main( void )
{
    static const EGLint config_attribs[] = { EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8,
                                             EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8, EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT,
                                             EGL_NONE };
    static const EGLint surface_attribs[] = { EGL_WIDTH, W, EGL_HEIGHT, H, EGL_NONE };
    PFNEGLGETPLATFORMDISPLAYEXTPROC get_display = (void *)eglGetProcAddress( "eglGetPlatformDisplayEXT" );
    EGLDisplay display = get_display ? get_display( EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, NULL )
                                     : EGL_NO_DISPLAY;
    static struct gl_framegen fg;
    EGLConfig config;
    EGLint count = 0;
    EGLSurface surface;
    EGLContext context;

    setvbuf( stdout, NULL, _IONBF, 0 );
    if (display == EGL_NO_DISPLAY || !eglInitialize( display, NULL, NULL ) || !eglBindAPI( EGL_OPENGL_API ) ||
        !eglChooseConfig( display, config_attribs, &config, 1, &count ) || !count)
    {
        printf( "gl_framegen: no OpenGL driver on this host, nothing run\n" );
        return 0;
    }
    surface = eglCreatePbufferSurface( display, config, surface_attribs );
    context = eglCreateContext( display, config, EGL_NO_CONTEXT, NULL );  /* compatibility, as old games have */
    assert( surface != EGL_NO_SURFACE && context != EGL_NO_CONTEXT );
    if (!eglMakeCurrent( display, surface, surface, context )) abort();
    printf( "gl_framegen: %s, %s\n",
            (const char *)((const unsigned char *(*)(unsigned int))get( "glGetString" ))( 0x1F01 ),
            (const char *)((const unsigned char *(*)(unsigned int))get( "glGetString" ))( 0x1F02 ) );

    if (!gl_postfx_load( &f, get )) abort();
    glReadPixels_ = get( "glReadPixels" );
    glTexSubImage2D_ = get( "glTexSubImage2D" );
    glGenSamplers_ = get( "glGenSamplers" );
    glFinish_ = get( "glFinish" );
    make_scene( scene );
    make_scene( other_scene );

    test_pan( &fg, 0, 0, 0.5 );
    test_pan( &fg, 8, 4, 3.0 );
    test_pan( &fg, -14, 10, 4.0 );
    test_pan( &fg, 40, -16, 3.0 );
    test_pan( &fg, -90, 30, 4.0 );
    test_steady_pan( &fg );
    test_hud( &fg );
    test_crosshair( &fg );
    test_moving_thing( &fg, 12 );
    test_moving_thing( &fg, 40 );
    test_cut( &fg );
    test_kept_only( &fg );
    test_restore( &fg );
    test_state( &fg );
    test_alpha_test( &fg );
    test_names_and_sizes( &fg );
    glFinish_();
    if (quality_failures) printf( "gl_framegen: %d quality checks failed\n", quality_failures );
    else printf( "gl_framegen: turns, a steady turn, a still display and crosshair, moving things, a change of "
                 "scene, the program's frame and state, names it deleted and new sizes passed\n" );
    return 0;
}
