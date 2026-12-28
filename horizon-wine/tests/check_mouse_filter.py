#!/usr/bin/env python3
"""Check the Horizon server's hardware mouse messages against Wine's rules: the
filter, and movements the program has not come for yet, which become one."""
from pathlib import Path
import re
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
horizon = (root / 'dlls/ntdll/unix/horizon.c').read_text()

def function(source, name):
    start = source.index(name)
    while source.index(';', start) < source.index('{', start):   # a declaration
        start = source.index(name, start + 1)
    brace = source.index('{', start)
    depth = 1
    end = brace + 1
    while depth:
        depth += (source[end] == '{') - (source[end] == '}')
        end += 1
    return source[start:end]

defines = '\n'.join(re.findall(r'^#define HORIZON_(?:WM|IMDT|RIM)_\w+ .*$', horizon, re.M))
fixture = r'''
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include "horizon_keyboard.h"
#include "horizon_mouse.h"
#define HORIZON_STATUS_SUCCESS 0
#define HORIZON_STATUS_NO_MEMORY 0xc0000017u
struct horizon_get_message_request { unsigned int get_first, get_last; };
struct horizon_user_window { unsigned int handle, tid; };
'''
def structure(name):
    start = horizon.index('\nstruct %s\n{' % name)
    return horizon[start:horizon.index('\n};\n', start) + 4] + '\n'
state = r'''
static struct horizon_input_message *horizon_input_messages;
static struct horizon_input_message **horizon_input_messages_tail = &horizon_input_messages;
static unsigned int horizon_next_input_message_id = 1;
'''
tests = r'''
static int matches(unsigned int queued, unsigned int first, unsigned int last) {
    struct horizon_get_message_request request = {first, last};
    struct horizon_input_message message = {.msg = queued};
    return horizon_server_mouse_message_matches(&request, &message);
}
static unsigned int waiting(void) {
    struct horizon_input_message **ptr;
    unsigned int count = 0;
    for (ptr = &horizon_input_messages; *ptr; ptr = &(*ptr)->next) count++;
    assert(horizon_input_messages_tail == ptr);
    return count;
}
static void merging(void) {
    enum { MOVE = 0x200, LDOWN = 0x201, WHEEL = 0x20a };
    struct horizon_user_window game = {0x10020, 4}, other = {0x10022, 4}, helper = {0x10024, 8};
    struct horizon_raw_mouse raw = {0};
    struct horizon_input_message *first, *last;
    unsigned int id;

    /* A program that comes late finds one movement, to where the mouse is. */
    for (int i = 0; i < 1000; i++) assert(!horizon_server_queue_mouse_locked(&game, MOVE, i & 1, i, 2 * i, 100 + i, i));
    assert(waiting() == 1);
    first = horizon_input_messages;
    assert(first->x == 999 && first->y == 1998 && first->time == 1099 && first->info == 999 && first->wparam == 1);
    assert(first->tid == 4 && first->win == 0x10020 && first->msg == MOVE && first->id);
    /* A button between them keeps the place it was pressed at. */
    assert(!horizon_server_queue_mouse_locked(&game, LDOWN, 1, 999, 1998, 1100, 0));
    assert(!horizon_server_queue_mouse_locked(&game, MOVE, 1, 5, 6, 1101, 0));
    assert(!horizon_server_queue_mouse_locked(&game, MOVE, 1, 7, 8, 1102, 0));
    assert(waiting() == 3 && first->x == 999 && first->next->msg == LDOWN && first->next->next->x == 7);
    /* Another window or thread has its own, and the wheel's steps are each told. */
    assert(!horizon_server_queue_mouse_locked(&helper, MOVE, 0, 1, 1, 1103, 0));
    assert(!horizon_server_queue_mouse_locked(&game, MOVE, 1, 9, 9, 1104, 0));
    assert(waiting() == 4 && first->next->next->tid == 8 && first->next->next->next->x == 9);
    assert(!horizon_server_queue_mouse_locked(&other, MOVE, 1, 10, 10, 1105, 0) && waiting() == 5);
    assert(!horizon_server_queue_mouse_locked(&game, MOVE, 1, 11, 11, 1106, 0) && waiting() == 6);
    assert(!horizon_server_queue_mouse_locked(&game, WHEEL, 120u << 16, 11, 11, 1107, 0));
    assert(!horizon_server_queue_mouse_locked(&game, WHEEL, 120u << 16, 11, 11, 1108, 0) && waiting() == 8);
    /* The thread ends, and the other's stays. */
    horizon_server_drop_thread_input_locked(4);
    assert(waiting() == 1 && horizon_input_messages->tid == 8);
    horizon_server_drop_thread_input_locked(4);
    horizon_server_drop_thread_input_locked(8);
    assert(!waiting());
    /* Raw input in between is told in full and does not keep them apart. */
    for (int i = 0; i < 3; i++) {
        raw.last_x = i;
        assert(!horizon_server_queue_raw_mouse_locked(&game, i, i, i, 0, &raw));
        assert(!horizon_server_queue_mouse_locked(&game, MOVE, 0, i, i, i, 0));
    }
    assert(waiting() == 4 && horizon_input_messages->raw_mouse && horizon_input_messages->next->next->raw_m.last_x == 2);
    last = horizon_input_messages->next->next->next;
    assert(last->msg == MOVE && last->x == 2);
    /* One the program is busy with stays as it was given out: what comes
     * meanwhile is not lost when it is accepted. */
    last->taken = 1;
    id = last->id;
    assert(!horizon_server_queue_mouse_locked(&game, MOVE, 0, 30, 30, 30, 0));
    assert(!horizon_server_queue_mouse_locked(&game, MOVE, 0, 31, 31, 31, 0));
    assert(waiting() == 5 && last->x == 2 && last->id == id && last->next->x == 31 && last->next->id != id);
    horizon_server_remove_input_message_locked(last);
    assert(waiting() == 4);
    horizon_server_drop_thread_input_locked(4);
    assert(!waiting() && !horizon_server_queue_mouse_locked(NULL, MOVE, 0, 0, 0, 0, 0) && !waiting());
}
int main(void) {
    enum { MOVE = 0x200, LDOWN = 0x201, LUP = 0x202, LDBL = 0x203, RDOWN = 0x204, RUP = 0x205, RDBL = 0x206,
           NCMOVE = 0xa0, NCLDOWN = 0xa1, NCLDBL = 0xa3, NCRDOWN = 0xa4, NCRUP = 0xa5, NCRDBL = 0xa6 };
    assert(matches(RDOWN, 0, 0) && matches(MOVE, 0, 0xffffffff));
    assert(matches(RDOWN, RDOWN, RDOWN) && matches(RDOWN, 0x200, 0x209));
    /* Hit testing can make any of them a non-client message. */
    assert(matches(RDOWN, NCRDOWN, NCRDOWN) && matches(MOVE, NCMOVE, NCMOVE) && matches(RUP, NCRUP, NCRUP));
    /* A second click in time becomes a double-click, which menu tracking then
     * removes with exactly that message as the filter. */
    assert(matches(RDOWN, RDBL, RDBL) && matches(RDOWN, NCRDBL, NCRDBL));
    assert(matches(LDOWN, LDBL, LDBL) && matches(LDOWN, NCLDBL, NCLDBL) && matches(LDOWN, NCLDOWN, NCLDOWN));
    /* Only presses turn into double-clicks. */
    assert(!matches(RUP, 0x207, 0x207) && !matches(LUP, RDOWN, RDOWN) && !matches(MOVE, LUP, LUP));
    assert(!matches(RDOWN, LDOWN, LUP) && !matches(LDOWN, RDOWN, RDBL) && !matches(RDOWN, 0x100, 0x108));
    merging();
    puts("PASS: mouse filter matches moves, clicks, non-client and double-click forms like Wine's server, and "
         "movements that wait become one");
    return 0;
}
'''
with tempfile.TemporaryDirectory(prefix='wine-nx-mouse-filter-') as temp:
    src = Path(temp) / 'test.c'
    exe = Path(temp) / 'test'
    src.write_text(fixture + defines + '\n' + structure('horizon_input_message') + state +
                   ''.join(function(horizon, name) + '\n' for name in (
                       'static struct horizon_input_message *horizon_server_take_waiting_move_locked(',
                       'static unsigned int horizon_server_queue_mouse_locked(',
                       'static unsigned int horizon_server_queue_raw_mouse_locked(',
                       'static void horizon_server_remove_input_message_locked(',
                       'static void horizon_server_drop_thread_input_locked(')) +
                   function(horizon, 'static int horizon_server_msg_in_filter(') + '\n' +
                   function(horizon, 'static int horizon_server_mouse_message_matches(') + tests)
    subprocess.run(['cc', '-g', '-Wall', '-Werror', '-Wno-unused-function', '-fsanitize=address,undefined',
                    '-I' + str(root / 'dlls/ntdll/unix'), str(src), '-o', str(exe)],
                   check=True)
    subprocess.run([str(exe)], check=True)
