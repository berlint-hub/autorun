#!/usr/bin/env python3
"""gl-no-finish: an OpenGL game's glFinish hands its work over and goes on.

Warcraft III calls it in each frame, and its thread stood up to 28% of a slow
scene there until the GPU had drawn what it was given. wrap_glFinish is taken
out of unix_wgl.c and called as the program would call it."""
import os
import pathlib
import subprocess
import tempfile

root = pathlib.Path(__file__).resolve().parents[2]
read = lambda path: (root / path).read_text(encoding='utf-8')
unix_wgl = read('dlls/opengl32/unix_wgl.c')
start = unix_wgl.index('#ifdef __SWITCH__\nextern int wine_nx_gl_no_finish')
cut = unix_wgl[start:unix_wgl.index('void wrap_glFlush(')]
swap = unix_wgl[unix_wgl.index('BOOL wrap_wglSwapBuffers('):]
line = '    if (teb->glContext) __atomic_store_n( &shown_context, teb->glContext, __ATOMIC_RELAXED );\n'
assert swap.index(line) < swap.index('funcs->p_wglSwapBuffers( hdc ))')

program = r'''
#include <assert.h>
#include <stddef.h>
#define __SWITCH__ 1
typedef int BOOL;
#define FALSE 0
typedef void (*PFN_glFinish)(void);
struct opengl_context { int x; };
struct opengl_funcs { void (*p_glFlush)(void), (*p_glFinish)(void); };
typedef struct { struct opengl_context *glContext; const struct opengl_funcs *glTable; } TEB;
static int flushes, finishes;
static void flush(void) { flushes++; }
static void finish(void) { finishes++; }
static void flush_context( TEB *teb, void (*f)(void) ) { f(); }
int wine_nx_gl_no_finish;
%s
static void swap( TEB *teb )
{
%s}

int main(void)
{
    static const struct opengl_funcs funcs = { flush, finish };
    struct opengl_context drawing, loading;
    TEB game = { &drawing, &funcs }, loader = { &loading, &funcs }, none = { NULL, &funcs };

    swap( &game );
    wrap_glFinish( &game, finish );
    assert( finishes == 1 && !flushes );       /* off: as the program asks */
    wine_nx_gl_no_finish = 1;
    wrap_glFinish( &game, finish );
    assert( finishes == 1 && flushes == 1 );
    wrap_glFinish( &loader, finish );          /* what it loaded must be there */
    wrap_glFinish( &none, finish );
    assert( finishes == 3 && flushes == 1 );
    wine_nx_gl_no_finish = 0;                  /* changed while the game runs */
    wrap_glFinish( &game, finish );
    assert( finishes == 4 && flushes == 1 );
    return 0;
}
''' % (cut, line)
with tempfile.TemporaryDirectory() as tmp:
    source, exe = pathlib.Path(tmp, 'finish.c'), pathlib.Path(tmp, 'finish')
    source.write_text(program)
    subprocess.run([os.environ.get('CC', 'cc'), '-std=gnu11', '-Wall', '-Wno-address', '-Werror', '-o', str(exe), str(source)], check=True)
    subprocess.run([str(exe)], check=True)

runtime = read('horizon-wine/source/runtime.c')
settings = read('horizon-wine/source/launcher_settings.h')
launcher = read('horizon-wine/source/launcher.c')
assert 'wine_nx_gl_no_finish = settings.gl_no_finish;' in runtime and '        wine_nx_gl_no_finish = 0;' in runtime
assert '[INIT] no waiting for the GPU (gl-no-finish)' in runtime
assert 'settings->gl_no_finish = launcher_setting_state( kv, "gl-no-finish" ) == 1;' in settings
assert 'ADD_ROW( ROW_GL_NO_FINISH, SECTION_GRAPHICS,' in launcher and 'case ROW_GL_NO_FINISH:' in launcher
print('no waiting for the GPU: only the context whose frames are shown, and only when it is turned on')
