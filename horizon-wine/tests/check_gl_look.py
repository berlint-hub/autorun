#!/usr/bin/env python3
"""Clarity, trails and sharpening that fades with distance (source/gl_look.h,
source/gl_postfx.h).

Runs tests/gl_look.c over Mesa and holds how they are wired:
- over an OpenGL program's picture before its anti-aliasing and FSR, over a
  Vulkan one's after that and before it is scaled;
- FSR's sharpness is followed while the program runs, and the scaler leaves
  sharpening to the pass that goes by depth, or both would do it;
- what the launcher's rows write is what the runtime reads.
Vulkan's and Direct3D's are held to OpenGL's in tests/vulkan_framegen.c
("look", "trails", "sharpness").
"""
from pathlib import Path
import os
import subprocess
import sys
import tempfile

root = Path(sys.argv[1]).resolve() if len(sys.argv) > 1 else Path(__file__).resolve().parents[2]
wine = root / 'horizon-wine'

with tempfile.TemporaryDirectory(prefix='gl-look-') as temp:
    exe = Path(temp) / 'gl_look'
    subprocess.run([os.environ.get('CC', 'cc'), '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-g', '-O1',
                    '-fsanitize=address,undefined', '-fno-sanitize-recover=undefined', '-I', str(wine / 'source'),
                    str(wine / 'tests/gl_look.c'), '-lEGL', '-lGL', '-lm', '-o', str(exe)], check=True)
    print(subprocess.run([str(exe)], check=True, stdout=subprocess.PIPE,
                         env={**os.environ, 'ASAN_OPTIONS': 'detect_leaks=0'}).stdout.decode().strip())

read = lambda path: (root / path).read_text(encoding='utf-8')


def body(text, start):
    text = text[text.index(start):]
    return text[:text.index('\n}\n')]


draw = body(read('dlls/win32u/winnx_opengl.c'), 'static void nx_osk_draw_gl( const struct nx_osk_target *target )\n{')
assert draw.index('nx_look_draw(') < draw.index('nx_postfx_draw(') < draw.index('nx_gamma_draw(')

vulkan = read('dlls/win32u/vulkan.c')
present = body(vulkan, 'static VkResult win32u_vkQueuePresentKHR(')
assert present.index('nx_look_strength( swapchain );') < present.index('hack->strength != swapchain->nx_strength') \
    < present.index('nx_ao_present( queue,') < present.index('nx_aa_present( queue,') < present.index('nx_look_present( queue,')
assert 'info.scale_live = &swapchain->nx_strength;' in vulkan
look = read('dlls/win32u/winnx_look.h')
assert 'strength = swapchain->nx_far ? 0.0f : fsr_strength( nx_sharpness() );' in look
assert 'if (swapchain->nx_far) what[2] =' in look

settings = read('horizon-wine/source/launcher_settings.h')
runtime = read('horizon-wine/source/runtime.c')
launcher = read('horizon-wine/source/launcher.c')
for key, name in (('clarity', 'clarity'), ('trails', 'trails'), ('sharpness-by-depth', 'sharpness_by_depth')):
    assert f'launcher_kv_get( kv, "{key}"' in settings and f'launcher_kv_set( kv, "{key}"' in settings
    assert f'wine_nx_{name} = ' in runtime
    assert f'case ROW_{name.upper()}:' in launcher and f'ADD_ROW( ROW_{name.upper()}, SECTION_' in launcher
print('clarity, trails and sharpening by depth: before the upscaling, sharpened once, only for a program set to it')
