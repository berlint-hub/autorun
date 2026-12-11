/* The render resolution forced on an OpenGL program (source/gl_render_scale.h):
 * the size it is drawn at, its rectangles scaled into it, and the settings'
 * text. Run by tests/check_gl_render_scale.py. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

#include "../source/gl_render_scale.h"

static void size_is( int forced_w, int forced_h, int w, int h, int want_w, int want_h )
{
    int rw = -1, rh = -1, scaled = gl_render_size( forced_w, forced_h, w, h, &rw, &rh );

    if (!want_w)
    {
        if (scaled) fprintf( stderr, "%dx%d under %dx%d: %dx%d, wanted its own\n", w, h, forced_w, forced_h, rw, rh );
        assert( !scaled );
        return;
    }
    if (!scaled || rw != want_w || rh != want_h)
        fprintf( stderr, "%dx%d under %dx%d: %d %dx%d, wanted %dx%d\n", w, h, forced_w, forced_h, scaled, rw, rh,
                 want_w, want_h );
    assert( scaled && rw == want_w && rh == want_h );
}

int main( void )
{
    int x, y, w, h, x0, y0, x1, y1, width, height;

    /* The sizes in the launcher, for a game at the screen's 1280x720. */
    size_is( 640, 360, 1280, 720, 640, 360 );
    size_is( 854, 480, 1280, 720, 853, 480 );
    size_is( 960, 540, 1280, 720, 960, 540 );
    size_is( 1024, 576, 1280, 720, 1024, 576 );
    /* Docked, 1920x1080. */
    size_is( 960, 540, 1920, 1080, 960, 540 );
    /* A 4:3 game keeps its shape inside the bound: 540 lines. */
    size_is( 960, 540, 1024, 768, 720, 540 );
    size_is( 960, 540, 800, 600, 720, 540 );
    size_is( 640, 360, 1600, 1200, 480, 360 );
    /* One narrower than the bound is bound by its width. */
    size_is( 640, 360, 1280, 1024, 450, 360 );
    size_is( 640, 480, 1920, 1080, 640, 360 );
    /* Already at most that large, or nothing forced, or too small to matter:
     * its own size. */
    size_is( 960, 540, 640, 480, 0, 0 );
    size_is( 960, 540, 960, 540, 0, 0 );
    size_is( 0, 0, 1280, 720, 0, 0 );
    size_is( 960, 540, 300, 200, 0, 0 );
    size_is( 960, 540, 640, 180, 0, 0 );
    /* Larger on one side only, scaled to fit. */
    size_is( 960, 540, 1280, 540, 960, 405 );

    /* The whole picture is the whole smaller one, and rectangles that meet
     * still meet, at every split of the program's width. */
    x = 0, y = 0, w = 1280, h = 720;
    gl_render_scale_rect( 1280, 720, 853, 480, &x, &y, &w, &h );
    assert( x == 0 && y == 0 && w == 853 && h == 480 );
    for (int split = 0; split <= 1280; split++)
    {
        int ax = 0, ay = 0, aw = split, ah = 720, bx = split, by = 0, bw = 1280 - split, bh = 720;

        gl_render_scale_rect( 1280, 720, 853, 480, &ax, &ay, &aw, &ah );
        gl_render_scale_rect( 1280, 720, 853, 480, &bx, &by, &bw, &bh );
        assert( ax == 0 && ax + aw == bx && bx + bw == 853 && aw >= 0 && bw >= 0 );
    }
    /* Off the edges, negative and past the picture, as a viewport can be. */
    x = -100, y = -50, w = 1480, h = 820;
    gl_render_scale_rect( 1280, 720, 960, 540, &x, &y, &w, &h );
    assert( x == -75 && y == -37 && w == 1110 && h == 615 );
    /* A negative size is the program's error, passed on as it is. */
    x = 10, y = 10, w = -1, h = 5;
    gl_render_scale_rect( 1280, 720, 960, 540, &x, &y, &w, &h );
    assert( x == 10 && y == 10 && w == -1 && h == 5 );
    /* A blit's corners, either way round (a flip). */
    x0 = 1280, y0 = 720, x1 = 0, y1 = 0;
    gl_render_scale_corners( 1280, 720, 640, 360, &x0, &y0, &x1, &y1 );
    assert( x0 == 640 && y0 == 360 && x1 == 0 && y1 == 0 );
    /* Coordinates round half up, the same at both edges. */
    assert( gl_render_scale_at( 3, 1280, 960 ) == 2 );   /* 2.25 */
    assert( gl_render_scale_at( 2, 4, 3 ) == 2 );        /* 1.5 */
    assert( gl_render_scale_at( -2, 4, 3 ) == -1 );      /* -1.5 */
    assert( gl_render_scale_at( -3, 4, 3 ) == -2 );      /* -2.25 */

    /* A copy that takes the whole picture: a fullscreen effect's pass, which
     * scales it into a texture it then draws over the whole screen. */
    assert( gl_render_scale_grab_full( 1280, 720, 0, 0, 1280, 720 ) == 1 );
    assert( gl_render_scale_grab_full( 1280, 720, 1, 1, 1280, 720 ) == 1 );
    /* A pixel or two short, as a program with an odd client size copies it. */
    assert( gl_render_scale_grab_full( 1280, 720, 0, 0, 1279, 719 ) == 1 );
    assert( gl_render_scale_grab_full( 1280, 720, 0, 0, 1120, 630 ) == 1 );   /* 7/8 */
    /* A copy of a part of the picture (Doom 3's heat haze and glass): one
     * texel a pixel, where it is looked up by the window position. */
    assert( gl_render_scale_grab_full( 1280, 720, 0, 0, 1119, 630 ) == 0 );
    assert( gl_render_scale_grab_full( 1280, 720, 0, 0, 512, 512 ) == 0 );
    assert( gl_render_scale_grab_full( 1280, 720, 640, 360, 640, 360 ) == 0 );
    /* A copy that starts before the picture, as a program that over-scans. */
    assert( gl_render_scale_grab_full( 1280, 720, -8, -8, 1296, 736 ) == 1 );
    /* Nothing to take. */
    assert( gl_render_scale_grab_full( 1280, 720, 0, 0, 0, 0 ) == 0 );
    assert( gl_render_scale_grab_full( 0, 0, 0, 0, 1280, 720 ) == 0 );

    /* A whole-picture copy goes over the whole of the texture, at the size
     * the program asked for: its size is never the render resolution's. */
    {
        int dx = -1, dy = -1, dw = -1, dh = -1;

        assert( gl_render_scale_copy_whole( 1280, 720, &dx, &dy, &dw, &dh ) == 1 );
        assert( dx == 0 && dy == 0 && dw == 1280 && dh == 720 );
        assert( gl_render_scale_copy_whole( 960, 540, &dx, &dy, &dw, &dh ) == 1 );
        assert( dx == 0 && dy == 0 && dw == 960 && dh == 540 );
        assert( gl_render_scale_copy_whole( 0, 720, &dx, &dy, &dw, &dh ) == 0 );
        assert( gl_render_scale_copy_whole( 1280, 0, &dx, &dy, &dw, &dh ) == 0 );
    }

    /* The settings' text. */
    assert( gl_render_resolution_parse( "960x540", &width, &height ) == 1 && width == 960 && height == 540 );
    assert( gl_render_resolution_parse( "854X480", &width, &height ) == 1 && width == 854 && height == 480 );
    assert( gl_render_resolution_parse( NULL, &width, &height ) == 0 && !width && !height );
    assert( gl_render_resolution_parse( "", &width, &height ) == 0 );
    assert( gl_render_resolution_parse( "off", &width, &height ) == 0 );
    assert( gl_render_resolution_parse( "0", &width, &height ) == 0 );
    assert( gl_render_resolution_parse( "960", &width, &height ) == -1 && !width && !height );
    assert( gl_render_resolution_parse( "960x", &width, &height ) == -1 );
    assert( gl_render_resolution_parse( "960x540 ", &width, &height ) == -1 );
    assert( gl_render_resolution_parse( "32x32", &width, &height ) == -1 );
    assert( gl_render_resolution_parse( "99999999999x540", &width, &height ) == -1 );

    puts( "render resolution: sizes, scaled rectangles and settings text as they should be" );
    return 0;
}
