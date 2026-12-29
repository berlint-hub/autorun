#!/usr/bin/env python3
"""What the GPU wrote is made visible to the CPU without the kernel
(source/gpu_cache.c, runtime.c, CMakeLists.txt).

gpu_cache.c is built on the host with stand-ins for libnx: for the process
itself, by either of its handles, exactly the range asked for is walked and
the kernel is not entered; another process, an empty range and the setting
gpu-cache-el0=false go to the kernel, whose answer comes back as it is. The
build has the file and the wrap, without which Mesa's call would still reach
the kernel, and the runtime reads the setting before a program starts. Then
mutants of all three, each of which must fail."""
import os
import subprocess
import sys
import tempfile
from pathlib import Path

root = Path(__file__).resolve().parents[1]
source = (root / 'source' / 'gpu_cache.c').read_text(encoding='utf-8')
runtime = (root / 'source' / 'runtime.c').read_text(encoding='utf-8')
cmake = (root / 'CMakeLists.txt').read_text(encoding='utf-8')
cc = os.environ.get('CC', 'cc')

SWITCH = """#include <stddef.h>
#include <stdint.h>
typedef uint32_t Handle;
typedef uint32_t Result;
#define CUR_PROCESS_HANDLE 0xffff8001
Handle envGetOwnProcessHandle( void );
void armDCacheFlush( void *address, size_t size );
"""

HARNESS = """#include <assert.h>
#include <stdio.h>
#include <switch.h>
#define OWN 0x1234
#define OTHER 0x5678
extern int wine_nx_gpu_cache_el0;
Result __wrap_svcInvalidateProcessDataCache( Handle process, uintptr_t address, size_t size );
static unsigned int flushes, calls;
static uintptr_t at;
static size_t bytes;
static Handle of;

Handle envGetOwnProcessHandle( void ) { return OWN; }
void armDCacheFlush( void *address, size_t size ) { flushes++; at = (uintptr_t)address; bytes = size; }
Result __real_svcInvalidateProcessDataCache( Handle process, uintptr_t address, size_t size )
{
    calls++;
    of = process;
    at = address;
    bytes = size;
    return 0xca01;
}

static int walked( Handle process, uintptr_t address, size_t size )
{
    flushes = calls = 0;
    at = bytes = of = 0;
    return !__wrap_svcInvalidateProcessDataCache( process, address, size ) && flushes == 1 && !calls &&
           at == address && bytes == size;
}

static int by_kernel( Handle process, uintptr_t address, size_t size )
{
    flushes = calls = 0;
    at = bytes = of = 0;
    return __wrap_svcInvalidateProcessDataCache( process, address, size ) == 0xca01 && calls == 1 && !flushes &&
           of == process && at == address && bytes == size;
}

int main( void )
{
    assert( walked( OWN, 0x7100000080, 128 ) && walked( CUR_PROCESS_HANDLE, 0x7100000080, 1 ) );
    assert( walked( OWN, 0x81234567f0, 5u << 20 ) );
    assert( by_kernel( OTHER, 0x7100000080, 128 ) && by_kernel( 0, 0x7100000080, 128 ) );
    assert( by_kernel( OWN, 0x7100000080, 0 ) );
    wine_nx_gpu_cache_el0 = 0;
    assert( by_kernel( OWN, 0x7100000080, 128 ) && by_kernel( CUR_PROCESS_HANDLE, 0x7100000080, 128 ) );
    return 0;
}
"""


def failure(source, runtime, cmake, folder):
    """What is wrong with the three, or None."""
    folder.mkdir()
    for name, text in (('switch.h', SWITCH), ('gpu_cache.c', source), ('test.c', HARNESS)):
        (folder / name).write_text(text, encoding='utf-8')
    built = subprocess.run([cc, '-std=gnu11', '-Wall', '-Wextra', '-Werror', f'-I{folder}',
                            str(folder / 'gpu_cache.c'), str(folder / 'test.c'), '-o', str(folder / 'test')],
                           capture_output=True, text=True)
    if built.returncode:
        return built.stderr
    ran = subprocess.run([str(folder / 'test')], capture_output=True, text=True)
    if ran.returncode:
        return ran.stderr
    sources = cmake[cmake.index('add_executable(wine-nx-runtime\n'):]
    if '    source/gpu_cache.c\n' not in sources[:sources.index(')')]:
        return 'the runtime is built without gpu_cache.c'
    if '\ntarget_link_options(wine-nx-runtime PRIVATE -Wl,--wrap=svcInvalidateProcessDataCache)\n' not in cmake:
        return 'Mesa calls the kernel past the runtime'
    setting = 'wine_nx_gpu_cache_el0 = wine_nx_config_bool( &runtime_config, "gpu-cache-el0", 1 );'
    if setting not in runtime:
        return 'the setting is not read'
    return None


MUTANTS = {
    'the pseudo handle only': ('source', 'process != envGetOwnProcessHandle() && ', ''),
    'the real handle only': ('source', ' && process != CUR_PROCESS_HANDLE', ''),
    'any process': ('source', ' || (process != envGetOwnProcessHandle() && process != CUR_PROCESS_HANDLE)', ''),
    'an empty range walked': ('source', ' || !size', ''),
    'no way back': ('source', '!wine_nx_gpu_cache_el0 || ', ''),
    'nothing walked': ('source', '    armDCacheFlush( (void *)address, size );\n', '    (void)address;\n'),
    'the kernel as well': ('source', '    return 0;\n', '    return __real_svcInvalidateProcessDataCache( process, address, size );\n'),
    'off until told': ('source', 'int wine_nx_gpu_cache_el0 = 1;', 'int wine_nx_gpu_cache_el0;'),
    'not built': ('cmake', '    source/gpu_cache.c\n', ''),
    'not wrapped': ('cmake', '-Wl,--wrap=svcInvalidateProcessDataCache', ''),
    'the setting not read': ('runtime', '"gpu-cache-el0", 1 )', '"gpu-cache", 1 )'),
}


def main():
    with tempfile.TemporaryDirectory(prefix='gpu-cache.') as work:
        texts = {'source': source, 'runtime': runtime, 'cmake': cmake}
        wrong = failure(folder=Path(work) / 'now', **texts)
        if wrong:
            sys.exit('GPU cache: ' + wrong)
        for number, (name, (which, old, new)) in enumerate(MUTANTS.items()):
            if texts[which].count(old) != 1:
                sys.exit(f'GPU cache: the mutant "{name}" does not apply')
            if not failure(folder=Path(work) / str(number), **{**texts, which: texts[which].replace(old, new)}):
                sys.exit(f'GPU cache: the mutant "{name}" passes')
    print(f'GPU cache: passed ({len(MUTANTS)} mutants caught)')


if __name__ == '__main__':
    main()
