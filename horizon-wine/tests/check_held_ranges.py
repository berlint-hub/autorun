#!/usr/bin/env python3
"""Memory a program frees while the GPU still has it (dlls/ntdll/unix/virtual.c
horizon_hold_range, horizon_free_held_ranges; horizon.c horizon_range_lent).
The kernel unmaps no page that is lent to a device, and ntdll used to give the
address out again all the same: every allocation placed there failed, and
Anachronox stopped with gigabytes free. The actual view code runs here over a
kernel that refuses the same: such a range is kept apart, not visible to the
program, and handed back once the GPU lets go."""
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


def line(pattern):
    return re.search(pattern, virtual, re.M | re.S).group(0) + '\n'


# Every allocation of the program's asks for what the GPU has let go of, first
# now and then, and at once when there is no room; and what is held is not the
# program's to free a second time.
allocate = function(virtual, 'static NTSTATUS allocate_virtual_memory(')
assert allocate.index('horizon_free_held_ranges( FALSE )') < allocate.index('map_view( &view')
assert re.search(r'STATUS_CONFLICTING_ADDRESSES\) && !is_dos_memory &&\s*horizon_free_held_ranges\( TRUE \)\)\s*'
                 r'status = map_view\(', allocate)
free_call = function(virtual, 'NTSTATUS WINAPI NtFreeVirtualMemory(')
assert free_call.index('view->protect == HORIZON_HELD_VIEW) status = STATUS_MEMORY_NOT_ALLOCATED') < \
    free_call.index('is_view_valloc( view )')
# The driver is told first when the program deletes a buffer in its own memory.
gl = (root / 'dlls/opengl32/unix_wgl.c').read_text()
delete = function(gl, 'void wow64_glDeleteBuffers(')
assert delete.index('p_glDeleteBuffers( n, names );') < delete.index('free_buffer( funcs, tmp[i] )')

fixture = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef uintptr_t UINT_PTR, ULONG_PTR;
typedef size_t SIZE_T;
typedef int BOOL, NTSTATUS;
typedef unsigned char BYTE;
typedef unsigned int Result, u32;
typedef unsigned long long u64;
#define TRUE 1
#define FALSE 0
#define R_SUCCEEDED(rc) (!(rc))
#define ERR(...) assert( 0 )
#define TRACE(...) ((void)0)
#define FIXME(...) assert( 0 )
#define VIRTUAL_DEBUG_DUMP_VIEW(view) ((void)0)
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define ROUND_ADDR(addr,mask) ((void *)((UINT_PTR)(addr) & ~(UINT_PTR)(mask)))
#define ROUND_SIZE(addr,size,mask) (((SIZE_T)(size) + ((UINT_PTR)(addr) & (mask)) + (mask)) & ~(UINT_PTR)(mask))
#define STATUS_SUCCESS 0
#define STATUS_NO_MEMORY ((NTSTATUS)0xc0000017)
#define STATUS_CONFLICTING_ADDRESSES ((NTSTATUS)0xc0000018)
#define PAGE 0x1000
#define PAGES 0x400
#define BASE ((char *)0x2970000)
static const size_t page_size = PAGE, page_mask = PAGE - 1, host_page_size = PAGE, host_page_mask = PAGE - 1;

/* The kernel: what is mapped, and which pages are lent. */
enum { MemType_Unmapped, MemType_CodeMutable = 9 };
enum { MemAttr_IsBorrowed = 1, MemAttr_IsIpcMapped = 2, MemAttr_IsDeviceMapped = 4, MemAttr_IsUncached = 8 };
typedef struct { u64 addr, size; u32 type, attr, perm; } MemoryInfo;
static unsigned char mapped[PAGES], attrs[PAGES];
static unsigned int queries, unmaps;

static Result svcQueryMemory( MemoryInfo *info, u32 *page_info, u64 addr )
{
    size_t first = (addr - (u64)(uintptr_t)BASE) / PAGE, end = first + 1;

    *page_info = 0;
    queries++;
    assert( first < PAGES );
    while (first && mapped[first - 1] == mapped[first] && attrs[first - 1] == attrs[first]) first--;
    while (end < PAGES && mapped[end] == mapped[first] && attrs[end] == attrs[first]) end++;
    info->addr = (u64)(uintptr_t)BASE + first * PAGE;
    info->size = (end - first) * PAGE;
    info->type = mapped[first] ? MemType_CodeMutable : MemType_Unmapped;
    info->attr = attrs[first];
    return 0;
}
static void unmap_area( void *start, size_t size )
{
    size_t first = ((char *)start - BASE) / PAGE, i;

    unmaps++;
    assert( size && first + size / PAGE <= PAGES );
    for (i = first; i < first + size / PAGE; i++)
    {
        assert( mapped[i] && !(attrs[i] & (MemAttr_IsIpcMapped | MemAttr_IsDeviceMapped)) );  /* 0xd401 */
        mapped[i] = attrs[i] = 0;
    }
}
static void lend( char *base, size_t size, int attr ) { memset( attrs + (base - BASE) / PAGE, attr, size / PAGE ); }

static unsigned long long clock_100ns = 1000000;
static unsigned long long horizon_interrupt_time(void) { return clock_100ns; }
static char last_trace[256];
static unsigned int traces;
void wine_nx_runtime_trace( const char *msg ) { snprintf( last_trace, sizeof(last_trace), "%s", msg ); traces++; }

static unsigned char vprots[PAGES];
static void set_page_vprot( const void *addr, size_t size, BYTE vprot ) { memset( vprots + ((char *)addr - BASE) / PAGE, vprot, size / PAGE ); }
static BOOL alloc_pages_vprot( const void *addr, size_t size ) { (void)addr; (void)size; return TRUE; }
static void clear_arm64ec_range( const void *addr, size_t size ) { (void)addr; (void)size; }
static BOOL mmap_is_in_reserved_area( void *addr, size_t size ) { (void)addr; (void)size; return FALSE; }
static void free_ranges_insert_view( struct file_view *view ) { (void)view; }
static void free_ranges_remove_view( struct file_view *view ) { (void)view; }
static void kernel_writewatch_register_range( struct file_view *view, void *base, size_t size ) { (void)view; (void)base; (void)size; }
static struct file_view *alloc_view(void) { return calloc( 1, sizeof(struct file_view) ); }
static void free_view( struct file_view *view ) { free( view ); }
static struct range_entry horizon_low_regions[2];
static unsigned int current_view_guest_ctx_id = 7;
static void horizon_cover_low_region( void *base, size_t size );
static NTSTATUS create_view( struct file_view **view_ret, void *base, size_t size, unsigned int vprot );
static int use_kernel_writewatch;
static unsigned int get_horizon_page_vprot( unsigned int vprot ) { return vprot; }
'''

tests = r'''
/* The program's memory at page `at`. */
static struct file_view *allocate( size_t at, size_t pages )
{
    struct file_view *view;
    char *base = BASE + at * PAGE;

    assert( !find_view_range( base, pages * PAGE ) );
    memset( mapped + at, 1, pages );
    assert( !create_view( &view, base, pages * PAGE, VPROT_READ | VPROT_WRITE | VPROT_COMMITTED ) );
    assert( view->guest_ctx_id == 7 );
    return view;
}
static struct file_view *at( size_t page ) { return find_view_range( BASE + page * PAGE, PAGE ); }
/* Later, as far as the wait between two questions goes. */
static BOOL retry( BOOL now, unsigned int ms ) { clock_100ns += ms * 10000ull; return horizon_free_held_ranges( now ); }

int main(void)
{
    struct file_view *view;
    unsigned int i, before;

    wine_rb_init( &views_tree, compare_view );
    /* Memory nobody else has goes at once, as ever. */
    delete_view( allocate( 0, 4 ) );
    assert( unmaps == 1 && !at( 0 ) && !horizon_held_range_count && !traces );
    /* Uncached or borrowed pages are not lent to anything. */
    view = allocate( 0, 4 );
    lend( BASE, 4 * PAGE, MemAttr_IsUncached | MemAttr_IsBorrowed );
    delete_view( view );
    assert( unmaps == 2 && !at( 0 ) );

    /* One page of the range is the GPU's: nothing of it is unmapped, and the
     * whole range stays out of what is free. */
    view = allocate( 8, 16 );
    lend( BASE + 20 * PAGE, PAGE, MemAttr_IsDeviceMapped | MemAttr_IsUncached );
    delete_view( view );
    view = at( 8 );
    assert( unmaps == 2 && view && view->base == BASE + 8 * PAGE && view->size == 16 * PAGE );
    assert( (view->protect & VPROT_SYSTEM) && !view->guest_ctx_id && !is_view_valloc( view ) );
    assert( horizon_held_range_count == 1 && !vprots[8] && !vprots[20] );
    assert( traces == 1 && strstr( last_trace, "0x2978000+10000 was freed while the GPU still has it" ) );
    /* Its neighbours come and go as before. */
    delete_view( allocate( 0, 8 ) );
    delete_view( allocate( 24, 8 ) );
    assert( unmaps == 4 && at( 8 ) == view );

    /* Asked again at most every 20 ms... */
    assert( !retry( FALSE, 20 ) && at( 8 ) );
    before = queries;
    assert( !retry( FALSE, 1 ) && queries == before );
    /* ...and at once when the program has no room, or wants this very range. */
    assert( !retry( TRUE, 0 ) && queries > before && at( 8 ) );
    /* The GPU lets go. */
    lend( BASE + 20 * PAGE, PAGE, 0 );
    assert( !retry( FALSE, 1 ) && at( 8 ) );
    assert( retry( FALSE, 20 ) && !at( 8 ) && !at( 23 ) && unmaps == 5 && !horizon_held_range_count );
    assert( !mapped[8] && !mapped[23] && !retry( TRUE, 20 ) );
    delete_view( allocate( 8, 16 ) );

    /* Part of a view, from its middle: only the part freed is held. */
    view = allocate( 100, 30 );
    lend( BASE + 110 * PAGE, 5 * PAGE, MemAttr_IsDeviceMapped );
    unmaps = 0;
    assert( !free_pages( view, BASE + 108 * PAGE, 10 * PAGE ) );
    assert( !unmaps && at( 100 )->size == 8 * PAGE && at( 118 )->size == 12 * PAGE );
    assert( at( 108 )->protect == HORIZON_HELD_VIEW && at( 108 )->size == 10 * PAGE && horizon_held_range_count == 1 );
    /* And parts the GPU has nothing of are not. */
    assert( !free_pages( at( 100 ), BASE + 100 * PAGE, 2 * PAGE ) && unmaps == 1 && !at( 100 ) && at( 102 ) );
    lend( BASE + 110 * PAGE, 5 * PAGE, 0 );
    assert( retry( TRUE, 0 ) && !at( 108 ) && unmaps == 2 );
    delete_view( at( 102 ) );
    delete_view( at( 118 ) );

    /* A list full of them: the rest stays apart for good, and the ones on the
     * list still come back, in whatever order the GPU lets go of them. */
    for (i = 0; i < 70; i++)
    {
        view = allocate( 200 + 2 * i, 1 );
        lend( view->base, PAGE, MemAttr_IsDeviceMapped );
        delete_view( view );
    }
    assert( horizon_held_range_count == 64 && traces == 8 );
    for (i = 0; i < 70; i += 2) lend( BASE + (200 + 2 * i) * PAGE, PAGE, 0 );
    unmaps = 0;
    assert( retry( TRUE, 0 ) && unmaps == 32 && horizon_held_range_count == 32 );
    for (i = 0; i < 64; i++) assert( !at( 200 + 2 * i ) == !(i % 2) );
    lend( BASE + 200 * PAGE, 140 * PAGE, 0 );
    assert( retry( TRUE, 0 ) && unmaps == 64 && !horizon_held_range_count );
    for (i = 64; i < 70; i++) assert( at( 200 + 2 * i ) );

    /* A view that went some other way is not touched. */
    view = allocate( 600, 2 );
    lend( view->base, PAGE, MemAttr_IsIpcMapped );
    delete_view( view );
    delete_view( at( 600 ) );
    lend( BASE + 600 * PAGE, PAGE, 0 );
    unmaps = 0;
    assert( !retry( TRUE, 0 ) && !unmaps && !horizon_held_range_count );
    printf( "memory freed while the GPU has it is kept apart, and is the program's again when the GPU lets go\n" );
    return 0;
}
'''

vprots = ''.join(line(r'^#define ' + name + r'\s[^\n]*') for name in (
    'VPROT_READ', 'VPROT_WRITE', 'VPROT_COMMITTED', 'VPROT_WRITEWATCH', 'VPROT_ARM64EC', 'VPROT_SYSTEM',
    'VPROT_PLACEHOLDER', 'VPROT_FREE_PLACEHOLDER'))
code = '#define __SWITCH__ 1\n' + '#define SEC_FILE 0x800000\n#define SEC_RESERVE 0x4000000\n#define SEC_COMMIT 0x8000000\n' + \
    vprots + "#include <stddef.h>\n#include \"wine/rbtree.h\"\n" + \
    'struct range_entry { void *base, *end; };\n' + line(r'^struct file_view\n\{.*?^\};') + \
    'static struct wine_rb_tree views_tree;\n' + fixture + function(horizon, 'int horizon_range_lent(')
code += line(r'^#define HORIZON_HELD_VIEW [^\n]*') + line(r'^static struct \{ char \*base; size_t size; \} horizon_held_ranges\[64\];') + \
    line(r'^static unsigned int horizon_held_range_count;') + 'static void horizon_hold_range( void *base, size_t size );\n'
for name in ('static int compare_view(', 'static struct file_view *find_view(', 'static struct file_view *find_view_range(',
             'static inline int is_view_valloc(', 'static void unregister_view(', 'static void register_view(',
             'static const struct range_entry *horizon_low_region(', 'static void delete_view(', 'static NTSTATUS create_view(',
             'static NTSTATUS remove_pages_from_view(', 'static void horizon_cover_low_region(',
             'static void horizon_hold_range(', 'static BOOL horizon_free_held_ranges(', 'static NTSTATUS free_pages('):
    code += function(virtual, name)
code += tests

with tempfile.TemporaryDirectory() as directory:
    path = Path(directory) / 'held_ranges.c'
    path.write_text(code)
    program = path.with_suffix('')
    subprocess.run([os.environ.get('WINE_NX_HOST_CC', 'cc'), '-std=gnu11', '-O1', '-g', '-Wall', '-Werror',
                    '-fsanitize=address,undefined', '-Wno-unused-function', '-Wno-unused-variable', '-Wno-address',
                    '-I', str(root / 'include'), str(path), '-o', str(program)], check=True)
    subprocess.run([str(program)], check=True, env={'ASAN_OPTIONS': 'detect_leaks=0'})
