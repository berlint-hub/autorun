#!/usr/bin/env python3
"""A regular file's descriptor is lent to the client, not copied: the actual
get_handle_fd handler answers HORIZON_FD_LENT with the file object's own
descriptor, the actual fd cache of server.c keeps it for the handle without
ever closing it, so reads and writes after the first ask the server nothing,
and the actual rename handler has the client forget it for every handle of the
object before it closes and reopens the file. Mappings still get a copy each
time, sockets a cached copy that is the cache's to close. The rename and a new
length are asked of the card without the lock every wait, event and window call
of the program needs; a thread that wants the file's descriptor meanwhile waits
for the new one, and a file the card refused the end of is not moved over a
whole one. A rename the card refuses because another thread is just closing the
file, or the one it is to replace, waits for that and is made then. Host
files."""
from pathlib import Path
import re
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
server = (root / 'dlls/ntdll/unix/server.c').read_text()
horizon = (root / 'dlls/ntdll/unix/horizon.c').read_text()
private = (root / 'dlls/ntdll/unix/horizon_private.h').read_text()

def function(source, name):
    start = source.index(name)
    brace = source.index('{', start)
    depth, end = 1, brace + 1
    while depth:
        depth += (source[end] == '{') - (source[end] == '}')
        end += 1
    return source[start:end]

def struct(source, name):
    return function(source, 'struct ' + name + '\n{') + ';\n'

# The client's fd cache, union fd_cache_entry through horizon_client_forget_fd.
cache = server[server.index('union fd_cache_entry\n'):
               server.index('/***********************************************************************\n *           server_get_unix_fd')]
lent = re.search(r'^#define HORIZON_FD_LENT .*$', private, re.M).group(0)
fd_types = '\n'.join(re.findall(r'^#define HORIZON_FD_TYPE_\w+ .*$', horizon, re.M))
rename = function(horizon, 'static unsigned int horizon_server_rename_file(')
# Forgotten before the descriptor goes, for every handle of the object.
assert rename.index('horizon_client_forget_fd( entry->handle )') < rename.index('close( fd )')

fixture = r'''
#include <assert.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>
#include "horizon_file_access.h"

typedef int64_t LONG64;
typedef int BOOL;
typedef int NTSTATUS;
typedef void *HANDLE;
typedef unsigned int obj_handle_t;
#define TRUE 1
#define FALSE 0
#define C_ASSERT(e) _Static_assert(e, #e)
#define STATUS_SUCCESS 0
#define STATUS_INVALID_HANDLE ((NTSTATUS)0xc0000008)
#define STATUS_ACCESS_DENIED ((NTSTATUS)0xc0000022)
#define STATUS_TOO_MANY_OPENED_FILES ((NTSTATUS)0xc000011f)
#define FILE_READ_DATA 1
#define FILE_WRITE_DATA 2
#define FILE_APPEND_DATA 4
enum server_fd_type { FD_TYPE_INVALID, FD_TYPE_FILE, FD_TYPE_DIR, FD_TYPE_SOCKET, FD_TYPE_SERIAL,
                      FD_TYPE_PIPE, FD_TYPE_MAILSLOT, FD_TYPE_CHAR, FD_TYPE_DEVICE, FD_TYPE_NB_TYPES };
#define wine_server_obj_handle(h) ((obj_handle_t)(uintptr_t)(h))
#define wine_server_ptr_handle(h) ((HANDLE)(uintptr_t)(h))
#define ULongToHandle(h) ((HANDLE)(uintptr_t)(h))
#define H(h) ULongToHandle(h)
static LONG64 interlocked_xchg64( LONG64 *dest, LONG64 value )
{
    return __atomic_exchange_n( dest, value, __ATOMIC_SEQ_CST );
}
static LONG64 InterlockedCompareExchange64( LONG64 *dest, LONG64 xchg, LONG64 compare )
{
    __atomic_compare_exchange_n( dest, &compare, xchg, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST );
    return compare;
}
static void *anon_mmap_alloc( size_t size, int prot )
{
    return mmap( NULL, size, prot, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0 );
}
#define FIXME(...) ((void)0)
static pthread_mutex_t fd_cache_mutex = PTHREAD_MUTEX_INITIALIZER;
static void server_enter_uninterrupted_section( pthread_mutex_t *mutex, sigset_t *sigset )
{
    (void)sigset;
    pthread_mutex_lock( mutex );
}
static void server_leave_uninterrupted_section( pthread_mutex_t *mutex, sigset_t *sigset )
{
    (void)sigset;
    pthread_mutex_unlock( mutex );
}
''' + lent + '\n' + fd_types + r'''

/* The in-process server, as far as these handlers see it. */
#define HORIZON_STATUS_SUCCESS 0
#define HORIZON_STATUS_INVALID_HANDLE 0xc0000008u
#define HORIZON_STATUS_INVALID_PARAMETER 0xc000000du
#define HORIZON_STATUS_NO_MEMORY 0xc0000017u
#define HORIZON_STATUS_OBJECT_TYPE_MISMATCH 0xc0000024u
#define HORIZON_STATUS_OBJECT_PATH_SYNTAX_BAD 0xc000003bu
#define HORIZON_STATUS_SHARING_VIOLATION 0xc0000043u
#define HORIZON_STATUS_NOT_SUPPORTED 0xc00000bbu
#define HORIZON_STATUS_FILE_IS_A_DIRECTORY 0xc00000bau
#define HORIZON_STATUS_BAD_DEVICE_TYPE 0xc00000cbu
enum { HORIZON_SERVER_OBJECT_FILE = 1, HORIZON_SERVER_OBJECT_MAPPING, HORIZON_SERVER_OBJECT_SOCK,
       HORIZON_SERVER_OBJECT_NAMED_PIPE, HORIZON_SERVER_OBJECT_DEVICE };
#define horizon_trace(...) ((void)0)
''' + struct(horizon, 'horizon_server_request_header') + struct(horizon, 'horizon_server_reply_header') + \
    struct(horizon, 'horizon_get_handle_fd_request') + struct(horizon, 'horizon_get_handle_fd_reply') + \
    struct(horizon, 'horizon_set_fd_name_info_request') + struct(horizon, 'horizon_set_fd_eof_info_request') + r'''
struct horizon_server_object { int type, file_fd, file_is_dir, file_is_null, file_moving, file_delete; unsigned int refs, file_access, file_options; char *file_name; };
struct horizon_server_handle_entry { unsigned int handle, owner_pid; struct horizon_server_object *object;
                                     struct horizon_server_handle_entry *next; };
static struct horizon_server_handle_entry *horizon_server_handles;
/* Only the root process caches descriptors (Carafe 0173): the program here is
 * the root, and its thread says so. */
static unsigned int horizon_server_root_pid = 0x20;
unsigned int horizon_guest_root_pid( void ) { return horizon_server_root_pid; }
typedef struct { struct { HANDLE UniqueProcess, UniqueThread; } ClientId; } TEB;
static TEB test_teb = { { (HANDLE)0x20, (HANDLE)4 } };
static TEB *NtCurrentTeb( void ) { return &test_teb; }
#define HandleToULong(h) ((unsigned int)(uintptr_t)(h))
static pthread_mutex_t horizon_server_objects_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t horizon_server_files_mutex = PTHREAD_MUTEX_INITIALIZER;
/* No handle is closed in the middle of a request here (check_directory_listing.py). */
static void horizon_server_unlist_file_locked( struct horizon_server_object *object ) { (void)object; assert( 0 ); }
static void horizon_server_free_object( struct horizon_server_object *object ) { (void)object; assert( 0 ); }
static struct horizon_server_handle_entry *horizon_server_find_handle_locked( unsigned int handle )
{
    struct horizon_server_handle_entry *entry;

    for (entry = horizon_server_handles; entry; entry = entry->next)
        if (entry->handle == handle) return entry;
    return NULL;
}
struct horizon_server_connection { struct horizon_get_handle_fd_reply *direct_reply; int reply_fd; };
static void horizon_server_sync_lock( const struct horizon_server_connection *connection )
{
    (void)connection;
    pthread_mutex_lock( &horizon_server_objects_mutex );
}
static int horizon_server_sync_reply( struct horizon_server_connection *connection, const void *reply,
                                      size_t reply_size, const void *data, size_t data_size )
{
    assert( reply_size == sizeof(*connection->direct_reply) && !data && !data_size );
    memcpy( connection->direct_reply, reply, reply_size );
    return 0;
}
static unsigned int written_status;
static int horizon_server_write_status( int fd, unsigned int status )
{
    (void)fd;
    written_status = status;
    return 0;
}
static unsigned int card_result;
static unsigned int fsdevGetLastResult( void ) { return card_result; }
#define HORIZON_STATUS_ACCESS_DENIED 0xc0000022u
struct horizon_memfile;
static struct horizon_memfile *horizon_memfile_from_fd( int fd ) { (void)fd; return NULL; }
@CLOSING@
static unsigned int horizon_server_end_file( struct horizon_server_object *object, struct horizon_closing_file *closing )
{
    (void)object; (void)closing; assert( 0 );
}
static unsigned int horizon_server_errno_status( int error ) { return 0xc0000000u | error; }

/* The queue to the client: one descriptor in flight at a time. */
struct horizon_pipe;
static struct horizon_fd_queue { int unused; } horizon_server_to_client_fds;
static const struct horizon_pipe *horizon_fd_server_owner( void ) { return NULL; }
static int queued_fd = -1;
static unsigned int queued_handle;
static void horizon_fd_queue_push( struct horizon_fd_queue *queue, int fd, unsigned int handle,
                                   const struct horizon_pipe *owner )
{
    assert( queue == &horizon_server_to_client_fds && !owner && queued_fd == -1 );
    queued_fd = fd;
    queued_handle = handle;
}

/* The client's way to the server: the direct get_handle_fd call. */
static int horizon_server_handle_get_handle_fd( struct horizon_server_connection *connection,
                                                const unsigned char *message );
struct get_handle_fd_request { obj_handle_t handle; };
struct get_handle_fd_reply { int type; int cacheable; unsigned int access; unsigned int options; };
static struct get_handle_fd_reply last_reply;
static int server_calls;
#define SERVER_START_REQ(type) do { struct type##_request req_storage = { 0 }, *req = &req_storage; \
                                    struct type##_reply *reply = &last_reply;
#define SERVER_END_REQ } while (0)
static NTSTATUS wine_server_call( struct get_handle_fd_request *req )
{
    struct horizon_get_handle_fd_request request = { .handle = req->handle };
    struct horizon_get_handle_fd_reply reply;
    struct horizon_server_connection connection = { &reply, -1 };

    server_calls++;
    assert( !horizon_server_handle_get_handle_fd( &connection, (const unsigned char *)&request ) );
    last_reply.type = reply.type;
    last_reply.cacheable = reply.cacheable;
    last_reply.access = reply.access;
    last_reply.options = reply.options;
    return reply.header.error;
}
static int wine_server_receive_fd( obj_handle_t *handle )
{
    int fd = queued_fd;

    assert( fd != -1 );
    *handle = queued_handle;
    queued_fd = -1;
    return fd;
}
'''

# The card's rename does not replace a file, and can be refused. It is asked
# with the lock of the files, not with that of all objects.
card = r'''
static const char *refuse, *open_elsewhere;
static int fat, refuse_close = -1;
static int refusals, refuse_opens;   /* how many times the card finds the file open, or every time */
static int locked( const char *path )
{
    card_result = 0;
    if (!open_elsewhere || strcmp( path, open_elsewhere )) return 0;
    if (refusals && !--refusals) open_elsewhere = NULL;
    card_result = 0xe02;
    errno = EIO;
    return 1;
}
static unsigned int card_requests;
static void (*rename_at_card)( void );   /* what another thread does meanwhile, once */
static void (*close_meanwhile)( void );
static void card_request( void )
{
    card_requests++;
    assert( pthread_mutex_trylock( &horizon_server_files_mutex ) == EBUSY );
    assert( !pthread_mutex_trylock( &horizon_server_objects_mutex ) );
    pthread_mutex_unlock( &horizon_server_objects_mutex );
}
static int card_close( int fd )
{
    void (*now)( void ) = close_meanwhile;
    int ret;

    card_request();
    close_meanwhile = NULL;
    if (now) now();
    ret = close( fd );
    if (fd == refuse_close) return errno = ENOSPC, -1;
    return ret;
}
static int card_open( const char *path, int flags )
{
    card_request();
    if (!refuse_opens) return open( path, flags );
    refuse_opens--;
    card_result = 0xe02;
    errno = EIO;
    return -1;
}
static int card_stat( const char *path, struct stat *st ) { card_request(); return locked( path ) ? -1 : stat( path, st ); }
static int card_unlink( const char *path ) { card_request(); return locked( path ) ? -1 : unlink( path ); }
static int card_ftruncate( int fd, off_t size ) { card_request(); return ftruncate( fd, size ); }
static int fat_rename( const char *from, const char *to )
{
    void (*now)( void ) = rename_at_card;

    card_request();
    rename_at_card = NULL;
    if (now) now();
    /* Who finds no file by the name knows that one is about to be there. */
    if (fat || strstr( to, ".old-" ) || strstr( from, ".old-" )) assert( horizon_server_replacements & 1 );
    if (locked( from ) || locked( to )) return -1;
    if (fat && refuse && !strcmp( from, refuse )) return errno = EACCES, -1;
    if (fat && !access( to, F_OK )) return errno = EEXIST, -1;
    return rename( from, to );
}
static void write_text( const char *path, const char *text )
{
    FILE *file = fopen( path, "w" );
    assert( file && fputs( text, file ) >= 0 && !fclose( file ) );
}
static const char *read_text( const char *path )
{
    static char text[2][32];
    static unsigned int turn;
    FILE *file = fopen( path, "r" );
    assert( file && fgets( text[++turn & 1], 32, file ) && !fclose( file ) );
    return text[turn & 1];
}
static unsigned int count_files( const char *path )
{
    DIR *dir = opendir( path );
    unsigned int count = 0;
    assert( dir );
    while (readdir( dir )) count++;
    closedir( dir );
    return count - 2;
}
#define rename fat_rename
#define stat( path, st ) card_stat( path, st )
#define unlink card_unlink
#define ftruncate card_ftruncate
#define close card_close
#define open card_open
'''
own = ''.join('#undef %s\n' % name for name in ('rename', 'stat', 'unlink', 'ftruncate', 'close', 'open'))

tests = r'''
static struct horizon_server_handle_entry entries[16];
static unsigned int nentries;
static void add_handle( unsigned int handle, struct horizon_server_object *object )
{
    struct horizon_server_handle_entry *entry = &entries[nentries++];

    entry->handle = handle;
    entry->owner_pid = horizon_server_root_pid;
    entry->object = object;
    entry->next = horizon_server_handles;
    horizon_server_handles = entry;
}
static int is_open( int fd ) { return fcntl( fd, F_GETFD ) != -1; }

/* A thread that reads the file while another one renames it. */
static pthread_t reader;
static int reader_fd = -1, reader_calls, reader_waits;
static struct horizon_server_object *renamed;
static void *read_meanwhile( void *arg )
{
    struct horizon_get_handle_fd_request request = { .handle = 0x108 };
    struct horizon_get_handle_fd_reply reply;
    struct horizon_server_connection connection = { &reply, -1 };

    (void)arg;
    pthread_mutex_lock( &horizon_server_objects_mutex );
    assert( renamed->file_moving && renamed->file_fd == -1 );
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    __atomic_store_n( &reader_waits, 1, __ATOMIC_SEQ_CST );
    assert( !horizon_server_handle_get_handle_fd( &connection, (const unsigned char *)&request ) );
    assert( !reply.header.error && reply.type == HORIZON_FD_TYPE_FILE );
    reader_fd = queued_fd;
    __atomic_store_n( &reader_calls, 1, __ATOMIC_SEQ_CST );
    return NULL;
}
static void start_reader( void )
{
    assert( !pthread_create( &reader, NULL, read_meanwhile, NULL ) );
    while (!__atomic_load_n( &reader_waits, __ATOMIC_SEQ_CST )) usleep( 1000 );
    usleep( 30000 );
    assert( !__atomic_load_n( &reader_calls, __ATOMIC_SEQ_CST ) );
}
/* A thread that was refused the file while another one renames it. */
static int asked_again;
static void *ask_meanwhile( void *arg )
{
    unsigned int asked = 0;

    assert( horizon_server_ask_again( arg, NULL, 1, NULL, &asked ) == 1 && asked == 1 );
    assert( !renamed->file_moving && renamed->file_fd != -1 );
    __atomic_store_n( &asked_again, 1, __ATOMIC_SEQ_CST );
    return NULL;
}
static unsigned int waiters( void )
{
    unsigned int waiting;

    pthread_mutex_lock( &horizon_server_objects_mutex );
    waiting = horizon_server_closing_waiters;
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    return waiting;
}
static void start_asker( void )
{
    assert( !pthread_create( &reader, NULL, ask_meanwhile, renamed->file_name ) );
    while (!waiters()) usleep( 1000 );
    assert( !__atomic_load_n( &asked_again, __ATOMIC_SEQ_CST ) );
}
/* Another thread closes the last handle of a file, which takes the card a while:
 * until somebody waits for it. */
static struct horizon_closing_file last_handle;
static void close_begins( const char *path )
{
    open_elsewhere = path;
    pthread_mutex_lock( &horizon_server_objects_mutex );
    horizon_server_closing_file_locked( &last_handle, path, 0 );
    pthread_mutex_unlock( &horizon_server_objects_mutex );
}
static void *close_ends( void *arg )
{
    (void)arg;
    while (!waiters()) usleep( 1000 );
    open_elsewhere = NULL;
    pthread_mutex_lock( &horizon_server_objects_mutex );
    horizon_server_closed_file_locked( &last_handle );
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    return NULL;
}
/* Or it has closed the file and deletes it, by the name the rename gives to another. */
static void *deletes( void *path )
{
    while (!waiters()) usleep( 1000 );
    assert( !card_requests && !strcmp( read_text( path ), "old save" ) && !unlink( path ) );
    pthread_mutex_lock( &horizon_server_objects_mutex );
    horizon_server_closed_file_locked( &last_handle );
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    return NULL;
}
/* Somebody looks at the old file as soon as it has its other name. */
static const char *stepped_aside;
static void look_at_old( void ) { open_elsewhere = stepped_aside; }
static void when_aside( void ) { rename_at_card = look_at_old; }
static ino_t inode( int fd ) { struct stat st; assert( !fstat( fd, &st ) ); return st.st_ino; }

int main( void )
{
    char dir[] = "/tmp/wine-nx-lent-XXXXXX", a[64], b[64], ro[64], aside[80], buf[16];
    struct horizon_server_object file = { .type = HORIZON_SERVER_OBJECT_FILE }, other = { .type = HORIZON_SERVER_OBJECT_FILE };
    struct horizon_server_object readonly = { .type = HORIZON_SERVER_OBJECT_FILE }, mapping = { .type = HORIZON_SERVER_OBJECT_MAPPING };
    struct horizon_server_object sock = { .type = HORIZON_SERVER_OBJECT_SOCK };
    struct { struct horizon_set_fd_name_info_request request; char target[64]; } rename_message;
    struct horizon_set_fd_eof_info_request eof;
    struct horizon_server_connection connection = { NULL, -1 };
    enum server_fd_type type;
    unsigned int options, cached_access, far = (unsigned int)(FD_CACHE_ENTRIES * FD_CACHE_BLOCK_SIZE + 1) << 2;
    int fd, needs_close, sockets[2], high, old_fd, calls;
    struct stat st;

    alarm( 50 );  /* threads that wait for each other */
    assert( mkdtemp( dir ) );
    snprintf( a, sizeof(a), "%s/a.txt", dir );
    snprintf( b, sizeof(b), "%s/b.txt", dir );
    snprintf( ro, sizeof(ro), "%s/ro.txt", dir );
    fd = open( a, O_RDWR | O_CREAT, 0600 );
    assert( fd != -1 && write( fd, "hello world", 11 ) == 11 && lseek( fd, 5, SEEK_SET ) == 5 );
    file.file_fd = fd;
    file.file_name = strdup( a );
    file.file_access = horizon_file_map_access( 0xc0000000u ); /* GENERIC_READ | GENERIC_WRITE */
    file.file_options = 0x20;
    other.file_fd = open( ro, O_RDWR | O_CREAT, 0600 );
    other.file_name = strdup( ro );
    other.file_access = file.file_access;
    readonly.file_fd = open( ro, O_RDONLY );
    readonly.file_name = strdup( ro );
    readonly.file_access = horizon_file_map_access( 0x80000000u ); /* GENERIC_READ */
    mapping.file_fd = open( a, O_RDONLY );
    mapping.file_access = FILE_READ_DATA;
    assert( !socketpair( AF_UNIX, SOCK_STREAM, 0, sockets ) );
    sock.file_fd = sockets[0];
    add_handle( 0x104, &file );
    add_handle( 0x108, &file );     /* a duplicate of it */
    add_handle( 0x10c, &other );
    add_handle( 0x110, &readonly );
    add_handle( 0x114, &mapping );
    add_handle( 0x118, &sock );
    add_handle( far, &file );       /* past what the cache holds */

    /* The first use asks the server, and is given the object's own descriptor. */
    assert( !server_get_unix_fd( H(0x104), FILE_READ_DATA, &fd, &needs_close, &type, &options ) );
    assert( fd == file.file_fd && !needs_close && type == FD_TYPE_FILE && options == 0x20 && server_calls == 1 );
    assert( last_reply.cacheable == HORIZON_FD_LENT );
    /* Every later one is served by the cache: reads and writes ask nothing. */
    for (calls = 0; calls < 1000; calls++)
    {
        assert( !server_get_unix_fd( H(0x104), FILE_WRITE_DATA, &fd, &needs_close, NULL, NULL ) );
        assert( fd == file.file_fd && !needs_close );
    }
    assert( server_calls == 1 );
    assert( pread( fd, buf, 5, 0 ) == 5 && !memcmp( buf, "hello", 5 ) );
    /* The duplicate handle is given the same descriptor, and cached apart. */
    assert( !server_get_unix_fd( H(0x108), 0, &fd, &needs_close, NULL, NULL ) );
    assert( fd == file.file_fd && !needs_close && server_calls == 2 );

    /* Access the handle lacks is refused, and nothing is closed for it. */
    assert( server_get_unix_fd( H(0x110), FILE_WRITE_DATA, &fd, &needs_close, NULL, NULL ) == STATUS_ACCESS_DENIED );
    assert( fd == -1 && !needs_close && is_open( readonly.file_fd ) );
    assert( !server_get_unix_fd( H(0x110), FILE_READ_DATA, &fd, &needs_close, NULL, NULL ) );
    assert( fd == readonly.file_fd && !needs_close && server_calls == 3 );

    /* NtClose and DUPLICATE_CLOSE_SOURCE: the lent descriptor is not theirs to close. */
    assert( remove_fd_from_cache( H(0x110) ) == -1 && is_open( readonly.file_fd ) );
    assert( get_cached_fd( H(0x110), &fd, NULL, NULL, NULL ) == STATUS_INVALID_HANDLE );

    /* A mapping's descriptor is a copy for each use, which the caller closes. */
    assert( !server_get_unix_fd( H(0x114), 0, &fd, &needs_close, NULL, NULL ) );
    assert( needs_close && fd != mapping.file_fd && inode( fd ) == inode( mapping.file_fd ) && !last_reply.cacheable );
    close( fd );
    assert( !server_get_unix_fd( H(0x114), 0, &fd, &needs_close, NULL, NULL ) && needs_close && server_calls == 5 );
    close( fd );

    /* A socket's is a copy the cache keeps, and closes when told to forget it. */
    assert( !server_get_unix_fd( H(0x118), 0, &fd, &needs_close, &type, NULL ) );
    assert( !needs_close && fd != sock.file_fd && type == FD_TYPE_SOCKET && last_reply.cacheable == 1 );
    horizon_client_forget_fd( 0x118 );
    assert( !is_open( fd ) && is_open( sock.file_fd ) );

    /* No room in the cache: the descriptor is still lent, and asked for each time. */
    assert( !server_get_unix_fd( H(far), 0, &fd, &needs_close, NULL, NULL ) );
    assert( fd == file.file_fd && !needs_close && server_calls == 7 );
    assert( !server_get_unix_fd( H(far), 0, &fd, &needs_close, NULL, NULL ) && !needs_close && server_calls == 8 );

    /* Renaming the file: both of its handles forget the descriptor first, the
     * other file's stays, and the reopened one is lent next, at the position. */
    assert( !server_get_unix_fd( H(0x10c), 0, &fd, &needs_close, NULL, NULL ) && fd == other.file_fd );
    old_fd = file.file_fd;
    memset( &rename_message, 0, sizeof(rename_message) );
    rename_message.request.handle = 0x104;
    strcpy( rename_message.target, b );
    written_status = 1;
    /* Another thread asks for the file while it has no descriptor: it waits
     * for the new one, and the lock of all objects is free meanwhile. */
    renamed = &file;
    file.refs = 3;
    card_requests = 0;
    rename_at_card = start_reader;
    assert( !horizon_server_handle_set_fd_name_info( &connection, (const unsigned char *)&rename_message.request,
                                                     (const unsigned char *)rename_message.target, strlen( b ) ) );
    assert( written_status == HORIZON_STATUS_SUCCESS && file.refs == 3 && !file.file_moving );
    assert( card_requests == 4 );   /* the target's stat, close, rename, open */
    assert( !pthread_join( reader, NULL ) && reader_fd == file.file_fd && queued_handle == 0x108 );
    queued_fd = -1;
    assert( access( a, F_OK ) == -1 && access( b, F_OK ) == 0 && !strcmp( file.file_name, b ) );
    assert( get_cached_fd( H(0x104), &fd, NULL, NULL, NULL ) == STATUS_INVALID_HANDLE );
    assert( get_cached_fd( H(0x108), &fd, NULL, NULL, NULL ) == STATUS_INVALID_HANDLE );
    assert( !get_cached_fd( H(0x10c), &fd, NULL, NULL, NULL ) && fd == other.file_fd );
    assert( file.file_fd != -1 && lseek( file.file_fd, 0, SEEK_CUR ) == 5 );
    calls = server_calls;
    assert( !server_get_unix_fd( H(0x108), FILE_READ_DATA, &fd, &needs_close, NULL, NULL ) );
    assert( fd == file.file_fd && !needs_close && server_calls == calls + 1 );
    assert( read( fd, buf, 6 ) == 6 && !memcmp( buf, " world", 6 ) );
    (void)old_fd;

    /* A new length, asked of the card without the lock too. */
    memset( &eof, 0, sizeof(eof) );
    eof.handle = 0x108;
    eof.eof = 7;
    card_requests = 0;
    assert( !horizon_server_handle_set_fd_eof_info( &connection, (const unsigned char *)&eof ) );
    assert( !written_status && card_requests == 1 && !fstat( file.file_fd, &st ) && st.st_size == 7 );
    eof.eof = 100;
    assert( !horizon_server_handle_set_fd_eof_info( &connection, (const unsigned char *)&eof ) );
    assert( !written_status && !fstat( file.file_fd, &st ) && st.st_size == 100 && file.refs == 3 );
    eof.eof = 0x8000000000000000ull;
    assert( !horizon_server_handle_set_fd_eof_info( &connection, (const unsigned char *)&eof ) );
    assert( written_status == HORIZON_STATUS_INVALID_PARAMETER );
    eof.handle = 0x114;   /* a mapping */
    assert( !horizon_server_handle_set_fd_eof_info( &connection, (const unsigned char *)&eof ) );
    assert( written_status == HORIZON_STATUS_OBJECT_TYPE_MISMATCH );
    eof.handle = 0x300;
    assert( !horizon_server_handle_set_fd_eof_info( &connection, (const unsigned char *)&eof ) );
    assert( written_status == HORIZON_STATUS_INVALID_HANDLE );
    file.file_is_dir = 1;
    eof.handle = 0x104;
    assert( !horizon_server_handle_set_fd_eof_info( &connection, (const unsigned char *)&eof ) );
    assert( written_status == HORIZON_STATUS_FILE_IS_A_DIRECTORY && file.refs == 3 );
    file.file_is_dir = 0;

    /* The card refused the end of what was written (told by the close): the
     * file stays where it is, and what it was to replace stays whole. */
    write_text( a, "old save" );
    strcpy( rename_message.target, a );
    rename_message.request.flags = 1;   /* FILE_RENAME_REPLACE_IF_EXISTS */
    assert( lseek( file.file_fd, 3, SEEK_SET ) == 3 );
    refuse_close = file.file_fd;
    assert( !horizon_server_handle_set_fd_name_info( &connection, (const unsigned char *)&rename_message.request,
                                                     (const unsigned char *)rename_message.target, strlen( a ) ) );
    refuse_close = -1;
    assert( written_status == horizon_server_errno_status( ENOSPC ) );
    assert( !strcmp( read_text( a ), "old save" ) && !strcmp( file.file_name, b ) && !access( b, F_OK ) );
    assert( !file.file_moving && file.refs == 3 && file.file_fd != -1 && lseek( file.file_fd, 0, SEEK_CUR ) == 3 );
    /* The card takes it all the next time. */
    assert( !horizon_server_handle_set_fd_name_info( &connection, (const unsigned char *)&rename_message.request,
                                                     (const unsigned char *)rename_message.target, strlen( a ) ) );
    assert( !written_status && !strcmp( file.file_name, a ) && access( b, F_OK ) && count_files( dir ) == 2 );
    strcpy( rename_message.target, b );
    assert( !horizon_server_handle_set_fd_name_info( &connection, (const unsigned char *)&rename_message.request,
                                                     (const unsigned char *)rename_message.target, strlen( b ) ) );
    assert( !written_status && !strcmp( file.file_name, b ) && access( a, F_OK ) );

    /* The file to replace, and then the file itself, is still open on the card,
     * by a handle another thread is just closing: the rename waits for that. */
    for (calls = 0; calls < 2; calls++)
    {
        const char *from = calls ? a : b, *to = calls ? b : a;
        pthread_t closer;

        if (!calls) write_text( a, "old save" );
        close_begins( calls ? from : to );
        strcpy( rename_message.target, to );
        assert( !pthread_create( &closer, NULL, close_ends, NULL ) );
        assert( !horizon_server_handle_set_fd_name_info( &connection, (const unsigned char *)&rename_message.request,
                                                         (const unsigned char *)rename_message.target, strlen( to ) ) );
        assert( !pthread_join( closer, NULL ) && !horizon_server_closing_files && !horizon_server_closing_waiters );
        assert( !written_status && !strcmp( file.file_name, to ) && access( from, F_OK ) && !access( to, F_OK ) );
        assert( file.refs == 3 && file.file_fd != -1 && !file.file_moving && count_files( dir ) == 2 );
    }
    /* Another thread is deleting the file whose name this one is to have, as
     * it closed it. The deletion comes first: afterwards it would take this one. */
    write_text( a, "old save" );
    strcpy( rename_message.target, a );
    card_requests = 0;
    pthread_mutex_lock( &horizon_server_objects_mutex );
    horizon_server_closing_file_locked( &last_handle, a, 1 );
    last_handle.closed = 1;
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    assert( !pthread_create( &reader, NULL, deletes, a ) );
    assert( !horizon_server_handle_set_fd_name_info( &connection, (const unsigned char *)&rename_message.request,
                                                     (const unsigned char *)rename_message.target, strlen( a ) ) );
    assert( !pthread_join( reader, NULL ) && !horizon_server_closing_files && !horizon_server_closing_waiters );
    assert( !written_status && !strcmp( file.file_name, a ) && access( b, F_OK ) && !access( a, F_OK ) );
    /* Open for a moment that nobody tells the end of: the file itself, the one
     * it replaces, and then the file again under its new name. */
    write_text( b, "old save" );
    for (calls = 0; calls < 3; calls++)
    {
        const char *from = calls & 1 ? b : a, *to = calls & 1 ? a : b;

        assert( lseek( file.file_fd, 4, SEEK_SET ) == 4 );
        open_elsewhere = calls == 2 ? NULL : calls ? to : from;
        refusals = calls == 2 ? 0 : 5;
        refuse_opens = calls == 2 ? 5 : 0;
        if (calls) write_text( to, "old save" );
        strcpy( rename_message.target, to );
        assert( !horizon_server_handle_set_fd_name_info( &connection, (const unsigned char *)&rename_message.request,
                                                         (const unsigned char *)rename_message.target, strlen( to ) ) );
        assert( !written_status && !open_elsewhere && !refusals && !refuse_opens );
        assert( !strcmp( file.file_name, to ) && access( from, F_OK ) && count_files( dir ) == 2 );
        assert( file.file_fd != -1 && lseek( file.file_fd, 0, SEEK_CUR ) == 4 );
    }
    /* Who is refused the file while it is renamed waits for the end of that,
     * whatever has become of it, and asks again. */
    write_text( a, "old save" );
    strcpy( rename_message.target, a );
    refuse_close = file.file_fd;
    close_meanwhile = start_asker;
    assert( !horizon_server_handle_set_fd_name_info( &connection, (const unsigned char *)&rename_message.request,
                                                     (const unsigned char *)rename_message.target, strlen( a ) ) );
    refuse_close = -1;
    assert( !pthread_join( reader, NULL ) && asked_again && !horizon_server_closing_waiters );
    assert( written_status == horizon_server_errno_status( ENOSPC ) && !strcmp( file.file_name, b ) );
    /* Open for good somewhere the server knows nothing of: refused, and not asked for ever. */
    open_elsewhere = a;
    card_requests = 0;
    assert( !horizon_server_handle_set_fd_name_info( &connection, (const unsigned char *)&rename_message.request,
                                                     (const unsigned char *)rename_message.target, strlen( a ) ) );
    assert( written_status == HORIZON_STATUS_ACCESS_DENIED && card_requests == 11 && !strcmp( read_text( a ), "old save" ) );
    open_elsewhere = b;
    card_requests = 0;
    assert( !horizon_server_handle_set_fd_name_info( &connection, (const unsigned char *)&rename_message.request,
                                                     (const unsigned char *)rename_message.target, strlen( a ) ) );
    /* The old one is back in its place: stat, close, a free name, aside, over, back, open. */
    assert( written_status == HORIZON_STATUS_SHARING_VIOLATION && card_requests == 11 * 7 );
    assert( !strcmp( read_text( a ), "old save" ) && !strcmp( file.file_name, b ) && count_files( dir ) == 3 );
    open_elsewhere = NULL;
    unlink( a );

    /* No request leaves the lock of the files taken. The last tests ask the
     * card themselves, as the handler does: with it. */
    assert( !pthread_mutex_trylock( &horizon_server_files_mutex ) );

    /* The flag stays out of what the cache gives back, up to newlib's last descriptor. */
    high = dup2( other.file_fd, 1023 );
    assert( high == 1023 );
    assert( add_fd_to_cache( H(0x200), high | FD_CACHE_LENT, FD_TYPE_FILE, 7, 0xffffff ) );
    assert( !get_cached_fd( H(0x200), &fd, &type, &cached_access, &options ) );
    assert( fd == 1023 && type == FD_TYPE_FILE && cached_access == 7 && options == 0xffffff );
    assert( remove_fd_from_cache( H(0x200) ) == -1 && is_open( 1023 ) );
    close( high );
    /* An error the server let the cache keep is still given back as one. */
    assert( add_fd_to_cache( H(0x204), STATUS_ACCESS_DENIED, FD_TYPE_INVALID, 0, 0 ) );
    assert( get_cached_fd( H(0x204), &fd, NULL, NULL, NULL ) == STATUS_ACCESS_DENIED );
    assert( remove_fd_from_cache( H(0x204) ) == -1 );

    /* Moved over a file that is there, which the card cannot do in one step:
     * the old one is gone only once the new one has its name. */
    write_text( ro, "last save" );
    write_text( b, "new save" );
    fat = 1;
    calls = horizon_server_replacements;
    assert( !(calls & 1) && !horizon_server_rename_over( b, ro ) && !strcmp( read_text( ro ), "new save" ) );
    assert( access( b, F_OK ) && count_files( dir ) == 1 );
    /* Who found no file since then looks once more, and who does so now does not. */
    assert( horizon_server_replaced_since( calls ) && horizon_server_replaced_since( calls + 1 ) );
    assert( !horizon_server_replaced_since( calls + 2 ) );
    /* A listing of the folder asks for the old one's size: it goes all the same... */
    write_text( b, "new save" );
    snprintf( aside, sizeof(aside), "%s.old-00", ro );
    stepped_aside = aside;
    refusals = 5;
    rename_at_card = when_aside;
    assert( !horizon_server_rename_over( b, ro ) && !refusals && !open_elsewhere && count_files( dir ) == 1 );
    /* ...and so it comes back, when the new one cannot take its place. */
    write_text( b, "newer save" );
    refuse = b;
    refusals = 6;
    rename_at_card = when_aside;
    assert( horizon_server_rename_over( b, ro ) == horizon_server_errno_status( EACCES ) && !refusals && !open_elsewhere );
    assert( !strcmp( read_text( ro ), "new save" ) && !strcmp( read_text( b ), "newer save" ) && count_files( dir ) == 2 );
    refuse = NULL;
    assert( !(horizon_server_replacements & 1) );
    /* A name that is taken by a file somebody has open is not free. */
    write_text( aside, "older save" );
    open_elsewhere = aside;
    assert( !horizon_server_rename_over( b, ro ) && !strcmp( read_text( ro ), "newer save" ) );
    open_elsewhere = NULL;
    assert( !strcmp( read_text( aside ), "older save" ) && count_files( dir ) == 2 && !(unlink)( aside ) );
    write_text( ro, "new save" );
    write_text( b, "newer save" );
    refuse = b;
    assert( horizon_server_rename_over( b, ro ) == horizon_server_errno_status( EACCES ) );
    assert( !strcmp( read_text( ro ), "new save" ) && !strcmp( read_text( b ), "newer save" ) );
    assert( count_files( dir ) == 2 );
    /* What an earlier one left behind when the console was switched off stays. */
    refuse = NULL;
    snprintf( aside, sizeof(aside), "%s.old-00", ro );
    write_text( aside, "older save" );
    assert( !horizon_server_rename_over( b, ro ) && !strcmp( read_text( ro ), "newer save" ) );
    assert( !strcmp( read_text( aside ), "older save" ) && count_files( dir ) == 2 );
    unlink( aside );
    /* One that is open somewhere steps not aside: neither is touched. */
    write_text( b, "newest save" );
    open_elsewhere = ro;
    assert( horizon_server_rename_over( b, ro ) == HORIZON_STATUS_SHARING_VIOLATION );
    open_elsewhere = NULL;
    assert( !strcmp( read_text( ro ), "newer save" ) && !strcmp( read_text( b ), "newest save" ) && count_files( dir ) == 2 );
    /* No name for the old one: it is removed first, as before. */
    write_text( b, "newest save" );
    refuse = ro;
    assert( !horizon_server_rename_over( b, ro ) && !strcmp( read_text( ro ), "newest save" ) );
    assert( count_files( dir ) == 1 );
    fat = 0;

    unlink( b );
    unlink( ro );
    assert( !rmdir( dir ) );
    free( file.file_name );
    free( other.file_name );
    free( readonly.file_name );
    puts( "Lent file descriptors: one server call per handle, never closed by the client, "
          "forgotten on rename for every handle; mapping and socket copies as before; "
          "a file is replaced only by one that is in place and whole, once nobody is closing, deleting or looking at either; "
          "the card asked without the lock of all objects" );
    return 0;
}
'''

with tempfile.TemporaryDirectory(prefix='wine-nx-lent-fds-') as tmp:
    c, exe = Path(tmp) / 'test.c', Path(tmp) / 'test'
    closing = horizon[horizon.index('struct horizon_closing_file\n{'):
                      horizon.index('/* What the card has to do for a file or a mapping nothing refers to any more:')]
    c.write_text(fixture.replace('@CLOSING@', closing) + cache + '\n' + function(server, 'int server_get_unix_fd(') + '\n' +
                 function(horizon, 'static void horizon_fd_queue_push_dup(') + '\n' +
                 function(horizon, 'void horizon_server_queue_fd(') + '\n' +
                 function(horizon, 'static void horizon_server_lend_fd(') + '\n' +
                 function(horizon, 'static struct horizon_server_handle_entry *horizon_server_find_file_handle_locked(') + '\n' +
                 function(horizon, 'static struct horizon_server_object *horizon_server_use_file(') + '\n' +
                 function(horizon, 'static void horizon_server_done_with_file(') + '\n' +
                 function(horizon, 'static int horizon_server_handle_get_handle_fd(') + '\n' +
                 function(horizon, 'static unsigned int horizon_server_rename_errno_status(') + '\n' +
                 card + function(horizon, 'static unsigned int horizon_server_rename_over(') + '\n' +
                 rename + '\n' + function(horizon, 'static int horizon_server_handle_set_fd_name_info(') + '\n' +
                 function(horizon, 'static int horizon_server_handle_set_fd_eof_info(') + '\n' + own + tests)
    subprocess.run(['clang', '-pthread', '-Wall', '-Wextra', '-Werror', '-D__SWITCH__', '-fsanitize=address,undefined',
                    '-I' + str(root / 'dlls/ntdll/unix'), str(c), '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True, timeout=60)
