#!/usr/bin/env python3
"""The GPU takes frame generation's pictures before the program's work
(source/gpu_priority.c, runtime.c, CMakeLists.txt).

gpu_priority.c is built on the host with stand-ins for libnx. A channel that is
handed frame generation's own work gets the high priority once, before the
eighth of them in a row is handed over; one the program's work goes through
never does, also when a thread of frame generation's hands it over now and
then; and one that takes the number of another that was closed is told apart
anew. framegen-gpu-priority=false leaves them all as they are, and a refusal
is said in the log and changes nothing. Every call reaches libnx, whose answer
comes back as it is. The build has the file next to framegen.c and both wraps,
and the runtime reads the setting. Then mutants of all three, each of which
must fail. That framegen.c marks what is its own is in tests/framegen.c."""
import os
import subprocess
import sys
import tempfile
from pathlib import Path

root = Path(__file__).resolve().parents[1]
source = (root / 'source' / 'gpu_priority.c').read_text(encoding='utf-8')
runtime = (root / 'source' / 'runtime.c').read_text(encoding='utf-8')
cmake = (root / 'CMakeLists.txt').read_text(encoding='utf-8')
cc = os.environ.get('CC', 'cc')

SWITCH = """#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
typedef uint32_t u32;
typedef uint32_t Result;
typedef struct { pthread_mutex_t mutex; } Mutex;    /* all zeros, as libnx's */
#define mutexLock( lock )   pthread_mutex_lock( &(lock)->mutex )
#define mutexUnlock( lock ) pthread_mutex_unlock( &(lock)->mutex )
#define R_SUCCEEDED( res )  ((res) == 0)
typedef enum { NvChannelPriority_Low = 50, NvChannelPriority_Medium = 100, NvChannelPriority_High = 150 } NvChannelPriority;
typedef struct { u32 fd; bool has_init; } NvChannel;
typedef struct { NvChannel base; u32 kicks; } NvGpuChannel;
Result nvChannelSetPriority( NvChannel *channel, NvChannelPriority priority );
"""

HARNESS = """#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <switch.h>
extern int wine_nx_framegen_gpu_priority;
Result __wrap_nvGpuChannelKickoff( NvGpuChannel *channel );
void __wrap_nvGpuChannelClose( NvGpuChannel *channel );

static __thread int own;
static unsigned int asked, closed, lines, before;
static u32 whose;
static Result answer;
static char said[256];

int wine_nx_framegen_own_work( void ) { return own; }
void wine_nx_runtime_trace( const char *line ) { lines++; snprintf( said, sizeof(said), "%s", line ); }
Result nvChannelSetPriority( NvChannel *channel, NvChannelPriority priority )
{
    assert( priority == NvChannelPriority_High );
    asked++;
    whose = channel->fd;
    before = ((NvGpuChannel *)channel)->kicks;
    return answer;
}
Result __real_nvGpuChannelKickoff( NvGpuChannel *channel ) { channel->kicks++; return 0x100 + channel->base.fd; }
void __real_nvGpuChannelClose( NvGpuChannel *channel ) { closed++; channel->base.has_init = false; }

static NvGpuChannel made( u32 fd )
{
    NvGpuChannel channel = { { fd, true }, 0 };
    return channel;
}

static void hand( NvGpuChannel *channel, int its_own, unsigned int times )
{
    const u32 had = channel->kicks;

    own = its_own;
    for (unsigned int i = 0; i < times; i++) assert( __wrap_nvGpuChannelKickoff( channel ) == 0x100 + channel->base.fd );
    assert( channel->kicks == had + times );
    own = 0;
}

static void *program( void *arg )
{
    hand( arg, 0, 200000 );
    return NULL;
}

int main( void )
{
    NvGpuChannel game = made( 5 ), pictures = made( 7 ), search = made( 9 ), late, others[12];
    pthread_t thread;
    unsigned int i;

    /* The program's, then both, one after the other. */
    hand( &game, 0, 50 );
    hand( &pictures, 0, 1 );
    hand( &pictures, 1, 7 );
    assert( !asked && !lines );
    hand( &game, 0, 3 );
    hand( &pictures, 1, 1 );
    assert( asked == 1 && whose == 7 && before == 8 && lines == 1 );
    assert( strstr( said, "before the program's work" ) && strstr( said, "channel 7 " ) && strlen( said ) < 159 );
    hand( &pictures, 1, 1000 );
    hand( &pictures, 0, 1 );
    hand( &pictures, 1, 1000 );
    assert( asked == 1 && lines == 1 );
    /* Handed over by the other's thread now and then. */
    for (i = 0; i < 1000; i++) { hand( &game, 1, i % 8 ); hand( &game, 0, 1 ); }
    assert( asked == 1 );
    /* A second of its own; and a program that never stops. */
    pthread_create( &thread, NULL, program, &game );
    hand( &search, 1, 7 );
    hand( &search, 0, 1 );
    hand( &search, 1, 7 );
    assert( asked == 1 );
    hand( &search, 1, 1 );
    assert( asked == 2 && whose == 9 );
    pthread_join( thread, NULL );
    /* However many the program has, they take nobody's place. */
    for (i = 0; i < 12; i++) { others[i] = made( 40 + i ); hand( &others[i], 0, 2 ); }
    late = made( 11 );
    hand( &late, 1, 8 );
    assert( asked == 3 && whose == 11 );
    __wrap_nvGpuChannelClose( &late );
    for (i = 0; i < 12; i++) __wrap_nvGpuChannelClose( &others[i] );
    asked = lines = 2;
    closed = 0;
    /* Closed, and its number is another's. */
    __wrap_nvGpuChannelClose( &pictures );
    __wrap_nvGpuChannelClose( &pictures );
    assert( closed == 2 );
    late = pictures;
    pictures = made( 7 );
    hand( &pictures, 0, 100 );
    assert( asked == 2 );
    hand( &pictures, 1, 8 );
    assert( asked == 3 && whose == 7 );
    __wrap_nvGpuChannelClose( &late );
    hand( &pictures, 1, 100 );
    hand( &search, 1, 100 );
    assert( asked == 3 && closed == 3 );
    /* The program's, closed with no priority to forget. */
    __wrap_nvGpuChannelClose( &game );
    assert( closed == 4 );
    /* Refused: said, and nothing else. */
    __wrap_nvGpuChannelClose( &pictures );
    pictures = made( 7 );
    answer = 0x2a59;
    hand( &pictures, 1, 100 );
    assert( asked == 4 && lines == 4 && strstr( said, "refused, 0x2a59" ) && strlen( said ) < 159 );
    answer = 0;
    /* More of them than there is room for are left as they are, until one goes. */
    for (i = 0; i < 12; i++) { others[i] = made( 20 + i ); hand( &others[i], 1, 20 ); }
    assert( asked == 10 );
    __wrap_nvGpuChannelClose( &others[0] );
    hand( &others[11], 1, 20 );
    assert( asked == 11 && whose == 31 );
    for (i = 1; i < 12; i++) { hand( &others[i], 0, 1 ); hand( &others[i], 1, 7 ); }
    assert( asked == 11 );
    for (i = 1; i < 12; i++) __wrap_nvGpuChannelClose( &others[i] );
    /* Off. */
    wine_nx_framegen_gpu_priority = 0;
    pictures = made( 50 );
    hand( &pictures, 1, 100 );
    assert( asked == 11 );
    return 0;
}
"""


def failure(source, runtime, cmake, folder):
    """What is wrong with the three, or None."""
    folder.mkdir()
    for name, text in (('switch.h', SWITCH), ('gpu_priority.c', source), ('test.c', HARNESS)):
        (folder / name).write_text(text, encoding='utf-8')
    built = subprocess.run([cc, '-std=gnu11', '-O1', '-Wall', '-Wextra', '-Werror', '-pthread', f'-I{folder}',
                            str(folder / 'gpu_priority.c'), str(folder / 'test.c'), '-o', str(folder / 'test')],
                           capture_output=True, text=True)
    if built.returncode:
        return built.stderr
    try:
        ran = subprocess.run([str(folder / 'test')], capture_output=True, text=True, timeout=60)
    except subprocess.TimeoutExpired:
        return 'it does not end'
    if ran.returncode:
        return ran.stderr
    mesa = cmake[cmake.index('    # Frame generation for Vulkan and Direct3D over it (source/framegen.c)'):]
    mesa = mesa[:mesa.index('\nendif()')]
    if '    target_sources(wine-nx-runtime PRIVATE source/gpu_priority.c)\n' not in mesa:
        return 'the runtime is built without gpu_priority.c'
    if ('    target_link_options(wine-nx-runtime PRIVATE -Wl,--wrap=nvGpuChannelKickoff -Wl,--wrap=nvGpuChannelClose)\n'
            not in mesa):
        return 'Mesa hands its work over past the runtime'
    setting = 'wine_nx_framegen_gpu_priority = wine_nx_config_bool( &runtime_config, "framegen-gpu-priority", 1 );'
    if setting not in runtime:
        return 'the setting is not read'
    return None


MUTANTS = {
    'the first time': ('source', '#define OWN_IN_A_ROW 8', '#define OWN_IN_A_ROW 1'),
    'late': ('source', '#define OWN_IN_A_ROW 8', '#define OWN_IN_A_ROW 9'),
    'not in a row': ('source', 'channels[i].row + 1 : 0;', 'channels[i].row + 1 : channels[i].row;'),
    'the program\'s': ('source', 'own ? channels[i].row + 1 : 0', 'own ? 0 : channels[i].row + 1'),
    'every time': ('source', ' && channels[i].row < OWN_IN_A_ROW)', ')'),
    'any channel\'s count': ('source', 'channels[i].fd != fd; i++', 'channels[i].fd == fd; i++'),
    'no end of them': ('source', ' && count < CHANNELS)', ')'),
    'a channel of the program\'s kept': ('source', 'if (i == count && own && count < CHANNELS)',
                                         'if (i == count && count < CHANNELS)'),
    'the medium one': ('source', 'NvChannelPriority_High );', 'NvChannelPriority_Medium );'),
    'not handed over': ('source', '    return __real_nvGpuChannelKickoff( channel );\n', '    return 0;\n'),
    'closed and kept': ('source', '            channels[i] = channels[count - 1];\n', ''),
    'closed, the count kept': ('source', '            __atomic_store_n( &count, count - 1, __ATOMIC_RELAXED );\n', ''),
    'not closed': ('source', '    __real_nvGpuChannelClose( channel );\n', ''),
    'closed twice, another goes': ('source', 'if (channel->base.has_init && ', 'if ('),
    'refused and not said': ('source', 'if (R_SUCCEEDED( res ))', 'if (R_SUCCEEDED( res ) || res)'),
    'no way back': ('source', 'if (wine_nx_framegen_gpu_priority && ', 'if ('),
    'off until told': ('source', 'int wine_nx_framegen_gpu_priority = 1;', 'int wine_nx_framegen_gpu_priority;'),
    'not built': ('cmake', '    target_sources(wine-nx-runtime PRIVATE source/gpu_priority.c)\n', ''),
    'not wrapped': ('cmake', '-Wl,--wrap=nvGpuChannelKickoff ', ''),
    'the close not wrapped': ('cmake', ' -Wl,--wrap=nvGpuChannelClose', ''),
    'the setting not read': ('runtime', '"framegen-gpu-priority", 1 )', '"gpu-priority", 1 )'),
}


def main():
    with tempfile.TemporaryDirectory(prefix='gpu-priority.') as work:
        texts = {'source': source, 'runtime': runtime, 'cmake': cmake}
        wrong = failure(folder=Path(work) / 'now', **texts)
        if wrong:
            sys.exit('GPU priority: ' + wrong)
        for number, (name, (which, old, new)) in enumerate(MUTANTS.items()):
            if texts[which].count(old) != 1:
                sys.exit(f'GPU priority: the mutant "{name}" does not apply')
            if not failure(folder=Path(work) / str(number), **{**texts, which: texts[which].replace(old, new)}):
                sys.exit(f'GPU priority: the mutant "{name}" passes')
    print(f'GPU priority: passed ({len(MUTANTS)} mutants caught)')


if __name__ == '__main__':
    main()
