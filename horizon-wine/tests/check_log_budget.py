#!/usr/bin/env python3
"""The runtime's logs keep within a byte budget (Carafe's 0187, runtime.c
log_write_budgeted): each of autorun_runtime.log and the program's own log
takes half of CARAFE_LOG_BUDGET_BYTES, 512 MiB in all, so a verbose run cannot
fill the card. Ordinary lines stop first, with one [LOG] note saying so;
urgent lines ([EXC], [FAIL], ...) still have a tail of their own after that,
and the closing lines ([EXIT], [LIFECYCLE] final and verdict) one more, each
written once there. Before the budget is spent every [EXIT] line is written,
so that the log shows each step of the way out. The functions run here as the runtime has them, with a budget of
2 MiB, so one sink is 1 MiB."""
from pathlib import Path
import os
import re
import subprocess
import sys
import tempfile

root = Path(sys.argv[1]).resolve() if len(sys.argv) > 1 else Path(__file__).resolve().parents[2]
runtime = (root / 'horizon-wine/source/runtime.c').read_text()


def function(name):
    start = re.search(r'^static int ' + name + r'\(', runtime, re.M).start()
    pos, depth = runtime.index('{', start) + 1, 1
    while depth:
        depth += (runtime[pos] == '{') - (runtime[pos] == '}')
        pos += 1
    return runtime[start:pos] + '\n'


defines = re.findall(r'^#define CARAFE_LOG_(?:SINK_BYTES|URGENT_TAIL|FINAL_TAIL) .*$', runtime, re.M)
assert len(defines) == 3, defines
assert '#define CARAFE_LOG_BUDGET_BYTES (512ull * 1024 * 1024)' in runtime

harness = r'''
#include <assert.h>
#include <stdio.h>
#include <string.h>
#define CARAFE_LOG_BUDGET_BYTES (2ull * 1024 * 1024)
''' + '\n'.join(defines) + '\n' + function('log_line_is_urgent') + function('log_line_is_final') + \
    function('log_write_budgeted') + r'''
static unsigned long long used;
static int noted;
static unsigned int final_seen;

static int put( FILE *file, const char *line )
{
    int priority = log_line_is_final( line ) ? log_line_is_final( line ) : log_line_is_urgent( line );
    return log_write_budgeted( file, &used, &noted, &final_seen, priority, line, strlen( line ) );
}

int main( int argc, char **argv )
{
    char line[1024];
    FILE *file = argc > 1 ? fopen( argv[1], "wb" ) : NULL;
    unsigned long long ordinary_stop, urgent_stop;
    int i;

    assert( file );
    memset( line, 'x', sizeof(line) - 2 );
    line[sizeof(line) - 2] = '\n';
    line[sizeof(line) - 1] = 0;
    memcpy( line, "[PROGRESS] ", 11 );
    /* Every step of the way out while the log has room, not only the first. */
    assert( put( file, "[EXIT] ending the graphics library's worker threads\n" ) );
    assert( put( file, "[EXIT] starting this program again for the launcher\n" ) );
    /* Ordinary lines until they no longer fit: the urgent and final tails stay free. */
    for (i = 0; put( file, line ); i++) assert( i < 4096 );
    ordinary_stop = used;
    assert( ordinary_stop <= CARAFE_LOG_SINK_BYTES - CARAFE_LOG_FINAL_TAIL - CARAFE_LOG_URGENT_TAIL );
    assert( ordinary_stop + sizeof(line) > CARAFE_LOG_SINK_BYTES - CARAFE_LOG_FINAL_TAIL - CARAFE_LOG_URGENT_TAIL );
    assert( noted );   /* the [LOG] note went in once */
    assert( !put( file, line ) && noted );
    /* Urgent lines go on into their tail. */
    memcpy( line, "[EXC] fault ", 12 );
    for (i = 0; put( file, line ); i++) assert( i < 4096 );
    urgent_stop = used;
    assert( urgent_stop > ordinary_stop + CARAFE_LOG_URGENT_TAIL / 2 );
    assert( urgent_stop <= CARAFE_LOG_SINK_BYTES - CARAFE_LOG_FINAL_TAIL );
    /* The closing lines still fit, each once. */
    assert( put( file, "[EXIT] NtTerminateProcess(self) exit_code=0x00000000\n" ) );
    assert( !put( file, "[EXIT] a second one\n" ) );
    assert( put( file, "[LIFECYCLE] final tid=4\n" ) );
    assert( put( file, "[LIFECYCLE] verdict=PASS\n" ) );
    assert( used <= CARAFE_LOG_SINK_BYTES );
    fclose( file );
    printf( "%llu %llu %llu\n", ordinary_stop, urgent_stop, used );
    return 0;
}
'''
with tempfile.TemporaryDirectory(prefix='log-budget-') as temp:
    source, exe, log = Path(temp) / 'budget.c', Path(temp) / 'budget', Path(temp) / 'run.log'
    source.write_text(harness)
    subprocess.run(['cc', '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function',
                    '-fsanitize=address,undefined', str(source), '-o', str(exe)], check=True)
    result = subprocess.run([str(exe), str(log)], check=True, capture_output=True, text=True).stdout.split()
    text = log.read_text()
    assert text.count('[LOG] the log reached its 1 MiB budget; only terminal lines follow') == 1
    assert text.rstrip().endswith('[LIFECYCLE] verdict=PASS')
    assert os.path.getsize(log) == int(result[2])

# Both sinks go through it, and nothing else writes to them.
for sink in ('log_file, &log_file_bytes', 'game_log_file, &game_log_bytes'):
    assert f'log_write_budgeted( {sink}' in runtime, sink
assert not re.search(r'\b(?:fputs|fprintf|vfprintf|fputc)\([^;]*\b(?:game_)?log_file\b', runtime)
print(f'logs: a byte budget per sink; ordinary lines stop at {int(result[0]) >> 10} KB of 1024 with one [LOG] note, '
      f'urgent ones at {int(result[1]) >> 10} KB, the closing lines once each after that')
