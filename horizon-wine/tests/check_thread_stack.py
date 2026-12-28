#!/usr/bin/env python3
"""A native thread whose stack Horizon refuses gets another (source/thread_stack.c)."""
from pathlib import Path
import os
import subprocess
import tempfile

wine = Path(__file__).resolve().parents[1]
harness = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef uint32_t u32, Result; typedef uint64_t u64;
typedef int Thread; typedef void (*ThreadFunc)( void * );
typedef struct { u64 addr, size; u32 type, attr, perm, ipc_refcount, device_refcount, padding; } MemoryInfo;
enum { Module_Kernel = 1, KernelError_InvalidMemoryState = 106, KernelError_InvalidMemoryRange = 110, KernelError_OutOfResource = 103 };
#define MAKERESULT(m,d) ((((m)&0x1FF)) | ((d)&0x1FFF)<<9)
#define R_SUCCEEDED(r) ((r)==0)
#define R_FAILED(r) ((r)!=0)
static int made, held, bad; static Result refusal; static char log_text[4096];
static void *take( size_t align, size_t size ) { void *p = NULL; if (posix_memalign( &p, align, size )) return NULL; held++; return p; }
static void give( void *p ) { held--; free( p ); }
static Result svcQueryMemory( MemoryInfo *info, u32 *page, u64 at ) { info->addr = at; info->size = 4096; info->device_refcount = 1; *page = 0; return 0; }
/* The first bad blocks are refused, whoever does not hold them gets them again. */
Result __real_threadCreate( Thread *t, ThreadFunc e, void *a, void *stack, size_t size, int p, int c )
{ made++; (void)t; (void)e; (void)a; (void)stack; (void)size; (void)p; (void)c; return held < bad ? refusal : 0; }
void wine_nx_runtime_trace( const char *msg ) { strcat( log_text, msg ); strcat( log_text, "\n" ); }
#define memalign take
#define free give
''' + ''.join(line for line in (wine / 'source/thread_stack.c').read_text().splitlines(True) if not line.startswith('#include')) + r'''
static Result run( int blocks, Result why, void *stack )
{
    made = held = 0; bad = blocks; refusal = why; log_text[0] = 0;
    Result rc = __wrap_threadCreate( NULL, NULL, NULL, stack, 0x800000, 0x3b, -2 );
    assert( !held );
    return rc;
}
int main( void )
{
    const Result state = MAKERESULT( Module_Kernel, KernelError_InvalidMemoryState );
    assert( !run( 0, state, NULL ) && made == 1 && !log_text[0] );
    assert( !run( 1, state, NULL ) && made == 2 && strstr( log_text, "8192 KB refused (0xd401)" ) && strstr( log_text, "made after 1 more tries" ) );
    assert( !run( 8, state, NULL ) && made == 9 );
    assert( run( 9, state, NULL ) == state && made == 9 && strstr( log_text, "not made after 8" ) );
    assert( !run( 2, MAKERESULT( Module_Kernel, KernelError_InvalidMemoryRange ), NULL ) && made == 3 );
    /* No place for a thread, and a stack of the caller's: not this one's to try again. */
    assert( run( 1, MAKERESULT( Module_Kernel, KernelError_OutOfResource ), NULL ) && made == 1 && !log_text[0] );
    assert( run( 1, state, &made ) == state && made == 1 );
    puts( "thread stack: a refused block kept aside, another tried, all given back" );
    return 0;
}
'''
with tempfile.TemporaryDirectory(prefix='thread-stack-') as temp:
    source, exe = Path(temp, 'thread_stack.c'), Path(temp, 'thread_stack')
    source.write_text(harness)
    subprocess.run([os.environ.get('CC', 'cc'), '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-Wno-address', '-g', '-O1',
                    '-fsanitize=address,undefined', str(source), '-o', str(exe)], check=True)
    print(subprocess.run([str(exe)], check=True, stdout=subprocess.PIPE).stdout.decode().strip())
cmake = (wine / 'CMakeLists.txt').read_text()
assert 'source/thread_stack.c' in cmake and '-Wl,--wrap=threadCreate' in cmake
