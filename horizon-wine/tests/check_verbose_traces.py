#!/usr/bin/env python3
"""A verbose run's log stays a size a program can run with.

Verbose traces wrote every system call to the log, a line before it and one
after, each through the log's lock to two files on the card: Doom 3 made some
200000 in its first half minute, crawled through its start-up and showed
nothing before the player gave up. Each id is now traced for its first 16 calls
and then the 32nd, the 64th, the 128th and so on, and a call that fails (an
NTSTATUS error from ntdll's table) the same way by its failures. This checks the
dispatcher does that, runs its counting as signal_arm64.c has it over 200000
calls, and checks that a verbose run reports progress as any other does, and
that win32u's font selection from its cache is traced for the first ones only."""
import os
import pathlib
import re
import shutil
import subprocess
import tempfile

root = pathlib.Path(__file__).resolve().parents[2]
signal = (root / 'dlls/ntdll/unix/signal_arm64.c').read_text()
runtime = (root / 'horizon-wine/source/runtime.c').read_text()
font = (root / 'dlls/win32u/font.c').read_text()

# --- The dispatcher ----------------------------------------------------------
dispatch = signal[signal.index('BOOL verbose = &wine_nx_runtime_verbose && wine_nx_runtime_verbose &&'):]
dispatch = dispatch[:dispatch.index('    leave_kernel( outer );\n    end_point();')]
assert 'trace_syscall' not in dispatch
# The line before the call, for its turn only, and the line after it for the same call.
assert dispatch.count('wine_nx_runtime_trace( buf );') == 3
before = dispatch.index('if (verbose && (trace_turn = syscall_trace_turn( &wine_nx_syscalls_traced[syscall_id & 0x1fff] )))')
call = dispatch.index('result = ((syscall_func_8)handler)(')
after = dispatch.index('    if (trace_turn)\n')
failed = dispatch.index('else if (verbose && !table_idx && NT_ERROR( (NTSTATUS)result ) &&\n'
                        '             (trace_turn = syscall_trace_turn( &wine_nx_syscalls_failed[syscall_id & 0x1fff] )))')
assert before < call < after < failed
# winebox64's reads of each call's arguments stay out of it, and so does NtUserGetMessage's idle polling.
assert "if ((void *)handler == (void *)NtReadVirtualMemory) verbose = FALSE;" in dispatch
assert '!(table_idx == 1 && func_idx == 1051); /* NtUserGetMessage idle polling */' in dispatch
assert 'static unsigned int wine_nx_syscalls_traced[0x2000], wine_nx_syscalls_failed[0x2000];' in signal

turn = signal[signal.index('static inline unsigned int syscall_trace_turn('):]
turn = turn[:turn.index('\n}\n') + 3]
source = r'''
#include <assert.h>
#include <stdio.h>
''' + turn + r'''
int main( void )
{
    static unsigned int counts[0x2000];
    unsigned int i, traced = 0, first = 0;

    /* Doom 3's start-up: 70000 reads and 70000 seeks, 26000 of another, and a
     * few of 200 more ids. */
    for (i = 0; i < 70000; i++) traced += !!syscall_trace_turn( &counts[0x0006] );
    for (i = 0; i < 70000; i++) traced += !!syscall_trace_turn( &counts[0x0027] );
    for (i = 0; i < 26000; i++) traced += !!syscall_trace_turn( &counts[0x0031] );
    for (i = 0; i < 200 * 170; i++) traced += !!syscall_trace_turn( &counts[0x1000 + i % 200] );
    /* 16, then 32, 64, ... 65536: 28 for 70000 calls. */
    for (i = 1; i <= 70000; i++) first += i <= 16 || !(i & (i - 1));
    assert( first == 28 );
    assert( traced < 28 * 3 + 200 * 20 );
    /* The turn is the call's number, which its line says. */
    assert( syscall_trace_turn( &counts[0x1fff] ) == 1 );
    printf( "%u\n", traced );
    return 0;
}
'''
cc = os.environ.get('WINE_NX_HOST_CC') or shutil.which('clang') or 'cc'
with tempfile.TemporaryDirectory() as tmp:
    path = pathlib.Path(tmp)
    (path / 'test.c').write_text(source)
    subprocess.run([cc, '-std=gnu11', '-O1', '-Wall', '-Wextra', '-Werror', '-fsanitize=undefined',
                    str(path / 'test.c'), '-o', str(path / 'test')], check=True)
    traced = int(subprocess.run([str(path / 'test')], check=True, capture_output=True, text=True,
                                timeout=60).stdout)

# --- Progress in a verbose run, and the font cache ---------------------------
report = runtime[runtime.index('static void runtime_report_interpreter(void)\n{'):]
report = report[:report.index('\n}\n')]
assert 'if (!wine_nx_runtime_verbose)\n    {' not in report
assert report.index('"[PROGRESS] ') < report.index('    if (!wine_nx_runtime_verbose) return;\n')
cached = font[font.index('static unsigned int cached_traced;'):]
cached = cached[:cached.index('#endif')]
assert '__atomic_add_fetch( &cached_traced, 1, __ATOMIC_RELAXED ) <= 64' in cached

print(f'check_verbose_traces: {traced} of 200000 system calls traced; progress reported in verbose runs')
