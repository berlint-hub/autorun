#!/usr/bin/env python3
"""The screen while Warcraft III shows a movie.

For each movie the game asks for 800x600 and opens a window of that size over
its own of 1280x720. The screen then went by the larger window, and the movie
stayed in its corner. Run as they are in the tree:
- winnx_drv.c, wine_nx_find_game_window: the window in front decides when it is
  all of the screen as it is, and the largest one otherwise;
- sysparams.c, add_modes and find_display_mode: with EmulateModelist=Y, which
  the game's fix sets, 800x600 is not there to take, and the movie is shown
  across 1280x720."""
import pathlib
import subprocess
import tempfile

root = pathlib.Path(__file__).resolve().parents[2]
driver = (root / 'dlls/win32u/winnx_drv.c').read_text()
sysparams = (root / 'dlls/win32u/sysparams.c').read_text()


def body(text, head):
    start = text.index(head + '\n{')
    return text[start:text.index('\n}\n', start) + 3] + '\n'


common = r'''
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define __SWITCH__ 1
#define TRUE 1
#define FALSE 0
typedef int BOOL, INT, LONG;
typedef unsigned int UINT, DWORD, UINT32;
typedef long long LONGLONG;
typedef struct { LONG left, top, right, bottom; } RECT;
typedef struct { LONG x, y; } POINT;
'''

windows = common + r'''
typedef struct window { int visible; RECT client; } *HWND;
#define SM_CXSCREEN 0
#define SM_CYSCREEN 1
#define GWL_STYLE 0
#define WS_VISIBLE 1
static int screen[2];
static HWND order[8];
static int get_system_metrics( int index ) { return screen[index]; }
static HWND NtUserGetDesktopWindow( void ) { return NULL; }
static HWND *list_window_children( HWND parent )
{
    HWND *list = malloc( sizeof(order) );
    (void)parent;
    return memcpy( list, order, sizeof(order) );
}
static DWORD get_window_long( HWND hwnd, int index ) { (void)index; return hwnd->visible; }
static void wine_nx_log_window( HWND hwnd, BOOL chosen ) { (void)hwnd; (void)chosen; }
static BOOL wine_nx_game_window( HWND hwnd, RECT *client ) { *client = hwnd->client; return hwnd->visible; }
''' + body(driver, 'static HWND wine_nx_find_game_window( RECT *client )') + r'''
static HWND find( int width, int height, HWND a, HWND b, HWND c )
{
    RECT client = {0};
    HWND found;

    screen[0] = width; screen[1] = height;
    memset( order, 0, sizeof(order) );
    order[0] = a; order[1] = b; order[2] = c;
    if ((found = wine_nx_find_game_window( &client ))) assert( !memcmp( &client, &found->client, sizeof(client) ) );
    return found;
}

int main( void )
{
    struct window game = { 1, { 0, 0, 1280, 720 } }, movie = { 1, { 0, 0, 800, 600 } };
    struct window dialog = { 1, { 240, 60, 1040, 660 } }, hidden = { 0, { 0, 0, 800, 600 } };

    /* The movie in the mode taken for it; without the mode, the game's window. */
    assert( find( 800, 600, &movie, &game, NULL ) == &movie );
    assert( find( 1280, 720, &movie, &game, NULL ) == &game );
    /* Behind the game's window, hidden, or not from the corner: no say in it. */
    assert( find( 800, 600, &game, &movie, NULL ) == &game );
    assert( find( 800, 600, &hidden, &game, NULL ) == &game );
    assert( find( 800, 600, &dialog, &game, NULL ) == &game );
    assert( find( 800, 600, &dialog, &movie, &game ) == &game );
    /* One hidden in front of it is not in front. */
    assert( find( 800, 600, &hidden, &movie, &game ) == &movie );
    assert( find( 1280, 720, &movie, NULL, NULL ) == &movie );
    assert( !find( 1280, 720, NULL, NULL, NULL ) );
    return 0;
}
'''

modes = common + r'''
#define TRACE(...) do {} while (0)
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define DISPLAY_DEVICE_ATTACHED_TO_DESKTOP 1
#define DM_BITSPERPEL 1
#define DM_PELSWIDTH 2
#define DM_PELSHEIGHT 4
#define DM_DISPLAYFREQUENCY 8
#define DM_DISPLAYORIENTATION 16
#define DM_DISPLAYFLAGS 32
#define DM_DISPLAYFIXEDOUTPUT 64
#define DM_INTERLACED 2
#define WINE_DM_UNSUPPORTED 0x80000000
#define ENUM_CURRENT_SETTINGS 1
#define ENUM_REGISTRY_SETTINGS 2
#define WINE_ENUM_PHYSICAL_SETTINGS 3
#define REG_BINARY 3
#define REG_DWORD 4
#define NEXT_DEVMODEW(mode) ((mode) + 1)
typedef struct
{
    DWORD dmSize, dmDriverExtra, dmFields, dmBitsPerPel, dmPelsWidth, dmPelsHeight, dmDisplayFrequency;
    DWORD dmDisplayOrientation, dmDisplayFlags, dmDisplayFixedOutput;
} DEVMODEW;
struct source { int key; DWORD state_flags; UINT mode_count; DEVMODEW current, physical; } the_source = { 1, 1, 0, {0}, {0} };
struct device_manager_ctx { BOOL is_primary; DEVMODEW primary; };
static int sources;
#define list_empty( list ) 0
#define list_tail( list ) (&the_source)
#define LIST_ENTRY( elem, type, field ) (elem)
static BOOL emulate_modeset = TRUE, own_mode_only;
static const int physicalW, modesW = 1, mode_countW = 2;
static DEVMODEW stored[4], offered[8];
static BOOL is_detached_mode( const DEVMODEW *mode ) { return !mode->dmPelsWidth || !mode->dmPelsHeight; }
static void reg_delete_value( int key, int name ) { (void)key; (void)name; stored[WINE_ENUM_PHYSICAL_SETTINGS].dmSize = 0; }
static BOOL read_source_mode( int key, int index, DEVMODEW *mode )
{
    (void)key;
    if (!stored[index].dmSize) return FALSE;
    *mode = stored[index];
    return TRUE;
}
static BOOL write_source_mode( int key, int index, const DEVMODEW *mode ) { (void)key; stored[index] = *mode; return TRUE; }
static BOOL set_reg_value( int key, int name, int type, const void *value, DWORD size )
{
    (void)key; (void)type;
    if (name != modesW) return TRUE;
    memset( offered, 0, sizeof(offered) );
    assert( size < sizeof(offered) );
    memcpy( offered, value, size );
    return TRUE;
}
static DEVMODEW *get_virtual_modes( const DEVMODEW *initial, const DEVMODEW *maximum, const DEVMODEW *host_modes,
                                    UINT host_modes_count, UINT32 *modes_count )
{
    static const UINT sizes[][2] = { { 640, 480 }, { 800, 600 }, { 1280, 720 } };
    DEVMODEW *list = malloc( sizeof(*list) * ARRAY_SIZE(sizes) );
    UINT i;

    (void)maximum; (void)host_modes; (void)host_modes_count;
    for (i = 0; i < ARRAY_SIZE(sizes); i++)
    {
        list[i] = *initial;
        list[i].dmPelsWidth = sizes[i][0];
        list[i].dmPelsHeight = sizes[i][1];
    }
    *modes_count = ARRAY_SIZE(sizes);
    return list;
}
''' + body(sysparams, 'static void add_modes( const DEVMODEW *current, UINT host_modes_count, const DEVMODEW *host_modes, void *param )') \
    + body(sysparams, 'static const DEVMODEW *find_display_mode( const DEVMODEW *modes, DEVMODEW *devmode )') + r'''
static BOOL takes( UINT width, UINT height )
{
    DEVMODEW mode = { .dmSize = sizeof(mode), .dmFields = DM_BITSPERPEL | DM_PELSWIDTH | DM_PELSHEIGHT,
                      .dmBitsPerPel = 32, .dmPelsWidth = width, .dmPelsHeight = height };
    return find_display_mode( offered, &mode ) != NULL;
}

int main( void )
{
    DEVMODEW screen = { .dmSize = sizeof(screen), .dmFields = DM_BITSPERPEL | DM_PELSWIDTH | DM_PELSHEIGHT,
                        .dmBitsPerPel = 32, .dmPelsWidth = 1280, .dmPelsHeight = 720, .dmDisplayFrequency = 60 };
    struct device_manager_ctx ctx = { TRUE, {0} };

    for (emulate_modeset = 0; emulate_modeset < 2; emulate_modeset++)
    {
        memset( stored, 0, sizeof(stored) );
        own_mode_only = FALSE;
        add_modes( &screen, 1, &screen, &ctx );
        assert( the_source.mode_count == 3 && takes( 800, 600 ) && takes( 1280, 720 ) );
        /* The fix: nothing but the screen's own, which is the current one. */
        own_mode_only = TRUE;
        add_modes( &screen, 1, &screen, &ctx );
        assert( the_source.mode_count == 1 && !takes( 800, 600 ) && !takes( 640, 480 ) && takes( 1280, 720 ) );
        assert( the_source.current.dmPelsWidth == 1280 && stored[WINE_ENUM_PHYSICAL_SETTINGS].dmPelsWidth == 1280 );
        /* A screen that followed a window (wine_nx_fit_screen) stays with it. */
        stored[ENUM_CURRENT_SETTINGS].dmPelsWidth = 1024;
        stored[ENUM_CURRENT_SETTINGS].dmPelsHeight = 768;
        add_modes( &screen, 1, &screen, &ctx );
        assert( the_source.current.dmPelsWidth == 1024 && the_source.physical.dmPelsWidth == 1280 && !takes( 1024, 768 ) );
    }
    return 0;
}
'''

with tempfile.TemporaryDirectory(prefix='autorun-movie-screen-') as tmp:
    for name, code in (('windows', windows), ('modes', modes)):
        source = pathlib.Path(tmp) / (name + '.c')
        source.write_text(code)
        binary = pathlib.Path(tmp) / name
        subprocess.run(['cc', '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-Wno-unused-variable', '-fsanitize=address,undefined',
                        str(source), '-o', str(binary)], check=True)
        subprocess.run([str(binary)], check=True)

# Read for the program, and before the first list of modes is made.
init = sysparams[sysparams.index('void sysparams_init(void)\n{'):]
init = init[:init.index('\n}\n')]
assert '"EmulateModelist", buffer, sizeof(buffer) ))\n        own_mode_only = IS_OPTION_TRUE( buffer[0] );' in init
print('a movie\'s window has the screen, and the fix keeps the screen\'s own mode: ok')
