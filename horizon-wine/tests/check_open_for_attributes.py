#!/usr/bin/env python3
"""An open that asks only for a file's attributes, while the program writes the
file, on a card that will not open such a file a second time (libnx's open and
stat then say EIO, FS result 0xe02). The actual create_file and get_handle_fd
handlers of dlls/ntdll/unix/horizon.c and horizon_stat_open_file run against
host files. Windows gives such a handle whatever the other handles share; here
it holds nothing open and is answered by name, from the handle that writes.
OpenAL Soft asks about every file of the program's folder this way, and gave
the folder up at DiRT's radial.cdb. An open the card refuses because another
thread is just closing the file waits for that and is made then, and so does a
look at the file by its name: it is there, and has its size."""
from pathlib import Path
import re
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
horizon = (root / 'dlls/ntdll/unix/horizon.c').read_text()
file_c = (root / 'dlls/ntdll/unix/file.c').read_text()


def function(source, start_text):
    start = source.index(start_text)
    pos, depth = source.index('{', start) + 1, 1
    while depth:
        depth += (source[pos] == '{') - (source[pos] == '}')
        pos += 1
    return source[start:pos] + '\n'


def struct(name):
    start = horizon.index('struct ' + name + '\n{')
    return horizon[start:horizon.index('\n};', start) + 3] + '\n'


# The client asks by name for a handle without a descriptor, and the name's
# stat falls back on the handle that writes.
query = function(file_c, 'NTSTATUS WINAPI NtQueryInformationFile(')
assert re.search(r'status != STATUS_BAD_DEVICE_TYPE\) return io->Status = status;\s*#ifdef __SWITCH__.*?fd = -1;', query, re.S)
by_fd = function(file_c, '/* get the stat info and file attributes for a file (by file descriptor) */')
assert by_fd.index('if (fd == -1)') < by_fd.index('get_file_info( unix_name, st, attr, reparse_tag )')
by_name = function(file_c, '/* get the stat info and file attributes for a file (by name) */')
assert 'if (ret == -1 && errno == EIO) ret = horizon_stat_open_file( path, st );' in by_name

statuses = '\n'.join(re.findall(r'^#define HORIZON_STATUS_\w+ .*$', horizon, re.M))
fd_types = '\n'.join(re.findall(r'^#define HORIZON_FD_TYPE_\w+ .*$', horizon, re.M))
harness = r'''
#include <assert.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "horizon_file_access.h"

typedef int LONG;
#define horizon_trace(...) ((void)sizeof(printf( __VA_ARGS__ )))
#define FILE_READ_DATA 1
#define FILE_WRITE_DATA 2
#define FILE_APPEND_DATA 4
#define FILE_READ_ATTRIBUTES 0x80
#define FILE_WRITE_ATTRIBUTES 0x100
#define DELETE 0x10000
#define SYNCHRONIZE 0x100000
#define GENERIC_READ 0x80000000u
#define GENERIC_WRITE 0x40000000u
enum { FILE_SUPERSEDE, FILE_OPEN, FILE_CREATE, FILE_OPEN_IF, FILE_OVERWRITE, FILE_OVERWRITE_IF };
#define HORIZON_FILE_DIRECTORY_FILE 1
#define HORIZON_FILE_NON_DIRECTORY_FILE 0x40
#define HORIZON_FD_LENT 2
''' + statuses + '\n' + fd_types + '\n' + struct('horizon_server_request_header') + struct('horizon_server_reply_header') + \
    struct('horizon_create_file_request') + struct('horizon_create_file_reply') + \
    struct('horizon_get_handle_fd_request') + struct('horizon_get_handle_fd_reply') + r'''
enum { HORIZON_SERVER_OBJECT_FILE = 1, HORIZON_SERVER_OBJECT_MAPPING, HORIZON_SERVER_OBJECT_SOCK,
       HORIZON_SERVER_OBJECT_NAMED_PIPE, HORIZON_SERVER_OBJECT_DEVICE };
struct horizon_server_object
{
    int type, file_fd, file_is_dir, file_is_null, file_shared, file_moving;
    unsigned int file_access, file_options, file_sharing, handle_count;
    char *file_name;
    struct horizon_server_object *shared_file_next, **shared_file_pprev;
};
struct horizon_server_handle_entry { unsigned int handle; struct horizon_server_object *object; struct horizon_server_handle_entry *next; };
struct horizon_server_connection { int reply_fd; };

static pthread_mutex_t horizon_server_objects_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t horizon_server_files_mutex = PTHREAD_MUTEX_INITIALIZER;
static struct horizon_server_handle_entry *horizon_server_handles;
static struct horizon_server_object *horizon_server_shared_files;
static struct horizon_server_handle_entry table[32];
static struct horizon_server_object objects[32];
static unsigned int count, missing, copies, lent;
static union { struct horizon_create_file_reply create; struct horizon_get_handle_fd_reply fd; } last;

static struct horizon_server_handle_entry *horizon_server_create_handle_locked( int type )
{
    struct horizon_server_handle_entry *entry = &table[count];

    assert( count < 32 );
    memset( &objects[count], 0, sizeof(objects[count]) );
    entry->object = &objects[count++];
    entry->object->type = type;
    entry->object->file_fd = -1;
    entry->object->handle_count = 1;
    entry->handle = 0x100 + 4 * count;
    entry->next = horizon_server_handles;
    return horizon_server_handles = entry;
}
static struct horizon_server_handle_entry *horizon_server_find_handle_locked( unsigned int handle )
{
    struct horizon_server_handle_entry *entry;
    for (entry = horizon_server_handles; entry && entry->handle != handle; entry = entry->next) ;
    return entry;
}
static int horizon_server_write_reply( int fd, const void *reply, size_t size, const void *data, size_t data_size )
{
    (void)fd; (void)data; (void)data_size;
    assert( size <= sizeof(last) );
    memcpy( &last, reply, size );
    return 0;
}
static void horizon_server_sync_lock( struct horizon_server_connection *connection )
{
    (void)connection;
    pthread_mutex_lock( &horizon_server_objects_mutex );
}
static int horizon_server_sync_reply( struct horizon_server_connection *connection, const void *reply, size_t size,
                                      const void *data, size_t data_size )
{
    return horizon_server_write_reply( connection->reply_fd, reply, size, data, data_size );
}
static void horizon_server_queue_fd( int fd, unsigned int handle ) { (void)fd; (void)handle; assert( 0 ); }
static void horizon_server_lend_fd( int fd, unsigned int handle ) { assert( fd != -1 && handle ); lent++; }
static unsigned int horizon_server_object_attributes_size( const unsigned char *data, unsigned int size, unsigned int *attr_size )
{
    (void)data; (void)size;
    *attr_size = 0;
    return 0;
}
static unsigned int horizon_server_errno_status( int error )
{
    return error == ENOENT ? 0xc0000034u : error == EEXIST ? 0xc0000035u : 0xc0000001u;
}
static void horizon_report_missing_file( const char *path, unsigned int status,
                                         const struct horizon_create_file_request *request, int error )
{
    (void)path; (void)request; (void)error;
    assert( status );
    missing++;
}
static int horizon_open_file_copy( const char *path ) { (void)path; copies++; return -1; }

/* The card: a file open for writing is not opened again, nor its size read. */
static char writing[256];
static unsigned int card_result;
static unsigned int fsdevGetLastResult( void ) { return card_result; }
static int refused( const char *path )
{
    card_result = 0;
    if (!writing[0] || strcasecmp( path, writing )) return 0;
    card_result = 0xe02;
    errno = EIO;
    return 1;
}
/* What another thread does right after the card has refused an open, once. */
static void (*once_refused)( void );
static unsigned int opens;
static int card_open( const char *path, int flags, int mode )
{
    void (*now)( void ) = once_refused;
    int fd;

    opens++;
    if ((flags & (O_CREAT | O_EXCL)) == (O_CREAT | O_EXCL) && !access( path, F_OK )) { errno = EEXIST; return -1; }
    if (refused( path ))
    {
        once_refused = NULL;
        if (now) now();
        errno = EIO;
        return -1;
    }
    if ((fd = (open)( path, flags, mode )) != -1 && (flags & O_ACCMODE) != O_RDONLY) snprintf( writing, sizeof(writing), "%s", path );
    return fd;
}
static int card_stat( const char *path, struct stat *st ) { return refused( path ) ? -1 : (stat)( path, st ); }
/* The size comes from the card, not with the lock every wait and window call needs. */
static void looked_at( void );
static int card_fstat( int fd, struct stat *st )
{
    assert( !pthread_mutex_trylock( &horizon_server_objects_mutex ) );
    looked_at();
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    return (fstat)( fd, st );
}
#define open(path, flags, mode) card_open( path, flags, mode )
#define fstat(fd, st) card_fstat( fd, st )
#define stat(path, st) card_stat( path, st )

@BODY@

#undef open
#undef fstat
#undef stat
static void looked_at( void ) { assert( horizon_server_closing_files && horizon_server_closing_files->name ); }

static struct horizon_server_connection connection;
static unsigned int descriptors( void )
{
    unsigned int fd, open_ones = 0;

    for (fd = 0; fd < 256; fd++) open_ones += fcntl( fd, F_GETFD ) != -1;
    return open_ones;
}

/* The status, and the handle in *handle. */
static unsigned int create( const char *path, unsigned int access, unsigned int sharing, int disposition, unsigned int *handle )
{
    struct horizon_create_file_request request = { .access = access, .sharing = sharing, .create = disposition };

    assert( !horizon_server_handle_create_file( &connection, (void *)&request, (const void *)path, strlen( path ) ) );
    assert( !pthread_mutex_trylock( &horizon_server_objects_mutex ) );
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    if (handle) *handle = last.create.handle;
    assert( !!last.create.handle == !last.create.header.error );
    return last.create.header.error;
}
/* Another thread closes the file: the handle is gone, the card not told yet. */
static struct horizon_closing_file last_handle;
static char closing_name[256];
static void close_begins( const char *path )
{
    unsigned int i;

    /* The name may be written another way: the card takes no notice of case. */
    for (i = 0; path[i]; i++) closing_name[i] = path[i] >= 'a' && path[i] <= 'z' ? path[i] - 32 : path[i];
    closing_name[i] = 0;
    pthread_mutex_lock( &horizon_server_objects_mutex );
    horizon_server_closing_file_locked( &last_handle, closing_name );
    pthread_mutex_unlock( &horizon_server_objects_mutex );
}
static void close_ends( void )
{
    writing[0] = 0;
    pthread_mutex_lock( &horizon_server_objects_mutex );
    horizon_server_closed_file_locked( &last_handle );
    pthread_mutex_unlock( &horizon_server_objects_mutex );
}
static void *slow_close( void *arg )
{
    (void)arg;
    for (;;)
    {
        unsigned int waiting;

        pthread_mutex_lock( &horizon_server_objects_mutex );
        waiting = horizon_server_closing_waiters;
        pthread_mutex_unlock( &horizon_server_objects_mutex );
        if (waiting) break;
        usleep( 1000 );
    }
    close_ends();
    return NULL;
}
static unsigned int get_fd( unsigned int handle )
{
    struct horizon_get_handle_fd_request request = { .handle = handle };

    assert( !horizon_server_handle_get_handle_fd( &connection, (void *)&request ) );
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    return last.fd.header.error;
}

int main( int argc, char **argv )
{
    unsigned int writer, info, before;
    char file[200], other[200];
    struct stat st;
    int fd;

    assert( argc == 2 && !chdir( argv[1] ) );
    snprintf( file, sizeof(file), "%s/radial.cdb", argv[1] );
    snprintf( other, sizeof(other), "%s/other.bin", argv[1] );
    fd = (open)( other, O_WRONLY | O_CREAT, 0600 );
    assert( fd != -1 && write( fd, "12345", 5 ) == 5 && !close( fd ) );

    /* Nobody writes the file: a descriptor of its own, as before. */
    assert( !create( other, FILE_READ_ATTRIBUTES | SYNCHRONIZE, 7, FILE_OPEN, &info ) );
    assert( horizon_server_find_handle_locked( info )->object->file_fd != -1 && !get_fd( info ) && lent == 1 );

    /* The game writes it, sharing nothing. */
    assert( !create( file, GENERIC_WRITE | SYNCHRONIZE, 0, FILE_OPEN_IF, &writer ) );
    fd = horizon_server_find_handle_locked( writer )->object->file_fd;
    assert( fd != -1 && write( fd, "abcdefg", 7 ) == 7 );
    assert( card_stat( file, &st ) == -1 && errno == EIO );

    /* The attributes are given all the same, without a descriptor... */
    assert( !create( file, FILE_READ_ATTRIBUTES | SYNCHRONIZE, 7, FILE_OPEN, &info ) );
    assert( horizon_server_find_handle_locked( info )->object->file_fd == -1 );
    assert( !horizon_server_find_handle_locked( info )->object->file_is_dir );
    assert( !strcmp( horizon_server_find_handle_locked( info )->object->file_name, file ) );
    /* ...which the client is told as for a folder, so that it asks by name... */
    assert( get_fd( info ) == HORIZON_STATUS_BAD_DEVICE_TYPE && lent == 1 );
    /* ...and that is the size the writer has made of it. */
    memset( &st, 0, sizeof(st) );
    before = descriptors();
    assert( !horizon_stat_open_file( file, &st ) && st.st_size == 7 && S_ISREG( st.st_mode ) );
    /* The card's reason was another one: that is what the caller goes by. */
    card_result = 0;
    errno = EIO;
    assert( horizon_stat_open_file( "/nobody writes this", &st ) == -1 && errno == EIO );
    assert( descriptors() == before );
    /* Setting them, and opening or creating it, are the same. */
    assert( !create( file, FILE_WRITE_ATTRIBUTES | FILE_READ_ATTRIBUTES, 0, FILE_OPEN_IF, NULL ) );
    /* The writer still writes. */
    assert( !get_fd( writer ) && lent == 2 && write( fd, "h", 1 ) == 1 );
    assert( !horizon_stat_open_file( file, &st ) && st.st_size == 8 );
    assert( !missing && !copies );

    /* Whatever touches the data is still the writer's to share. */
    assert( create( file, GENERIC_READ, 7, FILE_OPEN, NULL ) == HORIZON_STATUS_SHARING_VIOLATION );
    assert( create( file, GENERIC_WRITE, 7, FILE_OPEN, NULL ) == HORIZON_STATUS_SHARING_VIOLATION );
    assert( create( file, DELETE, 7, FILE_OPEN, NULL ) == HORIZON_STATUS_SHARING_VIOLATION );
    /* An open that empties the file or wants it new is not one for attributes. */
    assert( create( file, FILE_READ_ATTRIBUTES, 7, FILE_OVERWRITE, NULL ) == HORIZON_STATUS_SHARING_VIOLATION );
    assert( create( file, FILE_READ_ATTRIBUTES, 7, FILE_CREATE, NULL ) == 0xc0000035u );
    assert( missing == 5 && !copies );

    /* Sharing reads, it still cannot be read twice, and a copy is asked for. */
    horizon_server_find_handle_locked( writer )->object->file_sharing = 7;
    assert( create( file, GENERIC_READ, 7, FILE_OPEN, NULL ) == HORIZON_STATUS_SHARING_VIOLATION && copies == 1 );

    /* While another thread gives it a new name it has no descriptor, and its
     * sharing holds all the same: the card is not even asked. */
    {
        struct horizon_server_object *object = horizon_server_find_handle_locked( writer )->object;

        object->file_sharing = 0;
        object->file_moving = 1;
        object->file_fd = -1;
        writing[0] = 0;
        assert( create( file, GENERIC_READ, 7, FILE_OPEN, NULL ) == HORIZON_STATUS_SHARING_VIOLATION && copies == 1 );
        object->file_moving = 0;
        assert( !create( file, GENERIC_READ, 7, FILE_OPEN, NULL ) );
        object->file_fd = fd;
    }

    /* Its last handle closed on another thread, which the card has not heard of
     * yet. The open waits for that, and is made. */
    {
        struct horizon_server_handle_entry *all = horizon_server_handles;
        struct horizon_server_object *shared = horizon_server_shared_files;
        struct horizon_closing_file elsewhere;
        pthread_t closer;

        horizon_server_handles = NULL;
        horizon_server_shared_files = NULL;
        missing = 0;
        snprintf( writing, sizeof(writing), "%s", file );
        close_begins( file );
        /* One of another file is not waited for. */
        pthread_mutex_lock( &horizon_server_objects_mutex );
        horizon_server_closing_file_locked( &elsewhere, other );
        pthread_mutex_unlock( &horizon_server_objects_mutex );
        assert( !pthread_create( &closer, NULL, slow_close, NULL ) );
        opens = 0;
        assert( !create( file, GENERIC_READ, 7, FILE_OPEN, &info ) && opens == 2 && !missing );
        assert( !pthread_join( closer, NULL ) && horizon_server_closing_files == &elsewhere );
        assert( horizon_server_find_handle_locked( info )->object->file_fd != -1 );

        /* It was closed before the open came to look: asked once more, too. */
        snprintf( writing, sizeof(writing), "%s", file );
        close_begins( file );
        once_refused = close_ends;
        opens = 0;
        assert( !create( file, DELETE, 7, FILE_OPEN, NULL ) && opens == 2 );

        /* The same for a look at it by name, which the card had refused. */
        horizon_server_handles = NULL;
        snprintf( writing, sizeof(writing), "%s", file );
        close_begins( file );
        assert( card_stat( file, &st ) == -1 && errno == EIO );
        assert( !pthread_create( &closer, NULL, slow_close, NULL ) );
        memset( &st, 0, sizeof(st) );
        assert( !horizon_stat_open_file( file, &st ) && st.st_size == 8 );
        assert( !pthread_join( closer, NULL ) && horizon_server_closing_files == &elsewhere );
        snprintf( writing, sizeof(writing), "%s", file );
        close_begins( file );
        assert( card_stat( file, &st ) == -1 );
        close_ends();
        assert( !horizon_stat_open_file( file, &st ) && st.st_size == 8 );
        /* Deleted by that close: it is not there, and the program is told so. */
        assert( refused( file ) == 0 && !link( file, "kept" ) );
        snprintf( writing, sizeof(writing), "%s", file );
        assert( card_stat( file, &st ) == -1 && !unlink( file ) );
        writing[0] = 0;
        assert( horizon_stat_open_file( file, &st ) == -1 && errno == ENOENT );
        assert( !rename( "kept", file ) );

        /* Nothing was closed: refused, and asked once. */
        snprintf( writing, sizeof(writing), "%s", file );
        opens = 0;
        assert( create( file, DELETE, 7, FILE_OPEN, NULL ) == HORIZON_STATUS_SHARING_VIOLATION && opens == 1 );
        /* Another file was: the card still refuses, and is not asked for ever. */
        once_refused = close_ends;
        close_begins( other );
        opens = 0;
        snprintf( writing, sizeof(writing), "%s", file );
        assert( !create( file, DELETE, 7, FILE_OPEN, NULL ) && opens == 2 );   /* close_ends lets it go */
        pthread_mutex_lock( &horizon_server_objects_mutex );
        horizon_server_closed_file_locked( &elsewhere );
        pthread_mutex_unlock( &horizon_server_objects_mutex );
        assert( !horizon_server_closing_files && !horizon_server_closing_waiters );

        /* A look at the file's size takes a descriptor of its own, which is
         * among them until it is closed. */
        horizon_server_handles = all;
        horizon_server_shared_files = shared;
        info = horizon_server_files_closed;
        assert( !horizon_stat_open_file( file, &st ) && horizon_server_files_closed == info + 1 && !horizon_server_closing_files );
    }

    /* Written by something the server has no handle of: refused as before. */
    snprintf( writing, sizeof(writing), "%s", other );
    horizon_server_handles = NULL;
    assert( create( other, FILE_READ_ATTRIBUTES, 7, FILE_OPEN, NULL ) == HORIZON_STATUS_SHARING_VIOLATION );
    /* A file object that has neither a descriptor nor a name is none. */
    pthread_mutex_lock( &horizon_server_objects_mutex );
    info = horizon_server_create_handle_locked( HORIZON_SERVER_OBJECT_FILE )->handle;
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    assert( get_fd( info ) == HORIZON_STATUS_OBJECT_TYPE_MISMATCH );
    printf( "a file being written can be opened for its attributes, which come from the handle that writes; "
            "its data stays the writer's to share; an open or a look by name waits for a close under way\n" );
    return 0;
}
'''

body = horizon[horizon.index('struct horizon_closing_file\n{'):horizon.index('static unsigned int horizon_server_close_object_handle(')] + \
    function(horizon, 'static unsigned int horizon_server_file_open_flags(') + \
    function(horizon, 'static struct horizon_server_handle_entry *horizon_server_find_file_handle_locked(') + \
    function(horizon, 'int horizon_stat_open_file(') + \
    function(horizon, 'static int horizon_server_handle_create_file(') + \
    function(horizon, 'static int horizon_server_handle_get_handle_fd(')

with tempfile.TemporaryDirectory() as tmp:
    tmp = Path(tmp)
    source = tmp / 'open_for_attributes.c'
    source.write_text(harness.replace('@BODY@', body))
    binary = tmp / 'open_for_attributes'
    subprocess.run(['cc', '-std=gnu11', '-g', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined',
                    '-pthread', '-I', str(root / 'dlls/ntdll/unix'), '-o', str(binary), str(source)], check=True)
    out = subprocess.run([str(binary), str(tmp)], check=True, stdout=subprocess.PIPE, text=True, timeout=60, env={'ASAN_OPTIONS': 'detect_leaks=0'})
    print(out.stdout.strip())
