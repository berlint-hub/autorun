#!/usr/bin/env python3
"""Widescreen for a 4:3 OpenGL program (source/gl_widescreen.h).

Runs tests/gl_widescreen.c over Mesa and holds how it is wired:
- opengl32's unix_wgl.c gives the hooks' function table only to a program set
  to it, widens when win32u says how the picture is shown, and blackens the
  sides after a swap;
- win32u says so for both ways a program's picture reaches the screen;
- the launcher's row writes widescreen, which the runtime reads, and which
  makes the picture the stretched one.
"""
from pathlib import Path
import os
import subprocess
import sys
import tempfile

root = Path(sys.argv[1]).resolve() if len(sys.argv) > 1 else Path(__file__).resolve().parents[2]
wine = root / 'horizon-wine'

with tempfile.TemporaryDirectory(prefix='gl-widescreen-') as temp:
    exe = Path(temp) / 'gl_widescreen'
    subprocess.run([os.environ.get('CC', 'cc'), '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-g', '-O1',
                    '-fsanitize=address,undefined', '-fno-sanitize-recover=undefined',
                    str(wine / 'tests/gl_widescreen.c'), '-lEGL', '-lGL', '-lm', '-o', str(exe)], check=True)
    print(subprocess.run([str(exe)], check=True, stdout=subprocess.PIPE,
                         env={**os.environ, 'ASAN_OPTIONS': 'detect_leaks=0'}).stdout.decode().strip())

read = lambda path: (root / path).read_text(encoding='utf-8')


def body(text, start):
    text = text[text.index(start):]
    return text[:text.index('\n}\n')]


wgl = read('dlls/opengl32/unix_wgl.c')
table = body(wgl, 'static const struct opengl_funcs *widescreen_funcs(')
assert '!wine_nx_gl_widescreen' in table and 'return funcs;' in table and 'GL_WIDE_HOOKS( X )' in table
current = body(wgl, 'BOOL wrap_wglMakeContextCurrentARB(')
assert current.index('widescreen_funcs( funcs )') < current.index('update_program_rects( teb, ctx );')
assert 'memset( &ctx->wide, 0, sizeof(ctx->wide) );' in current
assert 'update_program_wide( teb, ctx )' in body(wgl, 'static BOOL update_program_rects( TEB *teb, struct opengl_context *ctx )\n{')
wide = body(wgl, 'static BOOL update_program_wide(')
assert 'teb->glTable != &wide_funcs' in wide and 'GL_CONTEXT_CORE_PROFILE_BIT' in wide and '!ctx->draw_fbo' in wide
swap = body(wgl, 'BOOL wrap_wglSwapBuffers(')
assert swap.index('update_program_rects( teb, ctx );') < swap.index('gl_wide_clear_sides(')
rect = wgl[wgl.index('static void program_rect_in_effect( const struct opengl_context *ctx, const GLint *rect, GLint *out )\n{'):]
rect = rect[:rect.index('\n}\n')]
# In the program's pixels first, then a render resolution's.
assert rect.index('gl_wide_scissor(') < rect.index('gl_wide_viewport(') < rect.index('gl_render_scale_rect(')

gl = body(read('dlls/win32u/opengl.c'), 'static void blit_framebuffer_surface(')
assert gl.index('wine_nx_gl_set_wide( drawable, dst.cx, dst.cy );') < gl.index('wine_nx_gl_easu_takes( target')
nx = read('dlls/win32u/winnx_opengl.c')
fit = body(nx, 'static void nx_screen_wide( struct opengl_drawable *base )\n{')
assert 'if (emulate_modeset) return;' in fit and 'wine_nx_gl_set_wide( base, 1280, 720 );' in fit
assert nx.index('if (ret) nx_screen_fit( base );') < nx.index('if (ret) nx_screen_wide( base );')

settings = read('horizon-wine/source/launcher_settings.h')
runtime = read('horizon-wine/source/runtime.c')
launcher = read('horizon-wine/source/launcher.c')
assert 'settings->widescreen = launcher_setting_state( kv, "widescreen" ) == 1;' in settings
assert 'launcher_kv_set( kv, "widescreen", settings->widescreen ? "1" : NULL )' in settings
assert '\nint wine_nx_gl_widescreen;\n' in runtime and 'wine_nx_gl_widescreen = settings.widescreen;' in runtime
chosen = runtime[runtime.index('            if (wine_nx_gl_widescreen)\n'):]
assert 'wine_nx_picture_mode = 2;' in chosen[:200]
assert runtime.index('wine_nx_picture_mode = settings.picture_mode;') < runtime.index('            if (wine_nx_gl_widescreen)\n')
assert 'ADD_ROW( ROW_WIDESCREEN, SECTION_GRAPHICS, "Widescreen 16:9 (OpenGL)",' in launcher
row = launcher[launcher.index('case ROW_WIDESCREEN:'):]
assert 'save_program_settings( l, p );' in row[:row.index('break;')]
print('gl widescreen: the table of a program set to it alone, both ways to the screen, the setting there and back')
