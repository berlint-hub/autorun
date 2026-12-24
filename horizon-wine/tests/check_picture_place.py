#!/usr/bin/env python3
"""Where a picture of another size than the screen's is shown, and that a
finger lands on what it sees there (source/picture_place.h).

Runs both ends of "Picture of another mode" as they are in the tree:
- win32u's mapping between a program's coordinates and the screen's
  (sysparams.c: source_virt_to_raw_ratios, map_monitor_rect), by which
  windows and the pictures of OpenGL programs are placed as well;
- the place vulkan.c gives a Vulkan or Direct3D program's picture
  (nx_place_picture), and what it tells the mapping of it (nx_vulkan_shows);
for every usual mode, setting, kind of upscaling and render resolution, with
display mode emulation on and off. The corners of the window have to be the
corners of the picture. Without Vulkan, and with the setting left alone, both
are held to the formulas they had before they shared one."""
import pathlib
import subprocess
import tempfile

root = pathlib.Path(__file__).resolve().parents[2]
sysparams = (root / 'dlls/win32u/sysparams.c').read_text()
vulkan = (root / 'dlls/win32u/vulkan.c').read_text()
private = (root / 'dlls/win32u/win32u_private.h').read_text()


def body(text, head):
    start = text.index(head)
    return text[start:text.index('\n}\n', start) + 3] + '\n'


def lines(text, start, end):
    at = text.index(start)
    return text[at:text.index(end, at) + len(end)] + '\n'


harness = r'''
#include <assert.h>
#include <limits.h>
#include <math.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "picture_place.h"
#include "gl_render_scale.h"

#define __SWITCH__ 1
#define TRUE 1
#define FALSE 0
#define TRACE(...) do {} while (0)
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define min(a, b) ((a) < (b) ? (a) : (b))
#define max(a, b) ((a) > (b) ? (a) : (b))
typedef int BOOL, LONG;
typedef unsigned int UINT;
typedef int64_t INT64;
typedef void *HWND;
typedef struct { LONG left, top, right, bottom; } RECT;
typedef struct { UINT width, height; } VkExtent2D;
typedef struct
{
    UINT dmSize;
    struct { LONG x, y; } dmPosition;
    UINT dmPelsWidth, dmPelsHeight;
} DEVMODEW;
typedef enum { MDT_DEFAULT = 0, MDT_RAW_DPI = 2 } MONITOR_DPI_TYPE;
#define DISPLAY_DEVICE_ATTACHED_TO_DESKTOP 1
struct ratio { UINT num, den; };
struct source { DEVMODEW physical, current; UINT state_flags; };
struct monitor { struct source *source; };

/* The settings, and the program's window. */
int wine_nx_picture_mode, wine_nx_render_width, wine_nx_render_height;
static BOOL emulate_modeset;
static int nx_upscaling_mode;
static float nx_upscaling_sharpness;
static struct source screen = { .state_flags = DISPLAY_DEVICE_ATTACHED_TO_DESKTOP };
static struct monitor monitor = { &screen };
static RECT window;

static struct ratio monitor_get_dpi( struct monitor *m, MONITOR_DPI_TYPE type, struct ratio *x, struct ratio *y )
{
    (void)m; (void)type; (void)x; (void)y;
    return (struct ratio){ 96, 1 };
}
static BOOL source_get_current_settings( struct source *source, DEVMODEW *mode ) { *mode = source->current; return TRUE; }
static RECT map_dpi_rect( RECT rect, struct ratio from, struct ratio to ) { (void)from; (void)to; abort(); return rect; }
static void SetRect( RECT *rect, LONG left, LONG top, LONG right, LONG bottom ) { *rect = (RECT){ left, top, right, bottom }; }
static BOOL get_surface_rect( HWND hwnd, RECT *rect, UINT dpi ) { (void)hwnd; (void)dpi; *rect = window; return TRUE; }
static UINT NtUserGetDpiForWindow( HWND hwnd ) { (void)hwnd; return 96; }
static char said[512];
static void nx_vk_trace( const char *format, ... )
{
    va_list args; va_start( args, format ); vsnprintf( said, sizeof(said), format, args ); va_end( args );
}
'''

shown = r'''
/* The server's side: each monitor's place on the screen, and where the pointer
 * is held, both as it was last told. */
static pthread_mutex_t display_lock = PTHREAD_MUTEX_INITIALIZER;
static RECT server_monitor, server_clip, clip;
static int told, clipped;
static RECT to_screen( RECT rect );
static BOOL NtUserGetClipCursor( RECT *rect ) { *rect = clip; return TRUE; }
static BOOL lock_display_devices( BOOL force ) { assert( !force ); pthread_mutex_lock( &display_lock ); return TRUE; }
static void unlock_display_devices( void ) { pthread_mutex_unlock( &display_lock ); }
static void set_winstation_monitors( BOOL reset ) { assert( reset ); told++; server_monitor = to_screen( window ); }
static BOOL NtUserClipCursor( const RECT *rect ) { assert( told ); clipped++; server_clip = to_screen( *rect ); return TRUE; }
'''

main = r'''
static const struct ratio none = { 0, 1 };
static RECT to_screen( RECT rect ) { return map_monitor_rect( &monitor, rect, none, MDT_DEFAULT, none, MDT_RAW_DPI ); }
static RECT to_program( RECT rect ) { return map_monitor_rect( &monitor, rect, none, MDT_RAW_DPI, none, MDT_DEFAULT ); }
static BOOL same( RECT a, RECT b ) { return !memcmp( &a, &b, sizeof(a) ); }
static BOOL near( RECT a, double left, double top, double right, double bottom, double x, double y )
{
    return fabs( a.left - left ) <= x && fabs( a.right - right ) <= x && fabs( a.top - top ) <= y && fabs( a.bottom - bottom ) <= y;
}

/* The mapping as it was: the ratio both ways. */
static void old_ratios( int mode, UINT phys_w, UINT phys_h, UINT cur_w, UINT cur_h, double *x, double *y )
{
    if (!emulate_modeset && mode != 3) mode = 2;
    if (mode == 3) *x = *y = 1;
    else if (mode == 2) *x = (double)phys_w / cur_w, *y = (double)phys_h / cur_h;
    else if (mode == 1) *x = *y = fmax( (double)phys_w / cur_w, (double)phys_h / cur_h );
    else *x = *y = fmin( (double)phys_w / cur_w, (double)phys_h / cur_h );
}

/* And Vulkan's picture, which was always shown whole. */
static void old_constants( const VkExtent2D *extents, const VkExtent2D *host, BOOL fsr, float *offset, float *size )
{
    float scale = min( (float)host->width / extents->width, (float)host->height / extents->height );
    BOOL integer = nx_upscaling_mode == 2;

    if (!fsr && integer && scale >= 1.0f) scale = floorf( scale );
    size[0] = extents->width * scale;
    size[1] = extents->height * scale;
    if (fsr || integer)
    {
        size[0] = min( floorf( size[0] + 0.5f ), host->width );
        size[1] = min( floorf( size[1] + 0.5f ), host->height );
        offset[0] = floorf( (host->width - size[0]) / 2 );
        offset[1] = floorf( (host->height - size[1]) / 2 );
    }
    else
    {
        offset[0] = (host->width - size[0]) / 2;
        offset[1] = (host->height - size[1]) / 2;
    }
    if (!fsr) offset[0] -= 0.5f, offset[1] -= 0.5f;
}

#define CHECK(condition) do { if (!(condition)) { \
    fprintf( stderr, "%ux%u on %ux%u, picture %d, upscaling %d, emulation %d, drawn at %ux%u: %s\n  %s\n  %d,%d-%d,%d\n", \
             mode_w, mode_h, screen_w, screen_h, setting, nx_upscaling_mode, emulate_modeset, swapchain.extents.width, \
             swapchain.extents.height, #condition, said, on.left, on.top, on.right, on.bottom ); abort(); } } while (0)

static int runs;

static void test_mode( UINT screen_w, UINT screen_h, UINT mode_w, UINT mode_h, int setting )
{
    const int mode = setting < 0 || setting > 3 ? 0 : setting;
    struct surface surface = { NULL };
    struct swapchain swapchain = { .surface = &surface, .nx_extent = { screen_w, screen_h }, .extents = { mode_w, mode_h } };
    const struct nx_picture *picture = &swapchain.nx_picture;
    struct fs_hack_scaler scaler;
    double x, y, width = mode_w, height = mode_h, right, bottom;
    VkExtent2D forced;
    float offset[2], size[2], given[4];
    BOOL scaled, moved;
    RECT plain, on = {0};

    screen.physical.dmPelsWidth = screen_w;
    screen.physical.dmPelsHeight = screen_h;
    screen.current.dmPelsWidth = mode_w;
    screen.current.dmPelsHeight = mode_h;
    SetRect( &window, 0, 0, mode_w, mode_h );
    SetRect( &clip, 0, 0, mode_w / 2, mode_h );
    wine_nx_picture_mode = setting;
    runs++;

    /* No Vulkan: where windows and OpenGL's pictures are, as it was. */
    assert( nx_vulkan.picture == NX_VULKAN_NONE );
    plain = on = to_screen( window );
    old_ratios( mode, screen_w, screen_h, mode_w, mode_h, &x, &y );
    CHECK( near( on, screen_w / 2.0 - mode_w * x / 2, screen_h / 2.0 - mode_h * y / 2, screen_w / 2.0 + mode_w * x / 2,
                 screen_h / 2.0 + mode_h * y / 2, 0.51, 0.51 ) );

    /* OpenGL's own frames with frame generation: over the whole screen, as
     * the console stretches them without it. */
    swapchain.surface = NULL;
    nx_place_picture( &swapchain );
    CHECK( !picture->left && !picture->top && picture->width == screen_w && picture->height == screen_h &&
           !picture->whole_steps && !picture->bars[0] && !picture->bars[1] );
    if (!emulate_modeset && mode != 3) CHECK( near( on, 0, 0, screen_w, screen_h, 0, 0 ) );
    swapchain.surface = &surface;

    /* The program's Vulkan or Direct3D picture, drawn smaller under a render
     * resolution forced on it. */
    if (nx_forced_render_extent( mode_w, mode_h, &forced )) swapchain.extents = forced;
    else if (wine_nx_render_width) return;
    scaled = swapchain.extents.width != screen_w || swapchain.extents.height != screen_h;
    nx_place_picture( &swapchain );
    right = picture->left + picture->width;
    bottom = picture->top + picture->height;
    CHECK( picture->bars[0] == (picture->left >= 0.5) && picture->bars[1] == (picture->top >= 0.5) );
    CHECK( fabs( picture->left + right - screen_w ) <= 1 && fabs( picture->top + bottom - screen_h ) <= 1 );
    /* What the setting says of it. */
    if (mode == 3) CHECK( picture->width == mode_w && picture->height == mode_h );
    else if (picture->whole_steps)
    {
        const UINT steps = min( screen_w / swapchain.extents.width, screen_h / swapchain.extents.height );

        if (steps) CHECK( picture->width == swapchain.extents.width * steps && picture->height == swapchain.extents.height * steps );
        else CHECK( picture->width <= screen_w && picture->height <= screen_h );
    }
    else if (mode == 2) CHECK( !picture->left && !picture->top && picture->width == screen_w && picture->height == screen_h );
    else
    {
        if (mode == 1) CHECK( picture->width >= screen_w - 0.01 && picture->height >= screen_h - 0.01 );
        else CHECK( picture->width <= screen_w + 0.01 && picture->height <= screen_h + 0.01 );
        CHECK( fabs( picture->width - screen_w ) < 0.01 || fabs( picture->height - screen_h ) < 0.01 );
        /* In the window's shape, however few pixels it is drawn with. */
        CHECK( fabs( picture->width * mode_h - picture->height * mode_w ) <= max( mode_w, mode_h ) );
    }
    /* FSR enlarges, and nothing else. */
    CHECK( !swapchain.fsr || (scaled && nx_upscaling_mode == 1) );
    if (scaled && nx_upscaling_mode == 1)
    {
        if (picture->width >= swapchain.extents.width && picture->height >= swapchain.extents.height) CHECK( swapchain.fsr );
        if (picture->width <= swapchain.extents.width && picture->height <= swapchain.extents.height)
            CHECK( swapchain.fsr == (picture->width == swapchain.extents.width && picture->height == swapchain.extents.height) );
        /* A little smaller one way and larger the other: still what it is for. */
        if (picture->width < swapchain.extents.width * 0.79 || picture->height < swapchain.extents.height * 0.79) CHECK( !swapchain.fsr );
        else if ((picture->width > swapchain.extents.width || picture->height > swapchain.extents.height) &&
                 picture->width > swapchain.extents.width * 0.81 && picture->height > swapchain.extents.height * 0.81)
            CHECK( swapchain.fsr );
        CHECK( !!strstr( said, "FSR 1.0" ) == !!swapchain.fsr );
    }
    /* What the shader is told is that place. */
    get_fs_hack_scaler( &swapchain, &swapchain.nx_extent, &scaler );
    for (int i = 0; i < 2; i++)
    {
        const UINT all = i ? screen_h : screen_w;
        const struct fsr_constants *fsr = &scaler.constants.fsr;
        const double from = i ? picture->top : picture->left, to = i ? bottom : right;

        given[i] = swapchain.fsr ? fsr->centre[i] - fsr->reach[i] + 0.5f : scaler.constants.blit.offset[i];
        given[2 + i] = swapchain.fsr ? 2 * fsr->reach[i] : scaler.constants.blit.extents[i];
        CHECK( fabs( given[i] - (swapchain.fsr ? from : from - 0.5) ) < 0.01 && fabs( given[2 + i] - (to - from) ) < 0.01 );
        /* The blit's run over the screen; EASU's over the picture on it, and no farther than it has to. */
        if (!swapchain.fsr) CHECK( scaler.groups[i] == (all + 7) / 8 );
        else
        {
            const double end = fsr->from[i] + 8.0 * scaler.groups[i];

            CHECK( fsr->from[i] >= 0 && !(fsr->from[i] % 8) && fsr->from[i] <= max( from, 0 ) && fsr->from[i] >= from - 9 );
            CHECK( end >= min( to, all ) && end <= min( to + 9, (all + 7) / 8 * 8 ) );
        }
    }
    CHECK( scaler.size == (swapchain.fsr ? sizeof(struct fsr_constants) : sizeof(struct fs_hack_constants)) );
    /* Shown whole, the setting's default, it is where it was. */
    if (mode == 0 && scaled && swapchain.extents.width * mode_h == swapchain.extents.height * mode_w)
    {
        old_constants( &swapchain.extents, &swapchain.nx_extent, nx_upscaling_mode == 1 && screen_w >= swapchain.extents.width &&
                       screen_h >= swapchain.extents.height, offset, size );
        for (int i = 0; i < 2; i++) CHECK( fabsf( given[i] - offset[i] ) < 0.01f && fabsf( given[2 + i] - size[i] ) < 0.01f );
    }

    /* A finger: the window's corners are the picture's, and the other way
     * round, but for the pixels FSR's and the whole steps' place is rounded
     * to. */
    told = clipped = 0;
    nx_swapchain_shows( picture );
    on = to_screen( window );
    moved = !same( on, plain );
    CHECK( near( on, picture->left, picture->top, right, bottom, 1, 1 ) );
    SetRect( &on, floor( picture->left + 0.5 ), floor( picture->top + 0.5 ), floor( right + 0.5 ), floor( bottom + 0.5 ) );
    on = to_program( on );
    CHECK( near( on, 0, 0, width, height, 1 + 1.5 * mode_w / picture->width, 1 + 1.5 * mode_h / picture->height ) );
    /* The server is told when the place moves, and holds the pointer there. */
    if (moved) CHECK( told == 1 && clipped == 1 && same( server_monitor, to_screen( window ) ) && same( server_clip, to_screen( clip ) ) );
    CHECK( told <= 1 );
    if (emulate_modeset && !picture->whole_steps) CHECK( !moved && !told );
    told = 0;
    nx_swapchain_shows( picture );
    CHECK( !told );
    /* And when Vulkan has gone. */
    nx_vulkan_shows( NX_VULKAN_NONE, 0, 0 );
    CHECK( same( to_screen( window ), plain ) && told == (moved ? 1 : told) );
    if (moved) CHECK( same( server_monitor, plain ) );
}

int main( void )
{
    static const UINT modes[][2] = { { 320, 200 }, { 320, 240 }, { 400, 300 }, { 512, 384 }, { 640, 350 }, { 640, 360 },
        { 640, 400 }, { 640, 480 }, { 720, 480 }, { 720, 576 }, { 800, 600 }, { 848, 480 }, { 854, 480 }, { 960, 540 },
        { 960, 600 }, { 960, 720 }, { 1024, 576 }, { 1024, 600 }, { 1024, 768 }, { 1152, 864 }, { 1280, 600 }, { 1280, 720 },
        { 1280, 768 }, { 1280, 800 }, { 1280, 960 }, { 1280, 1024 }, { 1360, 768 }, { 1366, 768 }, { 1400, 1050 }, { 1440, 900 },
        { 1600, 900 }, { 1600, 1200 }, { 1680, 1050 }, { 1920, 1080 }, { 1920, 1200 }, { 2560, 1440 }, { 333, 777 },
        { 1500, 500 }, { 1700, 500 }, { 500, 850 }, { 500, 950 } };
    static const UINT screens[][2] = { { 1280, 720 }, { 1920, 1080 } }, forced[][2] = { { 0, 0 }, { 640, 360 }, { 854, 480 }, { 960, 540 } };

    for (unsigned int m = 0; m < ARRAY_SIZE(modes); m++)
        for (unsigned int s = 0; s < ARRAY_SIZE(screens); s++)
            for (unsigned int f = 0; f < ARRAY_SIZE(forced); f++)
                for (int setting = -1; setting <= 4; setting++)
                    for (nx_upscaling_mode = 0; nx_upscaling_mode < 3; nx_upscaling_mode++)
                        for (emulate_modeset = 0; emulate_modeset < 2; emulate_modeset++)
                        {
                            wine_nx_render_width = forced[f][0];
                            wine_nx_render_height = forced[f][1];
                            test_mode( screens[s][0], screens[s][1], modes[m][0], modes[m][1], setting );
                        }

    /* The mode this is about most: 4:3 over all of a 16:9 screen, by FSR. */
    {
        struct surface surface = { NULL };
        struct swapchain swapchain = { .surface = &surface, .nx_extent = { 1280, 720 }, .extents = { 640, 480 } };

        wine_nx_render_width = wine_nx_render_height = 0;
        wine_nx_picture_mode = PICTURE_STRETCHED;
        nx_upscaling_mode = 1;
        nx_place_picture( &swapchain );
        assert( swapchain.fsr && !strcmp( said, "[NXVK] a picture of 640x480 is shown over 1280x720 of the 1280x720 screen, "
                                                "from 0,0: stretched, FSR 1.0" ) );
        swapchain.extents = (VkExtent2D){ 1024, 768 };  /* a little lower, a good deal wider */
        nx_place_picture( &swapchain );
        assert( swapchain.fsr );
        wine_nx_picture_mode = PICTURE_EDGES;
        nx_place_picture( &swapchain );
        assert( swapchain.fsr && !strcmp( said, "[NXVK] a picture of 1024x768 is shown over 1280x960 of the 1280x720 screen, "
                                                "from 0,-120: edges cropped, FSR 1.0" ) );
    }
    printf( "pictures of another mode: %d places, the finger on each\n", runs );
    return 0;
}
'''

mapping = (lines(sysparams, '/* What the program\'s Vulkan shows (nx_vulkan_shows)', '} nx_vulkan;\n') +
           body(sysparams, 'static void source_virt_to_raw_ratios(') + body(sysparams, 'static RECT map_monitor_rect('))
tell = body(sysparams, 'void nx_vulkan_shows( enum nx_vulkan_picture picture, UINT width, UINT height )\n{')
place = (lines(vulkan, 'struct nx_picture\n{', '\n};\n') +
         'struct surface { HWND hwnd; };\n'
         'struct swapchain { struct surface *surface; VkExtent2D nx_extent, extents; struct nx_picture nx_picture; BOOL fsr; };\n' +
         lines(vulkan, 'struct fs_hack_constants\n{', '\n};\n') + '#include "fshack_fsr.h"\n' +
         lines(vulkan, 'struct fs_hack_scaler\n{', '\n};\n') +
         ''.join(body(vulkan, head) for head in ('static BOOL fs_hack_is_integer(void)\n{', 'static BOOL nx_forced_render_extent(',
                                                 'static BOOL extents_equals(', 'static void nx_place_picture(',
                                                 'static void get_fs_hack_scaler(', 'static void nx_swapchain_shows(')))
kinds = lines(private, 'enum nx_vulkan_picture', ';\n')

with tempfile.TemporaryDirectory(prefix='autorun-picture-place-') as tmp:
    source = pathlib.Path(tmp) / 'picture_place.c'
    source.write_text(harness + kinds + mapping + shown + tell + place + main)
    binary = pathlib.Path(tmp) / 'picture_place'
    subprocess.run(['cc', '-std=gnu11', '-O1', '-g', '-Wall', '-Wextra', '-Werror', '-Wno-address', '-Wno-sign-compare',
                    '-Wno-unused-parameter', '-I', str(root / 'horizon-wine/source'), '-I', str(root / 'dlls/win32u'), '-fsanitize=address,undefined',
                    '-fno-sanitize-recover=undefined', str(source), '-lm', '-lpthread', '-o', str(binary)], check=True)
    print(subprocess.run([str(binary)], check=True, stdout=subprocess.PIPE, text=True).stdout.strip())

# Who tells the mapping, and who asks it: the swapchain when it is made and
# when the last has gone, and win32u's OpenGL for its framebuffer's picture.
create = body(vulkan, 'static VkResult win32u_vkCreateSwapchainKHR(')
assert create.rindex('nx_swapchain_shows( &swapchain->nx_picture );') > create.index('p_insert_object')
assert create.index('p_insert_object') < create.index('nx_place_picture( swapchain );')
gone = body(vulkan, 'static void nx_swapchain_gone(void)\n{')
assert 'nx_vulkan_shows( NX_VULKAN_NONE, 0, 0 );' in gone
opengl = (root / 'dlls/win32u/opengl.c').read_text()
assert '*rect = map_rect_virt_to_raw( *rect, dpi );' in body(opengl, 'static BOOL client_surface_screen_rect(')
print('one place for the picture, the pointer and the windows')
