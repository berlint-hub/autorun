#!/usr/bin/env python3
"""A program's own audio profile (launcher_settings.h, runtime.c, audio_unix.c).

The runtime's mapping runs on the host: each profile of a program's file to
the audio driver's, the launcher's for "-", the environment the driver reads
when the program first opens its sound, and the live switch the settings
menu over the game makes (wine_nx_audio_profile_choose). Then how it is
reached: the program's settings at its start, and the menu's row, which takes
effect at once."""
from pathlib import Path
import os
import re
import subprocess
import sys
import tempfile

root = Path(sys.argv[1]).resolve() if len(sys.argv) > 1 else Path(__file__).resolve().parents[2]
wine = root / 'horizon-wine'
runtime = (wine / 'source/runtime.c').read_text()


def function(name):
    start = re.search(r'^(?:static )?(?:void|int|const char \*)\s*' + name + r'\(', runtime, re.M).start()
    pos = runtime.index('{', start) + 1
    depth = 1
    while depth:
        depth += (runtime[pos] == '{') - (runtime[pos] == '}')
        pos += 1
    return runtime[start:pos] + '\n'


harness = r'''
#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>
#include "launcher_settings.h"
/* The runtime's own names for these, from its OpenAL block; WINE_DRIVE_C is
 * the test's own card, passed on the command line. */
#define RUNTIME_OPENAL_DIR32 "openal-soft"
#define RUNTIME_OPENAL_DIR64 "openal-soft64"
typedef unsigned short USHORT;
#define I386 0x014c
#define AMD64 0x8664
#define ARM64 0xaa64
#define RUNTIME_OPENAL_DLL "OpenAL32.dll"
#define RUNTIME_DSOAL_DIR "dsoal"
#define RUNTIME_DSOAL_DLL "dsound.dll"
static int runtime_directsound;
static int runtime_audio_auto_profile, runtime_handheld_speaker_clarity, runtime_headphone_crossfeed;
static int runtime_openal;
static int driver_set = -1;
static char logged[256];
static void wine_nx_audio_profile_set( int profile ) { driver_set = profile; }
static void log_line( const char *format, ... )
{
    va_list args; va_start( args, format ); vsnprintf( logged, sizeof(logged), format, args ); va_end( args );
}
static const char *const audio_driver_texts[] =
    { "neutral", "automatic output", "headphones (crossfeed)", "handheld speakers" };
''' + function('audio_profile_driver') + function('audio_profile_environment') + \
    function('wine_nx_audio_profile_choose').replace('if (wine_nx_audio_profile_set) ', '') + \
    function('openal_soft_directory') + function('openal_soft_installed') + \
    function('openal_soft_configure') + \
    function('openal_soft_hrtf') + function('openal_search_path') + function('dsoal_search_path') + r'''
static void environment( const char *crossfeed, const char *speakers, const char *automatic )
{
    assert( !strcmp( getenv( "WINE_NX_HEADPHONE_CROSSFEED" ), crossfeed ) );
    assert( !strcmp( getenv( "WINE_NX_HANDHELD_SPEAKER_CLARITY" ), speakers ) );
    assert( !strcmp( getenv( "WINE_NX_AUDIO_AUTO_PROFILE" ), automatic ) );
}

int main( void )
{
    /* The program's own, whatever the launcher has. */
    runtime_headphone_crossfeed = 1;
    assert( audio_profile_driver( 1 ) == 0 && audio_profile_driver( 2 ) == 1 && audio_profile_driver( 3 ) == 2 &&
            audio_profile_driver( 4 ) == 3 );
    /* The launcher's for "-". */
    assert( audio_profile_driver( 0 ) == 2 );
    runtime_headphone_crossfeed = 0;
    runtime_audio_auto_profile = 1;
    assert( audio_profile_driver( 0 ) == 1 );
    runtime_audio_auto_profile = 0;
    runtime_handheld_speaker_clarity = 1;
    assert( audio_profile_driver( 0 ) == 3 );
    runtime_handheld_speaker_clarity = 0;
    assert( audio_profile_driver( 0 ) == 0 );

    /* From the menu, by the words a program's file holds. */
    wine_nx_audio_profile_choose( "speakers" );
    assert( driver_set == 3 && strstr( logged, "handheld speakers, chosen in the settings menu" ) );
    environment( "0", "1", "0" );
    wine_nx_audio_profile_choose( "Headphones" );
    assert( driver_set == 2 );
    environment( "1", "0", "0" );
    wine_nx_audio_profile_choose( "auto" );
    assert( driver_set == 1 );
    environment( "0", "0", "1" );
    wine_nx_audio_profile_choose( "neutral" );
    assert( driver_set == 0 );
    environment( "0", "0", "0" );
    runtime_handheld_speaker_clarity = 1;
    wine_nx_audio_profile_choose( "-" );
    assert( driver_set == 3 && strstr( logged, "(the launcher's)" ) );
    wine_nx_audio_profile_choose( NULL );
    assert( driver_set == 3 );
    puts( "audio profile: a program's own over the launcher's, at its start and from the menu" );

    /* OpenAL Soft: which build a program gets is its directory's, since both
     * are called OpenAL32.dll; on the path only when asked for, ahead of
     * system32 and behind the program's own directory. */
    {
        char path[64], conf[64];
        char root[512], dll[640], ini[1024], text[128];
        FILE *file;
        size_t read;

        snprintf( root, sizeof(root), "%s", getenv( "AUDIO_PROFILE_ROOT" ) );
        mkdir( root, 0777 );
        snprintf( ini, sizeof(ini), "%s/drive_c", root );
        mkdir( ini, 0777 );
        snprintf( ini, sizeof(ini), "%s/" RUNTIME_OPENAL_DIR32, WINE_DRIVE_C );
        mkdir( ini, 0777 );
        snprintf( ini, sizeof(ini), "%s/" RUNTIME_OPENAL_DIR64, WINE_DRIVE_C );
        mkdir( ini, 0777 );

        /* A machine with no build of it: nothing to offer, and the program
         * keeps whatever it would load on its own. */
        runtime_openal = LAUNCHER_OPENAL_SOFT_HRTF;
        assert( !openal_soft_directory( ARM64 ) );
        path[0] = 'x';
        assert( !openal_search_path( ARM64, path, sizeof(path), conf, sizeof(conf) ) && path[0] == 'x' );

        /* Neither build installed yet. */
        assert( !openal_search_path( I386, path, sizeof(path), conf, sizeof(conf) ) );
        assert( strstr( logged, "OpenAL Soft for 32-bit programs is not installed" ) );
        assert( !openal_search_path( AMD64, path, sizeof(path), conf, sizeof(conf) ) );
        assert( strstr( logged, "OpenAL Soft for 64-bit programs is not installed" ) );

        /* The 32-bit build alone: a 32-bit program gets it, a 64-bit one does
         * not take it - the name would match, the machine would not. */
        snprintf( dll, sizeof(dll), "%s/" RUNTIME_OPENAL_DIR32 "/" RUNTIME_OPENAL_DLL, WINE_DRIVE_C );
        assert( (file = fopen( dll, "wb" )) );
        fclose( file );
        assert( openal_soft_installed( I386, dll, sizeof(dll) ) );
        assert( !openal_soft_installed( AMD64, dll, sizeof(dll) ) );
        assert( openal_search_path( I386, path, sizeof(path), conf, sizeof(conf) ) );
        assert( !strcmp( path, "C:\\" RUNTIME_OPENAL_DIR32 ";" ) );
        assert( !strcmp( conf, "C:\\" RUNTIME_OPENAL_DIR32 "\\alsoft.ini" ) );
        assert( !openal_search_path( AMD64, path, sizeof(path), conf, sizeof(conf) ) );

        /* Both, and each program of the right one. */
        snprintf( dll, sizeof(dll), "%s/" RUNTIME_OPENAL_DIR64 "/" RUNTIME_OPENAL_DLL, WINE_DRIVE_C );
        assert( (file = fopen( dll, "wb" )) );
        fclose( file );
        assert( openal_search_path( AMD64, path, sizeof(path), conf, sizeof(conf) ) );
        assert( !strcmp( path, "C:\\" RUNTIME_OPENAL_DIR64 ";" ) );
        /* OpenAL Soft reads %APPDATA%'s, the .exe's and ALSOFT_CONF's
         * alsoft.ini, not the one beside its DLL: the program is told. */
        assert( !strcmp( conf, "C:\\" RUNTIME_OPENAL_DIR64 "\\alsoft.ini" ) );

        /* Left alone, nothing is added: the caller clears what it passed. */
        runtime_openal = LAUNCHER_OPENAL_DEFAULT;
        path[0] = 'x';
        assert( !openal_search_path( AMD64, path, sizeof(path), conf, sizeof(conf) ) && path[0] == 'x' );

        /* OpenAL Soft's settings sit beside the DLL they belong to. */
        runtime_openal = LAUNCHER_OPENAL_SOFT_HRTF;
        assert( openal_search_path( AMD64, path, sizeof(path), conf, sizeof(conf) ) && strstr( logged, "HRTF" ) );
        snprintf( ini, sizeof(ini), "%s/" RUNTIME_OPENAL_DIR64 "/alsoft.ini", WINE_DRIVE_C );
        assert( (file = fopen( ini, "rb" )) );
        read = fread( text, 1, sizeof(text), file );
        fclose( file );
        assert( read == sizeof("[general]\nhrtf = true\nhrtf-mode = ambi1\n\n[hrtf]\nenabled = true\n") - 1 );
        assert( !memcmp( text, "[general]\nhrtf = true\nhrtf-mode = ambi1\n\n[hrtf]\nenabled = true\n", read ) );
        /* The 32-bit build's is its own. */
        snprintf( ini, sizeof(ini), "%s/" RUNTIME_OPENAL_DIR32 "/alsoft.ini", WINE_DRIVE_C );
        assert( !access( ini, F_OK ) );

        /* In full, when chosen; either library's choice of it is enough. */
        runtime_openal = LAUNCHER_OPENAL_SOFT_HRTF_FULL;
        assert( openal_soft_hrtf( AMD64 ) == 2 );
        assert( openal_search_path( AMD64, path, sizeof(path), conf, sizeof(conf) ) && strstr( logged, "full HRTF" ) );
        snprintf( ini, sizeof(ini), "%s/" RUNTIME_OPENAL_DIR64 "/alsoft.ini", WINE_DRIVE_C );
        assert( (file = fopen( ini, "rb" )) );
        read = fread( text, 1, sizeof(text), file );
        fclose( file );
        assert( read == sizeof("[general]\nhrtf = true\nhrtf-mode = full\n\n[hrtf]\nenabled = true\n") - 1 );
        assert( !memcmp( text, "[general]\nhrtf = true\nhrtf-mode = full\n\n[hrtf]\nenabled = true\n", read ) );
        runtime_openal = LAUNCHER_OPENAL_SOFT_HRTF;
        runtime_directsound = LAUNCHER_DIRECTSOUND_DSOAL_HRTF_FULL;
        assert( openal_soft_hrtf( I386 ) == 2 && openal_soft_hrtf( AMD64 ) == 1 );
        runtime_directsound = LAUNCHER_DIRECTSOUND_DEFAULT;

        runtime_openal = LAUNCHER_OPENAL_SOFT;
        assert( openal_search_path( AMD64, path, sizeof(path), conf, sizeof(conf) ) );
        snprintf( ini, sizeof(ini), "%s/" RUNTIME_OPENAL_DIR64 "/alsoft.ini", WINE_DRIVE_C );
        assert( (file = fopen( ini, "rb" )) );
        read = fread( text, 1, sizeof(text), file );
        fclose( file );
        assert( !strncmp( text, "[general]\nhrtf = false", 22 ) );
        puts( "openal: each machine its own build, on the path beside the program's own, HRTF in the alsoft.ini "
              "ALSOFT_CONF names" );

        /* DSOAL: Wine's DirectSound unless asked for, only for a 32-bit
         * program, and only with both its own DLL and OpenAL Soft's. */
        runtime_openal = LAUNCHER_OPENAL_DEFAULT;
        path[0] = 'x';
        assert( !dsoal_search_path( I386, path, sizeof(path), conf, sizeof(conf) ) && path[0] == 'x' );
        runtime_directsound = LAUNCHER_DIRECTSOUND_DSOAL_HRTF;
        assert( !dsoal_search_path( I386, path, sizeof(path), conf, sizeof(conf) ) && path[0] == 'x' );
        assert( strstr( logged, "not installed" ) );
        snprintf( dll, sizeof(dll), "%s/" RUNTIME_DSOAL_DIR, WINE_DRIVE_C );
        mkdir( dll, 0777 );
        snprintf( dll, sizeof(dll), "%s/" RUNTIME_DSOAL_DIR "/" RUNTIME_DSOAL_DLL, WINE_DRIVE_C );
        assert( (file = fopen( dll, "wb" )) );
        fclose( file );
        assert( !dsoal_search_path( AMD64, path, sizeof(path), conf, sizeof(conf) ) && path[0] == 'x' );
        assert( !getenv( "WINEDLLOVERRIDES" ) );
        conf[0] = 0;
        assert( dsoal_search_path( I386, path, sizeof(path), conf, sizeof(conf) ) );
        assert( !strcmp( path, "C:\\" RUNTIME_DSOAL_DIR ";" ) );
        /* Or ntdll would take Wine's in its place, for the company in its version data. */
        assert( !strcmp( getenv( "WINEDLLOVERRIDES" ), "C:\\dsoal\\dsound=n,b" ) );
        assert( !strcmp( conf, "C:\\" RUNTIME_OPENAL_DIR32 "\\alsoft.ini" ) );
        /* One alsoft.ini for both: HRTF if either asks for it. */
        assert( openal_soft_hrtf( I386 ) && !openal_soft_hrtf( AMD64 ) );
        runtime_openal = LAUNCHER_OPENAL_SOFT;
        assert( openal_search_path( I386, path, sizeof(path), conf, sizeof(conf) ) && strstr( logged, "(HRTF)" ) );
        runtime_directsound = LAUNCHER_DIRECTSOUND_DSOAL;
        assert( dsoal_search_path( I386, path, sizeof(path), conf, sizeof(conf) ) && strstr( logged, "no HRTF" ) );
        snprintf( ini, sizeof(ini), "%s/" RUNTIME_OPENAL_DIR32 "/alsoft.ini", WINE_DRIVE_C );
        assert( (file = fopen( ini, "rb" )) );
        read = fread( text, 1, sizeof(text), file );
        fclose( file );
        assert( !strncmp( text, "[general]\nhrtf = false", 22 ) );
        runtime_openal = LAUNCHER_OPENAL_SOFT_HRTF;
        assert( openal_soft_hrtf( I386 ) );
        puts( "directsound: DSOAL for a 32-bit program set to it, with OpenAL Soft's settings" );

        /* The program's file, there and back. */
        {
            struct launcher_settings settings = {0};
            struct launcher_kv kv = {0};
            int i;

            for (i = 0; i < LAUNCHER_DIRECTSOUND_COUNT; i++)
            {
                launcher_settings_read( &kv, &settings );
                settings.directsound = i;
                assert( launcher_settings_write( &kv, &settings ) );
                settings.directsound = -1;
                launcher_settings_read( &kv, &settings );
                assert( settings.directsound == i );
            }
            for (i = 0; i < LAUNCHER_OPENAL_COUNT; i++)
            {
                launcher_settings_read( &kv, &settings );
                settings.openal = i;
                assert( launcher_settings_write( &kv, &settings ) );
                settings.openal = -1;
                launcher_settings_read( &kv, &settings );
                assert( settings.openal == i );
            }
        }
    }
    return 0;
}
'''
with tempfile.TemporaryDirectory(prefix='audio-profile-') as temp:
    source, exe = Path(temp) / 'audio_profile.c', Path(temp) / 'audio_profile'
    source.write_text(harness)
    # WINE_DRIVE_C is the test's card, as the runtime's is the SD card's.
    card = Path(temp) / 'card'
    subprocess.run(['cc', '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function',
                    '-fsanitize=address,undefined', '-I', str(wine / 'source'),
                    f'-DWINE_DRIVE_C="{card}/drive_c"', str(source), '-o', str(exe)],
                   check=True)
    print(subprocess.run([str(exe)], check=True, capture_output=True, text=True,
                         env={**os.environ, 'AUDIO_PROFILE_ROOT': str(card)}).stdout.strip())

# OpenAL Soft where LoadLibrary looks as well as where static imports do: in
# graphics_path, which goes into DllPath, PATH and WINE_NX_GRAPHICS_PATH
# (ntdll's get_dll_load_path), and ALSOFT_CONF naming its alsoft.ini.
params = runtime[runtime.index('if (!openal_search_path( main_image_info.Machine'):]
params = params[:params.index('params->EnvironmentSize')]
assert 'strcat( graphics_path, openal_path );' in params
assert params.index('strcat( graphics_path, dsoal_path );') < params.index('snprintf( dll_path, sizeof(dll_path),')
dll_path = params[params.index('snprintf( dll_path, sizeof(dll_path),'):]
dll_path = dll_path[:dll_path.index(');') + 2]
assert 'C:\\\\windows\\\\system32' in dll_path and re.search(r'current_dir, graphics_path \);$', dll_path), \
    'DllPath takes OpenAL Soft through graphics_path, before system32'
# Ahead of the program's own directory, or its own OpenAL32.dll beside its
# executable is found first and the setting does nothing.
assert re.search(r'"%s%s;%sC:.*openal_path, current_dir, graphics_path \);$', dll_path, re.S)
assert 'if (!strncmp( entry, "WINE_NX_OPENAL=", 15 ))' in params and 'if (!openal_path[0]) continue;' in params
assert 'chars += strlen( openal_path ) + sizeof("\\\\" RUNTIME_OPENAL_DLL);' in params
assert 'chars += strlen( alsoft_conf );' in params
assert 'if (!strncmp( entry, "ALSOFT_CONF=", 12 ))' in params and 'value = alsoft_conf;' in params
assert 'if (!alsoft_conf[0]) continue;' in params
block = runtime[runtime.index('static const char runtime_environment[] ='):]
block = block[:block.index(';\n')]
assert '"ALSOFT_CONF=\\0"' in block
assert block.index('"ALLUSERSPROFILE=') < block.index('"ALSOFT_CONF=') < block.index('"APPDATA=')
loader = (root / 'dlls/ntdll/loader.c').read_text()
assert 'RTL_CONSTANT_STRING( L"WINE_NX_GRAPHICS_PATH" )' in loader
# LoadLibrary, by name or by path: ntdll takes the one WINE_NX_OPENAL names,
# before it searches. The function itself, over a small environment and card.
assert '"WINE_NX_GRAPHICS_PATH=\\0"' in block and '"WINE_NX_OPENAL=\\0"' in block
assert block.index('"WINE_NX_GRAPHICS_PATH=') < block.index('"WINE_NX_OPENAL=') < block.index('"WINE_NX_WINDOW_')
find = loader[loader.index('static NTSTATUS find_dll_file('):]
assert find.rindex('find_basename_module( libname )', 0, find.index('libname = openal;')) < find.index('libname = openal;') < \
    find.index('RtlDetermineDosPathNameType_U( libname )')
# In the PE build, which programs run and where __SWITCH__ is not defined, and
# only there: the runtime's own copy has no RtlDoesFileExists_U to link.
for at in (loader.index('static const WCHAR *wine_nx_chosen_openal('), loader.index('libname = openal;')):
    open_ifs = []
    for kind, what in re.findall(r'^\s*#\s*(if\w*|else|endif)\b[ \t]*(\w*)', loader[:at], re.M):
        if kind == 'else': open_ifs[-1] = {'ifdef': 'ifndef', 'ifndef': 'ifdef'}.get(open_ifs[-1][0], 'else'), open_ifs[-1][1]
        elif kind == 'endif': open_ifs.pop()
        else: open_ifs.append((kind, what))
    assert open_ifs == [('ifndef', '__SWITCH__')], open_ifs
chosen = loader[loader.index('static const WCHAR *wine_nx_chosen_openal('):]
chosen = chosen[:chosen.index('\n}\n') + 3]
openal_test = r'''
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>
typedef wchar_t WCHAR;
typedef unsigned short USHORT;
typedef struct { USHORT Length, MaximumLength; WCHAR *Buffer; } UNICODE_STRING;
#define RTL_CONSTANT_STRING(s) { sizeof(s) - sizeof(WCHAR), sizeof(s), (WCHAR *)s }
#define wcsicmp wcscasecmp
static const WCHAR *environment;
static int installed;
static int RtlQueryEnvironmentVariable_U( void *env, UNICODE_STRING *name, UNICODE_STRING *value )
{
    (void)env;
    assert( !wcscmp( name->Buffer, L"WINE_NX_OPENAL" ) );
    if (!environment) return 1;
    value->Length = wcslen( environment ) * sizeof(WCHAR);
    if (value->Length > value->MaximumLength) return 1;
    memcpy( value->Buffer, environment, value->Length );
    return 0;
}
static int RtlDoesFileExists_U( const WCHAR *name )
{
    return installed && !wcscmp( name, environment );
}
''' + chosen + r'''
int main(void)
{
    static const WCHAR soft[] = L"C:\\openal-soft\\OpenAL32.dll";
    WCHAR buffer[64], tiny[8];

    assert( !wine_nx_chosen_openal( L"OpenAL32.dll", buffer, sizeof(buffer) ) );
    environment = soft;
    assert( !wine_nx_chosen_openal( L"OpenAL32.dll", buffer, sizeof(buffer) ) );
    installed = 1;
    assert( !wcscmp( wine_nx_chosen_openal( L"OpenAL32.dll", buffer, sizeof(buffer) ), soft ) );
    assert( !wcscmp( wine_nx_chosen_openal( L"openal32", buffer, sizeof(buffer) ), soft ) );
    assert( !wcscmp( wine_nx_chosen_openal( L"Z:\\Roms\\DiRT\\OPENAL32.DLL", buffer, sizeof(buffer) ), soft ) );
    assert( !wcscmp( wine_nx_chosen_openal( L"./OpenAL32.dll", buffer, sizeof(buffer) ), soft ) );
    assert( !wine_nx_chosen_openal( L"wrap_oal.dll", buffer, sizeof(buffer) ) );
    assert( !wine_nx_chosen_openal( L"OpenAL32.dll.bak", buffer, sizeof(buffer) ) );
    assert( !wine_nx_chosen_openal( L"C:\\OpenAL32.dll\\other.dll", buffer, sizeof(buffer) ) );
    assert( !wine_nx_chosen_openal( L"", buffer, sizeof(buffer) ) );
    assert( !wine_nx_chosen_openal( L"OpenAL32.dll", tiny, sizeof(tiny) ) );
    puts( "openal: the chosen one for any OpenAL32.dll, by name or by path" );
    return 0;
}
'''
with tempfile.TemporaryDirectory(prefix='openal-') as temp:
    source, exe = Path(temp) / 'openal.c', Path(temp) / 'openal'
    source.write_text(openal_test)
    subprocess.run(['cc', '-std=gnu11', '-D_GNU_SOURCE', '-Wall', '-Wextra', '-Werror',
                    '-fsanitize=address,undefined', str(source), '-o', str(exe)], check=True)
    print(subprocess.run([str(exe)], check=True, capture_output=True, text=True).stdout.strip())
dlls = (wine / 'source/horizon_dlls.c').read_text()
folders = dlls[dlls.index('const char *const horizon_dlls_folders[] ='):]
folders = folders[:folders.index('NULL')]
for name in ('RUNTIME_OPENAL_DIR32', 'RUNTIME_OPENAL_DIR64', 'RUNTIME_DSOAL_DIR'):
    folder = re.search(r'#define ' + name + r' "([^"]+)"', runtime).group(1)
    assert f'"drive_c/{folder}"' in folders, f'the DLL manager leaves drive_c/{folder} out'
print('openal: on the LoadLibrary path and in DllPath, ALSOFT_CONF in the environment, both folders downloaded')

# At the program's start, its own profile over the launcher's.
start = runtime[runtime.index('wine_nx_gl_postfx_configure( settings.anti_aliasing'):]
start = start[:start.index('#ifdef WINE_NX_LSFG')]
assert 'if (settings.audio_profile)' in start and 'audio_profile_environment( driver );' in start
# The menu's row: in the program's file, heard at once.
menu = (wine / 'tools/make-carafe-menu.py').read_text()
assert re.search(r'emit_setting\(\s*lines, "audio-profile", "program", "audio-profile", "now"', menu)
settings_c = (wine / 'source/carafe_settings.c').read_text()
live = settings_c[settings_c.index('static bool followLive('):]
live = live[:live.index('\n}\n')]
assert 'strcasecmp(setting->key, "audio-profile") == 0' in live and 'wine_nx_audio_profile_choose(val);' in live
# The driver switches under its lock (tests/audio_backend.c runs it).
audio = (wine / 'source/audio_unix.c').read_text()
assert 'void wine_nx_audio_profile_set(int profile)' in audio
print('audio profile: the program\'s settings, the menu\'s row and the driver\'s switch')
