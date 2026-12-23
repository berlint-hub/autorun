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
  EASU at the swap of the screen's surface; with display mode emulation on
  the shown framebuffer's draw, or EASU with Upscaling on FSR 1.0.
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

# A copy of the whole picture (a fullscreen effect's pass) is stretched over
# the WHOLE of the texture, at the size the program asked for. The texture's
# size is the program's, never the render resolution's: every 0..1 the effect
# computes is relative to it, so shrinking it showed a smaller picture
# (Doom 3's heart).
whole = wgl[wgl.index('BOOL render_scale_copy_whole('):]
whole = whole[:whole.index('\n}\n')]
assert 'gl_render_scale_grab_full(' in whole
# It blits the smaller picture up to the program's size, then copies the whole
# of that into the texture.
assert 'funcs->p_glBlitFramebuffer( 0, 0, to.cx, to.cy, 0, 0, width, height' in whole
assert 'funcs->p_glCopyTexImage2D( target, level, internalformat, 0, 0, width, height, border )' in whole
# No size is ever replaced by the render resolution's.
assert 'width = to.cx' not in whole and 'height = to.cy' not in whole
assert 'params->width = ' not in whole and 'params->height = ' not in whole

# render_scale_copy_origin keeps the program's size too: it only moves the
# origin of a one-texel-a-pixel copy.
copy = wgl[wgl.index('void render_scale_copy_origin('):]
copy = copy[:copy.index('\n}\n')]
assert 'gl_render_scale_grab_full(' in copy
assert '*width = to.cx' not in copy and '*height = to.cy' not in copy

# A partial copy (glCopyTexSubImage2D) is NOT touched: it keeps one texel a
# pixel, where the effect reads it back by the fragment's window position.
sub = wgl[wgl.index('void render_scale_copy_rect('):]
sub = sub[:sub.index('\n}\n')]
assert 'gl_render_scale_grab_full' not in sub
assert 'gl_render_scale_rect( from.cx, from.cy, to.cx, to.cy, x, y, width, height )' in sub

# The thunk asks render_scale_copy_whole first, in both the 64-bit and the
# WoW64 thunk, and returns before the driver's call when it did the copy.
assert thunks.count('if (render_scale_copy_whole( params->teb, params->target, params->level,') == 1
assert thunks.count('if (render_scale_copy_whole( teb, params->target, params->level,') == 1
assert 'render_scale_copy_whole' in generator
assert 'render_scale_copy_whole' in private and 'render_scale_copy_whole' not in header
assert 'gl_render_scale_grab_full' in read('horizon-wine/source/gl_render_scale.h')

# The Vulkan side: the surface's capabilities tell the program the smaller
# size, so its swapchain is made at it and holds all of its picture (never
# images smaller than it asked for, which it would draw past); such a
# swapchain fits the window, and the fullscreen hack's FSR enlarges it.
vulkan = read('dlls/win32u/vulkan.c')
forced = vulkan[vulkan.index('static BOOL nx_forced_render_extent('):]
forced = forced[:forced.index('\n}\n')]
assert 'gl_render_size( wine_nx_render_width, wine_nx_render_height' in forced
caps = vulkan[vulkan.index('    capabilities->minImageExtent.width = width;') - 1500:
              vulkan.index('    capabilities->minImageExtent.width = width;')]
assert 'nx_forced_render_extent( width, height, &forced )' in caps
equal = vulkan[vulkan.index('static BOOL extents_equals('):]
assert 'nx_forced_render_extent(' in equal[:equal.index('\n}\n')]
assert 'create_info_host.imageExtent = forced' not in vulkan
assert 'swapchain->extents = create_info->imageExtent;' in vulkan
# Every glCopyTexImage2D thunk passes the copy's size: 64-bit and WoW64.
for call in ('render_scale_copy_origin( params->teb, &params->x, &params->y, &params->width, &params->height );',
             'render_scale_copy_origin( teb, &params->x, &params->y, &params->width, &params->height );'):
    assert thunks.count(call) == 1, (call, thunks.count(call))
assert '&params->width, &params->height )' in generator.split('sub render_scale_hook')[1].split('sub map_default_fbo')[0]

# win32u: the render size given and the picture enlarged.
opengl = read('dlls/win32u/opengl.c')
nx = read('dlls/win32u/winnx_opengl.c')
assert 'SIZE wine_nx_gl_render_size( SIZE size )' in opengl
assert opengl.count('wine_nx_gl_set_render_size( ') >= 2
assert 'uv = tex[gl_VertexID] * scale;' in opengl and 'drawable->render_size.cx > 0' in opengl
fit = nx[nx.index('static void nx_screen_fit( struct opengl_drawable *base )\n{'):]
assert 'wine_nx_gl_set_render_size( base, render,' in fit[:fit.index('\n}\n')]
assert 'target.picture.width = base->render_size.cx;' in nx and '|| target->render_scaled;' in nx
assert '(nx_postfx_upscale || target->render_scaled)' in nx

# The setting: the launcher's row writes it, the runtime reads it.
settings = read('horizon-wine/source/launcher_settings.h')
launcher = read('horizon-wine/source/launcher.c')
runtime = read('horizon-wine/source/runtime.c')
assert '"render-resolution"' in settings and 'launcher_render_resolution_values' in settings
assert 'ADD_ROW( ROW_RENDER_RESOLUTION, SECTION_GRAPHICS,' in launcher and 'case ROW_RENDER_RESOLUTION:' in launcher
assert 'int wine_nx_render_width, wine_nx_render_height;' in runtime
assert 'gl_render_resolution_parse( launcher_render_resolution_values[settings.render_resolution]' in runtime

print('render resolution: opengl32 thunks, unix_wgl.c, win32u, launcher and runtime wired')
