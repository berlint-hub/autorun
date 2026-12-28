#!/usr/bin/env python3
"""Threads of a program that use the same files at the same time, on a card that
refuses to open, to rename and to delete a file that is open (FS result 0xe02,
EIO in libnx), has one open while it says how large it is, and puts one in the
place of another in two steps. Windows refuses the program nothing here, and
neither may Autorun, whatever another thread is in the middle of: closing the
file's last handle, opening it, asking for its size, holding a handle for its
attributes. The actual create_file, set_fd_name_info and close handlers of
dlls/ntdll/unix/horizon.c and horizon_stat_file run on thirteen threads against
host files for two seconds. A file made after another thread closed the one it
deletes stays, too, and one that is replaced leaves nothing behind."""
from pathlib import Path
import re
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[2]
horizon = (root / 'dlls/ntdll/unix/horizon.c').read_text()


def function(start_text):
    start = horizon.index(start_text)
    pos, depth = horizon.index('{', start) + 1, 1
    while depth:
        depth += (horizon[pos] == '{') - (horizon[pos] == '}')
        pos += 1
    return horizon[start:pos] + '\n'


def struct(name):
    start = horizon.index('struct ' + name + '\n{')
    return horizon[start:horizon.index('\n};', start) + 3] + '\n'


harness = r'''
#define _GNU_SOURCE
#include <assert.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include "horizon_file_access.h"

typedef int LONG;
#define horizon_trace(...) ((void)0)
#define FILE_READ_DATA 1
#define FILE_WRITE_DATA 2
#define FILE_READ_ATTRIBUTES 0x80
#define DELETE 0x10000
#define SYNCHRONIZE 0x100000
#define GENERIC_READ 0x80000000u
#define GENERIC_WRITE 0x40000000u
#define FILE_DELETE_ON_CLOSE 0x1000
enum { FILE_SUPERSEDE, FILE_OPEN, FILE_CREATE, FILE_OPEN_IF, FILE_OVERWRITE, FILE_OVERWRITE_IF };
#define HORIZON_FILE_DIRECTORY_FILE 1
#define HORIZON_FILE_NON_DIRECTORY_FILE 0x40
#define HORIZON_MEMFILE_PAGE_SIZE 0x1000
@STATUSES@
@STRUCTS@
enum { HORIZON_SERVER_OBJECT_FILE = 1, HORIZON_SERVER_OBJECT_MAPPING };
struct horizon_server_object
{
    int type, file_fd, file_is_dir, file_shared, file_moving, file_delete;
    unsigned int refs, file_access, file_options, file_sharing, handle_count;
    char *file_name;
    DIR *dir_stream;
    struct horizon_server_object *shared_file_next, **shared_file_pprev;
};
struct horizon_server_handle_entry { unsigned int handle, owner_pid; struct horizon_server_object *object; struct horizon_server_handle_entry *next; };
struct horizon_server_connection { int reply_fd; };

static pthread_mutex_t horizon_server_objects_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t horizon_server_files_mutex = PTHREAD_MUTEX_INITIALIZER;
static struct horizon_server_handle_entry *horizon_server_handles;
static struct horizon_server_object *horizon_server_shared_files;
static unsigned int horizon_server_root_pid = 0x20;
static __thread struct horizon_create_file_reply created;
static __thread unsigned int written_status;

static struct horizon_server_handle_entry *horizon_server_create_handle_locked( int type )
{
    struct horizon_server_handle_entry *entry = calloc( 1, sizeof(*entry) );
    static unsigned int next = 0x100;

    entry->object = calloc( 1, sizeof(*entry->object) );
    entry->object->type = type;
    entry->object->file_fd = -1;
    entry->object->refs = entry->object->handle_count = 1;
    entry->handle = next += 4;
    entry->owner_pid = horizon_server_root_pid;
    entry->next = horizon_server_handles;
    return horizon_server_handles = entry;
}
static struct horizon_server_handle_entry *horizon_server_find_handle_locked( unsigned int handle )
{
    struct horizon_server_handle_entry *entry;
    for (entry = horizon_server_handles; entry && entry->handle != handle; entry = entry->next) ;
    return entry;
}
static void horizon_server_unlist_file_locked( struct horizon_server_object *object )
{
    if (!object->shared_file_pprev) return;
    if ((*object->shared_file_pprev = object->shared_file_next))
        object->shared_file_next->shared_file_pprev = object->shared_file_pprev;
    object->shared_file_pprev = NULL;
}
static struct horizon_server_object *horizon_server_close_handle_entry_locked( struct horizon_server_handle_entry *entry )
{
    struct horizon_server_handle_entry **ptr = &horizon_server_handles;
    struct horizon_server_object *object = entry->object;

    while (*ptr != entry) ptr = &(*ptr)->next;
    *ptr = entry->next;
    free( entry );
    if (--object->refs) return NULL;
    horizon_server_unlist_file_locked( object );
    return object;
}
static void horizon_server_free_object( struct horizon_server_object *object )
{
    free( object->file_name );
    free( object );
}
static int horizon_server_write_reply( int fd, const void *reply, size_t size, const void *data, size_t data_size )
{
    (void)fd; (void)data; (void)data_size;
    assert( size == sizeof(created) );
    memcpy( &created, reply, size );
    return 0;
}
static int horizon_server_write_status( int fd, unsigned int status )
{
    (void)fd;
    written_status = status;
    return 0;
}
static unsigned int horizon_server_object_attributes_size( const unsigned char *data, unsigned int size, unsigned int *attr_size )
{
    (void)data; (void)size;
    *attr_size = 0;
    return 0;
}
static unsigned int horizon_server_errno_status( int error )
{
    return error == ENOENT ? HORIZON_STATUS_NO_SUCH_FILE : error == EEXIST ? HORIZON_STATUS_OBJECT_NAME_COLLISION : 0xc0000001u;
}
static void horizon_report_missing_file( const char *path, unsigned int status,
                                         const struct horizon_create_file_request *request, int error )
{
    (void)path; (void)status; (void)request; (void)error;
}
static void horizon_client_forget_fd( unsigned int handle ) { (void)handle; }
static void wine_nx_runtime_trace( const char *msg ) { (void)msg; }

/* The card. Who asked it learns a while later what it has done, and it does
 * things for others meanwhile. */
static struct card_file { char name[200]; int readers, writers; } card_files[32];
static struct { struct card_file *file; int write, *refs; } descriptors[1024];
static pthread_mutex_t card_mutex = PTHREAD_MUTEX_INITIALIZER;
static __thread unsigned int card_result, seed;
static unsigned int refusals;
static unsigned int fsdevGetLastResult( void ) { return card_result; }

static void nap( unsigned int most_us )
{
    struct timespec time = { 0, (long)(rand_r( &seed ) % (most_us * 1000)) };
    int error = errno;
    nanosleep( &time, NULL );
    errno = error;
}
static struct card_file *card_file( const char *path )
{
    unsigned int i;

    for (i = 0; i < 32 && card_files[i].name[0]; i++)
        if (!strcasecmp( card_files[i].name, path )) return &card_files[i];
    assert( i < 32 && strlen( path ) < sizeof(card_files[i].name) );
    return strcpy( card_files[i].name, path ), &card_files[i];
}
static int refused( int yes )
{
    if (yes)
    {
        card_result = 0xe02;
        errno = EIO;
        __atomic_add_fetch( &refusals, 1, __ATOMIC_RELAXED );
    }
    return yes;
}
static int is_open( const char *path )
{
    const struct card_file *file = card_file( path );
    return file->readers || file->writers;
}
static int card_open( const char *path, int flags, int mode )
{
    int fd = -1, write = (flags & O_ACCMODE) != O_RDONLY;
    struct card_file *file;

    nap( 40 );
    pthread_mutex_lock( &card_mutex );
    file = card_file( path );
    if (!refused( file->writers || (write && file->readers) ))
    {
        if ((fd = (open)( path, flags, mode )) == -1) card_result = 0x202;
        else
        {
            assert( fd < 1024 );
            descriptors[fd].file = file;
            descriptors[fd].write = write;
            *(descriptors[fd].refs = malloc( sizeof(int) )) = 1;
            if (write) file->writers++;
            else file->readers++;
        }
    }
    pthread_mutex_unlock( &card_mutex );
    nap( 40 );
    return fd;
}
static int card_dup( int fd )
{
    int copy;

    pthread_mutex_lock( &card_mutex );
    assert( (copy = (dup)( fd )) != -1 && copy < 1024 && descriptors[fd].file );
    descriptors[copy] = descriptors[fd];
    ++*descriptors[fd].refs;
    pthread_mutex_unlock( &card_mutex );
    return copy;
}
static int card_stat( const char *path, struct stat *st )
{
    struct card_file *file;
    int ret = -1;

    nap( 40 );
    pthread_mutex_lock( &card_mutex );
    file = card_file( path );
    if (!refused( file->writers ))
    {
        if ((ret = (stat)( path, st ))) card_result = 0x202;
        else file->readers++;
    }
    pthread_mutex_unlock( &card_mutex );
    nap( 80 );
    if (ret) return -1;
    pthread_mutex_lock( &card_mutex );
    file->readers--;
    pthread_mutex_unlock( &card_mutex );
    return 0;
}
static int card_fstat( int fd, struct stat *st ) { nap( 40 ); return (fstat)( fd, st ); }
static int card_rename( const char *from, const char *to )
{
    int ret = -1;

    nap( 40 );
    pthread_mutex_lock( &card_mutex );
    if (refused( is_open( from ) || is_open( to ) )) ;
    else if (!access( to, F_OK )) { errno = EEXIST; card_result = 0x402; }
    else if ((ret = (rename)( from, to ))) card_result = 0x202;
    pthread_mutex_unlock( &card_mutex );
    nap( 40 );
    return ret;
}
static int card_unlink( const char *path )
{
    int ret = -1;

    nap( 40 );
    pthread_mutex_lock( &card_mutex );
    if (!refused( is_open( path ) ) && (ret = (unlink)( path ))) card_result = 0x202;
    pthread_mutex_unlock( &card_mutex );
    nap( 40 );
    return ret;
}

/* Memory that stands in for a file (horizon_memfile.h). */
struct horizon_memfile { void *data; size_t size, length; };
static struct horizon_memfile memfiles[1024];
static unsigned int copies;
static int horizon_memfile_create( unsigned long long size, int reserve )
{
    int fd = memfd_create( "copy", 0 );

    assert( !reserve && fd != -1 && fd < 1024 && !ftruncate( fd, size ) );
    pthread_mutex_lock( &card_mutex );
    memfiles[fd].data = mmap( NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0 );
    memfiles[fd].size = memfiles[fd].length = size;
    pthread_mutex_unlock( &card_mutex );
    __atomic_add_fetch( &copies, 1, __ATOMIC_RELAXED );
    return fd;
}
static struct horizon_memfile *horizon_memfile_from_fd( int fd ) { return fd >= 0 && memfiles[fd].data ? &memfiles[fd] : NULL; }
int wine_nx_sd_copy_open_file( int fd, void *buf, size_t size ) { nap( 40 ); return pread( fd, buf, size, 0 ) == (ssize_t)size; }

static int card_close( int fd )
{
    struct card_file *file;
    int ret;

    if (memfiles[fd].data)
    {
        pthread_mutex_lock( &card_mutex );
        munmap( memfiles[fd].data, memfiles[fd].size );
        memfiles[fd].data = NULL;
        ret = (close)( fd );
        pthread_mutex_unlock( &card_mutex );
        return ret;
    }
    nap( 40 );
    pthread_mutex_lock( &card_mutex );
    assert( (file = descriptors[fd].file) );
    descriptors[fd].file = NULL;
    if (!--*descriptors[fd].refs)
    {
        free( descriptors[fd].refs );
        if (descriptors[fd].write) file->writers--;
        else file->readers--;
    }
    ret = (close)( fd );
    pthread_mutex_unlock( &card_mutex );
    nap( 40 );
    return ret;
}
#define open(path, flags, ...) card_open( path, flags, 0666 )
#define close card_close
#define dup card_dup
#define fstat(fd, st) card_fstat( fd, st )
#define stat(path, st) card_stat( path, st )
#define rename card_rename
#define unlink card_unlink
#define opendir(path) (nap( 40 ), opendir( path ))

/* The threads are given time, however busy the machine is that runs them. */
static unsigned int patience = 1000;
@BODY@

#undef open
#undef close
#undef stat
#undef fstat
#undef unlink

static struct horizon_server_connection connection;
static unsigned int create( const char *path, unsigned int access, unsigned int sharing, int disposition,
                            unsigned int options, unsigned int *handle )
{
    struct horizon_create_file_request request = { .access = access, .sharing = sharing, .create = disposition, .options = options };

    assert( !horizon_server_handle_create_file( &connection, (void *)&request, (const void *)path, strlen( path ) ) );
    *handle = created.handle;
    return created.header.error;
}
static unsigned int move( unsigned int handle, const char *target )
{
    struct horizon_set_fd_name_info_request request = { .handle = handle, .flags = 1 };

    assert( !horizon_server_handle_set_fd_name_info( &connection, (void *)&request, (const void *)target, strlen( target ) ) );
    return written_status;
}
static int descriptor( unsigned int handle )
{
    int fd;

    pthread_mutex_lock( &horizon_server_objects_mutex );
    fd = horizon_server_find_handle_locked( handle )->object->file_fd;
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    return fd;
}
/* The file's size by its name, as get_file_info in dlls/ntdll/unix/file.c asks for it: -1 for none. */
static long long look( const char *path )
{
    struct stat st;
    int ret = horizon_stat_file( path, &st );

    if (ret == -1 && errno != ENOENT)
    {
        fprintf( stderr, "%s: no answer, errno %d, result %x\n", path, errno, card_result );
        abort();
    }
    return ret ? -1 : (long long)st.st_size;
}
static void must( unsigned int status, const char *what )
{
    if (!status) return;
    fprintf( stderr, "%s: status %08x\n", what, status );
    abort();
}

#define EVERYTHING 7  /* FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE */
static const char block[64] = "sixty-four bytes of a saved game";
static int stop;
static unsigned int written, read_whole, looked, moved, deleted, in_use;
#define RUNNING !__atomic_load_n( &stop, __ATOMIC_RELAXED )
#define COUNT(n) __atomic_add_fetch( &(n), 1, __ATOMIC_RELAXED )

/* Writes a file that others read, and lets them. While one of them has it the
 * card opens it for no writer, which is its own limit and Windows' neither. */
static void *writer( void *arg )
{
    unsigned int handle, status;

    seed = (unsigned int)(size_t)arg;
    while (RUNNING)
    {
        status = create( "log", GENERIC_READ | GENERIC_WRITE, EVERYTHING, FILE_OPEN_IF, 0, &handle );
        if (status == HORIZON_STATUS_SHARING_VIOLATION) COUNT( in_use );
        else
        {
            must( status, "a file opened to be written" );
            assert( pwrite( descriptor( handle ), block, sizeof(block), 0 ) == sizeof(block) );
            nap( 200 );
            must( horizon_server_close_object_handle( handle ), "a written file closed" );
            COUNT( written );
        }
        nap( 1000 );
    }
    return NULL;
}
static void *reader( void *arg )
{
    const struct horizon_memfile *copy;
    unsigned int handle;
    char data[64];
    int fd;

    seed = (unsigned int)(size_t)arg;
    while (RUNNING)
    {
        must( create( "log", GENERIC_READ, EVERYTHING, FILE_OPEN, 0, &handle ), "a file that shares everything opened to be read" );
        fd = descriptor( handle );
        assert( pread( fd, data, sizeof(data), 0 ) == sizeof(data) && !memcmp( data, block, sizeof(block) ) );
        assert( !(copy = horizon_memfile_from_fd( fd )) || copy->length == sizeof(block) );
        must( horizon_server_close_object_handle( handle ), "a read file closed" );
        COUNT( read_whole );
        nap( 1500 );
    }
    return NULL;
}
/* Asks about files it does not use, by name and through a handle for their
 * attributes, which holds nothing against anybody. One that is there always is,
 * also while another takes its place. */
static int saved;
static void *looker( void *arg )
{
    static const char *names[] = { "log", "save", "save.new", "temp", "made" };
    unsigned int handle, status;
    const char *name;
    long long size;
    int there;

    seed = (unsigned int)(size_t)arg;
    while (RUNNING)
    {
        name = names[rand_r( &seed ) % 5];
        there = name == names[0] || (name == names[1] && __atomic_load_n( &saved, __ATOMIC_SEQ_CST ));
        size = look( name );
        if (there) assert( size == sizeof(block) );
        status = create( name, FILE_READ_ATTRIBUTES | SYNCHRONIZE, 0, FILE_OPEN, 0, &handle );
        if (status != HORIZON_STATUS_NO_SUCH_FILE || there)
        {
            must( status, name );
            nap( 100 );
            must( horizon_server_close_object_handle( handle ), "attributes closed" );
        }
        COUNT( looked );
        nap( 300 );
    }
    return NULL;
}
/* Lists the folder, with every file's size. */
static unsigned int listed;
static void *lister( void *arg )
{
    struct dirent *entry;
    DIR *dir;

    seed = (unsigned int)(size_t)arg;
    while (RUNNING)
    {
        assert( (dir = opendir( "." )) );
        while ((entry = readdir( dir ))) if (entry->d_name[0] != '.') look( entry->d_name );
        closedir( dir );
        COUNT( listed );
        nap( 300 );
    }
    return NULL;
}
/* Saves a game: a new file, then over the last one. */
static void *saver( void *arg )
{
    unsigned int handle;

    seed = (unsigned int)(size_t)arg;
    while (RUNNING)
    {
        must( create( "save.new", GENERIC_WRITE | DELETE, 0, FILE_OVERWRITE_IF, 0, &handle ), "a new save" );
        assert( pwrite( descriptor( handle ), block, sizeof(block), 0 ) == sizeof(block) );
        if (rand_r( &seed ) % 2)
        {
            must( horizon_server_close_object_handle( handle ), "a new save closed" );
            must( create( "save.new", DELETE | SYNCHRONIZE, EVERYTHING, FILE_OPEN, 0, &handle ), "a new save opened to be moved" );
            must( move( handle, "save" ), "a new save moved over the last one" );
            assert( descriptor( handle ) != -1 );
        }
        /* Or by the handle that wrote it, which goes on writing. */
        else
        {
            must( move( handle, "save" ), "a new save moved over the last one while it is written" );
            assert( pwrite( descriptor( handle ), block, sizeof(block), 0 ) == sizeof(block) );
        }
        __atomic_store_n( &saved, 1, __ATOMIC_SEQ_CST );
        must( horizon_server_close_object_handle( handle ), "a moved save closed" );
        assert( look( "save" ) == sizeof(block) && look( "save.new" ) == -1 );
        COUNT( moved );
        nap( 500 );
    }
    return NULL;
}
/* Has a file of its own for a moment. */
static void *deleter( void *arg )
{
    unsigned int handle;

    seed = (unsigned int)(size_t)arg;
    while (RUNNING)
    {
        must( create( "temp", GENERIC_WRITE, 0, FILE_CREATE, 0, &handle ), "a file that was deleted made again" );
        must( horizon_server_close_object_handle( handle ), "a temporary file closed" );
        must( create( "temp", DELETE, EVERYTHING, FILE_OPEN, FILE_DELETE_ON_CLOSE, &handle ), "a file opened to be deleted" );
        must( horizon_server_close_object_handle( handle ), "a file deleted" );
        assert( access( "temp", F_OK ) );
        COUNT( deleted );
        nap( 500 );
    }
    return NULL;
}
/* Two of them delete a file that a third makes again and again, by its name or
 * by giving it to another. None made after they had opened theirs is deleted. */
static unsigned int removals, opening, made, stayed;
static void *remover( void *arg )
{
    unsigned int handle, status;

    seed = (unsigned int)(size_t)arg;
    while (RUNNING)
    {
        __atomic_add_fetch( &opening, 1, __ATOMIC_SEQ_CST );
        __atomic_add_fetch( &removals, 1, __ATOMIC_SEQ_CST );
        status = create( "made", DELETE, EVERYTHING, FILE_OPEN, FILE_DELETE_ON_CLOSE, &handle );
        __atomic_sub_fetch( &opening, 1, __ATOMIC_SEQ_CST );
        /* What it is told of the deletion depends on who else has the file. */
        if (!status) horizon_server_close_object_handle( handle );
        else if (status != HORIZON_STATUS_NO_SUCH_FILE && status != HORIZON_STATUS_SHARING_VIOLATION)
            must( status, "a file others make opened to be deleted" );
        nap( 3000 );
    }
    return NULL;
}
static void *maker( void *arg )
{
    unsigned int handle, status, before;
    int others, there;

    seed = (unsigned int)(size_t)arg;
    while (RUNNING)
    {
        const int moves = rand_r( &seed ) % 2;

        if (moves) must( create( "made.new", GENERIC_WRITE | DELETE, 0, FILE_OVERWRITE_IF, 0, &handle ), "a file made under another name" );
        before = __atomic_load_n( &removals, __ATOMIC_SEQ_CST );
        others = __atomic_load_n( &opening, __ATOMIC_SEQ_CST );
        if (moves) status = move( handle, "made" );
        else status = create( "made", GENERIC_WRITE, 0, FILE_OVERWRITE_IF, 0, &handle );
        if (moves || !status) must( horizon_server_close_object_handle( handle ), "a file made anew closed" );
        there = !access( "made", F_OK );
        /* Or a remover has it open. */
        if (status != HORIZON_STATUS_SHARING_VIOLATION && !(moves && status == HORIZON_STATUS_ACCESS_DENIED))
        {
            must( status, moves ? "a file given another name" : "a file made anew" );
            COUNT( made );
            if (!others && before == __atomic_load_n( &removals, __ATOMIC_SEQ_CST ))
            {
                if (!there) must( 1, moves ? "a file given another name is gone" : "a file made anew is gone" );
                COUNT( stayed );
            }
        }
        nap( 300 );
    }
    return NULL;
}

/* Whether each of them had its turn often enough to say something. */
static int enough( void )
{
    const struct { unsigned int *count, least; } counts[] =
        { { &written, 20 }, { &read_whole, 100 }, { &looked, 200 }, { &moved, 20 }, { &deleted, 20 }, { &stayed, 20 }, { &refusals, 50 } };
    size_t i;

    for (i = 0; i < sizeof(counts) / sizeof(counts[0]); i++)
        if (__atomic_load_n( counts[i].count, __ATOMIC_RELAXED ) <= counts[i].least) return 0;
    return 1;
}

int main( int argc, char **argv )
{
    void *(*const work[])( void * ) = { writer, reader, reader, looker, looker, looker, saver, deleter, looker,
                                        remover, remover, maker, lister };
    pthread_t threads[sizeof(work) / sizeof(work[0])];
    struct timespec now, start;
    unsigned int handle;
    struct dirent *entry;
    DIR *dir;
    size_t i;
    int fd;

    assert( argc == 3 && !chdir( argv[1] ) );
    alarm( 60 );  /* threads that wait for each other */
    seed = 1;
    fd = open( "log", O_WRONLY | O_CREAT, 0600 );
    assert( fd != -1 && write( fd, block, sizeof(block) ) == sizeof(block) && !close( fd ) );
    clock_gettime( CLOCK_MONOTONIC, &start );
    for (i = 0; i < sizeof(work) / sizeof(work[0]); i++)
        assert( !pthread_create( &threads[i], NULL, work[i], (void *)(size_t)(atoi( argv[2] ) * 100 + i) ) );
    do
    {
        usleep( 10000 );
        clock_gettime( CLOCK_MONOTONIC, &now );
        i = (now.tv_sec - start.tv_sec) * 1000 + (now.tv_nsec - start.tv_nsec) / 1000000;
    } while (i < 2000 || (i < 30000 && !enough()));  /* a slow machine takes longer */
    __atomic_store_n( &stop, 1, __ATOMIC_RELAXED );
    for (i = 0; i < sizeof(work) / sizeof(work[0]); i++) pthread_join( threads[i], NULL );
    assert( !horizon_server_handles && !horizon_server_closing_files && !horizon_server_closing_waiters && !horizon_server_shared_files );
    for (i = 0; i < 32; i++) assert( !card_files[i].readers && !card_files[i].writers );
    assert( (dir = opendir( "." )) );
    while ((entry = readdir( dir )))
        if (strstr( entry->d_name, ".old-" )) must( 1, entry->d_name );
    closedir( dir );
    fprintf( stderr, "seed %s: written %u times (%u in use), read %u (%u copies), looked at %u, moved %u, deleted %u; "
             "made %u (%u watched), listed %u; the card refused %u\n", argv[2], written, in_use, read_whole, copies, looked, moved,
             deleted, made, stayed, listed, refusals );
    assert( enough() );

    /* What something other than the program has open stays refused, soon enough. */
    patience = HORIZON_CARD_ASK_AGAIN;
    card_file( "log" )->writers = 1;
    clock_gettime( CLOCK_MONOTONIC, &start );
    assert( create( "log", GENERIC_READ, EVERYTHING, FILE_OPEN, 0, &handle ) == HORIZON_STATUS_SHARING_VIOLATION );
    clock_gettime( CLOCK_MONOTONIC, &now );
    assert( (now.tv_sec - start.tv_sec) * 1000 + (now.tv_nsec - start.tv_nsec) / 1000000 < 500 );
    puts( "threads that open, close, move, delete and look at the same files are refused nothing Windows would not refuse" );
    return 0;
}
'''

statuses = '\n'.join(re.findall(r'^#define HORIZON_STATUS_\w+ .*$', horizon, re.M))
structs = ''.join(struct(name) for name in ('horizon_server_request_header', 'horizon_server_reply_header',
                                            'horizon_create_file_request', 'horizon_create_file_reply',
                                            'horizon_set_fd_name_info_request'))
copy = horizon.index('#define HORIZON_FILE_COPY_MAX_SIZE')
body = horizon[horizon.index('struct horizon_closing_file\n{'):
               horizon.index('/* What the card has to do for a file or a mapping nothing refers to any more:')] + \
    ''.join(map(function, ('static unsigned int horizon_server_end_file(',
                           'static unsigned int horizon_server_close_object_handle(',
                           'static struct horizon_server_object *horizon_server_use_file(',
                           'static void horizon_server_done_with_file(',
                           'static int horizon_server_stat_file(',
                           'int horizon_stat_file(',
                           'static unsigned int horizon_server_file_open_flags('))) + \
    horizon[copy:horizon.index('static int horizon_open_file_copy', copy)] + \
    ''.join(map(function, ('static int horizon_open_file_copy(',
                           'static int horizon_server_file_not_shared(',
                           'static int horizon_server_handle_create_file(',
                           'static unsigned int horizon_server_rename_errno_status(',
                           'static unsigned int horizon_server_rename_over(',
                           'static unsigned int horizon_server_rename_file(',
                           'static int horizon_server_handle_set_fd_name_info(')))

# Arguments, for a longer look: the seed, and the sanitizers to build with.
seed = sys.argv[1] if len(sys.argv) > 1 else '1'
sanitizers = sys.argv[2] if len(sys.argv) > 2 else 'address,undefined'
with tempfile.TemporaryDirectory() as tmp:
    tmp = Path(tmp)
    source = tmp / 'file_open_races.c'
    assert body.count('>= HORIZON_CARD_ASK_AGAIN') == 2 and body.count('< HORIZON_CARD_ASK_AGAIN') == 1
    body = re.sub('([<>]=?) HORIZON_CARD_ASK_AGAIN', r'\1 patience', body)
    source.write_text(harness.replace('@STATUSES@', statuses).replace('@STRUCTS@', structs).replace('@BODY@', body))
    binary = tmp / 'file_open_races'
    subprocess.run(['cc', '-std=gnu11', '-g', '-O1', '-Wall', '-Wextra', '-Werror', '-Wno-address', '-Wno-unused-function',
                    '-fsanitize=' + sanitizers, '-pthread', '-I', str(root / 'dlls/ntdll/unix'), '-o', str(binary), str(source)],
                   check=True)
    (tmp / 'card').mkdir()
    out = subprocess.run([str(binary), str(tmp / 'card'), seed], check=True, stdout=subprocess.PIPE, text=True, timeout=90)
    print(out.stdout.strip())
