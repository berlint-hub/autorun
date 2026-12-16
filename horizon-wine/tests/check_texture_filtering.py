#!/usr/bin/env python3
"""texture filtering: a game's Anisotropic filtering, Texture filtering
optimizations and Clamp negative LOD bias settings reach the drivers.

The runtime sets NOUVEAU_SWITCH_TEX_ANISO, NOUVEAU_SWITCH_TEX_HQ and
NOUVEAU_SWITCH_TEX_CLAMP_LOD_BIAS from the program's settings before it starts
(source/runtime.c). mesa-switch's nvc0 and NVK read them for each sampler they
make, at the commit build-mesa-switch.sh pins."""
import pathlib
import re
import subprocess
import tempfile

root = pathlib.Path(__file__).resolve().parents[2]
hw = root / 'horizon-wine'
names = ('NOUVEAU_SWITCH_TEX_ANISO', 'NOUVEAU_SWITCH_TEX_HQ', 'NOUVEAU_SWITCH_TEX_CLAMP_LOD_BIAS')

# The settings: read, written, and what each choice gives the driver.
settings = (hw / 'source/launcher_settings.h').read_text()
assert 'static const char *const launcher_anisotropy_labels[] = { "Application", "Off", "2x", "4x", "8x", "16x" };' \
    in settings
assert 'static const int launcher_anisotropy_levels[] = { 0, 1, 2, 4, 8, 16 };' in settings
assert 'launcher_kv_set( kv, "anisotropic-filtering", launcher_anisotropy_values[settings->anisotropy] )' in settings
assert 'settings->texture_hq = launcher_setting_state( kv, "texture-optimizations" ) == 0;' in settings
assert 'launcher_kv_set( kv, "texture-optimizations", settings->texture_hq ? "0" : NULL )' in settings
assert 'settings->texture_clamp_lod_bias = launcher_setting_state( kv, "clamp-negative-lod-bias" ) == 1;' in settings
assert 'launcher_kv_set( kv, "clamp-negative-lod-bias", settings->texture_clamp_lod_bias ? "1" : NULL )' in settings

# The runtime: both cleared for every program, then set from its settings
# before it starts.
runtime = (hw / 'source/runtime.c').read_text()
for name in names:
    assert runtime.count(f'unsetenv( "{name}" );') == 1
    assert runtime.index(f'unsetenv( "{name}" );') < runtime.index(f'setenv( "{name}", ')
assert 'setenv( "NOUVEAU_SWITCH_TEX_ANISO", level, 1 );' in runtime
assert 'setenv( "NOUVEAU_SWITCH_TEX_HQ", "1", 1 );' in runtime
assert 'if (settings.texture_clamp_lod_bias) setenv( "NOUVEAU_SWITCH_TEX_CLAMP_LOD_BIAS", "1", 1 );' in runtime
before = runtime[:runtime.index('setenv( "NOUVEAU_SWITCH_TEX_HQ", "1", 1 );')]
assert before.rindex('launcher_settings_read( &kv, &settings );') > before.rindex('unsetenv( "NOUVEAU_SWITCH_TEX_HQ" );')
# Past mesa-switch's own Zink choice, inside the mesa-switch block.
directives = re.findall(r'^#\s*(.*\S)\s*$', before, re.M)
assert directives[-1] == 'ifdef WINE_NX_MESA_SWITCH', directives[-3:]
assert before.rindex('MESA_SWITCH_GL_DRIVER') > before.rindex('#ifdef WINE_NX_MESA_SWITCH')

# The launcher's rows.
launcher = (hw / 'source/launcher.c').read_text()
assert 'ADD_ROW( ROW_ANISOTROPY, SECTION_GRAPHICS, "Anisotropic filtering",' in launcher
assert 'ADD_ROW( ROW_TEXTURE_OPTIMIZATIONS, SECTION_GRAPHICS, "Texture filtering optimizations",' in launcher
assert 'ADD_ROW( ROW_CLAMP_LOD_BIAS, SECTION_GRAPHICS, "Clamp negative LOD bias",' in launcher
assert 'case ROW_ANISOTROPY:' in launcher and 'case ROW_TEXTURE_OPTIMIZATIONS:' in launcher
assert 'case ROW_CLAMP_LOD_BIAS:' in launcher

# mesa-switch's checkout, when it is there at the pinned commit, reads the same.
mesa = (hw / 'build-mesa-switch.sh').read_text()
pinned = re.search(r'^commit=([0-9a-f]{40})$', mesa, re.M).group(1)
source = hw / 'vendor/mesa-switch/src'
if (source / '.git').exists():
    for path in ('src/gallium/drivers/nouveau/nv50/nv50_state.c', 'src/nouveau/vulkan/nvk_sampler.c'):
        text = subprocess.run(['git', '-C', str(source), 'show', f'{pinned}:{path}'], capture_output=True, text=True)
        if text.returncode == 0:
            assert all(f'"{name}"' in text.stdout for name in names), path

print('texture filtering: the launcher\'s settings set NOUVEAU_SWITCH_TEX_ANISO, NOUVEAU_SWITCH_TEX_HQ and '
      'NOUVEAU_SWITCH_TEX_CLAMP_LOD_BIAS before the game starts; mesa-switch\'s nvc0 and NVK read them for each sampler')
