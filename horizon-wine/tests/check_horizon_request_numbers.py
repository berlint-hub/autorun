#!/usr/bin/env python3
"""The Horizon server's request numbers (HORIZON_REQ_* in dlls/ntdll/unix/horizon.c)
are Wine's: each is the place of REQ_<name> in include/wine/server_protocol.h's
enum request, which is what Wine's side of a request sends. A number that
does not match sends a request to another handler, which on a console shows
as a program that misbehaves for no reason a log names. Carafe's patches add
handlers with their own numbers (attach_thread_input is 188); this holds every
one of them to the protocol."""
from pathlib import Path
import re
import sys

root = Path(sys.argv[1]).resolve() if len(sys.argv) > 1 else Path(__file__).resolve().parents[2]
protocol = (root / 'include/wine/server_protocol.h').read_text()
body = protocol[protocol.index('enum request\n'):]
body = body[:body.index('REQ_NB_REQUESTS')]
place = {name: i for i, name in enumerate(re.findall(r'\bREQ_([a-z0-9_]+),', body))}

horizon = (root / 'dlls/ntdll/unix/horizon.c').read_text()
defines = re.findall(r'^#define HORIZON_REQ_([A-Z0-9_]+) (\d+)\b', horizon, re.M)
assert len(defines) > 100, f'only {len(defines)} HORIZON_REQ_ defines found'
wrong = [(name, int(number), place.get(name.lower())) for name, number in defines
         if place.get(name.lower()) != int(number)]
assert not wrong, 'HORIZON_REQ_ numbers that are not the protocol\'s: ' + ', '.join(
    f'{name} {number} (protocol: {"none" if at is None else at})' for name, number, at in wrong)

# Every number a handler is dispatched for is defined once.
names = [name for name, _ in defines]
assert len(names) == len(set(names)), 'a HORIZON_REQ_ name is defined twice'
for name in names:
    assert f'case HORIZON_REQ_{name}:' in horizon, f'HORIZON_REQ_{name} is defined but never dispatched'

print(f'Horizon server: {len(defines)} request numbers, each the place of its request in Wine\'s protocol, '
      'each dispatched')
