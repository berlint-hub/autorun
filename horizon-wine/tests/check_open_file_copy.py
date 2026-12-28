#!/usr/bin/env python3
"""Run horizon_open_file_copy (dlls/ntdll/unix/horizon.c) against a table of
open handles: a reader gets a copy of a file that the program has open to read
and write, as long as the file and no longer. No other handle gives one, and
nothing is left open when the copy cannot be made. Also checks which opens ask
for a copy at all."""
from pathlib import Path
import re
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
horizon = (root / 'dlls/ntdll/unix/horizon.c').read_text()


def function(source, name):
    start = source.index(name)
    brace = source.index('{', start)
    depth = 1
    end = brace + 1
    while depth:
        depth += (source[end] == '{') - (source[end] == '}')
        end += 1
    return source[start:end]


# Only an open that reads data and changes nothing: not one for attributes, or
# to delete or rename the file, which a copy would not help.
condition = re.search(r'else if \((refused && [^;{]*?horizon_open_file_copy\( filename, &gone \)\) != -1)\)\n', horizon).group(1)
assert '(access & 0x0001)' in condition
assert 'const unsigned int access = horizon_file_map_access( request->access );' in \
    function(horizon, 'static int horizon_server_handle_create_file(')
assert '&& reads &&' in condition and \
    'const int reads = (flags & O_ACCMODE) == O_RDONLY && !(flags & O_TRUNC);' in \
    function(horizon, 'static int horizon_server_handle_create_file(')

fixture = r'''
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>
#include "horizon_file_access.h"

typedef int LONG;
#define HORIZON_MEMFILE_PAGE_SIZE 0x1000
enum { HORIZON_SERVER_OBJECT_FILE = 1, HORIZON_SERVER_OBJECT_MAPPING };
struct horizon_server_object { int type, file_fd, file_is_dir; unsigned int file_access; const char *file_name;
                               int file_moving, file_delete; unsigned int file_options; };
struct horizon_server_handle_entry { struct horizon_server_object *object; struct horizon_server_handle_entry *next; };
struct horizon_memfile { unsigned char *data; size_t size, length; };

static pthread_mutex_t horizon_server_objects_mutex = PTHREAD_MUTEX_INITIALIZER;
static struct horizon_server_handle_entry *horizon_server_handles;
static struct horizon_memfile memfile;
static long long card_size;
static int creates, open_copies, copies, fail_create, fail_copy, traces, own_descriptors;
static struct horizon_memfile *horizon_memfile_from_fd( int fd ) { return fd == 70 ? &memfile : NULL; }
static unsigned int fsdevGetLastResult( void ) { return 0xe02; }
@CLOSING@

/* A descriptor of its own keeps the file open while it is copied, and the lock
 * every wait, event and window call of the program needs is free meanwhile. */
#define WRITER 5
#define OWN 105
static void card_request( void )
{
    assert( !pthread_mutex_trylock( &horizon_server_objects_mutex ) );
    pthread_mutex_unlock( &horizon_server_objects_mutex );
}
static int test_dup( int fd )
{
    assert( fd == WRITER && pthread_mutex_trylock( &horizon_server_objects_mutex ) );
    own_descriptors++;
    return OWN;
}

static void wine_nx_runtime_trace( const char *msg ) { assert( strstr( msg, "open for writing" ) ); traces++; }
static int horizon_memfile_create( unsigned long long size, int reserve )
{
    assert( !reserve && size && !(size % HORIZON_MEMFILE_PAGE_SIZE) );
    if (fail_create) return -1;
    creates++; open_copies++;
    free( memfile.data );
    memfile.data = calloc( 1, size );
    memfile.size = memfile.length = size;
    return 70;
}
static int test_close( int fd )
{
    card_request();
    assert( fd == 70 || fd == OWN );
    if (fd == 70) open_copies--;
    else
    {
        /* Who is refused the file for this descriptor knows whom to wait for. */
        assert( horizon_server_closing_files && !strcmp( horizon_server_closing_files->name, "sdmc:/SAVE.bin" ) );
        own_descriptors--;
    }
    return 0;
}
static int test_fstat( int fd, struct stat *st )
{
    card_request();
    assert( fd == OWN );
    memset( st, 0, sizeof(*st) );
    st->st_size = card_size;
    return 0;
}
int wine_nx_sd_copy_open_file( int fd, void *buf, size_t size )
{
    card_request();
    assert( fd == OWN && own_descriptors == 1 && size == (size_t)card_size );
    copies++;
    if (fail_copy) return 0;
    memset( buf, 'x', size );
    return 1;
}
#define dup test_dup
#define close test_close
#define fstat test_fstat

@BODY@

/* What a reader of sdmc:/save.bin gets while this handle is open. gone says
 * that the card can be asked again: nobody writes the file any more. */
static int gone;
static int reader( struct horizon_server_object object )
{
    struct horizon_server_object elsewhere = { HORIZON_SERVER_OBJECT_FILE, 8, 0, 0x0007, "sdmc:/other.bin", 0, 0, 0 };
    struct horizon_server_handle_entry second = { &object, NULL }, first = { &elsewhere, &second };
    int fd;

    horizon_server_handles = &first;
    creates = copies = traces = 0;
    gone = -1;
    fd = horizon_open_file_copy( "sdmc:/SAVE.bin", &gone );
    assert( gone == 0 || gone == 1 );
    assert( !pthread_mutex_trylock( &horizon_server_objects_mutex ) );
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    assert( open_copies == (fd != -1) && traces == (fd != -1) && !own_descriptors );
    assert( !horizon_server_closing_files && !horizon_server_closing_waiters );
    if (fd != -1) open_copies--;
    return fd;
}

#define FILE_HANDLE( fd, access, name ) (struct horizon_server_object){ HORIZON_SERVER_OBJECT_FILE, fd, 0, access, name, 0, 0, 0 }

int main( void )
{
    const char *name = "sdmc:/save.bin";
    static const long long sizes[] = { 0, 1, 0x1000, 57677, HORIZON_FILE_COPY_MAX_SIZE };

    for (unsigned int i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++)
    {
        card_size = sizes[i];
        assert( reader( FILE_HANDLE( 5, 0x0003, name ) ) == 70 && copies == 1 && !gone );
        assert( memfile.length == (size_t)card_size && memfile.size > memfile.length );
        assert( !card_size || (memfile.data[0] == 'x' && memfile.data[card_size - 1] == 'x') );
        assert( !memfile.data[card_size] );
    }

    /* Too large; nothing is set aside for it. */
    card_size = HORIZON_FILE_COPY_MAX_SIZE + 1ll;
    assert( reader( FILE_HANDLE( 5, 0x0003, name ) ) == -1 && !creates && !gone );
    card_size = 100;
    /* A handle that only writes cannot be read from: a log, say. Nothing is set aside either. */
    assert( reader( FILE_HANDLE( 5, 0x0006, name ) ) == -1 && !creates && !copies && !gone );
    /* One that is given another name just now writes it, and has nothing to copy from. */
    assert( reader( (struct horizon_server_object){ HORIZON_SERVER_OBJECT_FILE, -1, 0, 0x0003, name, 1, 0, 0 } ) == -1 && !creates && !gone );
    /* One that only reads, or has a copy itself: the card opens the file next to
     * it, so that whoever wrote it when it did not is gone. Another file, a
     * closed one, a directory, a section. */
    assert( reader( FILE_HANDLE( 5, 0x0001, name ) ) == -1 && !creates && gone );
    assert( reader( FILE_HANDLE( 70, 0x0001, name ) ) == -1 && !creates && gone );
    assert( reader( FILE_HANDLE( 5, 0x0003, "sdmc:/save.bin2" ) ) == -1 && !creates && gone );
    assert( reader( FILE_HANDLE( 5, 0x0003, NULL ) ) == -1 && !creates && gone );
    assert( reader( FILE_HANDLE( -1, 0x0003, name ) ) == -1 && !creates && gone );
    assert( reader( (struct horizon_server_object){ HORIZON_SERVER_OBJECT_FILE, 5, 1, 0x0003, name, 0, 0, 0 } ) == -1 && !creates && gone );
    assert( reader( (struct horizon_server_object){ HORIZON_SERVER_OBJECT_MAPPING, 5, 0, 0x0003, name, 0, 0, 0 } ) == -1 && !creates && gone );

    /* No memory, and a card that gives less: refused, and nothing stays open. */
    fail_create = 1;
    assert( reader( FILE_HANDLE( 5, 0x0003, name ) ) == -1 && !copies && !gone );
    fail_create = 0;
    fail_copy = 1;
    assert( reader( FILE_HANDLE( 5, 0x0003, name ) ) == -1 && copies == 1 && !gone );

    free( memfile.data );
    printf( "a reader gets a copy of a file open to read and write, and of no other, made without the lock of all objects; "
            "failures leave nothing open\n" );
    return 0;
}
'''

start = horizon.index('#define HORIZON_FILE_COPY_MAX_SIZE')
body = horizon[start:horizon.index('static int horizon_open_file_copy', start)] + \
    function(horizon, 'static int horizon_open_file_copy')

with tempfile.TemporaryDirectory() as tmp:
    tmp = Path(tmp)
    source = tmp / 'open_file_copy.c'
    closing = horizon[horizon.index('struct horizon_closing_file\n{'):
                      horizon.index('/* What the card has to do for a file or a mapping nothing refers to any more:')]
    source.write_text(fixture.replace('@BODY@', body).replace('@CLOSING@', closing))
    binary = tmp / 'open_file_copy'
    subprocess.run(['cc', '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-Wno-address', '-fsanitize=address,undefined',
                    '-Wno-unused-function', '-pthread', '-I', str(root / 'dlls/ntdll/unix'), '-o', str(binary), str(source)], check=True)
    out = subprocess.run([str(binary)], check=True, capture_output=True, text=True)
    print(out.stdout.strip())
