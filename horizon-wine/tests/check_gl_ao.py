#!/usr/bin/env python3
"""Ambient occlusion over an OpenGL program's world (source/gl_ao.h, gl_scene.h).

Runs tests/gl_ao.c over Mesa and holds how it is wired:
- opengl32's unix_wgl.c gives the hooks' function table only to a program set
  to it, over the widescreen's, and shades at the end of a world or a frame;
- win32u draws it and takes its state with the context;
- the launcher's row writes ambient-occlusion, which the runtime reads.
Vulkan and Direct3D have theirs in tests/vulkan_framegen.c ("occlusion").
"""
from pathlib import Path
import os
import subprocess
import sys
import tempfile

root = Path(sys.argv[1]).resolve() if len(sys.argv) > 1 else Path(__file__).resolve().parents[2]
wine = root / 'horizon-wine'

with tempfile.TemporaryDirectory(prefix='gl-ao-') as temp:
    exe = Path(temp) / 'gl_ao'
    subprocess.run([os.environ.get('CC', 'cc'), '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-g', '-O1',
                    '-fsanitize=address,undefined', '-fno-sanitize-recover=undefined', '-I', str(wine / 'source'),
                    str(wine / 'tests/gl_ao.c'), '-lEGL', '-lGL', '-lm', '-o', str(exe)], check=True)
    print(subprocess.run([str(exe)], check=True, stdout=subprocess.PIPE,
                         env={**os.environ, 'ASAN_OPTIONS': 'detect_leaks=0'}).stdout.decode().strip())

read = lambda path: (root / path).read_text(encoding='utf-8')


def body(text, start):
    text = text[text.index(start):]
    return text[:text.index('\n}\n')]


wgl = read('dlls/opengl32/unix_wgl.c')
table = body(wgl, 'static const struct opengl_funcs *shaded_funcs(')
assert 'if (!wine_nx_ambient_occlusion && !wine_nx_bloom && !wine_nx_distance_fog && !wine_nx_bump_mapping) return funcs;' in table and 'return funcs;' in table and 'GL_SCENE_HOOKS( X )' in table
assert 'scene_over_wide = funcs == &wide_funcs;' in table
current = body(wgl, 'BOOL wrap_wglMakeContextCurrentARB(')
# Over the widescreen's functions, which it calls: they widen what it has seen.
assert 'shaded_funcs( widescreen_funcs( funcs ) )' in current and 'gl_scene_init( &ctx->scene );' in current
assert 'teb->glTable == &scene_funcs && scene_over_wide' in body(wgl, 'static BOOL update_program_wide(')
shade = body(wgl, 'static void shade_scene(')
assert shade.index('if (known ? !gl_scene_here( &ctx->scene, width, height ) : ctx->draw_fbo) return;') \
    < shade.index('program_rect_in_effect(') < shade.index('ctx->scene.done_in = ctx->draw_fbo;') < shade.index('wine_nx_gl_ao_draw(')
# A framebuffer of the program's own: its world is finished as it goes to the
# window, in the one it leaves, and only then is the window the one drawn into.
bind = body(wgl, 'void set_current_fbo(')
assert bind.index('gl_scene_leaves(') < bind.index('p_glBindFramebuffer( GL_DRAW_FRAMEBUFFER, ctx->draw_fbo );') \
    < bind.index('shade_scene( ctx, TRUE, FALSE );') < bind.index('p_glBindFramebuffer( GL_DRAW_FRAMEBUFFER, ctx->draw->draw_fbo );') \
    < bind.index('ctx->scene.target = fbo;') < bind.index('ctx->draw_fbo = ')
swap = body(wgl, 'BOOL wrap_wglSwapBuffers(')
# Before the frame leaves the framebuffer it is drawn in, and the next begins after.
assert swap.index('shade_last( teb,') < swap.index('resolve_default_fbo( teb, FALSE );') < swap.index('p_wglSwapBuffers( hdc )') \
    < swap.index('gl_scene_frame( &ctx->scene );')
view = body(wgl, 'void wrap_glViewport(')
assert view.index('gl_scene_viewport(') < view.index('gl_scene_settle(') < view.index('update_program_rects(')
assert 'gl_scene_clear( &ctx->scene, ctx->viewport,' in body(wgl, 'void wrap_glClear(')

nx = read('dlls/win32u/winnx_opengl.c')
draw = body(nx, 'void wine_nx_gl_ao_draw(')
assert draw.index('mode > GL_AO_OFF && (scene || context->scene.cleared)') < draw.index('gl_postfx_takes_calls(') \
    < draw.index('shaded && nx_ao_shade(')
lens = body(nx, 'static BOOL nx_ao_lens(')
assert lens.index('gl_ao_lens_of(') < lens.index('lens->slope[0] *= wide;')
shades = body(nx, 'static BOOL nx_ao_shade(')
assert shades.index('nx_ao_lens( scene, wide, &lens )') < shades.index('if (gl_ao_draw(')
gone = body(read('dlls/win32u/opengl.c'), 'static BOOL egldrv_context_destroy(')
assert gone.index('free( context->shade );') < gone.index('free( context );')

settings = read('horizon-wine/source/launcher_settings.h')
runtime = read('horizon-wine/source/runtime.c')
launcher = read('horizon-wine/source/launcher.c')
assert '"ambient-occlusion"' in settings and '"ambient-occlusion-view"' in settings
assert 'wine_nx_ambient_occlusion = wine_nx_ambient_occlusion_began = settings.ambient_occlusion;' in runtime
assert 'wine_nx_ambient_occlusion = wine_nx_ambient_occlusion_view = wine_nx_ambient_occlusion_began = 0;' in runtime
assert 'case ROW_AMBIENT_OCCLUSION:' in launcher and 'ADD_ROW( ROW_AMBIENT_OCCLUSION, SECTION_POST_PROCESSING,' in launcher
print('ambient occlusion: opengl32 says when, win32u draws it, only for a program set to it')
