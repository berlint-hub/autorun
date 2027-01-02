/* Host test for the launcher's settings files (source/launcher_settings.h). */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../source/launcher_settings.h"

static void load_text( struct launcher_kv *kv, const char *text )
{
    kv->size = strlen( text );
    memcpy( kv->text, text, kv->size + 1 );
}

static void test_get(void)
{
    struct launcher_kv kv;
    char value[16];

    load_text( &kv, "# comment=1\r\n  Theme = glow \r\ncolumns=6\nbad=6x\nempty=\ntitle=a=b" );
    assert( launcher_kv_get( &kv, "theme", value, sizeof(value) ) && !strcmp( value, "glow" ) );
    assert( launcher_kv_get_int( &kv, "columns", 5 ) == 6 );
    assert( launcher_kv_get_int( &kv, "bad", 5 ) == 5 && launcher_kv_get_int( &kv, "empty", 5 ) == 5 );
    assert( launcher_kv_get_int( &kv, "rows", 2 ) == 2 );
    assert( !launcher_kv_get( &kv, "comment", value, sizeof(value) ) );  /* "# comment" is not the key */
    assert( launcher_kv_get( &kv, "title", value, sizeof(value) ) && !strcmp( value, "a=b" ) );  /* no newline at the end */
    assert( launcher_kv_get( &kv, "title", value, 2 ) && !strcmp( value, "a" ) );
    assert( !launcher_kv_get( &kv, "them", value, sizeof(value) ) && !launcher_kv_get( &kv, "theme2", value, sizeof(value) ) );
}

static void test_set(void)
{
    struct launcher_kv kv;
    char big[1100];

    load_text( &kv, "# keep me\nverbose=1\r\nfuture=x" );
    assert( launcher_kv_set( &kv, "verbose", "0" ) );
    assert( !strcmp( kv.text, "# keep me\nverbose=0\nfuture=x" ) );
    assert( launcher_kv_set( &kv, "profile", "1" ) );
    assert( !strcmp( kv.text, "# keep me\nverbose=0\nfuture=x\nprofile=1\n" ) );
    assert( launcher_kv_set( &kv, "verbose", NULL ) );
    assert( !strcmp( kv.text, "# keep me\nfuture=x\nprofile=1\n" ) );
    assert( launcher_kv_set( &kv, "missing", NULL ) && kv.size == strlen( "# keep me\nfuture=x\nprofile=1\n" ) );
    assert( launcher_kv_set( &kv, "profile", NULL ) && !strcmp( kv.text, "# keep me\nfuture=x\n" ) );
    assert( !launcher_kv_set( &kv, "title", "two\nlines" ) );
    /* A key somebody wrote twice is read from its first line; back to its
     * default, it does not get the value of the second. */
    load_text( &kv, "vsync=0\n# keep me\nVSync = 0\nfuture=x\nvsync=1" );
    assert( launcher_kv_set( &kv, "vsync", NULL ) && !strcmp( kv.text, "# keep me\nfuture=x\n" ) );
    memset( big, 'a', sizeof(big) - 1 );
    big[sizeof(big) - 1] = 0;
    assert( !launcher_kv_set( &kv, "title", big ) );
    assert( !strcmp( kv.text, "# keep me\nfuture=x\n" ) );

    /* The file never grows past its buffer. */
    load_text( &kv, "" );
    {
        char key[128];
        int i = 0;

        do snprintf( key, sizeof(key), "%.90s%d", big, i++ );
        while (launcher_kv_set( &kv, key, "v" ));
        assert( i > 50 && kv.size < LAUNCHER_KV_MAX && strlen( kv.text ) == kv.size );
        assert( launcher_kv_set( &kv, key, NULL ) );  /* removing still works when full */
    }
}

static void test_settings( const char *dir )
{
    struct launcher_settings settings, back;
    struct launcher_kv kv;
    char path[768], other[768], config[512];

    load_text( &kv, "" );
    launcher_settings_read( &kv, &settings );
    assert( !settings.fast_sync && settings.fex && settings.four_cores &&
            settings.d3d == LAUNCHER_D3D_DXVK );
    load_text( &kv, "four-cores=0\n" );
    launcher_settings_read( &kv, &settings );
    assert( !settings.four_cores && launcher_settings_write( &kv, &settings ) );
    launcher_settings_read( &kv, &back );
    assert( !back.four_cores );
    settings.four_cores = 1;
    assert( launcher_settings_write( &kv, &settings ) && !strstr( kv.text, "four-cores=" ) );
    load_text( &kv, "four-cores=unknown\n" );
    launcher_settings_read( &kv, &settings );
    assert( settings.four_cores );
    /* The FEX build of 32-bit programs: Autorun's unless the file says Carafe's. */
    assert( !settings.fex_carafe && !settings.fex_version[0] );
    load_text( &kv, "fex-build=carafe\nfex-version=2609-1\n" );
    launcher_settings_read( &kv, &settings );
    assert( settings.fex && settings.fex_carafe && !strcmp( settings.fex_version, "2609-1" ) );
    assert( launcher_settings_write( &kv, &settings ) );
    assert( strstr( kv.text, "fex-build=carafe\n" ) && strstr( kv.text, "fex-version=2609-1\n" ) );
    settings.fex_version[0] = 0;
    assert( launcher_settings_write( &kv, &settings ) );
    assert( strstr( kv.text, "fex-build=carafe\n" ) && !strstr( kv.text, "fex-version" ) );
    settings.fex_carafe = 0;
    strcpy( settings.fex_version, "2609-1" );
    assert( launcher_settings_write( &kv, &settings ) );
    assert( !strstr( kv.text, "fex-build" ) && !strstr( kv.text, "fex-version" ) );
    /* A version without the build, or one that is not a version, is not kept. */
    load_text( &kv, "fex-version=2609-1\n" );
    launcher_settings_read( &kv, &settings );
    assert( !settings.fex_carafe && !settings.fex_version[0] );
    load_text( &kv, "fex-build=carafe\nfex-version=../../x\n" );
    launcher_settings_read( &kv, &settings );
    assert( settings.fex_carafe && !settings.fex_version[0] );
    /* The experimental build is a build of its own, with versions of its own. */
    load_text( &kv, "fex-build=experimental\nfex-version=2609-3\n" );
    launcher_settings_read( &kv, &settings );
    assert( settings.fex_carafe == 2 && !strcmp( settings.fex_version, "2609-3" ) );
    assert( launcher_settings_write( &kv, &settings ) );
    assert( strstr( kv.text, "fex-build=experimental\n" ) && strstr( kv.text, "fex-version=2609-3\n" ) );
    load_text( &kv, "fex-build=carafe\n" );
    launcher_settings_read( &kv, &settings );
    assert( settings.fex_carafe == 1 );
    load_text( &kv, "fex-build=something\n" );
    launcher_settings_read( &kv, &settings );
    assert( !settings.fex_carafe );
    /* Carafe's thread orchestrator and its lock wait boost: off unless a
     * program's settings say 1, each on its own, and no line when off. */
    load_text( &kv, "" );
    launcher_settings_read( &kv, &settings );
    assert( !settings.orchestrator && !settings.lock_boost );
    load_text( &kv, "orchestrator=1\n" );
    launcher_settings_read( &kv, &settings );
    assert( settings.orchestrator && !settings.lock_boost );
    assert( launcher_settings_write( &kv, &settings ) );
    assert( strstr( kv.text, "orchestrator=1\n" ) && !strstr( kv.text, "lock-boost" ) );
    settings.orchestrator = 0;
    settings.lock_boost = 1;
    assert( launcher_settings_write( &kv, &settings ) );
    assert( !strstr( kv.text, "orchestrator" ) && strstr( kv.text, "lock-boost=1\n" ) );
    launcher_settings_read( &kv, &back );
    assert( !back.orchestrator && back.lock_boost );
    load_text( &kv, "orchestrator=0\nlock-boost=yes\n" );
    launcher_settings_read( &kv, &settings );
    assert( !settings.orchestrator && !settings.lock_boost );
    assert( launcher_settings_write( &kv, &settings ) );
    assert( !strstr( kv.text, "orchestrator" ) && !strstr( kv.text, "lock-boost" ) );
    /* The server's shared threads (Carafe's patch 0023): off unless a
     * program's settings say 1, no line when off, and kept apart from the
     * synchronization setting they depend on. */
    load_text( &kv, "sync=horizon\n" );
    launcher_settings_read( &kv, &settings );
    assert( settings.fast_sync && !settings.server_pool );
    assert( launcher_settings_write( &kv, &settings ) );
    assert( !strstr( kv.text, "server-pool" ) );
    load_text( &kv, "server-pool=1\n" );
    launcher_settings_read( &kv, &settings );
    assert( settings.server_pool && !settings.fast_sync );
    assert( launcher_settings_write( &kv, &settings ) );
    assert( strstr( kv.text, "server-pool=1\n" ) );
    launcher_settings_read( &kv, &back );
    assert( back.server_pool && !back.fast_sync );
    settings.server_pool = 0;
    assert( launcher_settings_write( &kv, &settings ) );
    assert( !strstr( kv.text, "server-pool" ) );
    load_text( &kv, "server-pool=0\n" );
    launcher_settings_read( &kv, &settings );
    assert( !settings.server_pool );
    /* Display mode emulation: no key is the shared setting, and settings
     * nobody filled in write none. */
    load_text( &kv, "" );
    launcher_settings_read( &kv, &settings );
    assert( settings.mode_emulation == 0 && launcher_settings_write( &kv, &settings ) );
    assert( !strstr( kv.text, "mode-emulation" ) );
    load_text( &kv, "mode-emulation=0\n" );
    launcher_settings_read( &kv, &settings );
    assert( settings.mode_emulation == -1 && launcher_settings_write( &kv, &settings ) );
    assert( strstr( kv.text, "mode-emulation=0\n" ) );
    settings.mode_emulation = 1;
    assert( launcher_settings_write( &kv, &settings ) && strstr( kv.text, "mode-emulation=1\n" ) );
    launcher_settings_read( &kv, &back );
    assert( back.mode_emulation == 1 );
    settings.mode_emulation = 2;
    assert( !launcher_settings_write( &kv, &settings ) );
    settings.mode_emulation = 0;
    assert( launcher_settings_write( &kv, &settings ) && !strstr( kv.text, "mode-emulation" ) );
    load_text( &kv, "language=ja-jp\n" );
    launcher_settings_read( &kv, &settings );
    assert( settings.language && !strcmp( console_languages[settings.language].locale, "ja-JP" ) );
    assert( launcher_settings_write( &kv, &settings ) && strstr( kv.text, "language=ja-JP\n" ) );
    settings.language = 0;  /* the console's language leaves no line */
    assert( launcher_settings_write( &kv, &settings ) && !strstr( kv.text, "language=" ) );
    load_text( &kv, "language=xx-XX\n" );
    launcher_settings_read( &kv, &settings );
    assert( !settings.language );
    settings.language = CONSOLE_LANGUAGE_COUNT;
    assert( !launcher_settings_write( &kv, &settings ) );
    settings.language = 0;
    /* The touch magnifier (upstream 3917368, 38e4fb3): off unless a program's
     * settings turn it on, and its delay and zoom only from their lists. */
    load_text( &kv, "" );
    launcher_settings_read( &kv, &settings );
    assert( !settings.touch_magnifier && settings.touch_magnifier_delay == TOUCH_LOUPE_DELAY_DEFAULT_MS );  /* off by default */
    assert( settings.touch_magnifier_zoom == TOUCH_LOUPE_ZOOM_DEFAULT );
    assert( launcher_settings_write( &kv, &settings ) && !strstr( kv.text, "touch-magnifier" ) );  /* defaults leave no line */
    load_text( &kv, "touch-magnifier=1\ntouch-magnifier-delay=750\ntouch-magnifier-zoom=2\n" );
    launcher_settings_read( &kv, &settings );
    assert( settings.touch_magnifier && settings.touch_magnifier_delay == 750 && settings.touch_magnifier_zoom == 2 );
    assert( launcher_settings_write( &kv, &settings ) && strstr( kv.text, "touch-magnifier=1" ) );
    launcher_settings_read( &kv, &back );
    assert( back.touch_magnifier && back.touch_magnifier_delay == 750 && back.touch_magnifier_zoom == 2 );
    settings.touch_magnifier = 0;
    settings.touch_magnifier_delay = TOUCH_LOUPE_DELAY_DEFAULT_MS;
    settings.touch_magnifier_zoom = TOUCH_LOUPE_ZOOM_DEFAULT;
    assert( launcher_settings_write( &kv, &settings ) && !strstr( kv.text, "touch-magnifier" ) );
    load_text( &kv, "touch-magnifier=unknown\ntouch-magnifier-delay=5\n" );  /* unknown and out of range: the defaults */
    launcher_settings_read( &kv, &settings );
    assert( !settings.touch_magnifier && settings.touch_magnifier_delay == TOUCH_LOUPE_DELAY_DEFAULT_MS );
    load_text( &kv, "touch-magnifier-delay=99999\ntouch-magnifier-zoom=9\n" );
    launcher_settings_read( &kv, &settings );
    assert( settings.touch_magnifier_delay == TOUCH_LOUPE_DELAY_DEFAULT_MS );
    assert( settings.touch_magnifier_zoom == TOUCH_LOUPE_ZOOM_DEFAULT );
    settings.touch_magnifier_zoom = TOUCH_LOUPE_ZOOM_MIN - 1;  /* nor can a zoom that the magnifier does not have */
    assert( !launcher_settings_write( &kv, &settings ) );
    settings.touch_magnifier_zoom = TOUCH_LOUPE_ZOOM_DEFAULT;
    settings.touch_magnifier_delay = TOUCH_LOUPE_DELAY_MAX_MS + 1;  /* a value that cannot be stored is refused */
    assert( !launcher_settings_write( &kv, &settings ) );
    settings.touch_magnifier_delay = TOUCH_LOUPE_DELAY_DEFAULT_MS;
    load_text( &kv, "server-pool=yes\n" );
    launcher_settings_read( &kv, &settings );
    assert( !settings.server_pool );
    load_text( &kv, "cpu=box64\n" );
    launcher_settings_read( &kv, &settings );
    assert( !settings.fex );
    assert( launcher_settings_write( &kv, &settings ) );
    launcher_settings_read( &kv, &back );
    assert( !back.fex );
    settings.fex = 1;
    assert( launcher_settings_write( &kv, &settings ) && !strstr( kv.text, "cpu=" ) );
    load_text( &kv, "cpu=unknown\n" );
    launcher_settings_read( &kv, &settings );
    assert( settings.fex );
    load_text( &kv, "sync=horizon\n" );
    launcher_settings_read( &kv, &settings );
    assert( settings.fast_sync );
    assert( launcher_settings_write( &kv, &settings ) );
    launcher_settings_read( &kv, &back );
    assert( back.fast_sync );
    settings.fast_sync = 0;
    assert( launcher_settings_write( &kv, &settings ) && !strstr( kv.text, "sync=" ) );
    load_text( &kv, "sync=fsync\n" );
    launcher_settings_read( &kv, &settings );
    assert( !settings.fast_sync );

    assert( launcher_settings_path( "sdmc:/switch/wine/drive_c/nfsu2/SPEED2.EXE", path, sizeof(path) ) );
    assert( !strcmp( path, "sdmc:/switch/wine/drive_c/nfsu2/SPEED2.wine-nx.txt" ) );
    assert( !launcher_settings_path( "sdmc:/readme.txt", path, sizeof(path) ) );
    assert( !launcher_settings_path( "sdmc:/a.exe", path, 19 ) && launcher_settings_path( "sdmc:/a.exe", path, 20 ) );

    load_text( &kv, "verbose=on\nprofile=off\nwindows=framebuffer\nd3d9=DXVK\nhidden=yes\n" );
    launcher_settings_read( &kv, &settings );
    assert( settings.verbose == 1 && settings.profile == 0 && settings.framebuffer == 1 &&
            settings.d3d == LAUNCHER_D3D_DXVK_VKD3D );
    assert( settings.hidden == 0 && !settings.title[0] );  /* only 1 or on hides */
    assert( settings.picture_mode == -1 );

    load_text( &kv, "picture=edges\n" );
    launcher_settings_read( &kv, &settings );
    assert( settings.picture_mode == 1 && launcher_settings_write( &kv, &settings ) );
    assert( strstr( kv.text, "picture=edges" ) );
    load_text( &kv, "picture=stretched\n" );
    launcher_settings_read( &kv, &settings );
    assert( settings.picture_mode == 2 && launcher_settings_write( &kv, &settings ) );
    assert( strstr( kv.text, "picture=stretched" ) );
    load_text( &kv, "picture=own-size\n" );
    launcher_settings_read( &kv, &settings );
    assert( settings.picture_mode == 3 && launcher_settings_write( &kv, &settings ) );
    assert( strstr( kv.text, "picture=own-size" ) );
    load_text( &kv, "picture=whole\n" );
    launcher_settings_read( &kv, &settings );
    assert( settings.picture_mode == 0 && launcher_settings_write( &kv, &settings ) );
    assert( strstr( kv.text, "picture=whole" ) );
    load_text( &kv, "picture=unknown\n" );
    launcher_settings_read( &kv, &settings );
    assert( settings.picture_mode == -1 && launcher_settings_write( &kv, &settings ) );
    assert( !strstr( kv.text, "picture=" ) );

    load_text( &kv, "d3d=wine\nd3d9=dxvk\n" );
    launcher_settings_read( &kv, &settings );
    assert( settings.d3d == LAUNCHER_D3D_WINE );
    load_text( &kv, "d3d=DXVK\ndxvk-version=2.7.1\n" );
    launcher_settings_read( &kv, &settings );
    assert( settings.d3d == LAUNCHER_D3D_DXVK_VKD3D && settings.dxvk_source == DXVK_SOURCE_OFFICIAL &&
            !strcmp( settings.dxvk_version, "2.7.1" ) );
    load_text( &kv, "d3d=dxvk\ndxvk-source=gplasync\ndxvk-version=3.1.1-1\n" );
    launcher_settings_read( &kv, &settings );
    assert( settings.dxvk_source == DXVK_SOURCE_GPLASYNC && !strcmp( settings.dxvk_version, "3.1.1-1" ) );
    assert( launcher_settings_write( &kv, &settings ) && strstr( kv.text, "dxvk-source=gplasync\n" ) );
    load_text( &kv, "d3d=dxvk+vkd3d\ndxvk-source=carafe\ndxvk-version=3.1.1-1\n" );
    launcher_settings_read( &kv, &settings );
    assert( settings.d3d == LAUNCHER_D3D_DXVK_VKD3D && settings.dxvk_source == DXVK_SOURCE_CARAFE &&
            !strcmp( settings.dxvk_version, "3.1.1-1" ) );
    assert( launcher_settings_write( &kv, &settings ) && strstr( kv.text, "dxvk-source=carafe\n" ) );
    load_text( &kv, "dxvk-source=sarek\ndxvk-version=1.13.0\n" );
    launcher_settings_read( &kv, &settings );
    assert( settings.d3d == LAUNCHER_D3D_DXVK && settings.dxvk_source == DXVK_SOURCE_SAREK &&
            !strcmp( settings.dxvk_version, "1.13.0" ) );
    load_text( &kv, "d3d=dxvk+vkd3d\ndxvk-source=sarek\ndxvk-version=1.13.0\n" );
    launcher_settings_read( &kv, &settings );
    assert( settings.d3d == LAUNCHER_D3D_DXVK_VKD3D && settings.dxvk_source == DXVK_SOURCE_OFFICIAL &&
            !settings.dxvk_version[0] );
    load_text( &kv, "d3d=DXVK\ndxvk-version=../../bad\n" );
    launcher_settings_read( &kv, &settings );
    assert( settings.d3d == LAUNCHER_D3D_DXVK_VKD3D && !settings.dxvk_version[0] );
    assert( launcher_dxvk_version_valid( "3.1.1" ) && launcher_dxvk_version_valid( "2.0-rc1" ) );
    assert( !launcher_dxvk_version_valid( "" ) && !launcher_dxvk_version_valid( "../3.1" ) &&
            !launcher_dxvk_version_valid( "3.1/other" ) );
    assert( launcher_dxvk_version_selectable( "1.0" ) && launcher_dxvk_version_selectable( "3.1.1" ) );
    assert( !launcher_dxvk_version_selectable( "0.96" ) && !launcher_dxvk_version_selectable( "bad" ) );
    assert( !launcher_dxvk_vkd3d_compatible( DXVK_SOURCE_OFFICIAL, "2.0" ) &&
            launcher_dxvk_vkd3d_compatible( DXVK_SOURCE_OFFICIAL, "2.1" ) &&
            launcher_dxvk_vkd3d_compatible( DXVK_SOURCE_GPLASYNC, "3.0-1" ) &&
            !launcher_dxvk_vkd3d_compatible( DXVK_SOURCE_SAREK, "3.0" ) );
    assert( !strcmp( launcher_dxvk_directory( 0x014c, DXVK_SOURCE_OFFICIAL ), "dxvk" ) );
    assert( !strcmp( launcher_dxvk_directory( 0x8664, DXVK_SOURCE_OFFICIAL ), "dxvk64" ) );
    assert( !strcmp( launcher_dxvk_directory( 0x014c, DXVK_SOURCE_SAREK ), "dxvk-sarek" ) );
    assert( !strcmp( launcher_dxvk_directory( 0x8664, DXVK_SOURCE_GPLASYNC ), "dxvk-gplasync64" ) );
    assert( !strcmp( launcher_dxvk_directory( 0x014c, DXVK_SOURCE_CARAFE ), "dxvk-carafe" ) );
    assert( !strcmp( launcher_dxvk_directory( 0x8664, DXVK_SOURCE_CARAFE ), "dxvk-carafe64" ) );
    assert( launcher_dxvk_vkd3d_compatible( DXVK_SOURCE_CARAFE, "3.1.1-1" ) );
    assert( !launcher_dxvk_directory( 0xaa64, DXVK_SOURCE_OFFICIAL ) &&
            !launcher_dxvk_directory( 0, DXVK_SOURCE_OFFICIAL ) );
    assert( LAUNCHER_HUD_COUNT == 4 );
    assert( !strcmp( launcher_hud_values[2], "api,fps,frametimes" ) );
    assert( !strcmp( launcher_hud_values[3],
                     "version,api,devinfo,fps,memory,frametimes,compiler" ) );
    load_text( &kv, "dxvk-hud=api,fps,frametimes\n" );
    launcher_settings_read( &kv, &settings );
    assert( settings.dxvk_hud == 2 );
    load_text( &kv, "dxvk-hud=version,api,devinfo,fps,memory,frametimes,compiler\n" );
    launcher_settings_read( &kv, &settings );
    assert( settings.dxvk_hud == 3 );
    settings.dxvk_hud = LAUNCHER_HUD_COUNT;
    assert( !launcher_settings_write( &kv, &settings ) );
    settings.dxvk_hud = 0;
    assert( LAUNCHER_FRAME_LIMIT_COUNT == 8 );
    assert( launcher_dxvk_config( &settings, config, sizeof(config) ) );
    /* A game's own dxvk.conf follows, so its lines win; one without a final
     * newline gets one, and one that does not fit is refused whole. */
    {
        char with_game[256];
        static const char game[] = "d3d9.maxAvailableMemory = 512";

        assert( launcher_dxvk_config( &settings, with_game, sizeof(with_game) ) );
        assert( launcher_dxvk_config_add( with_game, sizeof(with_game), game, sizeof(game) - 1 ) );
        assert( strstr( with_game, "d3d9.presentInterval" ) < strstr( with_game, "d3d9.maxAvailableMemory = 512\n" ) );
        assert( with_game[strlen( with_game ) - 1] == '\n' );
        assert( launcher_dxvk_config_add( with_game, sizeof(with_game), "", 0 ) );
        assert( !launcher_dxvk_config_add( with_game, strlen( with_game ) + 8, game, sizeof(game) - 1 ) );
    }
    assert( strstr( config, "dxgi.syncInterval = 1" ) );
    assert( !strstr( config, "dxvk.enableDescriptorBuffer" ) );
    settings.dxvk_hud = 1;
    assert( launcher_dxvk_config( &settings, config, sizeof(config) ) );
    assert( strstr( config, "dxvk.enableDescriptorBuffer = False" ) );
    settings.dxvk_hud = 0;
    assert( launcher_settings_write( &kv, &settings ) && !strstr( kv.text, "frame-limit=" ) );
    assert( launcher_dxvk_version_directory( 0x8664, DXVK_SOURCE_OFFICIAL, "2.7.1", path, sizeof(path) ) &&
            !strcmp( path, "dxvk64\\versions\\2.7.1" ) );
    assert( launcher_dxvk_version_directory( 0x014c, DXVK_SOURCE_OFFICIAL, "", path, sizeof(path) ) &&
            !strcmp( path, "dxvk" ) );
    assert( launcher_dxvk_version_directory( 0x8664, DXVK_SOURCE_GPLASYNC, "3.1.1-1", path, sizeof(path) ) &&
            !strcmp( path, "dxvk-gplasync64\\versions\\3.1.1-1" ) );
    assert( !launcher_dxvk_version_directory( 0x8664, DXVK_SOURCE_OFFICIAL, "../bad", path, sizeof(path) ) );

    load_text( &kv, "upscaling=fsr\nupscaling-sharpness=80%\n" );
    launcher_settings_read( &kv, &settings );
    assert( settings.upscaling == 1 && settings.upscaling_sharpness == 4 );

    load_text( &kv, "upscaling=integer\n" );
    launcher_settings_read( &kv, &settings );
    assert( settings.upscaling == 2 && settings.upscaling_sharpness == 2 );

    settings.upscaling = 1;
    settings.upscaling_sharpness = 3;
    assert( launcher_settings_write( &kv, &settings ) );
    assert( strstr( kv.text, "upscaling=fsr" ) && strstr( kv.text, "upscaling-sharpness=60%" ) );

    settings.upscaling = 0;
    assert( launcher_settings_write( &kv, &settings ) );
    assert( !strstr( kv.text, "upscaling=" ) && !strstr( kv.text, "upscaling-sharpness=" ) );

    /* Anti-aliasing over an OpenGL game's frame: off unless the file says so. */
    load_text( &kv, "anti-aliasing=FXAA\n" );
    launcher_settings_read( &kv, &settings );
    assert( settings.anti_aliasing == 1 );
    load_text( &kv, "anti-aliasing=msaa\n" );
    launcher_settings_read( &kv, &settings );
    assert( settings.anti_aliasing == 0 );
    settings.anti_aliasing = 1;
    assert( launcher_settings_write( &kv, &settings ) && strstr( kv.text, "anti-aliasing=fxaa" ) );
    load_text( &kv, "anti-aliasing=cmaa2\n" );
    launcher_settings_read( &kv, &settings );
    assert( settings.anti_aliasing == 2 );
    assert( launcher_settings_write( &kv, &settings ) && strstr( kv.text, "anti-aliasing=cmaa2" ) );
    settings.anti_aliasing = 0;
    assert( launcher_settings_write( &kv, &settings ) && !strstr( kv.text, "anti-aliasing=" ) );
    settings.anti_aliasing = 3;
    assert( !launcher_settings_write( &kv, &settings ) );
    settings.anti_aliasing = 0;

    /* CMAA2's edge threshold, colour edges and extra sharpening; FXAA's
     * preset: the defaults unless the file says otherwise. */
    load_text( &kv, "anti-aliasing-threshold=ultra\n" );
    launcher_settings_read( &kv, &settings );
    assert( settings.anti_aliasing_threshold == 1 );
    load_text( &kv, "anti-aliasing-threshold=low\n" );
    launcher_settings_read( &kv, &settings );
    assert( settings.anti_aliasing_threshold == 3 );
    load_text( &kv, "anti-aliasing-threshold=nonsense\n" );
    launcher_settings_read( &kv, &settings );
    assert( settings.anti_aliasing_threshold == 0 );
    settings.anti_aliasing_threshold = 2;
    assert( launcher_settings_write( &kv, &settings ) && strstr( kv.text, "anti-aliasing-threshold=medium" ) );
    settings.anti_aliasing_threshold = 0;
    assert( launcher_settings_write( &kv, &settings ) && !strstr( kv.text, "anti-aliasing-threshold=" ) );
    load_text( &kv, "anti-aliasing-edges=color\n" );
    launcher_settings_read( &kv, &settings );
    assert( settings.anti_aliasing_color_edges == 1 );
    load_text( &kv, "anti-aliasing-edges=luma\n" );
    launcher_settings_read( &kv, &settings );
    assert( settings.anti_aliasing_color_edges == 0 );
    settings.anti_aliasing_color_edges = 1;
    assert( launcher_settings_write( &kv, &settings ) && strstr( kv.text, "anti-aliasing-edges=color" ) );
    settings.anti_aliasing_color_edges = 0;
    assert( launcher_settings_write( &kv, &settings ) && !strstr( kv.text, "anti-aliasing-edges=" ) );
    load_text( &kv, "anti-aliasing-sharpening=1\n" );
    launcher_settings_read( &kv, &settings );
    assert( settings.anti_aliasing_sharpening == 1 );
    settings.anti_aliasing_sharpening = 1;
    assert( launcher_settings_write( &kv, &settings ) && strstr( kv.text, "anti-aliasing-sharpening=1" ) );
    settings.anti_aliasing_sharpening = 2;
    assert( !launcher_settings_write( &kv, &settings ) );
    settings.anti_aliasing_sharpening = 0;
    assert( launcher_settings_write( &kv, &settings ) && !strstr( kv.text, "anti-aliasing-sharpening=" ) );
    load_text( &kv, "fxaa=13\n" );
    launcher_settings_read( &kv, &settings );
    assert( settings.fxaa_quality == 2 );
    load_text( &kv, "fxaa=nonsense\n" );
    launcher_settings_read( &kv, &settings );
    assert( settings.fxaa_quality == 0 );
    settings.fxaa_quality = 3;
    assert( launcher_settings_write( &kv, &settings ) && strstr( kv.text, "fxaa=15" ) );
    settings.fxaa_quality = 4;
    assert( !launcher_settings_write( &kv, &settings ) );
    settings.fxaa_quality = 0;
    assert( launcher_settings_write( &kv, &settings ) && !strstr( kv.text, "fxaa=" ) );

    /* A render resolution forced on an OpenGL program: the program's own
     * unless the file names one of the sizes; written as the runtime reads it
     * (gl_render_resolution_parse), and left out for the program's own. */
    load_text( &kv, "render-resolution=960x540\n" );
    launcher_settings_read( &kv, &settings );
    assert( settings.render_resolution == 3 );
    load_text( &kv, "render-resolution=1000x500\n" );
    launcher_settings_read( &kv, &settings );
    assert( settings.render_resolution == 0 );
    settings.render_resolution = 2;
    assert( launcher_settings_write( &kv, &settings ) && strstr( kv.text, "render-resolution=854x480" ) );
    load_text( &kv, "render-resolution=640X360\n" );
    launcher_settings_read( &kv, &settings );
    assert( settings.render_resolution == 1 );
    settings.render_resolution = 0;
    assert( launcher_settings_write( &kv, &settings ) && !strstr( kv.text, "render-resolution=" ) );
    settings.render_resolution = LAUNCHER_RENDER_RESOLUTION_COUNT;
    assert( !launcher_settings_write( &kv, &settings ) );
    settings.render_resolution = 0;

    /* Texture filtering: the program's own anisotropy and the drivers'
     * trilinear optimization unless the file says otherwise. */
    load_text( &kv, "" );
    launcher_settings_read( &kv, &settings );
    assert( settings.anisotropy == 0 && !settings.texture_hq && !settings.texture_clamp_lod_bias );
    load_text( &kv, "clamp-negative-lod-bias=1\n" );
    launcher_settings_read( &kv, &settings );
    assert( settings.texture_clamp_lod_bias && !settings.texture_hq );
    load_text( &kv, "clamp-negative-lod-bias=maybe\n" );
    launcher_settings_read( &kv, &settings );
    assert( !settings.texture_clamp_lod_bias );
    load_text( &kv, "anisotropic-filtering=16X\ntexture-optimizations=0\n" );
    launcher_settings_read( &kv, &settings );
    assert( settings.anisotropy == 5 && launcher_anisotropy_levels[settings.anisotropy] == 16 );
    assert( settings.texture_hq );
    load_text( &kv, "anisotropic-filtering=off\n" );
    launcher_settings_read( &kv, &settings );
    assert( settings.anisotropy == 1 && launcher_anisotropy_levels[settings.anisotropy] == 1 );
    load_text( &kv, "anisotropic-filtering=32x\ntexture-optimizations=maybe\n" );
    launcher_settings_read( &kv, &settings );
    assert( settings.anisotropy == 0 && !settings.texture_hq );
    settings.anisotropy = 3;
    settings.texture_hq = 1;
    settings.texture_clamp_lod_bias = 1;
    assert( launcher_settings_write( &kv, &settings ) );
    assert( strstr( kv.text, "anisotropic-filtering=4x" ) && strstr( kv.text, "texture-optimizations=0" ) );
    assert( strstr( kv.text, "clamp-negative-lod-bias=1" ) );
    settings.anisotropy = 0;
    settings.texture_hq = 0;
    settings.texture_clamp_lod_bias = 0;
    assert( launcher_settings_write( &kv, &settings ) );
    assert( !strstr( kv.text, "anisotropic-filtering=" ) && !strstr( kv.text, "texture-optimizations=" ) );
    assert( !strstr( kv.text, "clamp-negative-lod-bias=" ) );
    settings.anisotropy = LAUNCHER_ANISOTROPY_COUNT;
    assert( !launcher_settings_write( &kv, &settings ) );
    settings.anisotropy = 0;

    /* The program's audio profile: the launcher's setting unless the file
     * names one (the in-game menu writes these words too). */
    load_text( &kv, "audio-profile=Headphones\n" );
    launcher_settings_read( &kv, &settings );
    assert( settings.audio_profile == 3 );
    load_text( &kv, "audio-profile=-\n" );
    launcher_settings_read( &kv, &settings );
    assert( settings.audio_profile == 0 );
    load_text( &kv, "audio-profile=loud\n" );
    launcher_settings_read( &kv, &settings );
    assert( settings.audio_profile == 0 );
    settings.audio_profile = 4;
    assert( launcher_settings_write( &kv, &settings ) && strstr( kv.text, "audio-profile=speakers" ) );
    settings.audio_profile = 0;
    assert( launcher_settings_write( &kv, &settings ) && !strstr( kv.text, "audio-profile=" ) );
    settings.audio_profile = LAUNCHER_AUDIO_PROFILE_COUNT;
    assert( !launcher_settings_write( &kv, &settings ) );
    settings.audio_profile = 0;

    /* Low latency: on unless the file says 0; the launcher's DXVK lines then
     * queue one frame, before the game's options and its dxvk.conf. */
    load_text( &kv, "" );
    launcher_settings_read( &kv, &settings );
    assert( settings.low_latency == 1 );
    settings.dxvk_hud = settings.frame_limit = 0;
    assert( launcher_dxvk_config( &settings, config, sizeof(config) ) );
    assert( !strcmp( config, "dxgi.syncInterval = 1\nd3d9.presentInterval = 1\n"
                             "dxgi.maxFrameLatency = 1\nd3d9.maxFrameLatency = 1\n" ) );
    assert( launcher_settings_write( &kv, &settings ) && !strstr( kv.text, "low-latency" ) );
    settings.low_latency = 0;
    assert( launcher_settings_write( &kv, &settings ) && strstr( kv.text, "low-latency=0\n" ) );
    launcher_settings_read( &kv, &back );
    assert( back.low_latency == 0 );
    assert( launcher_dxvk_config( &settings, config, sizeof(config) ) && !strstr( config, "maxFrameLatency" ) );
    load_text( &kv, "low-latency=1\n" );
    launcher_settings_read( &kv, &settings );
    assert( settings.low_latency == 1 );
    /* Video memory: DXVK is told the same figure, after the launcher's other lines. */
    assert( launcher_dxvk_config( &settings, config, sizeof(config) ) && !strstr( config, "maxDeviceMemory" ) );
    settings.video_memory_mb = 512;
    assert( launcher_dxvk_config( &settings, config, sizeof(config) ) );
    assert( strstr( config, "dxgi.maxDeviceMemory = 512\nd3d9.maxAvailableMemory = 512\n" ) );
    settings.video_memory_mb = 0;
    /* Cut short: refused, not half written. */
    assert( !launcher_dxvk_config( &settings, config, 60 ) );

    /* Automatic refresh rate: off unless the file says 1, written only on. */
    load_text( &kv, "" );
    launcher_settings_read( &kv, &settings );
    assert( settings.auto_refresh == 0 );
    assert( launcher_settings_write( &kv, &settings ) && !strstr( kv.text, "auto-refresh" ) );
    settings.auto_refresh = 1;
    assert( launcher_settings_write( &kv, &settings ) && strstr( kv.text, "auto-refresh=1\n" ) );
    launcher_settings_read( &kv, &back );
    assert( back.auto_refresh == 1 );
    load_text( &kv, "auto-refresh=0\n" );
    launcher_settings_read( &kv, &settings );
    assert( settings.auto_refresh == 0 );
    load_text( &kv, "auto-refresh=on\n" );
    launcher_settings_read( &kv, &settings );
    assert( settings.auto_refresh == 1 );
    settings.auto_refresh = 0;

    /* Frame generation: off unless the file says 1 or adaptive, written only on. */
    load_text( &kv, "" );
    launcher_settings_read( &kv, &settings );
    assert( settings.gl_framegen == 0 );
    assert( launcher_settings_write( &kv, &settings ) && !strstr( kv.text, "gl-framegen" ) );
    settings.gl_framegen = 1;
    assert( launcher_settings_write( &kv, &settings ) && strstr( kv.text, "gl-framegen=1\n" ) );
    launcher_settings_read( &kv, &back );
    assert( back.gl_framegen == 1 );
    /* Motion blur: by name, off without a line. */
    assert( settings.motion_blur == 0 && !strstr( kv.text, "motion-blur" ) );
    settings.motion_blur = 2;
    assert( launcher_settings_write( &kv, &settings ) && strstr( kv.text, "motion-blur=medium\n" ) );
    launcher_settings_read( &kv, &back );
    assert( back.motion_blur == 2 );
    load_text( &kv, "motion-blur=light\n" );
    launcher_settings_read( &kv, &back );
    assert( back.motion_blur == 1 );
    load_text( &kv, "motion-blur=strong\n" );
    launcher_settings_read( &kv, &back );
    assert( back.motion_blur == 3 );
    settings.motion_blur = 4;
    assert( !launcher_settings_write( &kv, &settings ) );
    settings.motion_blur = 0;
    /* Ambient occlusion: likewise, and what of it is shown stays while it is off. */
    load_text( &kv, "" );
    launcher_settings_read( &kv, &settings );
    assert( !settings.ambient_occlusion && !settings.ambient_occlusion_view );
    settings.ambient_occlusion = 1;
    assert( launcher_settings_write( &kv, &settings ) && strstr( kv.text, "ambient-occlusion=low\n" ) &&
            !strstr( kv.text, "ambient-occlusion-view" ) );
    load_text( &kv, "ambient-occlusion=Medium\nambient-occlusion-view=distance\n" );
    launcher_settings_read( &kv, &settings );
    assert( settings.ambient_occlusion == 2 && settings.ambient_occlusion_view == 2 );
    settings.ambient_occlusion = 0;
    settings.ambient_occlusion_view = 1;
    assert( launcher_settings_write( &kv, &settings ) && !strstr( kv.text, "ambient-occlusion=" ) &&
            strstr( kv.text, "ambient-occlusion-view=shade\n" ) );
    load_text( &kv, "ambient-occlusion=ultra\n" );
    launcher_settings_read( &kv, &settings );
    assert( settings.ambient_occlusion == 4 );
    settings.ambient_occlusion = 3;
    assert( launcher_settings_write( &kv, &settings ) && strstr( kv.text, "ambient-occlusion=high\n" ) );
    settings.ambient_occlusion = 5;
    assert( !launcher_settings_write( &kv, &settings ) );
    settings.ambient_occlusion = 0;
    settings.ambient_occlusion_view = 3;
    assert( !launcher_settings_write( &kv, &settings ) );
    /* The game's depth buffer: off without a line. */
    load_text( &kv, "" );
    launcher_settings_read( &kv, &settings );
    assert( !settings.framegen_depth );
    assert( launcher_settings_write( &kv, &settings ) && !strstr( kv.text, "framegen-depth" ) );
    settings.framegen_depth = 1;
    assert( launcher_settings_write( &kv, &settings ) && strstr( kv.text, "framegen-depth=1\n" ) );
    launcher_settings_read( &kv, &back );
    assert( back.framegen_depth == 1 );
    settings.framegen_depth = 2;
    assert( !launcher_settings_write( &kv, &settings ) );
    settings.framegen_depth = 0;
    /* What is said of it by hand: nothing without lines, and kept while it is off. */
    load_text( &kv, "framegen-depth-buffer=2\nframegen-depth-flip=0\nframegen-depth-reversed=1\nframegen-depth-values=Logarithmic\n"
                    "framegen-depth-far=300\nframegen-depth-view=nothing\n" );
    launcher_settings_read( &kv, &settings );
    assert( settings.framegen_depth_adjust[0] == 2 && settings.framegen_depth_adjust[1] == 1 && settings.framegen_depth_adjust[2] == 2 );
    assert( settings.framegen_depth_adjust[3] == 1 && settings.framegen_depth_adjust[4] == 2 && !settings.framegen_depth_adjust[5] );
    assert( framegen_depth_keys[2].choices[2].value == 2 && framegen_depth_keys[4].choices[2].value == 300 );
    settings.framegen_depth_adjust[0] = 0;
    settings.framegen_depth_adjust[5] = 1;
    assert( launcher_settings_write( &kv, &settings ) && !strstr( kv.text, "framegen-depth-buffer" ) );
    assert( strstr( kv.text, "framegen-depth-flip=0\n" ) && strstr( kv.text, "framegen-depth-values=logarithmic\n" ) &&
            strstr( kv.text, "framegen-depth-view=depth\n" ) );
    settings.framegen_depth_adjust[1] = 3;
    assert( !launcher_settings_write( &kv, &settings ) );
    settings.framegen_depth_adjust[1] = -1;
    assert( !launcher_settings_write( &kv, &settings ) );
    assert( launcher_settings_reset( &kv ) && !strstr( kv.text, "framegen-depth" ) );
    launcher_settings_read( &kv, &settings );
    /* Scanlines, their spacing kept while they are off. */
    load_text( &kv, "scanlines=strong\nscanline-spacing=coarse\n" );
    launcher_settings_read( &kv, &settings );
    assert( settings.scanlines == 3 && settings.scanlines_coarse == 1 );
    settings.scanlines = 0;
    assert( launcher_settings_write( &kv, &settings ) && !strstr( kv.text, "scanlines=" ) &&
            strstr( kv.text, "scanline-spacing=coarse\n" ) );
    settings.scanlines = 4;
    assert( !launcher_settings_write( &kv, &settings ) );
    settings.scanlines = settings.scanlines_coarse = 0;
    assert( launcher_settings_write( &kv, &settings ) && !strstr( kv.text, "scanline" ) );
    /* Film grain. */
    load_text( &kv, "film-grain=Medium\n" );
    launcher_settings_read( &kv, &settings );
    assert( settings.film_grain == 2 );
    settings.film_grain = 3;
    assert( launcher_settings_write( &kv, &settings ) && strstr( kv.text, "film-grain=strong\n" ) );
    settings.film_grain = 4;
    assert( !launcher_settings_write( &kv, &settings ) );
    settings.film_grain = 0;
    settings.vignette = 1;
    settings.rounded_corners = 3;
    assert( launcher_settings_write( &kv, &settings ) && strstr( kv.text, "vignette=light\n" ) &&
            strstr( kv.text, "rounded-corners=large\n" ) );
    load_text( &kv, "film-grain=light\nvignette=Strong\nrounded-corners=Small\n" );
    launcher_settings_read( &kv, &settings );
    assert( settings.vignette == 3 && settings.rounded_corners == 1 );
    settings.vignette = 4;
    assert( !launcher_settings_write( &kv, &settings ) );
    settings.vignette = 0;
    settings.rounded_corners = -1;
    assert( !launcher_settings_write( &kv, &settings ) );
    assert( launcher_settings_reset( &kv ) && !strstr( kv.text, "film-grain" ) && !strstr( kv.text, "vignette" ) &&
            !strstr( kv.text, "rounded-corners" ) );
    load_text( &kv, "gl-framegen=0\n" );
    launcher_settings_read( &kv, &settings );
    assert( !settings.film_grain && !settings.vignette && !settings.rounded_corners );
    /* Clarity and trails. */
    load_text( &kv, "clarity=Light\ntrails=medium\nbump-mapping=Medium\n" );
    launcher_settings_read( &kv, &settings );
    assert( settings.clarity == 1 && settings.trails == 2 && settings.bump_mapping == 2 );
    settings.bump_mapping = 3;
    settings.clarity = 3;
    settings.trails = 0;
    assert( launcher_settings_write( &kv, &settings ) && strstr( kv.text, "clarity=strong\n" ) && !strstr( kv.text, "trails" ) &&
            strstr( kv.text, "bump-mapping=strong\n" ) );
    settings.bump_mapping = 4;
    assert( !launcher_settings_write( &kv, &settings ) );
    settings.bump_mapping = 0;
    settings.trails = 4;
    assert( !launcher_settings_write( &kv, &settings ) );
    assert( launcher_settings_reset( &kv ) && !strstr( kv.text, "clarity" ) );
    /* FSR's sharpening by depth, which is nothing without FSR. */
    load_text( &kv, "upscaling=fsr\nsharpness-by-depth=1\n" );
    launcher_settings_read( &kv, &settings );
    assert( settings.sharpness_by_depth == 1 && !settings.clarity && !settings.trails );
    assert( launcher_settings_write( &kv, &settings ) && strstr( kv.text, "sharpness-by-depth=1\n" ) );
    settings.upscaling = 0;
    assert( launcher_settings_write( &kv, &settings ) && !strstr( kv.text, "sharpness-by-depth" ) );
    /* Bloom. */
    load_text( &kv, "bloom=Light\n" );
    launcher_settings_read( &kv, &settings );
    assert( settings.bloom == 1 );
    settings.bloom = 3;
    assert( launcher_settings_write( &kv, &settings ) && strstr( kv.text, "bloom=strong\n" ) );
    settings.bloom = 4;
    assert( !launcher_settings_write( &kv, &settings ) );
    assert( launcher_settings_reset( &kv ) && !strstr( kv.text, "bloom" ) );
    load_text( &kv, "gl-framegen=0\n" );
    launcher_settings_read( &kv, &settings );
    assert( !settings.bloom );
    /* Distance fog. */
    load_text( &kv, "distance-fog=Medium\n" );
    launcher_settings_read( &kv, &settings );
    assert( settings.distance_fog == 2 );
    settings.distance_fog = 3;
    assert( launcher_settings_write( &kv, &settings ) && strstr( kv.text, "distance-fog=strong\n" ) );
    settings.distance_fog = 4;
    assert( !launcher_settings_write( &kv, &settings ) );
    assert( launcher_settings_reset( &kv ) && !strstr( kv.text, "distance-fog" ) );
    load_text( &kv, "gl-framegen=0\n" );
    launcher_settings_read( &kv, &settings );
    assert( !settings.distance_fog );
    assert( settings.gl_framegen == 0 );
    /* Adaptive: read and written by name. */
    load_text( &kv, "gl-framegen=adaptive\n" );
    launcher_settings_read( &kv, &settings );
    assert( settings.gl_framegen == 2 );
    assert( launcher_settings_write( &kv, &settings ) && strstr( kv.text, "gl-framegen=adaptive\n" ) );
    settings.gl_framegen = 3;
    assert( !launcher_settings_write( &kv, &settings ) );
    settings.gl_framegen = 0;

    snprintf( path, sizeof(path), "%s/game.wine-nx.txt", dir );
    load_text( &kv, "# written by hand\n" );
    memset( &settings, 0, sizeof(settings) );
    settings.fex = settings.four_cores = 1;
    settings.touch_magnifier_delay = TOUCH_LOUPE_DELAY_DEFAULT_MS;
    settings.touch_magnifier_zoom = TOUCH_LOUPE_ZOOM_DEFAULT;
    settings.vsync = settings.low_latency = settings.lsfg_performance = settings.lsfg_flow = 1;
    settings.verbose = settings.profile = settings.framebuffer = settings.picture_mode = -1;
    strcpy( settings.title, "Need for Speed" );
    settings.hidden = 1;
    settings.verbose = -1;
    settings.profile = 1;
    settings.framebuffer = 0;
    settings.d3d = LAUNCHER_D3D_DXVK;
    strcpy( settings.dxvk_version, "2.7.1" );
    assert( launcher_settings_write( &kv, &settings ) && launcher_kv_save( &kv, path ) );
    assert( launcher_kv_load( &kv, path ) );
    assert( !strcmp( kv.text, "# written by hand\ntitle=Need for Speed\nhidden=1\nprofile=1\nwindows=compositor\ndxvk-version=2.7.1\n" ) );
    launcher_settings_read( &kv, &back );
    assert( !strcmp( back.title, settings.title ) && back.hidden == 1 && back.verbose == -1 && back.profile == 1 );
    assert( back.framebuffer == 0 && back.picture_mode == -1 && back.d3d == LAUNCHER_D3D_DXVK && !strcmp( back.dxvk_version, "2.7.1" ) );

    /* Back to the global settings: only the comment stays; without it the file goes. */
    memset( &settings, 0, sizeof(settings) );
    settings.fex = settings.four_cores = 1;
    settings.touch_magnifier_delay = TOUCH_LOUPE_DELAY_DEFAULT_MS;
    settings.touch_magnifier_zoom = TOUCH_LOUPE_ZOOM_DEFAULT;
    settings.d3d = LAUNCHER_D3D_DXVK;
    settings.verbose = settings.profile = settings.framebuffer = settings.picture_mode = -1;
    settings.vsync = settings.low_latency = settings.lsfg_performance = settings.lsfg_flow = 1;
    assert( launcher_settings_write( &kv, &settings ) && !strcmp( kv.text, "# written by hand\n" ) );
    assert( launcher_kv_save( &kv, path ) && !access( path, F_OK ) );
    load_text( &kv, "" );
    assert( launcher_kv_save( &kv, path ) && access( path, F_OK ) );
    assert( launcher_kv_save( &kv, path ) );  /* already gone */
    snprintf( path, sizeof(path), "%s/game.wine-nx.txt.new", dir );
    assert( access( path, F_OK ) );

    snprintf( path, sizeof(path), "%s/missing.txt", dir );
    assert( launcher_kv_load( &kv, path ) && kv.size == 0 );
    /* There, but the card does not give it (a folder here reads the same way):
     * not an empty file, which the next change would be saved over. */
    snprintf( path, sizeof(path), "%s/unreadable.txt", dir );
    assert( !mkdir( path, 0700 ) );
    assert( !launcher_kv_load( &kv, path ) );

    assert( launcher_settings_on_usb( "ums0:/Games/Test/Game.EXE" ) );
    assert( !launcher_settings_on_usb( "sdmc:/switch/wine/drive_c/Game.EXE" ) );
    assert( launcher_program_settings_path( dir, "ums0:/Games/Test/Game.EXE", path, sizeof(path) ) );
    assert( launcher_program_settings_path( dir, "UMS0:\\games\\test\\game.exe", other, sizeof(other) ) );
    assert( !strcmp( path, other ) );
    assert( strstr( path, "/program-settings/" ) );
    assert( launcher_program_settings_path( dir, "sdmc:/Games/Test/Game.EXE", path, sizeof(path) ) );
    assert( !strcmp( path, "sdmc:/Games/Test/Game.wine-nx.txt" ) );
}

/* Reset to defaults: what the menus set goes, the title, hidden, the game fix
 * the player was asked about and the controls stay, and the FEX and DXVK
 * options are left for the launcher to clear. */
static void test_reset(void)
{
    struct launcher_kv kv, empty = {{0}, 0};
    struct launcher_settings settings, defaults;
    char value[64];

    load_text( &kv, "title=My Game\nhidden=1\ngame-fix-skip=vampire 3\nbutton-layout=xbox\n"
                    "sync=horizon\ncpu=box64\nfex-build=carafe\nfour-cores=0\nlazy-file-views=1\nlarge-address-aware=1\ngl-old-extensions=1\ngl-no-finish=1\ngl-thread=1\n"
                    "orchestrator=1\nlock-boost=1\nserver-pool=1\nwindows=framebuffer\npicture=edges\n"
                    "video-memory=512\nmemory=1536\n"
                    "mode-emulation=0\ngraphics-driver=zink\nd3d=wine\ndxvk-hud=fps\nvsync=0\nlow-latency=0\nauto-refresh=1\nlsfg=1\n"
                    "widescreen=1\nlarge-pages=1\nyield-backoff=0\nfpslocker=0\nverbose=1\nprofile=0\nFEX_TSOENABLED=1\n" );
    launcher_settings_read( &kv, &settings );
    assert( settings.gl_thread == 1 && settings.gl_old_extensions == 1 && settings.gl_no_finish == 1 && settings.widescreen == 1 );
    assert( settings.video_memory_mb == 512 && settings.memory_mb == 1536 );
    assert( launcher_settings_reset( &kv ) );
    memset( &settings, 0, sizeof(settings) );  /* padding and unused bytes alike, for memcmp */
    memset( &defaults, 0, sizeof(defaults) );
    launcher_settings_read( &kv, &settings );
    launcher_settings_read( &empty, &defaults );
    assert( !strcmp( settings.title, "My Game" ) && settings.hidden == 1 );
    memcpy( defaults.title, settings.title, sizeof(defaults.title) );
    defaults.hidden = 1;
    assert( !memcmp( &settings, &defaults, sizeof(settings) ) );
    assert( launcher_kv_get( &kv, "game-fix-skip", value, sizeof(value) ) && !strcmp( value, "vampire 3" ) );
    assert( launcher_kv_get( &kv, "button-layout", value, sizeof(value) ) && !strcmp( value, "xbox" ) );
    assert( launcher_kv_get( &kv, "FEX_TSOENABLED", value, sizeof(value) ) );  /* the launcher's to clear */
    assert( !strstr( kv.text, "sync=" ) && !strstr( kv.text, "orchestrator" ) && !strstr( kv.text, "mode-emulation" ) &&
            !strstr( kv.text, "large-pages" ) && !strstr( kv.text, "yield-backoff" ) && !strstr( kv.text, "verbose" ) &&
            !strstr( kv.text, "fpslocker" ) && !strstr( kv.text, "large-address" ) && !strstr( kv.text, "gl-old" ) &&
            !strstr( kv.text, "gl-no-finish" ) &&
            !strstr( kv.text, "gl-thread" ) && !strstr( kv.text, "video-memory" ) && !strstr( kv.text, "memory=" ) &&
            !strstr( kv.text, "d3d=" ) && !strstr( kv.text, "cpu=" ) && !strstr( kv.text, "lsfg" ) &&
            !strstr( kv.text, "low-latency" ) && !strstr( kv.text, "auto-refresh" ) );

    /* An empty file stays empty but for what the defaults always write. */
    kv = empty;
    assert( launcher_settings_reset( &kv ) && !strstr( kv.text, "title" ) && !strstr( kv.text, "hidden" ) );
}

/* What a program is told of memory: one of the sizes the menu offers, in MB,
 * written as given and left out for Auto; anything else reads as Auto, and a
 * settings structure holding another size is not written at all. */
static void test_memory(void)
{
    struct launcher_kv kv;
    struct launcher_settings settings;
    char value[64];

    load_text( &kv, "video-memory=2048\nmemory=512\n" );
    launcher_settings_read( &kv, &settings );
    assert( settings.video_memory_mb == 2048 && settings.memory_mb == 512 );
    settings.video_memory_mb = 128;
    settings.memory_mb = 0;
    assert( launcher_settings_write( &kv, &settings ) );
    assert( launcher_kv_get( &kv, "video-memory", value, sizeof(value) ) && !strcmp( value, "128" ) );
    assert( !launcher_kv_get( &kv, "memory", value, sizeof(value) ) );

    /* Sizes the menu does not offer, and what is not a size, are Auto. */
    load_text( &kv, "video-memory=1000\nmemory=-1024\n" );
    launcher_settings_read( &kv, &settings );
    assert( !settings.video_memory_mb && !settings.memory_mb );
    load_text( &kv, "video-memory=512MB\nmemory=99999999999\n" );
    launcher_settings_read( &kv, &settings );
    assert( !settings.video_memory_mb && !settings.memory_mb );
    settings.video_memory_mb = 1000;
    assert( !launcher_settings_write( &kv, &settings ) );
    settings.video_memory_mb = 0;
    settings.memory_mb = 4096;
    assert( !launcher_settings_write( &kv, &settings ) );

    /* Every size the menu offers goes round. */
    for (unsigned int i = 0; i < LAUNCHER_VIDEO_MEMORY_COUNT; i++)
        for (unsigned int j = 0; j < LAUNCHER_MEMORY_COUNT; j++)
        {
            struct launcher_settings back;

            load_text( &kv, "" );
            launcher_settings_read( &kv, &settings );
            settings.video_memory_mb = launcher_video_memory_values[i];
            settings.memory_mb = launcher_memory_values[j];
            assert( launcher_settings_write( &kv, &settings ) );
            launcher_settings_read( &kv, &back );
            assert( back.video_memory_mb == settings.video_memory_mb && back.memory_mb == settings.memory_mb );
        }
}

int main(void)
{
    char dir[] = "/tmp/launcher-settings.XXXXXX", command[64];

    assert( mkdtemp( dir ) );
    test_get();
    test_set();
    test_settings( dir );
    test_reset();
    test_memory();
    snprintf( command, sizeof(command), "rm -rf '%s'", dir );
    system( command );
    printf( "launcher_settings: all tests passed\n" );
    return 0;
}
