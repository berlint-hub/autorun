#!/usr/bin/env python3
"""The card is not asked for anything while horizon.c holds
horizon_server_objects_mutex. Every wait, event, window and message call of a
program takes that lock, and a request to the card lasts from a tenth of a
millisecond to a few hundred: DiRT set the length of a file every few seconds,
which took 10 ms under the lock, and the frame that ran into it was the slowest
of them all. Files have a lock of their own (horizon_server_files_mutex,
horizon_server_use_file).

This walks through the source, not through a run: a call is taken to be made
with the lock when it stands between the lock's taking and its release, or in a
function whose name says the caller holds it (_locked)."""
from pathlib import Path
import re
import sys

root = Path(sys.argv[1]).resolve() if len(sys.argv) > 1 else Path(__file__).resolve().parents[2]
source = (root / 'dlls/ntdll/unix/horizon.c').read_text()

# What reaches the card, and what does so for its caller.
card = ('open', 'close', 'opendir', 'readdir', 'closedir', 'stat', 'fstat', 'lstat', 'statvfs', 'ftruncate', 'truncate',
        'rename', 'unlink', 'rmdir', 'mkdir', 'read', 'write', 'pread', 'pwrite', 'lseek', 'fsync', 'fopen', 'fclose',
        'fread', 'fwrite', 'fflush', 'horizon_server_end_file', 'horizon_server_rename_file', 'horizon_server_rename_over',
        'horizon_server_dir_is_empty', 'horizon_open_file_copy', 'horizon_stat_file', 'horizon_server_stat_file',
        'horizon_server_ask_again', 'horizon_server_read_exact_at',
        'horizon_server_read_pe_image_info', 'horizon_server_file_section_size', 'horizon_server_grow_file',
        'horizon_dir_entry_is_resource_fork', 'horizon_server_use_file', 'horizon_server_done_with_file')
# Known, and no program waits for them while it plays.
allowed = {
    # The session's memory, made once, when the program starts.
    'horizon_server_ensure_session_locked': {'open', 'ftruncate', 'lseek', 'write', 'close'},
    # What a helper program left open when it ended.
    'horizon_server_close_all_handles_for_pid_locked': {'horizon_server_end_file'},
    # Sockets and pipes: no file.
    'horizon_sock_accept_async_locked': {'close'},
    'horizon_sock_ioctl_create': {'close'},
    'horizon_sock_ioctl_accept': {'close'},
    # An object nothing refers to: what is left of it that no handle closed.
    'horizon_server_free_object': {'close', 'closedir'},
}
call = re.compile(r'\b(' + '|'.join(card) + r')\s*\(')
release = 'pthread_mutex_unlock( &horizon_server_objects_mutex )'
# The lock itself, or through a helper that leaves it to its caller.
helpers = ('horizon_server_objects_lock', 'horizon_server_sync_lock', 'horizon_lock_session_views')
take = re.compile(r'pthread_mutex_lock\( &horizon_server_objects_mutex \)|\b(?:' + '|'.join(helpers) + r')\(')

found, taken, checked = [], 0, 0
used = {name: set() for name in allowed}
for match in re.finditer(r'^(?:static |int |void |unsigned |const |struct )[^;{}]*?\b(\w+)\([^;{}]*\)\n\{\n(.*?)^\}', source, re.M | re.S):
    name, body = match.group(1), match.group(2)
    line = source.count('\n', 0, match.start(2)) + 1
    body = re.sub(r'/\*.*?\*/', lambda m: '\n' * m.group(0).count('\n'), body, flags=re.S)
    body = re.sub(r'"(?:[^"\\\n]|\\.)*"', '""', body)
    callers_lock = name.endswith('_locked') or name == 'horizon_server_free_object'
    held = callers_lock
    block = -1  # how far in the lock was taken
    checked += 1
    lines = body.split('\n')
    for number, text in enumerate(lines):
        indent = len(text) - len(text.lstrip())
        if take.search(text):
            if not held: block = indent
            held = True
            taken += 1
        if held:
            for c in call.finditer(text):
                if c.group(1) in allowed.get(name, ()): used[name].add(c.group(1))
                else: found.append(f'horizon.c:{line + number}: {name} calls {c.group(1)}: {text.strip()[:100]}')
        # An early way out (unlock; return) of a block further in does not end
        # what comes after it.
        if release in text and (indent <= block or
                                not any(re.match(r'\s*(return|goto|continue|break)\b', later) for later in
                                        [t for t in lines[number + 1:number + 5] if t.strip()][:2])):
            held = False
    if name not in helpers and not callers_lock and take.search(body) and release not in body:
        found.append(f'horizon.c:{line}: {name} does not release the lock')

assert taken > 100 and checked > 500, (taken, checked)
unused = {name: allowed[name] - used[name] for name in allowed if allowed[name] - used[name]}
if found or unused:
    print('\n'.join(found))
    if unused: print('allowed, but not there any more:', unused)
    sys.exit('the card is asked with the lock of all objects held')
print(f'the lock of all objects is taken {taken} times in {checked} functions, and the card is not asked meanwhile')
