#!/usr/bin/env python3
"""Run the actual backing/splitting code with a simulated kernel unmap.
Check last-view ownership, failed unmaps, zero fill and file writeback with pools,
that alias sources are tracked, and that pages still aliased never go back.
What a program changed in a view of a file reaches the file, and only that: when
the view goes, when the program asks for it and when it ends with it mapped. The
file does not grow, and its position stays the program's.
"""
from pathlib import Path
import re
import subprocess
import tempfile
root = Path(__file__).resolve().parents[2]
s = (root / 'dlls/ntdll/unix/horizon.c').read_text()
def function(name):
    start = s.index(name)
    i = s.index('{', start) + 1
    depth = 1
    while depth:
        depth += (s[i] == '{') - (s[i] == '}')
        i += 1
    return s[start:i] + '\n'
fixture = r'''
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "wine/rbtree.h"
#include "horizon_pool.h"
#include "horizon_mman.h"
#include "horizon_file_view.h"
typedef int BOOL;
typedef uintptr_t ULONG_PTR;
typedef void VirtmemReservation;
#define TRUE 1
#define FALSE 0
#define WARN(...) ((void)0)
#define horizon_trace(...) ((void)0)
#define memalign(a,s) aligned_alloc(a,s)
#define min(a,b) ((a) < (b) ? (a) : (b))
#define max(a,b) ((a) > (b) ? (a) : (b))
char *fake_heap_start;
static int writebacks, fail_unmap, full, sleeps;
static size_t written;
static char last_trace[256];
static void *unmapped_source;
static int check_code_memory_syscalls(void) { return 0; }
static int get_effective_horizon_prot(int p) { return p; }
static void remove_reservation(VirtmemReservation *r) { (void)r; }
/* Sections with no file are in tests/check_horizon_sections.py. */
struct horizon_memfile;
static struct horizon_memfile *horizon_memfile_from_fd(int fd) { (void)fd; return NULL; }
static ssize_t horizon_memfile_pread(struct horizon_memfile *f, void *p, size_t s, off_t o)
{ (void)f; (void)p; (void)s; (void)o; abort(); }
static ssize_t horizon_memfile_pwrite(struct horizon_memfile *f, const void *p, size_t s, off_t o)
{ (void)f; (void)p; (void)s; (void)o; abort(); }
static ssize_t card_pwrite(int fd, const void *ptr, size_t size, off_t off)
{
    writebacks++;
    if (full) { errno = ENOSPC; return -1; }
    written += size;
    return pwrite(fd, ptr, size, off);
}
static void wine_nx_runtime_trace(const char *msg) { snprintf(last_trace, sizeof(last_trace), "%s", msg); }
static pthread_mutex_t mapping_mutex = PTHREAD_MUTEX_INITIALIZER;
static void svcSleepThread(long long ns) { assert(ns > 0); if (++sleeps == 5) pthread_mutex_unlock(&mapping_mutex); }
static int unmap_code_memory_range(void *addr, void *source, size_t size)
{ (void)addr; (void)size; unmapped_source = source; return fail_unmap ? -1 : 0; }
'''
for name in ['horizon_backing', 'horizon_mapping']:
    fixture += re.search(r'^struct ' + name + r'\n\{.*?^\};', s, re.M | re.S).group(0) + '\n'
a = s.index('static struct horizon_backing backing_slots[')
b = s.index('void horizon_memory_pool_stats(', a)
fixture += s[a:b]
fixture += re.search(r'^struct horizon_file_source\n\{.*?^\};', s, re.M | re.S).group(0) + '\n'
for name in ['static void file_source_release(', 'static void free_mapping(']:
    fixture += function(name)
fixture += function('static int compare_mapping(')
fixture += re.search(r'^static struct rb_tree mappings = .*?;', s, re.M).group(0) + '\n'
fixture += '#define pwrite card_pwrite\n' + function('static ssize_t read_fd_at(') + function('static int write_backing_file(')
fixture += '#undef pwrite\n' + re.search(r'^static unsigned int written_back_views;', s, re.M).group(0) + '\n'
for name in ['static void list_add_mapping(', 'static void list_remove_mapping(',
             'static struct horizon_mapping *find_overlap_mapping(', 'static void free_backing(',
             'static void release_backing(', 'static void destroy_backing(',
             'static struct horizon_mapping *alloc_mapping(', 'static struct horizon_backing *create_backing_locked(',
             'static int split_backing_mapping(', 'static void write_back_range_locked(',
             'int horizon_msync(', 'int horizon_write_back_views(']:
    fixture += function(name)
fixture += r'''
int main(void)
{
    const size_t page = 4096;
    void *addr = (void *)0x20000000;
    struct horizon_backing *b = create_backing_locked(3*page, PROT_READ|PROT_WRITE, -1, 0, MAP_ANON);
    struct horizon_mapping *m, *left, *right;
    unsigned char *original = b->heap_addr;
    size_t i;
    m = alloc_mapping(addr, 3*page, b, 0, NULL, PROT_READ|PROT_WRITE);
    list_add_mapping(m);
    memset(original, 0x7b, 3*page);
    fail_unmap = 1;
    assert(split_backing_mapping(m, (char *)addr+page, page) == -1);
    assert(b->refs == 1 && find_overlap_mapping(addr, page) == m);
    fail_unmap = 0;
    assert(!split_backing_mapping(m, (char *)addr+page, page));
    assert(unmapped_source == original+page && b->refs == 2);
    left = find_overlap_mapping(addr, page);
    right = find_overlap_mapping((char *)addr+2*page, page);
    assert(left && right && !find_overlap_mapping((char *)addr+page, page));
    assert(right->source_offset == 2*page);
    assert(!split_backing_mapping(left, addr, page));
    assert(b->refs == 1);
    /* A backing remains allocated until its final view disappears. */
    struct horizon_backing *other = create_backing_locked(3*page, PROT_READ|PROT_WRITE, -1, 0, MAP_ANON);
    assert(other->heap_addr != original && original[2*page] == 0x7b);
    assert(!split_backing_mapping(right, (char *)addr+2*page, page));
    assert(!mappings.root);
    b = create_backing_locked(3*page, PROT_READ|PROT_WRITE, -1, 0, MAP_ANON);
    assert(b->heap_addr == original);
    for (i=0; i<3*page; i++) assert(!original[i]);
    destroy_backing(b);
    destroy_backing(other);
    /* Shared file backings are written before being returned to the pool: what
     * was changed of them, no further than the file reaches. */
    char path[] = "/tmp/wine-nx-pool-XXXXXX";
    int fd = mkstemp(path);
    assert(fd >= 0 && write(fd, "hello", 5) == 5 && lseek(fd, 2, SEEK_SET) == 2);
    b = create_backing_locked(2*page, PROT_READ|PROT_WRITE, fd, 0, MAP_SHARED);
    assert(b && b->fd != fd && !memcmp(b->heap_addr, "hello", 5) && written_back_views == 1);
    for (i=5; i<2*page; i++) assert(!((unsigned char *)b->heap_addr)[i]);
    ((char *)b->heap_addr)[0] = 'H';
    ((char *)b->heap_addr)[5] = '!';
    m = alloc_mapping(addr, 2*page, b, 0, NULL, PROT_READ|PROT_WRITE);
    list_add_mapping(m);
    assert(!split_backing_mapping(m, addr, 2*page) && writebacks == 1 && written == 5 && !written_back_views);
    char ch;
    assert(pread(fd, &ch, 1, 0) == 1 && ch == 'H' && lseek(fd, 0, SEEK_END) == 5);
    /* The descriptor's position is the program's. */
    assert(lseek(fd, 2, SEEK_SET) == 2);
    /* One only read leaves the file alone. */
    b = create_backing_locked(page, PROT_READ|PROT_WRITE, fd, 0, MAP_SHARED);
    destroy_backing(b);
    b = create_backing_locked(page, PROT_READ|PROT_WRITE, fd, 0, MAP_SHARED);
    release_backing(b);
    assert(writebacks == 1 && !written_back_views && lseek(fd, 0, SEEK_CUR) == 2);
    /* A private view is nobody's but the program's. */
    b = create_backing_locked(page, PROT_READ|PROT_WRITE, fd, 0, MAP_PRIVATE);
    assert(!written_back_views);
    ((char *)b->heap_addr)[1] = 'E';
    release_backing(b);
    assert(writebacks == 1);

    /* FlushViewOfFile, and the program's end with the view still mapped. Here
     * the pages are where the program sees them. */
    char *view, kept[4];
    struct horizon_backing *plain;
    assert(ftruncate(fd, 3*page + 100) == 0);
    b = create_backing_locked(3*page, PROT_READ|PROT_WRITE, fd, page, MAP_SHARED);
    view = b->heap_addr;
    list_add_mapping(alloc_mapping(view, page, b, 0, NULL, PROT_READ|PROT_WRITE));
    list_add_mapping(alloc_mapping(view + page, page, b, page, NULL, 0));
    list_add_mapping(alloc_mapping(view + 2*page, page, b, 2*page, NULL, PROT_READ));
    b->refs = 3;
    plain = create_backing_locked(page, PROT_READ|PROT_WRITE, -1, 0, MAP_ANON);
    list_add_mapping(alloc_mapping(plain->heap_addr, page, plain, 0, NULL, PROT_READ|PROT_WRITE));
    writebacks = written = 0;
    memcpy(view, "one", 3);
    memcpy(view + page, "two", 3);
    memcpy(view + 2*page, "end", 3);
    memcpy(view + 2*page + 98, "past", 4);
    assert(!horizon_msync(view + 5, 1, MS_ASYNC) && writebacks == 1 && written == page);
    assert(pread(fd, kept, 3, page) == 3 && !memcmp(kept, "one", 3));
    assert(!horizon_msync(view, 3*page, MS_ASYNC) && writebacks == 2 && written == page + 100);
    /* The page made inaccessible could not be read: it waits. */
    assert(pread(fd, kept, 3, 2*page) == 3 && memcmp(kept, "two", 3));
    assert(pread(fd, kept, 4, 3*page) == 4 && !memcmp(kept, "end", 3));
    assert(pread(fd, kept, 4, 3*page + 98) == 2 && !memcmp(kept, "pa", 2));
    assert(horizon_write_back_views(0) == 1 && writebacks == 2);
    find_overlap_mapping(view + page, page)->prot = PROT_READ;
    assert(horizon_write_back_views(0) == 1 && writebacks == 3);
    assert(pread(fd, kept, 3, 2*page) == 3 && !memcmp(kept, "two", 3));
    /* A card that takes nothing is said, and asked again. */
    view[7] = 1;
    full = 1;
    assert(!horizon_msync(view, page, MS_ASYNC) && strstr(last_trace, "did not reach it") && strstr(last_trace, "0x1000 of it"));
    full = 0;
    assert(horizon_write_back_views(0) == 1 && pread(fd, &ch, 1, page + 7) == 1 && ch == 1);
    /* The lock is waited for, and not for good. */
    pthread_mutex_lock(&mapping_mutex);
    assert(horizon_write_back_views(3) == -1 && sleeps == 3);
    assert(horizon_write_back_views(10) == 1 && sleeps == 5);
    /* The view goes last: nothing is left to write. */
    writebacks = 0;
    for (i=0; i<3; i++) assert(!split_backing_mapping(find_overlap_mapping(view + i*page, page), view + i*page, page));
    assert(!writebacks && !written_back_views && !horizon_write_back_views(0));
    assert(!split_backing_mapping(find_overlap_mapping(plain->heap_addr, page), plain->heap_addr, page));
    assert(!mappings.root && lseek(fd, 0, SEEK_CUR) == 2 && lseek(fd, 0, SEEK_END) == (off_t)(3*page + 100));
    close(fd); unlink(path);
    /* Oversized allocations take whole blocks of their own and release them. */
    b = create_backing_locked(3*1024*1024, PROT_READ|PROT_WRITE, -1, 0, MAP_ANON);
    assert(b && !horizon_pages_free(&backing_pages, b->heap_addr, b->size));
    assert(!((uintptr_t)b->heap_addr % HORIZON_POOL_ARENA) && backing_pages.blocks == 1);
    destroy_backing(b);
    /* No alias source shares a kernel memory block with anything else. */
    for (i=0; i<backing_pages.capacity; i++) if (backing_pages.arenas[i].memory)
        assert(!((uintptr_t)backing_pages.arenas[i].memory % HORIZON_POOL_ARENA));

    /* The kernel leaves the source of an alias unmapped, so a backing freed
     * while one is live keeps its pages instead of handing them on. */
    b = create_backing_locked(2*page, PROT_READ|PROT_WRITE, -1, 0, MAP_ANON);
    fake_heap_start = (char *)((uintptr_t)b->heap_addr & ~(uintptr_t)0xffffff);
    original = b->heap_addr;
    note_alias_source(original, (void *)0x30000000, 2*page, TRUE);
    assert(alias_source_range_live(original, 2*page));
    assert(!alias_source_range_live(original + 2*page, page));
    char line[256];
    strcpy(line, "[EXC]");
    alias_source_report(original + page + 8, line, sizeof(line));
    assert(!strcmp(line, "[EXC] alias=live"));
    strcpy(line, "[EXC]");
    alias_source_report(fake_heap_start - page, line, sizeof(line));
    assert(!strcmp(line, "[EXC] alias=untracked"));
    destroy_backing(b);
    struct horizon_backing *reused = create_backing_locked(2*page, PROT_READ|PROT_WRITE, -1, 0, MAP_ANON);
    assert(reused->heap_addr != original);
    destroy_backing(reused);
    /* Once the alias goes, a fault there names the range it had been. */
    note_alias_source(original, (void *)0x30000000, 2*page, FALSE);
    assert(!alias_source_range_live(original, 2*page));
    strcpy(line, "[EXC]");
    alias_source_report(original + page, line, sizeof(line));
    assert(strstr(line, " alias=unmapped ") && strstr(line, "dst=0x30000000"));
    assert(strstr(line, "size=0x2000") && strstr(line, "age=0"));
    strcpy(line, "[EXC]");
    alias_source_report(original + 8*page, line, sizeof(line));
    assert(!strcmp(line, "[EXC] alias=none"));
    assert(horizon_pages_free(&backing_pages, original, 2*page));  /* the run leaks these */

    for (i=0; i<backing_pages.capacity; i++) if (backing_pages.arenas[i].memory)
    {
        assert(backing_pages.arenas[i].free_pages == HORIZON_POOL_PAGES);
    }
    horizon_pages_trim(&backing_pages);
    puts("Backing integration: failed unmaps, split views, last-reference release, zero fill, "
         "writeback of what changed, flushes, own blocks and live alias sources passed");
    return 0;
}
'''
with tempfile.TemporaryDirectory() as tmp:
    c = Path(tmp) / 'backings.c'
    c.write_text(fixture)
    exe = Path(tmp) / 'backings'
    subprocess.run(['cc', '-std=gnu11', '-O1', '-Wall', '-Wextra', '-Werror', '-Wno-unused-variable',
                    '-fsanitize=address,undefined', '-fno-sanitize-recover=undefined', '-fno-omit-frame-pointer',
                    '-I'+str(root/'include'), '-I'+str(root/'dlls/ntdll/unix'), str(c), '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
