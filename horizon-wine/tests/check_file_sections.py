#!/usr/bin/env python3
"""How large a section of a file is (dlls/ntdll/unix/horizon.c): the file for
none asked, an error for an empty one, and more than the file only for a program
that can write it. Then the file grows, with zeros, as wineserver's does
(server/mapping.c), and the program's position in it stays where it was. A view
of the copy of a file that is being written may reach to the end of its page.
"""
from pathlib import Path
import re
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
source = (root / 'dlls/ntdll/unix/horizon.c').read_text(encoding='utf-8')
status = (root / 'include/ntstatus.h').read_text(encoding='utf-8')


def function(name):
    start = re.search(r'^' + re.escape(name) + r'[^;{]*\n\{', source, re.M).start()
    return source[start:source.index('\n}', start) + 3]


names = ('SUCCESS', 'NO_MEMORY', 'DISK_FULL', 'SECTION_TOO_BIG', 'MAPPED_FILE_SIZE_ZERO', 'ACCESS_DENIED')
defines = ''.join(re.search(rf'^#define HORIZON_STATUS_{name} .*\n', source, re.M).group(0) for name in names)
for name in names[1:]:
    ours = re.search(rf'HORIZON_STATUS_{name} (0x[0-9a-f]+)u', defines).group(1)
    wine = re.search(rf'^#define STATUS_{name}\s+\(\(NTSTATUS\)\s*(0x[0-9A-Fa-f]+)\)', status, re.M).group(1)
    assert int(ours, 16) == int(wine, 16), f'{name}: {ours} here, {wine} in ntstatus.h'

fixture = r'''
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#define min(a, b) ((a) < (b) ? (a) : (b))
#define FILE_READ_DATA 1
#define FILE_WRITE_DATA 2
''' + defines + r'''
static unsigned int horizon_server_errno_status( int error )
{
    return error == ENOSPC ? HORIZON_STATUS_DISK_FULL : HORIZON_STATUS_ACCESS_DENIED;
}
static int no_memory, writes, full_after;
static void *test_calloc( size_t count, size_t size )
{
    return no_memory ? NULL : calloc( count, size );
}
/* As a card whose new space has what was there before. */
static int test_ftruncate( int fd, off_t size )
{
    static const char junk[4096] = "left behind";
    struct stat st;
    off_t at;

    if (fstat( fd, &st )) return -1;
    if (ftruncate( fd, size )) return -1;
    for (at = st.st_size; at < size; at += sizeof(junk))
        assert( pwrite( fd, junk, min( (off_t)sizeof(junk), size - at ), at ) > 0 );
    return 0;
}
static ssize_t test_pwrite( int fd, const void *data, size_t size, off_t offset )
{
    if (++writes == 1) { errno = EINTR; return -1; }
    if (full_after && writes > full_after) { errno = ENOSPC; return -1; }
    /* A write may take less than it is given. */
    return pwrite( fd, data, size > 700000 ? 700000 : size, offset );
}
#define calloc test_calloc
#define ftruncate test_ftruncate
#define pwrite test_pwrite
''' + function('static unsigned int horizon_server_grow_file(') + \
    function('static unsigned int horizon_server_file_section_size(') + r'''
#undef calloc
#undef ftruncate
#undef pwrite

int main( void )
{
    char name[] = "/tmp/wine-nx-section-XXXXXX", *data;
    const unsigned long long large = 3 * 1024 * 1024 + 5;
    unsigned long long size, i;
    int fd = mkstemp( name );
    struct stat st;

    unlink( name );
    size = 0;
    assert( horizon_server_file_section_size( fd, FILE_READ_DATA | FILE_WRITE_DATA, &size ) == HORIZON_STATUS_MAPPED_FILE_SIZE_ZERO );
    assert( write( fd, "contents", 8 ) == 8 && lseek( fd, 3, SEEK_SET ) == 3 );
    assert( !horizon_server_file_section_size( fd, FILE_READ_DATA, &size ) && size == 8 );
    size = 5;
    assert( !horizon_server_file_section_size( fd, FILE_READ_DATA, &size ) && size == 5 );
    size = 9;
    assert( horizon_server_file_section_size( fd, FILE_READ_DATA, &size ) == HORIZON_STATUS_SECTION_TOO_BIG );
    size = 1ull << 54;
    assert( horizon_server_file_section_size( fd, FILE_WRITE_DATA, &size ) == HORIZON_STATUS_SECTION_TOO_BIG );
    assert( !writes && !fstat( fd, &st ) && st.st_size == 8 );

    /* The file grows, and has zeros where the card had something else. */
    size = large;
    assert( !horizon_server_file_section_size( fd, FILE_READ_DATA | FILE_WRITE_DATA, &size ) && size == large );
    assert( !fstat( fd, &st ) && st.st_size == (off_t)large && lseek( fd, 0, SEEK_CUR ) == 3 );
    assert( (data = malloc( large )) && pread( fd, data, large, 0 ) == (ssize_t)large );
    assert( !memcmp( data, "contents", 8 ) );
    for (i = 8; i < large; i++) assert( !data[i] );
    free( data );

    /* No room on the card, or no memory, is no section. */
    full_after = writes + 1;
    size = 2 * large;
    assert( horizon_server_file_section_size( fd, FILE_WRITE_DATA, &size ) == HORIZON_STATUS_DISK_FULL );
    full_after = 0;
    no_memory = 1;
    size = 4 * large;
    assert( horizon_server_file_section_size( fd, FILE_WRITE_DATA, &size ) == HORIZON_STATUS_NO_MEMORY );
    close( fd );
    assert( horizon_server_file_section_size( fd, FILE_WRITE_DATA, &size ) == HORIZON_STATUS_ACCESS_DENIED );
    puts( "PASS: a section of a file: its size, an empty file, one that cannot grow, zeros where it grew" );
    return 0;
}
'''
with tempfile.TemporaryDirectory(prefix='wine-nx-sections-') as temp:
    test, binary = Path(temp) / 'test.c', Path(temp) / 'test'
    test.write_text(fixture, encoding='utf-8')
    subprocess.run(['cc', '-std=gnu11', '-O1', '-g', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined',
                    '-fno-sanitize-recover=undefined', str(test), '-o', str(binary)], check=True)
    subprocess.run([str(binary)], check=True, timeout=60)

create = function('static int horizon_server_handle_create_mapping(')
assert 'horizon_server_file_section_size( fd, file_access, &mapping_size )' in create
view = function('static int horizon_server_handle_map_view(')
assert 'const unsigned long long mapping_size = (entry->object->mapping_size + 0xfff) & ~0xfffull;' in view
print('PASS: the section is created with it, and a view is checked against whole pages')
