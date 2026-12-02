#!/usr/bin/env python3
"""A program's own audio profile (launcher_settings.h, runtime.c, audio_unix.c).

The runtime's mapping runs on the host: each profile of a program's file to
the audio driver's, the launcher's for "-", the environment the driver reads
when the program first opens its sound, and the live switch the settings
menu over the game makes (wine_nx_audio_profile_choose). Then how it is
reached: the program's settings at its start, and the menu's row, which takes
effect at once."""
from pathlib import Path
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
#include "launcher_settings.h"
static int runtime_audio_auto_profile, runtime_handheld_speaker_clarity, runtime_headphone_crossfeed;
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
    function('wine_nx_audio_profile_choose').replace('if (wine_nx_audio_profile_set) ', '') + r'''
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
    return 0;
}
'''
with tempfile.TemporaryDirectory(prefix='audio-profile-') as temp:
    source, exe = Path(temp) / 'audio_profile.c', Path(temp) / 'audio_profile'
    source.write_text(harness)
    subprocess.run(['cc', '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function',
                    '-fsanitize=address,undefined', '-I', str(wine / 'source'), str(source), '-o', str(exe)],
                   check=True)
    print(subprocess.run([str(exe)], check=True, capture_output=True, text=True).stdout.strip())

# At the program's start, its own profile over the launcher's.
start = runtime[runtime.index('wine_nx_gl_postfx_configure( settings.anti_aliasing'):]
start = start[:start.index('#ifdef WINE_NX_LSFG')]
assert 'if (settings.audio_profile)' in start and 'audio_profile_environment( driver );' in start
# The menu's row: in the program's file, heard at once.
menu = (wine / 'tools/make-carafe-menu.py').read_text()
assert re.search(r'emit_setting\(\s*lines, "audio-profile", "program", "audio-profile", "now"', menu)
settings_c = (wine / 'source/carafe_settings.c').read_text()
live = settings_c[settings_c.index('static void applyLive('):]
live = live[:live.index('\n}\n')]
assert 'strcasecmp(setting->key, "audio-profile") == 0' in live and 'wine_nx_audio_profile_choose(val);' in live
# The driver switches under its lock (tests/audio_backend.c runs it).
audio = (wine / 'source/audio_unix.c').read_text()
assert 'void wine_nx_audio_profile_set(int profile)' in audio
print('audio profile: the program\'s settings, the menu\'s row and the driver\'s switch')
