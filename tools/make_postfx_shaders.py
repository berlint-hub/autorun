#!/usr/bin/env python3
"""Compile FXAA, CMAA2, ambient occlusion, bloom, clarity, trails and bump mapping to SPIR-V
for Vulkan and Direct3D programs.

horizon-wine/source/gl_postfx.h holds the first two as the GLSL an OpenGL
context compiles, gl_ao.h the third, gl_bloom.h the fourth and gl_look.h the
last. The same source, with its uniforms and bindings declared Vulkan's way,
becomes the arrays in horizon-wine/source/postfx_spv.h, which win32u's
winnx_aa.h, winnx_ao.h, winnx_bloom.h and winnx_look.h use: the runtime's build
does not run glslangValidator. Run this after changing any of them; --check
only says whether the header is what they compile to.
"""
from pathlib import Path
import re
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parent.parent
source = (root / 'horizon-wine/source/gl_postfx.h').read_text()
header = root / 'horizon-wine/source/postfx_spv.h'


def glsl(name, source=source):
    """The shader in a C array of gl_postfx.h, its strings joined."""
    start = source.index(f'static const char {name}[] =\n')
    text = ''
    for token in re.finditer(r'/\*.*?\*/|"((?:\\.|[^"\\])*)"|;', source[start:].split('=\n', 1)[1], re.S):
        if token.group() == ';':
            return text
        if token.group(1) is not None:
            text += token.group(1).replace('\\n', '\n').replace('\\"', '"').replace('\\\\', '\\')
    raise SystemExit(f'{name} has no end')


def changed(text, *pairs):
    for old, new in pairs:
        if text.count(old) != 1:
            raise SystemExit(f'{text.count(old)} times in the shader, not once: {old}')
        text = text.replace(old, new)
    return text


vertex = '''#version 450
layout(location = 0) out vec2 uv;
void main()
{
    uv = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2);
    gl_Position = vec4(uv * 2.0 - 1.0, 0.0, 1.0);
}
'''
# The picture is read as it is stored, sRGB's too, and an attachment in sRGB
# encodes what it is given: linear undoes that. Its alpha is not written.
fxaa = changed(
    glsl('gl_postfx_fxaa'),
    ('#version 130\n', '#version 450\n'),
    ('uniform sampler2D frame;\n', 'layout(binding = 0) uniform sampler2D frame;\n'),
    ('uniform vec2 rcp;\nuniform float steps[12];\nuniform int step_count;\n',
     'layout(push_constant) uniform settings { vec2 rcp; int step_count; int linear; float steps[12]; };\n'),
    ('in vec2 uv;\nout vec4 color;\n',
     'layout(location = 0) in vec2 uv;\nlayout(location = 0) out vec4 color;\n'
     'vec4 shown(vec3 c)\n{\n'
     '    if (linear != 0) c = mix(c / 12.92, pow((c + 0.055) / 1.055, vec3(2.4)), step(vec3(0.04045), c));\n'
     '    return vec4(c, 1.0);\n}\n'),
    ('color = vec4(rgbM.rgb, 1.0);', 'color = shown(rgbM.rgb);'),
    ('color = vec4(textureLod(frame, pos, 0.0).rgb, 1.0);', 'color = shown(textureLod(frame, pos, 0.0).rgb);'))
# A read outside an image is only 0 in Vulkan with a feature that costs all of
# a device's: the edges are asked for inside alone. The target has the order of
# the program's channels and so no format here.
common = changed(
    glsl('gl_postfx_cmaa2_common'),
    ('#version 430\n',
     '#version 450\nlayout(push_constant) uniform settings\n{\n'
     '    ivec2 edges_size;\n    float edge_threshold, edge_contrast;\n    int color_edges;\n'
     '    float shape_blur, dampen_base, dampen_div, blend_dampen;\n};\n'),
    ('layout(binding = 0, r8ui)', 'layout(binding = 4, r8ui)'),
    ('layout(binding = 1, r32ui)', 'layout(binding = 5, r32ui)'),
    ('layout(binding = 2, rgba8) uniform writeonly', 'layout(binding = 6) uniform writeonly'),
    ('layout(binding = 0) uniform sampler2D frame;', 'layout(binding = 7) uniform sampler2D frame;'),
    ('uint edge_at(ivec2 p) { return ',
     'uint edge_at(ivec2 p) { return any(greaterThanEqual(uvec2(p.x >> 1, p.y), uvec2(edges_size))) ? 0u : '))
edges = changed(glsl('gl_postfx_cmaa2_edges'), ('uniform float edge_threshold;\n', ''),
                ('uniform float edge_contrast;\n', ''), ('uniform int color_edges;\n', ''))
candidates = changed(glsl('gl_postfx_cmaa2_candidates'), ('uniform float shape_blur;\n', ''),
                     ('uniform float dampen_base;\n', ''), ('uniform float dampen_div;\n', ''),
                     ('uniform float blend_dampen;\n', ''))
shaders = (('aa_vert', 'vert', vertex), ('fxaa_frag', 'frag', fxaa),
           ('cmaa2_edges_comp', 'comp', common + edges),
           ('cmaa2_args_comp', 'comp', common + glsl('gl_postfx_cmaa2_args')),
           ('cmaa2_candidates_comp', 'comp', common + candidates),
           ('cmaa2_apply_comp', 'comp', common + glsl('gl_postfx_cmaa2_apply')))


# Ambient occlusion: vectors of four for uniforms, which all four passes have.
ao_source = (root / 'horizon-wine/source/gl_ao.h').read_text()
macro = re.search(r'#define GL_AO_NEARNESS \\\n((?:.*\\\n)*.*\n)', (root / 'horizon-wine/source/ao_lens.h').read_text()).group(1).replace('\\\n', '\n')
ao_source = ao_source.replace('    GL_AO_NEARNESS\n', macro)
ao_block = ('layout(push_constant) uniform settings { vec4 place; vec4 depths; vec4 view; vec4 size; vec4 how; vec4 grid; };\n')


def ambient(name, first=''):
    text = (glsl(first, ao_source) if first else '') + glsl(name, ao_source)
    text = changed(text, ('#version 130\n', '#version 450\n' + ao_block),
                   ('out vec4 result;\n', 'layout(location = 0) out vec4 result;\n'))
    text = re.sub(r'uniform vec4 (place|depths|view|size|how|grid);\n', '', text.replace('#extension GL_ARB_texture_gather : require\n', ''))
    for binding, sampler in enumerate(('near', 'open', 'picture', 'depth')):
        text = text.replace(f'uniform sampler2D {sampler};\n', f'layout(binding = {binding}) uniform sampler2D {sampler};\n')
    return text


shaders += (('ao_near_frag', 'frag', ambient('gl_ao_near')), ('ao_low_frag', 'frag', ambient('gl_ao_occlusion', 'gl_ao_low')),
            ('ao_medium_frag', 'frag', ambient('gl_ao_occlusion', 'gl_ao_medium')),
            ('ao_smooth_frag', 'frag', ambient('gl_ao_smooth')), ('ao_apply_frag', 'frag', ambient('gl_ao_apply')))


# Bloom: likewise, and a vertex shader that reads how bright the picture is.
bloom_source = (root / 'horizon-wine/source/gl_bloom.h').read_text()
eye = re.search(r'#define GL_BLOOM_EYE \\\n((?:.*\\\n)*.*\n)', bloom_source).group(1).replace('\\\n', '\n')
bloom_source = bloom_source.replace('    GL_BLOOM_EYE\n', eye)
bloom_block = 'layout(push_constant) uniform settings { vec4 place; vec4 texel; vec4 how; };\n'


def shining(name):
    text = changed(glsl(name, bloom_source), ('#version 130\n', '#version 450\n' + bloom_block),
                   ('out vec4 result;\n', 'layout(location = 0) out vec4 result;\n'))
    text = re.sub(r'uniform vec4 (place|texel|how);\n', '', text).replace('flat in float eye;', 'layout(location = 0) flat in float eye;')
    for binding, sampler in enumerate(('from', 'picture')):
        text = text.replace(f'uniform sampler2D {sampler};\n', f'layout(binding = {binding}) uniform sampler2D {sampler};\n')
    return text


shaders += (('bloom_vert', 'vert', changed(glsl('gl_bloom_vertex', bloom_source), ('#version 130\n', '#version 450\n'),
                                           ('uniform sampler2D small;\n', 'layout(binding = 2) uniform sampler2D small;\n'),
                                           ('flat out float eye;\n', 'layout(location = 0) flat out float eye;\n'),
                                           ('(gl_VertexID << 1) & 2, gl_VertexID & 2', '(gl_VertexIndex << 1) & 2, gl_VertexIndex & 2'))),
            ('bloom_bright_frag', 'frag', shining('gl_bloom_bright')), ('bloom_down_frag', 'frag', shining('gl_bloom_down')),
            ('bloom_up_frag', 'frag', shining('gl_bloom_up')), ('bloom_apply_frag', 'frag', shining('gl_bloom_apply')))



# Clarity, trails, sharpening by depth and bump mapping: bloom's blurring besides.
look_source = (root / 'horizon-wine/source/gl_look.h').read_text()
look_block = 'layout(push_constant) uniform settings { vec4 place; vec4 what; vec4 depths; vec4 spot; vec4 lit; };\n'
look_source = look_source.replace('    GL_AO_NEARNESS\n', macro)
for part in ('LOOK_SHARP', 'LOOK_KNOWN', 'LOOK_BUMPS'):
    text = re.search(r'#define ' + part + r' \\\n((?:.*\\\n)*.*\n)', (root / 'horizon-wine/source/look.h').read_text()).group(1)
    look_source = look_source.replace(f'    {part}\n', text.replace('\\\n', '\n'))


def looking(name, *pairs):
    text = changed(glsl(name, look_source), ('#version 130\n', '#version 450\n' + look_block), *pairs)
    text = re.sub(r'uniform vec4 \w+;\n', '', text)
    for binding, sampler in enumerate(('from', 'picture', 'before', 'depth')):
        text = text.replace(f'uniform sampler2D {sampler};\n', f'layout(binding = {binding}) uniform sampler2D {sampler};\n')
    return text


colour = ('out vec4 result;\n', 'layout(location = 0) out vec4 result;\n')
# texel is where bloom's passes have it, beside which it goes.
shaders += (('look_light_frag', 'frag', looking('gl_look_light', colour).replace('vec4 what;', 'vec4 texel;')),
            ('look_vert', 'vert', looking('gl_look_vertex', ('flat out float seen;\n', 'layout(location = 0) flat out float seen;\n'),
                                          ('(gl_VertexID << 1) & 2, gl_VertexID & 2', '(gl_VertexIndex << 1) & 2, gl_VertexIndex & 2'))),
            ('look_apply_frag', 'frag', looking('gl_look_apply', colour, ('flat in float seen;\n', 'layout(location = 0) flat in float seen;\n'))))

out = ['/* Generated by tools/make_postfx_shaders.py from horizon-wine/source/gl_postfx.h,',
       ' * whose notes say where FXAA and CMAA2 are from, gl_ao.h, gl_bloom.h and gl_look.h. */', '']
for name, stage, text in shaders:
    with tempfile.TemporaryDirectory() as scratch:
        spv, file = Path(scratch) / 'shader.spv', Path(scratch) / f'{name}.{stage}'
        file.write_text(text)
        done = subprocess.run(['glslangValidator', '-V', '-g0', '--target-env', 'vulkan1.0', '-o', str(spv), str(file)],
                              capture_output=True, text=True)
        if done.returncode:
            raise SystemExit(f'{name}:\n{done.stdout}{done.stderr}')
        data = spv.read_bytes()
    code = [int.from_bytes(data[i:i + 4], 'little') for i in range(0, len(data), 4)]
    out += [f'static const uint32_t {name}_spv[] =', '{']
    out += ['    ' + ', '.join(f'0x{word:08x}' for word in code[i:i + 8]) + ',' for i in range(0, len(code), 8)]
    out += ['};', '']
text = '\n'.join(out)
if '--check' in sys.argv:
    sys.exit(0 if header.exists() and header.read_text() == text else f'{header.relative_to(root)} is out of date')
header.write_text(text)
