#!/usr/bin/env python3
"""The settings menu's shapes (source/carafe_draw.c).

The menu over a running game is drawn on the thread that shows the game's
frames, at its swap, so the menu's rounded panels and outlines are filled a
row at a time, with only their corners worked out pixel by pixel.
tests/carafe_draw.c holds them, pixel for pixel, against the way they were
drawn before, under AddressSanitizer and UndefinedBehaviorSanitizer.
"""
from pathlib import Path
import os
import subprocess
import sys
import tempfile

root = Path(sys.argv[1]).resolve() if len(sys.argv) > 1 else Path(__file__).resolve().parents[2]
wine = root / 'horizon-wine'

with tempfile.TemporaryDirectory(prefix='carafe-draw-') as temp:
    exe = Path(temp) / 'carafe_draw'
    subprocess.run([os.environ.get('CC', 'cc'), '-std=gnu11', '-D_GNU_SOURCE', '-D__SWITCH__', '-Wall', '-Wextra',
                    '-Werror', '-g', '-O1', '-fsanitize=address,undefined', '-fno-sanitize-recover=undefined',
                    '-I', str(wine / 'source'), '-I', str(wine / 'tests/controls-shims'),
                    '-I', str(wine / 'tests/controls-shims/SDL2'), str(wine / 'tests/carafe_draw.c'),
                    str(wine / 'source/carafe_draw.c'), str(wine / 'source/carafe_text.c'), '-lpthread', '-lm',
                    '-o', str(exe)], check=True)
    run = subprocess.run([str(exe)], check=True, stdout=subprocess.PIPE)
    print(run.stdout.decode().strip())
