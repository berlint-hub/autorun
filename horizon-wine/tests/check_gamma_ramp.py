#!/usr/bin/env python3
"""Which gamma ramps win32u takes: those Windows does (Wine's gdi32 test_gamma).

With display mode emulation on a program's ramp goes over its picture. A ramp
Windows refuses, such as one of bytes where words belong, made it black."""
import pathlib
import subprocess
import tempfile

root = pathlib.Path(__file__).resolve().parents[2]
dc = (root / 'dlls/win32u/dc.c').read_text()


def body(head):
    start = dc.index(head + '\n{')
    return dc[start:dc.index('\n}\n', start) + 3]


harness = r'''
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
typedef unsigned short WORD;
typedef int BOOL;
#define TRUE 1
#define FALSE 0
#define TRACE(...) do { if (0) printf( __VA_ARGS__ ); } while (0)
''' + body('static BOOL gamma_ramps_near_plain( const WORD *ramp )') + body('static BOOL check_gamma_ramps(void *ptr)') + r'''
static WORD plain[3][256], ramp[3][256];

static BOOL takes( void ) { return check_gamma_ramps( ramp ); }

static BOOL takes_gamma( double gamma, int unit )
{
    for (int i = 0; i < 768; i++) ramp[i / 256][i % 256] = pow( (i % 256) / 255.0, gamma ) * 255.0 * unit;
    return takes();
}

int main( void )
{
    int i;

    for (i = 0; i < 768; i++) plain[i / 256][i % 256] = (i % 256) * 65535 / 255;  /* init_default_gamma_ramp */
#define START memcpy( ramp, plain, sizeof(ramp) )
    START; assert( takes() );
    /* gdi32's test_gamma, in its order */
    START; memset( ramp[0], 0, sizeof(ramp[0]) ); assert( !takes() );
    START; for (i = 0; i < 256; i++) ramp[0][i] = i; assert( !takes() );
    START; for (i = 0; i < 256; i++) ramp[0][i] = i * 256; assert( takes() );
    START; ramp[0][0] = 0; ramp[0][1] = 0x7fff; for (i = 2; i < 256; i++) ramp[0][i] = 0xffff; assert( !takes() );
    START; for (i = 0; i < 256; i++) ramp[0][i] = 512 * i; assert( takes() );
    START; for (i = 0; i < 256; i += 2) ramp[0][i] = ramp[0][i + 1] = 256 * i; assert( takes() );
    /* each colour is looked at */
    START; for (i = 0; i < 256; i++) ramp[2][i] = i; assert( !takes() );
    /* what games set: brighter and darker, not black */
    assert( takes_gamma( 0.6, 256 ) && takes_gamma( 1.0, 256 ) && takes_gamma( 1.5, 256 ) && takes_gamma( 2.2, 256 ) );
    assert( !takes_gamma( 1.0, 1 ) && !takes_gamma( 10.0, 256 ) );
    puts( "gamma ramps: OK" );
    return 0;
}
'''

with tempfile.TemporaryDirectory() as directory:
    source, program = pathlib.Path(directory, 'gamma.c'), pathlib.Path(directory, 'gamma')
    source.write_text(harness)
    subprocess.run(['cc', '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-Wno-sign-compare', '-O1', str(source), '-lm', '-o', str(program)],
                   check=True)
    subprocess.run([str(program)], check=True)

setter = body('BOOL WINAPI NtGdiSetDeviceGammaRamp( HDC hdc, void *ptr )')
assert 'if (taken) ret = emulate_modeset' in setter and 'log_gamma_ramp( ptr, taken );' in setter

# Without display mode emulation the swap itself puts it over the frame.
gl = (root / 'dlls/win32u/winnx_opengl.c').read_text()
assert gl.index('if (!emulate_modeset && !use_default_gamma_ramp()) wine_nx_gl_gamma_over();') < gl.index('    nx_osk_draw( base );\n    interval = ')
plain = (root / 'dlls/win32u/sysparams.c').read_text()
assert 'ret = gamma_plain;' in plain and '(i % GAMMA_RAMP_SIZE) * 257 ) <= 256' in plain
