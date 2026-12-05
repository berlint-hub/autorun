#!/usr/bin/env python3
"""texture filtering: a game's Anisotropic filtering and Texture filtering
optimizations settings reach the drivers.

The runtime sets NOUVEAU_SWITCH_TEX_ANISO and NOUVEAU_SWITCH_TEX_HQ from the
program's settings before it starts (source/runtime.c). mesa-switch's nvc0 and
NVK read them for each sampler they make, at the commit build-mesa-switch.sh
pins, and nxvk-patches/0006 has nxvk's NVK read the same two."""
import pathlib
import re
import subprocess
import tempfile

root = pathlib.Path(__file__).resolve().parents[2]
hw = root / 'horizon-wine'
names = ('NOUVEAU_SWITCH_TEX_ANISO', 'NOUVEAU_SWITCH_TEX_HQ')

# The settings: read, written, and what each choice gives the driver.
settings = (hw / 'source/launcher_settings.h').read_text()
assert 'static const char *const launcher_anisotropy_labels[] = { "Application", "Off", "2x", "4x", "8x", "16x" };' \
    in settings
assert 'static const int launcher_anisotropy_levels[] = { 0, 1, 2, 4, 8, 16 };' in settings
assert 'launcher_kv_set( kv, "anisotropic-filtering", launcher_anisotropy_values[settings->anisotropy] )' in settings
assert 'settings->texture_hq = launcher_setting_state( kv, "texture-optimizations" ) == 0;' in settings
assert 'launcher_kv_set( kv, "texture-optimizations", settings->texture_hq ? "0" : NULL )' in settings

# The runtime: both cleared for every program, then set from its settings
# before it starts, in mesa-switch's runtime and nxvk's alike.
runtime = (hw / 'source/runtime.c').read_text()
for name in names:
    assert runtime.count(f'unsetenv( "{name}" );') == 1
    assert runtime.index(f'unsetenv( "{name}" );') < runtime.index(f'setenv( "{name}", ')
assert 'setenv( "NOUVEAU_SWITCH_TEX_ANISO", level, 1 );' in runtime
assert 'setenv( "NOUVEAU_SWITCH_TEX_HQ", "1", 1 );' in runtime
before = runtime[:runtime.index('setenv( "NOUVEAU_SWITCH_TEX_HQ", "1", 1 );')]
assert before.rindex('launcher_settings_read( &kv, &settings );') > before.rindex('unsetenv( "NOUVEAU_SWITCH_TEX_HQ" );')
# Past mesa-switch's own Zink choice (#ifndef WINE_NX_NXVK ... #endif), in
# what both runtimes build.
directives = re.findall(r'^#\s*(.*\S)\s*$', before, re.M)
assert directives[-3:] == ['ifdef WINE_NX_MESA_SWITCH', 'ifndef WINE_NX_NXVK', 'endif'], directives[-3:]

# The launcher's rows.
launcher = (hw / 'source/launcher.c').read_text()
assert 'ADD_ROW( ROW_ANISOTROPY, SECTION_GRAPHICS, "Anisotropic filtering",' in launcher
assert 'ADD_ROW( ROW_TEXTURE_OPTIMIZATIONS, SECTION_GRAPHICS, "Texture filtering optimizations",' in launcher
assert 'case ROW_ANISOTROPY:' in launcher and 'case ROW_TEXTURE_OPTIMIZATIONS:' in launcher

# nxvk's patch: only NVK's sampler, reading both names for each sampler.
patch = (hw / 'nxvk-patches/0006-nvk-texture-filtering.patch').read_text()
assert re.findall(r'^\+\+\+ b/(\S+)', patch, re.M) == ['src/nouveau/vulkan/nvk_sampler.c']
added = '\n'.join(line[1:] for line in patch.splitlines() if line.startswith('+') and not line.startswith('+++'))
assert 'return debug_get_num_option("NOUVEAU_SWITCH_TEX_ANISO", 0);' in added
assert 'return debug_get_bool_option("NOUVEAU_SWITCH_TEX_HQ", false);' in added
assert 'DEBUG_GET_ONCE' not in added  # read for each sampler: the runtime sets them late
assert 'vk_to_9097_trilin_opt(max_anisotropy)' in added and 'if (!switch_tex_hq()) {' in added

# The patch applies to the pinned commit's file when the checkout is there.
build = (hw / 'build-nxvk.sh').read_text()
commit = re.search(r'^commit=([0-9a-f]{40})$', build, re.M).group(1)
nxvk = hw / 'vendor/nxvk'
if (nxvk / '.git').exists():
    original = subprocess.run(['git', '-C', str(nxvk), 'show', f'{commit}:src/nouveau/vulkan/nvk_sampler.c'],
                              capture_output=True, text=True)
    if original.returncode == 0:
        with tempfile.TemporaryDirectory() as directory:
            path = pathlib.Path(directory)
            (path / 'src/nouveau/vulkan').mkdir(parents=True)
            (path / 'src/nouveau/vulkan/nvk_sampler.c').write_text(original.stdout)
            subprocess.run(['git', 'apply', '--check', str(hw / 'nxvk-patches/0006-nvk-texture-filtering.patch')],
                           cwd=path, check=True)

# mesa-switch's checkout, when it is there at the pinned commit, reads the same.
mesa = (hw / 'build-mesa-switch.sh').read_text()
pinned = re.search(r'^commit=([0-9a-f]{40})$', mesa, re.M).group(1)
source = hw / 'vendor/mesa-switch/src'
if (source / '.git').exists():
    for path in ('src/gallium/drivers/nouveau/nv50/nv50_state.c', 'src/nouveau/vulkan/nvk_sampler.c'):
        text = subprocess.run(['git', '-C', str(source), 'show', f'{pinned}:{path}'], capture_output=True, text=True)
        if text.returncode == 0:
            assert all(f'"{name}"' in text.stdout for name in names), path

print('texture filtering: the launcher\'s settings set NOUVEAU_SWITCH_TEX_ANISO and NOUVEAU_SWITCH_TEX_HQ before '
      'the game starts; mesa-switch\'s nvc0 and NVK and nxvk\'s patched NVK read them for each sampler')
