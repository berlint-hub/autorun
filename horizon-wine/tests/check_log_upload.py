#!/usr/bin/env python3
"""The logs sent to the user's private GitHub repository (source/log_upload.c),
on a computer against tests/log_server.py: what arrives, without the keys, and
that nothing goes to a repository others can read."""
import gzip
import os
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path

root = Path(__file__).resolve().parents[2]
source = root / 'horizon-wine/source'
tests = root / 'horizon-wine/tests'
HEAD, TAIL = 400000, 300000
SECRET, TOKEN = 'sixteen-letters!', 'token-of-the-logs'
KEY = 'github_pat_' + 'A1b2' * 20

with tempfile.TemporaryDirectory() as name:
    folder = Path(name)
    small = f'one\r\nkey {SECRET} and {TOKEN}\n{KEY}\nlast, without an end'
    # Its keys everywhere, so that some would lie across the chunks' ends.
    line = f'some words {SECRET} then {KEY}, more {TOKEN}.\n'
    long = ''.join(f'{i} {line}' for i in range(12000))
    solid = 'x' * 300001
    for file, text in (('small.log', small), ('long.log', long), ('solid.log', solid)):
        (folder / file).write_bytes(text.encode())
    (folder / 'got').mkdir()
    port = folder / 'port'
    server = subprocess.Popen([sys.executable, str(tests / 'log_server.py'), str(port), str(folder / 'got')])
    try:
        for _ in range(100):
            if port.exists():
                break
            time.sleep(0.1)
        program = folder / 'log_upload'
        subprocess.run([shutil.which('clang') or 'cc', '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-O1', '-g', '-D_GNU_SOURCE',
                        '-fsanitize=address,undefined', '-fno-sanitize-recover=all', f'-DLOG_UPLOAD_API="http://127.0.0.1:{port.read_text()}"',
                        '-DLOG_UPLOAD_PROTOCOLS="http"', f'-DLOG_UPLOAD_HEAD={HEAD}u', f'-DLOG_UPLOAD_TAIL={TAIL}u',
                        '-I', str(source), str(tests / 'log_upload.c'), str(source / 'log_upload.c'),
                        '-lcurl', '-lz', '-lpthread', '-o', str(program)], check=True)
        out = subprocess.run([str(program), str(folder)], check=True, stdout=subprocess.PIPE, text=True,
                             env={**os.environ, 'no_proxy': '127.0.0.1', 'NO_PROXY': '127.0.0.1',
                                  'ASAN_OPTIONS': 'detect_leaks=0'}).stdout
    finally:
        server.terminate()
        server.wait()

    def hide(text):
        return text.replace(SECRET, '*' * len(SECRET)).replace(TOKEN, '*' * len(TOKEN)).replace(KEY, 'github_pat_' + '*' * 80)

    got = folder / 'got'
    read = lambda file: gzip.decompress((got / 'logs/a' / (file + '.gz')).read_bytes()).decode()
    assert read('small.log') == hide(small)
    # A single word longer than a chunk is only cut there.
    assert read('solid.log') == solid
    sent = read('long.log')
    left_out = len(long) - HEAD - TAIL
    begin, _, end = sent.partition(f'\n[Autorun left {left_out} bytes out here]\n')
    assert left_out > 0 and hide(long).startswith(begin) and HEAD - 200 < len(begin) <= HEAD
    assert end and hide(long).endswith('\n' + end) and TAIL - 200 < len(end) <= TAIL
    # The beginning ends with a whole word, not with half a key.
    assert begin[-1] in ' \n'
    assert SECRET not in sent and TOKEN not in sent and KEY[:20] not in sent
    assert [(got / f'sizes/{i}').read_bytes() for i in range(4)] == [b'', b'a', b'ab', b'abc']
    assert (got / 'conflict/a').read_bytes() == (got / 'lost/a').read_bytes() == b'a'
    asked = (got / 'requests.txt').read_text()
    assert '"agent": "Autorun/logs"' in asked and asked.count('/contents/forbidden/a"') == 1

launcher = (source / 'launcher.c').read_text()
ui = (source / 'launcher_logs.c').read_text()
core = (source / 'log_upload.c').read_text()
cmake = (root / 'horizon-wine/CMakeLists.txt').read_text()
host = (tests / 'check-launcher-host.sh').read_text()
for file in ('log_upload.c', 'launcher_logs.c'):
    assert cmake.count(f'source/{file}') == 2 and f'"$horizon_wine/source/{file}"' in host
header = (source / 'log_upload.h').read_text()
assert '#define LOG_UPLOAD_API "https://api.github.com"\n#define LOG_UPLOAD_PROTOCOLS "https"' in header
assert 'CURLOPT_SSL_VERIFYPEER, 1L' in core and 'FOLLOWLOCATION' not in core
# The user agrees, and the repository is looked at, before the first file.
assert ui.index('if (!ui_confirm(') < ui.index('SDL_CreateThreadWithStackSize')
assert ui.index('log_upload_check( ') < ui.index('log_upload_put( ')
# launcher.txt holds the keys: it never goes along, and the token is not shown.
assert 'launcher.txt"' not in ui and '"GitHub token (blank removes)", "", token' in launcher
print(out.splitlines()[-1])
