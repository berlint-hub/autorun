#!/usr/bin/env python3
"""The settings menu over a running game, from its buttons to its files.

tests/controls_menu.c drives the menu (source/carafe_menu.c), its settings,
its registry browser and its picture the way the runtime does, once with a
catalog of its own and once with the one that ships
(tools/make-carafe-menu.py), under the address and undefined behaviour
sanitizers. tests/carafe_text.c draws texts of several alphabets.
"""
from pathlib import Path
import os
import subprocess
import sys
import tempfile

root = Path(sys.argv[1]).resolve() if len(sys.argv) > 1 else Path(__file__).resolve().parents[2]
wine = root / 'horizon-wine'
sources = [f'carafe_{name}.c' for name in ('menu', 'settings', 'draw', 'text', 'registry', 'overlay')]
sources += ['osk.c', 'input_profile.c', 'launcher_catalog.c']

with tempfile.TemporaryDirectory() as temp:
    temp = Path(temp)
    menu, exe = temp / 'menu.txt', temp / 'controls_menu'
    subprocess.run([sys.executable, str(wine / 'tools/make-carafe-menu.py'), str(menu)], check=True)
    cc = [os.environ.get('CC', 'cc'), '-std=gnu11', '-D_GNU_SOURCE', '-D__SWITCH__', '-Wall', '-Wextra',
          '-g', '-O1', '-fsanitize=address,undefined', '-fno-sanitize-recover=undefined',
          '-I', str(wine / 'source'), '-I', str(wine / 'tests/controls-shims'),
          '-I', str(wine / 'tests/controls-shims/SDL2')]
    subprocess.run(cc + [str(wine / 'tests/carafe_text.c'), '-lpthread', '-o', str(temp / 'text')], check=True)
    subprocess.run([str(temp / 'text')], check=True, timeout=120)
    subprocess.run(cc + [str(wine / 'tests/controls_menu.c'), *(str(wine / 'source' / name) for name in sources),
                         '-lpthread', '-lm', '-o', str(exe)], check=True)
    for arguments in [], [str(menu)]:
        subprocess.run([str(exe)] + arguments, check=True, cwd=temp, timeout=120)

print('settings menu: opens, draws, changes, undoes and resets settings, and edits the registry')
