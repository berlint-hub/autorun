#!/usr/bin/env python3
"""Distance fog over an OpenGL program's world (source/gl_fog.h).

Runs tests/gl_fog.c over Mesa and holds how it is wired:
- opengl32's unix_wgl.c follows the world of a program set to it;
- win32u draws it between ambient occlusion and bloom, with the depth of the
  first when it has one, and only where the program's lens is known;
- the launcher's row writes distance-fog, which the runtime reads.
Its state is held in tests/gl_ao.c.
"""
from pathlib import Path
import os
import subprocess
import sys
import tempfile

root = Path(sys.argv[1]).resolve() if len(sys.argv) > 1 else Path(__file__).resolve().parents[2]
wine = root / 'horizon-wine'

with tempfile.TemporaryDirectory(prefix='gl-fog-') as temp:
    exe = Path(temp) / 'gl_fog'
    subprocess.run([os.environ.get('CC', 'cc'), '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-g', '-O1',
                    '-fsanitize=address,undefined', '-fno-sanitize-recover=undefined', '-I', str(wine / 'source'),
                    str(wine / 'tests/gl_fog.c'), '-lEGL', '-lGL', '-lm', '-o', str(exe)], check=True)
    print(subprocess.run([str(exe)], check=True, stdout=subprocess.PIPE,
                         env={**os.environ, 'ASAN_OPTIONS': 'detect_leaks=0'}).stdout.decode().strip())

read = lambda path: (root / path).read_text(encoding='utf-8')


def body(text, start):
    text = text[text.index(start):]
    return text[:text.index('\n}\n')]


assert '&& !wine_nx_distance_fog &&' in body(read('dlls/opengl32/unix_wgl.c'), 'static const struct opengl_funcs *shaded_funcs(')
draw = body(read('dlls/win32u/winnx_opengl.c'), 'void wine_nx_gl_ao_draw(')
assert 'const int fog = !scene || (shaded && show != GL_AO_PICTURE) ? GL_FOG_OFF' in draw
assert draw.index('taken = shaded && nx_ao_shade(') < draw.index('nx_fog_lay( state, taken,') < draw.index('nx_bloom_shine(')

settings = read('horizon-wine/source/launcher_settings.h')
runtime = read('horizon-wine/source/runtime.c')
launcher = read('horizon-wine/source/launcher.c')
assert 'launcher_kv_get( kv, "distance-fog"' in settings and 'launcher_kv_set( kv, "distance-fog"' in settings
assert 'wine_nx_distance_fog = settings.distance_fog;' in runtime and 'wine_nx_distance_fog = wine_nx_distance_fog_began = 0;' in runtime
assert 'wine_nx_distance_fog_began = settings.distance_fog || settings.bloom || settings.bump_mapping || settings.ambient_occlusion;' in runtime
assert 'case ROW_DISTANCE_FOG:' in launcher and 'ADD_ROW( ROW_DISTANCE_FOG, SECTION_POST_PROCESSING,' in launcher
print('distance fog: after ambient occlusion, before bloom, only over a world whose lens is known')
