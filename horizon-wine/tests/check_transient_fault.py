#!/usr/bin/env python3
"""Run the waiting out of pages the kernel takes away for a moment
(horizon_transient_page_fault in dlls/ntdll/unix/horizon.c).

An IPC call and a change of a GPU buffer's caching take heap pages out of the
page table while they work. A thread that touches one then faults, and goes on
when the page is back. An address that faults over and over without a pause is
handed on as a real fault, but the count never started again: a page a program
writes all the time, met by the window for the 257th time in an evening, was
given to the program as an access violation."""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
source = (root / 'dlls/ntdll/unix/horizon.c').read_text()
start = source.index('#define HORIZON_TRANSIENT_FAULTS ')
body = source[start:source.index('\n}\n', start) + 3]
assert 'static BOOL horizon_transient_page_fault(' in body

fixture = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef uint64_t u64; typedef uint32_t u32; typedef int BOOL; typedef u32 Result;
#define TRUE 1
#define FALSE 0
#define R_FAILED(rc) ((rc) != 0)
enum { Perm_R = 1, Perm_W = 2, Perm_Rw = 3 };
enum { MemType_Heap = 5, MemType_CodeStatic = 3 };
enum { MemAttr_IsBorrowed = 1, MemAttr_IsIpcMapped = 2, MemAttr_IsDeviceMapped = 4 };
typedef struct { u64 addr, size; u32 type, attr, perm; } MemoryInfo;
typedef struct { u32 esr; struct { u64 x; } far; } ThreadExceptionDump;

static u64 ticks;               /* nanoseconds */
static unsigned int queries, away, slept;
static MemoryInfo page = { 0x1000, 0x1000, MemType_Heap, 0, Perm_Rw };
static u64 armGetSystemTick( void ) { return ticks; }
static u64 armTicksToNs( u64 tick ) { return tick; }
static void svcSleepThread( u64 ns ) { ticks += ns; slept++; }
static Result svcQueryMemory( MemoryInfo *info, u32 *page_info, u64 addr )
{
    (void)page_info; (void)addr;
    *info = page;
    if (queries++ < away) { info->perm = 0; info->attr |= MemAttr_IsIpcMapped; }
    return 0;
}

@BODY@

#define DATA_ABORT (0x24u << 26)
#define TRANSLATION 0x07u        /* level 3 */
static BOOL gpu;
static BOOL fault( u64 address, u32 esr )
{
    ThreadExceptionDump dump = { esr, { address } };
    queries = slept = 0;
    return horizon_transient_page_fault( &dump, &gpu );
}
static BOOL touch( u64 address ) { return fault( address, DATA_ABORT | TRANSLATION | 0x40 ); }

int main( void )
{
    unsigned int i, resumed;

    /* Back already, after a while, and not within the time it may take. */
    assert( touch( 0x1000 ) && !slept && !gpu );
    away = 5;
    assert( touch( 0x1000 ) && slept == 5 );
    away = 1000;
    assert( !touch( 0x1000 ) && slept == 16 );
    away = 0;
    /* A GPU buffer is one the program may write too; it is said which. */
    page.attr = MemAttr_IsDeviceMapped;
    assert( touch( 0x2000 ) && gpu );
    page.attr = 0;

    /* Not this: another kind of fault, no address, code, a reserved page. */
    assert( !fault( 0x1000, DATA_ABORT | 0x0f ) && !queries );             /* permission */
    assert( !fault( 0x1000, (0x20u << 26) | TRANSLATION ) && !queries );   /* executing */
    assert( !fault( 0x1000, DATA_ABORT | TRANSLATION | (1u << 10) ) && !queries );
    page.type = MemType_CodeStatic;
    assert( !touch( 0x1000 ) && !slept );
    page.type = MemType_Heap; page.perm = 0;
    assert( !touch( 0x1000 ) && !slept );
    page.perm = Perm_Rw;

    /* An address that faults again at once, and for ever, is a real fault. */
    for (resumed = 0; resumed < 100000 && touch( 0x5000 ); resumed++) ticks += 2000;
    assert( resumed == HORIZON_TRANSIENT_FAULTS + 1 );
    assert( !touch( 0x5000 ) );
    assert( touch( 0x6000 ) && touch( 0x5000 ) );  /* another one in between starts it again */

    /* The same page met now and then, all evening, is not. */
    for (i = 0; i < 100000; i++)
    {
        ticks += HORIZON_TRANSIENT_FAULTS_NS;
        assert( touch( 0x5000 ) );
    }
    puts( "Pages away for a moment: waited for, GPU buffers told apart, real faults handed on at once, "
          "and one page met all evening is not one" );
    return 0;
}
'''

with tempfile.TemporaryDirectory(prefix='wine-nx-transient-') as tmp:
    path = Path(tmp) / 'test.c'
    path.write_text(fixture.replace('@BODY@', body))
    binary = path.with_suffix('')
    subprocess.run(['cc', '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined',
                    str(path), '-o', str(binary)], check=True)
    subprocess.run([str(binary)], check=True)
