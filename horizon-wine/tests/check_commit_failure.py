#!/usr/bin/env python3
"""Run virtual.c's set_protection against a protection table and an mprotect
that can fail. A commit Horizon has no memory for has to be STATUS_NO_MEMORY,
not STATUS_ACCESS_DENIED, and leave its pages as they were: a program that
answers it by asking for less must not find them committed."""
from pathlib import Path
import re
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
s = (root / 'dlls/ntdll/unix/virtual.c').read_text()


def function(name):
    m = re.search(r'^static [^;{}\n]*\b' + name + r'\([^;{]*?\)\n\{', s, re.M)
    assert m, name
    return s[m.start():s.index('\n}\n', m.end()) + 3]


fixture = r'''
#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef int BOOL, NTSTATUS;
typedef unsigned char BYTE;
typedef unsigned int ULONG;
typedef uintptr_t UINT_PTR;
typedef size_t SIZE_T;
#define TRACE(...) ((void)0)
#define STATUS_SUCCESS 0
#define STATUS_NO_MEMORY 1
#define STATUS_ACCESS_DENIED 2
#define STATUS_INVALID_PAGE_PROTECTION 3
#define SEC_IMAGE 0x1000000
#define VPROT_READ 1
#define VPROT_WRITE 2
#define VPROT_EXEC 4
#define VPROT_WRITECOPY 8
#define VPROT_COMMITTED 0x20
#define page_shift 12
#define page_size ((size_t)4096)
#define page_mask (page_size - 1)
#define ROUND_ADDR(addr,mask) ((void *)((UINT_PTR)(addr) & ~(UINT_PTR)(mask)))
#define ROUND_SIZE(addr,size,mask) (((SIZE_T)(size) + ((UINT_PTR)(addr) & (mask)) + (mask)) & ~(UINT_PTR)(mask))
#define PAGES 64

struct file_view { unsigned int protect; };
static BYTE pages_vprot[PAGES + 8];   /* what Wine thinks */
static BYTE mapped[PAGES + 8];        /* what the pages are */
static int fail_page = -1, fail_errno;

static BOOL is_view_valloc( const struct file_view *view ) { (void)view; return 1; }
static NTSTATUS get_vprot_flags( ULONG protect, unsigned int *vprot, BOOL image )
{ (void)image; *vprot = protect; return STATUS_SUCCESS; }
static BYTE get_page_vprot( const void *addr ) { return pages_vprot[(size_t)addr >> page_shift]; }
static void set_page_vprot( const void *addr, size_t size, BYTE vprot )
{ memset( pages_vprot + ((size_t)addr >> page_shift), vprot, size >> page_shift ); }
static int mprotect_range( void *base, size_t size, BYTE set, BYTE clear )
{
    size_t i = (size_t)base >> page_shift, end = i + (size >> page_shift);

    (void)set; (void)clear;
    for (; i < end; i++)
    {
        if ((int)i == fail_page && (pages_vprot[i] & VPROT_COMMITTED)) { errno = fail_errno; return -1; }
        mapped[i] = pages_vprot[i];
    }
    return 0;
}
static BOOL set_vprot( struct file_view *view, void *base, size_t size, BYTE vprot )
{
    char *first = ROUND_ADDR( base, page_mask );
    (void)view;
    size = ROUND_SIZE( base, size, page_mask );
    set_page_vprot( first, size, vprot );
    return !mprotect_range( first, size, 0, 0 );
}
'''

tests = r'''
static struct file_view view = { VPROT_READ | VPROT_WRITE };
static NTSTATUS commit( size_t page, size_t offset, size_t size )
{ return set_protection( &view, (void *)((page << page_shift) + offset), size, VPROT_READ | VPROT_WRITE ); }

int main(void)
{
    const BYTE rw = VPROT_READ | VPROT_WRITE | VPROT_COMMITTED;
    BYTE before[sizeof(pages_vprot)];
    size_t i, k;

    assert( commit( 4, 0, 4 * page_size ) == STATUS_SUCCESS );
    for (i = 0; i < PAGES; i++) assert( pages_vprot[i] == (i >= 4 && i < 8 ? rw : 0) && mapped[i] == pages_vprot[i] );

    /* ranges alike before the call, and one with committed pages in it */
    for (k = 0; k < 2; k++)
    {
        const size_t from = k ? 2 : 10;

        memcpy( before, pages_vprot, sizeof(before) );
        fail_page = from + 9;
        fail_errno = ENOMEM;
        assert( commit( from, 100, 12 * page_size ) == STATUS_NO_MEMORY );
        assert( !memcmp( before, pages_vprot, sizeof(before) ) && !memcmp( before, mapped, sizeof(before) ) );
        fail_errno = EACCES;
        assert( commit( from, 0, 12 * page_size ) == STATUS_ACCESS_DENIED );
        assert( !memcmp( before, pages_vprot, sizeof(before) ) && !memcmp( before, mapped, sizeof(before) ) );
    }

    /* less than failed still fits */
    assert( commit( 2, 0, 5 * page_size ) == STATUS_SUCCESS && pages_vprot[2] == rw && pages_vprot[7] == rw );
    puts( "a failed commit is out of memory and leaves its pages as they were" );
    return 0;
}
'''

code = fixture + function('get_vprot_range_size') + function('set_protection') + tests
with tempfile.TemporaryDirectory(prefix='wine-nx-commit-failure-') as tmp:
    c = Path(tmp) / 'test.c'
    exe = Path(tmp) / 'test'
    c.write_text(code)
    subprocess.run(['cc', '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-Wno-sign-compare',
                    '-fsanitize=address,undefined', str(c), '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
