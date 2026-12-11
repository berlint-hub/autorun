/* The settings menu's shapes (source/carafe_draw.c), for
 * tests/check_carafe_draw.py: the menu is drawn on the thread that shows the
 * game's frames, so its rounded panels, outlines and rings are filled a row
 * at a time and only their corners are worked out pixel by pixel. Here they
 * are held, pixel for pixel, against the way they were drawn before, one
 * pixel at a time (kept below as the reference), over random pictures: every
 * alpha under them, shapes off every edge, thin, empty and of no radius.
 * Then both are timed over the menu's own panel and outline.
 *
 *   carafe_draw [ROUNDS] */
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "../source/carafe_draw.h"

/* What carafe_text.c and carafe_draw.c ask of the rest of the menu: no font
 * and no file here (no text is drawn). */
int carafeLanguage( void )
{
    return 0;
}

void *carafeOverlayReadRomfsFile( const char *path, size_t limit, size_t *size )
{
    (void)path; (void)limit; (void)size;
    return NULL;
}

/* The reference: carafe_draw.c's shapes as they were, a pixel at a time. */
static uint32_t ref_over( uint32_t under, uint32_t color, unsigned int alpha )
{
    unsigned int below = under >> 24, rest, out;

    if (alpha >= 255 || below == 0) return (uint32_t)(alpha >= 255 ? 255 : alpha) << 24 | (color & 0xFFFFFFu);
    rest = below * (255 - alpha) / 255;
    out = alpha + rest;
    if (out == 0) return 0;
    return (uint32_t)out << 24 | (((color >> 16 & 0xFF) * alpha + (under >> 16 & 0xFF) * rest) / out) << 16 |
           (((color >> 8 & 0xFF) * alpha + (under >> 8 & 0xFF) * rest) / out) << 8 |
           ((color & 0xFF) * alpha + (under & 0xFF) * rest) / out;
}

static void ref_blend( CarafeImage *picture, int x, int y, uint32_t color, unsigned int alpha )
{
    if (alpha == 0 || picture->pixels == NULL || x < 0 || y < 0 || x >= picture->width || y >= picture->height)
        return;
    picture->pixels[y * picture->width + x] = ref_over( picture->pixels[y * picture->width + x], color, alpha );
}

static float ref_coverage( float px, float py, int x, int y, int w, int h, int radius )
{
    float cx = px < x + radius ? x + radius : px > x + w - radius ? x + w - radius : px;
    float cy = py < y + radius ? y + radius : py > y + h - radius ? y + h - radius : py;
    float d = sqrtf( (px - cx) * (px - cx) + (py - cy) * (py - cy) );
    float coverage = radius + 0.5f - d;

    return coverage <= 0.0f ? 0.0f : coverage >= 1.0f ? 1.0f : coverage;
}

static void ref_round( CarafeImage *picture, int x, int y, int w, int h, int radius, uint32_t color,
                       unsigned int alpha )
{
    int y0 = y < 0 ? 0 : y, y1 = y + h > picture->height ? picture->height : y + h;
    int x0 = x < 0 ? 0 : x, x1 = x + w > picture->width ? picture->width : x + w;

    for (int py = y0; py < y1; py++)
        for (int px = x0; px < x1; px++)
        {
            float coverage = radius > 0 ? ref_coverage( px + 0.5f, py + 0.5f, x, y, w, h, radius ) : 1.0f;
            ref_blend( picture, px, py, color, (unsigned int)(coverage * alpha) );
        }
}

static void ref_stroke( CarafeImage *picture, int x, int y, int w, int h, int radius, int thickness,
                        uint32_t color, unsigned int alpha )
{
    int inner = radius > thickness ? radius - thickness : 0;

    for (int py = y; py < y + h; py++)
        for (int px = x; px < x + w; px++)
        {
            float coverage = ref_coverage( px + 0.5f, py + 0.5f, x, y, w, h, radius ) -
                             ref_coverage( px + 0.5f, py + 0.5f, x + thickness, y + thickness, w - 2 * thickness,
                                           h - 2 * thickness, inner );
            if (coverage > 0.0f) ref_blend( picture, px, py, color, (unsigned int)(coverage * alpha) );
        }
}

static uint32_t seed = 20261211;

static uint32_t rnd( void )
{
    seed = seed * 1664525u + 1013904223u;
    return seed >> 8;
}

/* Under the shapes: no alpha, full alpha and everything between, as the
 * menu's background, its cards and what is drawn over them leave it. */
static void scatter( uint32_t *pixels, size_t count )
{
    for (size_t i = 0; i < count; i++)
    {
        uint32_t kind = rnd() % 4, alpha = kind == 0 ? 0 : kind == 1 ? 255 : kind == 2 ? 214 : rnd() & 255;
        pixels[i] = alpha << 24 | (rnd() & 0xFFFFFF);
    }
}

static double now_ms( void )
{
    struct timespec ts;

    clock_gettime( CLOCK_MONOTONIC, &ts );
    return ts.tv_sec * 1e3 + ts.tv_nsec / 1e6;
}

int main( int argc, char **argv )
{
    enum { W = 320, H = 200 };
    int rounds = argc > 1 ? atoi( argv[1] ) : 3000;
    uint32_t *fast = malloc( W * H * 4 ), *slow = malloc( W * H * 4 ), *start = malloc( W * H * 4 );
    CarafeImage a = { fast, W, H }, b = { slow, W, H };
    double t_new = 0, t_ref = 0;

    assert( fast && slow && start );
    for (int round = 0; round < rounds; round++)
    {
        int kind = rnd() % 3;
        int x = (int)(rnd() % 400) - 40, y = (int)(rnd() % 260) - 30;
        int w = (int)(rnd() % 200) - 5, h = (int)(rnd() % 140) - 5;
        int radius = (int)(rnd() % 40) - 2, thickness = (int)(rnd() % 8) - 1;
        unsigned int alpha = rnd() % 5 == 0 ? 255 : rnd() % 7 == 0 ? 0 : rnd() & 255;
        uint32_t color = rnd() | 0xFF000000u;

        scatter( start, W * H );
        memcpy( fast, start, W * H * 4 );
        memcpy( slow, start, W * H * 4 );
        if (kind == 0)
        {
            carafeDrawRound( &a, x, y, w, h, radius, color, alpha );
            ref_round( &b, x, y, w, h, radius, color, alpha );
        }
        else if (kind == 1)
        {
            carafeDrawRoundStroke( &a, x, y, w, h, radius, thickness, color, alpha );
            ref_stroke( &b, x, y, w, h, radius, thickness, color, alpha );
        }
        else
        {
            /* A ring is an outline of a square as wide as its radius twice. */
            int r = radius < 1 ? 1 : radius;
            carafeDrawRing( &a, x, y, r, thickness, color, alpha );
            ref_stroke( &b, x - r, y - r, r * 2, r * 2, r, thickness, color, alpha );
        }
        if (memcmp( fast, slow, W * H * 4 ))
        {
            for (int i = 0; i < W * H; i++)
                if (fast[i] != slow[i])
                {
                    fprintf( stderr, "round %d (kind %d, %d,%d %dx%d radius %d thickness %d alpha %u): "
                             "pixel %d,%d is %08x, was %08x\n", round, kind, x, y, w, h, radius, thickness,
                             alpha, i % W, i / W, fast[i], slow[i] );
                    break;
                }
            return 1;
        }
    }

    /* The menu's card (a translucent panel with an outline) over its
     * background, at the screen's size. */
    {
        CarafeImage screen = { malloc( 1280 * 720 * 4 ), 1280, 720 }, ref = { malloc( 1280 * 720 * 4 ), 1280, 720 };

        assert( screen.pixels && ref.pixels );
        carafeDrawBackground( &screen, 214 );
        memcpy( ref.pixels, screen.pixels, 1280 * 720 * 4 );
        for (int i = 0; i < 20; i++)
        {
            double t0 = now_ms();
            carafeDrawRound( &screen, 768, 96, 440, 560, 24, 0xFF26101Au, 128 );
            carafeDrawRoundStroke( &screen, 768, 96, 440, 560, 24, 1, 0xFFFFFFFFu, 20 );
            carafeDrawRound( &screen, 72, 150, 660, 56, 14, 0xFF26101Au, 128 );
            carafeDrawRoundStroke( &screen, 72, 150, 660, 56, 14, 2, 0xFFFFFFFFu, 36 );
            t_new += now_ms() - t0;
            t0 = now_ms();
            ref_round( &ref, 768, 96, 440, 560, 24, 0xFF26101Au, 128 );
            ref_stroke( &ref, 768, 96, 440, 560, 24, 1, 0xFFFFFFFFu, 20 );
            ref_round( &ref, 72, 150, 660, 56, 14, 0xFF26101Au, 128 );
            ref_stroke( &ref, 72, 150, 660, 56, 14, 2, 0xFFFFFFFFu, 36 );
            t_ref += now_ms() - t0;
        }
        assert( !memcmp( screen.pixels, ref.pixels, 1280 * 720 * 4 ) );
        free( screen.pixels );
        free( ref.pixels );
    }
    printf( "Carafe menu shapes: %d random panels, outlines and rings as before, pixel for pixel; "
            "a card %.1fx as fast as pixel by pixel\n", rounds, t_ref / (t_new > 0 ? t_new : 1) );
    free( fast );
    free( slow );
    free( start );
    carafeDrawRelease();
    return 0;
}
