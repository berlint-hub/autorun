/* Host test of the floating keyboard (source/osk.c): what a key sends while
 * it is held and when it is let go, what several fingers at once send, and its
 * picture (written as PNGs to the folder given, if any).
 *   clang -std=gnu11 -I source $(sdl2-config --cflags) tests/osk.c source/osk.c $(sdl2-config --libs) -lSDL2_ttf -lpng
 */
#include <assert.h>
#include <png.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "osk.h"

static const char *font_path;
static void *font_data;

int wine_nx_osk_font( const void **data, size_t *size )
{
    FILE *file = fopen( font_path, "rb" );
    long length;

    if (!file) return 0;
    fseek( file, 0, SEEK_END );
    length = ftell( file );
    fseek( file, 0, SEEK_SET );
    font_data = malloc( length );
    if (fread( font_data, 1, length, file ) != (size_t)length) length = 0;
    fclose( file );
    *data = font_data;
    *size = length;
    return length > 0;
}

#define MS 1000000ull
static uint64_t now = 1000 * MS;

/* One reading, then 16 ms later. */
static void step( unsigned int held )
{
    wine_nx_osk_input( held, 0, 0, NULL, 0, now );
    now += 16 * MS;
}

/* The fingers down, for one reading. */
static void step_fingers( unsigned int held, const struct wine_nx_osk_point *fingers, int count )
{
    wine_nx_osk_input( held, 0, 0, fingers, count, now );
    now += 16 * MS;
}

/* A button pressed and let go, a frame apart. */
static void press( unsigned int button )
{
    step( button );
    step( 0 );
}

/* A key of the picture at 720p: 64 px a unit, 50 px a key, 6 px between them,
 * 12 px of padding and 30 px of hint above the rows, the keyboard at the
 * bottom. Only the keys these tests press. */
static void key_point( const struct wine_nx_osk_frame *frame, int row, int col, int *x, int *y )
{
    int centers[][3] =
    {
        { 0, 4, 372 },   /* F5 */
        { 1, 1, 44 },    /* 1 */
        { 2, 1, 140 },   /* q */
        { 3, 0, 68 },    /* Caps */
        { 4, 0, 84 },    /* Shift */
        { 4, 5, 444 },   /* b */
        { 5, 1, 300 },   /* Space */
    };
    int i;

    for (i = 0; i < (int)(sizeof(centers) / sizeof(centers[0])); i++)
        if (centers[i][0] == row && centers[i][1] == col)
        {
            *x = frame->x + centers[i][2];
            *y = frame->y + 12 + 30 + row * 56 + 25;
            return;
        }
    assert( !"no such key in this test" );
}

/* The keys queued since the last call, as "+VK -VK ..." in hex, however far
 * off they are due. */
static const char *sent( void )
{
    static char text[1024];
    unsigned short vk;
    int up, n = 0;

    text[0] = 0;
    while (wine_nx_osk_next_key( ~0ull, &vk, &up ))
        n += snprintf( text + n, sizeof(text) - n, "%s%c%02x", n ? " " : "", up ? '-' : '+', vk );
    return text;
}

static void expect( const char *want )
{
    const char *got = sent();
    if (strcmp( got, want )) { fprintf( stderr, "sent '%s', expected '%s'\n", got, want ); exit( 1 ); }
}

static void save_pixels( const char *dir, const char *name, const void *pixels, int width, int height )
{
    png_image image = {0};
    char path[512];

    snprintf( path, sizeof(path), "%s/%s", dir, name );
    image.version = PNG_IMAGE_VERSION;
    image.width = width;
    image.height = height;
    image.format = PNG_FORMAT_BGRA;
    assert( png_image_write_to_file( &image, path, 0, pixels, 0, NULL ) );
}

static void save( const char *dir, const char *name, int screen_w, int screen_h )
{
    struct wine_nx_osk_frame frame;
    void *pixels;

    assert( wine_nx_osk_frame( screen_w, screen_h, &frame ) );
    pixels = malloc( (size_t)frame.width * frame.height * 4 );
    assert( wine_nx_osk_copy( screen_w, screen_h, pixels, frame.width * 4, 0 ) == frame.generation );
    if (dir) save_pixels( dir, name, pixels, frame.width, frame.height );
    free( pixels );
}

/* The hotbar over a picture with light and dark in it, as a presenter blends it. */
static void save_bar( const char *dir, const char *name, int screen_w, int screen_h )
{
    struct wine_nx_osk_frame frame;
    char path[512];
    uint32_t *screen, *copied;
    png_image image;

    assert( wine_nx_hotbar_frame( screen_w, screen_h, &frame ) );
    screen = malloc( (size_t)screen_w * screen_h * 4 );
    copied = malloc( (size_t)frame.width * frame.height * 4 );
    assert( screen && copied );
    assert( wine_nx_hotbar_copy( screen_w, screen_h, copied, frame.width * 4, 0 ) == frame.generation );
    for (int y = 0; y < screen_h; y++)
        for (int x = 0; x < screen_w; x++)
        {
            unsigned int v = (unsigned int)(x * 255 / screen_w);

            screen[y * screen_w + x] = 0xff000000u | v << 16 | ((x / 40 + y / 40) & 1 ? v : v / 2) << 8 | (255 - v);
        }
    for (int y = 0; y < frame.height; y++)
        for (int x = 0; x < frame.width; x++)
        {
            uint32_t over = copied[y * frame.width + x], *under = &screen[(y + frame.y) * screen_w + x + frame.x];
            unsigned int a = over >> 24, out = 0xff;

            for (int shift = 16; shift >= 0; shift -= 8)
                out = out << 8 | ((over >> shift & 0xff) * a + (*under >> shift & 0xff) * (255 - a)) / 255;
            *under = out;
        }
    if (dir)
    {
        memset( &image, 0, sizeof(image) );
        image.version = PNG_IMAGE_VERSION;
        image.width = screen_w;
        image.height = screen_h;
        image.format = PNG_FORMAT_BGRA;
        snprintf( path, sizeof(path), "%s/%s", dir, name );
        assert( png_image_write_to_file( &image, path, 0, screen, 0, NULL ) );
    }
    free( screen );
    free( copied );
}

int main( int argc, char **argv )
{
    const char *dir = argc > 2 ? argv[2] : NULL;
    struct wine_nx_osk_frame frame, again;
    struct wine_nx_osk_point fingers[2];
    unsigned int before;
    uint8_t bgra[4], rgba[4];
    int i, shift_x, shift_y, q_x, q_y;

    font_path = argc > 1 ? argv[1] : "/System/Library/Fonts/Supplemental/Arial.ttf";

    /* Hidden, it reads nothing and draws nothing. */
    assert( !wine_nx_osk_visible() && !wine_nx_osk_input( OSK_A, 0, 0, NULL, 0, now ) );
    assert( !wine_nx_osk_frame( 1280, 720, &frame ) );
    expect( "" );

    /* Opened with Minus and B held: those do nothing until let go, so opening
     * it does not close it again. */
    wine_nx_osk_show( 1, OSK_MINUS | OSK_B );
    step( OSK_MINUS | OSK_B );
    step( OSK_MINUS );
    step( 0 );
    assert( wine_nx_osk_visible() );
    expect( "" );

    /* It starts on g. A holds it down while it is pressed and lets it go
     * when it comes up: the key alone, lower case. */
    press( OSK_A );
    expect( "+47 -47" );

    /* The function keys are the top row, as they are on a keyboard: three up
     * from g is it, and the key above g is F5. */
    press( OSK_UP );
    press( OSK_UP );
    press( OSK_UP );
    press( OSK_A );
    expect( "+74 -74" );

    /* Back to g. */
    wine_nx_osk_reset();
    wine_nx_osk_show( 1, 0 );

    /* X is Shift. Let go at once, it stays down for the key after it (sticky):
     * the key comes between its down and its up, as it would from a hand. */
    press( OSK_X );
    expect( "+10" );
    press( OSK_A );
    expect( "+47 -47 -10" );

    /* Pressed again, it lets go: a second tap leaves Shift off, and the key
     * after it goes out unshifted. */
    press( OSK_X );
    expect( "+10" );
    press( OSK_X );
    expect( "-10" );
    press( OSK_A );
    expect( "+47 -47" );

    /* A finger holds Shift while another presses a key: the two are down at
     * once, Shift first, and it goes up after the key. */
    assert( wine_nx_osk_frame( 1280, 720, &frame ) );
    key_point( &frame, 4, 0, &shift_x, &shift_y );
    key_point( &frame, 2, 1, &q_x, &q_y );
    fingers[0] = (struct wine_nx_osk_point){ shift_x, shift_y };
    assert( wine_nx_osk_input( 0, 0, 0, fingers, 1, now ) );
    now += 16 * MS;
    expect( "+10" );
    fingers[1] = (struct wine_nx_osk_point){ q_x, q_y };
    step_fingers( 0, fingers, 2 );
    expect( "+51" );
    /* Both let go: the key first, Shift after it. */
    step_fingers( 0, NULL, 0 );
    expect( "-51 -10" );
    now += 100 * MS;

    /* A function key by finger, held and let go like any other. */
    {
        int f_x, f_y;

        key_point( &frame, 0, 4, &f_x, &f_y );
        fingers[0] = (struct wine_nx_osk_point){ f_x, f_y };
    }
    step_fingers( 0, fingers, 1 );
    expect( "+74" );
    step_fingers( 0, NULL, 0 );
    expect( "-74" );
    now += 100 * MS;

    /* Two fingers, two keys at once: both down and both up, as a hand holds
     * two keys, so keys that must be held together work. */
    {
        int b_x, b_y;

        key_point( &frame, 4, 5, &b_x, &b_y );
        fingers[0] = (struct wine_nx_osk_point){ q_x, q_y };
        fingers[1] = (struct wine_nx_osk_point){ b_x, b_y };
        step_fingers( 0, fingers, 2 );
        expect( "+51 +42" );
        step_fingers( 0, NULL, 0 );
        expect( "-51 -42" );
        now += 100 * MS;
    }

    /* A finger on Shift and off at once, with nothing typed, leaves it down
     * for the next key, as X does; the next key takes it up. */
    fingers[0] = (struct wine_nx_osk_point){ shift_x, shift_y };
    step_fingers( 0, fingers, 1 );
    step_fingers( 0, NULL, 0 );
    expect( "+10" );
    fingers[0] = (struct wine_nx_osk_point){ q_x, q_y };
    step_fingers( 0, fingers, 1 );
    expect( "+51" );
    step_fingers( 0, NULL, 0 );
    expect( "-51 -10" );
    now += 100 * MS;
    expect( "" );

    /* From here the controller: the keyboard starts again on g. */
    wine_nx_osk_reset();
    wine_nx_osk_show( 1, 0 );

    /* Caps is VK_CAPITAL: the lock is the system's, not the keyboard's. Left
     * from g five times is Caps. */
    for (i = 0; i < 5; i++) press( OSK_LEFT );
    expect( "" );
    press( OSK_A );
    expect( "+14 -14" );
    /* With the lock on, a letter goes out as itself: the system makes it a
     * capital, as it does for a keyboard. */
    for (i = 0; i < 5; i++) press( OSK_RIGHT );
    press( OSK_A );
    expect( "+47 -47" );

    /* A key held repeats: the key stays down and another down goes out every
     * 60 ms after the first 500, which is what a held key of a keyboard
     * does. Here B, held by the controller. */
    {
        const char *got;
        uint64_t t = now;
        int i, downs = 0;

        wine_nx_osk_input( OSK_B, 0, 0, NULL, 0, t );
        expect( "+08" );
        /* Held, it is quiet for the first half second. */
        wine_nx_osk_input( OSK_B, 0, 0, NULL, 0, t + 400 * MS );
        expect( "" );
        /* Then a down every 60 ms, and the key never goes up while it is
         * held: the program sees one key down, repeated. */
        for (i = 0; i < 100; i++)
            wine_nx_osk_input( OSK_B, 0, 0, NULL, 0, t + (400 + i * 10) * MS );
        got = sent();
        assert( !strstr( got, "-08" ) );
        for (i = 0; got[i]; )
            if (!strncmp( got + i, "+08", 3 )) { downs++; i += 3; }
            else i++;
        assert( downs >= 5 );
        now = t + 1500 * MS;
        step( 0 );
        expect( "-08" );
    }

    /* Every key the controller presses is held while its button is: B is
     * Backspace, Y space, L and R the arrows, + Enter. */
    step( OSK_Y );
    step( 0 );
    expect( "+20 -20" );
    step( OSK_L );
    step( OSK_R );
    step( 0 );
    expect( "+25 +27 -25 -27" );
    step( OSK_PLUS );
    step( 0 );
    expect( "+0d -0d" );

    /* Closing lets go of everything that is down: nothing is left held. */
    step( OSK_B );
    expect( "+08" );
    press( OSK_MINUS );
    expect( "-08" );
    assert( !wine_nx_osk_visible() );

    /* The picture: ZL puts it at the top, ZR back at the bottom. */
    wine_nx_osk_reset();
    wine_nx_osk_show( 1, 0 );
    assert( wine_nx_osk_frame( 1280, 720, &again ) && again.y == 324 && again.x == 148 );
    before = again.generation;
    press( OSK_ZL );
    assert( wine_nx_osk_frame( 1280, 720, &frame ) && frame.y == 12 && frame.generation != before );
    save( dir, "osk-720-top.png", 1280, 720 );
    press( OSK_ZR );
    save( dir, "osk-720.png", 1280, 720 );

    /* A key that is down lights up, and so does the one the selection is on. */
    assert( wine_nx_osk_frame( 1280, 720, &frame ) );
    {
        void *held = malloc( (size_t)frame.width * frame.height * 4 );
        uint32_t *pixels = held;

        assert( wine_nx_osk_copy( 1280, 720, held, frame.width * 4, 0 ) == frame.generation );
        key_point( &frame, 4, 0, &shift_x, &shift_y );
        before = pixels[(shift_y - frame.y) * frame.width + shift_x - frame.x];
        fingers[0] = (struct wine_nx_osk_point){ shift_x, shift_y };
        step_fingers( 0, fingers, 1 );
        assert( wine_nx_osk_copy( 1280, 720, held, frame.width * 4, 0 ) );
        assert( pixels[(shift_y - frame.y) * frame.width + shift_x - frame.x] != before );
        step_fingers( 0, NULL, 0 );
        free( held );
    }

    /* Docked, the same keyboard, larger; the picture comes in either order. */
    assert( wine_nx_osk_frame( 1920, 1080, &frame ) && frame.width == 1476 && frame.height == 576 );
    save( dir, "osk-1080.png", 1920, 1080 );
    {
        void *pixels = malloc( (size_t)frame.width * frame.height * 4 );

        wine_nx_osk_copy( 1920, 1080, pixels, frame.width * 4, 0 );
        memcpy( bgra, pixels, 4 );
        wine_nx_osk_copy( 1920, 1080, pixels, frame.width * 4, 1 );
        memcpy( rgba, pixels, 4 );
        assert( bgra[0] == rgba[2] && bgra[1] == rgba[1] && bgra[2] == rgba[0] && bgra[3] == 0xff );
        free( pixels );
    }

    /* See-through: the frame is the whole screen, clear around the keyboard,
     * whose panel lets the game through and whose letters do not. A copy never
     * writes more than the frame its caller was given has room for. */
    {
        uint32_t *whole = malloc( 1280 * 720 * 4 ), *part, *turned = malloc( 1280 * 720 * 4 );
        struct wine_nx_osk_frame small;
        unsigned int least = 255, most = 0;

        wine_nx_osk_reset();
        wine_nx_osk_show( 1, 0 );
        assert( wine_nx_osk_frame( 1280, 720, &small ) && !wine_nx_osk_keyboard_translucent() );
        assert( !wine_nx_osk_opaque() );
        part = malloc( (size_t)small.width * small.height * 4 );
        wine_nx_osk_set_opacity( 40 );
        assert( wine_nx_osk_keyboard_translucent() );
        assert( !wine_nx_osk_copy( 1280, 720, part, small.width * 4, 0 ) );
        assert( wine_nx_osk_frame( 1280, 720, &frame ) && !frame.x && !frame.y );
        assert( frame.width == 1280 && frame.height == 720 && frame.generation != small.generation );
        assert( wine_nx_osk_copy( 1280, 720, whole, 1280 * 4, 0 ) == frame.generation );
        assert( wine_nx_osk_copy( 1280, 720, turned, 1280 * 4, 1 ) == frame.generation );
        for (i = 0; i < 1280 * 720; i++)
        {
            int x = i % 1280, y = i / 1280;
            unsigned int alpha = whole[i] >> 24;

            assert( turned[i] == ((whole[i] & 0xff00ff00u) | (whole[i] >> 16 & 0xff) | (whole[i] & 0xff) << 16) );
            if (x < small.x || x >= small.x + small.width || y < small.y || y >= small.y + small.height)
            {
                assert( !whole[i] );
                continue;
            }
            if (alpha < least) least = alpha;
            if (alpha > most) most = alpha;
        }
        assert( least == 40 * 255 / 100 && most == 255 );
        if (dir)
        {
            for (i = 0; i < 1280 * 720; i++)
            {
                unsigned int a = whole[i] >> 24, g = (i / 1280 / 40 + i % 1280 / 40) & 1 ? 0xb0 : 0x50, out = 0xff;

                for (int c = 16; c >= 0; c -= 8) out = out << 8 | ((whole[i] >> c & 0xff) * a + g * (255 - a)) / 255;
                whole[i] = out;
            }
            save_pixels( dir, "osk-720-see-through.png", whole, 1280, 720 );
        }
        /* A presenter that cannot blend: whole again until the next program. */
        assert( wine_nx_osk_opaque() && !wine_nx_osk_keyboard_translucent() && !wine_nx_osk_opaque() );
        assert( wine_nx_osk_frame( 1280, 720, &frame ) && frame.width == small.width && frame.x == small.x );
        assert( !wine_nx_osk_copy( 1280, 720, whole, 1280 * 4, 0 ) );
        assert( wine_nx_osk_copy( 1280, 720, part, small.width * 4, 0 ) == frame.generation );
        wine_nx_osk_reset();
        wine_nx_osk_show( 1, 0 );
        assert( wine_nx_osk_keyboard_translucent() );
        wine_nx_osk_set_opacity( 100 );
        assert( !wine_nx_osk_keyboard_translucent() );
        free( whole );
        free( part );
        free( turned );
    }

    /* A finger that was down when the keyboard opened presses nothing until
     * it lifts, as a button held when it opened does. */
    wine_nx_osk_reset();
    wine_nx_osk_show( 1, 0 );
    assert( wine_nx_osk_frame( 1280, 720, &frame ) );
    key_point( &frame, 2, 1, &q_x, &q_y );
    fingers[0] = (struct wine_nx_osk_point){ q_x, q_y };
    /* The finger is still the keyboard's, not the program's. */
    assert( wine_nx_osk_input( 0, 0, 0, fingers, 1, now ) );
    now += 16 * MS;
    expect( "" );
    step_fingers( 0, NULL, 0 );
    expect( "" );
    step_fingers( 0, fingers, 1 );
    expect( "+51" );
    step_fingers( 0, NULL, 0 );
    expect( "-51" );

    /* Close, the key itself: down from g is v, then Space; left is Esc, and
     * left again wraps round to Close. */
    wine_nx_osk_reset();
    wine_nx_osk_show( 1, 0 );
    press( OSK_DOWN );
    press( OSK_DOWN );
    press( OSK_LEFT );
    press( OSK_LEFT );
    press( OSK_A );
    assert( !wine_nx_osk_visible() );
    expect( "" );

    /* The controls panel: what the controller sends, over the program. It is
     * drawn where it says, at either size, and the keyboard takes the screen
     * from it: they are never up at once. */
    {
        static const struct wine_nx_osk_map_row rows[] =
        {
            { "A", "Left click" }, { "B", "Right click" }, { "ZR", "Left click" },
            { "D-pad up", "Arrow up" }, { "Left stick up", "W" }, { "Right stick up", "Mouse up" },
        };
        struct wine_nx_osk_frame panel;

        wine_nx_osk_map_show( 1, "Controls: the keyboard and mouse it gets", rows, 6 );
        assert( wine_nx_osk_map_visible() && !wine_nx_osk_visible() );
        assert( wine_nx_osk_frame( 1280, 720, &panel ) );
        assert( panel.width > 0 && panel.height > 0 && panel.x >= 0 && panel.y >= 0 );
        assert( panel.x + panel.width <= 1280 && panel.y + panel.height <= 720 );
        save( dir, "controls-720.png", 1280, 720 );
        /* Text on it, not a flat panel: the title, the rows and the hint leave
         * ink on the panel's own colour. Only where there is a font to draw
         * them with, which is the font the run was given. */
        {
            uint32_t *pixels = malloc( (size_t)panel.width * panel.height * 4 );
            uint32_t panel_colour;
            unsigned int ink = 0;
            FILE *font = fopen( font_path, "rb" );

            assert( pixels && wine_nx_osk_copy( 1280, 720, pixels, panel.width * 4, 0 ) );
            panel_colour = pixels[(panel.height - 3) * panel.width + 3];
            for (int y = 1; y < panel.height - 1; y++)
                for (int x = 1; x < panel.width - 1; x++)
                    if (pixels[y * panel.width + x] != panel_colour) ink++;
            if (font)
            {
                fclose( font );
                assert( ink > 1000 );
            }
            free( pixels );
            /* The other panel takes its place, as wide and higher, between the
             * frame and its copy: the room is for the one the frame was of. */
            {
                static const struct wine_nx_osk_map_row more[10] = { { "Game.exe", "Running" } };
                struct wine_nx_osk_frame tasks;

                wine_nx_osk_map_show( 1, "Controls: the keyboard and mouse it gets", rows, 6 );
                assert( wine_nx_osk_frame( 1280, 720, &panel ) );
                pixels = malloc( (size_t)panel.width * panel.height * 4 );
                wine_nx_osk_tasks_show( 1, "Tasks", more, 10 );
                assert( pixels && !wine_nx_osk_copy( 1280, 720, pixels, panel.width * 4, 0 ) );
                free( pixels );
                assert( wine_nx_osk_frame( 1280, 720, &tasks ) );
                assert( tasks.width == panel.width && tasks.height > panel.height );
                pixels = malloc( (size_t)tasks.width * tasks.height * 4 );
                assert( pixels && wine_nx_osk_copy( 1280, 720, pixels, tasks.width * 4, 0 ) == tasks.generation );
                free( pixels );
                wine_nx_osk_map_show( 1, "Controls: the keyboard and mouse it gets", rows, 6 );
                assert( wine_nx_osk_frame( 1280, 720, &panel ) );
            }
        }
        assert( wine_nx_osk_frame( 1920, 1080, &panel ) );
        assert( panel.x + panel.width <= 1920 && panel.y + panel.height <= 1080 );
        save( dir, "controls-1080.png", 1920, 1080 );

        /* The keyboard takes the screen from it. */
        wine_nx_osk_show( 1, 0 );
        assert( wine_nx_osk_visible() && !wine_nx_osk_map_visible() );
        assert( wine_nx_osk_frame( 1280, 720, &panel ) && panel.width == 984 );
        wine_nx_osk_show( 0, 0 );
        assert( !wine_nx_osk_map_visible() );

        /* Put up again and taken down, the picture goes with it. */
        wine_nx_osk_map_show( 1, "Controls: the keyboard and mouse it gets", rows, 6 );
        before = wine_nx_osk_generation();
        wine_nx_osk_map_show( 0, NULL, NULL, 0 );
        assert( !wine_nx_osk_map_visible() && wine_nx_osk_generation() != before );
        assert( !wine_nx_osk_frame( 1280, 720, &panel ) );
        wine_nx_osk_reset();
        assert( !wine_nx_osk_map_visible() && !wine_nx_osk_visible() );
    }

    /* The tasks panel: the same surface, the other view of it. It is drawn
     * where the controls panel is, the keyboard takes the screen from it, and
     * showing it again with new rows makes a new picture -- a panel that
     * counts every second must not show what was there when it opened. */
    {
        static const struct wine_nx_osk_map_row rows[] =
        {
            { "41 game", "78.2% on core 0" }, { "42 game", "9.7% on core 1" },
            { "12 server", "5.1% on core 2" }, { "Memory", "402 MB used, 210 MB free" },
        };
        static const struct wine_nx_osk_map_row fresher[] =
        {
            { "41 game", "12.4% on core 0" }, { "Memory", "404 MB used, 208 MB free" },
        };

        wine_nx_osk_tasks_show( 1, "Tasks: 3 threads, 0.9 cores, 58 fps", rows, 4 );
        assert( wine_nx_osk_map_visible() && !wine_nx_osk_visible() );
        assert( wine_nx_osk_frame( 1280, 720, &frame ) );
        assert( frame.x >= 0 && frame.y >= 0 && frame.x + frame.width <= 1280 &&
                frame.y + frame.height <= 720 );
        save( dir, "tasks-720.png", 1280, 720 );

        before = wine_nx_osk_generation();
        wine_nx_osk_tasks_show( 1, "Tasks: 2 threads, 0.2 cores, 61 fps", fresher, 2 );
        assert( wine_nx_osk_generation() != before );
        assert( wine_nx_osk_frame( 1280, 720, &frame ) );
        save( dir, "tasks-again-720.png", 1280, 720 );

        /* The controls panel takes it, and the keyboard takes the screen from
         * either. */
        wine_nx_osk_map_show( 1, "Controls: the controller", rows, 4 );
        assert( wine_nx_osk_map_visible() );
        wine_nx_osk_show( 1, 0 );
        assert( wine_nx_osk_visible() && !wine_nx_osk_map_visible() );
        wine_nx_osk_show( 0, 0 );
        wine_nx_osk_tasks_show( 1, "Tasks: 1 thread, 0.1 cores, 60 fps", fresher, 2 );
        wine_nx_osk_tasks_show( 0, NULL, NULL, 0 );
        assert( !wine_nx_osk_map_visible() );
        assert( !wine_nx_osk_frame( 1280, 720, &frame ) );
        wine_nx_osk_reset();
    }

    /* The hotbar: up beside the game, not over it, so nothing that asks for the
     * keyboard sees it; see-through but for the text; gone while a panel or
     * the keyboard is up; a new picture only when what it shows changes. */
    {
        struct wine_nx_hotbar bar = { .opacity = 85, .title = { "ZL", "ZR", "ZL > ZR", "ZR > ZL" } };
        static const char *const slots[] = { "1", "Ctrl+1", "L\xc3\xa9k\xc3\xa1rna", "F5", "R click", "Inventory of the ship", "", "Quicksave" };
        uint32_t *pixels, *rgba;
        int clear = 0, solid = 0, between = 0;

        for (int i = 0; i < 24; i++) snprintf( bar.label[i], sizeof(bar.label[0]), "%s", slots[i % 8] );
        assert( !wine_nx_hotbar_frame( 1280, 720, &frame ) );
        wine_nx_hotbar_set( &bar );
        assert( !wine_nx_hotbar_frame( 1280, 720, &frame ) );
        wine_nx_hotbar_show( 1, 3, 0, 1u << 1 );
        assert( !wine_nx_osk_visible() && !wine_nx_osk_map_visible() );
        assert( wine_nx_hotbar_frame( 1280, 720, &frame ) );
        assert( frame.x > 0 && frame.y > 540 && frame.x + frame.width < 1280 && frame.y + frame.height <= 720 );
        before = wine_nx_hotbar_generation();
        assert( frame.generation == before );
        wine_nx_hotbar_set( &bar );
        wine_nx_hotbar_show( 1, 3, 0, 1u << 1 );
        assert( wine_nx_hotbar_generation() == before );
        pixels = malloc( (size_t)frame.width * frame.height * 4 );
        rgba = malloc( (size_t)frame.width * frame.height * 4 );
        assert( pixels && rgba );
        assert( !wine_nx_hotbar_copy( 1280, 720, pixels, frame.width * 4 + 4, 0 ) );   /* another size's room */
        assert( wine_nx_hotbar_copy( 1280, 720, pixels, frame.width * 4, 0 ) == before );
        assert( wine_nx_hotbar_copy( 1280, 720, rgba, frame.width * 4, 1 ) == before );
        for (int i = 0; i < frame.width * frame.height; i++)
        {
            unsigned int alpha = pixels[i] >> 24;

            clear += !alpha;
            solid += alpha == 255;
            between += alpha > 100 && alpha < 230;
            assert( (pixels[i] & 0xff00ff00u) == (rgba[i] & 0xff00ff00u) && (pixels[i] & 0xff) == (rgba[i] >> 16 & 0xff) );
        }
        assert( clear > frame.width * frame.height / 5 && between > frame.width * frame.height / 5 && solid > 1000 );
        free( pixels );
        free( rgba );
        save_bar( dir, "hotbar-held-720.png", 1280, 720 );
        wine_nx_hotbar_show( 1, 3, 2, 0 );
        assert( wine_nx_hotbar_generation() != before );
        save_bar( dir, "hotbar-both-1080.png", 1920, 1080 );
        wine_nx_hotbar_show( 1, 3, -1, 0 );
        save_bar( dir, "hotbar-always-720.png", 1280, 720 );
        /* One side the hotbar's: its half alone, in the middle. */
        wine_nx_hotbar_show( 1, 1, 0, 0 );
        assert( wine_nx_hotbar_frame( 1280, 720, &frame ) && frame.width < 640 &&
                abs( 2 * frame.x + frame.width - 1280 ) <= 1 );
        save_bar( dir, "hotbar-one-720.png", 1280, 720 );
        assert( wine_nx_hotbar_frame( 640, 480, &frame ) && frame.x >= 0 && frame.x + frame.width <= 640 );
        assert( !wine_nx_hotbar_frame( 64, 48, &frame ) );
        wine_nx_osk_show( 1, 0 );
        assert( !wine_nx_hotbar_frame( 1280, 720, &frame ) );
        save( dir, "keyboard-after-hotbar-720.png", 1280, 720 );
        wine_nx_osk_show( 0, 0 );
        assert( wine_nx_hotbar_frame( 1280, 720, &frame ) );
        wine_nx_hotbar_show( 1, 0, -1, 0 );
        assert( !wine_nx_hotbar_frame( 1280, 720, &frame ) );
        wine_nx_osk_reset();
    }

    printf( "osk: keys held and let go, function keys, two keys at once, Shift held and "
            "sticky, Caps, repeats, closing, placement, the picture at 720p and 1080p, "
            "the controls panel, the tasks panel and the hotbar\n" );
    return 0;
}
