#!/usr/bin/env python3
"""opengl32's glPrioritizeTextures that changes nothing goes nowhere (private.h,
priorities_unchanged; make_opengl, %filtered_calls).

Doom 3 with com_purgeAll set calls glPrioritizeTextures( 1, &texnum, 1.0 ) at
every texture bind: a crossing of the WoW64 unix boundary each, and Mesa marks
every texture unit's state to be worked out again at the next draw. Priority 1
is what every texture has from its creation, so while the process has given no
texture another priority such a call sets nothing. This checks that both thunks
ask before they map the program's texture names or cross, and runs the check as
private.h has it: a priority below 1, or not a number, goes on, and so does every
call after it; a negative count goes on, for the host to report."""
import os
import pathlib
import re
import shutil
import subprocess
import tempfile

root = pathlib.Path(__file__).resolve().parents[2]
gl = root / 'dlls/opengl32'
make_opengl = (gl / 'make_opengl').read_text()
thunks = (gl / 'thunks.c').read_text()
private = (gl / 'private.h').read_text()
wgl = (gl / 'wgl.c').read_text()

# --- The generated thunks ----------------------------------------------------
block = make_opengl[make_opengl.index('my %filtered_calls ='):]
block = block[:block.index(');')]
assert '"glPrioritizeTextures" => "priorities_unchanged( n, priorities )"' in block
assert '"glPrioritizeTexturesEXT" => "priorities_unchanged( n, priorities )"' in block
for name in ('glPrioritizeTextures', 'glPrioritizeTexturesEXT'):
    thunk = re.search(r'\n(?:static )?void WINAPI ' + name + r'\(.*?\n}\n', thunks, re.S).group(0)
    check = thunk.index('    if (priorities_unchanged( n, priorities )) return;\n')
    assert check < thunk.index('memdup_objects(') < thunk.index('map_context_objects('), name
    assert check < thunk.index(f'UNIX_CALL( {name}, &args )'), name
    assert thunk.count('priorities_unchanged') == 1, name
assert thunks.count('priorities_unchanged') == 2
# Outside the 32-bit batch: a 64-bit program's calls are filtered too.
assert private.index('static inline BOOL priorities_unchanged(') < private.index('#ifndef _WIN64')
assert 'extern LONG textures_prioritized;' in private
assert '\nLONG textures_prioritized;\n' in wgl

# --- The check, as private.h has it ------------------------------------------
check = private[private.index('static inline BOOL priorities_unchanged('):]
check = check[:check.index('\n}\n') + 3]

source = r'''
#include <assert.h>
#include <math.h>
#include <stddef.h>
typedef int BOOL, LONG, GLsizei;
typedef float GLfloat;
#define TRUE 1
#define FALSE 0
static LONG textures_prioritized;
static LONG ReadNoFence( const volatile LONG *p ) { return *p; }
static LONG InterlockedExchange( volatile LONG *p, LONG v ) { LONG old = *p; *p = v; return old; }
''' + check + r'''
int main( void )
{
    const GLfloat one[3] = { 1.0f, 1.0f, 1.0f }, more[2] = { 1.0f, 7.0f }, half[2] = { 1.0f, 0.5f };
    const GLfloat nan[1] = { NAN };

    /* Priority 1, or more (Mesa clamps it to 1): nothing changes. */
    assert( priorities_unchanged( 1, one ) );
    assert( priorities_unchanged( 3, one ) );
    assert( priorities_unchanged( 2, more ) );
    assert( priorities_unchanged( 0, one ) );
    /* Mesa sets nothing without priorities. */
    assert( priorities_unchanged( 4, NULL ) );
    assert( !textures_prioritized );
    /* A negative count is an error the host reports. */
    assert( !priorities_unchanged( -1, one ) );
    assert( !textures_prioritized );
    /* Not a number: Mesa clamps it to 0, a priority of its own. */
    assert( !priorities_unchanged( 1, nan ) );
    assert( textures_prioritized );
    textures_prioritized = 0;
    /* A priority below 1: that call and every one after it go on. */
    assert( !priorities_unchanged( 2, half ) );
    assert( textures_prioritized );
    assert( !priorities_unchanged( 1, one ) );
    assert( !priorities_unchanged( 4, NULL ) );
    assert( !priorities_unchanged( 0, one ) );
    return 0;
}
'''

cc = os.environ.get('WINE_NX_HOST_CC') or shutil.which('clang') or 'cc'
with tempfile.TemporaryDirectory() as tmp:
    path = pathlib.Path(tmp)
    (path / 'test.c').write_text(source)
    subprocess.run([cc, '-std=gnu11', '-g', '-O1', '-Wall', '-Wextra', '-Werror', '-fsanitize=undefined',
                    str(path / 'test.c'), '-o', str(path / 'test'), '-lm'], check=True)
    subprocess.run([str(path / 'test')], check=True, timeout=60)

print('check_gl_texture_priorities: a glPrioritizeTextures that changes nothing goes nowhere')
