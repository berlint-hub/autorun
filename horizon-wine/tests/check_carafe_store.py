#!/usr/bin/env python3
"""The settings' files written behind the game (source/carafe_store.h), and the
runtime's own thread and ways out that write them."""
from pathlib import Path
import os
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
wine = root / 'horizon-wine'

for sanitizer in ('address,undefined', 'thread'):
    with tempfile.TemporaryDirectory(prefix='carafe-store-') as temp:
        temp = Path(temp)
        card = temp / 'card'
        card.mkdir()
        subprocess.run([os.environ.get('CC', 'cc'), '-std=gnu11', '-D_GNU_SOURCE', '-Wall', '-Wextra', '-Werror', '-g',
                        '-O1', '-fsanitize=' + sanitizer, str(wine / 'tests/carafe_store.c'), '-lpthread', '-o',
                        str(temp / 'store')], check=True)
        out = subprocess.run([str(temp / 'store'), str(card)], check=True, stdout=subprocess.PIPE).stdout.decode().strip()
print(out)

settings = (wine / 'source/carafe_settings.c').read_text()
# Nothing goes past it, and only the store touches the card's settings files.
assert 'fopen(' not in settings and ' remove(' not in settings and 'rename(' not in settings and ' stat(' not in settings
# The game's own controls are read from the card, so they wait for it.
tick = settings[settings.index('void carafeSettingsTick(void) {'):]
assert tick.index('carafeSettingsFlush();') < tick.index('controlsFollow();')
runtime = (wine / 'source/runtime.c').read_text()
stop = runtime[runtime.index('static void stop_log_flusher( void )'):]
stop = stop[:stop.index('\n}\n')]
assert stop.index('pthread_join( log_flusher_thread') < stop.index('carafeSettingsEnd();')
flush = (wine / 'source/home_flush.c').read_text()
assert flush.index('carafeSettingsFlush();') < flush.index('if (&wine_nx_sd_cache_flush) wine_nx_sd_cache_flush();')
print('Settings: written by the runtime\'s thread, at the program\'s end and before HOME closes it')
