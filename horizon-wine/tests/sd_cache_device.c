/* Host test for the sdmc device wrapper. */
#include <assert.h>
#include <stdlib.h>
#include <string.h>

static int fail_calloc, fail_strdup;

static void *test_calloc( size_t count, size_t size )
{
    if (fail_calloc) { fail_calloc = 0; return NULL; }
    return calloc( count, size );
}

static char *test_strdup( const char *str )
{
    if (fail_strdup) { fail_strdup = 0; return NULL; }
    return strdup( str );
}

#define calloc test_calloc
#define strdup test_strdup
#include "../source/sd_cache.c"
#undef calloc
#undef strdup

__thread struct _reent test_reent;
u64 test_system_tick = 1;
static char heap;
char *fake_heap_start = &heap, *fake_heap_end = &heap;
const devoptab_t *devoptab_list[2];

static unsigned char data[15 * 1024 * 1024 + 17];
static size_t data_size;
static unsigned int card_reads, card_writes, card_opens, card_closes, card_fstats, card_truncates;
static int fail_open, fail_open_kept, fail_truncate, fail_write, card_missing, card_dir, fail_stat, fail_fstat;
static unsigned long long card_room;  /* what a file can still grow by */
static unsigned int card_asks;        /* for the room left */
static Result card_result;            /* of the last request that failed */
static int fail_read;       /* the request with this number from now fails, from 1 */
static size_t card_most;    /* the most one request brings, 0 for all of it */
static unsigned int card_stats;
static void (*during_write)(void), (*during_stat)(void), (*during_read)(void), (*during_truncate)(void);
struct test_file { off_t pos; int flags; };
static struct test_file reader, writer;

/* Descriptor 5 is the writer's; 6 is another device's. */
__handle *__get_handle( int fd )
{
    static __handle card_handle = { 0, 1, &writer }, other_handle = { 1, 1, &writer };

    return fd == 5 ? &card_handle : fd == 6 ? &other_handle : NULL;
}

int FindDevice( const char *name ) { return strcmp( name, "sdmc:" ) ? -1 : 0; }
Result fsdevGetLastResult( void ) { return card_result; }

/* Room for the file to be size bytes, or the FS service's error for a full
 * SD card, 2002-0039, which libnx knows no errno for. */
static int card_grow( struct _reent *r, unsigned long long size )
{
    if (size <= data_size) return 0;
    if (size - data_size > card_room)
    {
        card_result = 2 | 39 << 9;
        r->_errno = EIO;
        return -1;
    }
    card_room -= size - data_size;
    return 0;
}
static char last_trace[512], trace_before[512];
void wine_nx_runtime_trace( const char *msg )
{
    memcpy( trace_before, last_trace, sizeof(last_trace) );
    snprintf( last_trace, sizeof(last_trace), "%s", msg );
}

static int card_open( struct _reent *r, void *fd, const char *path, int flags, int mode )
{
    struct test_file *file = fd;

    (void)path;
    (void)mode;
    card_opens++;
    if (fail_open) { r->_errno = EACCES; return -1; }
    /* As a card that lost the file: opened only by creating it again. */
    if (card_missing && !(flags & O_CREAT)) { r->_errno = ENOENT; return -1; }
    card_missing = 0;
    /* As a card out of handles while any are kept or parked. */
    if (fail_open_kept && (sd_kept_count || sd_parked_count)) { r->_errno = EMFILE; return -1; }
    file->pos = 0;
    file->flags = flags;
    if (flags & O_TRUNC) data_size = 0;
    return 0;
}

static int card_close( struct _reent *r, void *fd ) { (void)r; (void)fd; card_closes++; return 0; }

static off_t card_seek( struct _reent *r, void *fd, off_t offset, int dir )
{
    struct test_file *file = fd;
    off_t pos = offset + (dir == SEEK_CUR ? file->pos : dir == SEEK_END ? (off_t)data_size : 0);

    if (pos < 0) { r->_errno = EINVAL; return -1; }
    return file->pos = pos;
}

static ssize_t card_read( struct _reent *r, void *fd, char *buf, size_t len )
{
    struct test_file *file = fd;

    card_reads++;
    if (during_read)
    {
        void (*run)(void) = during_read;

        during_read = NULL;
        run();
    }
    if ((file->flags & O_ACCMODE) == O_WRONLY) { r->_errno = EBADF; return -1; }
    if (fail_read && !--fail_read) { r->_errno = EIO; return -1; }
    if ((size_t)file->pos >= data_size) return 0;
    if (len > data_size - file->pos) len = data_size - file->pos;
    if (card_most && len > card_most) len = card_most;
    memcpy( buf, data + file->pos, len );
    file->pos += len;
    return len;
}

static ssize_t card_write( struct _reent *r, void *fd, const char *buf, size_t len )
{
    struct test_file *file = fd;

    card_writes++;
    if ((file->flags & O_ACCMODE) == O_RDONLY) { r->_errno = EBADF; return -1; }
    if (fail_write) { card_result = 2; r->_errno = EIO; return -1; }
    if (during_write) during_write();
    if (file->flags & O_APPEND) file->pos = data_size;
    assert( file->pos >= 0 && file->pos + len <= sizeof(data) );
    if (card_grow( r, file->pos + len )) return -1;
    memcpy( data + file->pos, buf, len );
    file->pos += len;
    if ((size_t)file->pos > data_size) data_size = file->pos;
    return len;
}

static int parked( const char *path );

/* The time moves with every write, as the card's does. libnx's stat opens the
 * file to read its size, which the card refuses while a handle has it open
 * for writing, as a parked close's does: EIO. */
static int card_stat( struct _reent *r, const char *path, struct stat *st )
{
    (void)r;
    (void)path;
    if (path)
    {
        card_stats++;
        if (during_stat) during_stat();
        if (fail_stat)
        {
            r->_errno = ENOENT;
            return -1;
        }
        if (parked( path ))
        {
            r->_errno = EIO;
            return -1;
        }
    }
    memset( st, 0, sizeof(*st) );
    st->st_size = data_size;
    st->st_mode = (card_dir ? S_IFDIR : S_IFREG) | 0666;
    st->st_mtime = 1000 + card_writes;
    return 0;
}

static int card_fstat( struct _reent *r, void *fd, struct stat *st )
{
    (void)fd;
    card_fstats++;
    if (fail_fstat)
    {
        r->_errno = EIO;
        return -1;
    }
    return card_stat( r, NULL, st );
}

static int kept( const char *path )
{
    unsigned int i;

    for (i = 0; i < SD_KEPT_HANDLES; i++)
        if (sd_kept[i].path && sd_cache_same_path( sd_kept[i].path, path )) return 1;
    return 0;
}

static int parked( const char *path )
{
    const struct sd_parked *park;

    for (park = sd_parked; park; park = park->next)
        if (sd_cache_same_path( park->path, path )) return 1;
    return 0;
}

/* The card refuses to delete or rename a file with a handle open. */
static int card_unlink( struct _reent *r, const char *path )
{
    (void)r;
    assert( !kept( path ) && !parked( path ) );
    return 0;
}

static int card_rename( struct _reent *r, const char *from, const char *to )
{
    (void)r;
    (void)from;
    (void)to;
    assert( !sd_kept_count && !sd_parked_count );
    return 0;
}

static int card_ftruncate( struct _reent *r, void *fd, off_t len )
{
    struct test_file *file = fd;

    card_truncates++;
    if (during_truncate) during_truncate();
    if (fail_truncate || (file->flags & O_ACCMODE) == O_RDONLY) { card_result = 2; r->_errno = EIO; return -1; }
    if (card_grow( r, (unsigned long long)len )) return -1;
    data_size = len;
    return 0;
}

static int card_statvfs( struct _reent *r, const char *path, struct statvfs *space )
{
    assert( !strcmp( path, "sdmc:/" ) );
    card_asks++;
    if (fail_stat) { r->_errno = EIO; return -1; }
    memset( space, 0, sizeof(*space) );
    space->f_bsize = space->f_frsize = 1;
    space->f_blocks = 1ull << 40;
    space->f_bfree = space->f_bavail = card_room;
    return 0;
}

static int card_fsync( struct _reent *r, void *fd ) { (void)r; (void)fd; return 0; }

static int card_mkdir( struct _reent *r, const char *path, int mode )
{
    (void)path;
    (void)mode;
    r->_errno = EIO;
    return -1;
}

static const devoptab_t card = {
    .structSize = sizeof(struct test_file), .open_r = card_open, .close_r = card_close, .read_r = card_read, .write_r = card_write,
    .seek_r = card_seek, .fstat_r = card_fstat, .stat_r = card_stat,
    .unlink_r = card_unlink, .rename_r = card_rename, .ftruncate_r = card_ftruncate, .statvfs_r = card_statvfs,
    .mkdir_r = card_mkdir, .fsync_r = card_fsync,
};

static void reset(void)
{
    size_t i;

    while (sd_cache_files) sd_cache_close( &test_reent, sd_cache_files->key );
    sd_parked_finish( &test_reent, NULL );
    assert( !sd_parked_count && !sd_parked && !sd_trunc_count );
    sd_kept_close( &test_reent, NULL );
    assert( !sd_kept_count );
    /* What closed readers left for the next open of their paths. */
    sd_cache_shelf_forget( &sd_cache_pool, NULL );
    sd_cache_pool.no_shelf = 0;
    sd_stat_forget_all( &sd_stat_cache );
    memset( sd_cache_closed_tally, 0, sizeof(sd_cache_closed_tally) );
    assert( !sd_cache_pool.used && !sd_cache_pool.held && !sd_write_buffers && !sd_write_queued );
    sd_cache_pool.max = SD_CACHE_POOL_MIN;
    sd_cache_off = fail_open = fail_open_kept = 0;
    card_reads = card_writes = wine_nx_sd_reads = wine_nx_sd_hits = 0;
    card_opens = card_closes = card_fstats = wine_nx_sd_kept_opens = wine_nx_sd_fstat_hits = 0;
    card_truncates = wine_nx_sd_closes_parked = wine_nx_sd_parked_taken = wine_nx_sd_truncs_later = 0;
    wine_nx_sd_lengths_later = 0;
    wine_nx_sd_writes_behind = 0;
    sd_cache_noted = 0;
    last_trace[0] = 0;
    fail_truncate = fail_write = card_missing = card_dir = fail_stat = fail_fstat = fail_read = 0;
    card_most = 0;
    card_stats = wine_nx_sd_stat_refills = wine_nx_sd_stats = wine_nx_sd_stat_hits = 0;
    during_stat = NULL;
    for (i = 0; i < SD_PARKED_MAX; i++)
    {
        free( sd_refill[i] );
        sd_refill[i] = NULL;
    }
    test_system_tick = 1;
    sd_cache_settled_at = 0;
    sd_room_left = sd_room_answered = SD_ROOM_UNKNOWN;
    sd_room_asked_at = sd_room_told = 0;
    card_room = 1ull << 38;
    card_asks = 0;
    card_result = 0;
    during_write = during_read = during_truncate = NULL;
    data_size = sizeof(data);
    for (i = 0; i < data_size; i++) data[i] = (unsigned char)(i * 37 + (i >> 9));
}

static char read_byte( struct test_file *file )
{
    char value;

    assert( !sd_cache_seek( &test_reent, file, 0, SEEK_SET ) );
    assert( sd_cache_read_file( &test_reent, file, &value, 1 ) == 1 );
    return value;
}

static void test_open_writer(void)
{
    assert( !sd_cache_open( &test_reent, &reader, "sdmc:/other.bin", O_RDONLY, 0 ) );
    assert( read_byte( &reader ) == data[0] && card_reads == 1 );
    assert( !sd_cache_open( &test_reent, &writer, "sdmc:/cache.bin", O_RDWR, 0 ) );
    assert( !sd_cache_off );
    assert( read_byte( &reader ) == data[0] && card_reads == 1 );
    assert( read_byte( &writer ) == data[0] && card_reads == 2 );
    assert( read_byte( &writer ) == data[0] && card_reads == 2 );
}

static void test_open_failure(void)
{
    assert( !sd_cache_open( &test_reent, &reader, "sdmc:/cache.bin", O_RDONLY, 0 ) );
    read_byte( &reader );
    fail_open = 1;
    assert( sd_cache_open( &test_reent, &writer, "sdmc:/cache.bin", O_RDWR | O_TRUNC, 0 ) == -1 );
    assert( test_reent._errno == EACCES && !sd_cache_off );
    assert( read_byte( &reader ) == data[0] && card_reads == 1 );
}

static void test_tracking_failure(void)
{
    const int flags[] = { O_RDONLY, O_RDWR, O_RDWR | O_CREAT, O_RDWR | O_TRUNC, O_WRONLY | O_APPEND };
    unsigned int i, allocation;

    for (allocation = 0; allocation < 2; allocation++)
    for (i = 0; i < sizeof(flags) / sizeof(flags[0]); i++)
    {
        reset();
        assert( !sd_cache_open( &test_reent, &reader, "sdmc:/cache.bin", O_RDONLY, 0 ) );
        read_byte( &reader );
        if (allocation) fail_strdup = 1;
        else fail_calloc = 1;
        assert( !sd_cache_open( &test_reent, &writer, "sdmc:/cache.bin", flags[i], 0 ) );
        assert( !sd_cache_find( sd_cache_files, &writer ) );
        assert( sd_cache_off == ((flags[i] & O_ACCMODE) != O_RDONLY) );
        assert( sd_cache_pool.used == (sd_cache_off ? 0 : 1) );
    }
}

static void test_truncate(void)
{
    char byte;

    assert( !sd_cache_open( &test_reent, &reader, "sdmc:/cache.bin", O_RDONLY, 0 ) );
    read_byte( &reader );
    assert( !sd_cache_open( &test_reent, &writer, "sdmc:/cache.bin", O_RDWR | O_TRUNC, 0 ) );
    assert( !sd_cache_off );
    assert( !sd_cache_seek( &test_reent, &reader, 0, SEEK_SET ) );
    assert( !sd_cache_read_file( &test_reent, &reader, &byte, 1 ) );
}

static void test_held_write(void)
{
    assert( !sd_cache_open( &test_reent, &writer, "sdmc:/cache.bin", O_RDWR | O_CREAT, 0 ) );
    read_byte( &writer );
    assert( !sd_cache_seek( &test_reent, &writer, 0, SEEK_SET ) );
    assert( sd_cache_write_file( &test_reent, &writer, "X", 1 ) == 1 );
    assert( data[0] != 'X' );
    assert( read_byte( &writer ) == 'X' && data[0] == 'X' );
    assert( read_byte( &writer ) == 'X' && card_reads == 2 );
}

static void read_while_writing(void)
{
    struct stat st;

    assert( read_byte( &reader ) == data[0] );
    assert( !sd_cache_stat( &test_reent, "sdmc:/cache.bin", &st ) );
    assert( st.st_size == (off_t)data_size );
}

static void test_shared_write(void)
{
    assert( !sd_cache_open( &test_reent, &reader, "sdmc:/cache.bin", O_RDONLY, 0 ) );
    assert( !sd_cache_open( &test_reent, &writer, "sdmc:/CACHE.BIN", O_RDWR | O_CREAT, 0 ) );
    read_byte( &reader );
    during_write = read_while_writing;
    assert( sd_cache_write_file( &test_reent, &writer, "X", 1 ) == 1 );
    during_write = NULL;
    assert( data[0] == 'X' );
    assert( read_byte( &reader ) == 'X' );
}

static void test_append(void)
{
    struct stat st;
    char byte;

    data_size = 1024;
    assert( !sd_cache_open( &test_reent, &reader, "sdmc:/cache.bin", O_RDONLY, 0 ) );
    assert( !sd_cache_open( &test_reent, &writer, "sdmc:/cache.bin", O_WRONLY | O_APPEND, 0 ) );
    read_byte( &reader );
    during_write = read_while_writing;
    assert( sd_cache_write_file( &test_reent, &writer, "X", 1 ) == 1 );
    during_write = NULL;
    assert( sd_cache_seek( &test_reent, &reader, 1024, SEEK_SET ) == 1024 );
    assert( sd_cache_read_file( &test_reent, &reader, &byte, 1 ) == 1 && byte == 'X' );
    assert( !sd_cache_stat( &test_reent, "sdmc:/cache.bin", &st ) && st.st_size == 1025 );
}

static void write_text( const char *text )
{
    assert( sd_cache_write_file( &test_reent, &writer, text, strlen( text ) ) == (ssize_t)strlen( text ) );
}

static void write_during_copy(void) { write_text( "held" ); }

static void write_directly_during_copy(void)
{
    static char block[SD_WRITE_DIRECT];

    memset( block, 'd', sizeof(block) );
    assert( sd_cache_write_file( &test_reent, &writer, block, sizeof(block) ) == sizeof(block) );
}

static void copy_during_write(void)
{
    char copy[4];

    assert( wine_nx_sd_copy_open_file( 5, copy, 4 ) && !memcmp( copy, "save", 4 ) );
}

/* A copy has what the program wrote, held back or not, and the program's next
 * write goes where it would have gone without the copy, whichever of the two
 * is under way when the other starts. */
static void test_copy_open_file(void)
{
    static char copy[4 * SD_WRITE_DIRECT];

    data_size = 0;
    assert( !sd_cache_open( &test_reent, &writer, "sdmc:/save.bin", O_RDWR | O_CREAT, 0 ) );
    write_text( "save" );
    assert( !data_size );  /* held */
    assert( wine_nx_sd_copy_open_file( 5, copy, 4 ) && !memcmp( copy, "save", 4 ) );
    assert( sd_write_buffers && sd_write_buffers->len == 4 );  /* the window is the writer's still */
    assert( sd_cache_seek( &test_reent, &writer, 0, SEEK_CUR ) == 4 );

    during_read = write_during_copy;
    assert( wine_nx_sd_copy_open_file( 5, copy, 4 ) && !memcmp( copy, "save", 4 ) );
    write_text( "end" );
    assert( sd_cache_seek( &test_reent, &writer, 0, SEEK_CUR ) == 11 );

    during_read = write_directly_during_copy;
    assert( wine_nx_sd_copy_open_file( 5, copy, 11 ) && !memcmp( copy, "saveheldend", 11 ) );
    during_write = copy_during_write;
    write_directly_during_copy();
    during_write = NULL;
    write_text( "last" );
    assert( wine_nx_sd_copy_open_file( 5, copy, 15 ) );
    assert( data_size == 11 + 2 * SD_WRITE_DIRECT + 4 );
    assert( !memcmp( data, "saveheldend", 11 ) && data[11] == 'd' && data[data_size - 5] == 'd' );
    assert( !memcmp( data + data_size - 4, "last", 4 ) );

    /* More than there is, a file that is not on the card, and no such descriptor. */
    assert( sizeof(copy) > data_size && !wine_nx_sd_copy_open_file( 5, copy, sizeof(copy) ) );
    assert( !wine_nx_sd_copy_open_file( 6, copy, 4 ) && !wine_nx_sd_copy_open_file( 7, copy, 4 ) );
    /* A file open only for writing. */
    assert( !sd_cache_close( &test_reent, &writer ) );
    assert( !sd_cache_open( &test_reent, &writer, "sdmc:/save.bin", O_WRONLY, 0 ) );
    assert( !wine_nx_sd_copy_open_file( 5, copy, 4 ) );
}

static void read_past_during_read(void)
{
    char byte[3];

    assert( sd_cache_read_file( &test_reent, &writer, byte, 3 ) == 3 );
}

/* pread() has the bytes at the offset, held back or not, and the program's own
 * reads and writes go on where they were, one under way in the middle too. */
static void test_read_open_file(void)
{
    static char buf[SD_CACHE_CHUNK * 3], same[sizeof(buf)];
    const size_t whole = data_size;
    unsigned int i, seed = 11, reads;
    ssize_t got, want;
    long long at;
    size_t size;

    assert( !sd_cache_open( &test_reent, &writer, "sdmc:/data.bin", O_RDWR, 0 ) );
    assert( sd_cache_seek( &test_reent, &writer, 77, SEEK_SET ) == 77 );
    /* Small ones share the chunks that the program's own reads fill. */
    assert( wine_nx_sd_read_open_file( 5, buf, 10, 1000 ) == 10 && !memcmp( buf, data + 1000, 10 ) );
    assert( card_reads == 1 && !wine_nx_sd_hits );
    assert( wine_nx_sd_read_open_file( 5, buf, 4000, 5000 ) == 4000 && !memcmp( buf, data + 5000, 4000 ) );
    assert( sd_cache_read_file( &test_reent, &writer, buf, 5 ) == 5 && !memcmp( buf, data + 77, 5 ) );
    assert( card_reads == 1 && wine_nx_sd_hits == 2 );
    /* A large one goes to the card once, at the end of the file too. */
    assert( wine_nx_sd_read_open_file( 5, buf, sizeof(buf), 3 ) == sizeof(buf) && !memcmp( buf, data + 3, sizeof(buf) ) );
    assert( card_reads == 2 );
    assert( wine_nx_sd_read_open_file( 5, buf, sizeof(buf), whole - 70000 ) == 70000 );
    assert( !memcmp( buf, data + whole - 70000, 70000 ) && card_reads == 3 );
    /* One that the card answers in parts is still all of it. */
    card_most = 50000;
    assert( wine_nx_sd_read_open_file( 5, buf, sizeof(buf), 9 ) == sizeof(buf) && !memcmp( buf, data + 9, sizeof(buf) ) );
    card_most = 0;
    assert( sd_cache_seek( &test_reent, &writer, 0, SEEK_CUR ) == 82 );
    /* The program reads by its position while the card answers. */
    during_read = read_past_during_read;
    assert( wine_nx_sd_read_open_file( 5, buf, sizeof(buf), 500 ) == sizeof(buf) && !memcmp( buf, data + 500, sizeof(buf) ) );
    assert( sd_cache_seek( &test_reent, &writer, 0, SEEK_CUR ) == 85 );

    /* Whatever is asked for, it is what a read from there gives. */
    for (i = 0; i < 4000; i++)
    {
        seed = seed * 1103515245 + 12345;
        size = (seed >> 7) % (i % 10 ? 9000 : sizeof(buf));
        at = (long long)(((unsigned long long)seed * 2654435761u >> 12) % (whole + 20000));
        if (i % 7 == 3)
        {
            /* Written, and held back with those before it. */
            char text[8];

            snprintf( text, sizeof(text), "%u", i );
            assert( sd_cache_seek( &test_reent, &writer, at % (long long)(whole - 8), SEEK_SET ) != -1 );
            write_text( text );
        }
        want = at >= (long long)whole ? 0 : at + (long long)size > (long long)whole ? (ssize_t)(whole - at) : (ssize_t)size;
        assert( sd_cache_seek( &test_reent, &writer, 1234, SEEK_SET ) == 1234 );
        got = wine_nx_sd_read_open_file( 5, buf, size, at );
        assert( got == want );
        assert( sd_cache_seek( &test_reent, &writer, 0, SEEK_CUR ) == 1234 );
        assert( sd_cache_seek( &test_reent, &writer, (off_t)at, SEEK_SET ) == (off_t)at );
        if (size) assert( sd_cache_read_file( &test_reent, &writer, same, size ) == want );
        assert( !memcmp( buf, same, (size_t)want ) );
    }
    assert( data_size == whole );

    /* A failure on the way is one: fewer bytes would say the file ends there. */
    assert( !wine_nx_sd_read_open_file( 5, buf, 0, 0 ) );
    card_most = 60000;
    fail_read = 2;
    assert( wine_nx_sd_read_open_file( 5, buf, sizeof(buf), 0 ) == -1 && test_reent._errno == EIO );
    card_most = 0;
    sd_cache_drop( sd_cache_files, &sd_cache_pool );
    fail_read = 1;
    assert( wine_nx_sd_read_open_file( 5, buf, 100, 0 ) == -1 );
    assert( wine_nx_sd_read_open_file( 5, buf, 100, 0 ) == 100 && !memcmp( buf, data, 100 ) );

    /* Not this device's: another's, no such descriptor, nowhere in a file. */
    assert( wine_nx_sd_read_open_file( 6, buf, 4, 0 ) == -2 && wine_nx_sd_read_open_file( 7, buf, 4, 0 ) == -2 );
    assert( wine_nx_sd_read_open_file( 5, buf, 4, -1 ) == -2 );
    /* With the cache off, and for a file open only to be written. */
    sd_cache_off = 1;
    reads = card_reads;
    assert( wine_nx_sd_read_open_file( 5, buf, 100, 40 ) == 100 && !memcmp( buf, data + 40, 100 ) && card_reads == reads + 1 );
    sd_cache_off = 0;
    assert( !sd_cache_close( &test_reent, &writer ) );
    assert( !sd_cache_open( &test_reent, &writer, "sdmc:/data.bin", O_WRONLY, 0 ) );
    assert( wine_nx_sd_read_open_file( 5, buf, 4, 0 ) == -1 && test_reent._errno == EBADF );
    assert( wine_nx_sd_read_open_file( 5, buf, sizeof(buf), 0 ) == -1 );
}

static const char full_save[] = "sdmc:/saves/slot1.sav";

static void open_save( int flags )
{
    assert( !sd_cache_open( &test_reent, &writer, full_save, flags | O_RDWR | O_CREAT, 0 ) );
}

/* -1 with errno set when the card is said to be full, else all of it. */
static int save( const void *ptr, size_t len )
{
    ssize_t ret;

    test_reent._errno = 0;
    if ((ret = sd_cache_write_file( &test_reent, &writer, ptr, len )) == (ssize_t)len) return 0;
    assert( ret == -1 && test_reent._errno == ENOSPC );
    return -1;
}

/* A write held back is told as written, so there has to be room for it. */
static void test_card_room(void)
{
    static char big[1024 * 1024], back[sizeof(big)];
    const u64 second = 1000000000;
    unsigned int i, writes;
    size_t end;

    for (i = 0; i < sizeof(big); i++) big[i] = (char)(i * 7 + (i >> 11));
    /* Asked once something was written, by the flusher; not again soon, and
     * not at all while nothing is written. */
    wine_nx_sd_cache_flush();
    assert( !card_asks );
    open_save( O_TRUNC );
    assert( !save( "one", 3 ) && !card_writes && !card_asks );
    wine_nx_sd_cache_flush();
    assert( card_writes == 1 && card_asks == 1 && sd_room_left == (long long)card_room );
    test_system_tick += 3600 * second;
    wine_nx_sd_cache_flush();
    assert( card_asks == 1 );
    assert( !save( "two", 3 ) && card_writes == 1 );
    wine_nx_sd_cache_flush();
    assert( card_writes == 2 && card_asks == 2 );
    test_system_tick += 29 * second;
    assert( !save( "three", 5 ) );
    wine_nx_sd_cache_flush();
    assert( card_writes == 3 && card_asks == 2 && sd_room_left == (long long)card_room && !last_trace[0] );
    /* A card that does not say keeps the last answer. */
    test_system_tick += 2 * second;
    fail_stat = 1;
    assert( !save( "four", 4 ) );
    wine_nx_sd_cache_flush();
    fail_stat = 0;
    assert( card_asks == 3 && sd_room_left == (long long)card_room && data_size == 15 );

    /* Down to 2 MB above what may be held at once: those can be, and what
     * comes after goes to the card, behind them. */
    card_room = SD_ROOM_MARGIN + 2 * sizeof(big) + 8;
    test_system_tick += 30 * second;
    assert( !save( "five", 4 ) );
    wine_nx_sd_cache_flush();
    assert( card_asks == 4 && sd_room_left == SD_ROOM_MARGIN + 2 * (long long)sizeof(big) + 4 && !last_trace[0] );
    writes = card_writes;
    assert( !save( big, sizeof(big) ) && !save( big, sizeof(big) ) && card_writes == writes );
    assert( !save( "six.", 4 ) && card_writes == writes );
    assert( !save( "seven", 5 ) && card_writes == writes + 4 && !sd_write_queued );
    assert( data_size == 19 + 2 * sizeof(big) + 9 );
    assert( !memcmp( data, "onetwothreefourfive", 19 ) && !memcmp( data + 19, big, sizeof(big) ) );
    assert( !memcmp( data + 19 + sizeof(big), big, sizeof(big) ) && !memcmp( data + 19 + 2 * sizeof(big), "six.seven", 9 ) );
    /* From then on each at once. The flusher says so in the log, once, and asks
     * every second that something is written. */
    for (i = 0; i < 20; i++)
    {
        assert( !save( "x", 1 ) && card_writes == writes + 5 + i );
        test_system_tick += second / 4;
        wine_nx_sd_cache_flush();
        assert( card_writes == writes + 5 + i );
        assert( card_asks == 4 + (i + 1) / 4 );
        if (i < 2) assert( !last_trace[0] );
        if (i == 3) assert( !strcmp( last_trace, "[FS] the card is nearly full, 47 MB left: writes are not held back" ) );
        if (i == 4) last_trace[0] = 0;
    }
    assert( !last_trace[0] );

    /* A save that does not fit: the write that no longer does fails, and those
     * before it are there. */
    card_room = sizeof(big) + 10;
    end = data_size;
    writes = card_writes;
    assert( !save( big, sizeof(big) ) && !save( "0123456", 7 ) );
    assert( save( "89abcdef", 8 ) && card_writes == writes + 3 );
    assert( !save( "789", 3 ) && data_size == end + sizeof(big) + 10 && !card_room );
    assert( save( "!", 1 ) && save( big, sizeof(big) ) );
    assert( sd_cache_seek( &test_reent, &writer, 0, SEEK_CUR ) == (off_t)data_size );
    /* What is there can be written over. */
    assert( sd_cache_seek( &test_reent, &writer, (off_t)end, SEEK_SET ) == (off_t)end );
    assert( !save( big + 1, sizeof(big) - 1 ) );
    assert( sd_cache_seek( &test_reent, &writer, (off_t)end, SEEK_SET ) == (off_t)end );
    assert( sd_cache_read_file( &test_reent, &writer, back, sizeof(back) ) == sizeof(back) );
    assert( !memcmp( back, big + 1, sizeof(big) - 1 ) && back[sizeof(big) - 1] == big[sizeof(big) - 1] );
    /* So does a file that is to grow, and a folder. */
    assert( sd_cache_ftruncate( &test_reent, &writer, (off_t)data_size + 1 ) == -1 && test_reent._errno == ENOSPC );
    assert( sd_cache_mkdir( &test_reent, "sdmc:/new", 0777 ) == -1 && test_reent._errno == ENOSPC );
    card_result = 2 | 1 << 9;
    assert( sd_cache_mkdir( &test_reent, "sdmc:/new", 0777 ) == -1 && test_reent._errno == EIO );

    /* Something was deleted: held back again. */
    card_room = 1ull << 34;
    test_system_tick += second;
    assert( !save( "y", 1 ) );
    wine_nx_sd_cache_flush();
    assert( sd_room_left == (long long)card_room && !last_trace[0] );
    writes = card_writes;
    assert( !save( "z", 1 ) && card_writes == writes );
    /* A file made longer takes room as well. */
    assert( !sd_cache_ftruncate( &test_reent, &writer, 3 * sizeof(big) ) );
    assert( sd_room_left < (1ll << 34) - 2 * (long long)sizeof(big) );
    assert( !sd_cache_close( &test_reent, &writer ) );
}

/* Room that went without a sign, taken by the console itself: bytes held are
 * refused when the program was told they were written. Its next call says so. */
static void test_card_filled(void)
{
    static char big[SD_WRITE_DIRECT + 1];
    struct test_file other;
    unsigned int writes;
    char byte;

    open_save( O_TRUNC );
    assert( !save( "start", 5 ) );
    wine_nx_sd_cache_flush();
    assert( data_size == 5 && !last_trace[0] );
    card_room = 100;
    assert( !save( big, sizeof(big) ) && !save( "after", 5 ) );
    wine_nx_sd_cache_flush();
    assert( !strcmp( last_trace, "[FS] held writes to sdmc:/saves/slot1.sav failed after it was opened: the card is full" ) );
    assert( data_size == 5 && !sd_write_queued );
    /* Told once. The next is the card's own answer, as nothing is held now. */
    writes = card_writes;
    assert( save( "more", 4 ) && card_writes == writes );
    assert( sd_cache_seek( &test_reent, &writer, 0, SEEK_CUR ) == (off_t)sizeof(big) + 10 );
    assert( save( "more", 4 ) && card_writes == writes + 1 && data_size == 5 );
    assert( sd_cache_seek( &test_reent, &writer, 5, SEEK_SET ) == 5 );
    assert( !save( "more", 4 ) && card_writes == writes + 2 && data_size == 9 );
    assert( save( big, sizeof(big) ) && card_writes == writes + 3 );
    assert( !sd_cache_close( &test_reent, &writer ) );

    /* By fsync, */
    reset();
    open_save( O_TRUNC );
    card_room = 2;
    assert( !save( "abc", 3 ) );
    wine_nx_sd_cache_flush();
    test_reent._errno = 0;
    assert( sd_cache_fsync( &test_reent, &writer ) == -1 && test_reent._errno == ENOSPC );
    assert( !sd_cache_fsync( &test_reent, &writer ) );
    /* a close, which leaves nothing parked then: what was written since goes, */
    reset();
    open_save( O_TRUNC );
    card_room = 2;
    assert( !save( "abc", 3 ) );
    wine_nx_sd_cache_flush();
    sd_room_left = SD_ROOM_UNKNOWN;
    sd_write_find( sd_write_buffers, &writer )->error = 0;
    assert( !save( "abc", 3 ) );
    sd_write_find( sd_write_buffers, &writer )->error = ENOSPC;
    card_room = 200;
    assert( sd_write_dirty( sd_write_find( sd_write_buffers, &writer ) ) );
    assert( sd_cache_close( &test_reent, &writer ) == -1 && test_reent._errno == ENOSPC );
    assert( !sd_parked_count && !sd_write_buffers && !sd_cache_files && card_closes == 1 && data_size == 6 );
    /* and not by the call of another that sent them out. */
    reset();
    open_save( O_TRUNC );
    card_room = 2;
    assert( !save( "abc", 3 ) );
    test_reent._errno = 0;
    assert( !sd_cache_open( &test_reent, &other, full_save, O_RDONLY, 0 ) && !test_reent._errno );
    assert( !sd_cache_read_file( &test_reent, &other, &byte, 1 ) );
    assert( !sd_cache_close( &test_reent, &other ) );
    /* It would fit, and is refused for the ones before. */
    assert( !sd_cache_seek( &test_reent, &writer, 0, SEEK_SET ) && save( "d", 1 ) && !save( "d", 1 ) );
    assert( !sd_cache_close( &test_reent, &writer ) );

    /* A file closed by then: the log is all there is. */
    reset();
    open_save( O_TRUNC );
    card_room = 2;
    assert( !save( "abc", 3 ) && !sd_cache_close( &test_reent, &writer ) && sd_parked_count == 1 );
    wine_nx_sd_cache_flush();
    assert( !strcmp( trace_before, "[FS] held writes to sdmc:/saves/slot1.sav failed after it was closed: the card is full" ) );
    assert( !strcmp( last_trace, "[FS] the card is nearly full, 0 MB left: writes are not held back" ) );
    /* Any other error is what it is. */
    reset();
    open_save( O_TRUNC );
    assert( !save( "abc", 3 ) );
    fail_truncate = 1;
    wine_nx_sd_cache_flush();
    fail_truncate = 0;
    assert( !strcmp( last_trace, "[FS] truncating sdmc:/saves/slot1.sav failed after it was opened" ) );
    assert( sd_cache_write_file( &test_reent, &writer, "d", 1 ) == -1 && test_reent._errno == EIO );
    assert( !save( "d", 1 ) );
}

static void test_tiny_reads(void)
{
    const size_t sizes[] = { 1, 4, 16 };
    unsigned int requests = 0;
    size_t offset = 0;
    char buf[2313];

    assert( !sd_cache_open( &test_reent, &reader, "sdmc:/cache.bin", O_RDWR, 0 ) );
    while (offset < data_size)
    {
        size_t size = requests % 32 == 31 ? sizeof(buf) : sizes[requests % 3];

        if (size > data_size - offset) size = data_size - offset;
        assert( sd_cache_read_file( &test_reent, &reader, buf, size ) == (ssize_t)size );
        assert( !memcmp( buf, data + offset, size ) );
        offset += size;
        requests++;
    }
    printf( "tiny reads: %u requests, %u card reads, %u KiB cached\n",
            requests, card_reads, sd_cache_pool.used * SD_CACHE_CHUNK / 1024 );
    assert( card_reads == (data_size + SD_CACHE_CHUNK - 1) / SD_CACHE_CHUNK );
    assert( sd_cache_pool.used <= SD_CACHE_LINES );
}

/* Doom 3 opens its pk4 archive again for every file it reads from it: what a
 * reader read stays for the next open of the path, and a writer's open of it,
 * a write, a rename of it or of its folder, or its deletion, sends the next
 * read to the card again. */
static void test_reopen(void)
{
    static const char pk4[] = "sdmc:/Roms/Windows/Doom 3/base/pak002.pk4";

    assert( !sd_cache_open( &test_reent, &reader, pk4, O_RDONLY, 0 ) );
    assert( read_byte( &reader ) == data[0] && card_reads == 1 );
    assert( !sd_cache_close( &test_reent, &reader ) );
    assert( sd_cache_pool.used == 1 );
    assert( !sd_cache_open( &test_reent, &reader, "/roms/windows/doom 3/BASE/pak002.pk4", O_RDONLY, 0 ) );
    assert( read_byte( &reader ) == data[0] && card_reads == 1 );
    assert( !sd_cache_close( &test_reent, &reader ) );

    /* A writer's open of the path. */
    assert( !sd_cache_open( &test_reent, &writer, pk4, O_RDWR, 0 ) );
    assert( !sd_cache_pool.used );
    assert( !sd_cache_seek( &test_reent, &writer, 0, SEEK_SET ) );
    assert( sd_cache_write_file( &test_reent, &writer, "Q", 1 ) == 1 );
    /* The close leaves the byte to the flusher, or to the next open of the path. */
    assert( !sd_cache_close( &test_reent, &writer ) && data[0] != 'Q' && sd_parked_count == 1 );
    assert( !sd_cache_open( &test_reent, &reader, pk4, O_RDONLY, 0 ) );
    assert( data[0] == 'Q' && !sd_parked_count );
    assert( read_byte( &reader ) == 'Q' && card_reads == 2 );
    assert( !sd_cache_close( &test_reent, &reader ) && sd_cache_pool.used == 1 );

    /* A write by an open made while the reader was closed, through a path
     * spelled otherwise, is seen as well. */
    assert( !sd_cache_open( &test_reent, &writer, "sdmc:/ROMS/Windows/Doom 3/base//PAK002.PK4", O_WRONLY, 0 ) );
    assert( sd_cache_write_file( &test_reent, &writer, "R", 1 ) == 1 );
    assert( !sd_cache_close( &test_reent, &writer ) );
    assert( !sd_cache_open( &test_reent, &reader, pk4, O_RDONLY, 0 ) );
    assert( read_byte( &reader ) == 'R' && card_reads == 3 );
    assert( !sd_cache_close( &test_reent, &reader ) );

    /* Deleting the path, renaming it, or renaming its folder. */
    assert( sd_cache_pool.used == 1 );
    assert( !sd_cache_unlink( &test_reent, pk4 ) );
    assert( !sd_cache_pool.used );
    assert( !sd_cache_open( &test_reent, &reader, pk4, O_RDONLY, 0 ) );
    read_byte( &reader );
    assert( !sd_cache_close( &test_reent, &reader ) && sd_cache_pool.used == 1 );
    assert( !sd_cache_rename( &test_reent, "sdmc:/Roms/Windows/Doom 3", "sdmc:/Roms/Windows/Doom3" ) );
    assert( !sd_cache_pool.used );
}

/* The handle of a file opened only to read stays open for the next open of
 * its path, which libnx then makes without asking the FS service, at the
 * start of the file. A writer's open of the path, a write, its deletion or
 * renaming close it first, as does a card out of handles, and time. */
static void test_kept_handles(void)
{
    static const char pk4[] = "sdmc:/Roms/Windows/Doom 3/base/pak000.pk4";
    char name[64];
    unsigned int i, closes;

    assert( sd_kept_on );
    assert( !sd_cache_open( &test_reent, &reader, pk4, O_RDONLY, 0 ) );
    assert( sd_cache_seek( &test_reent, &reader, 1000, SEEK_SET ) == 1000 );
    assert( !sd_cache_close( &test_reent, &reader ) );
    assert( card_opens == 1 && !card_closes && sd_kept_count == 1 );
    memset( &reader, 0xcc, sizeof(reader) );
    assert( !sd_cache_open( &test_reent, &reader, "/ROMS/windows/Doom 3/base//PAK000.pk4", O_RDONLY, 0 ) );
    assert( card_opens == 1 && !sd_kept_count && wine_nx_sd_kept_opens == 1 );
    assert( reader.flags == O_RDONLY && !sd_cache_seek( &test_reent, &reader, 0, SEEK_CUR ) );
    assert( read_byte( &reader ) == data[0] );
    assert( !sd_cache_close( &test_reent, &reader ) && !card_closes );

    /* Only opened just to read, by a whole path. */
    assert( !sd_cache_open( &test_reent, &writer, "base/pak000.pk4", O_RDONLY, 0 ) );
    assert( !sd_cache_close( &test_reent, &writer ) && card_closes == 1 );
    assert( !sd_cache_open( &test_reent, &writer, "sdmc:/other.bin", O_RDWR, 0 ) );
    assert( !sd_cache_close( &test_reent, &writer ) && card_closes == 2 );
    assert( !sd_cache_open( &test_reent, &writer, "sdmc:/other.bin", O_RDONLY | O_CREAT, 0 ) );
    assert( !sd_cache_close( &test_reent, &writer ) && card_closes == 3 && sd_kept_count == 1 );

    /* A writer's open of the path: closed before the card is asked. */
    assert( !sd_cache_open( &test_reent, &writer, "sdmc:/roms/windows/doom 3/base/pak000.pk4", O_RDWR, 0 ) );
    assert( !sd_kept_count && card_closes == 4 && card_opens == 5 );
    /* A reader opened beside it is kept, until the writer's bytes go out. */
    assert( !sd_cache_open( &test_reent, &reader, pk4, O_RDONLY, 0 ) );
    assert( !sd_cache_close( &test_reent, &reader ) && sd_kept_count == 1 );
    assert( !sd_cache_seek( &test_reent, &writer, 0, SEEK_SET ) );
    assert( sd_cache_write_file( &test_reent, &writer, "Z", 1 ) == 1 );
    assert( !sd_kept_count && card_closes == 5 && data[0] == 'Z' );
    assert( !sd_cache_close( &test_reent, &writer ) && card_closes == 6 );
    assert( !sd_cache_open( &test_reent, &reader, pk4, O_RDONLY, 0 ) && card_opens == 7 );
    assert( read_byte( &reader ) == 'Z' );
    assert( !sd_cache_close( &test_reent, &reader ) && sd_kept_count == 1 );

    /* Deleting or renaming the path, or a folder above it. */
    assert( !sd_cache_unlink( &test_reent, "sdmc:/Roms/Windows/Doom 3/base/pak001.pk4" ) && sd_kept_count == 1 );
    assert( !sd_cache_unlink( &test_reent, pk4 ) && !sd_kept_count );
    /* A relative path could be any of them. */
    assert( !sd_cache_open( &test_reent, &reader, pk4, O_RDONLY, 0 ) );
    assert( !sd_cache_close( &test_reent, &reader ) && sd_kept_count == 1 );
    assert( !sd_cache_unlink( &test_reent, "pak000.pk4" ) && !sd_kept_count );
    assert( !sd_cache_open( &test_reent, &reader, pk4, O_RDONLY, 0 ) );
    assert( !sd_cache_close( &test_reent, &reader ) && sd_kept_count == 1 );
    assert( !sd_cache_rename( &test_reent, "sdmc:/Roms/Windows/Doom 3", "sdmc:/Roms/Windows/Doom3" ) );
    assert( !sd_kept_count );

    /* Eight at most: the one closed longest ago goes. */
    closes = card_closes;
    for (i = 0; i < SD_KEPT_HANDLES + 1; i++)
    {
        snprintf( name, sizeof(name), "sdmc:/Roms/pak%03u.pk4", i );
        assert( !sd_cache_open( &test_reent, &reader, name, O_RDONLY, 0 ) );
        test_system_tick++;
        assert( !sd_cache_close( &test_reent, &reader ) );
    }
    assert( sd_kept_count == SD_KEPT_HANDLES && card_closes == closes + 1 );
    i = card_opens;
    assert( !sd_cache_open( &test_reent, &reader, "sdmc:/Roms/pak000.pk4", O_RDONLY, 0 ) && card_opens == i + 1 );
    assert( !sd_cache_close( &test_reent, &reader ) );
    assert( !sd_cache_open( &test_reent, &reader, "sdmc:/Roms/pak008.pk4", O_RDONLY, 0 ) && card_opens == i + 1 );
    assert( !sd_cache_close( &test_reent, &reader ) );

    /* A card out of handles has the kept ones back and is asked again. */
    fail_open_kept = 1;
    i = card_opens;
    assert( !sd_cache_open( &test_reent, &writer, "sdmc:/Roms/new.pk4", O_RDONLY, 0 ) );
    assert( card_opens == i + 2 && !sd_kept_count );
    assert( !sd_cache_close( &test_reent, &writer ) && sd_kept_count == 1 );
    fail_open_kept = 0;

    /* Two seconds after its close, the timer closes it. */
    closes = card_closes;
    test_system_tick += SD_KEPT_NS - 1;
    wine_nx_sd_cache_flush();
    assert( sd_kept_count == 1 );
    test_system_tick++;
    wine_nx_sd_cache_flush();
    assert( !sd_kept_count && card_closes == closes + 1 );
}

/* fstat of a file opened only to read is what stat said of its path, which
 * Wine asks for before it opens it: libnx makes four requests for it. */
static void test_fstat_known(void)
{
    static const char pk4[] = "sdmc:/Roms/Windows/Doom 3/base/pak001.pk4";
    struct stat st, from_card;

    assert( !sd_cache_stat( &test_reent, pk4, &from_card ) && from_card.st_mtime == 1000 );
    assert( !sd_cache_open( &test_reent, &reader, pk4, O_RDONLY, 0 ) );
    assert( !sd_cache_fstat( &test_reent, &reader, &st ) );
    assert( !card_fstats && wine_nx_sd_fstat_hits == 1 );
    assert( !memcmp( &st, &from_card, sizeof(st) ) );
    assert( !sd_cache_close( &test_reent, &reader ) );

    /* A path stat was not asked about goes to the card, as does a writer. */
    assert( !sd_cache_open( &test_reent, &reader, "sdmc:/Roms/other.pk4", O_RDONLY, 0 ) );
    assert( !sd_cache_fstat( &test_reent, &reader, &st ) && card_fstats == 1 );
    assert( !sd_cache_close( &test_reent, &reader ) );
    assert( !sd_cache_open( &test_reent, &writer, pk4, O_RDWR, 0 ) );
    assert( !sd_cache_fstat( &test_reent, &writer, &st ) && card_fstats == 2 );

    /* A write to the path is seen by a reader's fstat. */
    assert( !sd_cache_open( &test_reent, &reader, pk4, O_RDONLY, 0 ) );
    assert( !sd_cache_fstat( &test_reent, &reader, &st ) && card_fstats == 2 && st.st_mtime == 1000 );
    assert( sd_cache_write_file( &test_reent, &writer, "W", 1 ) == 1 && card_writes == 1 );
    assert( !sd_cache_fstat( &test_reent, &reader, &st ) && card_fstats == 3 && st.st_mtime == 1001 );
    assert( wine_nx_sd_fstat_hits == 2 );

    /* A write through a file opened only to read is refused, not held. */
    assert( sd_cache_write_file( &test_reent, &reader, "W", 1 ) == -1 && test_reent._errno == EBADF );
    assert( !sd_write_buffers || !sd_write_find( sd_write_buffers, &reader ) );
}

/* [SDFILES]: what the card gave each open file against what was asked of it,
 * scattered small reads costing whole chunks, and big reads straight through. */
static void test_report_files(void)
{
    struct sd_cache_file *file;
    char byte, *big = malloc( SD_CACHE_DIRECT );
    unsigned int i;

    assert( big );
    assert( !sd_cache_open( &test_reent, &reader, "sdmc:/Roms/Doom 3/base/pak002.pk4", O_RDONLY, 0 ) );
    /* A byte in each of 100 chunks: 100 bytes asked, 100 chunks from the card. */
    for (i = 0; i < 100; i++)
    {
        assert( sd_cache_seek( &test_reent, &reader, (off_t)i * SD_CACHE_CHUNK, SEEK_SET ) == (off_t)i * SD_CACHE_CHUNK );
        assert( sd_cache_read_file( &test_reent, &reader, &byte, 1 ) == 1 );
    }
    assert( (file = sd_cache_find( sd_cache_files, &reader )) );
    assert( file->asked == 100 && file->card == 100ull * SD_CACHE_CHUNK );
    /* Read again: the last chunks are held, nothing more from the card. */
    assert( sd_cache_seek( &test_reent, &reader, 99 * SD_CACHE_CHUNK, SEEK_SET ) == 99 * SD_CACHE_CHUNK );
    assert( sd_cache_read_file( &test_reent, &reader, &byte, 1 ) == 1 );
    assert( file->asked == 101 && file->card == 100ull * SD_CACHE_CHUNK );
    /* Large reads go straight to the card and count as they are. */
    assert( !sd_cache_seek( &test_reent, &reader, 0, SEEK_SET ) );
    for (i = 0; i < 64; i++) assert( sd_cache_read_file( &test_reent, &reader, big, SD_CACHE_DIRECT ) == SD_CACHE_DIRECT );
    assert( file->asked == 101 + 64ull * SD_CACHE_DIRECT && file->card == 100ull * SD_CACHE_CHUNK + 64ull * SD_CACHE_DIRECT );

    last_trace[0] = 0;
    wine_nx_sd_cache_report_files();
    assert( !strcmp( last_trace, "[SDFILES] the card gave files 16 MB: pak002.pk4 16 MB for 4 MB asked" ) );
    /* Told once: nothing new, nothing said. */
    last_trace[0] = 0;
    wine_nx_sd_cache_report_files();
    assert( !last_trace[0] );

    /* Doom 3 opens its archive for each read: closed files count too, the
     * opens of one name together, beside one still open. */
    for (i = 0; i < 3; i++)
    {
        unsigned int k;

        if (i) assert( !sd_cache_open( &test_reent, &reader, "sdmc:/Roms/Doom 3/base/pak002.pk4", O_RDONLY, 0 ) );
        assert( !sd_cache_seek( &test_reent, &reader, 0, SEEK_SET ) );
        for (k = 0; k < 96; k++) assert( sd_cache_read_file( &test_reent, &reader, big, SD_CACHE_DIRECT ) == SD_CACHE_DIRECT );
        assert( !sd_cache_close( &test_reent, &reader ) );
    }
    assert( !sd_cache_open( &test_reent, &writer, "sdmc:/Roms/Doom 3/base/pak000.pk4", O_RDONLY, 0 ) );
    assert( !sd_cache_seek( &test_reent, &writer, 0, SEEK_SET ) );
    for (i = 0; i < 16; i++) assert( sd_cache_read_file( &test_reent, &writer, big, SD_CACHE_DIRECT ) == SD_CACHE_DIRECT );
    last_trace[0] = 0;
    wine_nx_sd_cache_report_files();
    assert( !strcmp( last_trace, "[SDFILES] the card gave files 19 MB: pak002.pk4 18 MB for 18 MB asked; "
                                 "pak000.pk4 1 MB for 1 MB asked" ) );
    last_trace[0] = 0;
    wine_nx_sd_cache_report_files();
    assert( !last_trace[0] );
    assert( !sd_cache_close( &test_reent, &writer ) );
    free( big );
}

/* FEX's code cache: blocks looked up a few kilobytes at a time all over the
 * file while new ones go at its end. Every chunk read stays: an append and a
 * write in the middle go into the chunks held, and the card is read once a
 * chunk. Other names are cached as before. */
static void test_fex_code_cache(void)
{
    static const char path[] = "sdmc:/switch/wine/fex/cache/DiskCache/0123456789abcdef/RWCacheDB_0011223344556677.foz";
    const size_t chunks = 40;
    char buf[3000], blob[2500], stored_byte[3000 / 50];
    off_t stored_at[3000 / 50];
    unsigned int i, seed = 7, reads, stored = 0, flushed = 0;
    size_t size, end;
    struct stat st;

    assert( sd_cache_keeps_whole( path ) && sd_cache_keeps_whole( "RWCacheDB_1.foz" ) );
    assert( !sd_cache_keeps_whole( "sdmc:/x/RWCacheDB_0011223344556677_idx.foz" ) );
    assert( !sd_cache_keeps_whole( "sdmc:/x/RWCacheDB_.foz" ) && !sd_cache_keeps_whole( "sdmc:/x/other.foz" ) );
    assert( !sd_cache_keeps_whole( "sdmc:/x/RWCacheDB_1.foz.bak" ) );

    data_size = chunks * SD_CACHE_CHUNK - 1000;
    assert( !sd_cache_open( &test_reent, &writer, path, O_RDWR | O_CREAT, 0 ) );
    assert( sd_cache_files->keep_whole );
    for (i = 0; i < 3000; i++)
    {
        long long at;

        seed = seed * 1103515245 + 12345;
        at = (long long)(seed % (unsigned int)(data_size - sizeof(buf)));
        size = 64 + (seed >> 9) % (sizeof(buf) - 64);
        assert( sd_cache_seek( &test_reent, &writer, at, SEEK_SET ) == at );
        assert( sd_cache_read_file( &test_reent, &writer, buf, size ) == (ssize_t)size );
        assert( !memcmp( buf, data + at, size ) );
        /* A new block every so often, at the end, as FEX's FOZFile::WriteBlob
         * stores what it translates: the size, then its pieces there. They
         * are held, and read back from RAM with nothing sent to the card. */
        if (i % 50 == 49)
        {
            unsigned int writes = card_writes, at_end;

            assert( !sd_cache_fstat( &test_reent, &writer, &st ) );
            end = (size_t)st.st_size;
            memset( blob, (int)(i & 0x7f), sizeof(blob) );
            assert( sd_cache_seek( &test_reent, &writer, (off_t)end, SEEK_SET ) == (off_t)end );
            assert( sd_cache_write_file( &test_reent, &writer, blob, 16 ) == 16 );
            assert( sd_cache_write_file( &test_reent, &writer, blob + 16, sizeof(blob) - 16 ) ==
                    (ssize_t)(sizeof(blob) - 16) );
            assert( sd_cache_seek( &test_reent, &writer, (off_t)end, SEEK_SET ) == (off_t)end );
            assert( sd_cache_read_file( &test_reent, &writer, buf, sizeof(blob) ) == (ssize_t)sizeof(blob) );
            assert( !memcmp( buf, blob, sizeof(blob) ) );
            /* The position moved past them, and a read there finds the end. */
            assert( sd_cache_seek( &test_reent, &writer, 0, SEEK_CUR ) == (off_t)(end + sizeof(blob)) );
            assert( !sd_cache_read_file( &test_reent, &writer, buf, 10 ) );
            /* Only until the chunk at the end of the file is held: the first
             * block read back from there sends what is held and reads it. */
            if (card_writes != writes) flushed++;
            else assert( data_size <= end );
            /* An older block, from RAM as well. */
            if (stored)
            {
                writes = card_writes;
                at_end = (seed >> 3) % stored;
                assert( sd_cache_seek( &test_reent, &writer, stored_at[at_end], SEEK_SET ) == stored_at[at_end] );
                assert( sd_cache_read_file( &test_reent, &writer, buf, sizeof(blob) ) == (ssize_t)sizeof(blob) );
                assert( buf[0] == stored_byte[at_end] && buf[sizeof(blob) - 1] == stored_byte[at_end] );
                /* And without the position, which stays where it is. */
                assert( wine_nx_sd_read_open_file( 5, buf, 100, stored_at[at_end] + 7 ) == 100 );
                assert( buf[0] == stored_byte[at_end] && buf[99] == stored_byte[at_end] );
                assert( sd_cache_seek( &test_reent, &writer, 0, SEEK_CUR ) == stored_at[at_end] + (off_t)sizeof(blob) );
                assert( card_writes == writes );
            }
            stored_at[stored] = (off_t)end;
            stored_byte[stored++] = (char)(i & 0x7f);
        }
    }
    /* Each chunk came from the card about once: not once a lookup, and not
     * the blocks added, which never had to be read back. */
    printf( "fex code cache: %u card reads, %u card writes for %u blocks added and read back\n", card_reads,
            card_writes, stored );
    assert( card_reads <= chunks + 2 && flushed <= 1 );
    /* Chunks read from the card before what is held did not send it out:
     * at most the one read where the held bytes land did. */
    assert( card_writes <= 1 );

    /* A write in the middle goes into the chunk held: read back, no card read. */
    reads = card_reads;
    assert( sd_cache_seek( &test_reent, &writer, 5 * SD_CACHE_CHUNK + 100, SEEK_SET ) == 5 * SD_CACHE_CHUNK + 100 );
    assert( sd_cache_write_file( &test_reent, &writer, "ABC", 3 ) == 3 );
    assert( sd_cache_seek( &test_reent, &writer, 5 * SD_CACHE_CHUNK + 99, SEEK_SET ) == 5 * SD_CACHE_CHUNK + 99 );
    assert( sd_cache_read_file( &test_reent, &writer, buf, 5 ) == 5 );
    assert( buf[0] == (char)data[5 * SD_CACHE_CHUNK + 99] && !memcmp( buf + 1, "ABC", 3 ) );
    assert( card_reads == reads );

    /* What was held reaches the card, in place, once the file is closed:
     * from the flusher. */
    assert( !sd_cache_close( &test_reent, &writer ) && sd_parked_count == 1 );
    wine_nx_sd_cache_flush();
    assert( !sd_parked_count );
    assert( !memcmp( data + 5 * SD_CACHE_CHUNK + 100, "ABC", 3 ) );
    assert( data_size == chunks * SD_CACHE_CHUNK - 1000 + stored * sizeof(blob) );
    for (i = 0; i < stored; i++)
        assert( data[stored_at[i]] == stored_byte[i] && data[stored_at[i] + sizeof(blob) - 1] == stored_byte[i] );
}

/* A reader of the path opened while the flusher sends its parked close. */
static const char parked_cfg[] = "sdmc:/Roms/Windows/Doom 3/base/DoomConfig.cfg";
static volatile int waiter_read;
static pthread_t waiter;

static void *open_while_sent( void *arg )
{
    struct _reent r = {0};
    char byte;

    (void)arg;
    assert( !sd_cache_open( &r, &reader, parked_cfg, O_RDONLY, 0 ) );
    assert( sd_cache_read_file( &r, &reader, &byte, 1 ) == 1 && byte == 'w' );
    assert( !sd_cache_close( &r, &reader ) );
    waiter_read = 1;
    return NULL;
}

static void start_waiter(void)
{
    during_write = NULL;
    assert( !pthread_create( &waiter, NULL, open_while_sent, NULL ) );
    usleep( 50000 );
    /* It waits for the close being sent, which is this write. */
    assert( !waiter_read );
}

/* A close with bytes held leaves them and the close to the flusher, or to
 * the next open of the path, unless that open writes it the same way: it
 * takes the handle back, and the bytes with it, which a truncation throws
 * away. */
static void test_parked_closes(void)
{
    static const char cfg[] = "sdmc:/Roms/Windows/Doom 3/base/DoomConfig.cfg";
    static const char foz[] = "sdmc:/switch/fex/DiskCache/RWCacheDB_abcdef.foz";
    static const int others[] = { O_WRONLY | O_CREAT | O_TRUNC, O_RDWR | O_APPEND, O_RDONLY, O_RDWR | O_CREAT | O_TRUNC | O_EXCL };
    static unsigned char big[8192];
    unsigned int opens, closes, writes, truncates, i;
    char name[64];
    struct stat st;

    data_size = 10;
    /* The truncation waits for the bytes (sd_trunc_*), and goes with them. */
    assert( !sd_cache_open( &test_reent, &writer, cfg, O_RDWR | O_CREAT | O_TRUNC, 0 ) && data_size == 10 );
    assert( sd_cache_write_file( &test_reent, &writer, "hello", 5 ) == 5 );
    assert( !sd_cache_close( &test_reent, &writer ) );
    assert( !card_writes && !card_closes && !card_truncates && sd_parked_count == 1 && wine_nx_sd_closes_parked == 1 );
    /* stat says the size it will have; the program's per-open data is free. */
    assert( !sd_cache_stat( &test_reent, "/roms/windows/doom 3/base//doomconfig.cfg", &st ) && st.st_size == 5 );
    memset( &writer, 0xcc, sizeof(writer) );
    wine_nx_sd_cache_flush();
    assert( card_truncates == 1 && card_writes == 1 && card_closes == 1 && !sd_parked_count );
    assert( data_size == 5 && !memcmp( data, "hello", 5 ) );
    assert( !sd_cache_stat( &test_reent, cfg, &st ) && st.st_size == 5 && st.st_mtime == 1001 );

    /* Truncated again the same way: the handle is taken back, and nothing
     * reaches the card, the truncation either, until the bytes do. A file
     * stat knows is not created again either. */
    assert( !sd_cache_open( &test_reent, &writer, cfg, O_RDWR | O_CREAT | O_TRUNC, 0 ) && writer.flags == O_RDWR );
    assert( sd_cache_write_file( &test_reent, &writer, "first", 5 ) == 5 );
    assert( !sd_cache_close( &test_reent, &writer ) && sd_parked_count == 1 );
    opens = card_opens;
    closes = card_closes;
    writes = card_writes;
    truncates = card_truncates;
    memset( &writer, 0xcc, sizeof(writer) );
    assert( !sd_cache_open( &test_reent, &writer, "sdmc:/ROMS/Windows/Doom 3/base/DoomConfig.cfg",
                            O_RDWR | O_CREAT | O_TRUNC, 0 ) );
    assert( card_opens == opens && card_closes == closes && card_writes == writes && card_truncates == truncates );
    assert( !sd_parked_count && wine_nx_sd_parked_taken == 1 && data_size == 5 && sd_trunc_count == 1 );
    assert( writer.flags == O_RDWR && !writer.pos );
    assert( !sd_cache_stat( &test_reent, cfg, &st ) && !st.st_size );
    assert( sd_cache_write_file( &test_reent, &writer, "second!", 7 ) == 7 );
    assert( !sd_cache_close( &test_reent, &writer ) );
    wine_nx_sd_cache_flush();
    assert( data_size == 7 && !memcmp( data, "second!", 7 ) && card_closes == closes + 1 );
    assert( card_truncates == truncates + 1 && card_writes == writes + 1 );

    /* A truncation that cannot wait, of FEX's code cache (every chunk of it
     * kept, sd_cache_keeps_whole), is the card's as the handle is taken back.
     * One the card refuses: the bytes and the close go out, and the open goes
     * on as it would have. */
    data_size = 10;
    assert( !sd_cache_open( &test_reent, &writer, foz, O_RDWR | O_TRUNC, 0 ) && writer.flags == (O_RDWR | O_TRUNC) );
    assert( !data_size && !sd_trunc_count );
    assert( sd_cache_write_file( &test_reent, &writer, "kept", 4 ) == 4 );
    assert( !sd_cache_close( &test_reent, &writer ) && sd_parked_count == 1 );
    fail_truncate = 1;
    opens = card_opens;
    closes = card_closes;
    assert( !sd_cache_open( &test_reent, &writer, foz, O_RDWR | O_TRUNC, 0 ) );
    assert( card_opens == opens + 1 && card_closes == closes + 1 && !sd_parked_count && wine_nx_sd_parked_taken == 1 );
    assert( !memcmp( data, "kept", 4 ) && !data_size );
    fail_truncate = 0;
    assert( !sd_cache_close( &test_reent, &writer ) && !sd_parked_count );

    /* As Wine replaces a file: opened the same way without O_TRUNC, then
     * truncated. The bytes come back with the handle, and the truncation
     * throws them away: it is all that reaches the card. */
    assert( !sd_cache_open( &test_reent, &writer, cfg, O_RDWR | O_CREAT, 0 ) );
    assert( !sd_cache_ftruncate( &test_reent, &writer, 0 ) );
    assert( sd_cache_write_file( &test_reent, &writer, "abcdef", 6 ) == 6 );
    assert( !sd_cache_close( &test_reent, &writer ) && sd_parked_count == 1 );
    opens = card_opens;
    closes = card_closes;
    writes = card_writes;
    truncates = card_truncates;
    memset( &writer, 0xcc, sizeof(writer) );
    assert( !sd_cache_open( &test_reent, &writer, cfg, O_RDWR | O_CREAT, 0 ) );
    assert( card_opens == opens && card_closes == closes && card_writes == writes && !sd_parked_count );
    assert( wine_nx_sd_parked_taken == 2 && !writer.pos && sd_write_dirty( sd_write_find( sd_write_buffers, &writer ) ) );
    assert( !sd_cache_fstat( &test_reent, &writer, &st ) && st.st_size == 6 );
    assert( !sd_cache_stat( &test_reent, cfg, &st ) && st.st_size == 6 );
    /* A truncation the card refuses leaves them held. */
    fail_truncate = 1;
    assert( sd_cache_ftruncate( &test_reent, &writer, 0 ) == -1 );
    fail_truncate = 0;
    assert( card_writes == writes && sd_write_dirty( sd_write_find( sd_write_buffers, &writer ) ) );
    assert( !sd_cache_fstat( &test_reent, &writer, &st ) && st.st_size == 6 );
    assert( !sd_cache_ftruncate( &test_reent, &writer, 0 ) );
    assert( card_truncates == truncates + 2 && card_writes == writes && !data_size );
    assert( !sd_cache_stat( &test_reent, cfg, &st ) && !st.st_size );
    assert( sd_cache_write_file( &test_reent, &writer, "xy", 2 ) == 2 );
    assert( !sd_cache_close( &test_reent, &writer ) && sd_parked_count == 1 );
    wine_nx_sd_cache_flush();
    assert( card_writes == writes + 1 && card_closes == closes + 1 && card_opens == opens );
    assert( data_size == 2 && !memcmp( data, "xy", 2 ) );

    /* Not truncated, it is the file it would be had it stayed open: a write
     * at the start lands with the bytes, one past where they end queues them
     * for the flusher, and what the card has in between stays. */
    for (i = 0; i < sizeof(big); i++) big[i] = (unsigned char)('a' + i % 26);
    assert( !sd_cache_open( &test_reent, &writer, cfg, O_RDWR | O_CREAT | O_TRUNC, 0 ) );
    assert( sd_cache_write_file( &test_reent, &writer, (const char *)big, sizeof(big) ) == sizeof(big) );
    wine_nx_sd_cache_flush();
    assert( data_size == sizeof(big) && !memcmp( data, big, sizeof(big) ) );
    assert( sd_cache_seek( &test_reent, &writer, 2, SEEK_SET ) == 2 );
    assert( sd_cache_write_file( &test_reent, &writer, "AB", 2 ) == 2 );
    assert( !sd_cache_close( &test_reent, &writer ) && sd_parked_count == 1 );
    assert( !sd_cache_open( &test_reent, &writer, cfg, O_RDWR | O_CREAT, 0 ) && wine_nx_sd_parked_taken == 3 );
    assert( sd_cache_write_file( &test_reent, &writer, "C", 1 ) == 1 );
    writes = card_writes;
    assert( sd_cache_seek( &test_reent, &writer, 6000, SEEK_SET ) == 6000 );
    assert( sd_cache_write_file( &test_reent, &writer, "Z", 1 ) == 1 && card_writes == writes );
    assert( !memcmp( data, "abcd", 4 ) && sd_write_find( sd_write_buffers, &writer )->queue );
    assert( !sd_cache_fstat( &test_reent, &writer, &st ) && st.st_size == sizeof(big) );
    assert( !sd_cache_close( &test_reent, &writer ) );
    wine_nx_sd_cache_flush();
    big[0] = 'C';
    big[2] = 'A';
    big[3] = 'B';
    big[6000] = 'Z';
    assert( data_size == sizeof(big) && !memcmp( data, big, sizeof(big) ) && !sd_parked_count );

    /* Opened another way, or without truncating, or to read: sent first. */
    for (i = 0; i < sizeof(others) / sizeof(others[0]); i++)
    {
        data_size = 10;
        assert( !sd_cache_open( &test_reent, &writer, cfg, O_RDWR | O_CREAT | O_TRUNC, 0 ) );
        assert( sd_cache_write_file( &test_reent, &writer, "xyz", 3 ) == 3 );
        assert( !sd_cache_close( &test_reent, &writer ) && sd_parked_count == 1 );
        writes = card_writes;
        closes = card_closes;
        assert( !sd_cache_open( &test_reent, &reader, cfg, others[i], 0 ) );
        assert( card_writes == writes + 1 && card_closes == closes + 1 && !sd_parked_count );
        if (!(others[i] & O_TRUNC)) assert( read_byte( &reader ) == 'x' && data_size == 3 );
        assert( !sd_cache_close( &test_reent, &reader ) );
    }
    assert( wine_nx_sd_parked_taken == 3 );

    /* Deleting it, renaming anything, listing a folder, a relative path. */
    assert( !sd_cache_open( &test_reent, &writer, cfg, O_RDWR | O_CREAT | O_TRUNC, 0 ) );
    assert( sd_cache_write_file( &test_reent, &writer, "x", 1 ) == 1 );
    assert( !sd_cache_close( &test_reent, &writer ) && sd_parked_count == 1 );
    assert( !sd_cache_unlink( &test_reent, "sdmc:/Roms/Windows/Doom 3/base/other.cfg" ) && sd_parked_count == 1 );
    assert( !sd_cache_unlink( &test_reent, cfg ) && !sd_parked_count );
    assert( !sd_cache_open( &test_reent, &writer, cfg, O_RDWR | O_CREAT | O_TRUNC, 0 ) );
    assert( sd_cache_write_file( &test_reent, &writer, "x", 1 ) == 1 );
    assert( !sd_cache_close( &test_reent, &writer ) && sd_parked_count == 1 );
    assert( !sd_cache_rename( &test_reent, "sdmc:/a", "sdmc:/b" ) && !sd_parked_count );
    assert( !sd_cache_open( &test_reent, &writer, cfg, O_RDWR | O_CREAT | O_TRUNC, 0 ) );
    assert( sd_cache_write_file( &test_reent, &writer, "x", 1 ) == 1 );
    assert( !sd_cache_close( &test_reent, &writer ) && sd_parked_count == 1 );
    assert( !sd_cache_open( &test_reent, &reader, "base/DoomConfig.cfg", O_RDONLY, 0 ) && !sd_parked_count );
    assert( !sd_cache_close( &test_reent, &reader ) );

    /* Eight at most: the ninth close sends its bytes itself. */
    for (i = 0; i < SD_PARKED_MAX + 1; i++)
    {
        snprintf( name, sizeof(name), "sdmc:/Roms/file%u.cfg", i );
        assert( !sd_cache_open( &test_reent, &writer, name, O_RDWR | O_CREAT | O_TRUNC, 0 ) );
        assert( sd_cache_write_file( &test_reent, &writer, "x", 1 ) == 1 );
        writes = card_writes;
        assert( !sd_cache_close( &test_reent, &writer ) );
        assert( card_writes == writes + (i == SD_PARKED_MAX) );
    }
    assert( sd_parked_count == SD_PARKED_MAX );
    /* A card out of handles has the parked ones sent and is asked again. */
    fail_open_kept = 1;
    opens = card_opens;
    assert( !sd_cache_open( &test_reent, &writer, "sdmc:/Roms/new.cfg", O_RDWR, 0 ) );
    assert( card_opens == opens + 2 && !sd_parked_count );
    fail_open_kept = 0;
    assert( !sd_cache_close( &test_reent, &writer ) );

    /* A card that does not take them: said in the log, and the handle closed. */
    assert( !sd_cache_open( &test_reent, &writer, cfg, O_RDWR | O_CREAT | O_TRUNC, 0 ) );
    assert( sd_cache_write_file( &test_reent, &writer, "x", 1 ) == 1 );
    assert( !sd_cache_close( &test_reent, &writer ) && sd_parked_count == 1 );
    fail_write = 1;
    closes = card_closes;
    last_trace[0] = 0;
    wine_nx_sd_cache_flush();
    fail_write = 0;
    assert( strstr( last_trace, "DoomConfig.cfg failed after it was closed" ) );
    assert( card_closes == closes + 1 && !sd_parked_count );

    /* A reader of the path opened while the flusher sends it waits for it. */
    assert( !sd_cache_open( &test_reent, &writer, parked_cfg, O_RDWR | O_CREAT | O_TRUNC, 0 ) );
    assert( sd_cache_write_file( &test_reent, &writer, "w", 1 ) == 1 );
    assert( !sd_cache_close( &test_reent, &writer ) && sd_parked_count == 1 );
    waiter_read = 0;
    during_write = start_waiter;
    wine_nx_sd_cache_flush();
    assert( !pthread_join( waiter, NULL ) && waiter_read );

    /* Taken back by an open there is no record of: the bytes go out then.
     * Last, as the cache is off after it. */
    assert( !sd_cache_open( &test_reent, &writer, cfg, O_RDWR | O_CREAT | O_TRUNC, 0 ) );
    assert( sd_cache_write_file( &test_reent, &writer, "late", 4 ) == 4 );
    assert( !sd_cache_close( &test_reent, &writer ) && sd_parked_count == 1 );
    opens = card_opens;
    writes = card_writes;
    fail_calloc = 1;
    assert( !sd_cache_open( &test_reent, &writer, cfg, O_RDWR | O_CREAT, 0 ) && sd_cache_off );
    assert( card_opens == opens && card_writes == writes + 1 && !sd_write_buffers && !sd_parked_count );
    assert( data_size == 4 && !memcmp( data, "late", 4 ) && !writer.pos );
    assert( !sd_cache_close( &test_reent, &writer ) );
}

/* A change on the card while the flusher asks about a path. */
static void change_elsewhere(void)
{
    struct _reent r = {0};

    assert( !sd_cache_unlink( &r, "sdmc:/Roms/other.cfg" ) );
}

/* Wine looks a name up, then opens the file it rewrites with O_CREAT: a file
 * stat said is there is opened without asking the card to create it, and what
 * stat said stays. A close the flusher sends has the flusher ask the card
 * about the path again, so the next lookup is answered without the card. */
static void test_stat_refill(void)
{
    static const char cfg[] = "sdmc:/Roms/Windows/Doom 3/base/DoomConfig.cfg";
    unsigned int stats, opens, refills;
    struct stat st;

    data_size = 10;
    assert( !sd_cache_stat( &test_reent, cfg, &st ) && st.st_size == 10 && card_stats == 1 );
    assert( !sd_cache_open( &test_reent, &writer, "sdmc:/roms/windows/doom 3/base/doomconfig.cfg", O_RDWR | O_CREAT, 0 ) );
    assert( writer.flags == O_RDWR && card_opens == 1 );
    /* What stat said stays: the server asks again (realpath). */
    assert( !sd_cache_stat( &test_reent, cfg, &st ) && st.st_size == 10 && card_stats == 1 );
    assert( !sd_cache_ftruncate( &test_reent, &writer, 0 ) && !data_size );
    assert( sd_cache_write_file( &test_reent, &writer, "abc", 3 ) == 3 );
    assert( !sd_cache_close( &test_reent, &writer ) && sd_parked_count == 1 );
    stats = card_stats;
    wine_nx_sd_cache_flush();
    /* The flusher asked once, after the close; the next lookup is answered. */
    assert( card_stats == stats + 1 && wine_nx_sd_stat_refills == 1 && !sd_refill[0] && data_size == 3 );
    assert( !sd_cache_stat( &test_reent, cfg, &st ) && st.st_size == 3 && card_stats == stats + 1 );
    wine_nx_sd_cache_flush();
    assert( card_stats == stats + 1 && wine_nx_sd_stat_refills == 1 );

    /* A close an open takes back is not asked about: the file is open. */
    assert( !sd_cache_open( &test_reent, &writer, cfg, O_RDWR | O_CREAT, 0 ) );
    assert( sd_cache_write_file( &test_reent, &writer, "d", 1 ) == 1 );
    assert( !sd_cache_close( &test_reent, &writer ) && sd_parked_count == 1 );
    assert( !sd_cache_open( &test_reent, &writer, cfg, O_RDWR | O_CREAT, 0 ) && wine_nx_sd_parked_taken == 1 );
    assert( !sd_refill[0] && !sd_cache_close( &test_reent, &writer ) );
    wine_nx_sd_cache_flush();
    assert( wine_nx_sd_stat_refills == 2 && !memcmp( data, "dbc", 3 ) );

    /* A file the card lost after all: created as asked, and stat asks again. */
    assert( !sd_cache_stat( &test_reent, cfg, &st ) );
    card_missing = 1;
    opens = card_opens;
    assert( !sd_cache_open( &test_reent, &writer, cfg, O_RDWR | O_CREAT, 0 ) );
    assert( card_opens == opens + 2 && writer.flags == (O_RDWR | O_CREAT) && !card_missing );
    stats = card_stats;
    assert( !sd_cache_stat( &test_reent, cfg, &st ) && card_stats == stats + 1 );
    assert( !sd_cache_close( &test_reent, &writer ) );

    /* Truncating, exclusive, a directory, or a path stat knows nothing of:
     * as asked, but for a truncation, which waits (sd_trunc_*) and has stat
     * ask again. */
    assert( !sd_cache_stat( &test_reent, cfg, &st ) );
    assert( !sd_cache_open( &test_reent, &writer, cfg, O_RDWR | O_TRUNC, 0 ) && writer.flags == O_RDWR );
    stats = card_stats;
    assert( !sd_cache_stat( &test_reent, cfg, &st ) && !st.st_size && card_stats == stats + 1 );
    assert( !sd_cache_close( &test_reent, &writer ) );
    card_dir = 1;
    assert( !sd_cache_stat( &test_reent, "sdmc:/Roms/dir", &st ) && S_ISDIR( st.st_mode ) );
    card_dir = 0;
    assert( !sd_cache_open( &test_reent, &writer, "sdmc:/Roms/dir", O_RDWR | O_CREAT, 0 ) );
    assert( writer.flags == (O_RDWR | O_CREAT) && !sd_cache_close( &test_reent, &writer ) );
    assert( !sd_cache_open( &test_reent, &writer, cfg, O_RDWR | O_CREAT | O_TRUNC, 0 ) );
    assert( writer.flags == (O_RDWR | O_CREAT) && !sd_cache_close( &test_reent, &writer ) );
    assert( !sd_cache_stat( &test_reent, cfg, &st ) );
    assert( !sd_cache_open( &test_reent, &writer, cfg, O_RDWR | O_CREAT | O_EXCL, 0 ) );
    assert( writer.flags == (O_RDWR | O_CREAT | O_EXCL) && !sd_cache_close( &test_reent, &writer ) );
    assert( !sd_cache_open( &test_reent, &writer, "sdmc:/Roms/new.cfg", O_RDWR | O_CREAT, 0 ) );
    assert( writer.flags == (O_RDWR | O_CREAT) && !sd_cache_close( &test_reent, &writer ) );

    /* A change on the card while the flusher asks: its answer may be old. */
    assert( !sd_cache_open( &test_reent, &writer, cfg, O_RDWR | O_CREAT | O_TRUNC, 0 ) );
    assert( sd_cache_write_file( &test_reent, &writer, "xyz", 3 ) == 3 );
    assert( !sd_cache_close( &test_reent, &writer ) && sd_parked_count == 1 );
    refills = wine_nx_sd_stat_refills;
    during_stat = change_elsewhere;
    wine_nx_sd_cache_flush();
    during_stat = NULL;
    assert( wine_nx_sd_stat_refills == refills + 1 );
    stats = card_stats;
    assert( !sd_cache_stat( &test_reent, cfg, &st ) && st.st_size == 3 && card_stats == stats + 1 );

    /* What the card says when the flusher asks, an error too. */
    assert( !sd_cache_open( &test_reent, &writer, cfg, O_RDWR | O_CREAT, 0 ) );
    assert( sd_cache_write_file( &test_reent, &writer, "q", 1 ) == 1 );
    assert( !sd_cache_close( &test_reent, &writer ) && sd_parked_count == 1 );
    fail_stat = 1;
    wine_nx_sd_cache_flush();
    fail_stat = 0;
    stats = card_stats;
    test_reent._errno = 0;
    assert( sd_cache_stat( &test_reent, cfg, &st ) == -1 && test_reent._errno == ENOENT && card_stats == stats );
}

/* The launcher unpacks the FEX module, whose last part is held when it closes
 * it, and asks stat whether it is there before reading its PE header: the
 * parked handle answers, as the card refuses to open the file to read its
 * size. The download was called invalid. */
static void test_stat_parked(void)
{
    static const char dll[] = "sdmc:/switch/wine/drive_c/fex-experimental/versions/2611-5.new/libwow64fex.dll";
    static unsigned char module[SD_WRITE_DIRECT + 40960];
    unsigned int stats, fstats, writes, closes, i;
    struct stat st;
    char byte;

    for (i = 0; i < sizeof(module); i++) module[i] = (unsigned char)(i * 13 + 1);
    module[0] = 'M';
    data_size = 10;
    assert( sd_cache_stat( &test_reent, dll, &st ) == 0 && st.st_size == 10 );
    assert( !sd_cache_open( &test_reent, &writer, dll, O_WRONLY | O_CREAT | O_TRUNC, 0 ) && data_size == 10 );
    assert( writer.flags == O_WRONLY );
    /* A whole buffer to the queue, the rest held: none of it on the card yet. */
    assert( sd_cache_write_file( &test_reent, &writer, (const char *)module, SD_WRITE_DIRECT ) == SD_WRITE_DIRECT );
    assert( sd_cache_write_file( &test_reent, &writer, (const char *)module + SD_WRITE_DIRECT,
                                 sizeof(module) - SD_WRITE_DIRECT ) == (ssize_t)(sizeof(module) - SD_WRITE_DIRECT) );
    assert( !sd_cache_close( &test_reent, &writer ) && sd_parked_count == 1 );
    assert( data_size == 10 && !card_writes && !card_truncates );
    stats = card_stats;
    fstats = card_fstats;
    writes = card_writes;
    closes = card_closes;
    memset( &writer, 0xcc, sizeof(writer) );
    /* The size it will have, from the parked handle, which stays parked. */
    assert( !sd_cache_stat( &test_reent, dll, &st ) && S_ISREG( st.st_mode ) && st.st_size == sizeof(module) );
    assert( card_stats == stats && card_fstats == fstats + 1 && sd_parked_count == 1 && !sd_parked->busy );
    assert( card_writes == writes && card_closes == closes );
    /* Not kept: the card's answer and what is held may both change. */
    assert( !sd_cache_stat( &test_reent, dll, &st ) && st.st_size == sizeof(module) && card_fstats == fstats + 2 );
    /* Opened to read, it goes out first, the queue before the window. */
    assert( !sd_cache_open( &test_reent, &reader, dll, O_RDONLY, 0 ) && !sd_parked_count );
    assert( card_writes == writes + 2 && card_closes == closes + 1 && card_truncates == 1 );
    assert( sd_cache_read_file( &test_reent, &reader, &byte, 1 ) == 1 && byte == 'M' );
    assert( !sd_cache_close( &test_reent, &reader ) );
    assert( data_size == sizeof(module) && !memcmp( data, module, sizeof(module) ) );
    assert( !sd_cache_stat( &test_reent, dll, &st ) && st.st_size == sizeof(module) && card_stats == stats + 1 );

    /* The handle cannot say: it goes out, and the card is asked. */
    assert( !sd_cache_open( &test_reent, &writer, dll, O_WRONLY | O_CREAT | O_TRUNC, 0 ) );
    assert( sd_cache_write_file( &test_reent, &writer, "MZ", 2 ) == 2 );
    assert( !sd_cache_close( &test_reent, &writer ) && sd_parked_count == 1 );
    stats = card_stats;
    fail_fstat = 1;
    assert( !sd_cache_stat( &test_reent, dll, &st ) && st.st_size == 2 && !sd_parked_count );
    fail_fstat = 0;
    assert( card_stats == stats + 1 && data_size == 2 );

    /* A relative path could name it: every close parked goes out first. */
    assert( !sd_cache_open( &test_reent, &writer, dll, O_WRONLY | O_CREAT | O_TRUNC, 0 ) );
    assert( sd_cache_write_file( &test_reent, &writer, "MZ!", 3 ) == 3 );
    assert( !sd_cache_close( &test_reent, &writer ) && sd_parked_count == 1 );
    assert( !sd_cache_stat( &test_reent, "2611-5.new/libwow64fex.dll", &st ) && !sd_parked_count && st.st_size == 3 );
}

/* An open that truncates a file leaves the truncation to whatever lets the
 * file be seen next: Doom 3 rewrites its config and key files every few
 * seconds while it plays, and the card took 5 ms to truncate each, on the
 * server's thread the game waited for. */
static void test_deferred_truncation(void)
{
    static const char cfg[] = "sdmc:/Roms/Windows/Doom 3/base/DoomConfig.cfg";
    static unsigned char big[SD_WRITE_DIRECT], huge[SD_WRITE_QUEUE_ONE + 1];
    unsigned int writes, truncates, closes, later;
    struct stat st;
    char byte;

    memset( big, 'b', sizeof(big) );
    /* A file stat knows, rewritten: opened as it is, with one request. */
    data_size = 10;
    assert( !sd_cache_stat( &test_reent, cfg, &st ) && st.st_size == 10 );
    assert( !sd_cache_open( &test_reent, &writer, cfg, O_WRONLY | O_CREAT | O_TRUNC, 0 ) );
    assert( card_opens == 1 && writer.flags == O_WRONLY && !card_truncates && data_size == 10 );
    assert( sd_trunc_count == 1 && wine_nx_sd_truncs_later == 1 );
    /* stat and fstat say what the program wrote. */
    assert( !sd_cache_fstat( &test_reent, &writer, &st ) && !st.st_size );
    assert( !sd_cache_stat( &test_reent, cfg, &st ) && !st.st_size );
    assert( sd_cache_write_file( &test_reent, &writer, "abc", 3 ) == 3 );
    assert( !sd_cache_fstat( &test_reent, &writer, &st ) && st.st_size == 3 );
    assert( !sd_cache_stat( &test_reent, cfg, &st ) && st.st_size == 3 );
    assert( !card_truncates && !card_writes && data_size == 10 );
    /* Closed with the bytes held, the truncation goes with them, first. */
    assert( !sd_cache_close( &test_reent, &writer ) && sd_parked_count == 1 && sd_trunc_count == 1 );
    assert( !sd_cache_stat( &test_reent, cfg, &st ) && st.st_size == 3 );
    wine_nx_sd_cache_flush();
    assert( card_truncates == 1 && card_writes == 1 && data_size == 3 && !memcmp( data, "abc", 3 ) );
    assert( !sd_trunc_count && !sd_parked_count );

    /* Closed with nothing written, it is truncated as it closes. */
    assert( !sd_cache_open( &test_reent, &writer, cfg, O_WRONLY | O_CREAT | O_TRUNC, 0 ) && data_size == 3 );
    assert( !sd_cache_close( &test_reent, &writer ) && !sd_parked_count && !data_size && card_truncates == 2 );
    assert( !sd_trunc_count );

    /* Bytes too many for the window go to the queue, and wait as well. */
    data_size = 100;
    assert( !sd_cache_open( &test_reent, &writer, cfg, O_WRONLY | O_CREAT | O_TRUNC, 0 ) && data_size == 100 );
    assert( sd_cache_write_file( &test_reent, &writer, (const char *)big, sizeof(big) ) == (ssize_t)sizeof(big) );
    assert( card_truncates == 2 && data_size == 100 && sd_trunc_count == 1 );
    assert( !sd_cache_fstat( &test_reent, &writer, &st ) && st.st_size == sizeof(big) );
    assert( !sd_cache_close( &test_reent, &writer ) && sd_parked_count == 1 );
    wine_nx_sd_cache_flush();
    assert( card_truncates == 3 && data_size == sizeof(big) && !sd_trunc_count && !sd_parked_count );

    /* A read through the open, or a seek from the end: the truncation first. */
    data_size = 50;
    assert( !sd_cache_open( &test_reent, &writer, cfg, O_RDWR | O_TRUNC, 0 ) && data_size == 50 );
    assert( !sd_cache_read_file( &test_reent, &writer, &byte, 1 ) && !data_size && !sd_trunc_count );
    assert( !sd_cache_close( &test_reent, &writer ) );
    data_size = 50;
    assert( !sd_cache_open( &test_reent, &writer, cfg, O_RDWR | O_TRUNC, 0 ) );
    assert( sd_cache_write_file( &test_reent, &writer, "xy", 2 ) == 2 && data_size == 50 );
    assert( read_byte( &writer ) == 'x' && data_size == 2 && !sd_trunc_count );
    assert( !sd_cache_close( &test_reent, &writer ) );
    data_size = 50;
    assert( !sd_cache_open( &test_reent, &writer, cfg, O_RDWR | O_TRUNC, 0 ) );
    assert( !sd_cache_seek( &test_reent, &writer, 0, SEEK_END ) && !data_size && !sd_trunc_count );
    assert( !sd_cache_close( &test_reent, &writer ) );

    /* Another open of the path, a rename, fsync, or the flusher at the latest,
     * and the program's own ftruncate goes along with it (test_deferred_length). */
    data_size = 50;
    assert( !sd_cache_open( &test_reent, &writer, cfg, O_WRONLY | O_TRUNC, 0 ) );
    assert( !sd_cache_open( &test_reent, &reader, cfg, O_RDONLY, 0 ) && !data_size && !sd_trunc_count );
    assert( !sd_cache_read_file( &test_reent, &reader, &byte, 1 ) );
    assert( !sd_cache_close( &test_reent, &reader ) && !sd_cache_close( &test_reent, &writer ) );
    sd_kept_close( &test_reent, NULL );
    data_size = 50;
    assert( !sd_cache_open( &test_reent, &writer, cfg, O_WRONLY | O_TRUNC, 0 ) );
    assert( !sd_cache_rename( &test_reent, cfg, "sdmc:/Roms/Windows/Doom 3/base/DoomConfig.bak" ) && !data_size );
    assert( !sd_trunc_count && !sd_cache_close( &test_reent, &writer ) );
    data_size = 50;
    assert( !sd_cache_open( &test_reent, &writer, cfg, O_WRONLY | O_TRUNC, 0 ) );
    assert( !sd_cache_flush_fd( &test_reent, &writer ) && !data_size && !sd_trunc_count );
    assert( !sd_cache_close( &test_reent, &writer ) );
    data_size = 50;
    truncates = card_truncates;
    assert( !sd_cache_open( &test_reent, &writer, cfg, O_WRONLY | O_TRUNC, 0 ) );
    assert( !sd_cache_ftruncate( &test_reent, &writer, 20 ) && data_size == 50 && card_truncates == truncates );
    assert( !sd_cache_flush_fd( &test_reent, &writer ) && data_size == 20 && card_truncates == truncates + 2 );
    assert( !sd_trunc_count && !sd_cache_close( &test_reent, &writer ) );
    data_size = 50;
    assert( !sd_cache_open( &test_reent, &writer, cfg, O_WRONLY | O_TRUNC, 0 ) );
    wine_nx_sd_cache_flush();
    assert( !data_size && !sd_trunc_count && !sd_cache_close( &test_reent, &writer ) );

    /* A close taken back by an open that does not truncate: the truncation the
     * first open owed is the new one's, before the bytes that came back. */
    data_size = 50;
    assert( !sd_cache_open( &test_reent, &writer, cfg, O_RDWR | O_CREAT | O_TRUNC, 0 ) );
    assert( sd_cache_write_file( &test_reent, &writer, "abc", 3 ) == 3 );
    assert( !sd_cache_close( &test_reent, &writer ) && sd_parked_count == 1 );
    assert( !sd_cache_open( &test_reent, &writer, cfg, O_RDWR | O_CREAT, 0 ) && wine_nx_sd_parked_taken == 1 );
    assert( sd_trunc_count == 1 && data_size == 50 );
    assert( !sd_cache_fstat( &test_reent, &writer, &st ) && st.st_size == 3 );
    assert( sd_cache_write_file( &test_reent, &writer, "Z", 1 ) == 1 );
    assert( !sd_cache_close( &test_reent, &writer ) && sd_parked_count == 1 );
    wine_nx_sd_cache_flush();
    assert( data_size == 3 && !memcmp( data, "Zbc", 3 ) && !sd_trunc_count );

    /* A truncation the card refuses fails what was to follow it: a write too
     * large to queue is told, and the flusher says so. */
    data_size = 50;
    writes = card_writes;
    assert( !sd_cache_open( &test_reent, &writer, cfg, O_WRONLY | O_TRUNC, 0 ) );
    fail_truncate = 1;
    test_reent._errno = 0;
    assert( sd_cache_write_file( &test_reent, &writer, (const char *)huge, sizeof(huge) ) == -1 && test_reent._errno == EIO );
    fail_truncate = 0;
    assert( card_writes == writes && data_size == 50 && !sd_trunc_count );
    last_trace[0] = 0;
    wine_nx_sd_cache_flush();
    assert( !strcmp( last_trace, "[FS] truncating sdmc:/Roms/Windows/Doom 3/base/DoomConfig.cfg failed after it was opened" ) );
    assert( !sd_cache_close( &test_reent, &writer ) );
    /* Queued, the flusher's truncation fails, and the bytes stay off the card:
     * the close says so. */
    assert( !sd_cache_open( &test_reent, &writer, cfg, O_WRONLY | O_TRUNC, 0 ) );
    assert( sd_cache_write_file( &test_reent, &writer, (const char *)big, sizeof(big) ) == (ssize_t)sizeof(big) );
    fail_truncate = 1;
    last_trace[0] = 0;
    wine_nx_sd_cache_flush();
    fail_truncate = 0;
    assert( !strcmp( last_trace, "[FS] truncating sdmc:/Roms/Windows/Doom 3/base/DoomConfig.cfg failed after it was opened" ) );
    assert( card_writes == writes && data_size == 50 && !sd_trunc_count && !sd_write_queued );
    assert( sd_cache_close( &test_reent, &writer ) == -1 );
    assert( !sd_cache_open( &test_reent, &writer, cfg, O_WRONLY | O_TRUNC, 0 ) );
    fail_truncate = 1;
    assert( sd_cache_close( &test_reent, &writer ) == -1 && data_size == 50 );
    fail_truncate = 0;
    last_trace[0] = 0;
    wine_nx_sd_cache_flush();
    assert( strstr( last_trace, "DoomConfig.cfg failed after it was opened" ) );
    assert( !sd_cache_open( &test_reent, &writer, cfg, O_WRONLY | O_TRUNC, 0 ) );
    assert( sd_cache_write_file( &test_reent, &writer, "abc", 3 ) == 3 );
    assert( !sd_cache_close( &test_reent, &writer ) && sd_parked_count == 1 );
    fail_truncate = 1;
    last_trace[0] = 0;
    wine_nx_sd_cache_flush();
    fail_truncate = 0;
    assert( !strcmp( last_trace, "[FS] truncating sdmc:/Roms/Windows/Doom 3/base/DoomConfig.cfg failed after it was closed" ) );
    assert( card_writes == writes && data_size == 50 && !sd_parked_count && !sd_trunc_count );
    /* With another open of the path, it goes as the file opens, which fails. */
    assert( !sd_cache_open( &test_reent, &reader, cfg, O_RDONLY, 0 ) );
    fail_truncate = 1;
    closes = card_closes;
    test_reent._errno = 0;
    assert( sd_cache_open( &test_reent, &writer, cfg, O_RDWR | O_TRUNC, 0 ) == -1 && test_reent._errno == EIO );
    fail_truncate = 0;
    assert( card_closes == closes + 1 && !sd_cache_find( sd_cache_files, &writer ) && data_size == 50 );
    assert( !sd_trunc_count && !sd_cache_close( &test_reent, &reader ) );
    sd_kept_close( &test_reent, NULL );

    /* What cannot wait: a relative path, O_EXCL, O_APPEND. */
    later = wine_nx_sd_truncs_later;
    data_size = 50;
    assert( !sd_cache_open( &test_reent, &writer, "base/DoomConfig.cfg", O_WRONLY | O_TRUNC, 0 ) );
    assert( writer.flags == (O_WRONLY | O_TRUNC) && !data_size && !sd_cache_close( &test_reent, &writer ) );
    assert( !sd_cache_open( &test_reent, &writer, cfg, O_WRONLY | O_CREAT | O_EXCL | O_TRUNC, 0 ) );
    assert( writer.flags == (O_WRONLY | O_CREAT | O_EXCL | O_TRUNC) && !sd_cache_close( &test_reent, &writer ) );
    assert( !sd_cache_open( &test_reent, &writer, cfg, O_WRONLY | O_APPEND | O_TRUNC, 0 ) );
    assert( writer.flags == (O_WRONLY | O_APPEND | O_TRUNC) && !sd_cache_close( &test_reent, &writer ) );
    assert( wine_nx_sd_truncs_later == later && !sd_trunc_count );
}

/* A program empties a file, gives it its length and writes it: the length
 * waits with the truncation (sd_trunc_length_locked). DiRT does it every few
 * seconds of a race, and SetEndOfFile was 10 to 25 ms of its thread. */
static const char sized_save[] = "sdmc:/My Games/DiRT/savegame.bin";
static volatile int sized_copied;
static pthread_t sized_reader;
static char sized_copy[8];

static off_t sized( struct test_file *file )
{
    struct stat st, by_path;

    assert( !sd_cache_stat( &test_reent, sized_save, &by_path ) );
    if (!file) return by_path.st_size;
    assert( !sd_cache_fstat( &test_reent, file, &st ) && st.st_size == by_path.st_size );
    return st.st_size;
}

static void sized_open( int flags, size_t card )
{
    data_size = card;
    assert( !sd_cache_open( &test_reent, &writer, sized_save, flags, 0 ) );
}

/* The flusher sends a truncation nothing was written after: without the lock,
 * so none of this waits for it. */
static void write_while_truncated(void)
{
    struct sd_write_buffer *wb = sd_write_find( sd_write_buffers, &writer );

    during_truncate = NULL;
    assert( !pthread_mutex_trylock( &sd_cache_mutex ) );
    pthread_mutex_unlock( &sd_cache_mutex );
    assert( wb && wb->busy && wb->trunc_flight && !wb->flight && data_size == 50 );
    assert( sized( &writer ) == 30 );
    assert( sd_cache_seek( &test_reent, &writer, 0, SEEK_CUR ) == 7 );
    assert( sd_cache_write_file( &test_reent, &writer, "abc", 3 ) == 3 );
    assert( sd_cache_seek( &test_reent, &writer, 2, SEEK_CUR ) == 12 && sized( &writer ) == 30 );
}

static void close_while_truncated(void)
{
    during_truncate = NULL;
    assert( !sd_cache_close( &test_reent, &writer ) && sd_parked_count == 1 && sd_parked->busy && !card_closes );
}

static void *copy_sized( void *arg )
{
    (void)arg;
    assert( wine_nx_sd_copy_open_file( 5, sized_copy, 8 ) );
    sized_copied = 1;
    return NULL;
}

/* A copy asked for while the flusher sends: with what it sends, and what was
 * written since, which must not go before it. */
static void copy_while_sent(void)
{
    during_write = NULL;
    assert( !sd_cache_seek( &test_reent, &writer, 0, SEEK_SET ) );
    assert( sd_cache_write_file( &test_reent, &writer, "NEW", 3 ) == 3 );
    sized_copied = 0;
    assert( !pthread_create( &sized_reader, NULL, copy_sized, NULL ) );
    usleep( 50000 );
    assert( !sized_copied && !memcmp( data, "abcde", 5 ) );
}

static void test_deferred_length(void)
{
    static char big[SD_WRITE_DIRECT], back[SD_WRITE_DIRECT + 200];
    unsigned int truncates, writes, asks;
    long long room;
    size_t i;

    /* Emptied, 20 bytes long, written, closed: the card is not asked at all. */
    sized_open( O_RDWR | O_CREAT | O_TRUNC, 50 );
    assert( !sized( &writer ) );
    assert( !sd_cache_ftruncate( &test_reent, &writer, 20 ) && wine_nx_sd_lengths_later == 1 );
    assert( sized( &writer ) == 20 && sd_cache_seek( &test_reent, &writer, 0, SEEK_CUR ) == 0 );
    assert( sd_cache_write_file( &test_reent, &writer, "abc", 3 ) == 3 && sized( &writer ) == 20 );
    assert( !sd_cache_close( &test_reent, &writer ) && sd_parked_count == 1 && sized( NULL ) == 20 );
    assert( !card_truncates && !card_writes && !card_closes && data_size == 50 );
    memset( data, '-', 50 );
    wine_nx_sd_cache_flush();
    assert( card_truncates == 2 && card_writes == 1 && card_closes == 1 && data_size == 20 );
    assert( !memcmp( data, "abc-", 4 ) && !sd_trunc_count && !sd_parked_count && sized( NULL ) == 20 );

    /* The last length counts, also one without anything to add, and so does
     * the end of what is written past it. */
    sized_open( O_RDWR | O_CREAT | O_TRUNC, 50 );
    assert( !sd_cache_ftruncate( &test_reent, &writer, 40 ) && !sd_cache_ftruncate( &test_reent, &writer, 10 ) );
    assert( sized( &writer ) == 10 && sd_cache_write_file( &test_reent, &writer, "0123456789AB", 12 ) == 12 );
    assert( sized( &writer ) == 12 && !sd_cache_ftruncate( &test_reent, &writer, 12 ) && sized( &writer ) == 12 );
    assert( !sd_cache_ftruncate( &test_reent, &writer, 15 ) && sized( &writer ) == 15 && data_size == 50 );
    assert( sd_cache_seek( &test_reent, &writer, 0, SEEK_CUR ) == 12 );
    truncates = card_truncates;
    wine_nx_sd_cache_flush();
    assert( card_truncates == truncates + 2 && data_size == 15 && !memcmp( data, "0123456789AB", 12 ) && !sd_trunc_count );
    /* From then on the card is asked each time. */
    assert( !sd_cache_ftruncate( &test_reent, &writer, 30 ) && data_size == 30 && card_truncates == truncates + 3 );
    assert( !sd_cache_close( &test_reent, &writer ) );
    sized_open( O_RDWR | O_CREAT | O_TRUNC, 50 );
    assert( !sd_cache_ftruncate( &test_reent, &writer, 40 ) && !sd_cache_ftruncate( &test_reent, &writer, 0 ) );
    truncates = card_truncates;
    assert( !sized( &writer ) && !sd_cache_close( &test_reent, &writer ) && !data_size && card_truncates == truncates + 1 );

    /* One from before what is held throws that away, the queue too, and the
     * program stays where it was; one inside it is the card's. */
    sized_open( O_RDWR | O_CREAT | O_TRUNC, 50 );
    memset( big, 'b', sizeof(big) );
    writes = card_writes;
    assert( sd_cache_seek( &test_reent, &writer, 100, SEEK_SET ) == 100 );
    assert( sd_cache_write_file( &test_reent, &writer, big, sizeof(big) ) == (ssize_t)sizeof(big) );
    assert( sd_cache_write_file( &test_reent, &writer, "x", 1 ) == 1 && sd_write_queued );
    assert( !sd_cache_ftruncate( &test_reent, &writer, 100 ) && !sd_write_queued && sized( &writer ) == 100 );
    assert( sd_cache_seek( &test_reent, &writer, 0, SEEK_CUR ) == (off_t)sizeof(big) + 101 && data_size == 50 );
    assert( sd_cache_write_file( &test_reent, &writer, "tail", 4 ) == 4 && sized( &writer ) == (off_t)sizeof(big) + 105 );
    truncates = card_truncates;
    assert( !sd_cache_ftruncate( &test_reent, &writer, (off_t)sizeof(big) + 103 ) );
    assert( card_truncates == truncates + 3 && card_writes == writes + 1 && data_size == sizeof(big) + 103 );
    assert( !memcmp( data + sizeof(big) + 101, "ta", 2 ) && !sd_trunc_count && sized( &writer ) == (off_t)data_size );
    assert( !sd_cache_close( &test_reent, &writer ) );

    /* What shows the file sends it first: a read, a seek from the end, a sync,
     * another open, a copy, reading beside the program. */
    for (i = 0; i < 6; i++)
    {
        off_t end = -1;

        memset( data, '-', 60 );
        sized_open( O_RDWR | O_CREAT | O_TRUNC, 50 );
        assert( !sd_cache_ftruncate( &test_reent, &writer, 60 ) && data_size == 50 && sd_trunc_count == 1 );
        if (i == 0) assert( sd_cache_read_file( &test_reent, &writer, back, sizeof(back) ) == 60 );
        if (i == 1) end = sd_cache_seek( &test_reent, &writer, 0, SEEK_END );
        if (i == 2) assert( !sd_cache_fsync( &test_reent, &writer ) );
        if (i == 3) assert( !sd_cache_open( &test_reent, &reader, sized_save, O_RDONLY, 0 ) );
        if (i == 4) assert( wine_nx_sd_copy_open_file( 5, back, 60 ) );
        if (i == 5) assert( wine_nx_sd_read_open_file( 5, back, sizeof(back), 0 ) == 60 );
        assert( data_size == 60 && !sd_trunc_count && (i != 1 || end == 60) && sized( &writer ) == 60 );
        if (i == 3) assert( sized( &reader ) == 60 && !sd_cache_close( &test_reent, &reader ) );
        assert( !sd_cache_close( &test_reent, &writer ) );
        sd_kept_close( &test_reent, NULL );
    }

    /* A close taken back: an open that truncates throws the length away with
     * the bytes, one that does not has both. */
    sized_open( O_RDWR | O_CREAT | O_TRUNC, 50 );
    assert( !sd_cache_ftruncate( &test_reent, &writer, 60 ) && sd_cache_write_file( &test_reent, &writer, "abc", 3 ) == 3 );
    assert( !sd_cache_close( &test_reent, &writer ) && sd_parked_count == 1 );
    wine_nx_sd_parked_taken = 0;
    sized_open( O_RDWR | O_CREAT, 50 );
    assert( wine_nx_sd_parked_taken == 1 && sd_trunc_count == 1 && sized( &writer ) == 60 );
    assert( sd_cache_write_file( &test_reent, &writer, "Z", 1 ) == 1 && !sd_cache_close( &test_reent, &writer ) );
    sized_open( O_RDWR | O_CREAT | O_TRUNC, 50 );
    assert( wine_nx_sd_parked_taken == 2 && sd_trunc_count == 1 && !sized( &writer ) );
    assert( sd_cache_write_file( &test_reent, &writer, "new", 3 ) == 3 && sized( &writer ) == 3 );
    wine_nx_sd_cache_flush();
    assert( data_size == 3 && !memcmp( data, "new", 3 ) && !sd_cache_close( &test_reent, &writer ) );
    /* Taken back beside another open of the path, it goes as the file opens. */
    sized_open( O_RDWR | O_CREAT | O_TRUNC, 50 );
    assert( !sd_cache_ftruncate( &test_reent, &writer, 60 ) && sd_cache_write_file( &test_reent, &writer, "abc", 3 ) == 3 );
    assert( !sd_cache_close( &test_reent, &writer ) && sd_parked_count == 1 );
    assert( !sd_cache_open( &test_reent, &reader, "sdmc:/other.bin", O_RDONLY, 0 ) );
    free( sd_cache_find( sd_cache_files, &reader )->path );
    sd_cache_find( sd_cache_files, &reader )->path = strdup( sized_save );
    assert( !sd_cache_open( &test_reent, &writer, sized_save, O_RDWR | O_CREAT, 0 ) );
    assert( wine_nx_sd_parked_taken == 3 && !sd_trunc_count && data_size == 60 && !memcmp( data, "abc", 3 ) );
    assert( !sd_cache_close( &test_reent, &reader ) && !sd_cache_close( &test_reent, &writer ) );
    sd_kept_close( &test_reent, NULL );

    /* The card is asked when it may have no room for the length, or it is one
     * no file can have, and says so at once. */
    sd_room_left = SD_ROOM_MARGIN + 1000;
    card_room = 0;
    sized_open( O_RDWR | O_CREAT | O_TRUNC, 50 );
    truncates = card_truncates;
    test_reent._errno = 0;
    assert( sd_cache_ftruncate( &test_reent, &writer, 1001 ) == -1 && test_reent._errno == ENOSPC );
    assert( card_truncates == truncates + 2 && !data_size && !sd_trunc_count && !sd_cache_close( &test_reent, &writer ) );
    card_room = 1ull << 38;
    sd_room_left = SD_ROOM_UNKNOWN;
    sized_open( O_RDWR | O_CREAT | O_TRUNC, 50 );
    assert( sd_cache_ftruncate( &test_reent, &writer, -1 ) == -1 && !sd_trunc_count );
    assert( !sd_cache_close( &test_reent, &writer ) );
    /* A length that waits takes the room it will need. */
    room = sd_room_left = SD_ROOM_MARGIN + 1000;
    asks = card_asks;
    sized_open( O_RDWR | O_CREAT | O_TRUNC, 50 );
    assert( !sd_cache_ftruncate( &test_reent, &writer, 600 ) && sd_trunc_count == 1 && sd_room_left == room - 600 );
    assert( !sd_cache_ftruncate( &test_reent, &writer, 500 ) && !sd_trunc_count && data_size == 500 && card_asks == asks );
    assert( !sd_cache_close( &test_reent, &writer ) );
    sd_room_left = SD_ROOM_UNKNOWN;

    /* Refused after all: what follows is not sent either. The program hears it
     * from its next write, and the log when it closed the file. */
    card_room = 100;
    sized_open( O_RDWR | O_CREAT | O_TRUNC, 50 );
    assert( !sd_cache_ftruncate( &test_reent, &writer, 200 ) && sd_cache_write_file( &test_reent, &writer, "abc", 3 ) == 3 );
    writes = card_writes;
    last_trace[0] = 0;
    wine_nx_sd_cache_flush();
    assert( strstr( last_trace, "[FS] truncating " ) && strstr( last_trace, "after it was opened: the card is full" ) );
    assert( card_writes == writes && !data_size && !sd_trunc_count );
    test_reent._errno = 0;
    assert( sd_cache_write_file( &test_reent, &writer, "abc", 3 ) == -1 && test_reent._errno == ENOSPC );
    assert( !sd_cache_close( &test_reent, &writer ) );
    sized_open( O_RDWR | O_CREAT | O_TRUNC, 50 );
    assert( !sd_cache_ftruncate( &test_reent, &writer, 200 ) );
    test_reent._errno = 0;
    assert( sd_cache_close( &test_reent, &writer ) == -1 && test_reent._errno == ENOSPC );
    wine_nx_sd_cache_flush();
    sized_open( O_RDWR | O_CREAT | O_TRUNC, 50 );
    assert( !sd_cache_ftruncate( &test_reent, &writer, 200 ) && sd_cache_write_file( &test_reent, &writer, "abc", 3 ) == 3 );
    assert( !sd_cache_close( &test_reent, &writer ) && sd_parked_count == 1 );
    last_trace[0] = 0;
    wine_nx_sd_cache_flush();
    assert( strstr( last_trace, "after it was closed: the card is full" ) && !sd_parked_count && !sd_trunc_count );
    card_room = 1ull << 38;
    sd_room_left = SD_ROOM_UNKNOWN;

    /* The flusher sends a truncation without the lock, also when nothing was
     * written yet. The program goes on meanwhile. */
    sized_open( O_RDWR | O_CREAT | O_TRUNC, 50 );
    assert( !sd_cache_ftruncate( &test_reent, &writer, 30 ) && sd_cache_seek( &test_reent, &writer, 7, SEEK_SET ) == 7 );
    during_truncate = write_while_truncated;
    memset( data, '-', 50 );
    wine_nx_sd_cache_flush();
    assert( !during_truncate && data_size == 30 && !sd_trunc_count && sized( &writer ) == 30 );
    assert( sd_cache_seek( &test_reent, &writer, 0, SEEK_CUR ) == 12 );
    assert( sd_cache_write_file( &test_reent, &writer, "Z", 1 ) == 1 && !sd_cache_close( &test_reent, &writer ) );
    wine_nx_sd_cache_flush();
    assert( data_size == 30 && !memcmp( data + 6, "-abc--Z-", 8 ) );
    sized_open( O_RDWR | O_CREAT | O_TRUNC, 50 );
    assert( !sd_cache_ftruncate( &test_reent, &writer, 30 ) );
    during_truncate = close_while_truncated;
    card_closes = 0;
    wine_nx_sd_cache_flush();
    assert( !during_truncate && data_size == 30 && card_closes == 1 && !sd_trunc_count && !sd_parked_count );
    /* Nothing was held, and the program's place in the file is still its own. */
    sized_open( O_RDWR | O_CREAT | O_TRUNC, 50 );
    assert( sd_cache_seek( &test_reent, &writer, 9, SEEK_SET ) == 9 );
    wine_nx_sd_cache_flush();
    assert( !data_size && !sd_trunc_count && sd_cache_seek( &test_reent, &writer, 0, SEEK_CUR ) == 9 );
    assert( !sd_cache_close( &test_reent, &writer ) );

    /* A copy made while the flusher sends has all of it, in order. */
    sized_open( O_RDWR | O_CREAT | O_TRUNC, 50 );
    memset( data, '-', 50 );
    assert( sd_cache_write_file( &test_reent, &writer, "abcdefgh", 8 ) == 8 );
    memcpy( data, "abcde", 5 );
    during_write = copy_while_sent;
    wine_nx_sd_cache_flush();
    assert( !pthread_join( sized_reader, NULL ) && sized_copied && !memcmp( sized_copy, "NEWdefgh", 8 ) );
    wine_nx_sd_cache_flush();
    assert( data_size == 8 && !memcmp( data, "NEWdefgh", 8 ) && !sd_cache_close( &test_reent, &writer ) );
}

/* A save written behind the game: the program's thread sends nothing to the
 * card, the windows it leaves and its large writes go to the queue, and the
 * flusher sends them without the lock while the game writes on, asks the
 * size and closes the file. A reader of the path waits for all of it. */
static const char behind_save[] = "sdmc:/Roms/Windows/Doom 3/base/savegames/quick.save";
static unsigned char behind_expect[4 * SD_WRITE_DIRECT + 256];
static size_t behind_end;
static int behind_hooked;
static volatile int behind_read;
static pthread_t behind_reader;

static void *read_behind( void *arg )
{
    static struct test_file other;
    static unsigned char back[sizeof(behind_expect)];
    struct _reent r = {0};

    (void)arg;
    assert( !sd_cache_open( &r, &other, behind_save, O_RDONLY, 0 ) );
    assert( sd_cache_read_file( &r, &other, (char *)back, behind_end ) == (ssize_t)behind_end );
    assert( !memcmp( back, behind_expect, behind_end ) );
    assert( !sd_cache_close( &r, &other ) );
    behind_read = 1;
    return NULL;
}

static void behind_write( const void *ptr, size_t len )
{
    assert( sd_cache_write_file( &test_reent, &writer, ptr, len ) == (ssize_t)len );
    memcpy( behind_expect + behind_end, ptr, len );
    behind_end += len;
}

static void write_while_sent(void)
{
    static unsigned char big[2 * SD_WRITE_DIRECT];
    struct sd_write_buffer *wb = sd_write_find( sd_write_buffers, &writer );
    unsigned int writes = card_writes, fstats = card_fstats;
    struct stat st;
    size_t i;

    if (behind_hooked++) return;
    /* The lock is free: none of this would get past it otherwise. */
    assert( wb && wb->busy && wb->flight && wb->trunc_flight && !sd_cache_find( sd_cache_files, &writer )->trunc_pending );
    assert( sd_cache_seek( &test_reent, &writer, 0, SEEK_CUR ) == (off_t)behind_end );
    for (i = 0; i < sizeof(big); i++) big[i] = (unsigned char)(i * 7 + 3);
    behind_write( "TAIL", 4 );
    behind_write( big, sizeof(big) );
    assert( card_writes == writes );
    /* The size is what it will be: nothing from before the truncation. */
    assert( !sd_cache_fstat( &test_reent, &writer, &st ) && st.st_size == (off_t)behind_end && card_fstats == fstats + 1 );
    assert( !sd_cache_stat( &test_reent, behind_save, &st ) && st.st_size == (off_t)behind_end );
    /* Closed while its bytes are on their way: parked, busy until they land. */
    assert( !sd_cache_close( &test_reent, &writer ) && sd_parked_count == 1 && sd_parked->busy );
    assert( !card_closes );
    memset( &writer, 0xcc, sizeof(writer) );
    behind_read = 0;
    assert( !pthread_create( &behind_reader, NULL, read_behind, NULL ) );
    usleep( 50000 );
    assert( !behind_read );
}

static void test_written_behind(void)
{
    static unsigned char big[SD_WRITE_DIRECT + 10], small[150];
    size_t i, end;
    struct stat st;

    for (i = 0; i < sizeof(big); i++) big[i] = (unsigned char)(i * 13 + 1);
    for (i = 0; i < sizeof(small); i++) small[i] = (unsigned char)('a' + i % 26);
    data_size = 50;
    behind_end = 0;
    behind_hooked = 0;
    assert( !sd_cache_open( &test_reent, &writer, behind_save, O_WRONLY | O_CREAT | O_TRUNC, 0 ) && sd_trunc_count == 1 );
    /* A length left blank, values, a large block, more values, then back to
     * fill the length in and on after the end. */
    behind_write( "LEN?", 4 );
    behind_write( small, 100 );
    behind_write( big, sizeof(big) );
    behind_write( small + 100, 50 );
    end = behind_end;
    assert( !sd_cache_seek( &test_reent, &writer, 0, SEEK_SET ) );
    assert( sd_cache_write_file( &test_reent, &writer, "LEN!", 4 ) == 4 );
    memcpy( behind_expect, "LEN!", 4 );
    assert( sd_cache_seek( &test_reent, &writer, (off_t)end, SEEK_SET ) == (off_t)end );
    assert( !card_writes && !card_truncates && data_size == 50 && wine_nx_sd_writes_behind == 2 );
    assert( sd_write_queued >= sizeof(big) );
    assert( !sd_cache_fstat( &test_reent, &writer, &st ) && st.st_size == (off_t)end );
    assert( !sd_cache_stat( &test_reent, behind_save, &st ) && st.st_size == (off_t)end );

    during_write = write_while_sent;
    wine_nx_sd_cache_flush();
    during_write = NULL;
    assert( behind_hooked && !pthread_join( behind_reader, NULL ) && behind_read );
    assert( card_truncates == 1 && data_size == behind_end && !memcmp( data, behind_expect, behind_end ) );
    assert( !sd_parked_count && !sd_trunc_count && !sd_write_queued && !sd_write_buffers );
    assert( wine_nx_sd_writes_behind == 3 );
    printf( "written behind: %u card writes for %zu bytes, none by the program\n", card_writes, behind_end );

    /* Thrown away by a truncation from before all of it, the queue too. */
    assert( !sd_cache_open( &test_reent, &writer, behind_save, O_RDWR, 0 ) );
    sd_kept_close( &test_reent, NULL );
    i = card_writes;
    assert( sd_cache_write_file( &test_reent, &writer, (const char *)big, sizeof(big) ) == (ssize_t)sizeof(big) );
    assert( sd_cache_write_file( &test_reent, &writer, "x", 1 ) == 1 && sd_write_queued == sizeof(big) );
    assert( !sd_cache_ftruncate( &test_reent, &writer, 0 ) && !data_size && card_writes == i && !sd_write_queued );
    assert( sd_cache_seek( &test_reent, &writer, 0, SEEK_CUR ) == (off_t)sizeof(big) + 1 );
    /* Read back: what is held goes out first, the queue before the window. */
    assert( !sd_cache_seek( &test_reent, &writer, 0, SEEK_SET ) );
    assert( sd_cache_write_file( &test_reent, &writer, (const char *)big, sizeof(big) ) == (ssize_t)sizeof(big) );
    assert( sd_cache_write_file( &test_reent, &writer, "yz", 2 ) == 2 && card_writes == i );
    assert( sd_cache_seek( &test_reent, &writer, 1, SEEK_SET ) == 1 );
    assert( read_byte( &writer ) == (char)big[0] && card_writes == i + 2 && data_size == sizeof(big) + 2 );
    assert( !memcmp( data + sizeof(big), "yz", 2 ) && !sd_write_queued );
    assert( !sd_cache_close( &test_reent, &writer ) );
}

int main( int argc, char **argv )
{
    static const struct { const char *name; void (*run)(void); } tests[] = {
        { "open-writer", test_open_writer }, { "open-failure", test_open_failure },
        { "tracking-failure", test_tracking_failure }, { "truncate", test_truncate },
        { "held-write", test_held_write }, { "shared-write", test_shared_write },
        { "append", test_append }, { "copy-open-file", test_copy_open_file },
        { "read-open-file", test_read_open_file }, { "card-room", test_card_room },
        { "card-filled", test_card_filled }, { "tiny-reads", test_tiny_reads },
        { "report-files", test_report_files }, { "reopen", test_reopen },
        { "fex-code-cache", test_fex_code_cache }, { "kept-handles", test_kept_handles },
        { "fstat-known", test_fstat_known }, { "parked-closes", test_parked_closes },
        { "stat-refill", test_stat_refill }, { "stat-parked", test_stat_parked },
        { "deferred-truncation", test_deferred_truncation }, { "deferred-length", test_deferred_length },
        { "written-behind", test_written_behind },
    };
    unsigned int i;

    devoptab_list[0] = &card;
    assert( wine_nx_sd_cache_install() );
    for (i = 0; i < sizeof(tests) / sizeof(tests[0]); i++)
    {
        if (argc > 1 && strcmp( argv[1], tests[i].name )) continue;
        reset();
        tests[i].run();
        printf( "%s: passed\n", tests[i].name );
    }
    reset();
    return 0;
}
