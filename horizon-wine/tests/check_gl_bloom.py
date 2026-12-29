#!/usr/bin/env python3
"""Bloom over an OpenGL program's picture (source/gl_bloom.h).

Runs tests/gl_bloom.c over Mesa and holds how it is wired:
- opengl32's unix_wgl.c has it before a program's 2D where that is known, and
  at the frame's end in one that began without it;
- win32u draws it after ambient occlusion, not over what that shows of itself;
- the launcher's row writes bloom, which the runtime reads.
Vulkan and Direct3D have theirs in tests/vulkan_framegen.c ("bloom"), and its
state is held in tests/gl_ao.c.
"""
from pathlib import Path
import os
import subprocess
import sys
import tempfile

root = Path(sys.argv[1]).resolve() if len(sys.argv) > 1 else Path(__file__).resolve().parents[2]
wine = root / 'horizon-wine'

with tempfile.TemporaryDirectory(prefix='gl-bloom-') as temp:
    exe = Path(temp) / 'gl_bloom'
    subprocess.run([os.environ.get('CC', 'cc'), '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-g', '-O1',
                    '-fsanitize=address,undefined', '-fno-sanitize-recover=undefined', '-I', str(wine / 'source'),
                    str(wine / 'tests/gl_bloom.c'), '-lEGL', '-lGL', '-lm', '-o', str(exe)], check=True)
    print(subprocess.run([str(exe)], check=True, stdout=subprocess.PIPE,
                         env={**os.environ, 'ASAN_OPTIONS': 'detect_leaks=0'}).stdout.decode().strip())

read = lambda path: (root / path).read_text(encoding='utf-8')


def body(text, start):
    text = text[text.index(start):]
    return text[:text.index('\n}\n')]


last = body(read('dlls/opengl32/unix_wgl.c'), 'static void shade_last(')
assert last.index('teb->glTable != &scene_funcs') < last.index('if (bloom && depth) shade_scene( ctx, FALSE, TRUE );') \
    < last.index('if (gl_scene_last( &ctx->scene ))')
draw = body(read('dlls/win32u/winnx_opengl.c'), 'void wine_nx_gl_ao_draw(')
assert 'shaded && show != GL_AO_PICTURE ? GL_BLOOM_OFF' in draw
assert draw.index('shaded && nx_ao_shade(') < draw.index('nx_fog_lay(') < draw.index('nx_bloom_shine(')

vulkan = read('dlls/win32u/vulkan.c')
assert vulkan.index('nx_ao_present( queue,') < vulkan.index('nx_bloom_present( queue,') < vulkan.index('nx_aa_present( queue,')

settings = read('horizon-wine/source/launcher_settings.h')
runtime = read('horizon-wine/source/runtime.c')
launcher = read('horizon-wine/source/launcher.c')
assert 'launcher_kv_get( kv, "bloom"' in settings and 'launcher_kv_set( kv, "bloom"' in settings
assert 'wine_nx_bloom = settings.bloom;' in runtime and '        wine_nx_bloom = 0;' in runtime
assert 'case ROW_BLOOM:' in launcher and 'ADD_ROW( ROW_BLOOM, SECTION_POST_PROCESSING,' in launcher
print('bloom: after ambient occlusion, before anti-aliasing, only for a program set to it')
