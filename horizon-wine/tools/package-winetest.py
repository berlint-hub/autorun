#!/usr/bin/env python3
"""Prepare an isolated Switch runtime in CI, or re-root its finished ZIP."""
import argparse
from copy import copy
from pathlib import Path
import re
import subprocess
from zipfile import ZipFile

ROOT = Path(__file__).resolve().parents[2]
CARD = 'switch/wine/'
TEST = 'switch/winetest/'


def test_paths(data):
    data = re.sub(rb'sdmc:/switch/wine(?![\w-])', b'sdmc:/switch/winetest', data)
    return re.sub(rb'(Z:(?:\\\\|\\)switch(?:\\\\|\\))wine(?![\w-])', rb'\g<1>winetest', data)


def prepare():
    # Only code compiled for the runtime. Keep remote repository paths, host
    # fixtures, and the normal packaging layout unchanged.
    paths = subprocess.check_output(['git', 'ls-files', '-z', '--', 'dlls',
                                     'horizon-wine/source', 'horizon-wine/hbl'], cwd=ROOT)
    for name in paths.decode().split('\0'):
        path = ROOT / name
        if path.suffix not in ('.c', '.cpp', '.h', '.S'):
            continue
        data = path.read_bytes()
        changed = test_paths(data)
        if path.name == 'launcher.c':
            for old, new in (
                (b'    if (!l->options->install_forwarder) return;\n    if (!launcher_kv_get_int',
                 b'    return; /* Winetest must not offer boot setup. */\n    if (!launcher_kv_get_int'),
                (b'rows[SET_SETUP].adjustable = 0;', b'rows[SET_SETUP].adjustable = 0;\n        rows[SET_SETUP].disabled = 1;'),
                (b'"Check for update"', b'"Check for test update"'),
                (b'Official Autorun releases, changelog and installation.', b'Winetest prereleases only.'),
            ):
                if changed.count(old) != 1:
                    raise ValueError(f'Could not disable production setup/update: {old!r}')
                changed = changed.replace(old, new)
        if path.name == 'runtime.c':
            old = b'        *step = "checking the Autorun forwarder";'
            if changed.count(old) != 1:
                raise ValueError('Could not disable handoff to the production forwarder')
            changed = changed.replace(old,
                b'        *step = "winetest requires the 32-bit, no alias game forwarder";\n'
                b'        return MAKERESULT( Module_Libnx, LibnxError_BadInput );')
        if path.name in ('autorun_install.c', 'autorun_update.c', 'launcher.c'):
            changed = b'#define WINE_NX_TEST_CHANNEL 1\n' + changed
        if changed != data:
            path.write_bytes(changed)


def package(source, output):
    with ZipFile(source) as normal:
        runtime = normal.read(CARD + 'wine-nx-runtime.nro')
        if b'sdmc:/switch/winetest' not in runtime:
            raise ValueError('Runtime was not built with the winetest root')
        with ZipFile(output, 'w') as test:
            for item in normal.infolist():
                if not item.filename.startswith(CARD):
                    continue
                relative = item.filename.removeprefix(CARD)
                if '..' in relative.split('/') or relative.startswith('/') or '\\' in relative:
                    raise ValueError(f'Unexpected archive path: {item.filename}')
                payload = normal.read(item)
                item = copy(item)
                item.filename = TEST + relative
                if relative.endswith(('.txt', '.ini', '.json')):
                    payload = test_paths(payload)
                test.writestr(item, payload)
    with ZipFile(output) as test:
        if test.testzip() is not None:
            raise ValueError('Winetest archive failed CRC verification')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--prepare', action='store_true')
    parser.add_argument('archives', nargs='*', type=Path)
    args = parser.parse_args()
    if args.prepare and not args.archives:
        prepare()
    elif not args.prepare and len(args.archives) == 2:
        package(*args.archives)
    else:
        parser.error('pass --prepare or SOURCE.zip OUTPUT.zip')
