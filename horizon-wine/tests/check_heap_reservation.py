#!/usr/bin/env python3
"""Run a reservation taken from the runtime's heap: horizon_heap_blocks.h and
heap_block_call from dlls/ntdll/unix/horizon.c, under virtual.c's own views.

DiRT reserves 640 MB at once. In a 32-bit address space no free range is that
large, while the kernel's 2 GB heap region was mostly unused. The kernel here is
Linux behind a svcSetMemoryPermission as strict as Horizon's: one state per call."""
from pathlib import Path
import os
import re
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
unix = root / 'dlls/ntdll/unix'
horizon = (unix / 'horizon.c').read_text()
virtual = (unix / 'virtual.c').read_text()


def function(source, marker):
    # The definition, not a declaration of the same name.
    for match in re.finditer(re.escape(marker), source):
        brace = source.index('{', match.start())
        if ';' in source[match.start():brace]:
            continue
        end, depth = brace + 1, 1
        while depth:
            depth += (source[end] == '{') - (source[end] == '}')
            end += 1
        return source[match.start():end] + '\n'
    raise SystemExit(marker + ' not found')


def line(source, pattern):
    return re.search(pattern, source, re.M | re.S).group(0) + '\n'


# Every call that can reach a block asks heap_block_call before the mappings.
for name in ('void *horizon_mmap(', 'int horizon_munmap(', 'int horizon_mprotect(', 'int horizon_protect_fex_page('):
    assert 'heap_block_call(' in function(horizon, name), name
assert 'heap_blocks_make_plain()' in function(horizon, 'void horizon_release_code_mappings(')
assert 'horizon_map_view_from_heap(' in function(virtual, 'static NTSTATUS allocate_virtual_memory(')

fixture = r'''
#include <assert.h>
#include <errno.h>
#include <malloc.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include "wine/rbtree.h"
typedef uintptr_t UINT_PTR, ULONG_PTR;
typedef size_t SIZE_T;
typedef int BOOL, NTSTATUS;
typedef unsigned char BYTE;
typedef unsigned int Result;
#define TRUE 1
#define FALSE 0
#define R_FAILED(rc) ((rc) != 0)
#define ERR(...) ((void)0)
#define TRACE(...) ((void)0)
#define FIXME(...) ((void)0)
#define VIRTUAL_DEBUG_DUMP_VIEW(view) ((void)0)
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define min(a,b) ((a)<(b)?(a):(b))
#define max(a,b) ((a)>(b)?(a):(b))
#define ROUND_ADDR(addr,mask) ((void *)((UINT_PTR)(addr) & ~(UINT_PTR)(mask)))
#define ROUND_SIZE(addr,size,mask) (((SIZE_T)(size) + ((UINT_PTR)(addr) & (mask)) + (mask)) & ~(UINT_PTR)(mask))
#define STATUS_SUCCESS 0
#define STATUS_NO_MEMORY ((NTSTATUS)0xc0000017)
#define STATUS_CONFLICTING_ADDRESSES ((NTSTATUS)0xc0000018)
#define MEM_PHYSICAL 0x400000
#define SEC_NOCACHE 0x10000000
enum { Perm_None, Perm_R, Perm_W, Perm_Rw };
#define PAGE 0x1000
#define MB ((size_t)1 << 20)
static const size_t page_size = PAGE, page_mask = PAGE - 1, host_page_size = PAGE, host_page_mask = PAGE - 1;
static void *user_space_limit = (void *)0x7fff0000;

/* The kernel's heap region, and the runtime's heap in it: first fit from the top. */
static char *heap;
static size_t heap_size = 512 * MB, spare = 384 * MB, calls;
static unsigned char state[(512 * MB) / PAGE];
static size_t used_at, used_size, refuse_page = ~(size_t)0;
static int fail_permission;

static Result svcSetMemoryPermission( void *addr, size_t size, unsigned int perm )
{
    size_t first = ((char *)addr - heap) / PAGE, count = size / PAGE, i;
    static const int prot[] = { PROT_NONE, PROT_READ, -1, PROT_READ | PROT_WRITE };

    calls++;
    assert( size && !(size % PAGE) && (char *)addr >= heap && first + count <= heap_size / PAGE );
    if (fail_permission) return 1;
    for (i = first; i < first + count; i++) if (state[i] != state[first] || i == refuse_page) return 1;
    memset( state + first, perm, count );
    assert( !mprotect( addr, size, prot[perm] ) );
    return 0;
}
static void *test_memalign( size_t align, size_t size )
{
    if (used_size || size > heap_size) return NULL;
    used_at = ((heap_size - size) & ~(align - 1));
    used_size = size;
    memset( heap + used_at, 0xcc, size );  /* what the runtime left there */
    return heap + used_at;
}
static void test_free( void *ptr )
{
    size_t i;

    if ((char *)ptr < heap || (char *)ptr >= heap + heap_size) { free( ptr ); return; }
    assert( used_size && (char *)ptr == heap + used_at );
    for (i = 0; i < used_size / PAGE; i++) assert( state[used_at / PAGE + i] == Perm_Rw );
    used_size = 0;
}
size_t wine_nx_native_heap_free_lower_bound(void) { return heap_size + spare - used_size; }
static char last_trace[256];
static void wine_nx_runtime_trace( const char *msg ) { snprintf( last_trace, sizeof(last_trace), "%s", msg ); }
static pthread_mutex_t mapping_mutex = PTHREAD_MUTEX_INITIALIZER;
#define memalign test_memalign
#define free test_free
#include "horizon_heap_blocks.h"
'''

middle = r'''
#undef free
#undef memalign
static int heap_munmap( void *addr, size_t size ) { return heap_block_call( HEAP_BLOCK_MUNMAP, addr, size, 0 ) == 1 ? 0 : -1; }
#define munmap heap_munmap
static void unmap_area( void *addr, size_t size ) { assert( !munmap( addr, size ) ); }
static void *anon_mmap_fixed( void *addr, size_t size, int prot, int flags )
{
    assert( heap_block_call( HEAP_BLOCK_MMAP, addr, size, prot ) == 1 );
    return addr;
}
static unsigned char vprots[0x80000];
static void set_page_vprot( const void *addr, size_t size, BYTE vprot )
{ memset( vprots + (size_t)addr / PAGE, vprot, size / PAGE ); }
static void set_page_vprot_bits( const void *addr, size_t size, BYTE set, BYTE clear )
{
    size_t i;
    for (i = 0; i < size / PAGE; i++) vprots[(size_t)addr / PAGE + i] = (vprots[(size_t)addr / PAGE + i] & ~clear) | set;
}
static BOOL alloc_pages_vprot( const void *addr, size_t size ) { return TRUE; }
static void clear_arm64ec_range( const void *addr, size_t size ) {}
static BOOL mmap_is_in_reserved_area( void *addr, size_t size ) { return FALSE; }
static void free_ranges_insert_view( struct file_view *view ) {}
static void free_ranges_remove_view( struct file_view *view ) {}
static void kernel_writewatch_register_range( struct file_view *view, void *base, size_t size ) {}
static int mprotect_range( void *base, size_t size, BYTE set, BYTE clear )
{ return heap_block_call( HEAP_BLOCK_MPROTECT, base, size, PROT_READ | PROT_WRITE ) == 1 ? 0 : -1; }
static struct file_view *alloc_view(void) { return calloc( 1, sizeof(struct file_view) ); }
static void free_view( struct file_view *view ) { free( view ); }
static struct range_entry horizon_low_regions[2];
static unsigned int current_view_guest_ctx_id;
static void horizon_cover_low_region( void *base, size_t size );
/* The GPU has none of this memory (check_held_ranges.py). */
static int horizon_range_lent( const void *base, size_t size ) { return 0; }
static void horizon_hold_range( void *base, size_t size ) { assert( 0 ); }
static int force_exec_prot, use_kernel_writewatch;
static unsigned int get_horizon_page_vprot( unsigned int vprot ) { return vprot; }
static int get_unix_prot( BYTE vprot )
{ return vprot & VPROT_COMMITTED ? (vprot & VPROT_WRITE ? PROT_READ | PROT_WRITE : vprot & VPROT_READ ? PROT_READ : 0) : 0; }
'''

tests = r'''
static unsigned int views(void)
{
    struct file_view *view;
    char *end = heap;
    unsigned int count = 0;

    /* Whatever happens, the whole region is covered, with nothing twice. */
    WINE_RB_FOR_EACH_ENTRY( view, &views_tree, struct file_view, entry )
    {
        assert( view->base == end );
        end += view->size;
        count++;
    }
    assert( end == heap + heap_size );
    return count;
}
static int commit( char *addr, size_t size, int prot ) { return heap_block_call( HEAP_BLOCK_MPROTECT, addr, size, prot ); }
static void zero( const char *addr, size_t size ) { while (size--) assert( !addr[size] ); }
static struct file_view *take( size_t size )
{
    struct file_view *view = NULL;

    assert( !horizon_map_view_from_heap( &view, size, 0, VPROT_READ | VPROT_WRITE, 0, 0, 0xffff ) );
    assert( view->size == size && !((UINT_PTR)view->base & 0xffff) && !(view->protect & VPROT_SYSTEM) );
    assert( strstr( last_trace, "reserved in the runtime's heap" ) );
    return view;
}

int main(void)
{
    struct file_view *view;
    char *base;
    size_t i;

    heap = mmap( (void *)0x46600000, heap_size, PROT_READ | PROT_WRITE,
                 MAP_FIXED_NOREPLACE | MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0 );
    assert( heap == (char *)0x46600000 );
    memset( state, Perm_Rw, sizeof(state) );
    wine_rb_init( &views_tree, compare_view );

    /* Where the kernel's heap is above 4 GB nothing is asked of it. */
    assert( horizon_map_view_from_heap( &view, 128 * MB, 0, 3, 0, 0, 0xffff ) == STATUS_NO_MEMORY && !used_size );
    /* No block yet: every range is the mappings' business. */
    assert( !heap_block_call( HEAP_BLOCK_MUNMAP, heap, PAGE, 0 ) );

    horizon_low_regions[1].base = heap;
    horizon_low_regions[1].end = heap + heap_size;
    assert( !create_view( &view, heap, heap_size, VPROT_SYSTEM ) );
    assert( views() == 1 );

    /* Too small to matter, watched, a placeholder, beyond a limit, too little left. */
    assert( horizon_map_view_from_heap( &view, 32 * MB, 0, 3, 0, 0, 0xffff ) == STATUS_NO_MEMORY );
    assert( horizon_map_view_from_heap( &view, 128 * MB, 0, 3 | VPROT_WRITEWATCH, 0, 0, 0xffff ) == STATUS_NO_MEMORY );
    assert( horizon_map_view_from_heap( &view, 128 * MB, 0, VPROT_PLACEHOLDER, 0, 0, 0xffff ) == STATUS_NO_MEMORY );
    assert( !calls );
    assert( horizon_map_view_from_heap( &view, 128 * MB, 0, 3, 0, 0x50000000, 0xffff ) == STATUS_NO_MEMORY );
    assert( !used_size && views() == 1 );
    spare = 0;
    assert( horizon_map_view_from_heap( &view, 256 * MB, 0, 3, 0, 0, 0xffff ) == STATUS_NO_MEMORY );
    assert( !used_size && strstr( last_trace, "too few" ) );
    spare = 384 * MB;
    fail_permission = 1;
    assert( horizon_map_view_from_heap( &view, 128 * MB, 0, 3, 0, 0, 0xffff ) == STATUS_NO_MEMORY );
    assert( !used_size && !horizon_heap_blocks && views() == 1 );
    fail_permission = 0;

    /* Reserved: inaccessible, then zero as it is committed, a page or more at a time. */
    base = (view = take( 128 * MB ))->base;
    assert( views() == 2 );
    for (i = 0; i < 128 * MB / PAGE; i++) assert( state[(base - heap) / PAGE + i] == Perm_None );
    assert( commit( base + 5 * PAGE, PAGE, PROT_READ | PROT_WRITE ) == 1 );
    zero( base + 5 * PAGE, PAGE );
    memset( base + 5 * PAGE, 1, PAGE );
    /* Across pages of several states; what was written stays. */
    assert( commit( base, 16 * PAGE, PROT_READ | PROT_WRITE ) == 1 );
    zero( base, 5 * PAGE );
    zero( base + 6 * PAGE, 10 * PAGE );
    assert( base[5 * PAGE] == 1 );
    assert( commit( base + 4 * PAGE, 4 * PAGE, PROT_READ ) == 1 && base[5 * PAGE] == 1 );
    assert( state[(base - heap) / PAGE + 4] == Perm_R && state[(base - heap) / PAGE + 8] == Perm_Rw );
    /* First committed read-only: zero all the same. Code is read, not run. */
    assert( commit( base + 32 * PAGE, PAGE, PROT_READ | PROT_EXEC ) == 1 );
    assert( state[(base - heap) / PAGE + 32] == Perm_R );
    zero( base + 32 * PAGE, PAGE );
    /* PAGE_NOACCESS and back keeps the contents; a decommit does not. */
    assert( commit( base + 5 * PAGE, PAGE, 0 ) == 1 && commit( base + 5 * PAGE, PAGE, PROT_READ | PROT_WRITE ) == 1 );
    assert( base[5 * PAGE] == 1 );
    assert( !decommit_pages( view, base + 5 * PAGE, PAGE ) );
    assert( state[(base - heap) / PAGE + 5] == Perm_None );
    assert( commit( base + 5 * PAGE, PAGE, PROT_READ | PROT_WRITE ) == 1 );
    zero( base + 5 * PAGE, PAGE );
    /* A page the kernel has lent refuses, and says so. */
    refuse_page = (base - heap) / PAGE + 5;
    assert( commit( base + 5 * PAGE, PAGE, PROT_READ ) == -1 && errno == ENOMEM );
    refuse_page = ~(size_t)0;
    /* A file is not mapped over it, nor a range that leaves it. */
    assert( heap_block_call( HEAP_BLOCK_MMAP_FILE, base, PAGE, PROT_READ ) == -1 );
    assert( commit( base - PAGE, 2 * PAGE, PROT_READ ) == -1 );
    assert( heap_block_call( HEAP_BLOCK_MUNMAP, heap, PAGE, 0 ) == 0 );
    assert( !free_pages( view, base, view->size ) );
    assert( !used_size && !horizon_heap_blocks && views() == 1 );

    /* In pieces: a hole, the start, the rest; the memory goes back with the last. */
    view = take( 128 * MB );
    base = view->base;
    assert( !free_pages( view, base + 32 * MB, 32 * MB ) );
    assert( views() == 4 && used_size );
    assert( commit( base + 32 * MB, PAGE, PROT_READ ) == -1 );
    assert( commit( base + 64 * MB, PAGE, PROT_READ | PROT_WRITE ) == 1 );
    assert( !free_pages( find_view( base, 0 ), base, 16 * MB ) );
    assert( !free_pages( find_view( base + 16 * MB, 0 ), base + 16 * MB, 16 * MB ) );
    assert( views() == 2 && used_size );
    view = find_view( base + 64 * MB, 0 );
    current_view_guest_ctx_id = 7;  /* freed as a child process ends */
    delete_view( view );
    current_view_guest_ctx_id = 0;
    assert( !used_size && views() == 1 && !find_view( heap, 0 )->guest_ctx_id );

    /* Committed as it is reserved. */
    assert( !horizon_map_view_from_heap( &view, 64 * MB, 0, VPROT_READ | VPROT_WRITE | VPROT_COMMITTED, 0, 0, 0xffff ) );
    zero( view->base, 64 * MB );
    delete_view( view );

    /* The program ends with it: the next one gets a heap it can write to. */
    view = take( 64 * MB );
    commit( view->base, PAGE, PROT_READ );
    assert( !heap_blocks_make_plain() );
    for (i = 0; i < heap_size / PAGE; i++) assert( state[i] == Perm_Rw );
    puts( "a reservation in the runtime's heap: taken, committed, decommitted, freed whole and in pieces" );
    return 0;
}
'''

vprots = ''.join(line(virtual, r'^#define ' + name + r'\s[^\n]*') for name in (
    'VPROT_READ', 'VPROT_WRITE', 'VPROT_COMMITTED', 'VPROT_WRITEWATCH', 'VPROT_ARM64EC', 'VPROT_SYSTEM',
    'VPROT_PLACEHOLDER', 'VPROT_FREE_PLACEHOLDER'))
code = '#define __SWITCH__ 1\n' + fixture + line(horizon, r'^enum heap_block_op \{.*?\};')
code += function(horizon, 'static int heap_block_call(')
code += line(horizon, r'^#define HORIZON_HEAP_BLOCK_LEAVES [^\n]*')
code += function(horizon, 'void *horizon_reserve_from_heap(')
code += vprots + line(virtual, r'^struct file_view\n\{.*?^\};') + 'struct range_entry { void *base, *end; };\n'
code += 'static struct wine_rb_tree views_tree;\n' + middle
for name in ('static int compare_view(', 'static struct file_view *find_view(', 'static struct file_view *find_view_range(',
             'static void unregister_view(', 'static void register_view(', 'static const struct range_entry *horizon_low_region(',
             'static void delete_view(', 'static NTSTATUS create_view(', 'static NTSTATUS decommit_pages(',
             'static NTSTATUS remove_pages_from_view(', 'static void horizon_cover_low_region(',
             'static NTSTATUS horizon_map_view_from_heap(', 'static NTSTATUS free_pages('):
    code += function(virtual, name)
code += tests

with tempfile.TemporaryDirectory() as directory:
    path = Path(directory) / 'heap_reservation.c'
    path.write_text(code)
    program = path.with_suffix('')
    subprocess.run([os.environ.get('WINE_NX_HOST_CC', 'cc'), '-std=gnu11', '-O1', '-Wall', '-Werror',
                    '-Wno-unused-function', '-Wno-unused-variable', '-Wno-unknown-pragmas', '-Wno-address', '-I', str(root / 'include'),
                    '-I', str(unix), str(path), '-o', str(program), '-lpthread'], check=True)
    subprocess.run([str(program)], check=True)
