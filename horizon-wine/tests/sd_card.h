/*
 * A card in memory for tests of source/sd_cache.c, which this comes after, and
 * a program that uses it. Files and folders are behind a device like libnx's
 * (fs_dev.c), with the requests libnx sends for each call and the FS service's
 * rules: a file open for writing is open alone, and one that is open is neither
 * deleted nor renamed. The card answers one request at a time, and takes its
 * time over it when card_timed is set: what the console's logs show, 0.85 ms
 * for a read and 1 ms more for each 77 KB, 0.2 ms for anything else.
 */
#ifndef SD_CARD_H
#define SD_CARD_H

#include <assert.h>
#include <strings.h>
#include <sys/wait.h>
#include <time.h>

#define CARD_NODES   8192
#define CARD_OBJECTS 512
#define CARD_LISTED  32   /* names one request brings */

enum card_kind { CARD_OPEN, CARD_CLOSE, CARD_READ, CARD_WRITE, CARD_SIZE, CARD_TIMES, CARD_TYPE, CARD_CREATE,
                 CARD_RESIZE, CARD_REMOVE, CARD_RENAME, CARD_LIST, CARD_KINDS };

struct card_node
{
    char path[128];  /* from the root on, empty for a free place */
    int dir;
    unsigned char *data;
    size_t size, room;
    int opens, writers;
    int listed;  /* a folder: how many have it open */
};

struct card_object { struct card_node *node; int live, writes, busy; };
struct card_handle { struct card_object *object; int flags; off_t pos; char pad[40]; };  /* 64 bytes, as libnx's */
struct card_listing { char dir[128]; struct card_node *node; unsigned int next, given; };

__thread struct _reent test_reent;
const devoptab_t *devoptab_list[2];
static char card_heap;
char *fake_heap_start = &card_heap, *fake_heap_end = &card_heap;

static struct card_node card_nodes[CARD_NODES];
static struct card_object card_objects[CARD_OBJECTS];
static unsigned int card_node_count;
static pthread_mutex_t card_lock = PTHREAD_MUTEX_INITIALIZER;  /* what is above */
static pthread_mutex_t card_busy = PTHREAD_MUTEX_INITIALIZER;  /* one request at a time */
static double card_timed;               /* how much slower than the console's card, 0 to answer at once */
static __thread int card_program;       /* this thread is the program's, not the one that reads ahead */
static unsigned int card_requests[2][CARD_KINDS];      /* by card_program, */
static unsigned long long card_read_bytes[2];
static unsigned int card_refused;       /* because something had the file open */
static int card_fail_ahead;             /* reads the program did not ask for fail */
static size_t card_most;                /* the most one read brings, 0 for all of it */
static void (*card_meanwhile)( enum card_kind kind );  /* called while the card answers the program */
static char card_last_line[512];

/* Requests of the thread that reads ahead stop at a gate while it is closed. */
static pthread_cond_t card_gate = PTHREAD_COND_INITIALIZER;
static int card_gate_closed, card_at_gate;

static unsigned long long card_now(void)
{
    struct timespec now;

    clock_gettime( CLOCK_MONOTONIC, &now );
    return now.tv_sec * 1000000000ull + now.tv_nsec;
}

/* Sleeps for most of it: a host sleeps some 60 us longer than asked. */
static void card_take( double us )
{
    unsigned long long until = card_now() + (unsigned long long)(us * 1000);
    struct timespec nap = { 0, 0 };

    if (us > 200)
    {
        nap.tv_nsec = (long)((us - 100) * 1000);
        nanosleep( &nap, NULL );
    }
    while (card_now() < until) {}
}

void wine_nx_runtime_trace( const char *msg )
{
    static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;

    pthread_mutex_lock( &lock );
    snprintf( card_last_line, sizeof(card_last_line), "%s", msg );
    pthread_mutex_unlock( &lock );
}

Result fsdevGetLastResult( void ) { return 0; }
int FindDevice( const char *name ) { return strcmp( name, "sdmc:" ) ? -1 : 0; }

static void card_request( enum card_kind kind, size_t bytes )
{
    __atomic_add_fetch( &card_requests[card_program][kind], 1, __ATOMIC_RELAXED );
    if (card_meanwhile && card_program) card_meanwhile( kind );
    if (!card_timed) return;
    pthread_mutex_lock( &card_busy );
    card_take( (kind == CARD_READ || kind == CARD_WRITE ? 850 + bytes / 77.0 : 200) * card_timed );
    pthread_mutex_unlock( &card_busy );
}

/* A path as the FS service has it: without the device, and with one slash
 * before each name and none behind the last. */
static const char *card_path( const char *path )
{
    static __thread char paths[2][256];
    static __thread unsigned int turn;
    char *to = paths[++turn % 2], *start = to;

    if (!strncmp( path, "sdmc:", 5 )) path += 5;
    for (; *path && to < start + sizeof(paths[0]) - 1; path++)
        if (path[0] != '/' || (path[1] != '/' && path[1])) *to++ = *path;
    *to = 0;
    return start;
}

/* Lock held, here and in what follows with a node. */
static struct card_node *card_find( const char *path )
{
    unsigned int i;

    path = card_path( path );
    for (i = 0; i < card_node_count; i++)
        if (card_nodes[i].path[0] && !strcasecmp( card_nodes[i].path, path )) return &card_nodes[i];
    return NULL;
}

static struct card_node *card_make( const char *path, int dir )
{
    struct card_node *node = NULL;
    unsigned int i;

    for (i = 0; i < card_node_count && !node; i++) if (!card_nodes[i].path[0]) node = &card_nodes[i];
    if (!node)
    {
        assert( card_node_count < CARD_NODES );
        node = &card_nodes[card_node_count++];
    }
    memset( node, 0, sizeof(*node) );
    snprintf( node->path, sizeof(node->path), "%s", card_path( path ) );
    node->dir = dir;
    return node;
}

/* A folder's path ends without a slash, and the root is its empty string. */
static int card_in_dir( const struct card_node *node, const char *dir )
{
    size_t len = strlen( dir );

    return node->path[0] && !strncasecmp( node->path, dir, len ) && node->path[len] == '/' &&
           node->path[len + 1] && !strchr( node->path + len + 1, '/' );
}

static int card_parent_there( const char *path )
{
    struct card_node *node;
    char dir[128], *name;

    snprintf( dir, sizeof(dir), "%s", card_path( path ) );
    if (!(name = strrchr( dir, '/' )) || name == dir) return 1;
    *name = 0;
    return (node = card_find( dir )) && node->dir;
}

static void card_size( struct card_node *node, size_t size )
{
    if (size > node->room)
    {
        node->room = size + size / 2 + 4096;
        node->data = realloc( node->data, node->room );
        assert( node->data );
    }
    if (size > node->size) memset( node->data + node->size, 0, size - node->size );
    node->size = size;
}

static int card_error( struct _reent *r, int error )
{
    r->_errno = error;
    return -1;
}

static int card_open( struct _reent *r, void *fd, const char *path, int flags, int mode )
{
    int writes = (flags & O_ACCMODE) != O_RDONLY, error = 0;
    struct card_handle *handle = fd;
    struct card_node *node;
    unsigned int i;

    (void)mode;
    if (flags & O_CREAT) card_request( CARD_CREATE, 0 );
    card_request( CARD_OPEN, 0 );
    pthread_mutex_lock( &card_lock );
    node = card_find( path );
    if (!node && (flags & O_CREAT) && card_parent_there( path )) node = card_make( path, 0 );
    else if (node && (flags & (O_CREAT | O_EXCL)) == (O_CREAT | O_EXCL)) error = EEXIST;
    if (!node || node->dir) error = ENOENT;
    else if (node->writers || (writes && node->opens))
    {
        card_refused++;
        error = EIO;
    }
    if (!error)
    {
        for (i = 0; i < CARD_OBJECTS && card_objects[i].live; i++) {}
        assert( i < CARD_OBJECTS );
        memset( handle, 0, sizeof(*handle) );
        handle->object = &card_objects[i];
        handle->object->node = node;
        handle->object->live = 1;
        handle->object->writes = writes;
        handle->flags = flags;
        node->opens++;
        node->writers += writes;
        if (flags & O_TRUNC) card_size( node, 0 );
    }
    pthread_mutex_unlock( &card_lock );
    if (error) return card_error( r, error );
    if (flags & O_TRUNC) card_request( CARD_RESIZE, 0 );
    card_request( CARD_TIMES, 0 );
    return 0;
}

static int card_close( struct _reent *r, void *fd )
{
    struct card_object *object = ((struct card_handle *)fd)->object;

    (void)r;
    card_request( CARD_CLOSE, 0 );
    pthread_mutex_lock( &card_lock );
    assert( object->live );
    assert( !object->busy );  /* closed while the card was answering a request through it */
    object->live = 0;
    object->node->opens--;
    object->node->writers -= object->writes;
    pthread_mutex_unlock( &card_lock );
    return 0;
}

static ssize_t card_read( struct _reent *r, void *fd, char *buf, size_t len )
{
    struct card_handle *handle = fd;
    struct card_object *object = handle->object;
    struct card_node *node;
    size_t count = 0;

    if ((handle->flags & O_ACCMODE) == O_WRONLY) return card_error( r, EBADF );
    pthread_mutex_lock( &card_lock );
    assert( object->live );
    object->busy++;
    node = object->node;
    if ((size_t)handle->pos < node->size) count = node->size - (size_t)handle->pos;
    if (count > len) count = len;
    if (card_most && count > card_most) count = card_most;
    if (!card_program)
    {
        card_at_gate = 1;
        while (card_gate_closed) pthread_cond_wait( &card_gate, &card_lock );
        card_at_gate = 0;
    }
    pthread_mutex_unlock( &card_lock );
    card_request( CARD_READ, count );
    __atomic_add_fetch( &card_read_bytes[card_program], count, __ATOMIC_RELAXED );
    pthread_mutex_lock( &card_lock );
    assert( object->live && object->node == node );
    object->busy--;
    if (count) memcpy( buf, node->data + handle->pos, count );
    pthread_mutex_unlock( &card_lock );
    if (card_fail_ahead && !card_program) return card_error( r, EIO );
    handle->pos += count;
    return (ssize_t)count;
}

static ssize_t card_write( struct _reent *r, void *fd, const char *buf, size_t len )
{
    struct card_handle *handle = fd;
    struct card_node *node = handle->object->node;

    if ((handle->flags & O_ACCMODE) == O_RDONLY) return card_error( r, EBADF );
    card_request( CARD_WRITE, len );
    pthread_mutex_lock( &card_lock );
    assert( handle->object->live );
    if (handle->flags & O_APPEND) handle->pos = node->size;
    if (handle->pos + len > node->size) card_size( node, handle->pos + len );
    memcpy( node->data + handle->pos, buf, len );
    handle->pos += len;
    pthread_mutex_unlock( &card_lock );
    return (ssize_t)len;
}

static off_t card_seek( struct _reent *r, void *fd, off_t offset, int dir )
{
    struct card_handle *handle = fd;
    off_t pos = offset;

    if (dir == SEEK_CUR) pos += handle->pos;
    else if (dir == SEEK_END)
    {
        card_request( CARD_SIZE, 0 );
        pthread_mutex_lock( &card_lock );
        pos += handle->object->node->size;
        pthread_mutex_unlock( &card_lock );
    }
    if (pos < 0) return card_error( r, EINVAL );
    return handle->pos = pos;
}

static void card_stat_node( const struct card_node *node, struct stat *st )
{
    memset( st, 0, sizeof(*st) );
    st->st_mode = node->dir ? S_IFDIR | 0777 : S_IFREG | 0666;
    st->st_nlink = 1;
    st->st_size = node->dir ? 0 : node->size;
    st->st_mtime = 1000000 + (node - card_nodes);
}

static int card_fstat( struct _reent *r, void *fd, struct stat *st )
{
    (void)r;
    card_request( CARD_SIZE, 0 );
    pthread_mutex_lock( &card_lock );
    card_stat_node( ((struct card_handle *)fd)->object->node, st );
    pthread_mutex_unlock( &card_lock );
    return 0;
}

/* libnx has the file or folder open while it asks for the rest. */
static int card_stat( struct _reent *r, const char *path, struct stat *st )
{
    struct card_node *node;
    int error = 0;

    card_request( CARD_TYPE, 0 );
    if (!card_path( path )[0])  /* the root */
    {
        memset( st, 0, sizeof(*st) );
        st->st_mode = S_IFDIR | 0777;
        st->st_nlink = 1;
        card_request( CARD_OPEN, 0 );
        card_request( CARD_CLOSE, 0 );
        return 0;
    }
    pthread_mutex_lock( &card_lock );
    if (!card_find( path )) error = ENOENT;
    pthread_mutex_unlock( &card_lock );
    if (error) return card_error( r, error );
    card_request( CARD_OPEN, 0 );
    pthread_mutex_lock( &card_lock );
    if (!(node = card_find( path ))) error = ENOENT;
    else if (node->writers)
    {
        card_refused++;
        error = EIO;
    }
    else if (node->dir) node->listed++;
    else node->opens++;
    pthread_mutex_unlock( &card_lock );
    if (error) return card_error( r, error );
    if (!node->dir) card_request( CARD_SIZE, 0 );
    pthread_mutex_lock( &card_lock );
    card_stat_node( node, st );
    pthread_mutex_unlock( &card_lock );
    card_request( CARD_CLOSE, 0 );
    pthread_mutex_lock( &card_lock );
    if (node->dir) node->listed--;
    else node->opens--;
    pthread_mutex_unlock( &card_lock );
    if (S_ISREG( st->st_mode )) card_request( CARD_TIMES, 0 );
    return 0;
}

static int card_mkdir( struct _reent *r, const char *path, int mode )
{
    int error = 0;

    (void)mode;
    card_request( CARD_CREATE, 0 );
    pthread_mutex_lock( &card_lock );
    if (card_find( path )) error = EEXIST;
    else if (!card_parent_there( path )) error = ENOENT;
    else card_make( path, 1 );
    pthread_mutex_unlock( &card_lock );
    return error ? card_error( r, error ) : 0;
}

/* Whether path or anything under it is open. */
static int card_in_use( const char *path )
{
    size_t len = strlen( path = card_path( path ) );
    unsigned int i;

    for (i = 0; i < card_node_count; i++)
        if ((card_nodes[i].opens || card_nodes[i].listed) && !strncasecmp( card_nodes[i].path, path, len ) &&
            (!card_nodes[i].path[len] || card_nodes[i].path[len] == '/'))
            return 1;
    return 0;
}

static int card_remove( struct _reent *r, const char *path, int dir )
{
    struct card_node *node;
    unsigned int i;
    int error = 0;

    card_request( CARD_REMOVE, 0 );
    pthread_mutex_lock( &card_lock );
    if (!(node = card_find( path )) || node->dir != dir) error = ENOENT;
    else if (card_in_use( path ))
    {
        card_refused++;
        error = EIO;
    }
    for (i = 0; dir && !error && i < card_node_count; i++) if (card_in_dir( &card_nodes[i], node->path )) error = ENOTEMPTY;
    if (!error)
    {
        free( node->data );
        memset( node, 0, sizeof(*node) );
    }
    pthread_mutex_unlock( &card_lock );
    return error ? card_error( r, error ) : 0;
}

static int card_unlink( struct _reent *r, const char *path ) { return card_remove( r, path, 0 ); }
static int card_rmdir( struct _reent *r, const char *path ) { return card_remove( r, path, 1 ); }

static int card_rename( struct _reent *r, const char *from, const char *to )
{
    size_t len = strlen( card_path( from ) );
    struct card_node *node;
    unsigned int i;
    int error = 0;
    char rest[128];

    card_request( CARD_RENAME, 0 );
    pthread_mutex_lock( &card_lock );
    if (!(node = card_find( from )) || !card_parent_there( to )) error = ENOENT;
    else if (card_find( to )) error = EEXIST;
    else if (card_in_use( from ))
    {
        card_refused++;
        error = EIO;
    }
    else for (i = 0; i < card_node_count; i++)
    {
        node = &card_nodes[i];
        if (strncasecmp( node->path, card_path( from ), len ) || (node->path[len] && node->path[len] != '/')) continue;
        snprintf( rest, sizeof(rest), "%s", node->path + len );
        snprintf( node->path, sizeof(node->path), "%s%s", card_path( to ), rest );
    }
    pthread_mutex_unlock( &card_lock );
    return error ? card_error( r, error ) : 0;
}

static DIR_ITER *card_diropen( struct _reent *r, DIR_ITER *dir, const char *path )
{
    struct card_listing *listing = dir->dirStruct;
    int there;

    memset( listing, 0, sizeof(*listing) );
    snprintf( listing->dir, sizeof(listing->dir), "%s", card_path( path ) );
    card_request( CARD_OPEN, 0 );
    pthread_mutex_lock( &card_lock );
    there = !listing->dir[0] || ((listing->node = card_find( listing->dir )) && listing->node->dir);
    if (there && listing->node) listing->node->listed++;
    pthread_mutex_unlock( &card_lock );
    if (there) return dir;
    r->_errno = ENOENT;
    return NULL;
}

static int card_dirnext( struct _reent *r, DIR_ITER *dir, char *name, struct stat *st )
{
    struct card_listing *listing = dir->dirStruct;
    int found = 0;

    if (listing->given % CARD_LISTED == 0) card_request( CARD_LIST, 0 );
    pthread_mutex_lock( &card_lock );
    while (listing->next < card_node_count && !found)
    {
        const struct card_node *node = &card_nodes[listing->next++];

        if (!card_in_dir( node, listing->dir )) continue;
        strcpy( name, strrchr( node->path, '/' ) + 1 );
        if (st) card_stat_node( node, st );
        found = 1;
    }
    pthread_mutex_unlock( &card_lock );
    /* The end is where a request brings nothing. */
    if (!found && listing->given % CARD_LISTED) card_request( CARD_LIST, 0 );
    listing->given++;
    return found ? 0 : card_error( r, ENOENT );
}

static int card_dirclose( struct _reent *r, DIR_ITER *dir )
{
    struct card_listing *listing = dir->dirStruct;

    (void)r;
    card_request( CARD_CLOSE, 0 );
    pthread_mutex_lock( &card_lock );
    if (listing->node) assert( listing->node->listed-- > 0 );
    pthread_mutex_unlock( &card_lock );
    return 0;
}

/* How many folders are open. */
static inline unsigned int card_folders_open(void)
{
    unsigned int i, count = 0;

    for (i = 0; i < card_node_count; i++) count += card_nodes[i].listed;
    return count;
}

static int card_ftruncate( struct _reent *r, void *fd, off_t len )
{
    (void)r;
    card_request( CARD_RESIZE, 0 );
    pthread_mutex_lock( &card_lock );
    card_size( ((struct card_handle *)fd)->object->node, (size_t)len );
    pthread_mutex_unlock( &card_lock );
    return 0;
}

static int card_statvfs( struct _reent *r, const char *path, struct statvfs *st )
{
    (void)r;
    (void)path;
    memset( st, 0, sizeof(*st) );
    st->f_bsize = st->f_frsize = 4096;
    st->f_blocks = st->f_bfree = st->f_bavail = 1u << 24;
    return 0;
}

static int card_fsync( struct _reent *r, void *fd ) { (void)r; (void)fd; return 0; }

static const devoptab_t card_device =
{
    .structSize = sizeof(struct card_handle), .open_r = card_open, .close_r = card_close, .read_r = card_read,
    .write_r = card_write, .seek_r = card_seek, .fstat_r = card_fstat, .stat_r = card_stat, .lstat_r = card_stat,
    .fsync_r = card_fsync, .mkdir_r = card_mkdir, .rmdir_r = card_rmdir, .dirStateSize = sizeof(struct card_listing),
    .diropen_r = card_diropen, .dirnext_r = card_dirnext, .dirclose_r = card_dirclose, .rename_r = card_rename,
    .unlink_r = card_unlink, .ftruncate_r = card_ftruncate, .statvfs_r = card_statvfs,
};

static inline struct card_node *card_add( const char *path, size_t size )
{
    struct card_node *node;

    pthread_mutex_lock( &card_lock );
    assert( !card_find( path ) );
    node = card_make( path, 0 );
    card_size( node, size );
    pthread_mutex_unlock( &card_lock );
    return node;
}

static inline void card_add_dir( const char *path )
{
    pthread_mutex_lock( &card_lock );
    card_make( path, 1 );
    pthread_mutex_unlock( &card_lock );
}

static inline unsigned int card_all_requests( int program )
{
    unsigned int i, count = 0;

    for (i = 0; i < CARD_KINDS; i++) count += __atomic_load_n( &card_requests[program][i], __ATOMIC_RELAXED );
    return count;
}

static inline void card_forget_counts(void)
{
    memset( card_requests, 0, sizeof(card_requests) );
    memset( card_read_bytes, 0, sizeof(card_read_bytes) );
}

static inline void card_hold_ahead( int hold )
{
    pthread_mutex_lock( &card_lock );
    card_gate_closed = hold;
    pthread_cond_broadcast( &card_gate );
    pthread_mutex_unlock( &card_lock );
}

static inline int card_ahead_waits(void)
{
    int waits;

    pthread_mutex_lock( &card_lock );
    waits = card_at_gate;
    pthread_mutex_unlock( &card_lock );
    return waits;
}

/***********************************************************************
 * The program
 */
u64 armGetSystemTick(void) { return card_now(); }

#define KB 1024
#define MB (1024 * 1024)

/* The program's descriptors. */
static struct card_handle files[64];
static __handle handles[64];
static int is_open[64];

__handle *__get_handle( int fd )
{
    if (fd < 0 || fd >= 64 || !__atomic_load_n( &is_open[fd], __ATOMIC_ACQUIRE )) return NULL;
    handles[fd].fileStruct = &files[fd];
    return &handles[fd];
}

static inline int try_open( int fd, const char *path, int flags )
{
    assert( !is_open[fd] );
    if (devoptab_list[0]->open_r( _REENT, &files[fd], path, flags, 0666 )) return 0;
    __atomic_store_n( &is_open[fd], 1, __ATOMIC_RELEASE );
    return 1;
}

static inline void open_file( int fd, const char *path, int flags ) { assert( try_open( fd, path, flags ) ); }

static inline void close_file( int fd )
{
    __atomic_store_n( &is_open[fd], 0, __ATOMIC_RELEASE );
    assert( !devoptab_list[0]->close_r( _REENT, &files[fd] ) );
}

static inline ssize_t read_next( int fd, void *buf, size_t len ) { return devoptab_list[0]->read_r( _REENT, &files[fd], buf, len ); }
static inline void seek_to( int fd, long long at ) { assert( devoptab_list[0]->seek_r( _REENT, &files[fd], at, SEEK_SET ) == at ); }

static inline void stat_file( const char *path )
{
    struct stat st;

    assert( !devoptab_list[0]->stat_r( _REENT, path, &st ) );
}

/* What a file of this version holds: every four bytes say where they are. */
static unsigned int word( unsigned int version, unsigned long long index )
{
    return (unsigned int)((index + 1) * 2654435761u) ^ (version * 0x9e3779b9u);
}

static inline void fill( unsigned char *data, size_t size, unsigned int version )
{
    unsigned int value;
    size_t i;

    for (i = 0; i < size; i += 4)
    {
        value = word( version, i / 4 );
        memcpy( data + i, &value, size - i < 4 ? size - i : 4 );
    }
}

static inline int is_right( const char *buf, unsigned int version, long long offset, size_t size )
{
    unsigned int value = 0;
    size_t i;

    for (i = 0; i < size; i++)
    {
        if (!i || !((offset + (long long)i) & 3)) value = word( version, (offset + (long long)i) / 4 );
        if ((unsigned char)buf[i] != ((unsigned char *)&value)[(offset + (long long)i) & 3]) return 0;
    }
    return 1;
}

static inline struct card_node *add_file( const char *path, size_t size, unsigned int version )
{
    struct card_node *node = card_add( path, size );

    fill( node->data, size, version );
    return node;
}

/* The thread has nothing left to do. */
static inline void settle(void)
{
    for (;;)
    {
        int settled;

        pthread_mutex_lock( &sd_cache_mutex );
        settled = sd_ahead_idle && !sd_ahead_path;
        pthread_mutex_unlock( &sd_cache_mutex );
        if (settled) return;
        usleep( 20 );
    }
}

/* The thread stands at the gate with a request; reads on in fd until it does. */
static inline void wait_for_gate( int fd )
{
    unsigned int i;

    for (;;)
    {
        for (i = 0; i < 200; i++, usleep( 20 )) if (card_ahead_waits()) return;
        assert( devoptab_list[0]->read_r( _REENT, &files[fd], (char[64 * KB]){0}, 64 * KB ) == 64 * KB );
    }
}

static inline unsigned int asked( int program ) { return __atomic_load_n( &card_requests[program][CARD_READ], __ATOMIC_RELAXED ); }
static inline unsigned long long brought( int program ) { return __atomic_load_n( &card_read_bytes[program], __ATOMIC_RELAXED ); }

static inline void start( int ahead )
{
    card_program = 1;
    devoptab_list[0] = &card_device;
    assert( wine_nx_sd_cache_install() );
    if (ahead) assert( wine_nx_sd_ahead_start() );
    if (ahead) settle();
}

static char buffer[8 * MB];

/***********************************************************************
 * Tests, each in a process of its own: a thread that reads ahead starts and
 * ends once in one
 */
struct card_test { const char *name; void (*run)(void); };

static inline int in_child( void (*test)(void) )
{
    int status;
    pid_t pid;

    fflush( stdout );
    if (!(pid = fork()))
    {
        test();
        assert( !card_folders_open() );
        exit( 0 );
    }
    assert( pid > 0 && waitpid( pid, &status, 0 ) == pid );
    return WIFEXITED( status ) && !WEXITSTATUS( status );
}

/* Runs them all, or the one of a name. Returns 1 when one failed. */
static inline int card_run( const struct card_test *tests, unsigned int count, const char *name )
{
    unsigned int i;
    int failed = 0;

    for (i = 0; i < count; i++)
    {
        if (name && strcmp( name, tests[i].name )) continue;
        if (in_child( tests[i].run )) printf( "%s: passed\n", tests[i].name );
        else
        {
            printf( "%s: FAILED\n", tests[i].name );
            failed = 1;
        }
    }
    return failed;
}

#endif
