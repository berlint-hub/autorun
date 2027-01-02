#!/usr/bin/env python3
"""Bump mapping over a program's picture (source/gl_bump.h, source/look.h).

Runs tests/gl_bump.c over Mesa and holds how it is wired:
- opengl32's unix_wgl.c follows the world of a program that began with it, so
  that it comes before the 2D, and has it at the frame's end in another;
- win32u draws it after ambient occlusion and before distance fog and bloom;
  for Vulkan in the pass of clarity, whose depth a device made with it has;
- the launcher's row writes bump-mapping, which the runtime reads, and Carafe's
  menu changes it while the program runs.
Vulkan's and Direct3D's is held to OpenGL's in tests/vulkan_framegen.c ("bump"),
its state in tests/gl_ao.c.
"""
from pathlib import Path
import os
import subprocess
import sys
import tempfile

root = Path(sys.argv[1]).resolve() if len(sys.argv) > 1 else Path(__file__).resolve().parents[2]
wine = root / 'horizon-wine'

with tempfile.TemporaryDirectory(prefix='gl-bump-') as temp:
    exe = Path(temp) / 'gl_bump'
    subprocess.run([os.environ.get('CC', 'cc'), '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-g', '-O1',
                    '-fsanitize=address,undefined', '-fno-sanitize-recover=undefined', '-I', str(wine / 'source'),
                    str(wine / 'tests/gl_bump.c'), '-lEGL', '-lGL', '-lm', '-o', str(exe)], check=True)
    print(subprocess.run([str(exe)], check=True, stdout=subprocess.PIPE,
                         env={**os.environ, 'ASAN_OPTIONS': 'detect_leaks=0'}).stdout.decode().strip())

read = lambda path: (root / path).read_text(encoding='utf-8')


def body(text, start):
    text = text[text.index(start):]
    return text[:text.index('\n}\n')]


wgl = read('dlls/opengl32/unix_wgl.c')
assert '!wine_nx_distance_fog && !wine_nx_bump_mapping) return funcs;' in body(wgl, 'static const struct opengl_funcs *shaded_funcs(')
assert '__atomic_load_n( &wine_nx_bump_mapping,' in body(wgl, 'static void shade_last(')
draw = body(read('dlls/win32u/winnx_opengl.c'), 'void wine_nx_gl_ao_draw(')
assert draw.index('shaded && nx_ao_shade(') < draw.index('taken = nx_bump_raise(') < draw.index('nx_fog_lay(') < draw.index('nx_bloom_shine(')
assert 'nx_ao_on() || nx_far_on() || nx_bump_on()' in read('dlls/win32u/vulkan.c')

settings = read('horizon-wine/source/launcher_settings.h')
runtime = read('horizon-wine/source/runtime.c')
launcher = read('horizon-wine/source/launcher.c')
assert 'launcher_kv_get( kv, "bump-mapping"' in settings and 'launcher_kv_set( kv, "bump-mapping"' in settings
assert 'wine_nx_bump_mapping = settings.bump_mapping;' in runtime and '        wine_nx_bump_mapping = 0;' in runtime
assert 'case ROW_BUMP_MAPPING:' in launcher and 'ADD_ROW( ROW_BUMP_MAPPING, SECTION_POST_PROCESSING,' in launcher
assert '&wine_nx_trails : &wine_nx_bump_mapping;' in read('horizon-wine/source/carafe_settings.c')
print('bump mapping: before fog, bloom and the 2D, only for a program set to it')
