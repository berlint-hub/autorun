#!/usr/bin/env python3
"""A program's pages that the GPU had as well, at its end
(horizon_release_code_mappings in dlls/ntdll/unix/horizon.c).

Need for Speed Underground left 18 of its textures' mappings behind: refused
while the graphics driver had them, and not asked for again once its session was
closed. The pages stayed lent and the launcher could not come back. The kernel
here refuses what Horizon's does: a page lent to a device, one marked uncached,
one already given back."""
from pathlib import Path
import os
import re
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
horizon = (root / 'dlls/ntdll/unix/horizon.c').read_text()
runtime = (root / 'horizon-wine/source/runtime.c').read_text()


def function(marker):
    start = horizon.index(marker)
    return horizon[start:horizon.index('\n}\n', start) + 3]


fixture = r'''
#include <assert.h>
#include <pthread.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "wine/rbtree.h"
typedef uint32_t u32;
typedef uint64_t u64;
typedef u32 Result;
typedef struct { u64 addr, size; u32 type, attr, perm; } MemoryInfo;
enum { MemAttr_IsBorrowed = 1, MemAttr_IsIpcMapped = 2, MemAttr_IsDeviceMapped = 4, MemAttr_IsUncached = 8 };
#define R_FAILED(rc) ((rc) != 0)
enum { SECTION_NONE, SECTION_ALIASED, SECTION_ANCHOR };
struct horizon_memfile { int dummy; };
struct horizon_backing { void *heap_addr; };
struct horizon_mapping
{
    void *addr; size_t size, source_offset; struct horizon_backing *backing;
    struct horizon_memfile *section; void *anchor_source; size_t section_offset;
    unsigned char section_state, released; struct rb_entry entry;
};
static int compare( const void *key, const struct rb_entry *entry )
{
    const struct horizon_mapping *m = RB_ENTRY_VALUE( entry, const struct horizon_mapping, entry );
    return (char *)key < (char *)m->addr ? -1 : (char *)key > (char *)m->addr;
}
static struct rb_tree mappings = { .compare = compare };
static pthread_mutex_t mapping_mutex = PTHREAD_MUTEX_INITIALIZER;
static int releasing_everything;
#define PAGE 0x1000
#define PAGES 64
static struct { int mapped; u32 attr; } pages[PAGES];

static Result svcQueryMemory( MemoryInfo *info, u32 *page, u64 addr )
{
    size_t i = addr / PAGE, first = i, last = i;
    (void)page;
    while (first && pages[first - 1].attr == pages[i].attr) first--;
    while (last + 1 < PAGES && pages[last + 1].attr == pages[i].attr) last++;
    info->addr = first * PAGE;
    info->size = (last + 1 - first) * PAGE;
    info->attr = pages[i].attr;
    return 0;
}
static Result svcSetMemoryAttribute( void *addr, u64 size, u32 mask, u32 value )
{
    size_t i, first = (uintptr_t)addr / PAGE;
    for (i = first; i < first + size / PAGE; i++) assert( pages[i].mapped );
    for (i = first; i < first + size / PAGE; i++) pages[i].attr = (pages[i].attr & ~mask) | value;
    return 0;
}
static int unmap( void *addr, size_t size )
{
    size_t i, first = (uintptr_t)addr / PAGE;
    assert( releasing_everything );
    for (i = first; i < first + size / PAGE; i++) assert( pages[i].mapped );  /* never twice */
    for (i = first; i < first + size / PAGE; i++) if (pages[i].attr) return -1;
    for (i = first; i < first + size / PAGE; i++) pages[i].mapped = 0;
    return 0;
}
static int unmap_code_memory_range( void *addr, void *source, size_t size ) { assert( source ); return unmap( addr, size ); }
static int horizon_memfile_alias( struct horizon_memfile *f, void *addr, size_t offset, size_t size, int map )
{
    assert( f && !map && !offset );
    return unmap( addr, size );
}
static unsigned int heap_blocks_make_plain(void) { return 0; }

@FUNCTIONS@

static struct horizon_memfile file;
static struct horizon_backing backing = { (void *)0x100000 };
static struct horizon_mapping map[4] =
{
    { .addr = (void *)(1 * PAGE), .size = 4 * PAGE, .backing = &backing },                   /* nobody else's */
    { .addr = (void *)(8 * PAGE), .size = 8 * PAGE, .backing = &backing },                   /* a texture */
    { .addr = (void *)(20 * PAGE), .size = 8 * PAGE, .section = &file, .section_state = SECTION_ALIASED },
    { .addr = (void *)(40 * PAGE), .size = 8 * PAGE, .anchor_source = (void *)0x200000, .section = &file,
      .section_state = SECTION_ANCHOR },
};

int main(void)
{
    unsigned int released = 0, failed = 0, i;

    for (i = 0; i < 4; i++)
    {
        size_t p, first = (uintptr_t)map[i].addr / PAGE;
        rb_put( &mappings, map[i].addr, &map[i].entry );
        for (p = first; p < first + map[i].size / PAGE; p++) pages[p].mapped = 1;
    }
    /* Half of each is with the GPU, part of that marked. */
    for (i = 10; i < 14; i++) pages[i].attr = MemAttr_IsDeviceMapped | (i < 12 ? MemAttr_IsUncached : 0);
    for (i = 22; i < 24; i++) pages[i].attr = MemAttr_IsDeviceMapped | MemAttr_IsUncached;
    horizon_release_code_mappings( &released, &failed );
    assert( released == 2 && failed == 2 && !pages[1].mapped && pages[8].mapped && pages[20].mapped && !pages[40].mapped );

    /* The driver's session is closed; its marks are still there. */
    for (i = 0; i < PAGES; i++) pages[i].attr &= ~MemAttr_IsDeviceMapped;
    released = failed = 0;
    horizon_release_code_mappings( &released, &failed );
    assert( released == 2 && !failed );
    for (i = 0; i < PAGES; i++) assert( !pages[i].mapped && !pages[i].attr );
    released = failed = 0;
    horizon_release_code_mappings( &released, &failed );
    assert( !released && !failed );
    puts( "Code mappings: refused while the GPU has them, given back once its driver is closed, each once" );
    return 0;
}
'''
functions = '\n'.join(function(name) for name in (
    'static int code_pages_made_plain( char *addr', 'static int release_code_mapping( struct horizon_mapping',
    'void horizon_release_code_mappings( unsigned int *released'))

with tempfile.TemporaryDirectory(prefix='release-mappings-') as temp:
    temp = Path(temp)
    (temp / 'release.c').write_text(fixture.replace('@FUNCTIONS@', functions))
    subprocess.run([os.environ.get('CC', 'cc'), '-std=gnu11', '-D_GNU_SOURCE', '-Wall', '-Wextra', '-Werror',
                    '-Wno-unused-parameter', '-Wno-sign-compare', '-g', '-fsanitize=address,undefined',
                    '-I', str(root / 'include'), str(temp / 'release.c'), '-o', str(temp / 'release')], check=True)
    print(subprocess.run([str(temp / 'release')], check=True, stdout=subprocess.PIPE).stdout.decode().strip())

# Asked again only after the driver's session is closed, and before what is left is counted.
quit = runtime[runtime.index('static int return_to_launcher( void )'):]
calls = [m.start() for m in re.finditer(r'horizon_release_code_mappings\( &released', quit)]
closed, counted = quit.index('    release_lent_memory();'), quit.index('memory_left_behind_ex( 1, &mine )')
assert len(calls) == 2 and calls[0] < closed < calls[1] < counted
print('The way back to the launcher asks for them again after the graphics driver')
