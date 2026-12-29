#!/usr/bin/env python3
"""The settings menu's controller shortcuts (source/carafe_settings.c).

Builds the menu's catalog (tools/make-carafe-menu.py) and runs
tests/carafe_shortcuts.c in a directory of its own, where the game's keys
file and the runtime's global ones are written; then holds how the menu's
Controls tab reaches the page of shortcuts and vibration (carafe_menu.c).
"""
from pathlib import Path
import os
import subprocess
import sys
import tempfile

root = Path(sys.argv[1]).resolve() if len(sys.argv) > 1 else Path(__file__).resolve().parents[2]
wine = root / 'horizon-wine'

with tempfile.TemporaryDirectory(prefix='carafe-shortcuts-') as temp:
    temp = Path(temp)
    menu = temp / 'menu.tsv'
    subprocess.run([sys.executable, str(wine / 'tools/make-carafe-menu.py'), str(menu)], check=True)
    exe = temp / 'carafe_shortcuts'
    subprocess.run([os.environ.get('CC', 'cc'), '-std=gnu11', '-D_GNU_SOURCE', '-D__SWITCH__', '-Wall', '-Wextra',
                    '-Werror', '-g', '-O1', '-fsanitize=address,undefined', '-fno-sanitize-recover=undefined',
                    '-I', str(wine / 'source'), '-I', str(wine / 'tests/controls-shims'),
                    '-I', str(wine / 'tests/controls-shims/SDL2'), str(wine / 'tests/carafe_shortcuts.c'),
                    str(wine / 'source/input_profile.c'), '-lm', '-o', str(exe)], check=True)
    game = temp / 'game'
    game.mkdir()
    run = subprocess.run([str(exe), str(menu), str(game)], cwd=temp, check=True, stdout=subprocess.PIPE,
                         stderr=subprocess.DEVNULL, env=dict(os.environ, CONTROLS_TEST_LANGUAGE='1'))
    print(run.stdout.decode().strip())

menu_c = (wine / 'source/carafe_menu.c').read_text(encoding='utf-8')
pad = menu_c[menu_c.index('static CarafeMenuAction pressKeys(unsigned int down) {'):]
pad = pad[:pad.index('\n}\n')]
# X on the controller's picture opens the page; B leaves it before the menu.
assert pad.index('if (g_shortcuts) {') < pad.index('return CarafeMenuBack;')
assert 'if (down & OSK_X) {\n            g_shortcuts = true;' in pad
items = menu_c[menu_c.index('static int buildItems(Item* items) {'):]
items = items[:items.index('\n}\n')]
assert '"vibration-button", "vibration-type"' in items and 'ItemShortcut, i, 0' in items
assert '"hotbar", "hotbar-show", "hotbar-opacity"' in items and 'ItemHotbar, i, 0' in items
# The controller page's strip of settings can lose its rows while it has the
# focus: the focus is put right before any button acts, so with no rows left A
# and Y go to the columns, never to strip[] past its last row.
press = menu_c[menu_c.index('static void pressPad(unsigned int down) {'):]
press = press[:press.index('\n}\n')]
clamp = press.index('if (g_pad_focus < STRIP_MAX && g_pad_focus >= strips) {')
assert clamp < press.index('if (g_pad_focus < STRIP_MAX) {') < press.index('stepSetting(strip[g_pad_focus], 1)')
# Every language has the page's texts.
strings = menu_c[menu_c.index('static const Strings STRINGS[] = {'):menu_c.index('_Static_assert(sizeof(STRINGS)')]
assert strings.count('%d",') >= 15 and strings.count('↑ ↑') == 15
print('Carafe menu: the Controls tab opens its shortcuts and vibration with X, in fifteen languages')
