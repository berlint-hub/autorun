#!/usr/bin/env python3
"""A build has the Mesa it is meant to have, and its log says which that is:
builds 636 and 638 were linked with the switch-dev image's, and only a warning
in the build's log told."""
from pathlib import Path
import re
import subprocess
import tempfile


root = Path(__file__).resolve().parents[2]
hw = root / 'horizon-wine'
pinned = re.search(r'^commit=([0-9a-f]{40})$', (hw / 'build-mesa-switch.sh').read_text(), re.M).group(1)
source = (hw / 'source/carafe_mesa.c').read_text()
function = source[source.index('const char* wine_nx_mesa_driver(void) {'):]
function = function[:function.index('\n}\n') + 3]


def archive_names(temp, content):
    """What cmake/mesa-driver.cmake reads from such an archive."""
    archive = temp / 'libvulkan.a'
    archive.write_bytes(content)
    script = temp / 'read.cmake'
    script.write_text(f'cmake_policy(VERSION 3.20)\ninclude({hw}/cmake/mesa-driver.cmake)\n'
                      f'wine_nx_mesa_driver({archive} {hw}/build-mesa-switch.sh)\n'
                      'message("${WINE_NX_MESA_VERSION}|${WINE_NX_MESA_COMMIT}|${WINE_NX_MESA_PINNED}")\n')
    result = subprocess.run(['cmake', '-P', str(script)], capture_output=True, text=True, check=True)
    return result.stderr.strip().split('|')


def line(temp, names):
    """What the log says of a runtime built with them."""
    program = temp / 'driver.c'
    program.write_text('#include <stdio.h>\n#include <string.h>\n' + function +
                       'int main(void) { puts(wine_nx_mesa_driver()); return 0; }\n')
    defines = [f'-D{name}="{value}"' for name, value in
               zip(('WINE_NX_MESA_VERSION', 'WINE_NX_MESA_COMMIT', 'WINE_NX_MESA_PINNED'), names)]
    subprocess.run(['cc', '-std=gnu11', '-Wall', '-Wextra', '-Werror', *defines, str(program),
                    '-o', str(temp / 'driver')], check=True)
    return subprocess.run([str(temp / 'driver')], capture_output=True, text=True, check=True).stdout.strip()


with tempfile.TemporaryDirectory(prefix='mesa-driver-') as temp:
    temp = Path(temp)
    noise = b'!<arch>\n' + bytes(range(256)) * 8 + b'Mesa %s implementation error\0Mesa is a library\0'

    ours = archive_names(temp, noise + f'Mesa 26.3.1 (git-{pinned[:10]})\0'.encode() + noise)
    assert ours == ['26.3.1', pinned[:10], pinned[:10]], ours
    said = line(temp, ours)
    assert said == f"Mesa 26.3.1 (git-{pinned[:10]}), Autorun's own: OK", said

    image = archive_names(temp, noise + b'Mesa 26.2.3 (git-d4a00ea0ab)\0')
    assert image == ['26.2.3', 'd4a00ea0ab', pinned[:10]], image
    said = line(temp, image)
    assert said.startswith("Mesa 26.2.3 (git-d4a00ea0ab), NOT Autorun's own") and 'WRONG DRIVER' in said, said

    nameless = archive_names(temp, noise)
    assert nameless == ['unknown', 'unknown', pinned[:10]], nameless
    assert 'WRONG DRIVER' in line(temp, nameless)

    # build.sh: no image's Mesa unless it was asked for.
    build = (root / 'build.sh').read_text()
    block = build[build.index('if [ -z "${WINE_NX_MESA_SWITCH_DIR:-}" ]; then'):]
    block = block[:block.index('export WINE_NX_MESA_SWITCH_DIR\n')]

    def choice(image_mesa, recipe_result):
        (temp / 'build-mesa-switch.sh').write_text(f'exit {recipe_result}\n')
        script = (f'set -eu\nunset WINE_NX_MESA_SWITCH_DIR\nstep() {{ :; }}\nhw={temp}\nimage_mesa={image_mesa}\n'
                  + block + 'echo "$WINE_NX_MESA_SWITCH_DIR"\n')
        result = subprocess.run(['sh', '-c', script], capture_output=True, text=True)
        return result.returncode, result.stdout.strip()

    assert choice(0, 0) == (0, '/work/horizon-wine/vendor/mesa-switch/pkg/lib')
    assert choice(0, 1) == (1, '')
    assert choice(1, 1) == (0, '/opt/devkitpro/portlibs/switch/lib')

# Both logs: the launcher's and a game's, right below their [BUILD].
runtime = (hw / 'source/runtime.c').read_text()
assert len(re.findall(r'log_line\( "\[DRIVER\] %s", wine_nx_mesa_driver\(\) \);', runtime)) == 2
# And an NRO that names another one is not packed.
package = (hw / 'tools/package-amd64.py').read_text()
assert "f'(git-{mesa_revision[:10]})'.encode() not in nro.read_bytes()" in package

print('mesa driver: read from the archive that is linked, named in both logs, wrong ones told apart, '
      'none taken instead of a mesa-switch that cannot be built')
