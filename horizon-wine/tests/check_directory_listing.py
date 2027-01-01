#!/usr/bin/env python3
"""A directory's listing (horizon.c horizon_server_handle_query_directory_file),
run on a computer as the server has it, over a real directory. Since Carafe's
0181 the directory stays open between queries (object->dir_stream) and each
query goes on where the last one stopped, instead of reopening it and reading
it again from the start up to the entry asked for, which made a listing of n
files read n*n/2 of them. What a program sees must not change: ".", ".." and
every file once, in one pass; an entry that did not fit the reply comes again;
the end is STATUS_NO_MORE_FILES (STATUS_NO_SUCH_FILE when nothing at all came);
restart_scan starts over; and a macOS resource fork (._NAME) whose file is
there is kept out. The card is read without the lock every wait, event and
window call of the program needs, and a handle closed meanwhile by another
thread takes the directory with it only once the query is done. What the card
said of a name with its name goes behind it: of every folder, and of a file
only past the first 128, and never where a program may look for the newest."""
from pathlib import Path
import re
import subprocess
import sys
import tempfile

root = Path(sys.argv[1]).resolve() if len(sys.argv) > 1 else Path(__file__).resolve().parents[2]
horizon = (root / 'dlls/ntdll/unix/horizon.c').read_text()
access = (root / 'dlls/ntdll/unix/horizon_file_access.h').read_text()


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


statuses = '\n'.join(re.findall(r'^#define HORIZON_STATUS_(?:SUCCESS|INVALID_HANDLE|INVALID_PARAMETER|NO_MEMORY|'
                                r'OBJECT_TYPE_MISMATCH|INFO_LENGTH_MISMATCH) .*$', horizon, re.M))
harness = r'''
#include <assert.h>
#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
typedef unsigned short WCHAR;
typedef unsigned int DWORD;
#define horizon_trace(...) ((void)sizeof(printf( __VA_ARGS__ )))
''' + statuses + '\n' + struct('horizon_server_request_header') + struct('horizon_server_reply_header') + \
    struct('horizon_directory_file_entry') + struct('horizon_directory_listed') + struct('horizon_query_directory_file_request') + \
    struct('horizon_query_directory_file_reply') + r'''
enum { HORIZON_SERVER_OBJECT_OTHER, HORIZON_SERVER_OBJECT_FILE };
struct horizon_server_object
{
    int type;
    unsigned int refs;
    int file_is_dir;
    char *file_name;
    unsigned int dir_enum_index;
    int dir_queried;
    DIR *dir_stream;
    struct dirent *dir_pending;
    struct horizon_directory_listed dir_listed;
    int dir_exhausted;
    WCHAR *dir_mask;
    unsigned int dir_mask_len;
};
struct horizon_server_handle_entry { struct horizon_server_object *object; };
struct horizon_server_connection { int reply_fd; };
static pthread_mutex_t horizon_server_objects_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t horizon_server_files_mutex = PTHREAD_MUTEX_INITIALIZER;
static struct horizon_server_object object;
static struct horizon_server_handle_entry entry = { &object };
static unsigned int opens, reported_forks;
static unsigned int last_error, last_total;
static char last_name[256];
static struct horizon_directory_listed last_listed;
static int card_tells;   /* whether readdir was of the card */
static int wine_nx_sd_listed( unsigned int *dir, unsigned long long *size )
{
    if (!card_tells) return 0;
    *dir = card_tells == 2;
    *size = 0x123456789ull;
    return 1;
}

static int closed, unlisted, ended, freed;
static struct horizon_server_handle_entry *horizon_server_find_handle_locked( unsigned int handle )
{ return handle == 1 && !closed ? &entry : NULL; }
static void horizon_server_unlist_file_locked( struct horizon_server_object *file )
{ assert( file == &object && !file->refs ); unlisted++; }
struct horizon_closing_file { int closing; };
static int horizon_server_deletes_file( const struct horizon_server_object *file )
{ assert( file == &object && unlisted == 1 ); return 0; }
static void horizon_server_closing_file_locked( struct horizon_closing_file *file, const char *name, int deletes )
{ assert( name == object.file_name && !deletes ); file->closing = 1; }
static unsigned int horizon_server_end_file( struct horizon_server_object *file, struct horizon_closing_file *closing )
{ assert( file == &object && closing->closing == 1 ); closing->closing = 2; ended++; return 0; }
static void horizon_server_closed_file_locked( struct horizon_closing_file *file )
{ assert( file->closing == 2 && ended == 1 && !freed ); file->closing = 0; }
static void horizon_server_free_object( struct horizon_server_object *file )
{ assert( file == &object && ended == 1 ); freed++; }
static unsigned int horizon_server_errno_status( int error ) { return 0xc0010000u | error; }
static void wine_nx_runtime_trace( const char *line ) { (void)line; }
/* ASCII is enough for the names this makes. */
static int RtlUTF8ToUnicodeN( WCHAR *dst, DWORD dst_bytes, DWORD *bytes, const char *src, DWORD src_len )
{
    DWORD i;
    for (i = 0; i < src_len && (!dst || (i + 1) * 2 <= dst_bytes); i++) if (dst) dst[i] = (unsigned char)src[i];
    *bytes = src_len * 2;
    return 0;
}
static int RtlUnicodeToUTF8N( char *dst, DWORD dst_bytes, DWORD *bytes, const WCHAR *src, DWORD src_bytes )
{
    DWORD i;
    for (i = 0; i < src_bytes / 2 && i < dst_bytes; i++) dst[i] = (char)src[i];
    *bytes = i;
    return 0;
}
/* A mask of "*" and "?" only, enough to see that the mask is used. */
static int match( const WCHAR *name, unsigned int len, const WCHAR *mask, unsigned int mask_len )
{
    if (!mask_len) return !len;
    if (*mask == '*') return match( name, len, mask + 1, mask_len - 1 ) || (len && match( name + 1, len - 1, mask, mask_len ));
    return len && (*mask == '?' || *mask == *name) && match( name + 1, len - 1, mask + 1, mask_len - 1 );
}
int horizon_directory_name_matches( const WCHAR *name, unsigned int length, const WCHAR *mask, unsigned int mask_bytes )
{ return match( name, length, mask, mask_bytes / 2 ); }
static int horizon_server_write_reply( int fd, const void *reply, unsigned int size, const void *data, unsigned int data_size )
{
    const struct horizon_query_directory_file_reply *r = reply;
    unsigned int i, len;
    (void)fd; (void)size;
    last_error = r->header.error;
    last_total = r->total_len;
    last_name[0] = 0;
    memset( &last_listed, 0, sizeof(last_listed) );
    if (data && data_size)
    {
        len = *(const unsigned int *)data / 2;
        for (i = 0; i < len && i < sizeof(last_name) - 1; i++)
            last_name[i] = (char)((const WCHAR *)((const char *)data + sizeof(unsigned int)))[i];
        last_name[i] = 0;
        i = (sizeof(unsigned int) + len * 2 + 3) & ~3;
        if (data_size > i)
        {
            assert( data_size == i + sizeof(last_listed) );
            memcpy( &last_listed, (const char *)data + i, sizeof(last_listed) );
        }
    }
    return 0;
}
/* Asked of the card with the lock of the files, not that of all objects. */
static int close_meanwhile;
static void card_request( void )
{
    assert( pthread_mutex_trylock( &horizon_server_files_mutex ) == EBUSY );
    assert( !pthread_mutex_trylock( &horizon_server_objects_mutex ) );
    if (close_meanwhile)
    {
        /* Another thread closes the only handle. */
        close_meanwhile = 0;
        closed = 1;
        assert( --object.refs == 1 );
    }
    pthread_mutex_unlock( &horizon_server_objects_mutex );
}
#define opendir( name ) (card_request(), opens++, opendir( name ))
#define readdir( dir ) (card_request(), readdir( dir ))
#define closedir( dir ) (card_request(), closedir( dir ))
''' + function(horizon, 'static struct horizon_server_object *horizon_server_use_file') + \
    function(horizon, 'static void horizon_server_done_with_file') + \
    function(access, 'static inline unsigned int horizon_dir_scan_end_status') + \
    function(access, 'static inline char *horizon_dir_entry_path') + \
    function(horizon, 'static unsigned int horizon_server_utf16_name_len') + \
    function(horizon, 'static void horizon_server_write_utf16_name') + \
    function(horizon, 'static WCHAR *horizon_server_dir_mask_from_utf16') + \
    function(horizon, 'static int horizon_dir_entry_is_resource_fork') + \
    function(horizon, 'static void horizon_report_resource_fork').replace(
        'if (reported) return;', 'reported_forks++; if (reported) return;') + \
    re.search(r'^#define HORIZON_DIR_TIMED_FILES .*$', horizon, re.M)[0] + '\n' + \
    function(horizon, 'static int horizon_dir_times_unwanted') + \
    function(horizon, 'static int horizon_server_handle_query_directory_file') + r'''
#undef closedir
#define FILES 300
static unsigned int query( int restart, unsigned int reply_size, const char *mask )
{
    struct horizon_query_directory_file_request request = { { 0, 0, reply_size }, 1, (unsigned int)restart, {0} };
    struct horizon_server_connection connection = { -1 };
    unsigned char wide[64];
    unsigned int n = mask ? strlen( mask ) : 0, i;
    for (i = 0; i < n; i++) { wide[2 * i] = (unsigned char)mask[i]; wide[2 * i + 1] = 0; }
    horizon_server_handle_query_directory_file( &connection, (const unsigned char *)&request, wide, n * 2 );
    return last_error;
}

/* How many of a whole listing came with what the card said of them. */
static unsigned int told( const char *mask )
{
    unsigned int count = 0, place, status = query( 1, 560, mask );

    for (place = 0; !status; place++, status = query( 0, 560, NULL ))
    {
        if (!last_listed.known) continue;
        assert( last_name[0] == 'f' && last_listed.size_low == 0x23456789 && last_listed.size_high == 1 );
        assert( last_listed.dir == (card_tells == 2) && (last_listed.dir || place >= HORIZON_DIR_TIMED_FILES + 2) );
        count++;
    }
    assert( status == 0x80000006u );
    return count;
}

int main( int argc, char **argv )
{
    static int seen[FILES];
    unsigned int i, got = 0, opens_before;
    char path[512];
    FILE *f;

    assert( argc == 2 );
    for (i = 0; i < FILES; i++)
    {
        snprintf( path, sizeof(path), "%s/file%03u.dat", argv[1], i );
        assert( (f = fopen( path, "w" )) );
        fclose( f );
    }
    snprintf( path, sizeof(path), "%s/._file007.dat", argv[1] );   /* its file is there: kept out */
    assert( (f = fopen( path, "w" )) );
    fclose( f );
    object.type = HORIZON_SERVER_OBJECT_FILE;
    object.refs = 1;
    object.file_is_dir = 1;
    object.file_name = argv[1];

    /* ".", "..", then every file once; the directory is opened once. */
    assert( query( 0, 512, NULL ) == HORIZON_STATUS_SUCCESS && !strcmp( last_name, "." ) );
    assert( query( 0, 512, NULL ) == HORIZON_STATUS_SUCCESS && !strcmp( last_name, ".." ) );
    for (;;)
    {
        unsigned int status = query( 0, 512, NULL ), n;
        if (status) { assert( status == 0x80000006u ); break; }
        assert( sscanf( last_name, "file%3u.dat", &n ) == 1 && n < FILES && !seen[n] );
        seen[n] = 1;
        got++;
        /* An entry that does not fit comes again, whole, at the next query. */
        if (got == 100)
        {
            char held[256];
            assert( query( 0, 4, NULL ) == HORIZON_STATUS_INFO_LENGTH_MISMATCH && last_total );
            assert( query( 0, 512, NULL ) == HORIZON_STATUS_SUCCESS );
            strcpy( held, last_name );
            assert( sscanf( held, "file%3u.dat", &n ) == 1 && !seen[n] );
            seen[n] = 1;
            got++;
        }
    }
    assert( got == FILES && opens == 1 && reported_forks == 1 );
    assert( !object.dir_stream && object.dir_exhausted );
    /* Asked again after the end: still the end, nothing reopened. */
    assert( query( 0, 512, NULL ) == 0x80000006u && opens == 1 );

    /* restart_scan starts over, with a mask this time. */
    opens_before = opens;
    assert( query( 1, 512, "file01?.dat" ) == HORIZON_STATUS_SUCCESS && !strncmp( last_name, "file01", 6 ) );
    for (got = 1; !query( 0, 512, NULL ); got++) assert( !strncmp( last_name, "file01", 6 ) );
    assert( got == 10 && opens == opens_before + 1 );
    assert( object.refs == 1 && !ended );

    /* What the card said of a name, where it will do. */
    assert( !told( "*" ) );
    card_tells = 1;
    assert( told( "*" ) == FILES - HORIZON_DIR_TIMED_FILES && told( "*.*" ) == FILES - HORIZON_DIR_TIMED_FILES );
    assert( !told( "*.dat" ) );
    assert( !horizon_dir_times_unwanted( "sdmc:/game/SaveGames/", NULL, 0, 1000 ) );
    assert( !horizon_dir_times_unwanted( "sdmc:/switch/wine/drive_c/users/steamuser/", NULL, 0, 1000 ) );
    assert( horizon_dir_times_unwanted( "sdmc:/game/textures/", NULL, 0, 1000 ) );
    card_tells = 2;
    assert( told( "*" ) == FILES );
    /* No room for it: the name alone, as ever. */
    assert( !query( 1, 560, "*" ) && !query( 0, 560, NULL ) && !query( 0, 32, NULL ) && last_name[0] == 'f' && !last_listed.known );
    card_tells = 0;

    /* What is no directory, or no file at all, is told so; nothing stays locked. */
    object.file_is_dir = 0;
    assert( query( 0, 512, NULL ) == HORIZON_STATUS_OBJECT_TYPE_MISMATCH );
    object.file_is_dir = 1;
    object.type = HORIZON_SERVER_OBJECT_OTHER;
    assert( query( 0, 512, NULL ) == HORIZON_STATUS_OBJECT_TYPE_MISMATCH );
    object.type = HORIZON_SERVER_OBJECT_FILE;

    /* Closed by another thread in the middle of a query: the query still gets
     * its answer, and the directory goes with its end. */
    close_meanwhile = 1;
    assert( query( 1, 512, "file02?.dat" ) == HORIZON_STATUS_SUCCESS && !strncmp( last_name, "file02", 6 ) );
    assert( ended == 1 && freed == 1 && !object.refs );
    assert( query( 0, 512, NULL ) == HORIZON_STATUS_INVALID_HANDLE && ended == 1 );
    assert( !pthread_mutex_trylock( &horizon_server_files_mutex ) && !pthread_mutex_trylock( &horizon_server_objects_mutex ) );
    if (object.dir_stream) closedir( object.dir_stream );
    free( object.dir_mask );
    printf( "%u files once each in one pass over one open directory; a held entry, the end, a restart, a mask, a handle closed meanwhile and what the card said with a name\n",
            FILES );
    return 0;
}
'''
with tempfile.TemporaryDirectory(prefix='directory-listing-') as temp:
    source, exe, listed = Path(temp) / 'listing.c', Path(temp) / 'listing', Path(temp) / 'dir'
    listed.mkdir()
    source.write_text(harness)
    subprocess.run(['cc', '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function', '-Wno-address',
                    '-fsanitize=address,undefined', '-pthread', str(source), '-o', str(exe)], check=True)
    out = subprocess.run([str(exe), str(listed)], check=True, capture_output=True, text=True).stdout.strip()
print('directory listing: ' + out)
