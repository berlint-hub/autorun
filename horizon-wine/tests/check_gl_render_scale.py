#!/usr/bin/env python3
"""A render resolution forced on an OpenGL program (source/gl_render_scale.h).

Runs tests/gl_render_scale.c (the sizes, the scaled rectangles, the settings'
text) and holds how the pieces are wired:
- opengl32's generated thunks (make_opengl, render_scale_hook) scale the
  program's scissor box, its copies from the default framebuffer and its
  blits, for 64-bit programs and 32-bit ones (WoW64, the batched calls too),
  through helpers declared in unix_private.h. unix_thunks.h, whose interface
  the DLL pack's opengl32.dll is checked against (runtime-interfaces.json),
  gains nothing.
- unix_wgl.c scales the viewport, puts both back when the framebuffer bound
  changes, answers the program's own rectangles, and reads its pixels back
  enlarged.
- win32u gives a window's drawable its render size and enlarges it: FSR's
  EASU at the swap of the screen's surface, the shown framebuffer's draw with
  display mode emulation on.
- The launcher's row writes render-resolution, which the runtime reads.
"""
from pathlib import Path
import os
import subprocess
import sys
import tempfile

root = Path(sys.argv[1]).resolve() if len(sys.argv) > 1 else Path(__file__).resolve().parents[2]
wine = root / 'horizon-wine'

with tempfile.TemporaryDirectory(prefix='gl-render-scale-') as temp:
    exe = Path(temp) / 'gl_render_scale'
    subprocess.run([os.environ.get('CC', 'cc'), '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-g', '-O1',
                    '-fsanitize=address,undefined', '-fno-sanitize-recover=undefined',
                    str(wine / 'tests/gl_render_scale.c'), '-o', str(exe)], check=True)
    print(subprocess.run([str(exe)], check=True, stdout=subprocess.PIPE).stdout.decode().strip())

read = lambda path: (root / path).read_text(encoding='utf-8')
thunks = read('dlls/opengl32/unix_thunks.c')
header = read('dlls/opengl32/unix_thunks.h')
private = read('dlls/opengl32/unix_private.h')
wgl = read('dlls/opengl32/unix_wgl.c')
generator = read('dlls/opengl32/make_opengl')

# The generated thunks: each hook in the 64-bit and the WoW64 thunk, the
# generator emitting them.
for call, count in (('set_program_scissor( params->teb,', 1), ('set_program_scissor( teb,', 1),
                    ('render_scale_copy_origin( params->teb,', 1), ('render_scale_copy_origin( teb,', 1),
                    ('render_scale_copy_rect( params->teb,', 1), ('render_scale_copy_rect( teb,', 1),
                    ('render_scale_blit( params->teb,', 2), ('render_scale_blit( teb,', 2)):
    assert thunks.count(call) == count, (call, thunks.count(call))
assert 'funcs->p_glScissor( params->x' not in thunks
assert 'sub render_scale_hook' in generator and 'set_program_scissor(' in generator
for name in ('set_program_scissor', 'render_scale_copy_origin', 'render_scale_copy_rect', 'render_scale_blit'):
    assert name not in header, name
    assert 'extern void %s(' % name in private, name
    assert 'void %s(' % name in wgl, name

# unix_wgl.c: the viewport through the same scale, both rectangles put back
# when the framebuffer bound, the drawable or its size changes, the program's
# own rectangles answered, pixels read back enlarged.
viewport = wgl[wgl.index('void wrap_glViewport('):]
viewport = viewport[:viewport.index('\n}\n')]
assert 'update_program_rects( teb, ctx )' in viewport and 'program_rect_in_effect( ctx, ctx->viewport' in viewport
bind = wgl[wgl.index('void set_current_fbo('):]
assert 'update_program_rects( teb, ctx );' in bind[:bind.index('\n}\n')]
swap = wgl[wgl.index('BOOL wrap_wglSwapBuffers('):]
assert 'update_program_rects( teb, ctx )' in swap[:swap.index('\n}\n')]
current = wgl[wgl.index('BOOL wrap_wglMakeContextCurrentARB('):]
assert 'update_program_rects( teb, ctx );' in current[:current.index('\n}\n')]
for get in ('wrap_glGetIntegerv', 'wrap_glGetBooleanv', 'wrap_glGetDoublev', 'wrap_glGetFloatv',
            'wrap_glGetInteger64v'):
    body = wgl[wgl.index('void %s(' % get):]
    assert 'get_program_rect( teb, pname,' in body[:body.index('\n}\n')], get
pixels = wgl[wgl.index('void wrap_glReadPixels('):]
assert 'read_scaled_pixels(' in pixels[:pixels.index('\n}\n')]

# win32u: the render size given and the picture enlarged.
opengl = read('dlls/win32u/opengl.c')
nx = read('dlls/win32u/winnx_opengl.c')
assert 'SIZE wine_nx_gl_render_size( SIZE size )' in opengl
assert opengl.count('wine_nx_gl_set_render_size( ') >= 2
assert 'uv = tex[gl_VertexID] * scale;' in opengl and 'drawable->render_size.cx > 0' in opengl
fit = nx[nx.index('static void nx_screen_fit( struct opengl_drawable *base )\n{'):]
assert 'wine_nx_gl_set_render_size( base, render,' in fit[:fit.index('\n}\n')]
assert 'target.picture = base->render_size;' in nx and '|| target->render_scaled;' in nx
assert '(nx_postfx_upscale || render_scaled)' in nx

# The setting: the launcher's row writes it, the runtime reads it.
settings = read('horizon-wine/source/launcher_settings.h')
launcher = read('horizon-wine/source/launcher.c')
runtime = read('horizon-wine/source/runtime.c')
assert '"render-resolution"' in settings and 'launcher_render_resolution_values' in settings
assert 'ADD_ROW( ROW_RENDER_RESOLUTION, SECTION_GRAPHICS,' in launcher and 'case ROW_RENDER_RESOLUTION:' in launcher
assert 'int wine_nx_render_width, wine_nx_render_height;' in runtime
assert 'gl_render_resolution_parse( launcher_render_resolution_values[settings.render_resolution]' in runtime

print('render resolution: opengl32 thunks, unix_wgl.c, win32u, launcher and runtime wired')
