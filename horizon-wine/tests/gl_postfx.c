/* The post-processing passes of an OpenGL program's frame (source/gl_postfx.h),
 * run over Mesa on the host: a compatibility context, as old games make, in
 * a pbuffer of the surfaceless platform, and for the pictures EASU puts in
 * their place a core one that shares its objects too, as win32u's own does.
 *
 *   cc -std=gnu11 -Wall -Wextra -Werror -O1 -g -I source tests/gl_postfx.c -lEGL -lm -o /tmp/gl_postfx
 *
 * Without a GL driver (no EGL display, or no pbuffer config) it says so and
 * passes: the host may have none.
 */
#include <assert.h>
#include <stdlib.h>
#include <EGL/egl.h>
#include <EGL/eglext.h>

#define SCANLINES_GL
#include "gl_postfx.h"
#include "picture_place.h"
#include "fsr_reference.h"

#include "../source/scanlines.h"

#define W 96
#define H 64
#define PICTURE_MAX 128

static struct gl_postfx_funcs f;
static void (*glClearColor_)( float, float, float, float );
static void (*glClear_)( unsigned int );
static void (*glReadPixels_)( int, int, int, int, unsigned int, unsigned int, void * );
static void (*glBegin_)( unsigned int );
static void (*glEnd_)( void );
static void (*glVertex2f_)( float, float );
static void (*glColor3f_)( float, float, float );
static void (*glScissor_)( int, int, int, int );
static void (*glGenSamplers_)( int, unsigned int * );
static void (*glFinish_)( void );

static void *get( const char *name )
{
    return (void *)eglGetProcAddress( name );
}

static unsigned char pixels[H][W][4];
static EGLDisplay display;
static EGLSurface surface;

static void read_back( void )
{
    glReadPixels_( 0, 0, W, H, GLPFX_RGBA, GLPFX_UNSIGNED_BYTE, pixels );
}

/* A white triangle over black, with a long shallow edge, drawn without any
 * smoothing: only black and white pixels. */
static void draw_edge( void )
{
    glClearColor_( 0, 0, 0, 1 );
    glClear_( GLPFX_COLOR_BUFFER_BIT );
    glColor3f_( 1, 1, 1 );
    glBegin_( GLPFX_TRIANGLES );
    glVertex2f_( -1.0f, -1.0f );
    glVertex2f_( 1.0f, -0.6f );
    glVertex2f_( -1.0f, 0.9f );
    glEnd_();
}

static unsigned int grey_pixels( void )
{
    unsigned int count = 0;

    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++)
            count += pixels[y][x][0] > 8 && pixels[y][x][0] < 247;
    return count;
}

static void no_error( void )
{
    unsigned int error = f.GetError();

    if (error) fprintf( stderr, "GL error 0x%x\n", error );
    assert( !error );
}

static void test_fxaa( struct gl_postfx *fx )
{
    char error[512];
    unsigned int before, after;

    draw_edge();
    read_back();
    before = grey_pixels();
    assert( gl_postfx_apply( &f, fx, W, H, GL_POSTFX_AA_FXAA, 0, error, sizeof(error) ) );
    if (error[0]) fprintf( stderr, "%s\n", error );
    no_error();
    read_back();
    after = grey_pixels();
    printf( "FXAA: %u grey pixels along the edge, %u before\n", after, before );
    assert( before == 0 && after > 20 );
    /* Far from the edge nothing moves. */
    assert( pixels[2][2][0] == 255 && pixels[H - 2][W - 2][0] == 0 );
}

/* A picture of half the surface's size, in its corner. */
static const struct gl_postfx_picture half = { .width = W / 2, .height = H / 2 };
static void draw_corner_picture( void );

static int black_or_white( void )
{
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++)
            if (pixels[y][x][0] != 0 && pixels[y][x][0] != 255) return 0;
    return 1;
}

/* CMAA2: the steps of the triangle's edges are blended, with values between
 * black and white, and nothing far from them changes; a straight edge stays
 * as hard as it was. */
static void test_cmaa2( struct gl_postfx *fx )
{
    char error[512];
    unsigned int before, after;

    draw_edge();
    read_back();
    before = grey_pixels();
    assert( gl_postfx_apply( &f, fx, W, H, GL_POSTFX_AA_CMAA2, 0, error, sizeof(error) ) );
    if (error[0]) fprintf( stderr, "%s\n", error );
    assert( !error[0] && fx->aa == GL_POSTFX_AA_CMAA2 && !fx->cmaa2_failed );
    no_error();
    read_back();
    after = grey_pixels();
    printf( "CMAA2: %u grey pixels along the edge, %u before\n", after, before );
    assert( before == 0 && after > 20 );
    assert( pixels[2][2][0] == 255 && pixels[H - 2][W - 2][0] == 0 );
    /* Grey stays grey, but for blue's one bit less (R11G11B10). */
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++)
            assert( pixels[y][x][0] == pixels[y][x][1] && abs( pixels[y][x][1] - pixels[y][x][2] ) <= 2 );

    /* The same frame again: the lists of the last are not taken for this
     * one's. */
    draw_edge();
    assert( gl_postfx_apply( &f, fx, W, H, GL_POSTFX_AA_CMAA2, 0, error, sizeof(error) ) );
    no_error();
    read_back();
    assert( grey_pixels() == after );

    /* A straight edge, white on the left and black on the right. */
    f.Enable( GLPFX_SCISSOR_TEST );
    glScissor_( 0, 0, W / 2 + 1, H );
    glClearColor_( 1, 1, 1, 1 );
    glClear_( GLPFX_COLOR_BUFFER_BIT );
    glScissor_( W / 2 + 1, 0, W, H );
    glClearColor_( 0, 0, 0, 1 );
    glClear_( GLPFX_COLOR_BUFFER_BIT );
    f.Disable( GLPFX_SCISSOR_TEST );
    assert( gl_postfx_apply( &f, fx, W, H, GL_POSTFX_AA_CMAA2, 0, error, sizeof(error) ) );
    no_error();
    read_back();
    assert( black_or_white() && pixels[0][W / 2][0] == 255 && pixels[0][W / 2 + 1][0] == 0 );

    /* Before EASU and RCAS, at the picture's size. */
    draw_corner_picture();
    assert( gl_postfx_apply_scaled( &f, fx, W, H, &half, GL_POSTFX_AA_CMAA2, 1, gl_postfx_rcas_strength( 0.8f ),
                                    error, sizeof(error) ) );
    no_error();
    assert( fx->aa == GL_POSTFX_AA_CMAA2 && fx->cmaa2_width == W / 2 && fx->cmaa2_height == H / 2 );
    read_back();
    assert( pixels[H - 1][W - 1][0] == pixels[H - 1][W - 1][2] && pixels[H - 1][W - 1][1] == pixels[H - 1][W - 1][0] );
    assert( abs( pixels[H / 2][4][0] - 51 ) <= 1 && abs( pixels[H / 2][W - 4][0] - 204 ) <= 1 );
}

/* Without compute shaders, CMAA2 gives way to FXAA, which says why once. */
static void test_cmaa2_fallback( void )
{
    struct gl_postfx_funcs without = f;
    struct gl_postfx fx = {0};
    char error[512];

    without.DispatchCompute = NULL;
    draw_edge();
    assert( gl_postfx_apply( &without, &fx, W, H, GL_POSTFX_AA_CMAA2, 0, error, sizeof(error) ) );
    printf( "CMAA2 without compute shaders: %s\n", error );
    assert( strstr( error, "CMAA2 off for this context, FXAA instead: " ) && fx.cmaa2_failed && fx.aa == GL_POSTFX_AA_FXAA );
    no_error();
    read_back();
    assert( grey_pixels() > 20 );
    draw_edge();
    assert( gl_postfx_apply( &without, &fx, W, H, GL_POSTFX_AA_CMAA2, 0, error, sizeof(error) ) );
    assert( !error[0] && fx.aa == GL_POSTFX_AA_FXAA );
    no_error();
    assert( !strcmp( gl_postfx_aa_name( GL_POSTFX_AA_CMAA2 ), "CMAA2" ) &&
            !strcmp( gl_postfx_aa_name( GL_POSTFX_AA_FXAA ), "FXAA" ) && !gl_postfx_aa_name( GL_POSTFX_AA_OFF )[0] );
}

static void test_rcas( struct gl_postfx *fx )
{
    char error[512];
    unsigned char before[W];

    /* A soft step: columns from dark to light over eight pixels. */
    for (int x = 0; x < W; x++)
    {
        float v = x < 44 ? 0.25f : x >= 52 ? 0.75f : 0.25f + (x - 44) * (0.5f / 8);

        glScissor_( x, 0, 1, H );
        f.Enable( GLPFX_SCISSOR_TEST );
        glClearColor_( v, v, v, 1 );
        glClear_( GLPFX_COLOR_BUFFER_BIT );
    }
    f.Disable( GLPFX_SCISSOR_TEST );
    read_back();
    for (int x = 0; x < W; x++) before[x] = pixels[H / 2][x][0];
    assert( gl_postfx_apply( &f, fx, W, H, GL_POSTFX_AA_OFF, gl_postfx_rcas_strength( 1.0f ), error, sizeof(error) ) );
    no_error();
    read_back();
    printf( "RCAS: the slope's ends %u %u | %u %u, before %u %u | %u %u\n",
            pixels[H / 2][43][0], pixels[H / 2][44][0], pixels[H / 2][52][0], pixels[H / 2][53][0],
            before[43], before[44], before[52], before[53] );
    /* Flat parts and the even slope stay as they were; where the slope meets
     * them the dark end gets darker and the light end lighter, within what
     * RCAS allows. */
    assert( abs( pixels[H / 2][10][0] - before[10] ) <= 1 && abs( pixels[H / 2][80][0] - before[80] ) <= 1 );
    assert( abs( pixels[H / 2][48][0] - before[48] ) <= 1 );
    assert( pixels[H / 2][44][0] < before[44] - 4 && pixels[H / 2][52][0] > before[52] + 4 );
    assert( pixels[H / 2][44][0] >= 40 && pixels[H / 2][52][0] <= 215 );
    /* 0 is none at all. */
    assert( !gl_postfx_apply( &f, fx, W, H, GL_POSTFX_AA_OFF, gl_postfx_rcas_strength( 0 ), error, sizeof(error) ) );
}

/* A game in a mode below the screen's draws its picture into the bottom-left
 * corner of a surface of the screen's size: EASU enlarges it over the whole
 * surface. A hard edge between two greys in a picture of half the size. */
static void draw_corner_picture( void )
{
    /* What is outside the picture is the game's to leave: red, overwritten. */
    f.Disable( GLPFX_SCISSOR_TEST );
    glClearColor_( 1, 0, 0, 1 );
    glClear_( GLPFX_COLOR_BUFFER_BIT );
    f.Enable( GLPFX_SCISSOR_TEST );
    glScissor_( 0, 0, W / 4, H / 2 );
    glClearColor_( 0.2f, 0.2f, 0.2f, 1 );
    glClear_( GLPFX_COLOR_BUFFER_BIT );
    glScissor_( W / 4, 0, W / 4, H / 2 );
    glClearColor_( 0.8f, 0.8f, 0.8f, 1 );
    glClear_( GLPFX_COLOR_BUFFER_BIT );
    f.Disable( GLPFX_SCISSOR_TEST );
}

static void test_easu( struct gl_postfx *fx )
{
    char error[512];
    int viewport[4];

    draw_corner_picture();
    f.Viewport( 0, 0, W / 2, H / 2 );  /* the game's own */
    assert( gl_postfx_apply_scaled( &f, fx, W, H, &half, GL_POSTFX_AA_OFF, 1, 0, error, sizeof(error) ) );
    if (error[0]) fprintf( stderr, "%s\n", error );
    no_error();
    f.GetIntegerv( GLPFX_VIEWPORT, viewport );
    assert( viewport[0] == 0 && viewport[1] == 0 && viewport[2] == W / 2 && viewport[3] == H / 2 );
    f.Viewport( 0, 0, W, H );
    read_back();
    printf( "EASU: columns 45-50 of the surface %u %u %u %u %u %u, from a picture of %dx%d\n",
            pixels[H / 2][45][0], pixels[H / 2][46][0], pixels[H / 2][47][0], pixels[H / 2][48][0],
            pixels[H / 2][49][0], pixels[H / 2][50][0], W / 2, H / 2 );
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++)
        {
            const unsigned char *p = pixels[y][x];

            /* Every pixel of the surface is the picture's, grey, and every
             * row alike: nothing red is left. */
            assert( p[0] == p[1] && p[1] == p[2] && p[0] == pixels[0][x][0] );
            /* Flat parts stay flat, and the edge stays within its two greys:
             * EASU does not ring. */
            if (x <= 46) assert( abs( p[0] - 51 ) <= 1 );
            else if (x >= 49) assert( abs( p[0] - 204 ) <= 1 );
            else assert( p[0] > 52 && p[0] < 203 );
        }
    assert( pixels[0][47][0] < pixels[0][48][0] );

    /* With FXAA before it and RCAS after, into a texture of the surface's
     * size between them. */
    draw_corner_picture();
    assert( gl_postfx_apply_scaled( &f, fx, W, H, &half, GL_POSTFX_AA_FXAA, 1, gl_postfx_rcas_strength( 0.8f ),
                                    error, sizeof(error) ) );
    no_error();
    assert( fx->width == W / 2 && fx->height == H / 2 && fx->mid_width == W / 2 && fx->up_width == W && fx->up_height == H );
    read_back();
    assert( pixels[H - 1][W - 1][0] == pixels[H - 1][W - 1][2] && pixels[H - 1][W - 1][1] == pixels[H - 1][W - 1][0] );
    /* A picture of the surface's size is not enlarged, nor is one the surface
     * cannot hold: with nothing else to do, nothing is drawn. */
    {
        const struct gl_postfx_picture all = { .width = W, .height = H }, higher = { .width = W / 2, .height = H + 8 };

        assert( !gl_postfx_apply_scaled( &f, fx, W, H, &all, GL_POSTFX_AA_OFF, 1, 0, error, sizeof(error) ) );
        assert( !gl_postfx_apply_scaled( &f, fx, W, H, &higher, GL_POSTFX_AA_OFF, 1, 0, error, sizeof(error) ) );
    }
    assert( !gl_postfx_apply_scaled( &f, fx, W, H, &half, GL_POSTFX_AA_OFF, 0, 0, error, sizeof(error) ) );
}

/* Pictures of other sizes and shapes than the surface's, over the place the
 * "Picture of another mode" setting gives them (source/picture_place.h): with
 * black beside it, past the surface's edges, and by another ratio each way.
 * From the surface's corner, and from a framebuffer with more in it than the
 * picture, as display mode emulation has them: also one the surface could not
 * hold. Every pixel of the surface is what FSR's own arithmetic makes of the
 * picture there, and black where there is none. The program draws it in a
 * context of its own, and win32u shows it in another. */
static void test_place( struct gl_postfx *fx, const char *context, EGLContext drawn, EGLContext shown_in )
{
    static const struct { int width, height, mode; const char *what; } cases[] =
    {
        { 32, 32, PICTURE_WHOLE, "whole" },
        { 32, 32, PICTURE_EDGES, "edges cropped" },
        { 32, 32, PICTURE_STRETCHED, "stretched" },
        { 48, 20, PICTURE_WHOLE, "a wide one, whole" },
        { 40, 30, PICTURE_STRETCHED, "stretched" },
        { 80, 72, PICTURE_STRETCHED, "higher than the surface, stretched" },
        { 80, 72, PICTURE_EDGES, "higher than the surface, edges cropped" },
    };
    void (*delete_textures)( int, const unsigned int * ) = get( "glDeleteTextures" );
    void (*delete_framebuffers)( int, const unsigned int * ) = get( "glDeleteFramebuffers" );
    static unsigned char made[PICTURE_MAX * PICTURE_MAX * 4], green[PICTURE_MAX * PICTURE_MAX * 4];
    static unsigned char smoothed[PICTURE_MAX * PICTURE_MAX * 4], enlarged[H][W][4];
    static double colours[2][PICTURE_MAX * PICTURE_MAX][3];
    struct cpu_picture picture = { .at = colours[0] }, shown = { .at = colours[1] };
    double worst[2] = {0};
    char error[512];
    int runs = 0;

    for (unsigned int i = 0; i < sizeof(green); i++) green[i] = i % 4 == 1 || i % 4 == 3 ? 255 : 0;
    for (unsigned int c = 0; c < sizeof(cases) / sizeof(cases[0]); c++)
        for (int way = 0; way < 12; way++)
        {
            /* 0 the surface's corner, 1 a framebuffer, 2 one kept as sRGB. */
            const int from = way % 3, rcas = way / 3 % 2, aa = way / 6;
            const int w = cases[c].width, h = cases[c].height, stride = w + 9, rows = h + 5;
            const float strength = rcas ? gl_postfx_rcas_strength( 0.4f ) : 0;
            const struct picture_scale scale = picture_scale( cases[c].mode, 0, w, h, W, H );
            struct gl_postfx_picture shows = { .width = w, .height = h };
            unsigned int textures[2], framebuffer;
            int left, right, bottom, top, value, moved = 0;

            if (!from && h > H) continue;  /* the surface cannot hold it */
            shows.place_width = (w * scale.num_x + scale.den_x / 2) / scale.den_x;
            shows.place_height = (h * scale.num_y + scale.den_y / 2) / scale.den_y;
            shows.x = (int)floor( (W - shows.place_width) / 2.0 );
            shows.y = (int)floor( (H - shows.place_height) / 2.0 );
            assert( picture_is_for_easu( w, h, shows.place_width, shows.place_height ) );

            /* Edges of every direction, a slope and some noise, another in each
             * colour. What is beside the picture, white and pink, is not to be
             * seen, nor the other colour attachment's green. */
            srand( 7 );
            for (int y = 0; y < rows; y++)
                for (int x = 0; x < stride; x++)
                {
                    const unsigned char beside[4] = { 255, x & 1 ? 255 : 0, 255, 255 };
                    const unsigned char inside[4] = { (hypot( x - w * 0.6, y - h * 0.4 ) < h * 0.3 ? 220 : 40) + rand() % 12,
                                                      (x + 2 * y > w ? 180 : 60) + rand() % 12,
                                                      20 + 200 * x / stride + rand() % 12, 255 };

                    memcpy( made + (y * stride + x) * 4, x < w && y < h ? inside : beside, 4 );
                }
            assert( eglMakeCurrent( display, surface, surface, drawn ) );
            f.GenTextures( 2, textures );
            f.GenFramebuffers( 1, &framebuffer );
            f.BindFramebuffer( GLPFX_READ_FRAMEBUFFER, framebuffer );
            for (int i = 0; i < 2; i++)
            {
                f.BindTexture( GLPFX_TEXTURE_2D, textures[i] );
                f.TexImage2D( GLPFX_TEXTURE_2D, 0, from == 2 ? GLPFX_SRGB8_ALPHA8 : GLPFX_RGBA8, stride, rows, 0, GLPFX_RGBA,
                              GLPFX_UNSIGNED_BYTE, i ? green : made );
                f.TexParameteri( GLPFX_TEXTURE_2D, GLPFX_TEXTURE_MIN_FILTER, GLPFX_NEAREST );
                f.FramebufferTexture2D( GLPFX_READ_FRAMEBUFFER, GLPFX_COLOR_ATTACHMENT0 + i, GLPFX_TEXTURE_2D, textures[i], 0 );
            }
            f.BindTexture( GLPFX_TEXTURE_2D, 0 );
            f.BindFramebuffer( GLPFX_READ_FRAMEBUFFER, 0 );
            no_error();
            assert( eglMakeCurrent( display, surface, surface, shown_in ) );
            f.BindFramebuffer( GLPFX_READ_FRAMEBUFFER, framebuffer );
            glClearColor_( 1, 0, 1, 1 );
            glClear_( GLPFX_COLOR_BUFFER_BIT );
            f.ReadBuffer( GLPFX_COLOR_ATTACHMENT0 );
            if (from) shows.framebuffer = framebuffer;
            else f.BlitFramebuffer( 0, 0, w, h, 0, 0, w, h, GLPFX_COLOR_BUFFER_BIT, GLPFX_NEAREST );
            f.ReadBuffer( GLPFX_COLOR_ATTACHMENT0 + 1 );  /* the program's own choice: neither read nor changed */
            f.BindFramebuffer( GLPFX_READ_FRAMEBUFFER, 0 );
            no_error();

            assert( gl_postfx_apply_scaled( &f, fx, W, H, &shows, aa ? GL_POSTFX_AA_CMAA2 : GL_POSTFX_AA_OFF, 1, strength,
                                            error, sizeof(error) ) );
            if (error[0]) fprintf( stderr, "%s\n", error );
            no_error();
            f.GetIntegerv( GLPFX_READ_FRAMEBUFFER_BINDING, &value ); assert( !value );
            f.GetIntegerv( GLPFX_DRAW_FRAMEBUFFER_BINDING, &value ); assert( !value );
            read_back();
            runs++;

            /* The picture EASU had: the program's, or what the anti-aliasing
             * at its own size made of its edges. And what it made of that,
             * which RCAS goes over. */
            if (aa)
            {
                f.BindFramebuffer( GLPFX_READ_FRAMEBUFFER, fx->aa == GL_POSTFX_AA_CMAA2 ? fx->cmaa2_fb : fx->mid_fb );
                glReadPixels_( 0, 0, w, h, GLPFX_RGBA, GLPFX_UNSIGNED_BYTE, smoothed );
            }
            f.BindFramebuffer( GLPFX_READ_FRAMEBUFFER, rcas ? fx->up_fb : 0 );
            glReadPixels_( 0, 0, W, H, GLPFX_RGBA, GLPFX_UNSIGNED_BYTE, enlarged );
            f.BindFramebuffer( GLPFX_READ_FRAMEBUFFER, framebuffer );
            f.GetIntegerv( GLPFX_READ_BUFFER, &value ); assert( value == GLPFX_COLOR_ATTACHMENT0 + 1 );
            f.BindFramebuffer( GLPFX_READ_FRAMEBUFFER, 0 );
            delete_framebuffers( 1, &framebuffer );
            delete_textures( 2, textures );
            no_error();
            picture.width = w;
            picture.height = h;
            for (int y = 0; y < h; y++)
                for (int x = 0; x < w; x++)
                {
                    const unsigned char *own = made + (y * stride + x) * 4, *had = aa ? smoothed + (y * w + x) * 4 : own;

                    moved += abs( had[0] - own[0] ) > 8 || abs( had[1] - own[1] ) > 8;
                    for (int k = 0; k < 3; k++) picture.at[y * w + x][k] = had[k] / 255.0;
                }
            assert( aa ? moved > 10 && moved < w * h / 2 : !moved );

            /* Of the surface RCAS reads only what the place has of it. */
            left = shows.x > 0 ? shows.x : 0;
            bottom = shows.y > 0 ? shows.y : 0;
            right = shows.x + shows.place_width < W ? shows.x + shows.place_width : W;
            top = shows.y + shows.place_height < H ? shows.y + shows.place_height : H;
            shown.width = right - left;
            shown.height = top - bottom;
            for (int y = bottom; y < top; y++)
                for (int x = left; x < right; x++)
                    for (int k = 0; k < 3; k++) shown.at[(y - bottom) * shown.width + x - left][k] = enlarged[y][x][k] / 255.0;
            for (int y = 0; y < H; y++)
                for (int x = 0; x < W; x++)
                {
                    const int inside = x >= left && x < right && y >= bottom && y < top;
                    double off[2] = {0}, want[3];

                    if (inside)
                        off[0] = off_easu( &picture, x - shows.x, y - shows.y, shows.place_width, shows.place_height,
                                           enlarged[y][x] );
                    else for (int k = 0; k < 3; k++) off[0] = fmax( off[0], fmax( enlarged[y][x][k], pixels[y][x][k] ) );
                    if (inside && rcas)
                    {
                        cpu_rcas( &shown, x - left, y - bottom, strength, want );
                        for (int k = 0; k < 3; k++) off[1] = fmax( off[1], fabs( pixels[y][x][k] - want[k] * 255 ) );
                    }
                    for (int pass = 0; pass < 2; pass++)
                    {
                        if (off[pass] > worst[pass]) worst[pass] = off[pass];
                        if (off[pass] <= 1) continue;
                        fprintf( stderr, "%s, %dx%d over %dx%d from %d,%d, %s%s%s: pixel %d,%d is %.1f off after %s\n",
                                 cases[c].what, w, h, shows.place_width, shows.place_height, shows.x, shows.y,
                                 from ? from == 2 ? "from an sRGB framebuffer" : "from a framebuffer" : "from the corner",
                                 aa ? ", anti-aliased" : "", rcas ? ", RCAS" : "", x, y, off[pass], pass ? "RCAS" : "EASU" );
                        assert( 0 );
                    }
                }
        }
    printf( "places (%s): %d pictures as FSR's arithmetic has them, EASU within %.2f of 255, RCAS within %.2f\n",
            context, runs, worst[0], worst[1] );
}

/* What a game leaves set at its swap comes back as it was. */
/* A program's gamma ramp over the frame: each colour by its own part of the
 * ramp, a changed one at the next frame, a plain one not at all. */
static void test_gamma( struct gl_postfx *fx )
{
    static const float exponents[2][3] = { { 0.7f, 1.0f, 1.8f }, { 0.4f, 0.7f, 0.7f } };
    float ramp[256 * 4] = {0};
    unsigned char before[W][3];
    unsigned int texture, sampler;
    char error[512];
    int value;

    f.GenTextures( 1, &texture );
    glGenSamplers_( 1, &sampler );
    f.ActiveTexture( GLPFX_TEXTURE0 + 1 );
    f.BindTexture( GLPFX_TEXTURE_2D, texture );
    f.BindSampler( 1, sampler );
    f.ActiveTexture( GLPFX_TEXTURE0 );
    for (int round = 0; round < 3; round++)
    {
        for (int x = 0; x < W; x++)
        {
            glScissor_( x, 0, 1, H );
            f.Enable( GLPFX_SCISSOR_TEST );
            glClearColor_( (float)x / (W - 1), 1 - (float)x / (W - 1), 0.5f, 1 );
            glClear_( GLPFX_COLOR_BUFFER_BIT );
        }
        f.Disable( GLPFX_SCISSOR_TEST );
        read_back();
        for (int x = 0; x < W; x++) memcpy( before[x], pixels[H / 2][x], 3 );
        for (int i = 0; i < 256 * 4; i++)
            if (i % 4 != 3) ramp[i] = round == 2 ? i / 4 / 255.0f : powf( i / 4 / 255.0f, exponents[round][i % 4] );
        assert( gl_postfx_gamma( &f, fx, W, H, ramp, error, sizeof(error) ) && !error[0] );
        no_error();
        read_back();
        for (int x = 0; x < W; x++)
            for (int c = 0; c < 3; c++)
                for (int y = 0; y < H; y += H - 1)
                    assert( pixels[y][x][c] == (int)(ramp[before[x][c] * 4 + c] * 255.0f + 0.5f) );
    }
    f.ActiveTexture( GLPFX_TEXTURE0 + 1 );
    f.GetIntegerv( GLPFX_TEXTURE_BINDING_2D, &value ); assert( value == (int)texture );
    f.GetIntegerv( GLPFX_SAMPLER_BINDING, &value ); assert( value == (int)sampler );
    f.BindSampler( 1, 0 );
    f.ActiveTexture( GLPFX_TEXTURE0 );
    printf( "gamma: two ramps and a plain one, each colour by its own\n" );
}

/* The scanlines of winnx_opengl.c (scanlines.h), blended as it does: each line
 * of the window, from its top, is the picture's times what the setting says. */
static void test_scanlines( void )
{
    void (*blend)( unsigned int, unsigned int, unsigned int, unsigned int ) = get( "glBlendFuncSeparate" );
    void (*uniform4)( int, float, float, float, float ) = get( "glUniform4f" );
    unsigned int program, array;
    struct scanlines lines;
    char error[512];

    program = gl_postfx_program( &f, scanlines_gl_fragment, error, sizeof(error) );
    if (!program) fprintf( stderr, "%s\n", error );
    assert( program );
    f.GenVertexArrays( 1, &array );
    f.BindVertexArray( array );
    f.UseProgram( program );
    assert( !scanlines_for( 0, 720, 0, &lines ) && !scanlines_for( SCANLINES_COARSE, 720, 0, &lines ) );
    assert( scanlines_for( SCANLINES_LIGHT, 720, 0, &lines ) && lines.period == 2 );
    assert( scanlines_for( SCANLINES_LIGHT | SCANLINES_COARSE, 720, 0, &lines ) && lines.period == 3 );
    assert( scanlines_for( SCANLINES_LIGHT, 1080, 0, &lines ) && lines.period == 3 );
    assert( scanlines_for( SCANLINES_LIGHT | SCANLINES_COARSE, 1080, 0, &lines ) && lines.period == 4 );
    for (int height = 720; height <= 2160; height += 360)
    {
        assert( scanlines_for( SCANLINES_MEDIUM, height, 0, &lines ) );
        glClearColor_( 0.4f, 0.6f, 1.0f, 1 );
        glClear_( GLPFX_COLOR_BUFFER_BIT );
        f.Enable( GLPFX_BLEND );
        blend( 0x0306, 0x0300, 0, 1 );  /* GL_DST_COLOR, GL_SRC_COLOR; the alpha stays */
        uniform4( f.GetUniformLocation( program, "lines" ), lines.period, lines.dark, lines.light, lines.top );
        uniform4( f.GetUniformLocation( program, "edge" ), 0, 0, 0, 0 );
        f.Uniform1f( f.GetUniformLocation( program, "height" ), H );
        f.DrawArrays( GLPFX_TRIANGLES, 0, 3 );
        f.Disable( GLPFX_BLEND );
        no_error();
        read_back();
        for (int y = 0; y < H; y++)
        {
            int line = y % (int)lines.period, brightest = 0;
            float by = 0.5f - 0.5f * cosf( 6.2831853f * line / lines.period );

            by = lines.dark + (lines.light - lines.dark) * fminf( by / lines.top, 1.0f );
            for (int k = 1; k < lines.period; k++)
                if (0.5f - 0.5f * cosf( 6.2831853f * k / lines.period ) > lines.top + 0.001f) brightest++;
            assert( !brightest );  /* no line is above what top says */
            assert( abs( pixels[H - 1 - y][W / 2][0] - (int)(102 * by + 0.5f) ) <= 1 );
            assert( abs( pixels[H - 1 - y][W / 2][1] - (int)(153 * by + 0.5f) ) <= 1 );
            assert( abs( pixels[H - 1 - y][W / 2][2] - (int)(255 * fminf( by, 1.0f ) + 0.5f) ) <= 1 );
            assert( pixels[H - 1 - y][W / 2][3] == 255 );
        }
    }
    f.UseProgram( 0 );
    f.BindVertexArray( 0 );
    printf( "scanlines: of whole lines on every screen, dark and brighter ones as asked\n" );
}

/* What screen_edge says, worked out here. */
static float edge_at( const struct scanlines *lines, int x, int y )
{
    float fx = fabsf( x + 0.5f - W / 2.0f ), fy = fabsf( y + 0.5f - H / 2.0f ), by = 1.0f;
    float ix = fmaxf( fx - W / 2.0f + lines->reach, 0.0f ), iy = fmaxf( fy - H / 2.0f + lines->reach, 0.0f );
    float dx = fmaxf( fx - W / 2.0f + lines->radius, 0.0f ), dy = fmaxf( fy - H / 2.0f + lines->radius, 0.0f );

    if (lines->reach > 0.0f)
        by -= powf( fminf( sqrtf( ix * ix + iy * iy ) / (sqrtf( 2.0f ) * lines->reach - (sqrtf( 2.0f ) - 1.0f) * lines->radius), 1.0f ), 4.0f );
    if (lines->radius > 0.0f) by *= fminf( fmaxf( 0.5f + lines->radius - sqrtf( dx * dx + dy * dy ), 0.0f ), 1.0f );
    return by;
}

/* The vignette and the round corners: alone and with scanlines, blended, and
 * with film grain in its pass. */
static void test_edges( struct gl_postfx *fx )
{
    void (*blend)( unsigned int, unsigned int, unsigned int, unsigned int ) = get( "glBlendFuncSeparate" );
    void (*uniform4)( int, float, float, float, float ) = get( "glUniform4f" );
    struct scanlines lines;
    unsigned int program, array;
    char error[512];

    assert( !scanlines_for( 0, H, 0, &lines ) && !screen_edges_for( 0, 0, W, H, &lines ) && !screen_edges_for( 4, -1, W, H, &lines ) );
    assert( !lines.reach && !lines.radius && !lines.width );
    assert( screen_edges_for( 0, ROUND_CORNERS_SMALL, 1280, 720, &lines ) && lines.radius == 22 && !lines.reach );
    assert( screen_edges_for( VIGNETTE_LIGHT, 0, 1280, 720, &lines ) && !lines.radius && lines.reach == 158 );
    program = gl_postfx_program( &f, scanlines_gl_fragment, error, sizeof(error) );
    assert( program );
    f.GenVertexArrays( 1, &array );
    for (int k = 0; k < 16 * 3; k++)
    {
        const int vignette = k & 3, corners = k >> 2 & 3, lined = k >> 4 == 1, grain = k >> 4 == 2;

        scanlines_for( lined ? SCANLINES_LIGHT : 0, H, 0, &lines );
        if (!screen_edges_for( vignette, corners, W, H, &lines ) && !lined && !grain) continue;
        glClearColor_( 1, 1, 1, 1 );    /* grain leaves white alone */
        glClear_( GLPFX_COLOR_BUFFER_BIT );
        if (grain)
        {
            film_grain_for( FILM_GRAIN_STRONG, k, &lines );
            assert( gl_postfx_grain( &f, fx, W, H, &lines, error, sizeof(error) ) );
        }
        else
        {
            f.BindVertexArray( array );
            f.UseProgram( program );
            f.Enable( GLPFX_BLEND );
            blend( 0x0306, 0x0300, 0, 1 );
            uniform4( f.GetUniformLocation( program, "lines" ), lines.period, lines.dark, lines.light, lines.top );
            uniform4( f.GetUniformLocation( program, "edge" ), lines.reach, lines.radius, lines.width, lines.height );
            f.Uniform1f( f.GetUniformLocation( program, "height" ), H );
            f.DrawArrays( GLPFX_TRIANGLES, 0, 3 );
            f.Disable( GLPFX_BLEND );
        }
        no_error();
        read_back();
        for (int y = 0; y < H; y++)
            for (int x = 0; x < W; x++)
            {
                float by = lined ? (y % (int)lines.period ? lines.light : lines.dark) : 1.0f;
                int want = (int)(fminf( edge_at( &lines, x, y ) * by, 1.0f ) * 255.0f + 0.5f), got = pixels[H - 1 - y][x][1];

                if (lined && lines.period != 2) continue;
                assert( abs( got - want ) <= 1 && pixels[H - 1 - y][x][0] == got && pixels[H - 1 - y][x][2] == got );
                assert( pixels[H - 1 - y][x][3] == 255 );
            }
        /* an arc of two or three pixels goes through the corner's own */
        if (lines.radius >= 4.0f && corners) assert( !pixels[0][0][1] && !pixels[0][W - 1][1] && !pixels[H - 1][0][1] && !pixels[H - 1][W - 1][1] );
        if (!lined) assert( pixels[H / 2][W / 2][1] >= 254 );
    }
    f.UseProgram( 0 );
    f.BindVertexArray( 0 );
    f.DeleteProgram( program );
    printf( "vignette and round corners: alone, with the scanlines and with film grain; the middle as it was\n" );
}

/* Film grain: Vulkan's numbers, and black and white as they are. */
static void test_grain( struct gl_postfx *fx )
{
    static const float levels[] = { 0.0f, 0.1f, 0.5f, 1.0f };
    struct scanlines lines;
    char error[512];

    assert( !film_grain_for( 0, 0, &lines ) && !film_grain_for( 4, 0, &lines ) );
    for (int k = 0; k < 4; k++)
        for (int lined = 0; lined < 2; lined++)
        {
            int base = (int)(levels[k] * 255.0f + 0.5f), least = 255, most = 0;

            assert( scanlines_for( lined ? SCANLINES_MEDIUM : 0, 720, 0, &lines ) == lined );
            assert( film_grain_for( FILM_GRAIN_STRONG, 7, &lines ) );
            glClearColor_( levels[k], levels[k], levels[k], 1 );
            glClear_( GLPFX_COLOR_BUFFER_BIT );
            if (!gl_postfx_grain( &f, fx, W, H, &lines, error, sizeof(error) )) fprintf( stderr, "%s\n", error ), abort();
            no_error();
            read_back();
            for (int y = 0; y < H; y++)
            {
                float by = lined ? lines.dark + (lines.light - lines.dark) *
                                   fminf( (0.5f - 0.5f * cosf( 6.2831853f * (y % (int)lines.period) / lines.period )) / lines.top, 1.0f ) : 1.0f;

                for (int x = 0; x < W; x++)
                {
                    unsigned int n = (x + (y << 12) + (7u << 22)) * 747796405u + 2891336453u;
                    float l = base / 255.0f, off;
                    int got = pixels[H - 1 - y][x][1];

                    n = ((n >> ((n >> 28) + 4)) ^ n) * 277803737u;
                    n ^= n >> 22;
                    off = ((float)(n >> 16) - (float)(n & 0xffff)) / 65535.0f;
                    off *= lines.grain * 4.0f * l * (1.0f - l) + lines.least * fmaxf( fminf( 32.0f * fminf( l, 1.0f - l ), 1.0f ), 0.0f );
                    assert( abs( got - (int)(fminf( fmaxf( fminf( l + off, 1.0f ), 0.0f ) * by, 1.0f ) * 255.0f + 0.5f) ) <= 1 );
                    assert( pixels[H - 1 - y][x][0] == got && pixels[H - 1 - y][x][2] == got && pixels[H - 1 - y][x][3] == 255 );
                    if (got < least) least = got;
                    if (got > most) most = got;
                }
            }
            if (!lined) assert( k == 0 || k == 3 ? least == base && most == base : least < base - 4 && most > base + 4 );
        }
    printf( "film grain: strongest in the middle, none in black and white, the scanlines over it\n" );
}

static void test_state( struct gl_postfx *fx )
{
    unsigned int texture, framebuffer, sampler, array, program;
    int viewport[4], value;
    unsigned char mask[4];
    char error[512];

    f.GenTextures( 1, &texture );
    f.ActiveTexture( GLPFX_TEXTURE0 );
    f.BindTexture( GLPFX_TEXTURE_2D, texture );
    f.TexImage2D( GLPFX_TEXTURE_2D, 0, GLPFX_RGBA8, 4, 4, 0, GLPFX_RGBA, GLPFX_UNSIGNED_BYTE, NULL );
    glGenSamplers_( 1, &sampler );
    f.BindSampler( 0, sampler );
    f.ActiveTexture( GLPFX_TEXTURE0 + 3 );
    f.GenFramebuffers( 1, &framebuffer );
    f.BindFramebuffer( GLPFX_READ_FRAMEBUFFER, framebuffer );
    f.FramebufferTexture2D( GLPFX_READ_FRAMEBUFFER, GLPFX_COLOR_ATTACHMENT0, GLPFX_TEXTURE_2D, texture, 0 );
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
    f.ReadBuffer( GLPFX_COLOR_ATTACHMENT0 );
    /* The game's own error, waiting for it to ask: left there. */
    f.Enable( 0xffff );

    {
        float ramp[256 * 4];

        for (int i = 0; i < 256 * 4; i++) ramp[i] = sqrtf( i / 4 / 255.0f );
        assert( gl_postfx_gamma( &f, fx, W, H, ramp, error, sizeof(error) ) );
    }
    {
        struct scanlines lines;

        scanlines_for( 0, H, 0, &lines );
        film_grain_for( 2, 0, &lines );
        assert( gl_postfx_grain( &f, fx, W, H, &lines, error, sizeof(error) ) );
    }
    assert( gl_postfx_apply( &f, fx, W, H, GL_POSTFX_AA_FXAA, gl_postfx_rcas_strength( 0.4f ), error, sizeof(error) ) );
    assert( f.GetError() == 0x0500 /* GL_INVALID_ENUM */ );
    no_error();

    f.GetIntegerv( GLPFX_READ_FRAMEBUFFER_BINDING, &value ); assert( value == (int)framebuffer );
    f.GetIntegerv( GLPFX_READ_BUFFER, &value ); assert( value == GLPFX_COLOR_ATTACHMENT0 );
    f.GetIntegerv( GLPFX_DRAW_FRAMEBUFFER_BINDING, &value ); assert( value == 0 );
    f.GetIntegerv( GLPFX_VERTEX_ARRAY_BINDING, &value ); assert( value == (int)array );
    f.GetIntegerv( GLPFX_CURRENT_PROGRAM, &value ); assert( value == (int)program );
    f.GetIntegerv( GLPFX_ACTIVE_TEXTURE, &value ); assert( value == GLPFX_TEXTURE0 + 3 );
    f.ActiveTexture( GLPFX_TEXTURE0 );
    f.GetIntegerv( GLPFX_TEXTURE_BINDING_2D, &value ); assert( value == (int)texture );
    f.GetIntegerv( GLPFX_SAMPLER_BINDING, &value ); assert( value == (int)sampler );
    f.GetIntegerv( GLPFX_VIEWPORT, viewport );
    assert( viewport[0] == 3 && viewport[1] == 5 && viewport[2] == 40 && viewport[3] == 30 );
    f.GetBooleanv( GLPFX_COLOR_WRITEMASK, mask );
    assert( mask[0] && !mask[1] && mask[2] && !mask[3] );
    assert( f.IsEnabled( GLPFX_BLEND ) && f.IsEnabled( GLPFX_DEPTH_TEST ) && f.IsEnabled( GLPFX_SCISSOR_TEST ) &&
            f.IsEnabled( GLPFX_CULL_FACE ) && !f.IsEnabled( GLPFX_STENCIL_TEST ) );
    no_error();

    /* Back to a plain state for what follows. */
    f.BindFramebuffer( GLPFX_READ_FRAMEBUFFER, 0 );
    f.UseProgram( 0 );
    f.BindVertexArray( 0 );
    f.BindSampler( 0, 0 );
    f.BindTexture( GLPFX_TEXTURE_2D, 0 );
    f.Viewport( 0, 0, W, H );
    f.ColorMask( 1, 1, 1, 1 );
    f.Disable( GLPFX_BLEND );
    f.Disable( GLPFX_DEPTH_TEST );
    f.Disable( GLPFX_SCISSOR_TEST );
    f.Disable( GLPFX_CULL_FACE );
}

/* Fixed function's alpha test, left on by the game: none of what is drawn
 * goes through it, and it is as the game left it afterwards. */
static void test_alpha_test( struct gl_postfx *fx )
{
    void (*glAlphaFunc_)( unsigned int, float ) = get( "glAlphaFunc" );
    static unsigned char without[H][W][4];
    float ramp[256 * 4];
    char error[512];

    assert( gl_postfx_has_alpha_test( f.GetString( GLPFX_VERSION ) ) );
    for (int i = 0; i < 256 * 4; i++) ramp[i] = sqrtf( i / 4 / 255.0f );
    for (int pass = 0; pass < 3; pass++)
        for (int on = 0; on < 2; on++)
        {
            draw_edge();
            glAlphaFunc_( 0x0200 /* GL_NEVER */, 0 );
            if (on) f.Enable( GLPFX_ALPHA_TEST );
            if (pass == 2) assert( gl_postfx_gamma( &f, fx, W, H, ramp, error, sizeof(error) ) );
            else assert( gl_postfx_apply( &f, fx, W, H, pass ? GL_POSTFX_AA_CMAA2 : GL_POSTFX_AA_FXAA,
                                          gl_postfx_rcas_strength( 0.4f ), error, sizeof(error) ) );
            assert( f.IsEnabled( GLPFX_ALPHA_TEST ) == on );
            f.Disable( GLPFX_ALPHA_TEST );
            no_error();
            read_back();
            if (!on) memcpy( without, pixels, sizeof(without) );
            else assert( !memcmp( without, pixels, sizeof(without) ) );
        }
    glAlphaFunc_( 0x0207 /* GL_ALWAYS */, 0 );
}

/* The storage buffers, image units and indirect buffer a game has bound come
 * back from CMAA2 as they were, ranges and levels included. */
static void test_compute_state( struct gl_postfx *fx )
{
    unsigned int buffers[3], texture, program;
    int value, layered;
    int64_t start, size;
    char error[512];

    f.GenBuffers( 3, buffers );
    for (int i = 0; i < 3; i++)
    {
        f.BindBuffer( GLPFX_SHADER_STORAGE_BUFFER, buffers[i] );
        f.BufferData( GLPFX_SHADER_STORAGE_BUFFER, 4096, NULL, GLPFX_DYNAMIC_COPY );
    }
    f.BindBufferBase( GLPFX_SHADER_STORAGE_BUFFER, 0, buffers[0] );
    f.BindBufferRange( GLPFX_SHADER_STORAGE_BUFFER, 2, buffers[1], 256, 512 );
    f.BindBuffer( GLPFX_SHADER_STORAGE_BUFFER, buffers[2] );
    f.BindBuffer( GLPFX_DISPATCH_INDIRECT_BUFFER, buffers[1] );
    f.GenTextures( 1, &texture );
    f.ActiveTexture( GLPFX_TEXTURE0 );
    f.BindTexture( GLPFX_TEXTURE_2D, texture );
    f.TexImage2D( GLPFX_TEXTURE_2D, 0, GLPFX_RGBA8, 8, 8, 0, GLPFX_RGBA, GLPFX_UNSIGNED_BYTE, NULL );
    f.TexImage2D( GLPFX_TEXTURE_2D, 1, GLPFX_RGBA8, 4, 4, 0, GLPFX_RGBA, GLPFX_UNSIGNED_BYTE, NULL );
    f.BindImageTexture( 1, texture, 1, 0, 0, GLPFX_WRITE_ONLY, GLPFX_RGBA8 );
    program = gl_postfx_program( &f, gl_postfx_fxaa, error, sizeof(error) );
    f.UseProgram( program );

    draw_edge();
    assert( gl_postfx_apply( &f, fx, W, H, GL_POSTFX_AA_CMAA2, gl_postfx_rcas_strength( 0.5f ), error, sizeof(error) ) );
    assert( fx->aa == GL_POSTFX_AA_CMAA2 );
    no_error();

    f.GetIntegerv( GLPFX_SHADER_STORAGE_BUFFER_BINDING, &value ); assert( value == (int)buffers[2] );
    f.GetIntegerv( GLPFX_DISPATCH_INDIRECT_BUFFER_BINDING, &value ); assert( value == (int)buffers[1] );
    f.GetIntegeri_v( GLPFX_SHADER_STORAGE_BUFFER_BINDING, 0, &value ); assert( value == (int)buffers[0] );
    f.GetIntegeri_v( GLPFX_SHADER_STORAGE_BUFFER_BINDING, 1, &value ); assert( value == 0 );
    f.GetIntegeri_v( GLPFX_SHADER_STORAGE_BUFFER_BINDING, 2, &value ); assert( value == (int)buffers[1] );
    f.GetInteger64i_v( GLPFX_SHADER_STORAGE_BUFFER_START, 2, &start );
    f.GetInteger64i_v( GLPFX_SHADER_STORAGE_BUFFER_SIZE, 2, &size );
    assert( start == 256 && size == 512 );
    f.GetIntegeri_v( GLPFX_SHADER_STORAGE_BUFFER_BINDING, 3, &value ); assert( value == 0 );
    f.GetIntegeri_v( GLPFX_IMAGE_BINDING_NAME, 0, &value ); assert( value == 0 );
    f.GetIntegeri_v( GLPFX_IMAGE_BINDING_NAME, 1, &value ); assert( value == (int)texture );
    f.GetIntegeri_v( GLPFX_IMAGE_BINDING_LEVEL, 1, &value ); assert( value == 1 );
    f.GetIntegeri_v( GLPFX_IMAGE_BINDING_LAYERED, 1, &layered ); assert( !layered );
    f.GetIntegeri_v( GLPFX_IMAGE_BINDING_ACCESS, 1, &value ); assert( value == GLPFX_WRITE_ONLY );
    f.GetIntegeri_v( GLPFX_IMAGE_BINDING_FORMAT, 1, &value ); assert( value == GLPFX_RGBA8 );
    f.GetIntegeri_v( GLPFX_IMAGE_BINDING_NAME, 2, &value ); assert( value == 0 );
    f.GetIntegerv( GLPFX_CURRENT_PROGRAM, &value ); assert( value == (int)program );
    f.GetIntegerv( GLPFX_TEXTURE_BINDING_2D, &value ); assert( value == (int)texture );
    no_error();

    f.UseProgram( 0 );
    f.BindTexture( GLPFX_TEXTURE_2D, 0 );
    f.BindBuffer( GLPFX_SHADER_STORAGE_BUFFER, 0 );
    f.BindBuffer( GLPFX_DISPATCH_INDIRECT_BUFFER, 0 );
}

/* The program deletes names it never made, as some games purge everything:
 * the passes make theirs again. A new size takes new textures. */
static void test_names_and_sizes( struct gl_postfx *fx )
{
    char error[512];
    unsigned int names[64];

    for (unsigned int i = 0; i < 64; i++) names[i] = i + 1;
    void (*glDeleteTextures_)( int, const unsigned int * ) = get( "glDeleteTextures" );
    void (*glDeleteFramebuffers_)( int, const unsigned int * ) = get( "glDeleteFramebuffers" );
    glDeleteTextures_( 64, names );
    glDeleteFramebuffers_( 64, names );
    f.DeleteProgram( fx->fxaa );
    draw_edge();
    assert( gl_postfx_apply( &f, fx, W, H, GL_POSTFX_AA_FXAA, 0, error, sizeof(error) ) );
    no_error();
    read_back();
    assert( grey_pixels() > 20 );
    draw_edge();
    assert( gl_postfx_apply( &f, fx, W / 2, H / 2, GL_POSTFX_AA_FXAA, gl_postfx_rcas_strength( 0.6f ), error,
                             sizeof(error) ) );
    assert( fx->width == W / 2 && fx->height == H / 2 );
    no_error();

    /* CMAA2's too, its buffers and a program among them, then at another
     * size than its last. */
    void (*glDeleteBuffers_)( int, const unsigned int * ) = get( "glDeleteBuffers" );
    glDeleteTextures_( 64, names );
    glDeleteFramebuffers_( 64, names );
    glDeleteBuffers_( 64, names );
    f.DeleteProgram( fx->cmaa2[GLPFX_CMAA2_CANDIDATES] );
    draw_edge();
    assert( gl_postfx_apply( &f, fx, W, H, GL_POSTFX_AA_CMAA2, 0, error, sizeof(error) ) );
    assert( !error[0] && fx->aa == GL_POSTFX_AA_CMAA2 && fx->cmaa2_width == W && fx->cmaa2_height == H );
    no_error();
    read_back();
    assert( grey_pixels() > 20 );
    draw_edge();
    assert( gl_postfx_apply( &f, fx, W / 2, H / 2, GL_POSTFX_AA_CMAA2, 0, error, sizeof(error) ) );
    assert( fx->cmaa2_width == W / 2 && fx->cmaa2_height == H / 2 );
    no_error();
}

/* A frame shown between glBegin and glEnd, as Prey shows one when a level
 * comes up: left as it is, with nothing given up. The next is processed, with
 * the programs there were. */
static void test_inside_begin( struct gl_postfx *fx )
{
    unsigned int fxaa, cmaa2;
    char error[256] = "?";

    draw_edge();
    assert( gl_postfx_apply( &f, fx, W, H, GL_POSTFX_AA_CMAA2, 0, error, sizeof(error) ) );
    fxaa = fx->fxaa;
    cmaa2 = fx->cmaa2[0];
    while (f.GetError()) {}
    glBegin_( GLPFX_TRIANGLES );
    assert( !gl_postfx_takes_calls( f.GetIntegerv ) );
    assert( !gl_postfx_apply( &f, fx, W, H, GL_POSTFX_AA_CMAA2, 0, error, sizeof(error) ) && !error[0] );
    glEnd_();
    assert( gl_postfx_takes_calls( f.GetIntegerv ) );
    assert( !fx->failed && !fx->cmaa2_failed );
    while (f.GetError()) {}
    draw_edge();
    assert( gl_postfx_apply( &f, fx, W, H, GL_POSTFX_AA_CMAA2, 0, error, sizeof(error) ) && !error[0] );
    assert( fx->fxaa == fxaa && fx->cmaa2[0] == cmaa2 );
    if (fx->aa != GL_POSTFX_AA_CMAA2) printf( "gl_postfx: inside glBegin with %s\n", gl_postfx_aa_name( fx->aa ) );
    no_error();
}

int main( void )
{
    static const EGLint config_attribs[] = { EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8,
                                             EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8, EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT,
                                             EGL_NONE };
    static const EGLint surface_attribs[] = { EGL_WIDTH, W, EGL_HEIGHT, H, EGL_NONE };
    PFNEGLGETPLATFORMDISPLAYEXTPROC get_display = (void *)eglGetProcAddress( "eglGetPlatformDisplayEXT" );
    static const EGLint core_attribs[] = { EGL_CONTEXT_MAJOR_VERSION, 3, EGL_CONTEXT_MINOR_VERSION, 3,
                                           EGL_CONTEXT_OPENGL_PROFILE_MASK, EGL_CONTEXT_OPENGL_CORE_PROFILE_BIT, EGL_NONE };
    struct gl_postfx fx = {0}, core_fx = {0};
    EGLConfig config;
    EGLint count = 0;
    EGLContext context, core;

    setvbuf( stdout, NULL, _IONBF, 0 );
    display = get_display ? get_display( EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, NULL ) : EGL_NO_DISPLAY;
    if (display == EGL_NO_DISPLAY || !eglInitialize( display, NULL, NULL ) || !eglBindAPI( EGL_OPENGL_API ) ||
        !eglChooseConfig( display, config_attribs, &config, 1, &count ) || !count)
    {
        printf( "gl_postfx: no OpenGL driver on this host, nothing run\n" );
        return 0;
    }
    surface = eglCreatePbufferSurface( display, config, surface_attribs );
    context = eglCreateContext( display, config, EGL_NO_CONTEXT, NULL );  /* compatibility, as old games have */
    assert( surface != EGL_NO_SURFACE && context != EGL_NO_CONTEXT );
    assert( eglMakeCurrent( display, surface, surface, context ) );
    printf( "gl_postfx: %s, %s\n", (const char *)((const unsigned char *(*)(unsigned int))get( "glGetString" ))( 0x1F01 ),
            (const char *)((const unsigned char *(*)(unsigned int))get( "glGetString" ))( 0x1F02 ) );

    assert( gl_postfx_load( &f, get ) );
    glClearColor_ = get( "glClearColor" );
    glClear_ = get( "glClear" );
    glReadPixels_ = get( "glReadPixels" );
    glBegin_ = get( "glBegin" );
    glEnd_ = get( "glEnd" );
    glVertex2f_ = get( "glVertex2f" );
    glColor3f_ = get( "glColor3f" );
    glScissor_ = get( "glScissor" );
    glGenSamplers_ = get( "glGenSamplers" );
    glFinish_ = get( "glFinish" );

    test_fxaa( &fx );
    test_scanlines();
    test_cmaa2( &fx );
    test_cmaa2_fallback();
    test_rcas( &fx );
    test_easu( &fx );
    test_gamma( &fx );
    test_place( &fx, "in the program's context", context, context );
    test_grain( &fx );
    test_edges( &fx );
    test_state( &fx );
    test_alpha_test( &fx );
    test_compute_state( &fx );
    test_names_and_sizes( &fx );
    test_inside_begin( &fx );
    glFinish_();
    /* win32u's own context, in which display mode emulation swaps, is a core
     * one that shares the program's objects: in Mesa its framebuffers, too. */
    core = eglCreateContext( display, config, context, core_attribs );
    assert( core != EGL_NO_CONTEXT );
    test_place( &core_fx, "in win32u's own", context, core );
    assert( eglMakeCurrent( display, surface, surface, core ) );
    assert( !gl_postfx_has_alpha_test( f.GetString( GLPFX_VERSION ) ) );
    test_gamma( &core_fx );
    glFinish_();
    printf( "gl_postfx: FXAA, CMAA2, EASU over every place, RCAS, a gamma ramp, the program's state, alpha test and errors, names it "
            "deleted, a new size and a frame inside glBegin passed\n" );
    return 0;
}
