/* Host ASan/UBSan test for carafe_menu + carafe_settings + carafe_draw +
 * carafe_registry + osk.c menu delegation hooks.
 *   cc -std=gnu11 -D_GNU_SOURCE -D__SWITCH__ -Ihorizon-wine/source -Ihorizon-wine/tests/controls-shims \
 *      -Ihorizon-wine/tests/controls-shims/SDL2 horizon-wine/tests/controls_menu.c \
 *      horizon-wine/source/carafe_{menu,settings,draw,text,registry,overlay}.c horizon-wine/source/osk.c \
 *      horizon-wine/source/input_profile.c -lpthread -lm
 */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <switch.h>

#include "../source/carafe_draw.h"
#include "../source/carafe_menu.h"
#include "../source/carafe_overlay.h"
#include "../source/carafe_registry.h"
#include "../source/carafe_settings.h"
#include "../source/framegen_depth_keys.h"
#include "../source/input_profile.h"
#include "../source/osk.h"

extern void wine_nx_menu_poll( u64 held );
extern int wine_nx_osk_translucent( void );
extern void carafeRegistryLoaded( void );

int wine_nx_swkbd_auto_enabled = 1;
struct input_profile wine_nx_input_profile;

static int g_gfx_calls;
static int g_gfx_limit = -1;
static int g_gfx_vsync = -1;
static int g_quit_calls;
static int g_hid_registered;
static int g_reg_locks;
static int g_reg_sets;
static int g_mock_reg_ok;
u64 controls_test_tick = 19200000ull;

void wine_nx_runtime_trace( const char *msg )
{
    (void)msg;
}

int wine_nx_osk_font( const void **data, size_t *size )
{
    (void)data; (void)size;
    return 0;
}

void wine_nx_graphics_configure( int frame_limit, int vsync )
{
    g_gfx_calls++;
    g_gfx_limit = frame_limit;
    g_gfx_vsync = vsync;
}

/* What follows a setting while the game runs. */
int wine_nx_low_latency = 1, wine_nx_auto_refresh, wine_nx_gl_no_finish;
int wine_nx_ambient_occlusion, wine_nx_ambient_occlusion_view, wine_nx_ambient_occlusion_began, wine_nx_bloom;
int wine_nx_bump_mapping, wine_nx_clarity, wine_nx_trails, wine_nx_sharpness_by_depth, wine_nx_sharpness_by_depth_began;
static float g_sharpness = -1.0f, g_gl_sharpness = -1.0f;

void wine_nx_sharpness_configure( float sharpness )
{
    g_sharpness = sharpness;
}

void wine_nx_gl_sharpness_configure( float sharpness )
{
    g_gl_sharpness = sharpness;
}

int wine_nx_distance_fog, wine_nx_distance_fog_began;
unsigned int wine_nx_vk_presents;
static int g_scanlines = -1, g_coarse = -1, g_blur = -1, g_depth = -1, g_framegen = -1, g_gl_framegen = -1;
static char g_audio[32];

static int g_grain = -1, g_vignette = -1, g_corners = -1;
void wine_nx_vignette_configure( int strength ) { g_vignette = strength; }
void wine_nx_round_corners_configure( int size ) { g_corners = size; }
void wine_nx_film_grain_configure( int strength ) { g_grain = strength; }
void wine_nx_scanlines_configure( int strength, int coarse ) { g_scanlines = strength; g_coarse = coarse; }
void wine_nx_framegen_blur_configure( int strength ) { g_blur = strength; }
void wine_nx_framegen_depth_configure( int on ) { g_depth = on; }
static int g_adjusts[FRAMEGEN_DEPTH_KEYS];
void wine_nx_framegen_depth_adjust( int what, int value ) { g_adjusts[what] = value; }
void wine_nx_framegen_configure( int mode ) { g_framegen = mode; }
void wine_nx_gl_framegen_configure( int mode ) { g_gl_framegen = mode; }
static int g_framegen_inactive;
int wine_nx_framegen_active( void ) { return !g_framegen_inactive; }
void wine_nx_audio_profile_choose( const char *value ) { snprintf( g_audio, sizeof(g_audio), "%s", value ); }

void wine_nx_request_quit( const char *why )
{
    (void)why;
    g_quit_calls++;
}

void carafeHidRegister( void )
{
    g_hid_registered++;
}

int wine_nx_registry_lock( void )
{
    g_reg_locks++;
    return 0;
}

void wine_nx_registry_unlock( void )
{
    g_reg_locks--;
}

unsigned int wine_nx_registry_set( int hive, const unsigned short *path, unsigned int path_len,
                                   const unsigned short *name, unsigned int name_len,
                                   unsigned int type, const void *data, unsigned int size )
{
    (void)hive; (void)path; (void)path_len; (void)name; (void)name_len;
    (void)type; (void)data; (void)size;
    g_reg_sets++;
    return 0;
}

unsigned int wine_nx_registry_delete_value( int hive, const unsigned short *path, unsigned int path_len,
                                            const unsigned short *name, unsigned int name_len )
{
    (void)hive; (void)path; (void)path_len; (void)name; (void)name_len;
    return 0;
}

unsigned int wine_nx_registry_delete_key( int hive, const unsigned short *path, unsigned int path_len )
{
    (void)hive; (void)path; (void)path_len;
    return 0;
}

int wine_nx_registry_key_info( int hive, const unsigned short *path, unsigned int path_len,
                               unsigned int *subkeys, unsigned int *values )
{
    (void)hive; (void)path; (void)path_len;
    *subkeys = 0;
    *values = 0;
    return g_mock_reg_ok ? 0 : -1;
}

int wine_nx_registry_subkey( int hive, const unsigned short *path, unsigned int path_len, unsigned int index,
                             const unsigned short **name, unsigned int *name_len )
{
    (void)hive; (void)path; (void)path_len; (void)index; (void)name; (void)name_len;
    return -1;
}

int wine_nx_registry_value( int hive, const unsigned short *path, unsigned int path_len, unsigned int index,
                            const unsigned short **name, unsigned int *name_len,
                            unsigned int *type, const unsigned char **data, unsigned int *size )
{
    (void)hive; (void)path; (void)path_len; (void)index;
    (void)name; (void)name_len; (void)type; (void)data; (void)size;
    return -1;
}

int wine_nx_registry_get( int hive, const unsigned short *path, unsigned int path_len,
                          const unsigned short *name, unsigned int name_len,
                          unsigned int *type, const unsigned char **data, unsigned int *size )
{
    (void)hive; (void)path; (void)path_len; (void)name; (void)name_len;
    (void)type; (void)data; (void)size;
    return -1;
}

static const char TEST_MENU[] =
    "carafe-menu\t2\n"
    "languages\tru\ten\tzh-Hans\tja\tko\tzh-Hant\tfr\tfr-CA\tde\tit\tes\tes-419\tnl\tpt\tpt-BR\n"
    "section\tgraphics\tGraphics\tGraphics\tGraphics\tGraphics\tGraphics\tGraphics\tGraphics\tGraphics\tGraphics\tGraphics\tGraphics\tGraphics\tGraphics\tGraphics\tGraphics\n"
    "setting\tframe-limit\tprogram\tframe-limit\tnow\t0\t-\t-\tFrame limit\tFrame limit\tFrame limit\tFrame limit\tFrame limit\tFrame limit\tFrame limit\tFrame limit\tFrame limit\tFrame limit\tFrame limit\tFrame limit\tFrame limit\tFrame limit\tFrame limit\tLimit FPS\tLimit FPS\tLimit FPS\tLimit FPS\tLimit FPS\tLimit FPS\tLimit FPS\tLimit FPS\tLimit FPS\tLimit FPS\tLimit FPS\tLimit FPS\tLimit FPS\tLimit FPS\tLimit FPS\n"
    "value\t0\tOff\tOff\tOff\tOff\tOff\tOff\tOff\tOff\tOff\tOff\tOff\tOff\tOff\tOff\tOff\n"
    "value\t30\t30 FPS\t30 FPS\t30 FPS\t30 FPS\t30 FPS\t30 FPS\t30 FPS\t30 FPS\t30 FPS\t30 FPS\t30 FPS\t30 FPS\t30 FPS\t30 FPS\t30 FPS\n"
    "setting\tvsync\tprogram\tvsync\trestart\t0\t-\t-\tVSync\tVSync\tVSync\tVSync\tVSync\tVSync\tVSync\tVSync\tVSync\tVSync\tVSync\tVSync\tVSync\tVSync\tVSync\tSync frames\tSync frames\tSync frames\tSync frames\tSync frames\tSync frames\tSync frames\tSync frames\tSync frames\tSync frames\tSync frames\tSync frames\tSync frames\tSync frames\tSync frames\n"
    "value\t1\tOn\tOn\tOn\tOn\tOn\tOn\tOn\tOn\tOn\tOn\tOn\tOn\tOn\tOn\tOn\n"
    "value\t0\tOff\tOff\tOff\tOff\tOff\tOff\tOff\tOff\tOff\tOff\tOff\tOff\tOff\tOff\tOff\n"
    "preset\tp1\tP1\tP1\tP1\tP1\tP1\tP1\tP1\tP1\tP1\tP1\tP1\tP1\tP1\tP1\tP1\tH1\tH1\tH1\tH1\tH1\tH1\tH1\tH1\tH1\tH1\tH1\tH1\tH1\tH1\tH1\n"
    "set\tvsync\t1\n"
    "preset\tp2\tP2\tP2\tP2\tP2\tP2\tP2\tP2\tP2\tP2\tP2\tP2\tP2\tP2\tP2\tP2\tH2\tH2\tH2\tH2\tH2\tH2\tH2\tH2\tH2\tH2\tH2\tH2\tH2\tH2\tH2\n"
    "set\tframe-limit\t1\n";

static const char TEST_REGISTRY[] =
    "carafe-registry\t1\n"
    "set\tHKCU\tSoftware\\Test\tEnabled\t4\t01000000\n";

static const char TEST_PROGRAM_CFG[] = "frame-limit = 0\nvsync = 1\n";
static char* g_custom_menu;

/* The lines of a kind in the catalog given on the command line. */
static int menu_lines( const char *kind )
{
    size_t len = strlen( kind );
    int count = 0;
    const char *line;

    for (line = g_custom_menu; line; line = strchr( line, '\n' ) ? strchr( line, '\n' ) + 1 : NULL)
        count += !strncmp( line, kind, len ) && line[len] == '\t';
    return count;
}

void *carafeOverlayReadRomfsFile( const char *path, size_t limit, size_t *size )
{
    const char *src = NULL;
    size_t len = 0;

    if (size) *size = 0;
    if (!path) return NULL;
    if (!strcmp( path, "/carafe/menu.txt" )) src = g_custom_menu ? g_custom_menu : TEST_MENU;
    else if (!strcmp( path, "/carafe/registry.txt" )) src = TEST_REGISTRY;
    else if (strstr( path, ".wine-nx.txt" )) src = TEST_PROGRAM_CFG;
    else return NULL;

    len = strlen( src );
    if (len > limit) return NULL;
    char *copy = malloc( len + 1 );
    if (!copy) return NULL;
    memcpy( copy, src, len + 1 );
    if (size) *size = len;
    return copy;
}

bool carafeOverlayReadRomfsText( const char *path, char *out, size_t size )
{
    if (!path || !out || !size) return false;
    if (!strcmp( path, "/carafe/title" ))
    {
        snprintf( out, size, "Test Game" );
        return true;
    }
    if (!strcmp( path, "/carafe/argv" ))
    {
        snprintf( out, size, "\"sdmc:/switch/wine/drive_c/Games/test.exe\"" );
        return true;
    }
    out[0] = '\0';
    return false;
}

void carafeOverlayLog( const char *line ) { (void)line; }
void carafeOverlayCommit( const char *reason ) { (void)reason; }

static u64 press_ns = 2000000000000ULL;

/* One press of buttons, or a touch, and what the menu says to it. */
static CarafeMenuAction press( unsigned int buttons )
{
    CarafeMenuAction action = carafeMenuInput( buttons, false, 0, 0, press_ns += 50000000 );
    assert( carafeMenuInput( 0, false, 0, 0, press_ns += 50000000 ) == CarafeMenuStay );
    return action;
}

static CarafeMenuAction touch( int x, int y )
{
    CarafeMenuAction action = carafeMenuInput( 0, true, x, y, press_ns += 50000000 );
    assert( carafeMenuInput( 0, false, 0, 0, press_ns += 50000000 ) == CarafeMenuStay );
    return action;
}

/* The game's next frame, with the menu over it. */
static void frame_shown( void )
{
    static uint32_t pixels[CARAFE_SCREEN_WIDTH * CARAFE_SCREEN_HEIGHT];
    assert( wine_nx_osk_copy( CARAFE_SCREEN_WIDTH, CARAFE_SCREEN_HEIGHT, pixels, CARAFE_SCREEN_WIDTH * 4, 1 ) );
}

static void write_text( const char *path, const char *text )
{
    FILE *f = fopen( path, "wb" );
    assert( f != NULL && fputs( text, f ) >= 0 && !fclose( f ) );
}

/* Whether a file has the line. */
static int has_line( const char *path, const char *line )
{
    char text[4096], *at;
    FILE *f = fopen( path, "rb" );
    size_t got, len = strlen( line );
    if (!f) return 0;
    got = fread( text, 1, sizeof(text) - 1, f );
    text[got] = 0;
    fclose( f );
    for (at = text; at; at = strchr( at, '\n' ) ? strchr( at, '\n' ) + 1 : NULL)
        if (!strncmp( at, line, len ) && (at[len] == '\n' || !at[len])) return 1;
    return 0;
}

int main( int argc, char **argv )
{
    const u64 menu_chord = HidNpadButton_StickL | HidNpadButton_StickR;
    struct wine_nx_osk_frame frame;
    uint32_t *pixels;
    unsigned int gen0, gen1, copied;
    CarafeCatalog *catalog;
    int fl_idx, vs_idx;

    (void)argc;
    if (argc > 1 && argv[1] && argv[1][0])
    {
        FILE *f = fopen( argv[1], "rb" );
        assert( f != NULL );
        assert( fseek( f, 0, SEEK_END ) == 0 );
        long len = ftell( f );
        assert( len > 0 && fseek( f, 0, SEEK_SET ) == 0 );
        g_custom_menu = malloc( (size_t)len + 1 );
        assert( g_custom_menu != NULL );
        assert( fread( g_custom_menu, 1, (size_t)len, f ) == (size_t)len );
        g_custom_menu[len] = '\0';
        fclose( f );
    }

    input_profile_defaults( &wine_nx_input_profile, 1 );

    /* Registry boot hook registers HID gamepad and applies entries. */
    carafeRegistryLoaded();
    assert( g_hid_registered == 1 );
    assert( g_reg_sets >= 1 );
    assert( g_reg_locks == 0 );

    /* Catalog & live vs restart settings. */
    carafeSettingsSyncProgram();
    assert( strcmp( getenv( "NVK_SWITCH_CPU_WRITE_MEM_UNCACHED" ), "0" ) == 0 );
    catalog = carafeCatalogLoad();
    assert( catalog != NULL );
    if (g_custom_menu)
    {
        /* Everything the shipped catalog lists fits the reader's tables. */
        assert( catalog->section_count == menu_lines( "section" ) );
        assert( catalog->setting_count == menu_lines( "setting" ) );
        assert( catalog->group_count == menu_lines( "group" ) );
        assert( catalog->suggest_count == menu_lines( "suggest" ) );
        assert( catalog->pad_count == menu_lines( "pad" ) );
        assert( catalog->key_count == menu_lines( "key" ) );
        assert( carafeCatalogFindKey( catalog, CarafeFileProgram, "FEX_TSOENABLED" ) >= 0 );
        assert( carafeCatalogFind( catalog, "large-pages" ) >= 0 );
        assert( carafeCatalogFindKey( catalog, CarafeFileProgram, "lazy-file-views" ) >= 0 );
        assert( carafeCatalogFind( catalog, "button-layout" ) >= 0 );

        int four_cores_suggest = 0;
        for (int i = 0; i < catalog->suggest_count; i++)
        {
            const CarafeSuggest *sg = &catalog->suggests[i];
            const CarafeSetting *st = &catalog->settings[sg->setting];
            assert( sg->value >= 0 && sg->value < st->value_count );
            if (strcmp( st->id, "four-cores" ) == 0)
            {
                assert( sg->value == 1 );
                assert( strcmp( st->values[sg->value].text, "0" ) == 0 );
                four_cores_suggest = 1;
            }
        }
        assert( four_cores_suggest == 1 );
    }
    else
    {
        assert( catalog->section_count == 1 );
        assert( catalog->setting_count == 2 );
    }
    fl_idx = carafeCatalogFind( catalog, "frame-limit" );
    vs_idx = carafeCatalogFind( catalog, "vsync" );
    assert( fl_idx >= 0 && vs_idx >= 0 );

    assert( carafeSettingSet( catalog, fl_idx, 1 ) );
    assert( g_gfx_calls == 1 && g_gfx_limit == 30 && g_gfx_vsync == 1 );
    assert( carafePendingCount( catalog ) == 0 );

    assert( carafeSettingSet( catalog, vs_idx, 1 ) );
    assert( carafePendingCount( catalog ) == 1 );
    carafeUndoPending( catalog );
    assert( carafePendingCount( catalog ) == 0 );

    if (!g_custom_menu)
    {
        /* Asymmetric presets: applying p2 must reset p1-only settings to default. */
        assert( carafePresetApply( catalog, &catalog->sections[0].presets[0] ) );
        assert( carafePresetCurrent( catalog, &catalog->sections[0] ) == 0 );
        assert( carafePresetApply( catalog, &catalog->sections[0].presets[1] ) );
        assert( carafePresetCurrent( catalog, &catalog->sections[0] ) == 1 );
        assert( catalog->settings[vs_idx].current == catalog->settings[vs_idx].default_index );
        carafeUndoPending( catalog );
        assert( carafeSettingSet( catalog, fl_idx, 0 ) );
    }

    /* Oversized registry string must clamp cleanly without overflowing internal wide buffer. */
    {
        uint8_t oversized[CARAFE_REG_DATA + 64];
        char formatted[256] = "";
        for (size_t i = 0; i + 1 < sizeof(oversized); i += 2)
        {
            oversized[i] = 'A';
            oversized[i + 1] = 0;
        }
        carafeRegistryFormat( CARAFE_REG_SZ, oversized, sizeof(oversized), formatted, sizeof(formatted) );
        assert( formatted[0] == 'A' );
    }

    carafeCatalogFree( catalog );
    assert( carafeResetAll( NULL, true ) );

    /* Menu open via 0041 chord + OSK delegation. */
    assert( !carafeMenuVisible() );
    assert( !wine_nx_osk_visible() );
    assert( !wine_nx_osk_translucent() );

    /* The sticks not clicked together, and the four buttons it was once. */
    controls_test_tick = 19200000ull;
    wine_nx_menu_poll( HidNpadButton_StickL );
    controls_test_tick += 19200000ull / 2;
    wine_nx_menu_poll( menu_chord );
    wine_nx_menu_poll( HidNpadButton_StickR );
    wine_nx_menu_poll( menu_chord );
    assert( !carafeMenuVisible() );
    wine_nx_menu_poll( 0 );
    wine_nx_menu_poll( HidNpadButton_Minus | HidNpadButton_Plus | HidNpadButton_L | HidNpadButton_R );
    assert( !carafeMenuVisible() );
    wine_nx_menu_poll( 0 );
    wine_nx_menu_poll( HidNpadButton_StickL );
    controls_test_tick += 19200000ull / 10;
    wine_nx_menu_poll( menu_chord );
    assert( carafeMenuVisible() );
    assert( wine_nx_osk_visible() );
    assert( wine_nx_osk_translucent() );

    gen0 = wine_nx_osk_generation();
    memset( &frame, 0, sizeof(frame) );
    assert( wine_nx_osk_frame( CARAFE_SCREEN_WIDTH, CARAFE_SCREEN_HEIGHT, &frame ) == 1 );
    assert( frame.x == 0 && frame.y == 0 );
    assert( frame.width == CARAFE_SCREEN_WIDTH && frame.height == CARAFE_SCREEN_HEIGHT );

    pixels = calloc( (size_t)CARAFE_SCREEN_WIDTH * CARAFE_SCREEN_HEIGHT, 4 );
    assert( pixels != NULL );
    copied = wine_nx_osk_copy( CARAFE_SCREEN_WIDTH, CARAFE_SCREEN_HEIGHT,
                               pixels, CARAFE_SCREEN_WIDTH * 4, 1 );
    assert( copied != 0 );
    assert( pixels[0] != 0 );
    free( pixels );

    /* Its background as opaque as the profile says, at once. */
    for (int i = 0; i < 2; i++)
    {
        const int percent = i ? 85 : 40;
        uint32_t *shown = calloc( (size_t)CARAFE_SCREEN_WIDTH * CARAFE_SCREEN_HEIGHT, 4 );
        carafeMenuSetOpacity( percent );
        assert( shown && wine_nx_osk_copy( CARAFE_SCREEN_WIDTH, CARAFE_SCREEN_HEIGHT, shown, CARAFE_SCREEN_WIDTH * 4, 1 ) );
        assert( shown[0] >> 24 == (unsigned int)percent * 255 / 100 );
        free( shown );
    }

    /* Docked 1920x1080 and smaller swapchains (800x600) also render and scale. */
    memset( &frame, 0, sizeof(frame) );
    assert( wine_nx_osk_frame( 1920, 1080, &frame ) == 1 );
    assert( frame.width == 1920 && frame.height == 1080 );
    pixels = calloc( 1920 * 1080, 4 );
    assert( pixels != NULL );
    assert( wine_nx_osk_copy( 1920, 1080, pixels, 1920 * 4, 0 ) == frame.generation );
    assert( pixels[0] != 0 && pixels[1920 * 1080 - 1] != 0 );
    free( pixels );

    pixels = calloc( 800 * 600, 4 );
    assert( pixels != NULL );
    assert( wine_nx_osk_copy( 800, 600, pixels, 800 * 4, 1 ) != 0 );
    assert( pixels[0] != 0 && pixels[800 * 600 - 1] != 0 );
    free( pixels );

    /* Input routes through osk.c -> carafeMenuHandleInput and increments generation. */
    assert( wine_nx_osk_input( OSK_RIGHT, 0, 0, NULL, 0, 2000000000ULL ) == 1 );
    gen1 = wine_nx_osk_generation();
    assert( gen1 != gen0 );

    /* Holding the chord does not re-toggle; releasing then pressing toggles closed. */
    wine_nx_menu_poll( menu_chord );
    assert( carafeMenuVisible() );
    wine_nx_menu_poll( 0 );
    wine_nx_menu_poll( menu_chord );
    assert( !carafeMenuVisible() );
    assert( !wine_nx_osk_visible() );

    /* wine_nx_osk_reset also closes an open menu cleanly. */
    wine_nx_menu_poll( 0 );
    wine_nx_menu_poll( menu_chord );
    assert( carafeMenuVisible() );
    wine_nx_osk_reset();
    assert( !carafeMenuVisible() );
    assert( !wine_nx_osk_visible() );

    if (g_custom_menu)
    {
        char orig_cwd[512];
        char tmp_tpl[] = "/tmp/controls_menu_sd_XXXXXX";
        assert( getcwd( orig_cwd, sizeof(orig_cwd) ) != NULL );
        char *tmp_dir = mkdtemp( tmp_tpl );
        assert( tmp_dir != NULL );
        assert( chdir( tmp_dir ) == 0 );
        mkdir( "sdmc:", 0777 );
        mkdir( "sdmc:/switch", 0777 );
        mkdir( "sdmc:/switch/wine", 0777 );
        mkdir( "sdmc:/switch/wine/config", 0777 );
        mkdir( "sdmc:/switch/wine/carafe", 0777 );
        mkdir( "sdmc:/switch/wine/drive_c", 0777 );
        mkdir( "sdmc:/switch/wine/drive_c/Games", 0777 );
        char program_dir[512];
        assert( carafeOverlayProgramDir( program_dir, sizeof(program_dir) ) );

        FILE *f = fopen( "sdmc:/switch/wine/config/keys.txt", "wb" );
        assert( f != NULL );
        fputs( "button-layout=1\nUP=0x27\nLUP=0\n", f );
        fclose( f );

        f = fopen( "sdmc:/switch/wine/drive_c/Games/test.wine-nx.txt", "wb" );
        assert( f != NULL );
        fputs( "button-layout=0\nvsync=0\n", f );
        fclose( f );

        f = fopen( "sdmc:/switch/wine/drive_c/Games/test.keys.txt", "wb" );
        assert( f != NULL );
        fputs( "keyboard-auto=0\nUP=0x28\n", f );
        fclose( f );

        wine_nx_swkbd_auto_enabled = 1;
        carafeSettingsSyncProgram();
        CarafeCatalog *disk_cat = carafeCatalogLoad();
        assert( disk_cat != NULL );
        int bl_idx = carafeCatalogFind( disk_cat, "button-layout" );
        int kb_idx = carafeCatalogFind( disk_cat, "keyboard-auto" );
        assert( bl_idx >= 0 && kb_idx >= 0 );
        assert( disk_cat->settings[bl_idx].base == 1 );
        assert( disk_cat->pad_start[0].count == 1 && disk_cat->pad_start[0].code[0] == 1 );
        assert( disk_cat->pad_start[1].count == 1 && disk_cat->pad_start[1].code[0] == 2 );
        assert( disk_cat->key_start[0].count == 1 && disk_cat->key_start[0].code[0] == 0x100 );
        assert( disk_cat->key_start[1].count == 1 && disk_cat->key_start[1].code[0] == 0x101 );
        assert( disk_cat->key_start[2].count == 1 && disk_cat->key_start[2].code[0] == 0x20 );
        assert( disk_cat->key_start[3].count == 1 && disk_cat->key_start[3].code[0] == 0x46 );
        assert( disk_cat->key_start[12].count == 1 && disk_cat->key_start[12].code[0] == 0x28 );
        assert( disk_cat->key_start[16].count == 1 && disk_cat->key_start[16].code[0] == 0x28 );

        assert( carafeSettingSet( disk_cat, kb_idx, 0 ) );
        assert( wine_nx_swkbd_auto_enabled == 0 );

        assert( carafeResetAll( disk_cat, true ) );
        assert( disk_cat->settings[bl_idx].current == 1 );
        assert( disk_cat->settings[bl_idx].start == 1 );
        assert( wine_nx_swkbd_auto_enabled == 1 );
        assert( disk_cat->pad_start[0].count == 1 && disk_cat->pad_start[0].code[0] == 2 );
        assert( disk_cat->pad_start[1].count == 1 && disk_cat->pad_start[1].code[0] == 1 );
        assert( disk_cat->pad_current[0].code[0] == 2 );
        assert( disk_cat->key_start[12].count == 1 && disk_cat->key_start[12].code[0] == 0x27 );
        assert( disk_cat->key_start[16].count == 1 && disk_cat->key_start[16].code[0] == 0x27 );

        /* Reset removes key overrides from both per-game layers. */
        f = fopen( "sdmc:/switch/wine/drive_c/Games/test.wine-nx.txt", "rb" );
        assert( f != NULL );
        char buf[256] = "";
        size_t got = fread( buf, 1, sizeof(buf) - 1, f );
        buf[got] = '\0';
        fclose( f );
        assert( strstr( buf, "button-layout" ) == NULL );
        assert( fopen( "sdmc:/switch/wine/drive_c/Games/test.keys.txt", "rb" ) == NULL );

        /* Live layout changes remap default face buttons immediately. */
        assert( carafeSettingSet( disk_cat, bl_idx, 0 ) );
        assert( disk_cat->pad_current[0].count == 1 && disk_cat->pad_current[0].code[0] == 1 );
        assert( carafeSettingSet( disk_cat, bl_idx, 1 ) );
        assert( disk_cat->pad_current[0].count == 1 && disk_cat->pad_current[0].code[0] == 2 );

        /* A custom chord can be cleared, explicitly disabled, or reset to its inherited default. */
        CarafeChord custom_pad = { .code = { 4 }, .count = 1 };
        CarafeChord no_pad = { .count = 0 };
        assert( carafeBindingSet( disk_cat, true, 0, &custom_pad ) );
        assert( disk_cat->pad_current[0].count == 1 && disk_cat->pad_current[0].code[0] == 4 );
        assert( carafeBindingSet( disk_cat, true, 0, &no_pad ) );
        assert( disk_cat->pad_current[0].count == 0 );
        assert( carafeBindingSet( disk_cat, true, 0, NULL ) );
        assert( disk_cat->pad_current[0].count == 1 && disk_cat->pad_current[0].code[0] == 2 );

        /* Test 1: deferred "Later" changes flushed at startup must NOT leak into trial.txt. */
        assert( carafeWriteChangesText( "carafe-changes\t1\nprogram\tvsync\t0\n" ) );
        assert( carafeChangesExist() );
        carafeSettingsSyncProgram();
        assert( !carafeChangesExist() );

        carafeCatalogFree( disk_cat );
        disk_cat = carafeCatalogLoad();
        assert( disk_cat != NULL );
        int hud_idx = carafeCatalogFind( disk_cat, "dxvk-hud" );
        int vs2_idx = carafeCatalogFind( disk_cat, "vsync" );
        assert( hud_idx >= 0 && vs2_idx >= 0 );
        assert( carafeSettingSet( disk_cat, hud_idx, 1 ) );
        carafeTrialWrite( true );

        char trial_buf[512] = "";
        assert( carafeTrialRead( trial_buf, sizeof(trial_buf) ) );
        assert( strstr( trial_buf, "program\tdxvk-hud\t-" ) != NULL );
        assert( strstr( trial_buf, "vsync" ) == NULL );

        /* Test 2: error-screen preparation leaves changes.txt intact and preserves prior trial entries. */
        assert( carafeWriteChangesText( "carafe-changes\t1\nprogram\tvsync\t1\n" ) );
        carafeSettingsPrepareError();
        assert( carafeChangesExist() );

        carafeCatalogFree( disk_cat );
        disk_cat = carafeCatalogLoad();
        assert( disk_cat != NULL );
        /* Modify the key that was already in trial.txt -> original value "-" must stay preserved. */
        assert( carafeSettingSet( disk_cat, hud_idx, 0 ) );
        carafeTrialWrite( true );

        memset( trial_buf, 0, sizeof(trial_buf) );
        assert( carafeTrialRead( trial_buf, sizeof(trial_buf) ) );
        assert( strstr( trial_buf, "program\tdxvk-hud\t-" ) != NULL );
        assert( strstr( trial_buf, "program\tvsync\t0" ) != NULL );

        /* Test 3: carafeResetAll(..., false) resets both current AND start to default_index. */
        assert( carafeSettingSet( disk_cat, vs2_idx, 1 ) );
        assert( carafeResetAll( disk_cat, false ) );
        assert( disk_cat->settings[vs2_idx].current == disk_cat->settings[vs2_idx].default_index );
        assert( disk_cat->settings[vs2_idx].start == disk_cat->settings[vs2_idx].default_index );
        assert( !carafeChangesExist() );

        /* Test 4: tapping header [B] Back in error mode sub-group steps up instead of exiting menu. */
        assert( carafeMenuOpenError( CarafeKindNone ) );
        /* Switch from Graphics (tab 0) to Controls (tab 3), then enter button picker via OSK_A. */
        assert( carafeMenuInput( OSK_DOWN, false, 0, 0, 100000000ULL ) == CarafeMenuStay );
        for (int t = 0; t < 3; t++)
        {
            assert( carafeMenuInput( OSK_R, false, 0, 0, 200000000ULL + (u64)t * 100000000ULL ) == CarafeMenuStay );
            assert( carafeMenuInput( 0, false, 0, 0, 250000000ULL + (u64)t * 100000000ULL ) == CarafeMenuStay );
        }
        assert( carafeMenuInput( OSK_A, false, 0, 0, 600000000ULL ) == CarafeMenuStay );
        assert( carafeMenuInput( 0, false, 0, 0, 650000000ULL ) == CarafeMenuStay );
        uint32_t *menu_px = calloc( 1280 * 720, 4 );
        assert( menu_px != NULL );
        CarafeImage menu_img = { menu_px, 1280, 720 };
        carafeMenuRender( &menu_img );
        /* Find header [B] Back pill on y=75 between x=550..1200. */
        uint32_t header_bg = menu_px[75 * 1280 + 550];
        int back_x = -1;
        for (int x = 550; x < 1200; x++)
        {
            if (menu_px[75 * 1280 + x] != header_bg)
            {
                back_x = x + 10;
                break;
            }
        }
        assert( back_x > 0 );
        /* Tapping header [B] Back must close picker and stay in menu, NOT return CarafeMenuBack. */
        assert( carafeMenuInput( 0, true, back_x, 60, 700000000ULL ) == CarafeMenuStay );
        assert( carafeMenuInput( 0, false, 0, 0, 750000000ULL ) == CarafeMenuStay );
        /* Now pressing B at root of error menu exits back to error screen. */
        assert( carafeMenuInput( OSK_B, false, 0, 0, 800000000ULL ) == CarafeMenuBack );
        free( menu_px );
        carafeMenuClose();

        /* Test 5: truncated/malformed UTF-8 in carafeWrappedHeight never reads past NUL. */
        {
            CarafeTextStyle wrap_style = { 18, CarafeRegular, 24, 0xffffffffu, false };
            assert( carafeWrappedHeight( "abc\xE4\xB8", &wrap_style, 200 ) > 0 );
            assert( carafeWrappedHeight( "\xF0\x9F", &wrap_style, 200 ) > 0 );
            assert( carafeWrappedHeight( "\xC3", &wrap_style, 200 ) > 0 );
        }

        /* Test 6: carafeRegistryBringBack reloads pending for carafeRegistryPendingLine / carafeRegistryList,
         * and CRLF in registry-removed.txt is stripped cleanly. */
        {
            char registry_file[600];
            snprintf( registry_file, sizeof(registry_file), "%s/registry-rollback.txt", program_dir );
            FILE *rb = fopen( registry_file, "wb" );
            assert( rb != NULL );
            fputs( "carafe-registry-pending\t1\nset\tHKCU\tSoftware\\Test\tRestored\t4\t2a000000\n", rb );
            fclose( rb );
            carafeRegistryBringBack();

            char pname[64] = "", pfrom[64] = "", pto[64] = "";
            assert( carafeRegistryPendingLine( 0, pname, sizeof(pname), pfrom, sizeof(pfrom), pto, sizeof(pto) ) );
            assert( strcmp( pname, "Restored" ) == 0 );
            assert( strstr( pto, "42" ) != NULL );

            /* BringBack again, then test carafeRegistryList directly without calling PendingCount first. */
            rb = fopen( registry_file, "wb" );
            assert( rb != NULL );
            fputs( "carafe-registry-pending\t1\nset\tHKCU\tSoftware\\Test\tListed\t4\t07000000\n", rb );
            fclose( rb );
            carafeRegistryBringBack();

            g_mock_reg_ok = 1;
            CarafeRegEntry entries[8];
            int ecount = carafeRegistryList( CARAFE_REG_HIVE_USER, "Software\\Test", entries, 8 );
            assert( ecount == 1 );
            assert( strcmp( entries[0].name, "Listed" ) == 0 );
            assert( entries[0].state == CarafeRegAdded );
            g_mock_reg_ok = 0;

            /* CRLF registry-removed.txt must still match REMOVED_HEADER. */
            snprintf( registry_file, sizeof(registry_file), "%s/registry-removed.txt", program_dir );
            FILE *rem = fopen( registry_file, "wb" );
            assert( rem != NULL );
            fputs( "carafe-registry-removed\t1\r\ndelete\tHKCU\tSoftware\\Test\tEnabled\r\n", rem );
            fclose( rem );
            carafeRegistryUndoPending();
            carafeRegistryLoaded();
        }

        /* Test 7: carafeSettingsTick clears trial after 300s AND resets on subsequent carafeSettingsSyncProgram. */
        {
            controls_test_tick = 19200000ull;
            carafeTrialWrite( true );
            carafeSettingsSyncProgram();
            assert( carafeTrialRead( trial_buf, sizeof(trial_buf) ) );
            carafeSettingsTick();
            assert( carafeTrialRead( trial_buf, sizeof(trial_buf) ) );

            controls_test_tick = 19200000ull + 301ull * 19200000ull;
            carafeSettingsTick();
            assert( !carafeTrialRead( trial_buf, sizeof(trial_buf) ) );

            /* Second program session starts with trial.txt again: must wait 300s from new start, then clear it. */
            carafeTrialWrite( true );
            carafeSettingsSyncProgram();
            assert( carafeTrialRead( trial_buf, sizeof(trial_buf) ) );
            carafeSettingsTick();
            assert( carafeTrialRead( trial_buf, sizeof(trial_buf) ) );

            controls_test_tick += 301ull * 19200000ull;
            carafeSettingsTick();
            assert( !carafeTrialRead( trial_buf, sizeof(trial_buf) ) );
        }

        /* Its steps are over, so files are on the card as soon as they are written. */
        carafeSettingsEnd();

        /* Test 8: what the menu does to the program's files, and at once to the running game. */
        {
            static const char PROGRAM[] = "sdmc:/switch/wine/drive_c/Games/test.wine-nx.txt";
            static const char KEYS[] = "sdmc:/switch/wine/drive_c/Games/test.keys.txt";
            static const char BINDINGS[] = "pad.ZL=0x5\nkey.ZL=0x41\npad.ZR=0x5\nkey.ZR=0x41\n";
            char text[256];
            int mode;

            /* Y on a button of the controller's picture gives back the binding
             * the picture shows: the gamepad's, with the keyboard's as input
             * mode the keyboard's; on either side of the console. */
            for (mode = 0; mode <= 2; mode += 2)
            {
                snprintf( text, sizeof(text), "%sinput-mode=%d\n", BINDINGS, mode );
                write_text( KEYS, text );
                wine_nx_menu_poll( 0 );
                wine_nx_menu_poll( menu_chord );
                wine_nx_menu_poll( 0 );
                assert( carafeMenuVisible() );
                press( 0 );
                press( OSK_Y );            /* the Controls tab is first, on ZL */
                assert( has_line( KEYS, "pad.ZL=0x5" ) == (mode == 2) );
                assert( has_line( KEYS, "key.ZL=0x41" ) == (mode == 0) );
                press( OSK_RIGHT );        /* ZR */
                press( OSK_Y );
                assert( has_line( KEYS, "pad.ZR=0x5" ) == (mode == 2) );
                assert( has_line( KEYS, "key.ZR=0x41" ) == (mode == 0) );
                assert( press( OSK_B ) == CarafeMenuBack );
                carafeMenuClose();
            }
            remove( KEYS );

            /* The recommended settings, restored while the game runs, take
             * effect at once where a change of the setting does. */
            write_text( PROGRAM, "title=Kept\nscanlines=strong\nscanline-spacing=coarse\nmotion-blur=medium\n"
                                 "gl-framegen=adaptive\nlow-latency=0\nauto-refresh=1\nframe-limit=30\n"
                                 "audio-profile=headphones\nvsync=0\n" );
            carafeSettingsSyncProgram();
            wine_nx_low_latency = 0;
            wine_nx_auto_refresh = 1;
            carafeCatalogFree( disk_cat );
            disk_cat = carafeCatalogLoad();
            assert( disk_cat != NULL );
            assert( carafeSettingSet( disk_cat, carafeCatalogFind( disk_cat, "scanlines" ), 2 ) );
            assert( g_scanlines == 2 && g_coarse == 1 && has_line( PROGRAM, "scanlines=medium" ) );
            assert( carafeSettingSet( disk_cat, carafeCatalogFind( disk_cat, "gl-no-finish" ), 1 ) );
            assert( wine_nx_gl_no_finish == 1 && has_line( PROGRAM, "gl-no-finish=1" ) );
            /* Distance fog in a game that began without what it needs waits for a
             * new start, and the menu counts it among what does, also once it is
             * opened again; off, it waits for nothing. */
            {
                int fog = carafeCatalogFind( disk_cat, "distance-fog" );

                assert( carafeSettingNeedsStart( &disk_cat->settings[fog] ) && !carafePendingCount( disk_cat ) );
                assert( carafeSettingSet( disk_cat, fog, 2 ) && carafePendingCount( disk_cat ) == 1 );
                assert( !wine_nx_distance_fog && !has_line( PROGRAM, "distance-fog=medium" ) );
                carafeCatalogFree( disk_cat );
                disk_cat = carafeCatalogLoad();
                assert( disk_cat != NULL && disk_cat->settings[fog].current == 2 && !disk_cat->settings[fog].start );
                assert( carafePendingCount( disk_cat ) == 1 );
                assert( carafeUndoPending( disk_cat ) && !disk_cat->settings[fog].current && !carafePendingCount( disk_cat ) );
                assert( carafeSettingSet( disk_cat, fog, 1 ) && carafePendingCount( disk_cat ) == 1 );
                assert( carafeSettingSet( disk_cat, fog, 0 ) && !carafePendingCount( disk_cat ) );
                assert( carafeSettingSet( disk_cat, fog, 3 ) );
                carafeSettingsSyncProgram();    /* the next start: now the file has it */
                assert( has_line( PROGRAM, "distance-fog=strong" ) );
                wine_nx_distance_fog = 3;
                wine_nx_distance_fog_began = 1;
                carafeCatalogFree( disk_cat );
                disk_cat = carafeCatalogLoad();
                assert( disk_cat != NULL && !carafePendingCount( disk_cat ) );
                assert( !carafeSettingNeedsStart( &disk_cat->settings[fog] ) );
            }
            /* So do frame generation and motion blur in a Vulkan game whose device
             * was made without what they need. */
            {
                int blur = carafeCatalogFind( disk_cat, "motion-blur" ), made = carafeCatalogFind( disk_cat, "gl-framegen" );

                wine_nx_vk_presents = 1;
                g_framegen_inactive = 1;
                g_framegen = g_blur = -1;
                assert( carafeSettingSet( disk_cat, blur, 1 ) && carafeSettingSet( disk_cat, made, 1 ) );
                assert( carafePendingCount( disk_cat ) == 2 && g_framegen == -1 && g_blur == -1 );
                assert( carafeUndoPending( disk_cat ) && !carafePendingCount( disk_cat ) );
                wine_nx_vk_presents = 0;
                g_framegen_inactive = 0;
                assert( !carafeSettingNeedsStart( &disk_cat->settings[blur] ) );
            }
            for (int i = 1; i < 4; i++)
            {
                assert( carafeSettingSet( disk_cat, carafeCatalogFind( disk_cat, "film-grain" ), i ) );
                assert( g_grain == i );
                assert( carafeSettingSet( disk_cat, carafeCatalogFind( disk_cat, "vignette" ), i ) );
                assert( carafeSettingSet( disk_cat, carafeCatalogFind( disk_cat, "rounded-corners" ), i ) );
                assert( g_vignette == i && g_corners == i );
                assert( carafeSettingSet( disk_cat, carafeCatalogFind( disk_cat, "bloom" ), i ) );
                assert( wine_nx_bloom == i );
                assert( carafeSettingSet( disk_cat, carafeCatalogFind( disk_cat, "distance-fog" ), i ) );
                assert( wine_nx_distance_fog == i );
                assert( carafeSettingSet( disk_cat, carafeCatalogFind( disk_cat, "clarity" ), i ) );
                assert( carafeSettingSet( disk_cat, carafeCatalogFind( disk_cat, "trails" ), 4 - i ) );
                assert( wine_nx_clarity == i && wine_nx_trails == 4 - i );
                assert( carafeSettingSet( disk_cat, carafeCatalogFind( disk_cat, "bump-mapping" ), i ) && wine_nx_bump_mapping == i );
            }
            assert( has_line( PROGRAM, "clarity=strong" ) && has_line( PROGRAM, "bump-mapping=strong" ) && has_line( PROGRAM, "trails=light" ) );
            /* FSR's sharpness, by its rows: 0, 20, 40, 60, 80 and 100%. */
            {
                int sharp = carafeCatalogFind( disk_cat, "upscaling-sharpness" ), by = carafeCatalogFind( disk_cat, "sharpness-by-depth" );

                for (int i = 0; i < 6; i++)
                {
                    assert( carafeSettingSet( disk_cat, sharp, i ) );
                    assert( g_sharpness == i * 20 / 100.0f && g_gl_sharpness == g_sharpness );
                }
                assert( has_line( PROGRAM, "upscaling-sharpness=100%" ) && !carafePendingCount( disk_cat ) );
                /* By depth at once, but in a Vulkan game that began without. */
                assert( carafeSettingSet( disk_cat, by, 1 ) && wine_nx_sharpness_by_depth == 1 );
                assert( carafeSettingSet( disk_cat, by, 0 ) && !wine_nx_sharpness_by_depth );
                wine_nx_vk_presents = 1;
                assert( carafeSettingSet( disk_cat, by, 1 ) && !wine_nx_sharpness_by_depth && carafePendingCount( disk_cat ) == 1 );
                assert( carafeUndoPending( disk_cat ) && !carafePendingCount( disk_cat ) );
                wine_nx_sharpness_by_depth_began = 1;
                assert( carafeSettingSet( disk_cat, by, 1 ) && wine_nx_sharpness_by_depth == 1 );
                assert( has_line( PROGRAM, "sharpness-by-depth=1" ) );
                wine_nx_vk_presents = 0;
            }
            assert( has_line( PROGRAM, "bloom=strong" ) && has_line( PROGRAM, "distance-fog=strong" ) );
            assert( has_line( PROGRAM, "film-grain=strong" ) );
            assert( has_line( PROGRAM, "vignette=strong" ) && has_line( PROGRAM, "rounded-corners=large" ) );
            assert( carafeSettingSet( disk_cat, carafeCatalogFind( disk_cat, "motion-blur" ), 3 ) );
            assert( g_blur == 3 && has_line( PROGRAM, "motion-blur=strong" ) );
            assert( carafeSettingSet( disk_cat, carafeCatalogFind( disk_cat, "motion-blur" ), 1 ) );
            assert( g_blur == 1 && has_line( PROGRAM, "motion-blur=light" ) );
            assert( carafeSettingSet( disk_cat, carafeCatalogFind( disk_cat, "framegen-depth" ), 1 ) );
            assert( g_depth == 1 && has_line( PROGRAM, "framegen-depth=1" ) );
            for (int i = 0; i < FRAMEGEN_DEPTH_KEYS; i++)
            {
                char line[64];
                int count = 0;

                /* each row is followed at once, and the last one stays */
                while (count < FRAMEGEN_DEPTH_CHOICES && framegen_depth_keys[i].choices[count].text) count++;
                for (int k = 1; k < count; k++)
                {
                    assert( carafeSettingSet( disk_cat, carafeCatalogFind( disk_cat, framegen_depth_keys[i].key ), k ) );
                    assert( g_adjusts[i] == framegen_depth_keys[i].choices[k].value );
                }
                snprintf( line, sizeof(line), "%s=%s", framegen_depth_keys[i].key, framegen_depth_keys[i].choices[count - 1].text );
                assert( has_line( PROGRAM, line ) );
            }
            /* Ambient occlusion waits for the next start in a game that began
             * without; the depth buffer's rows are for it too. */
            {
                const CarafeSetting *of = &disk_cat->settings[carafeCatalogFind( disk_cat, "framegen-depth-buffer" )];
                const CarafeSetting *view = &disk_cat->settings[carafeCatalogFind( disk_cat, "ambient-occlusion-view" )];

                assert( carafeWhenHolds( disk_cat, &of->when, CarafeWhenOn ) );
                assert( carafeSettingSet( disk_cat, carafeCatalogFind( disk_cat, "framegen-depth" ), 0 ) );
                assert( !carafeWhenHolds( disk_cat, &of->when, CarafeWhenOn ) && !carafeWhenHolds( disk_cat, &view->when, CarafeWhenOn ) );
                assert( carafeSettingSet( disk_cat, carafeCatalogFind( disk_cat, "ambient-occlusion" ), 1 ) );
                assert( !wine_nx_ambient_occlusion && !has_line( PROGRAM, "ambient-occlusion=low" ) );
                assert( carafePendingCount( disk_cat ) == 1 );
                assert( carafeWhenHolds( disk_cat, &of->when, CarafeWhenOn ) && carafeWhenHolds( disk_cat, &view->when, CarafeWhenOn ) );
                wine_nx_ambient_occlusion_began = 1;
                assert( carafeSettingSet( disk_cat, carafeCatalogFind( disk_cat, "ambient-occlusion" ), 2 ) );
                assert( wine_nx_ambient_occlusion == 2 && has_line( PROGRAM, "ambient-occlusion=medium" ) );
                assert( !carafePendingCount( disk_cat ) );
                assert( carafeWhenHolds( disk_cat, &of->when, CarafeWhenOn ) );
                assert( carafeSettingSet( disk_cat, carafeCatalogFind( disk_cat, "ambient-occlusion-view" ), 2 ) );
                assert( wine_nx_ambient_occlusion_view == 2 && has_line( PROGRAM, "ambient-occlusion-view=distance" ) );
                assert( carafeSettingSet( disk_cat, carafeCatalogFind( disk_cat, "framegen-depth" ), 1 ) );
            }
            assert( carafeSettingSet( disk_cat, carafeCatalogFind( disk_cat, "gl-framegen" ), 1 ) );
            assert( g_framegen == 1 && g_gl_framegen == 1 && has_line( PROGRAM, "gl-framegen=1" ) );
            assert( carafeResetAll( disk_cat, true ) );
            assert( g_grain == 0 && !has_line( PROGRAM, "film-grain=strong" ) );
            assert( !g_vignette && !g_corners && !has_line( PROGRAM, "vignette=strong" ) );
            assert( !wine_nx_bump_mapping && !wine_nx_clarity && !wine_nx_trails && !wine_nx_sharpness_by_depth && !has_line( PROGRAM, "clarity=strong" ) );
            assert( g_sharpness == 0.4f && g_gl_sharpness == 0.4f && !has_line( PROGRAM, "upscaling-sharpness=100%" ) );
            assert( wine_nx_bloom == 0 && !has_line( PROGRAM, "bloom=strong" ) );
            assert( wine_nx_distance_fog == 0 && !has_line( PROGRAM, "distance-fog=strong" ) );
            assert( g_scanlines == 0 && g_coarse == 0 && g_blur == 0 && g_depth == 0 && g_framegen == 0 && g_gl_framegen == 0 );
            for (int i = 0; i < FRAMEGEN_DEPTH_KEYS; i++) assert( !g_adjusts[i] );
            assert( !wine_nx_ambient_occlusion && !wine_nx_ambient_occlusion_view );
            assert( wine_nx_low_latency == 1 && wine_nx_auto_refresh == 0 && !strcmp( g_audio, "-" ) );
            assert( !wine_nx_gl_no_finish && !has_line( PROGRAM, "gl-no-finish=1" ) );
            assert( g_gfx_limit == 0 && g_gfx_vsync == 0 );  /* VSync follows at the next start */
            assert( has_line( PROGRAM, "title=Kept" ) && has_line( PROGRAM, "vsync=0" ) );
            assert( !has_line( PROGRAM, "scanlines=medium" ) && !has_line( PROGRAM, "scanline-spacing=coarse" ) );
            assert( !has_line( PROGRAM, "low-latency=0" ) && !has_line( PROGRAM, "audio-profile=headphones" ) );

            /* A settings file that is there and cannot be read keeps what it has. */
            assert( !remove( PROGRAM ) && !mkdir( PROGRAM, 0777 ) );
            carafeSettingSet( disk_cat, carafeCatalogFind( disk_cat, "scanlines" ), 1 );
            struct stat st;
            assert( !stat( PROGRAM, &st ) && S_ISDIR( st.st_mode ) );
            assert( !rmdir( PROGRAM ) );
            carafeUndoPending( disk_cat );
            assert( carafeWriteChangesText( NULL ) );
        }

        /* Test 9: a touch presses what is on the picture shown, not what an older one had there. */
        {
            static const char KEYS[] = "sdmc:/switch/wine/drive_c/Games/test.keys.txt";
            remove( KEYS );
            wine_nx_menu_poll( 0 );
            wine_nx_menu_poll( menu_chord );
            wine_nx_menu_poll( 0 );
            press( 0 );
            frame_shown();                 /* the Controls tab: a strip of settings on top */
            carafeMenuClose();
            wine_nx_menu_poll( menu_chord );
            wine_nx_menu_poll( 0 );
            press( 0 );
            assert( carafeMenuVisible() );
            /* The game shows no frame for a while: nothing to press yet. */
            touch( 100, 130 );
            touch( 100, 130 );
            assert( !has_line( KEYS, "input-mode=1" ) && !has_line( KEYS, "input-mode=2" ) );
            frame_shown();
            touch( 100, 130 );             /* the focus, and then the setting's next value */
            frame_shown();
            touch( 100, 130 );
            assert( has_line( KEYS, "input-mode=1" ) || has_line( KEYS, "input-mode=2" ) );
            remove( KEYS );
            carafeMenuClose();
        }

        /* Test 10: HitTab disarms reset-confirm, and registry DWORD base toggle rejects >32-bit overflow. */
        {
            /* Open registry browser via System tab + enter registry row. */
            const char *reg_menu =
                "carafe-menu\t2\n"
                "languages\tru\ten\tzh-Hans\tja\tko\tzh-Hant\tfr\tfr-CA\tde\tit\tes\tes-419\tnl\tpt\tpt-BR\n"
                "section\tgraphics\tGraphics\tGraphics\tGraphics\tGraphics\tGraphics\tGraphics\tGraphics\tGraphics\tGraphics\tGraphics\tGraphics\tGraphics\tGraphics\tGraphics\tGraphics\n"
                "setting\tvsync\tprogram\tvsync\trestart\t0\t-\t-\tVSync\tVSync\tVSync\tVSync\tVSync\tVSync\tVSync\tVSync\tVSync\tVSync\tVSync\tVSync\tVSync\tVSync\tVSync\tSync\tSync\tSync\tSync\tSync\tSync\tSync\tSync\tSync\tSync\tSync\tSync\tSync\tSync\tSync\n"
                "value\t1\tOn\tOn\tOn\tOn\tOn\tOn\tOn\tOn\tOn\tOn\tOn\tOn\tOn\tOn\tOn\n"
                "value\t0\tOff\tOff\tOff\tOff\tOff\tOff\tOff\tOff\tOff\tOff\tOff\tOff\tOff\tOff\tOff\n"
                "section\tsystem\tSystem\tSystem\tSystem\tSystem\tSystem\tSystem\tSystem\tSystem\tSystem\tSystem\tSystem\tSystem\tSystem\tSystem\tSystem\n"
                "reset\n";
            free( g_custom_menu );
            g_custom_menu = strdup( reg_menu );
            assert( g_custom_menu != NULL );

            /* 10a: Arm reset on System tab, tap Graphics tab, tap System tab again -> pressing A must only re-arm, not reset. */
            wine_nx_menu_poll( 0 );
            wine_nx_menu_poll( menu_chord );
            wine_nx_menu_poll( 0 );
            assert( carafeMenuVisible() );
            /* The buttons that opened it count as held until they are let go. */
            assert( carafeMenuInput( 0, false, 0, 0, 890000000ULL ) == CarafeMenuStay );
            assert( carafeMenuInput( OSK_R, false, 0, 0, 900000000ULL ) == CarafeMenuStay );
            assert( carafeMenuInput( 0, false, 0, 0, 920000000ULL ) == CarafeMenuStay );
            /* Move to Reset row (row 0 = registry row when g_mock_reg_ok=1, or row 0 = reset? system section with registry has registry at 0, reset at 1). */
            assert( carafeMenuInput( OSK_DOWN, false, 0, 0, 940000000ULL ) == CarafeMenuStay );
            assert( carafeMenuInput( 0, false, 0, 0, 960000000ULL ) == CarafeMenuStay );
            assert( carafeMenuInput( OSK_A, false, 0, 0, 980000000ULL ) == CarafeMenuStay );
            assert( carafeMenuInput( 0, false, 0, 0, 1000000000ULL ) == CarafeMenuStay );
            /* Render to populate hit targets for tabs. */
            frame_shown();
            /* Tap first tab (Graphics, left side of tab strip y=10..42, x=90) then return to System via R. */
            assert( carafeMenuInput( 0, true, 100, 104, 1020000000ULL ) == CarafeMenuStay );
            assert( carafeMenuInput( 0, false, 0, 0, 1040000000ULL ) == CarafeMenuStay );
            carafeMenuClose();

            /* 10b: In registry editor for DWORD, enter "4294967296" and press Y (toggle base):
             * must NOT convert/commit as 0x100000000. */
            g_mock_reg_ok = 1;
            wine_nx_menu_poll( menu_chord );
            wine_nx_menu_poll( 0 );
            assert( carafeMenuInput( 0, false, 0, 0, 1090000000ULL ) == CarafeMenuStay );
            assert( carafeMenuInput( OSK_R, false, 0, 0, 1100000000ULL ) == CarafeMenuStay );
            assert( carafeMenuInput( 0, false, 0, 0, 1110000000ULL ) == CarafeMenuStay );
            /* Open registry (row 0 = Browse registry), descend to HKCU (down + A). */
            assert( carafeMenuInput( OSK_A, false, 0, 0, 1120000000ULL ) == CarafeMenuStay );
            assert( carafeMenuInput( 0, false, 0, 0, 1130000000ULL ) == CarafeMenuStay );
            assert( carafeMenuInput( OSK_DOWN, false, 0, 0, 1140000000ULL ) == CarafeMenuStay );
            assert( carafeMenuInput( 0, false, 0, 0, 1150000000ULL ) == CarafeMenuStay );
            assert( carafeMenuInput( OSK_A, false, 0, 0, 1160000000ULL ) == CarafeMenuStay );
            assert( carafeMenuInput( 0, false, 0, 0, 1170000000ULL ) == CarafeMenuStay );
            /* Open New value with OSK_X. */
            assert( carafeMenuInput( OSK_X, false, 0, 0, 1180000000ULL ) == CarafeMenuStay );
            assert( carafeMenuInput( 0, false, 0, 0, 1190000000ULL ) == CarafeMenuStay );
            /* Type name "x" (key index 32 in KEYS_TEXT: row 3 col 2 -> down*3 + right*2). */
            for (int r = 0; r < 3; r++) {
                carafeMenuInput( OSK_DOWN, false, 0, 0, 1200000000ULL + (u64)r * 20000000ULL );
                carafeMenuInput( 0, false, 0, 0, 1210000000ULL + (u64)r * 20000000ULL );
            }
            for (int c = 0; c < 2; c++) {
                carafeMenuInput( OSK_RIGHT, false, 0, 0, 1270000000ULL + (u64)c * 20000000ULL );
                carafeMenuInput( 0, false, 0, 0, 1280000000ULL + (u64)c * 20000000ULL );
            }
            carafeMenuInput( OSK_A, false, 0, 0, 1320000000ULL );
            carafeMenuInput( 0, false, 0, 0, 1330000000ULL );
            /* Move R twice to Value field (DWORD by default). */
            carafeMenuInput( OSK_R, false, 0, 0, 1340000000ULL );
            carafeMenuInput( 0, false, 0, 0, 1350000000ULL );
            carafeMenuInput( OSK_R, false, 0, 0, 1360000000ULL );
            carafeMenuInput( 0, false, 0, 0, 1370000000ULL );
            /* Enter "4294967296": KEYS_DEC = {1,2,3,4,5,<-, 6,7,8,9,0,CLR}.
             * Key 4 = index 3 (right*3 from 0). Just enter "9" ten times (index 9 = down + right*3) which overflows 32-bit DWORD! */
            carafeMenuInput( OSK_DOWN, false, 0, 0, 1380000000ULL );
            carafeMenuInput( 0, false, 0, 0, 1390000000ULL );
            for (int c = 0; c < 3; c++) {
                carafeMenuInput( OSK_RIGHT, false, 0, 0, 1400000000ULL + (u64)c * 20000000ULL );
                carafeMenuInput( 0, false, 0, 0, 1410000000ULL + (u64)c * 20000000ULL );
            }
            for (int d = 0; d < 10; d++) {
                carafeMenuInput( OSK_A, false, 0, 0, 1500000000ULL + (u64)d * 20000000ULL );
                carafeMenuInput( 0, false, 0, 0, 1510000000ULL + (u64)d * 20000000ULL );
            }
            int before_pending = carafeRegistryPendingCount();
            /* Toggle base with Y -> must keep decimal & reject overflow, and '+' must not commit. */
            carafeMenuInput( OSK_Y, false, 0, 0, 1800000000ULL );
            carafeMenuInput( 0, false, 0, 0, 1810000000ULL );
            carafeMenuInput( OSK_PLUS, false, 0, 0, 1820000000ULL );
            carafeMenuInput( 0, false, 0, 0, 1830000000ULL );
            assert( carafeRegistryPendingCount() == before_pending );
            /* Now toggle only after removing two digits with X -> fits 32-bit DWORD, Y switches to hex & + commits! */
            carafeMenuInput( OSK_X, false, 0, 0, 1840000000ULL );
            carafeMenuInput( 0, false, 0, 0, 1850000000ULL );
            carafeMenuInput( OSK_X, false, 0, 0, 1860000000ULL );
            carafeMenuInput( 0, false, 0, 0, 1870000000ULL );
            carafeMenuInput( OSK_Y, false, 0, 0, 1880000000ULL );
            carafeMenuInput( 0, false, 0, 0, 1890000000ULL );
            carafeMenuInput( OSK_PLUS, false, 0, 0, 1900000000ULL );
            carafeMenuInput( 0, false, 0, 0, 1910000000ULL );
            assert( carafeRegistryPendingCount() == before_pending + 1 );
            carafeMenuClose();
            g_mock_reg_ok = 0;
        }

        carafeCatalogFree( disk_cat );
        assert( chdir( orig_cwd ) == 0 );
        char rm_cmd[600];
        snprintf( rm_cmd, sizeof(rm_cmd), "rm -rf '%s'", tmp_dir );
        assert( system( rm_cmd ) == 0 );
    }

    free( g_custom_menu );
    g_custom_menu = NULL;
    puts( "controls_menu tests passed" );
    return 0;
}
