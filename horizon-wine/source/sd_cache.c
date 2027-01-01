/* Copyright 2026 Wine-NX contributors. LGPL-2.1-or-later. */
/*
 * The SD card read cache (sd_read_cache.h), installed over libnx's sdmc device
 * before the runtime opens a file on it. Everything that reads the card goes
 * through it: Wine's file system calls, image mapping, NLS files and fonts.
 *
 * Files are tracked by libnx's per-open data, so a file opened before the
 * cache was installed passes straight through. Data is copied to the caller
 * after the lock is released: a fault on the caller's buffer must not happen
 * while the cache is locked.
 *
 * Small writes are held back and sent together (sd_write_buffer.h). Reading,
 * opening, renaming or deleting a file sends what is held for it first; stat
 * and fstat add it to the size. The runtime sends everything out every 200 ms
 * and before it leaves. Closing a file with bytes held leaves them and the
 * close to that (sd_parked_*). A write the window cannot take, a large one
 * or one elsewhere in the file, is queued for it too, and it sends without
 * the lock, through a copy of the file's handle (sd_cache_send_behind_locked):
 * whatever needs the card to have them waits for those bytes alone. A card
 * that is nearly full gets each write at once (sd_room_*).
 *
 * A file opened only to read keeps its handle for a moment after it is closed
 * (sd_kept_*), for the next open of its path, and so does one that was opened
 * to answer a stat (sd_stat_by_opening).
 *
 * An open that truncates a file leaves the truncation to whatever sends its
 * first bytes, or lets anything else see the file, and the flusher at the
 * latest (sd_trunc_*).
 *
 * A file read in order is read ahead of the program, by a thread of its own
 * and without the lock (sd_read_ahead.h, sd_ahead_*). What it brings is
 * shelved like the chunks of a file that was closed.
 */
#include <switch.h>

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <malloc.h>
#include <pthread.h>
#include <stdio.h>
#include <sys/iosupport.h>
#include <sys/statvfs.h>
#include <unistd.h>

#include "sd_read_ahead.h"
#include "sd_read_cache.h"
#include "sd_stat_cache.h"
#include "sd_write_buffer.h"

/* Reported by the runtime's [PROGRESS] line. */
unsigned int wine_nx_sd_reads;         /* read requests the program waited for */
unsigned int wine_nx_sd_hits;          /* reads the cache served without one */
unsigned long long wine_nx_sd_read_ns; /* time the program waited for the card to read */
unsigned long long wine_nx_sd_bytes;   /* bytes the card gave, those read ahead too */
unsigned int wine_nx_sd_writes;        /* write requests sent to the FS service */
unsigned int wine_nx_sd_writes_held;   /* the program's writes held back to go with others */
unsigned long long wine_nx_sd_write_ns; /* time spent in write requests */
unsigned int wine_nx_sd_stats;         /* stat and lstat the card was asked for */
unsigned int wine_nx_sd_stat_hits;     /* stat and lstat answered from sd_stat_cache.h */
/* Why held writes went out: a write elsewhere or too large for the buffer,
 * a read or open of the file, a seek from its end, closing it, the timer. */
unsigned int wine_nx_sd_flush_jump, wine_nx_sd_flush_path, wine_nx_sd_flush_end,
             wine_nx_sd_flush_close, wine_nx_sd_flush_timer;

extern void wine_nx_runtime_trace( const char *msg );

static const devoptab_t *sd_cache_base;
static devoptab_t sd_cache_device;
static pthread_mutex_t sd_cache_mutex = PTHREAD_MUTEX_INITIALIZER;
static struct sd_cache_file *sd_cache_files;
static u64 sd_cache_settled_at;
/* Whole chunks on every miss (fill_min 0). Readahead from 16 KB halved the
 * bytes The Sims 2 took from the card but nearly tripled the requests, and on
 * the hardware a request costs 0.83 ms before its transfer at 42 MB/s: card
 * time went from 41.7 to 39.3 s, which is not worth a request every few
 * kilobytes. The game rereads close to what it just read more than the
 * replay in tests/sd_read_cache.c does. */
static struct sd_cache_pool sd_cache_pool = { .max = SD_CACHE_POOL_MIN, .cap = SD_CACHE_POOL_MAX };
static int sd_cache_off;
static struct sd_write_buffer *sd_write_buffers;  /* under sd_cache_mutex */
static int sd_write_hold;  /* every way of seeing a file sends held writes first */
static size_t sd_write_queued;  /* what the queues and the bytes in flight hold, under sd_cache_mutex */
static pthread_cond_t sd_write_sent = PTHREAD_COND_INITIALIZER;  /* bytes in flight reached the card */
static unsigned int sd_write_round;  /* the flusher's, under sd_cache_mutex */
unsigned int wine_nx_sd_writes_behind;  /* writes queued for the flusher instead of sent by the program's thread */
static struct sd_stat_cache sd_stat_cache;        /* under sd_cache_mutex */
static unsigned int sd_stat_generation;           /* moves on every change, under sd_cache_mutex */

/* Handles of files opened only to read, kept open for a while after the
 * program closes them. Doom 3 opens its .pk4 archive again for every file it
 * reads out of it, thousands while a level loads, and libnx asks the FS
 * service seven times for each: the file and its times on open, its size and
 * three time conversions on fstat, and the close. A kept handle is the same
 * file to the card, and its position goes back to the start, which libnx does
 * without a request. It goes when anything changes the path (sd_stat_changed),
 * before the path is opened for anything other than reading, deleted or
 * renamed, as the card refuses those while a handle is open, and after
 * SD_KEPT_NS. */
#define SD_KEPT_HANDLES 8
#define SD_KEPT_NS      2000000000ull
#define SD_KEPT_BYTES   128     /* libnx's fsdev_file_t is 64 */
#define SD_KEPT_FLAGS   (O_ACCMODE | O_CREAT | O_TRUNC | O_APPEND | O_EXCL | O_SYNC)

struct sd_kept_handle
{
    char *path;          /* NULL for a free slot */
    u64 closed_at;
    int by_stat;         /* opened for a stat, and by no program so far */
    int opening;         /* that is under way, without the lock: only its thread takes the slot back, */
    int stale;           /* and closes the handle, as the path was changed or is to be */
    long long data[SD_KEPT_BYTES / sizeof(long long)];  /* the device's per-open data */
};

static struct sd_kept_handle sd_kept[SD_KEPT_HANDLES];  /* under sd_cache_mutex */
static pthread_cond_t sd_kept_opened = PTHREAD_COND_INITIALIZER;  /* a slot is no longer opening, or a listing ended */
static unsigned int sd_kept_count;  /* slots in use, read without the lock */
static int sd_kept_on;              /* the device's per-open data fits a slot */
unsigned int wine_nx_sd_kept_opens; /* opens a kept handle answered */
unsigned int wine_nx_sd_fstat_hits; /* fstat answered from sd_stat_cache.h */
/* For the [SDNAMES] line: files opened to answer a stat, and those of them the
 * program then opened, and directories listed (sd_stat_cache.h). */
static unsigned int sd_stats_opened, sd_stats_opened_used, sd_dirs_listed;
static unsigned long long sd_dirs_listed_ns;

/* Opened only to read, by a path that means the same file from anywhere. */
static int sd_kept_plain( const char *path, int flags )
{
    return sd_kept_on && (flags & SD_KEPT_FLAGS) == O_RDONLY && sd_stat_cacheable( path );
}

/* Reading ahead of the program (sd_read_ahead.h). One thread sends one request
 * at a time, through a copy of the file's handle, as wine_nx_sd_read_open_file
 * reads, and without the lock. All under sd_cache_mutex except sd_ahead_card. */
static int sd_ahead_on;       /* the thread runs; read without the lock too */
static int sd_names_on;       /* files are opened with the question for them, and directories listed */
static int sd_ahead_quit, sd_ahead_idle;
static char *sd_ahead_path;   /* the file the request under way reads, NULL without one, */
static long long sd_ahead_from, sd_ahead_to;
static int sd_ahead_stale;    /* and whether that was written, renamed or deleted since */
static pthread_cond_t sd_ahead_wanted = PTHREAD_COND_INITIALIZER;  /* something to read ahead */
static pthread_cond_t sd_ahead_landed = PTHREAD_COND_INITIALIZER;  /* the request under way ended */
/* Held by the thread while the card has its request, and taken before it lets
 * go of sd_cache_mutex, which it never waits for with this one held. */
static pthread_mutex_t sd_ahead_card = PTHREAD_MUTEX_INITIALIZER;

/* Whether the request under way reads path. Lock held. */
static int sd_ahead_reads( const char *path )
{
    return sd_ahead_path && sd_cache_same_path( sd_ahead_path, path );
}

/* A handle of path is about to be closed: not while the card answers a request
 * that was sent through a copy of it. Lock held. */
static void sd_ahead_let_go_locked( const char *path )
{
    if (!sd_ahead_reads( path )) return;
    pthread_mutex_lock( &sd_ahead_card );
    pthread_mutex_unlock( &sd_ahead_card );
}

static void sd_kept_release_locked( struct _reent *r, struct sd_kept_handle *slot )
{
    int err = r->_errno;

    sd_ahead_let_go_locked( slot->path );
    sd_cache_base->close_r( r, slot->data );
    r->_errno = err;
    free( slot->path );
    slot->path = NULL;
    __atomic_store_n( &sd_kept_count, sd_kept_count - 1, __ATOMIC_RELAXED );
}

/* Closes the kept handles of path, or all of them (NULL, or a relative path,
 * which could name any of them). Returns how many another thread is just
 * opening, which closes them itself. Lock held. */
static unsigned int sd_kept_close_locked( struct _reent *r, const char *path )
{
    unsigned int i, opening = 0;

    if (!sd_kept_count) return 0;
    if (path && !sd_stat_cacheable( path )) path = NULL;
    for (i = 0; i < SD_KEPT_HANDLES; i++)
    {
        if (!sd_kept[i].path || (path && !sd_cache_same_path( sd_kept[i].path, path ))) continue;
        if (sd_kept[i].opening) opening += sd_kept[i].stale = 1;
        else sd_kept_release_locked( r, &sd_kept[i] );
    }
    return opening;
}

/* A change to path on the card. Called with the lock held. */
static void sd_stat_changed( const char *path )
{
    sd_stat_generation++;
    if (path) sd_stat_forget( &sd_stat_cache, path );
    else sd_stat_forget_all( &sd_stat_cache );
    /* A kept handle holds the times the file had when it was opened. */
    sd_kept_close_locked( _REENT, path );
}

/* Puts the data of a kept handle of path into fd, at the start of the file.
 * 0 when none is kept. */
static int sd_kept_take( struct _reent *r, void *fd, const char *path )
{
    struct sd_kept_handle *slot = NULL;
    unsigned int i;

    if (!__atomic_load_n( &sd_kept_count, __ATOMIC_RELAXED )) return 0;
    pthread_mutex_lock( &sd_cache_mutex );
    for (i = 0; i < SD_KEPT_HANDLES; i++)
        if (sd_kept[i].path && !sd_kept[i].opening && sd_cache_same_path( sd_kept[i].path, path ) &&
            (!slot || sd_kept[i].closed_at > slot->closed_at))
            slot = &sd_kept[i];
    if (slot)
    {
        if (slot->by_stat) __atomic_add_fetch( &sd_stats_opened_used, 1, __ATOMIC_RELAXED );
        memcpy( fd, slot->data, sd_cache_base->structSize );
        free( slot->path );
        slot->path = NULL;
        __atomic_store_n( &sd_kept_count, sd_kept_count - 1, __ATOMIC_RELAXED );
    }
    pthread_mutex_unlock( &sd_cache_mutex );
    if (!slot) return 0;
    if (sd_cache_base->seek_r( r, fd, 0, SEEK_SET ) == 0)
    {
        __atomic_add_fetch( &wine_nx_sd_kept_opens, 1, __ATOMIC_RELAXED );
        return 1;
    }
    sd_cache_base->close_r( r, fd );
    return 0;
}

/* A slot for path, in place of the handle closed longest ago when every one is
 * taken. NULL without one. Lock held. */
static struct sd_kept_handle *sd_kept_slot_locked( struct _reent *r, const char *path )
{
    struct sd_kept_handle *slot = NULL;
    unsigned int i;
    char *copy;

    for (i = 0; i < SD_KEPT_HANDLES; i++)
    {
        if (!sd_kept[i].path) { slot = &sd_kept[i]; break; }
        if (sd_kept[i].opening) continue;
        /* Not one the card is reading ahead through, if there is another. */
        if (!slot || (sd_ahead_reads( slot->path ) && !sd_ahead_reads( sd_kept[i].path )) ||
            (sd_kept[i].closed_at < slot->closed_at && !sd_ahead_reads( sd_kept[i].path )))
            slot = &sd_kept[i];
    }
    if (!slot || !(copy = strdup( path ))) return NULL;
    if (slot->path) sd_kept_release_locked( r, slot );
    slot->path = copy;
    slot->by_stat = slot->opening = slot->stale = 0;
    slot->closed_at = armGetSystemTick();
    __atomic_store_n( &sd_kept_count, sd_kept_count + 1, __ATOMIC_RELAXED );
    return slot;
}

/* Keeps fd's handle instead of closing it. 0 when it cannot be kept. Lock held. */
static int sd_kept_keep_locked( struct _reent *r, void *fd, const char *path )
{
    struct sd_kept_handle *slot = sd_kept_slot_locked( r, path );

    if (!slot) return 0;
    memcpy( slot->data, fd, sd_cache_base->structSize );
    return 1;
}

/* Closes the handles kept longer than SD_KEPT_NS. */
static void sd_kept_expire( struct _reent *r )
{
    u64 now = armGetSystemTick();
    unsigned int i;

    if (!__atomic_load_n( &sd_kept_count, __ATOMIC_RELAXED )) return;
    pthread_mutex_lock( &sd_cache_mutex );
    for (i = 0; i < SD_KEPT_HANDLES; i++)
        if (sd_kept[i].path && !sd_kept[i].opening && armTicksToNs( now - sd_kept[i].closed_at ) >= SD_KEPT_NS &&
            !sd_ahead_reads( sd_kept[i].path ))  /* the next time */
            sd_kept_release_locked( r, &sd_kept[i] );
    pthread_mutex_unlock( &sd_cache_mutex );
}

/* The same without the lock: none is open, or being opened, when it returns. */
static void sd_kept_close( struct _reent *r, const char *path )
{
    if (!__atomic_load_n( &sd_kept_count, __ATOMIC_RELAXED )) return;
    pthread_mutex_lock( &sd_cache_mutex );
    while (sd_kept_close_locked( r, path )) pthread_cond_wait( &sd_kept_opened, &sd_cache_mutex );
    pthread_mutex_unlock( &sd_cache_mutex );
}

/* Files and directories opened for a question so far (sd_stat_by_opening,
 * sd_cache_list_dir), and the directories open now. Changed under
 * sd_cache_mutex, read without it too. */
static unsigned int sd_openings, sd_dirs_listing;

/* A directory is about to be renamed or deleted: not while one is listed, and
 * so open. */
static void sd_dirs_listed_wait(void)
{
    if (!__atomic_load_n( &sd_dirs_listing, __ATOMIC_RELAXED )) return;
    pthread_mutex_lock( &sd_cache_mutex );
    while (sd_dirs_listing) pthread_cond_wait( &sd_kept_opened, &sd_cache_mutex );
    pthread_mutex_unlock( &sd_cache_mutex );
}

/* Whether another thread may have had a file open since sd_openings was
 * openings, for a question or to keep it. */
static int sd_kept_since( unsigned int openings )
{
    return openings != __atomic_load_n( &sd_openings, __ATOMIC_RELAXED ) || __atomic_load_n( &sd_kept_count, __ATOMIC_RELAXED );
}

/* The card refused to rename or delete path after its handles were closed, and
 * sd_openings was openings before that. 1 when that may be for one another
 * thread has had open since, now closed too: it is worth asking again. */
static int sd_kept_again( struct _reent *r, const char *path, unsigned int openings )
{
    int err = r->_errno;

    if (err != EIO || !sd_kept_since( openings )) return 0;
    sd_kept_close( r, path );
    sd_dirs_listed_wait();
    r->_errno = err;
    return 1;
}

struct sd_cache_fill_ctx
{
    struct _reent *r;
    void *fd;
};

/* What this thread has read from the card, so a read can tell what it cost. */
static __thread unsigned long long sd_cache_thread_card;

/* requests and ns take the request and its time: the program's own, or those
 * of the thread that reads ahead of it. */
static ssize_t sd_cache_card_read( struct _reent *r, void *fd, char *ptr, size_t len, unsigned int *requests,
                                   unsigned long long *ns )
{
    u64 start = armGetSystemTick();
    ssize_t ret = sd_cache_base->read_r( r, fd, ptr, len );

    if (ret < 0 && r->_errno == EIO && sd_cache_base->seek_r && sd_cache_base->fstat_r)
    {
        int error = r->_errno;
        off_t offset = sd_cache_base->seek_r( r, fd, 0, SEEK_CUR );
        struct stat st;

        if (offset >= 0 && !sd_cache_base->fstat_r( r, fd, &st ) && offset >= st.st_size)
            ret = 0;
        else
            r->_errno = error;
    }

    __atomic_add_fetch( requests, 1, __ATOMIC_RELAXED );
    __atomic_add_fetch( ns, armTicksToNs( armGetSystemTick() - start ), __ATOMIC_RELAXED );
    if (ret > 0)
    {
        __atomic_add_fetch( &wine_nx_sd_bytes, (unsigned long long)ret, __ATOMIC_RELAXED );
        sd_cache_thread_card += (unsigned long long)ret;
    }
    return ret;
}

static ssize_t sd_cache_base_read( struct _reent *r, void *fd, char *ptr, size_t len )
{
    return sd_cache_card_read( r, fd, ptr, len, &wine_nx_sd_reads, &wine_nx_sd_read_ns );
}

/* A read of len bytes of fd, which cost the card what this thread read since
 * card_before. Called with the lock held. */
static void sd_cache_account_locked( void *fd, size_t len, unsigned long long card_before )
{
    struct sd_cache_file *file = sd_cache_find( sd_cache_files, fd );

    if (!file) return;
    file->asked += len;
    file->card += sd_cache_thread_card - card_before;
}

/* [SDFILES]: the open files the card gave the most to since the last report,
 * against what the program asked of them. The card can give several times
 * what a game asks for (whole chunks for scattered small reads, chunks read
 * again after the file's few lines moved on): Doom 3 took 1.75 GB from it
 * while its level loaded for 305 MB asked. Called by the [PROGRESS] report. */
/* What files closed since the last report asked and were given, by name: a
 * game that opens an archive for each read (Doom 3 and its .pk4 files) would
 * otherwise never be in the report. The smallest gives way when it is full. */
#define SD_CACHE_CLOSED 32
static struct sd_cache_tally { char name[48]; unsigned long long asked, card; } sd_cache_closed_tally[SD_CACHE_CLOSED];

static const char *sd_cache_file_name( const struct sd_cache_file *file )
{
    const char *name = file->path ? strrchr( file->path, '/' ) : NULL;

    return name ? name + 1 : file->path ? file->path : "?";
}

/* Adds to name's entry in tally, of count entries. */
static void sd_cache_tally_add( struct sd_cache_tally *tally, unsigned int count, const char *name,
                                unsigned long long asked, unsigned long long card )
{
    struct sd_cache_tally *slot = NULL;
    unsigned int i;

    if (!card && !asked) return;
    for (i = 0; i < count; i++)
    {
        if (tally[i].name[0] && !strncmp( tally[i].name, name, sizeof(tally[i].name) - 1 )) { slot = &tally[i]; break; }
        if (!slot || (slot->name[0] && (!tally[i].name[0] || tally[i].card < slot->card))) slot = &tally[i];
    }
    if (i == count)
    {
        if (slot->name[0] && slot->card >= card) return;
        memset( slot, 0, sizeof(*slot) );
        snprintf( slot->name, sizeof(slot->name), "%s", name );
    }
    slot->asked += asked;
    slot->card += card;
}

/* A file is closing: what it was not yet reported for is kept. Lock held. */
static void sd_cache_tally_closing( void *fd )
{
    struct sd_cache_file *file = sd_cache_find( sd_cache_files, fd );

    if (file) sd_cache_tally_add( sd_cache_closed_tally, SD_CACHE_CLOSED, sd_cache_file_name( file ),
                                  file->asked - file->asked_told, file->card - file->card_told );
}

static void sd_ahead_report(void);
static void sd_names_report(void);

void wine_nx_sd_cache_report_files( void )
{
    static struct sd_cache_tally all[SD_CACHE_CLOSED + 32];
    struct sd_cache_tally *top[3] = {0};
    unsigned long long total = 0;
    struct sd_cache_file *file;
    unsigned int i, j;
    char line[320];
    int len;

    if (!sd_cache_base) return;
    sd_ahead_report();
    sd_names_report();
    pthread_mutex_lock( &sd_cache_mutex );
    memset( all, 0, sizeof(all) );
    memcpy( all, sd_cache_closed_tally, sizeof(sd_cache_closed_tally) );
    memset( sd_cache_closed_tally, 0, sizeof(sd_cache_closed_tally) );
    for (i = 0; i < SD_CACHE_CLOSED; i++) total += all[i].card;
    for (file = sd_cache_files; file; file = file->next)
    {
        unsigned long long card = file->card - file->card_told, asked = file->asked - file->asked_told;

        file->card_told = file->card;
        file->asked_told = file->asked;
        total += card;
        sd_cache_tally_add( all, sizeof(all) / sizeof(all[0]), sd_cache_file_name( file ), asked, card );
    }
    for (i = 0; i < sizeof(all) / sizeof(all[0]); i++)
    {
        struct sd_cache_tally *entry = &all[i];

        if (!entry->name[0] || !entry->card) continue;
        for (j = 0; j < 3; j++)
        {
            struct sd_cache_tally *held = top[j];

            if (held && held->card >= entry->card) continue;
            top[j] = entry;
            if (!(entry = held)) break;
        }
    }
    /* Only when the card was busy: 16 MB or more since the last report. */
    if (!top[0] || total < (16ull << 20))
    {
        pthread_mutex_unlock( &sd_cache_mutex );
        return;
    }
    len = snprintf( line, sizeof(line), "[SDFILES] the card gave files %llu MB:", total >> 20 );
    for (i = 0; i < 3 && top[i] && len > 0 && (size_t)len < sizeof(line); i++)
        len += snprintf( line + len, sizeof(line) - len, "%s %s %llu MB for %llu MB asked", i ? ";" : "",
                         top[i]->name, top[i]->card >> 20, top[i]->asked >> 20 );
    pthread_mutex_unlock( &sd_cache_mutex );
    wine_nx_runtime_trace( line );
}

/* The game's own memory comes first: the cache grows into the heap left free
 * above this floor, and only into part of it, so that a game whose appetite
 * grows later still finds room. mallinfo walks the heap, so the size is
 * settled a few times a minute and outside the lock. */
#define SD_CACHE_FREE_FLOOR_MB 512
#define SD_CACHE_FREE_SHARE    3     /* of what is free above the floor */
#define SD_CACHE_STEP          128   /* chunks, 16 MB: what makes a move worth it */

static unsigned int sd_cache_room(void)
{
    extern char *fake_heap_start, *fake_heap_end;
    struct mallinfo heap = mallinfo();
    unsigned long long heap_size = (unsigned long long)(fake_heap_end - fake_heap_start);
    /* What malloc holds unused plus what it has not taken from the heap yet,
     * and the chunks the cache is already holding, which it can keep. */
    unsigned long long free_mb = (heap.fordblks + (heap_size > heap.arena ? heap_size - heap.arena : 0)) >> 20;
    unsigned long long room;
    unsigned long long chunks;
    unsigned int used;

    pthread_mutex_lock( &sd_cache_mutex );
    used = sd_cache_pool.used;
    pthread_mutex_unlock( &sd_cache_mutex );
    room = free_mb + (((unsigned long long)used * SD_CACHE_CHUNK) >> 20);

    if (room <= SD_CACHE_FREE_FLOOR_MB) return SD_CACHE_POOL_MIN;
    chunks = (room - SD_CACHE_FREE_FLOOR_MB) / SD_CACHE_FREE_SHARE * (1024 * 1024 / SD_CACHE_CHUNK);
    if (chunks < SD_CACHE_POOL_MIN) return SD_CACHE_POOL_MIN;
    if (chunks > SD_CACHE_POOL_MAX) return SD_CACHE_POOL_MAX;
    return (unsigned int)chunks;
}

/* Called before the lock is taken, from the read path and by the thread that
 * reads ahead of it. */
static void sd_cache_resize(void)
{
    u64 now = armGetSystemTick();
    u64 settled_at = __atomic_load_n( &sd_cache_settled_at, __ATOMIC_RELAXED );
    unsigned int target;

    if (settled_at && armTicksToNs( now - settled_at ) < 5000000000ull) return;
    target = sd_cache_room();
    pthread_mutex_lock( &sd_cache_mutex );
    if (__atomic_load_n( &sd_cache_settled_at, __ATOMIC_RELAXED ) != settled_at)
    {
        pthread_mutex_unlock( &sd_cache_mutex );
        return;
    }
    __atomic_store_n( &sd_cache_settled_at, now, __ATOMIC_RELAXED );
    if ((target > sd_cache_pool.max ? target - sd_cache_pool.max : sd_cache_pool.max - target) >= SD_CACHE_STEP)
    {
        sd_cache_pool.max = target;
        sd_cache_trim( &sd_cache_pool );
    }
    pthread_mutex_unlock( &sd_cache_mutex );
}

size_t wine_nx_sd_cache_reclaim( size_t bytes )
{
    size_t released = 0;

    if (!bytes || pthread_mutex_trylock( &sd_cache_mutex )) return 0;
    released = sd_cache_reclaim( &sd_cache_pool, bytes );
    if (released) __atomic_store_n( &sd_cache_settled_at, armGetSystemTick(), __ATOMIC_RELAXED );
    pthread_mutex_unlock( &sd_cache_mutex );
    return released;
}

/* Megabytes the cache is holding, for the runtime's [PROGRESS] line. */
unsigned int wine_nx_sd_cache_mb(void)
{
    unsigned int used;

    pthread_mutex_lock( &sd_cache_mutex );
    used = sd_cache_pool.used;
    pthread_mutex_unlock( &sd_cache_mutex );
    return (unsigned int)(((unsigned long long)used * SD_CACHE_CHUNK) >> 20);
}

static long long sd_cache_fill( void *ctx, long long offset, char *buf, size_t size )
{
    struct sd_cache_fill_ctx *fill = ctx;

    if (sd_cache_base->seek_r( fill->r, fill->fd, offset, SEEK_SET ) == -1) return -1;
    return sd_cache_base_read( fill->r, fill->fd, buf, size );
}

/* What the thread that reads ahead did, for the [SDAHEAD] line. */
static unsigned int sd_ahead_requests;      /* those it sent, */
static unsigned long long sd_ahead_card_ns; /* the time the card took for them, */
static unsigned long long sd_ahead_bytes;   /* and what it gave */
static unsigned int sd_ahead_waits;         /* reads that came with theirs under way, */
static unsigned long long sd_ahead_wait_ns; /* and how long they waited for it */
static pthread_t sd_ahead_thread;
static int sd_ahead_started, sd_ahead_ended;

/* Whether file is read ahead: opened only to read, and by nobody to write. */
static int sd_ahead_may( const struct sd_cache_file *file )
{
    return sd_ahead_on && !sd_cache_off && file->handle && file->cacheable && !file->no_ahead;
}

/* What was read of path, or of anything under it, is out of date: the pool
 * calls this wherever it lets go of what is shelved (sd_cache_shelf_forget). */
static void sd_ahead_forgotten( const char *path )
{
    if (sd_ahead_path && sd_cache_under_path( sd_ahead_path, path )) sd_ahead_stale = 1;
}

/* The program read got bytes of file at offset. Lock held. */
static void sd_ahead_saw_locked( struct sd_cache_file *file, long long offset, long long got )
{
    struct sd_ahead *way;
    long long from, lead;

    if (got <= 0 || !sd_ahead_may( file )) return;
    if (!(way = sd_ahead_note( file, offset, (size_t)got )) || !sd_ahead_idle ||
        !sd_ahead_plan( file, &sd_cache_pool, way, &from, &lead ))
        return;
    sd_ahead_idle = 0;
    pthread_cond_signal( &sd_ahead_wanted );
}

/* The program wants size bytes of file from offset on. When the request under
 * way brings the first of them that is not held, waits for that one instead of
 * sending the card another, which it would answer after it. Lock held, and let
 * go of meanwhile: the file is looked up again, NULL when it is gone. */
static struct sd_cache_file *sd_ahead_wait_locked( struct sd_cache_file *file, long long offset, size_t size )
{
    long long missing, end = offset + (long long)size;
    void *key = file->key;
    int waited = 0;
    u64 start = 0;

    while (file && !sd_ahead_stale && sd_ahead_path && offset < sd_ahead_to && end > sd_ahead_from &&
           sd_ahead_reads( file->path ))
    {
        missing = sd_ahead_missing( file, &sd_cache_pool, offset, size );
        if (missing >= end || missing < sd_ahead_from || missing >= sd_ahead_to) break;
        if (!waited++) start = armGetSystemTick();
        pthread_cond_wait( &sd_ahead_landed, &sd_cache_mutex );
        file = sd_cache_find( sd_cache_files, key );
    }
    if (waited)
    {
        unsigned long long ns = armTicksToNs( armGetSystemTick() - start );

        sd_ahead_waits++;
        sd_ahead_wait_ns += ns;
        __atomic_add_fetch( &wine_nx_sd_read_ns, ns, __ATOMIC_RELAXED );
    }
    return file;
}

/* A read too large for the chunks (SD_CACHE_DIRECT): what is held of it from
 * offset on is copied to buf, up to the first byte that is not. The rest is for
 * the caller to ask the card for. Called without the lock, which is not held
 * either while the program's buffer may fault. */
static size_t sd_ahead_serve( void *key, long long offset, char *buf, size_t size )
{
    struct sd_cache_file *file;
    size_t done = 0, got, most;
    char *copy = NULL;

    if (offset < 0 || !__atomic_load_n( &sd_ahead_on, __ATOMIC_RELAXED )) return 0;
    do
    {
        got = 0;
        most = size - done < SD_CACHE_CHUNK ? size - done : SD_CACHE_CHUNK;
        pthread_mutex_lock( &sd_cache_mutex );
        if ((file = sd_cache_find( sd_cache_files, key )) && sd_ahead_may( file ) &&
            (file = sd_ahead_wait_locked( file, offset + (long long)done, 1 )))
        {
            if (sd_ahead_held( file, &sd_cache_pool, offset + (long long)done ) &&
                (copy || (copy = malloc( most ))))
                got = sd_ahead_take( file, &sd_cache_pool, offset + (long long)done, copy, most );
            if (!got) sd_ahead_claim( file, offset + (long long)done, size - done );
        }
        pthread_mutex_unlock( &sd_cache_mutex );
        if (got) memcpy( buf + done, copy, got );
        done += got;
    } while (got && done < size);
    free( copy );
    return done;
}

/* The next bytes to ask the card for: of what the open files have to be read
 * ahead, what the program will come to first. Lock held. */
static struct sd_cache_file *sd_ahead_pick_locked( struct sd_ahead **way, long long *from, size_t *size )
{
    struct sd_cache_file *file, *best = NULL;
    long long start, lead, nearest = 0;
    unsigned int i;
    size_t want;

    for (file = sd_cache_files; file; file = file->next)
    {
        if (!sd_ahead_may( file )) continue;
        for (i = 0; i < SD_AHEAD_WAYS; i++)
        {
            if (!(want = sd_ahead_plan( file, &sd_cache_pool, &file->ahead[i], &start, &lead ))) continue;
            if (best && lead >= nearest) continue;
            best = file;
            nearest = lead;
            *way = &file->ahead[i];
            *from = start;
            *size = want;
        }
    }
    return best;
}

/* A request came back with got bytes from sd_ahead_from on, or failed: what it
 * says of the file goes for every open of it. Lock held. */
static void sd_ahead_answered_locked( long long got )
{
    const char *name = strrchr( sd_ahead_path, '/' );
    struct sd_cache_file *file;

    if (got > 0) sd_cache_tally_add( sd_cache_closed_tally, SD_CACHE_CLOSED, name ? name + 1 : sd_ahead_path, 0, got );
    if (sd_ahead_stale || got == sd_ahead_to - sd_ahead_from) return;
    for (file = sd_cache_files; file; file = file->next)
    {
        if (!file->plain_read || !sd_cache_same_path( file->path, sd_ahead_path )) continue;
        /* The card refuses, which is for the program to find out where it reads. */
        if (got < 0) file->no_ahead = 1;
        else
        {
            file->size = sd_ahead_from + got;
            file->size_known = 1;
        }
    }
}

static void *sd_ahead_main( void *arg )
{
    char *data = malloc( SD_AHEAD_STEP_MAX + SD_AHEAD_PAGE ), *chunks[SD_AHEAD_STEP_MAX / SD_CACHE_CHUNK + 1];
    long long handle[SD_KEPT_BYTES / sizeof(long long)], from;
    struct _reent *r = _REENT;
    struct sd_cache_file *file;
    struct sd_ahead *way;
    unsigned int i, count;
    size_t size, len;
    ssize_t got;

#ifdef __SWITCH__
    /* Before the program's threads, which leave a core to one another every
     * 10 ms at best: this one has next to nothing to do but wait for the card.
     * After the sound's. Not on core 0, where libnx makes every thread and the
     * program's first one, which mostly does the loading, runs. */
    svcSetThreadPriority( CUR_THREAD_HANDLE, 0x39 );
    svcSetThreadCoreMask( CUR_THREAD_HANDLE, 2, 7 );
#endif
    pthread_mutex_lock( &sd_cache_mutex );
    while (data && !sd_ahead_quit)
    {
        if (!(file = sd_ahead_pick_locked( &way, &from, &size )))
        {
            sd_ahead_idle = 1;
            pthread_cond_wait( &sd_ahead_wanted, &sd_cache_mutex );
            sd_ahead_idle = 0;
            continue;
        }
        way->next = from + (long long)size;
        if (!(sd_ahead_path = strdup( file->path ))) continue;
        sd_ahead_from = from;
        sd_ahead_to = from + (long long)size;
        sd_ahead_stale = 0;
        memcpy( handle, file->handle, sd_cache_base->structSize );
        pthread_mutex_lock( &sd_ahead_card );
        pthread_mutex_unlock( &sd_cache_mutex );

        got = sd_cache_base->seek_r( r, handle, from, SEEK_SET ) == -1 ? -1 :
              sd_cache_card_read( r, handle, data, size, &sd_ahead_requests, &sd_ahead_card_ns );
        pthread_mutex_unlock( &sd_ahead_card );
        /* Also for a program that reads in large pieces alone, which come to the
         * pool only here. */
        sd_cache_resize();
        for (count = 0; got > 0 && (size_t)got > count * (size_t)SD_CACHE_CHUNK; count++)
        {
            len = (size_t)got - count * (size_t)SD_CACHE_CHUNK;
            if (!(chunks[count] = malloc( SD_CACHE_CHUNK ))) break;
            memcpy( chunks[count], data + count * (size_t)SD_CACHE_CHUNK, len < SD_CACHE_CHUNK ? len : SD_CACHE_CHUNK );
        }

        pthread_mutex_lock( &sd_cache_mutex );
        if (got > 0) sd_ahead_bytes += got;
        for (i = 0; i < count; i++)
        {
            len = (size_t)got - i * (size_t)SD_CACHE_CHUNK;
            if (sd_ahead_stale || sd_cache_off ||
                !sd_cache_shelf_add( &sd_cache_pool, sd_ahead_path, from + i * (long long)SD_CACHE_CHUNK, chunks[i],
                                     len < SD_CACHE_CHUNK ? len : SD_CACHE_CHUNK ))
                free( chunks[i] );
        }
        sd_ahead_answered_locked( got );
        free( sd_ahead_path );
        sd_ahead_path = NULL;
        pthread_cond_broadcast( &sd_ahead_landed );
    }
    __atomic_store_n( &sd_ahead_on, 0, __ATOMIC_RELAXED );
    pthread_mutex_unlock( &sd_cache_mutex );
    free( data );
    __atomic_store_n( &sd_ahead_ended, 1, __ATOMIC_RELEASE );
    (void)arg;
    return NULL;
}

/* Starts reading ahead, and asking the card about files in fewer requests
 * (sd_stat_by_opening, sd_cache_list_dir). The runtime calls it once, when it
 * knows the settings; until then everything is asked as the program asks. */
int wine_nx_sd_ahead_start(void)
{
#ifdef __SWITCH__
    extern __thread const char *carafe_native_thread_name;  /* carafe_diag.c */
#endif

    /* A copy of a file's handle has to fit, and every change on the card to
     * be seen here, as for the handles kept. */
    if (!sd_kept_on || sd_ahead_started) return 0;
    __atomic_store_n( &sd_names_on, 1, __ATOMIC_RELAXED );
    pthread_mutex_lock( &sd_cache_mutex );
    sd_cache_pool.forgotten = sd_ahead_forgotten;
#ifdef __SWITCH__
    carafe_native_thread_name = "sd-ahead";
#endif
    sd_ahead_started = !pthread_create( &sd_ahead_thread, NULL, sd_ahead_main, NULL );
    __atomic_store_n( &sd_ahead_on, sd_ahead_started, __ATOMIC_RELAXED );
#ifdef __SWITCH__
    carafe_native_thread_name = NULL;
#endif
    pthread_mutex_unlock( &sd_cache_mutex );
    return sd_ahead_started;
}

/* Ends the thread, for good. While it runs it keeps the heap pages of its
 * stack, which the loader needs back. Files are read as before without it. */
void wine_nx_sd_ahead_stop(void)
{
    unsigned int i;

    if (!sd_ahead_started || sd_ahead_quit) return;
    pthread_mutex_lock( &sd_cache_mutex );
    __atomic_store_n( &sd_ahead_on, 0, __ATOMIC_RELAXED );
    sd_ahead_quit = 1;
    pthread_cond_signal( &sd_ahead_wanted );
    pthread_mutex_unlock( &sd_cache_mutex );
    /* Bounded, as the way out may not wait for a card that does not answer. */
    for (i = 0; i < 300 && !__atomic_load_n( &sd_ahead_ended, __ATOMIC_ACQUIRE ); i++) usleep( 10000 );
    if (__atomic_load_n( &sd_ahead_ended, __ATOMIC_ACQUIRE )) pthread_join( sd_ahead_thread, NULL );
    else wine_nx_runtime_trace( "[EXIT] the card did not answer the thread that reads ahead in 3 s; its stack stays lent out" );
}

/* [SDAHEAD]: what was read ahead of the program since the last report. */
static void sd_ahead_report(void)
{
    static unsigned long long ns_told, bytes_told, used_told, wait_ns_told;
    static unsigned int requests_told, waits_told;
    unsigned long long ns, bytes, used, wait_ns;
    unsigned int requests, waits;
    char line[256];

    pthread_mutex_lock( &sd_cache_mutex );
    requests = __atomic_load_n( &sd_ahead_requests, __ATOMIC_RELAXED );
    ns = __atomic_load_n( &sd_ahead_card_ns, __ATOMIC_RELAXED );
    bytes = sd_ahead_bytes;
    used = sd_cache_pool.ahead_used;
    waits = sd_ahead_waits;
    wait_ns = sd_ahead_wait_ns;
    pthread_mutex_unlock( &sd_cache_mutex );
    if (requests == requests_told && waits == waits_told) return;
    snprintf( line, sizeof(line), "[SDAHEAD] read ahead of the program: %.1f MB in %u requests, %llu ms of the card; "
              "it came to %.1f MB of that, and waited %u times for one under way, %llu ms",
              (bytes - bytes_told) / 1048576.0, requests - requests_told, (ns - ns_told) / 1000000,
              (used - used_told) / 1048576.0, waits - waits_told, (wait_ns - wait_ns_told) / 1000000 );
    requests_told = requests;
    ns_told = ns;
    bytes_told = bytes;
    used_told = used;
    waits_told = waits;
    wait_ns_told = wait_ns;
    wine_nx_runtime_trace( line );
}

/* [SDNAMES]: questions about files the card was asked together with an open, or
 * not at all, since the last report. */
static unsigned int sd_stats_listed;  /* files and folders a listing told of (wine_nx_sd_listed_stat) */

static void sd_names_report(void)
{
    static unsigned int opened_told, used_told, listed_told, hits_told, told_told;
    static unsigned long long ns_told;
    unsigned int opened, used, listed, hits, told;
    unsigned long long ns;
    char line[320];

    opened = __atomic_load_n( &sd_stats_opened, __ATOMIC_RELAXED );
    used = __atomic_load_n( &sd_stats_opened_used, __ATOMIC_RELAXED );
    pthread_mutex_lock( &sd_cache_mutex );
    listed = sd_dirs_listed;
    ns = sd_dirs_listed_ns;
    hits = sd_stat_cache.dir_hits;
    pthread_mutex_unlock( &sd_cache_mutex );
    told = __atomic_load_n( &sd_stats_listed, __ATOMIC_RELAXED );
    if (opened == opened_told && used == used_told && listed == listed_told && hits == hits_told &&
        told == told_told) return;
    snprintf( line, sizeof(line), "[SDNAMES] files opened to answer for them: %u, %u of them read next; folders listed: "
              "%u in %llu ms, %u names not in them the card was not asked for; told from the program's own listings: %u",
              opened - opened_told, used - used_told, listed - listed_told, (ns - ns_told) / 1000000, hits - hits_told,
              told - told_told );
    told_told = told;
    opened_told = opened;
    used_told = used;
    listed_told = listed;
    ns_told = ns;
    hits_told = hits;
    wine_nx_runtime_trace( line );
}

/* What the card can still take, as far as is known here. A write held back is
 * told as written, so there has to be room for everything held: the card
 * refused it otherwise when the program had gone on, and its save was gone with
 * nobody told. Within SD_ROOM_MARGIN of the end nothing is held, and every
 * write says how it went. The runtime's flusher asks the card, and what is
 * written after that counts as new to it. */
#define SD_ROOM_MARGIN  (48ll << 20)    /* the queues' SD_WRITE_QUEUE_MAX, and a few windows */
#define SD_ROOM_UNKNOWN (1ll << 62)
#define SD_ROOM_LATER   30000000000ull  /* others write to the card as well */
#define SD_ROOM_AGAIN   1000000000ull   /* near the end: something may have been deleted */
static long long sd_room_left = SD_ROOM_UNKNOWN;      /* read and written without a lock */
static pthread_mutex_t sd_room_mutex = PTHREAD_MUTEX_INITIALIZER;  /* one thread asks at a time */
static long long sd_room_answered = SD_ROOM_UNKNOWN;  /* what it was after the last answer, under sd_room_mutex */
static u64 sd_room_asked_at;                          /* under sd_room_mutex */
static int sd_room_told;                              /* under sd_room_mutex */

/* Whether len more bytes can be held back. */
static int sd_room_for( size_t len )
{
    return __atomic_load_n( &sd_room_left, __ATOMIC_RELAXED ) >=
           SD_ROOM_MARGIN + (long long)(__atomic_load_n( &sd_write_queued, __ATOMIC_RELAXED ) + len);
}

/* Asks the card what room it has left, once something was written since the
 * last time. Called without the lock, by the runtime's flusher. */
static void sd_room_ask( struct _reent *r )
{
    u64 now = armGetSystemTick();
    struct statvfs space;
    int err = r->_errno;
    char message[128];
    long long left;

    if (!sd_cache_base->statvfs_r || pthread_mutex_trylock( &sd_room_mutex )) return;
    message[0] = 0;
    left = __atomic_load_n( &sd_room_left, __ATOMIC_RELAXED );
    if (left != sd_room_answered &&
        (!sd_room_asked_at || armTicksToNs( now - sd_room_asked_at ) >= (sd_room_for( 0 ) ? SD_ROOM_LATER : SD_ROOM_AGAIN)))
    {
        sd_room_asked_at = now;
        /* Less what is written while the card answers. */
        if (!sd_cache_base->statvfs_r( r, "sdmc:/", &space ) && space.f_blocks)
            left = __atomic_add_fetch( &sd_room_left, (long long)space.f_bavail * (long long)space.f_frsize - left,
                                       __ATOMIC_RELAXED );
        sd_room_answered = left;
        r->_errno = err;
        if (sd_room_for( 0 )) sd_room_told = 0;
        else if (!sd_room_told)
        {
            sd_room_told = 1;
            snprintf( message, sizeof(message), "[FS] the card is nearly full, %lld MB left: writes are not held back",
                      left > 0 ? left >> 20 : 0 );
        }
    }
    pthread_mutex_unlock( &sd_room_mutex );
    if (message[0]) wine_nx_runtime_trace( message );
}

/* libnx says EIO for every result it has no errno for. A card without room is
 * the one a program does something about, and so does this cache. */
static void sd_cache_name_error( struct _reent *r )
{
    Result result;

    if (r->_errno != EIO) return;
    result = fsdevGetLastResult();
    /* fs's NotEnoughFreeSpace, 39 of them the SD card's own. */
    if (R_MODULE( result ) == 2 && R_DESCRIPTION( result ) >= 30 && R_DESCRIPTION( result ) <= 45) r->_errno = ENOSPC;
}

static ssize_t sd_cache_base_write( struct _reent *r, void *fd, const char *ptr, size_t len )
{
    u64 start = armGetSystemTick();
    ssize_t ret = sd_cache_base->write_r( r, fd, ptr, len );

    __atomic_add_fetch( &wine_nx_sd_writes, 1, __ATOMIC_RELAXED );
    __atomic_add_fetch( &wine_nx_sd_write_ns, armTicksToNs( armGetSystemTick() - start ), __ATOMIC_RELAXED );
    if (ret > 0) __atomic_sub_fetch( &sd_room_left, ret, __ATOMIC_RELAXED );
    else if (ret < 0)
    {
        sd_cache_name_error( r );
        /* The card's own word, until it is asked again. */
        if (r->_errno == ENOSPC) __atomic_store_n( &sd_room_left, 0, __ATOMIC_RELAXED );
    }
    return ret;
}

/* Sets the length of fd on the card. A file that grows takes room. */
static int sd_cache_base_truncate( struct _reent *r, void *fd, off_t len )
{
    int ret = sd_cache_base->ftruncate_r( r, fd, len );

    if (ret) sd_cache_name_error( r );
    else if (len > 0) __atomic_sub_fetch( &sd_room_left, (long long)len, __ATOMIC_RELAXED );
    return ret;
}

/* A failure found with the lock held is told by the flusher, once the lock is
 * let go: the log is a file on the card too, and the line that fills its
 * buffer is written through here. The first until it is told. */
static char sd_cache_note[384];  /* under sd_cache_mutex */
static int sd_cache_noted;       /* read without the lock */

/* "held writes to PATH failed after it was closed: the card is full" */
static void sd_cache_failure( char *message, size_t size, const char *what, const char *path, const char *when, int error )
{
    snprintf( message, size, "[FS] %s %s failed after it was %s%s", what, path ? path : "a file on the card", when,
              error == ENOSPC ? ": the card is full" : "" );
}

static void sd_cache_note_locked( const char *what, const char *path, const char *when, int error )
{
    if (__atomic_load_n( &sd_cache_noted, __ATOMIC_RELAXED )) return;
    sd_cache_failure( sd_cache_note, sizeof(sd_cache_note), what, path, when, error );
    __atomic_store_n( &sd_cache_noted, 1, __ATOMIC_RELAXED );
}

static void sd_cache_tell_note( void )
{
    char message[sizeof(sd_cache_note)];

    if (!__atomic_load_n( &sd_cache_noted, __ATOMIC_RELAXED )) return;
    pthread_mutex_lock( &sd_cache_mutex );
    memcpy( message, sd_cache_note, sizeof(message) );
    __atomic_store_n( &sd_cache_noted, 0, __ATOMIC_RELAXED );
    pthread_mutex_unlock( &sd_cache_mutex );
    wine_nx_runtime_trace( message );
}

/* Opens that truncate a file leave the truncation to later: libnx asks the card
 * for it as the open's third request of four, and it is the slow one. Doom 3
 * rewrites its config and two key files every few seconds while it plays,
 * and the frame that did it waited 15 ms for the three opens on the server's
 * thread. It reaches the card before the first byte written through the open
 * does, and before anything else can see the file: another open of the path,
 * a read, an fsync, a seek from the end, a close with nothing held, a folder
 * listed, and the flusher at the latest. Until then stat and fstat say the
 * file is what is held. Opens and parked closes that still owe one, so the
 * paths that have none skip the lock.
 *
 * A length the program gives the file meanwhile goes along with it
 * (sd_trunc_length_locked): DiRT empties a file, sets its length and writes it
 * every few seconds of a race, and SetEndOfFile alone, the truncation and
 * then the length, took its thread 10 to 25 ms. */
static unsigned int sd_trunc_count;
unsigned int wine_nx_sd_truncs_later;  /* opens whose truncation waited, */
unsigned int wine_nx_sd_lengths_later; /* and lengths that went with one */

/* An open of path with flags that can leave its truncation to later: one that
 * writes over the file from its start, by a path that names it from anywhere,
 * while every way of seeing the file comes through here first. */
static int sd_trunc_deferrable( const char *path, int flags, int keep_whole )
{
    return sd_write_hold && sd_cache_base->ftruncate_r && (flags & O_TRUNC) &&
           (flags & O_ACCMODE) != O_RDONLY && !(flags & (O_EXCL | O_APPEND)) &&
           !keep_whole && sd_stat_cacheable( path );
}

static void sd_trunc_set_locked( struct sd_cache_file *file, long long len )
{
    file->trunc_pending = 1;
    file->trunc_len = len;
    __atomic_add_fetch( &sd_trunc_count, 1, __ATOMIC_RELAXED );
}

/* Truncates fd to nothing on the card, and then gives it len bytes, unless
 * that is 0: what the file had is gone, as it would have been without the
 * wait. -1 with errno set when the card refuses either. */
static int sd_trunc_card( struct _reent *r, void *fd, long long len )
{
    if (!sd_cache_base->ftruncate_r( r, fd, 0 ) && (len <= 0 || !sd_cache_base->ftruncate_r( r, fd, (off_t)len ))) return 0;
    sd_cache_name_error( r );
    return -1;
}

/* The same for an open of path. 0, or -1 with the card's errno: then whatever
 * was to follow it is not sent either, and the file stays as it was, or empty
 * when it was the length the card refused. Lock held. */
static int sd_trunc_now_locked( struct _reent *r, void *fd, const char *path, long long len )
{
    int err = r->_errno;

    if (!sd_trunc_card( r, fd, len ))
    {
        r->_errno = err;
        return 0;
    }
    if (!r->_errno) r->_errno = EIO;
    sd_cache_note_locked( "truncating", path, "opened", r->_errno );
    return -1;
}

/* Sends the truncation file's open left to later, if it still owes it. Lock
 * held. */
static int sd_trunc_send_locked( struct _reent *r, struct sd_cache_file *file )
{
    if (!file || !file->trunc_pending) return 0;
    file->trunc_pending = 0;
    __atomic_sub_fetch( &sd_trunc_count, 1, __ATOMIC_RELAXED );
    /* What stat and the chunks hold of the path is from before it. */
    sd_cache_written( sd_cache_files, &sd_cache_pool, file->path );
    sd_stat_changed( file->path );
    return sd_trunc_now_locked( r, file->key, file->path, file->trunc_len );
}

/* A length that waits is told as given, like a write that is held, so the card
 * must be able to take it: not more than FAT32 lets a file be, nor than there
 * is room for. */
#define SD_TRUNC_LEN_MAX 0xffffffffll

/* The program gives file, whose open still owes its truncation, the length
 * len: that goes along with it. What is held from there on goes, as nothing of
 * it is on the card yet; a length inside what is held is the card's to set
 * after it. 1 when it is kept. Lock held, and nothing of the file's on its
 * way. */
static int sd_trunc_length_locked( struct _reent *r, struct sd_cache_file *file, struct sd_write_buffer *wb, long long len )
{
    long long from, to, pos;
    int err = r->_errno;

    if (!file->trunc_pending || len < 0 || len > SD_TRUNC_LEN_MAX || !sd_room_for( (size_t)len )) return 0;
    if (sd_write_span( wb, &from, &to ))
    {
        if (len > from && len < to) return 0;
        if (len <= from)
        {
            pos = wb->pos;
            sd_write_discard( wb, &sd_write_queued );
            sd_cache_base->seek_r( r, file->key, (off_t)pos, SEEK_SET );
            r->_errno = err;
        }
    }
    file->trunc_len = len;
    __atomic_sub_fetch( &sd_room_left, len, __ATOMIC_RELAXED );
    __atomic_add_fetch( &wine_nx_sd_lengths_later, 1, __ATOMIC_RELAXED );
    return 1;
}

/* Sends those of path, or every one (NULL, or a relative path, which could
 * name any of them). Lock held. */
static void sd_trunc_send_path_locked( struct _reent *r, const char *path )
{
    struct sd_cache_file *file;

    if (!__atomic_load_n( &sd_trunc_count, __ATOMIC_RELAXED )) return;
    if (path && !sd_stat_cacheable( path )) path = NULL;
    for (file = sd_cache_files; file; file = file->next)
        if (file->trunc_pending && (!path || sd_cache_same_path( file->path, path )))
            sd_trunc_send_locked( r, file );
}

/* ctx is the _reent of the thread sending the bytes out. */
static long long sd_cache_write_out( void *ctx, void *key, long long offset, const char *buf, size_t size )
{
    struct sd_cache_file *file = sd_cache_find( sd_cache_files, key );

    if (sd_trunc_send_locked( ctx, file )) return -1;
    sd_stat_changed( file ? file->path : NULL );
    if (sd_cache_base->seek_r( ctx, key, offset, SEEK_SET ) == -1) return -1;
    return sd_cache_base_write( ctx, key, buf, size );
}

/* ctx is the _reent of the thread sending, key a copy of a file's per-open
 * data that thread alone uses: a parked close's, or the flusher's. */
static long long sd_cache_handle_write_out( void *ctx, void *key, long long offset, const char *buf, size_t size )
{
    if (sd_cache_base->seek_r( ctx, key, offset, SEEK_SET ) == -1) return -1;
    return sd_cache_base_write( ctx, key, buf, size );
}

/* Held bytes the card did not take, for error: the chunks of the file hold
 * them (sd_cache_wrote), and are read from the card again. The program was told
 * they were written, and hears of it from its next call for the file that can
 * fail (sd_cache_flush_locked). Called with the lock held. */
static void sd_cache_lost_locked( struct sd_write_buffer *wb, int error )
{
    struct sd_cache_file *file = sd_cache_find( sd_cache_files, wb->key );

    if (file) sd_cache_drop( file, &sd_cache_pool );
    wb->error = error;
    sd_cache_note_locked( "held writes to", file ? file->path : NULL, "opened", error );
}

/* Waits for the bytes a thread is sending for wb's file without the lock,
 * through the file's handle. Returns the file's buffer then, which a close
 * may have taken. Called with the lock held, which it lets go of meanwhile. */
static struct sd_write_buffer *sd_write_settle_locked( struct sd_write_buffer *wb )
{
    void *key;

    if (!wb || !wb->busy) return wb;
    key = wb->key;
    do
    {
        pthread_cond_wait( &sd_write_sent, &sd_cache_mutex );
        wb = sd_write_find( sd_write_buffers, key );
    } while (wb && wb->busy);
    return wb;
}

/* The same for every open of path, or every file (NULL, or a relative path,
 * which could name any of them). */
static void sd_write_settle_path_locked( const char *path )
{
    if (path && !sd_stat_cacheable( path )) path = NULL;
    for (;;)
    {
        const struct sd_cache_file *file;
        struct sd_write_buffer *wb;

        for (wb = sd_write_buffers; wb; wb = wb->next)
            if (wb->busy && (!path || !(file = sd_cache_find( sd_cache_files, wb->key )) ||
                             sd_cache_same_path( file->path, path )))
                break;
        if (!wb) return;
        pthread_cond_wait( &sd_write_sent, &sd_cache_mutex );
    }
}

/* Nothing is held for the file any more: the card's position becomes the one
 * the program saw. Lock held. */
static void sd_write_settled_locked( struct _reent *r, const struct sd_write_buffer *wb )
{
    int err = r->_errno;

    if (sd_write_held( wb )) return;
    sd_cache_base->seek_r( r, wb->key, wb->pos, SEEK_SET );
    r->_errno = err;
}

/* Sends what is held for one file, once what is on its way has landed: the
 * window goes, and the card's position becomes the one the program saw. A
 * failure stays with the file. Returns its buffer, which a close may have taken
 * while the lock was let go of. Called with the lock held. */
static struct sd_write_buffer *sd_cache_empty_locked( struct _reent *r, struct sd_write_buffer *wb )
{
    int err = r->_errno;
    long long pos;

    if (!(wb = sd_write_settle_locked( wb )) || !sd_write_held( wb )) return wb;
    pos = wb->pos;
    r->_errno = 0;
    if (sd_write_flush( wb, sd_cache_write_out, r, &sd_write_queued ))
        sd_cache_lost_locked( wb, r->_errno ? r->_errno : EIO );
    sd_write_drop( wb );
    sd_cache_base->seek_r( r, wb->key, pos, SEEK_SET );
    r->_errno = err;
    return wb;
}

/* The same for a call the program made for the file. -1 with errno set when the
 * card refused that, or bytes sent since the last such call. */
static int sd_cache_flush_locked( struct _reent *r, struct sd_write_buffer *wb )
{
    if (!(wb = sd_cache_empty_locked( r, wb )) || !wb->error) return 0;
    r->_errno = wb->error;
    wb->error = 0;
    return -1;
}

/* Sends the queue and what was written since the last time, and keeps the
 * window: nothing about the file changes for the program. Called with the
 * lock held, and kept: sd_cache_send_behind_locked does without it. */
static void sd_cache_send_locked( struct _reent *r, struct sd_write_buffer *wb )
{
    int err = r->_errno;

    if (!sd_write_dirty( wb ) && !wb->queue) return;
    wine_nx_sd_flush_timer++;
    r->_errno = 0;
    if (sd_write_flush( wb, sd_cache_write_out, r, &sd_write_queued ))
        sd_cache_lost_locked( wb, r->_errno ? r->_errno : EIO );
    r->_errno = err;
    sd_write_settled_locked( r, wb );
}

/* What is held for fd, and a truncation it owes, reach the card. */
static int sd_cache_flush_fd( struct _reent *r, void *fd )
{
    int ret;

    pthread_mutex_lock( &sd_cache_mutex );
    ret = sd_cache_flush_locked( r, sd_write_find( sd_write_buffers, fd ) );
    if (!ret) ret = sd_trunc_send_locked( r, sd_cache_find( sd_cache_files, fd ) );
    pthread_mutex_unlock( &sd_cache_mutex );
    return ret;
}

/* Sends what is held for a path, from every open of it, and the truncations
 * they owe. Called with the lock held, which it lets go of while another
 * thread sends the path's bytes. Only the file concerned: a thread that
 * keeps asking about some other file must not send the bytes of a save being
 * written a few at a time. */
static void sd_cache_flush_path_locked( struct _reent *r, const char *path )
{
    struct sd_write_buffer *wb;
    const struct sd_cache_file *file;

    /* Then none of the path's is busy, and the lock stays held. */
    sd_write_settle_path_locked( path );
    for (wb = sd_write_buffers; wb; wb = wb->next)
    {
        if (!sd_write_held( wb )) continue;
        file = sd_cache_find( sd_cache_files, wb->key );
        if (!file || sd_cache_same_path( file->path, path ))
        {
            wine_nx_sd_flush_path++;
            sd_cache_empty_locked( r, wb );
        }
    }
    sd_trunc_send_path_locked( r, path );
}

static void sd_cache_flush_path( struct _reent *r, const char *path )
{
    if (!__atomic_load_n( &sd_write_buffers, __ATOMIC_RELAXED ) && !__atomic_load_n( &sd_trunc_count, __ATOMIC_RELAXED ))
        return;
    pthread_mutex_lock( &sd_cache_mutex );
    sd_cache_flush_path_locked( r, path );
    pthread_mutex_unlock( &sd_cache_mutex );
}

/* The size a file will have once what is held reaches the card. stat and
 * fstat say so instead of sending the bytes out: a game can ask for a file's
 * size after every few bytes it writes. */
static void sd_cache_held_size( struct stat *st, const struct sd_write_buffer *wb )
{
    long long from, to;

    if (sd_write_span( wb, &from, &to ) && to > (long long)st->st_size) st->st_size = (off_t)to;
}

/* FEX's code cache, RWCacheDB_<hash>.foz in its DiskCache folder (FEX_DISKCACHE):
 * a file every chunk of which is kept (sd_read_cache.h, keep_whole). Its index,
 * <name>_idx.foz, is read whole once and needs nothing of the kind. */
static int sd_cache_keeps_whole( const char *path )
{
    const char *name = strrchr( path, '/' );
    size_t length;

    name = name ? name + 1 : path;
    length = strlen( name );
    return !strncmp( name, "RWCacheDB_", 10 ) && length > 14 && !strcmp( name + length - 4, ".foz" ) &&
           (length < 8 || strcmp( name + length - 8, "_idx.foz" ));
}

/* Files closed with bytes held that the card has not taken yet. Each write
 * request costs the card about 7 ms, and a close used to send them: Doom 3
 * rewrites six small files now and then, and the frame that did it took 50 ms
 * longer for the closes alone. The bytes and the close go out from the
 * runtime's flusher (wine_nx_sd_cache_flush, every 200 ms and before it
 * leaves), as the bytes of a file left open do, or first thing when the path
 * is opened, deleted or renamed, or a folder listed. An open that writes the
 * path the way it was opened before takes the handle back instead, and what
 * is held with it (sd_parked_take): a file rewritten a frame later, as Doom 3
 * does, sends nothing at all. stat adds what is held to the size. A
 * truncation the open owed goes before the bytes (sd_trunc_*). The per-open
 * data is kept as a kept handle's is (it has to fit a slot), and at most
 * SD_PARKED_MAX at once, as each is a handle the card has open. */
#define SD_PARKED_MAX   8
#define SD_PARKED_FLAGS (O_ACCMODE | O_APPEND | O_SYNC)  /* what libnx keeps of the open's flags */

struct sd_parked
{
    char *path;
    int flags;                   /* the open's */
    int busy;                    /* a thread is sending it, taking it or asking its size, without the lock */
    int trunc_pending;           /* the open's truncation, owed until it leaves the list; read atomically */
    long long trunc_len;         /* and the length that goes with it */
    struct sd_write_buffer *wb;  /* its key is data */
    long long data[SD_KEPT_BYTES / sizeof(long long)];  /* the device's per-open data */
    struct sd_parked *next;
};

static struct sd_parked *sd_parked;        /* under sd_cache_mutex */
static unsigned int sd_parked_count;       /* in the list, read without the lock */
static pthread_cond_t sd_parked_sent = PTHREAD_COND_INITIALIZER;  /* one left the list */
unsigned int wine_nx_sd_closes_parked;     /* closes left to the flusher */
unsigned int wine_nx_sd_parked_taken;      /* opens that took a parked handle back */

/* Sends what a parked close holds and closes its handle, without the lock:
 * the thread that made it busy owns it. A failure can only be told here, as
 * the program was told the close went well. The truncation its open owed goes
 * first, and when the card refuses it nothing else goes. */
static void sd_parked_send( struct _reent *r, struct sd_parked *park )
{
    struct sd_write_extent *queue = park->wb->queue;
    const char *failed = NULL;
    int err = r->_errno;

    r->_errno = 0;
    /* Still owed until it is off the list: stat says the size from the window
     * until then (sd_cache_held_size_path_locked). */
    if (__atomic_load_n( &park->trunc_pending, __ATOMIC_RELAXED ) && sd_trunc_card( r, park->data, park->trunc_len ))
        failed = "truncating";
    /* The queue goes first, and stays for sd_parked_done_locked to free with
     * the lock: what it holds counts against every queue's. */
    park->wb->queue = NULL;
    if (!failed && sd_write_send( queue, park->data, sd_cache_handle_write_out, r )) failed = "held writes to";
    if (!failed && sd_write_flush( park->wb, sd_cache_handle_write_out, r, NULL )) failed = "held writes to";
    park->wb->queue = queue;
    if (failed)
    {
        char message[384];

        sd_cache_failure( message, sizeof(message), failed, park->path, "closed", r->_errno );
        wine_nx_runtime_trace( message );
    }
    sd_cache_base->close_r( r, park->data );
    r->_errno = err;
}

/* Whether path is open for writing, by any handle. Lock held. */
static int sd_cache_open_to_write_locked( const char *path )
{
    const struct sd_cache_file *file;

    for (file = sd_cache_files; file; file = file->next)
        if (file->writable && sd_cache_same_path( file->path, path )) return 1;
    return 0;
}

/* Most files a program asks about it opens next. libnx looks for the path,
 * opens the file, asks for its size, closes it and asks for its times, opens it
 * again and asks for its times again: seven requests, where opening it once and
 * asking for its size is three, and the open that follows takes that handle
 * (sd_kept_take). DiRT read 1,450 shaders of 43 KB each in ten seconds while a
 * race loaded, nine requests each.
 *
 * 1 with what libnx's stat says of a file, and that kept; 0 when stat is to be
 * asked, as for a directory, which does not open this way. The handle stays for
 * the open that follows with keep set. Called without the lock, which is free
 * while the card answers. What needs the path closed waits for the slot
 * (sd_kept_close), where libnx's stat has the file open without anyone
 * knowing, and the card refuses to write, rename or delete it meanwhile. */
static int sd_stat_by_opening( struct _reent *r, const char *path, struct stat *st, int keep )
{
    long long data[SD_KEPT_BYTES / sizeof(long long)] = {0};
    struct sd_kept_handle *slot = NULL;
    int err = r->_errno, opened, answered;

    if (!__atomic_load_n( &sd_names_on, __ATOMIC_RELAXED ) || sd_cache_off || !sd_stat_cacheable( path )) return 0;
    pthread_mutex_lock( &sd_cache_mutex );
    /* The card opens no file that is open for writing. */
    if (!sd_cache_open_to_write_locked( path ) && (slot = sd_kept_slot_locked( r, path )))
    {
        slot->by_stat = slot->opening = 1;
        __atomic_store_n( &sd_openings, sd_openings + 1, __ATOMIC_RELAXED );
    }
    pthread_mutex_unlock( &sd_cache_mutex );
    if (!slot) return 0;

    opened = !sd_cache_base->open_r( r, data, path, O_RDONLY, 0 );
    answered = opened && !sd_cache_base->fstat_r( r, data, st );

    pthread_mutex_lock( &sd_cache_mutex );
    if (answered && !slot->stale)
    {
        sd_stat_store( &sd_stat_cache, path, st, 0 );
        memcpy( slot->data, data, sd_cache_base->structSize );
        slot->closed_at = armGetSystemTick();
    }
    else keep = 0;
    if (!keep)
    {
        if (opened) sd_cache_base->close_r( r, data );
        free( slot->path );
        slot->path = NULL;
        __atomic_store_n( &sd_kept_count, sd_kept_count - 1, __ATOMIC_RELAXED );
    }
    slot->opening = 0;
    pthread_cond_broadcast( &sd_kept_opened );
    pthread_mutex_unlock( &sd_cache_mutex );
    r->_errno = err;
    return answered;
}

/* Paths parked closes went out for, which the flusher asks the card about
 * again (sd_stat_refill). */
static char *sd_refill[SD_PARKED_MAX];  /* under sd_cache_mutex */
unsigned int wine_nx_sd_stat_refills;   /* stats the flusher asked for them */

/* A busy parked close is done with: off the list, its path changed on the
 * card, and whoever waits for it told. sent when its handle was closed, not
 * taken back by an open. Lock held. */
static void sd_parked_done_locked( struct sd_parked *park, int sent )
{
    unsigned int i;

    struct sd_parked **prev;

    for (prev = &sd_parked; *prev; prev = &(*prev)->next)
    {
        if (*prev != park) continue;
        *prev = park->next;
        __atomic_store_n( &sd_parked_count, sd_parked_count - 1, __ATOMIC_RELAXED );
        break;
    }
    sd_stat_changed( park->path );
    pthread_cond_broadcast( &sd_parked_sent );
    /* Its truncation went with it, or is the taking open's to send. */
    if (__atomic_load_n( &park->trunc_pending, __ATOMIC_RELAXED )) __atomic_sub_fetch( &sd_trunc_count, 1, __ATOMIC_RELAXED );
    sd_write_free( park->wb, &sd_write_queued );
    for (i = 0; sent && i < SD_PARKED_MAX; i++)
    {
        if (sd_refill[i]) continue;
        sd_refill[i] = park->path;
        park->path = NULL;
        break;
    }
    free( park->path );
    free( park );
}

/* What stat says of the paths parked closes went out for, asked from the
 * runtime's flusher. Wine looks a name up before it opens it, a stat the
 * program waits for, and our own writes and closes made the card's answer go:
 * Doom 3 rewrites the same six files every half minute, and each lookup cost
 * its main thread five requests. Kept only when nothing changed on the card
 * while it was asked. One that is written again already is left alone: the card
 * would refuse to say. Called without the lock. */
static void sd_stat_refill( struct _reent *r )
{
    for (;;)
    {
        unsigned int generation, i;
        char *path = NULL;
        struct stat st;
        int err, error, known = 0;

        pthread_mutex_lock( &sd_cache_mutex );
        for (i = 0; i < SD_PARKED_MAX && !path; i++)
        {
            path = sd_refill[i];
            sd_refill[i] = NULL;
        }
        generation = sd_stat_generation;
        if (path) known = sd_stat_lookup( &sd_stat_cache, path, &st, &error ) || sd_cache_open_to_write_locked( path );
        pthread_mutex_unlock( &sd_cache_mutex );
        if (!path) return;
        if (!known) __atomic_add_fetch( &wine_nx_sd_stat_refills, 1, __ATOMIC_RELAXED );
        if (!known && !sd_stat_by_opening( r, path, &st, 0 ))
        {
            err = r->_errno;
            error = sd_cache_base->stat_r( r, path, &st ) ? r->_errno : 0;
            r->_errno = err;
            pthread_mutex_lock( &sd_cache_mutex );
            if (generation == sd_stat_generation) sd_stat_store( &sd_stat_cache, path, &st, error );
            pthread_mutex_unlock( &sd_cache_mutex );
        }
        free( path );
    }
}

/* Sends the parked closes of path, or all of them (NULL, or a relative path,
 * which could name any of them), and waits for those another thread is
 * sending. Called without the lock. */
static void sd_parked_finish( struct _reent *r, const char *path )
{
    if (!__atomic_load_n( &sd_parked_count, __ATOMIC_RELAXED )) return;
    if (path && !sd_stat_cacheable( path )) path = NULL;
    pthread_mutex_lock( &sd_cache_mutex );
    for (;;)
    {
        struct sd_parked *park;
        int waiting = 0;

        for (park = sd_parked; park; park = park->next)
        {
            if (path && !sd_cache_same_path( park->path, path )) continue;
            if (!park->busy) break;
            waiting = 1;
        }
        if (park)
        {
            park->busy = 1;
            pthread_mutex_unlock( &sd_cache_mutex );
            sd_parked_send( r, park );
            pthread_mutex_lock( &sd_cache_mutex );
            sd_parked_done_locked( park, 1 );
            continue;
        }
        if (!waiting) break;
        pthread_cond_wait( &sd_parked_sent, &sd_cache_mutex );
    }
    pthread_mutex_unlock( &sd_cache_mutex );
}

/* An open of path that writes it the way its parked close did takes the
 * handle back, at the start of the file. With O_TRUNC the bytes are what the
 * truncation throws away, and only the truncation reaches the card, or not
 * even that yet when the open can leave it to later (defer). Without it the
 * window comes along in *window, for the caller to keep for fd as it was kept
 * for the close: Wine opens a file it replaces that way and then truncates it
 * (sd_cache_ftruncate), and nothing reaches the card but the truncation
 * either. *cut says the open owes a truncation now, its own or the one the
 * close's open did not send, and *cut_len the length that goes with that. 1
 * when fd has the handle. Called without the lock. */
static int sd_parked_take( struct _reent *r, void *fd, const char *path, int flags, int defer,
                           struct sd_write_buffer **window, int *cut, long long *cut_len )
{
    struct sd_parked *park;
    int err = r->_errno, taken;
    char *data;

    *window = NULL;
    *cut = 0;
    *cut_len = 0;
    if ((flags & O_EXCL) || (flags & O_ACCMODE) == O_RDONLY || ((flags & O_TRUNC) && !sd_cache_base->ftruncate_r) ||
        !__atomic_load_n( &sd_parked_count, __ATOMIC_RELAXED ) || !sd_stat_cacheable( path ))
        return 0;
    pthread_mutex_lock( &sd_cache_mutex );
    for (park = sd_parked; park; park = park->next)
        if (!park->busy && sd_cache_same_path( park->path, path ) &&
            (park->flags & SD_PARKED_FLAGS) == (flags & SD_PARKED_FLAGS))
            break;
    if (park) park->busy = 1;
    pthread_mutex_unlock( &sd_cache_mutex );
    if (!park) return 0;
    memcpy( fd, park->data, sd_cache_base->structSize );
    taken = sd_cache_base->seek_r( r, fd, 0, SEEK_SET ) == 0;
    if (taken && (flags & O_TRUNC)) taken = defer || sd_cache_base->ftruncate_r( r, fd, 0 ) == 0;
    else if (taken && park->wb->data)
    {
        /* The window takes writes again: back to its whole size. */
        if ((data = realloc( park->wb->data, SD_WRITE_BUFFER_SIZE ))) park->wb->data = data;
        else taken = 0;
    }
    r->_errno = err;
    /* Then the open goes ahead as if there had been nothing to take. */
    if (!taken) sd_parked_send( r, park );
    pthread_mutex_lock( &sd_cache_mutex );
    if (taken && !(flags & O_TRUNC))
    {
        *window = park->wb;
        park->wb = NULL;
        (*window)->key = fd;
        sd_write_seek( *window, 0 );
    }
    /* Read while it is busy, so nothing sends it meanwhile. */
    if (taken) *cut = (flags & O_TRUNC) ? defer : __atomic_load_n( &park->trunc_pending, __ATOMIC_RELAXED );
    if (taken && !(flags & O_TRUNC)) *cut_len = park->trunc_len;
    sd_parked_done_locked( park, 0 );
    pthread_mutex_unlock( &sd_cache_mutex );
    if (taken) __atomic_add_fetch( &wine_nx_sd_parked_taken, 1, __ATOMIC_RELAXED );
    return taken;
}

/* Parks the close of fd, whose window wb holds bytes the card has not taken,
 * queued or on their way: then it is busy until they land, and the flusher
 * sending them lets go of it (sd_cache_landed_locked). 1 when it did: the
 * caller forgets fd and leaves its handle open. Lock held. */
static int sd_parked_park_locked( void *fd, struct sd_write_buffer *wb, struct sd_cache_file *file )
{
    struct sd_parked *park;
    char *data;

    if (!sd_kept_on || !file || file->shared || !sd_stat_cacheable( file->path ) ||
        __atomic_load_n( &sd_parked_count, __ATOMIC_RELAXED ) >= SD_PARKED_MAX)
        return 0;
    if (!(park = calloc( 1, sizeof(*park) ))) return 0;
    if (!(park->path = strdup( file->path )))
    {
        free( park );
        return 0;
    }
    park->flags = file->flags;
    /* The truncation the open owes goes first (sd_parked_send). */
    park->trunc_len = file->trunc_len;
    __atomic_store_n( &park->trunc_pending, file->trunc_pending, __ATOMIC_RELAXED );
    file->trunc_pending = 0;
    memcpy( park->data, fd, sd_cache_base->structSize );
    sd_write_detach( &sd_write_buffers, fd );
    wb->key = park->data;
    if ((park->busy = wb->busy)) wb->parked = park;
    /* Nothing past the last byte written is sent: the rest of the window,
     * on the card already, goes. */
    if (!wb->dirty_to)
    {
        free( wb->data );
        wb->data = NULL;
    }
    else if ((data = realloc( wb->data, wb->dirty_to ))) wb->data = data;
    wb->len = wb->dirty_to;
    park->wb = wb;
    park->next = sd_parked;
    sd_parked = park;
    __atomic_store_n( &sd_parked_count, sd_parked_count + 1, __ATOMIC_RELAXED );
    __atomic_add_fetch( &wine_nx_sd_closes_parked, 1, __ATOMIC_RELAXED );
    return 1;
}

/* What sd_cache_send_behind_locked took for wb is on the card, or failed for
 * error (what failed: "truncating" or "held writes to"). wb is where it was, or
 * in a parked close by now, which it lets go of. Lock held. */
static void sd_cache_landed_locked( struct _reent *r, struct sd_write_buffer *wb, const char *failed, int error )
{
    struct sd_parked *park = wb->parked;
    struct sd_cache_file *file = park ? NULL : sd_cache_find( sd_cache_files, wb->key );
    const char *path = park ? park->path : file ? file->path : NULL;

    sd_write_landed( wb, &sd_write_queued );
    wb->parked = NULL;
    if (wb->trunc_flight)
    {
        wb->trunc_flight = 0;
        __atomic_sub_fetch( &sd_trunc_count, 1, __ATOMIC_RELAXED );
        if (path) sd_cache_written( sd_cache_files, &sd_cache_pool, path );
    }
    if (failed)
    {
        /* The chunks may hold what the card did not take (sd_cache_wrote). */
        if (file) sd_cache_drop( file, &sd_cache_pool );
        sd_cache_note_locked( failed, path, park ? "closed" : "opened", error );
        wb->error = error;
    }
    sd_stat_changed( path );
    if (park)
    {
        park->busy = 0;
        pthread_cond_broadcast( &sd_parked_sent );
    }
    else sd_write_settled_locked( r, wb );
    pthread_cond_broadcast( &sd_write_sent );
}

/* Sends what is held for a file without the lock, through a copy of its
 * handle, so the program can go on with the file meanwhile: write to it
 * (into the window and queue, which stay), seek and close it (sd_parked_*
 * takes the buffer then). Whatever needs the card to have the bytes, or the
 * handle's position, waits for them (sd_write_settle_locked). The truncation
 * the open owes goes first, or alone when nothing was written yet. Doom 3's
 * quicksave waited 8% of its time for the lock while the flusher held it to
 * send. Called with the lock held, which it lets go of meanwhile; wb is busy
 * until then. */
static void sd_cache_send_behind_locked( struct _reent *r, struct sd_write_buffer *wb )
{
    long long handle[SD_KEPT_BYTES / sizeof(long long)];
    struct sd_cache_file *file = sd_cache_find( sd_cache_files, wb->key );
    const char *failed = NULL;
    struct sd_write_extent *flight;
    int err = r->_errno, error, trunc;
    long long trunc_len = 0;

    if (!sd_write_dirty( wb ) && !wb->queue)
    {
        if (!file || !file->trunc_pending) return;
        /* While this is under way the program's position is kept with the
         * buffer, as it is when something is held. */
        if (!sd_write_held( wb ) && (wb->pos = sd_cache_base->seek_r( r, wb->key, 0, SEEK_CUR )) < 0) return;
    }
    /* Without a copy of the handle, or memory for the window's bytes, with
     * the lock as before. */
    if (!sd_kept_on || !file || !sd_write_queue_window( wb, &sd_write_queued, 0, 1 ))
    {
        sd_cache_send_locked( r, wb );
        return;
    }
    wine_nx_sd_flush_timer++;
    flight = sd_write_board( wb );
    /* The truncation goes with the bytes now: nothing else sends it, and
     * stat still says the file is what is held (sd_cache_held_size_path_locked). */
    if ((trunc = file->trunc_pending))
    {
        trunc_len = file->trunc_len;
        file->trunc_pending = 0;
        wb->trunc_flight = 1;
        wb->trunc_len = trunc_len;
        sd_cache_written( sd_cache_files, &sd_cache_pool, file->path );
    }
    sd_stat_changed( file->path );
    memcpy( handle, wb->key, sd_cache_base->structSize );
    pthread_mutex_unlock( &sd_cache_mutex );

    r->_errno = 0;
    if (trunc && sd_trunc_card( r, handle, trunc_len )) failed = "truncating";
    else if (sd_write_send( flight, handle, sd_cache_handle_write_out, r )) failed = "held writes to";
    error = r->_errno ? r->_errno : EIO;
    r->_errno = err;

    pthread_mutex_lock( &sd_cache_mutex );
    sd_cache_landed_locked( r, wb, failed, error );
}

/* Everything held and every truncation owed by an open file. */
static void sd_cache_flush_all( struct _reent *r )
{
    const struct sd_cache_file *file;
    struct sd_write_buffer *wb;
    unsigned int round;

    if (!__atomic_load_n( &sd_write_buffers, __ATOMIC_RELAXED ) && !__atomic_load_n( &sd_trunc_count, __ATOMIC_RELAXED ))
        return;
    pthread_mutex_lock( &sd_cache_mutex );
    /* A file nothing was written to yet has no buffer to send its truncation
     * with; without memory for one it goes at the end, with the lock. */
    for (file = sd_cache_files; file; file = file->next)
        if (file->trunc_pending && !sd_write_find( sd_write_buffers, file->key )) sd_write_new( &sd_write_buffers, file->key );
    /* Each file once: the list may change while the lock is let go. */
    round = ++sd_write_round;
    for (;;)
    {
        for (wb = sd_write_buffers; wb; wb = wb->next)
            if (wb->round != round && !wb->busy) break;
        if (!wb) break;
        wb->round = round;
        sd_cache_send_behind_locked( r, wb );
    }
    /* What another thread sends goes before the truncations, its own too. */
    sd_write_settle_path_locked( NULL );
    sd_trunc_send_path_locked( r, NULL );
    pthread_mutex_unlock( &sd_cache_mutex );
}

/* Sends every held write out. The runtime calls it every 200 ms, so a file a
 * program leaves open is on the card soon after it stops writing, and before
 * it leaves. The windows stay: a save being written carries on in them.
 * Closes parked go out too, and handles kept too long are closed. */
void wine_nx_sd_cache_flush(void)
{
    if (!sd_cache_base) return;
    sd_cache_flush_all( _REENT );
    sd_parked_finish( _REENT, NULL );
    sd_room_ask( _REENT );
    sd_stat_refill( _REENT );
    sd_kept_expire( _REENT );
    sd_cache_tell_note();
}

/* Where a write through fd lands: what is held keeps the position, else the
 * card's. -1 when it cannot be known. Called with the lock held. */
static long long sd_cache_write_at( struct _reent *r, void *fd, const struct sd_write_buffer *wb )
{
    off_t card = sd_write_held( wb ) ? 0 : sd_cache_base->seek_r( r, fd, 0, SEEK_CUR );

    return card == -1 ? -1 : sd_write_position( wb, card );
}

/* A file stat said is at path, as far as the card was last asked. */
static int sd_stat_known_file( const char *path )
{
    struct stat st;
    int error, known;

    pthread_mutex_lock( &sd_cache_mutex );
    known = sd_stat_lookup( &sd_stat_cache, path, &st, &error ) && !error && S_ISREG( st.st_mode );
    pthread_mutex_unlock( &sd_cache_mutex );
    return known;
}

/* Opens path on the card. Without O_CREAT for a file that is there: libnx
 * asks the card to create it first otherwise, a request of its own, and Wine
 * opens every file it writes with O_CREAT. *there goes to 0 when it was not
 * there after all, and it is created as asked. */
static int sd_cache_open_card( struct _reent *r, void *fd, const char *path, int flags, int mode, int *there )
{
    int err = r->_errno;

    if (*there && (flags & O_CREAT))
    {
        if (!sd_cache_base->open_r( r, fd, path, flags & ~O_CREAT, mode )) return 0;
        if (r->_errno != ENOENT) return -1;
        *there = 0;
        r->_errno = err;
    }
    return sd_cache_base->open_r( r, fd, path, flags, mode );
}

/* Archives read one file at a time, each from its header or its start on: zip
 * ones (Doom 3's pk4, Quake III's pk3, Call of Duty's iwd), and Quake's pak. */
static int sd_cache_is_archive( const char *path )
{
    static const char types[][5] = { "pk4", "pk3", "iwd", "zip", "pak" };
    const char *dot = strrchr( path, '.' );
    unsigned int i;

    for (i = 0; dot && i < sizeof(types) / sizeof(types[0]); i++)
        if (sd_cache_same_path( dot + 1, types[i] )) return 1;
    return 0;
}

/* The card refused to open path. libnx has it create the file first, so one
 * that is to be created may be there all the same. */
static int sd_cache_open_refused( struct _reent *r, const char *path, int flags )
{
    sd_cache_name_error( r );
    if (!(flags & O_CREAT)) return -1;
    pthread_mutex_lock( &sd_cache_mutex );
    sd_stat_changed( path );
    sd_dir_made( &sd_stat_cache, path );
    pthread_mutex_unlock( &sd_cache_mutex );
    return -1;
}

static int sd_cache_open( struct _reent *r, void *fd, const char *path, int flags, int mode )
{
    int writable = (flags & O_ACCMODE) != O_RDONLY, keep_whole = sd_cache_keeps_whole( path ), sized = 0;
    int plain = sd_kept_plain( path, flags ), taken, there, cut, failed = 0, error;
    /* The card is asked to open the file as it is: the truncation waits. */
    int defer = sd_trunc_deferrable( path, flags, keep_whole ), card_flags = defer ? flags & ~O_TRUNC : flags;
    unsigned int openings = __atomic_load_n( &sd_openings, __ATOMIC_RELAXED );
    long long cut_len;
    struct sd_write_buffer *window;
    struct sd_cache_file *file;
    struct stat st;

    /* A close of the path may still be on its way to the card. */
    if (!(taken = sd_parked_take( r, fd, path, flags, defer, &window, &cut, &cut_len ))) sd_parked_finish( r, path );
    /* O_CREAT of a file that is there creates nothing, and what stat said of
     * it stays true. */
    there = taken || ((card_flags & (O_CREAT | O_EXCL | O_TRUNC)) == O_CREAT && sd_stat_known_file( path ));
    /* The open may be of a file with bytes held, or may truncate one. */
    sd_cache_flush_path( r, path );
    if (writable || (flags & (O_CREAT | O_TRUNC))) sd_kept_close( r, path );
    if (!taken && (!plain || !sd_kept_take( r, fd, path )))
    {
        cut = defer;
        if (sd_cache_open_card( r, fd, path, card_flags, mode, &there ) == -1)
        {
            int err = r->_errno;

            /* The card may be out of handles for the process, or refuse a
             * file another handle has open: libnx says EIO for any result
             * it has no errno for. Give the kept and parked ones back and
             * ask again. */
            if ((err != EIO && err != EMFILE && err != ENFILE && err != EBUSY) ||
                (!sd_kept_since( openings ) && !__atomic_load_n( &sd_parked_count, __ATOMIC_RELAXED )))
                return sd_cache_open_refused( r, path, card_flags );
            sd_kept_close( r, NULL );
            sd_parked_finish( r, NULL );
            r->_errno = err;
            if (sd_cache_open_card( r, fd, path, card_flags, mode, &there ) == -1)
                return sd_cache_open_refused( r, path, card_flags );
        }
    }
    /* Where FEX's code cache ends, so the blocks it adds there are kept as
     * they are written (sd_cache_wrote). */
    if (keep_whole && sd_cache_base->fstat_r)
    {
        int err = r->_errno;

        sized = !sd_cache_base->fstat_r( r, fd, &st );
        r->_errno = err;
    }
    pthread_mutex_lock( &sd_cache_mutex );
    if ((file = sd_cache_opened( &sd_cache_files, &sd_cache_pool, fd, path, writable )))
    {
        struct sd_cache_file *other;

        file->append = !!(flags & O_APPEND);
        file->flags = flags;
        file->keep_whole = keep_whole;
        file->plain_read = plain;
        /* Held writes stay one file's own business only while nothing else has
         * the path open: another open reads and writes at positions of its own,
         * and the truncation either owes goes first. Settled here, as a check
         * on every write cost the main thread of F.E.A.R. half its time while
         * it saved. */
        for (other = file->next; other; other = other->next)
            if (sd_cache_same_path( other->path, path ))
            {
                other->shared = file->shared = 1;
                if (writable) other->no_ahead = 1;
                if (other->writable) file->no_ahead = 1;
                sd_trunc_send_locked( r, other );
            }
        /* A file only read ends where stat said, so nothing is asked for
         * behind that, by a fill, ahead of the program or to tell its last
         * read from one cut short (sd_cache_report_short_read). */
        if (plain && !keep_whole && !file->no_ahead && sd_stat_lookup( &sd_stat_cache, path, &st, &error ) &&
            !error && S_ISREG( st.st_mode ) && st.st_size > 0)
        {
            file->size = file->told = st.st_size;
            file->size_known = 1;
        }
        if (plain && !keep_whole && sd_ahead_on && (file->handle = malloc( sd_cache_base->structSize )))
        {
            memcpy( file->handle, fd, sd_cache_base->structSize );
            file->forward = sd_cache_is_archive( path );
        }
        if (cut && !file->shared)
        {
            sd_trunc_set_locked( file, cut_len );
            cut = 0;
            __atomic_add_fetch( &wine_nx_sd_truncs_later, 1, __ATOMIC_RELAXED );
        }
        /* The window of the close taken back carries on as this open's own. */
        if (window && !file->shared)
        {
            window->next = sd_write_buffers;
            sd_write_buffers = window;
            window = NULL;
        }
    }
    else if (writable)
    {
        /* Without a record of this writer, its readers cannot be told apart. */
        sd_cache_off = 1;
        sd_cache_pool.no_shelf = 1;
        for (file = sd_cache_files; file; file = file->next) sd_cache_drop( file, &sd_cache_pool );
        sd_cache_shelf_forget( &sd_cache_pool, NULL );
    }
    /* Or the truncation goes now, and when the card refuses it the open fails,
     * as libnx's own would have. */
    if (cut) failed = sd_trunc_now_locked( r, fd, path, cut_len );
    /* Or what it holds goes out now, after it. */
    if (window)
    {
        int err = r->_errno;

        if (!failed) sd_cache_empty_locked( r, window );
        sd_write_free( window, &sd_write_queued );
        r->_errno = err;
    }
    if (flags & O_TRUNC) sd_cache_written( sd_cache_files, &sd_cache_pool, path );
    if ((flags & O_TRUNC) || ((flags & O_CREAT) && !there)) sd_stat_changed( path );
    if ((flags & O_CREAT) && !there) sd_dir_made( &sd_stat_cache, path );
    if (sized && st.st_size >= 0 && (file = sd_cache_find( sd_cache_files, fd )) && file->keep_whole && !file->shared)
    {
        file->size = st.st_size;
        file->size_known = 1;
    }
    if (failed) sd_cache_closed( &sd_cache_files, &sd_cache_pool, fd );
    pthread_mutex_unlock( &sd_cache_mutex );
    if (failed)
    {
        int err = r->_errno;

        sd_cache_base->close_r( r, fd );
        r->_errno = err;
        return -1;
    }
    return 0;
}

static int sd_cache_close( struct _reent *r, void *fd )
{
    struct sd_write_buffer *wb;
    struct sd_cache_file *file;
    int flushed = 0, ret, kept = 0, parked;

    pthread_mutex_lock( &sd_cache_mutex );
    if ((wb = sd_write_find( sd_write_buffers, fd )) && sd_write_held( wb )) wine_nx_sd_flush_close++;
    file = sd_cache_find( sd_cache_files, fd );
    /* What is held reaches the card after the program has gone on, and so
     * does what the flusher is sending. Not when there is a failure to tell. */
    if (!(parked = (sd_write_dirty( wb ) || (wb && (wb->queue || wb->busy))) && !wb->error &&
                   sd_parked_park_locked( fd, wb, file )))
    {
        flushed = sd_cache_flush_locked( r, wb );
        sd_write_forget( &sd_write_buffers, fd, &sd_write_queued );
        /* A file truncated and closed with nothing held is empty now. */
        if (sd_trunc_send_locked( r, file )) flushed = -1;
    }
    sd_cache_tally_closing( fd );
    if (!parked && !flushed && !sd_cache_off && file && file->plain_read)
        kept = sd_kept_keep_locked( r, fd, file->path );
    if (!parked && !kept && file) sd_ahead_let_go_locked( file->path );
    sd_cache_closed( &sd_cache_files, &sd_cache_pool, fd );
    pthread_mutex_unlock( &sd_cache_mutex );
    if (kept || parked) return 0;
    ret = sd_cache_base->close_r( r, fd );
    return flushed ? -1 : ret;
}

/* Whether a file opened only to read ends at offset at, as stat said: then
 * there is no need to ask the card whether it does. */
static int sd_cache_at_end( void *fd, long long at )
{
    const struct sd_cache_file *file;
    int ended;

    pthread_mutex_lock( &sd_cache_mutex );
    file = sd_cache_find( sd_cache_files, fd );
    /* Not when a request came back shorter than that, or the file was written. */
    ended = file && file->told && file->size_known && file->size == file->told && at >= file->told;
    pthread_mutex_unlock( &sd_cache_mutex );
    return ended;
}

/* A read that stops short of what was asked for, before the end of the file,
 * hands a program half of what it wanted with nothing to say so. Halo reports
 * that one of its files is missing or corrupted and never says which, so a card
 * that answers a request with less than it holds has to be visible. */
static void sd_cache_report_short_read( struct _reent *r, void *fd, long long got, size_t len )
{
    static unsigned int reported;
    const struct sd_cache_file *file;
    int failure = errno;
    off_t at, end;
    char message[384];

    if (reported >= 16) return;
    /* A file the program never opened for reading is the runtime's own stdout
     * or stderr, and refusing to read it is not the card holding data back. */
    if (got < 0 && (failure == EBADF || failure == EACCES || failure == EPERM)) return;
    if ((at = sd_cache_base->seek_r( r, fd, 0, SEEK_CUR )) == -1) return;
    if (got >= 0 && sd_cache_at_end( fd, at )) return;
    if ((end = sd_cache_base->seek_r( r, fd, 0, SEEK_END )) == -1) return;
    sd_cache_base->seek_r( r, fd, at, SEEK_SET );
    /* The file really ending there is a short read of its own. */
    if (got >= 0 && (long long)at >= (long long)end) return;
    reported++;
    pthread_mutex_lock( &sd_cache_mutex );
    file = sd_cache_find( sd_cache_files, fd );
    snprintf( message, sizeof(message), "[FS] %s gave %lld of %u bytes, at %lld of %lld",
              file && file->path ? file->path : "a file on the card", got, (unsigned int)len,
              (long long)at - (got > 0 ? got : 0), (long long)end );
    pthread_mutex_unlock( &sd_cache_mutex );
    wine_nx_runtime_trace( message );
}

/* A read of a file that keeps every chunk with its own writes still held:
 * they are in the chunks already (sd_cache_wrote), and a chunk read from the
 * card lies before them, where the card has every byte. FEX stores each block
 * it translates at the end of its code cache, held, and looks blocks up all
 * over it on the thread that runs the game; sending the held bytes out first
 * cost a card write for each block found, 12 ms on average, and with
 * FEX_DISKCACHE Doom 3's main thread spent more time looking blocks up than
 * translating them took without. wb is what the file holds, pos where to read.
 * The bytes read, or SD_CACHE_BYPASS when the read needs a chunk from the card
 * that held bytes land in: then it is made the usual way. Called with the lock
 * held; *fills counts the chunks read through ctx, whose position it moves. */
static long long sd_cache_read_kept_locked( struct sd_cache_fill_ctx *ctx, struct sd_cache_file *file,
                                            const struct sd_write_buffer *wb, long long pos, char *copy,
                                            size_t len, unsigned int *fills )
{
    long long got, from = 0, to = 0;

    if (!file->keep_whole || file->shared || !file->cacheable || sd_cache_off || pos < 0) return SD_CACHE_BYPASS;
    if (sd_write_held( wb )) sd_write_span( wb, &from, &to );
    if (!sd_cache_whole_has_outside( file, pos, len, from, to )) return SD_CACHE_BYPASS;
    if ((got = sd_cache_read( file, &sd_cache_pool, pos, copy, len, sd_cache_fill, ctx, fills )) < 0)
        return SD_CACHE_BYPASS;
    /* The card ended before the held bytes start: a gap a seek past the end
     * left, which the chunks cannot stand for. */
    if (*fills && to > from && file->size_known && file->size < to)
    {
        sd_cache_drop( file, &sd_cache_pool );
        return SD_CACHE_BYPASS;
    }
    file->asked += len;
    return got;
}

/* The same from where the program is in the file, which moves past what was
 * read. While bytes are held that position is kept with them, and the card's
 * own is set before every request (sd_cache_fill, sd_cache_write_out). The
 * flusher sends through a handle of its own, which leaves this one alone. */
static long long sd_cache_read_kept_next_locked( struct _reent *r, void *fd, struct sd_cache_file *file,
                                                 char *copy, size_t len, unsigned int *fills )
{
    struct sd_write_buffer *wb = sd_write_find( sd_write_buffers, fd );
    struct sd_cache_fill_ctx ctx = { r, fd };
    long long pos, got;

    if (sd_write_held( wb ))
    {
        pos = wb->pos;
        if ((got = sd_cache_read_kept_locked( &ctx, file, wb, pos, copy, len, fills )) >= 0)
            sd_write_seek( wb, pos + got );
        return got;
    }
    if ((pos = sd_cache_base->seek_r( r, fd, 0, SEEK_CUR )) < 0) return SD_CACHE_BYPASS;
    got = sd_cache_read_kept_locked( &ctx, file, wb, pos, copy, len, fills );
    sd_cache_base->seek_r( r, fd, (off_t)(got >= 0 ? pos + got : pos), SEEK_SET );
    return got;
}

static ssize_t sd_cache_read_file( struct _reent *r, void *fd, char *ptr, size_t len )
{
    struct sd_cache_fill_ctx ctx = { r, fd };
    unsigned long long card_before = sd_cache_thread_card;
    struct sd_cache_file *file;
    unsigned int fills = 0;
    long long got = SD_CACHE_BYPASS;
    char *copy;
    off_t pos;

    /* The bytes asked for may be held, in this file or another open of it, or
     * be what a truncation still owed throws away. */
    if (__atomic_load_n( &sd_write_buffers, __ATOMIC_RELAXED ) || __atomic_load_n( &sd_trunc_count, __ATOMIC_RELAXED ))
    {
        pthread_mutex_lock( &sd_cache_mutex );
        if ((file = sd_cache_find( sd_cache_files, fd )))
        {
            if (file->keep_whole && len && len < SD_CACHE_DIRECT && (copy = malloc( len )))
            {
                /* Copied out of the lock: the program's buffer may fault. */
                if ((got = sd_cache_read_kept_next_locked( r, fd, file, copy, len, &fills )) >= 0)
                {
                    file->card += sd_cache_thread_card - card_before;
                    pthread_mutex_unlock( &sd_cache_mutex );
                    memcpy( ptr, copy, (size_t)got );
                    free( copy );
                    if (!fills) __atomic_add_fetch( &wine_nx_sd_hits, 1, __ATOMIC_RELAXED );
                    return (ssize_t)got;
                }
                free( copy );
                fills = 0;
            }
            sd_cache_flush_path_locked( r, file->path );
        }
        else sd_cache_empty_locked( r, sd_write_find( sd_write_buffers, fd ) );
        pthread_mutex_unlock( &sd_cache_mutex );
    }
    if (!len || len >= SD_CACHE_DIRECT || !(copy = malloc( len )))
    {
        ssize_t direct = 0;
        size_t held = 0;

        /* What is held of it first, and the rest from the card. */
        pos = len ? sd_cache_base->seek_r( r, fd, 0, SEEK_CUR ) : -1;
        if (pos != -1 && (held = sd_ahead_serve( fd, pos, ptr, len )))
            sd_cache_base->seek_r( r, fd, pos + (off_t)held, SEEK_SET );
        if (pos != -1 && (held == len || sd_cache_at_end( fd, pos + (long long)held )))
            __atomic_add_fetch( &wine_nx_sd_hits, 1, __ATOMIC_RELAXED );
        else direct = sd_cache_base_read( r, fd, ptr + held, len - held );
        /* A failure after bytes that are there is the next read's to tell. */
        if (held) direct = direct < 0 ? (ssize_t)held : direct + (ssize_t)held;

        if (len && (size_t)direct != len) sd_cache_report_short_read( r, fd, direct, len );
        if (len)
        {
            pthread_mutex_lock( &sd_cache_mutex );
            sd_cache_account_locked( fd, len, card_before );
            if (pos != -1 && (file = sd_cache_find( sd_cache_files, fd ))) sd_ahead_saw_locked( file, pos, direct );
            pthread_mutex_unlock( &sd_cache_mutex );
        }
        return direct;
    }

    if (!sd_cache_off) sd_cache_resize();
    pthread_mutex_lock( &sd_cache_mutex );
    if (!sd_cache_off && (file = sd_cache_find( sd_cache_files, fd )) && file->cacheable &&
        (pos = sd_cache_base->seek_r( r, fd, 0, SEEK_CUR )) != -1 && (file = sd_ahead_wait_locked( file, pos, len )))
    {
        got = sd_cache_read( file, &sd_cache_pool, pos, copy, len, sd_cache_fill, &ctx, &fills );
        if (got != SD_CACHE_BYPASS)
        {
            file->asked += len;
            file->card += sd_cache_thread_card - card_before;
            sd_ahead_saw_locked( file, pos, got );
        }
        /* The file position ends after the bytes returned, as for a plain read. */
        sd_cache_base->seek_r( r, fd, got >= 0 ? pos + got : pos, SEEK_SET );
    }
    pthread_mutex_unlock( &sd_cache_mutex );

    if (got >= 0)
    {
        memcpy( ptr, copy, (size_t)got );
        if (!fills) __atomic_add_fetch( &wine_nx_sd_hits, 1, __ATOMIC_RELAXED );
    }
    free( copy );
    if (got == SD_CACHE_BYPASS)
    {
        ssize_t direct = sd_cache_base_read( r, fd, ptr, len );

        if ((size_t)direct != len) sd_cache_report_short_read( r, fd, direct, len );
        pthread_mutex_lock( &sd_cache_mutex );
        sd_cache_account_locked( fd, len, card_before );
        pthread_mutex_unlock( &sd_cache_mutex );
        return direct;
    }
    if ((size_t)got != len) sd_cache_report_short_read( r, fd, got, len );
    return (ssize_t)got;  /* -1 keeps the errno of the failed request */
}

/* A write makes what the cache holds for that path out of date. Every write on
 * the card comes through here, so caching a file a program opened for writing
 * is safe: it reads its own bytes back from the card. */
static ssize_t sd_cache_write_file( struct _reent *r, void *fd, const char *ptr, size_t len )
{
    struct sd_write_extent *copy = NULL;
    struct sd_write_buffer *wb;
    struct sd_cache_file *file;
    ssize_t ret;
    long long at = -1, landing = -1;
    int held = 0;

    /* Nothing to write is nothing to ask the card: F.E.A.R. does it often. */
    if (!len) return 0;
    /* A write large enough to go out on its own is queued as a copy, made
     * before the lock is taken: the program's buffer may fault. */
    if (sd_write_hold && len >= SD_WRITE_DIRECT && len <= SD_WRITE_QUEUE_ONE && sd_room_for( len ) &&
        __atomic_load_n( &sd_write_queued, __ATOMIC_RELAXED ) + len <= SD_WRITE_QUEUE_MAX)
        copy = sd_write_extent_copy( ptr, len );
    pthread_mutex_lock( &sd_cache_mutex );
    /* Bytes from before did not reach the card: the program hears of it here,
     * and what it writes again is taken. */
    if ((wb = sd_write_find( sd_write_buffers, fd )) && wb->error)
    {
        r->_errno = wb->error;
        wb->error = 0;
        pthread_mutex_unlock( &sd_cache_mutex );
        free( copy );
        return -1;
    }
    if ((file = sd_cache_find( sd_cache_files, fd )))
    {
        /* Open once, only this open can hold chunks of the path: one that
         * keeps every chunk takes the bytes into them, any other drops them. */
        if (file->shared) sd_cache_written( sd_cache_files, &sd_cache_pool, file->path );
        else if (file->keep_whole && !file->append && (landing = sd_cache_write_at( r, fd, wb )) != -1)
            sd_cache_wrote( file, &sd_cache_pool, landing, ptr, len );
        else sd_cache_drop( file, &sd_cache_pool );
        /* A write through a file opened only to read goes to the card, which
         * refuses it, instead of being held and said to be written, and so
         * does one that there may be no room for. */
        if (sd_write_hold && file->writable && !file->append && !file->shared && sd_room_for( len ))
        {
            off_t card = sd_write_held( wb ) ? 0 : sd_cache_base->seek_r( r, fd, 0, SEEK_CUR );

            if (card != -1)
            {
                size_t queued = sd_write_queued;

                at = sd_write_position( wb, card );
                if (wb && wb->len && (len >= SD_WRITE_DIRECT || at < wb->start || at > wb->start + (long long)wb->len ||
                                      at - wb->start + (long long)len > SD_WRITE_BUFFER_SIZE))
                    wine_nx_sd_flush_jump++;
                held = sd_write_take( &sd_write_buffers, fd, at, ptr, len, &copy, &sd_write_queued );
                /* The queue is full, or memory short: what is held goes out
                 * here, once what the flusher sends has landed, and the write
                 * is taken again. */
                if (held == SD_WRITE_SEND_FIRST)
                {
                    if (sd_cache_flush_locked( r, sd_write_find( sd_write_buffers, fd ) ))
                    {
                        /* Neither these bytes nor those held before are on
                         * the card, and the chunks may hold both. */
                        sd_cache_drop( file, &sd_cache_pool );
                        pthread_mutex_unlock( &sd_cache_mutex );
                        free( copy );
                        if (!r->_errno) r->_errno = EIO;
                        return -1;
                    }
                    queued = sd_write_queued;
                    if ((held = sd_write_take( &sd_write_buffers, fd, at, ptr, len, &copy, &sd_write_queued )) ==
                        SD_WRITE_SEND_FIRST)
                        held = 0;
                }
                if (held && sd_write_queued > queued) __atomic_add_fetch( &wine_nx_sd_writes_behind, 1, __ATOMIC_RELAXED );
            }
        }
    }
    /* What is held has to reach the card before these bytes do, which then go
     * where the program's position is, and so does a truncation the open owes. */
    wb = sd_write_find( sd_write_buffers, fd );
    if (!held && (sd_cache_flush_locked( r, wb ) || sd_trunc_send_locked( r, file )))
    {
        pthread_mutex_unlock( &sd_cache_mutex );
        free( copy );
        return -1;
    }
    if (!held) wb = sd_write_find( sd_write_buffers, fd );
    if (!held && wb && at != -1) sd_cache_base->seek_r( r, fd, at, SEEK_SET );
    if (!held) sd_stat_changed( file ? file->path : NULL );
    /* A file written a lot without the buffer says why, twice. */
    if (!held && file && (++file->direct_writes == 1000 || file->direct_writes == 20000))
    {
        char message[384];

        snprintf( message, sizeof(message), "[FS] %u writes straight to %s: last %u bytes%s%s%s",
                  file->direct_writes, file->path, (unsigned int)len, file->shared ? ", open more than once" : "",
                  file->append ? ", appending" : "", sd_write_hold ? "" : ", no buffer" );
        pthread_mutex_unlock( &sd_cache_mutex );
        wine_nx_runtime_trace( message );
    }
    else pthread_mutex_unlock( &sd_cache_mutex );
    free( copy );
    if (held)
    {
        __atomic_add_fetch( &wine_nx_sd_writes_held, 1, __ATOMIC_RELAXED );
        return (ssize_t)len;
    }
    ret = sd_cache_base_write( r, fd, ptr, len );
    pthread_mutex_lock( &sd_cache_mutex );
    /* A reader may have refilled the cache while the write was in flight. */
    if ((file = sd_cache_find( sd_cache_files, fd )))
    {
        if (file->shared) sd_cache_written( sd_cache_files, &sd_cache_pool, file->path );
        else if (landing != -1 && ret == (ssize_t)len) sd_cache_wrote( file, &sd_cache_pool, landing, ptr, len );
        else sd_cache_drop( file, &sd_cache_pool );
    }
    sd_stat_changed( file ? file->path : NULL );
    pthread_mutex_unlock( &sd_cache_mutex );
    return ret;
}

/* While bytes are held the file position is kept with them, and a seek from
 * the start or from where the file is only moves it: a save that goes back to
 * fill in a length stays in the buffer. From the end the size is the card's,
 * so what is held goes out first. */
static off_t sd_cache_seek( struct _reent *r, void *fd, off_t pos, int dir )
{
    struct sd_write_buffer *wb;

    pthread_mutex_lock( &sd_cache_mutex );
    wb = sd_write_find( sd_write_buffers, fd );
    if (sd_write_held( wb ))
    {
        long long to = dir == SEEK_SET ? (long long)pos : dir == SEEK_CUR ? wb->pos + (long long)pos : -1;

        if (dir == SEEK_SET || dir == SEEK_CUR)
        {
            if (to >= 0) sd_write_seek( wb, to );
            pthread_mutex_unlock( &sd_cache_mutex );
            if (to < 0)
            {
                r->_errno = EINVAL;
                return -1;
            }
            return (off_t)to;
        }
        wine_nx_sd_flush_end++;
        if (sd_cache_flush_locked( r, wb ))
        {
            pthread_mutex_unlock( &sd_cache_mutex );
            return -1;
        }
    }
    /* So does a truncation the open owes. */
    if (dir == SEEK_END && __atomic_load_n( &sd_trunc_count, __ATOMIC_RELAXED ) &&
        sd_trunc_send_locked( r, sd_cache_find( sd_cache_files, fd ) ))
    {
        pthread_mutex_unlock( &sd_cache_mutex );
        return -1;
    }
    pthread_mutex_unlock( &sd_cache_mutex );
    return sd_cache_base->seek_r( r, fd, pos, dir );
}

/* Adds what is held for path, from every open of it and a close parked, to
 * what a truncation one still owes leaves of it. Lock held. */
static void sd_cache_held_size_path_locked( const char *path, struct stat *st )
{
    const struct sd_write_buffer *wb;
    const struct sd_cache_file *file;
    const struct sd_parked *park;

    /* One the flusher is sending is owed until it lands. */
    if (__atomic_load_n( &sd_trunc_count, __ATOMIC_RELAXED ))
    {
        for (file = sd_cache_files; file; file = file->next)
            if (file->trunc_pending && sd_cache_same_path( file->path, path )) st->st_size = (off_t)file->trunc_len;
        for (wb = sd_write_buffers; wb; wb = wb->next)
            if (wb->trunc_flight && (file = sd_cache_find( sd_cache_files, wb->key )) &&
                sd_cache_same_path( file->path, path ))
                st->st_size = (off_t)wb->trunc_len;
        for (park = sd_parked; park; park = park->next)
            if ((__atomic_load_n( &park->trunc_pending, __ATOMIC_RELAXED ) || park->wb->trunc_flight) &&
                sd_cache_same_path( park->path, path ))
                st->st_size = (off_t)(park->wb->trunc_flight ? park->wb->trunc_len : park->trunc_len);
    }
    for (wb = sd_write_buffers; wb; wb = wb->next)
        if (sd_write_held( wb ) && (file = sd_cache_find( sd_cache_files, wb->key )) &&
            sd_cache_same_path( file->path, path ))
            sd_cache_held_size( st, wb );
    for (park = sd_parked; park; park = park->next)
        if (sd_cache_same_path( park->path, path )) sd_cache_held_size( st, park->wb );
}

/* pread() for a file the program has open on the card: size bytes from offset.
 * libnx keeps the position in its per-open data, beside the open file, and a
 * copy of the data reads the same file from a position of its own. So the
 * program's stays where it is, which every descriptor duplicated from its own
 * shares: a view of a file (horizon_mmap) read through one moved it, and the
 * program's next read went on behind the view. Nor do such reads wait for each
 * other. Small ones come from the chunks, as sd_cache_read_file's do. The
 * caller sees to it that the descriptor stays open. Returns the bytes read,
 * fewer than size only at the end of the file, -1 with errno set, or -2 when
 * fd is not a file on the card. */
ssize_t wine_nx_sd_read_open_file( int fd, void *buf, size_t size, long long offset )
{
    __handle *handle = sd_cache_base ? __get_handle( fd ) : NULL;
    unsigned long long card_before = sd_cache_thread_card;
    struct sd_cache_fill_ctx ctx = { _REENT, NULL };
    long long got = SD_CACHE_BYPASS;
    struct sd_cache_file *file;
    unsigned int fills = 0;
    char *copy = NULL;
    void *key;

    if (!handle || offset < 0 || devoptab_list[handle->device] != &sd_cache_device) return -2;
    if (!size) return 0;
    if (!(ctx.fd = malloc( sd_cache_base->structSize ))) return -2;
    key = handle->fileStruct;
    /* Copied out of the lock: the program's buffer may fault. */
    if (size < SD_CACHE_DIRECT && !sd_cache_off && (copy = malloc( size ))) sd_cache_resize();

    pthread_mutex_lock( &sd_cache_mutex );
    memcpy( ctx.fd, key, sd_cache_base->structSize );
    file = sd_cache_find( sd_cache_files, key );
    if (sd_write_buffers || __atomic_load_n( &sd_trunc_count, __ATOMIC_RELAXED ))
    {
        if (copy && file)
            got = sd_cache_read_kept_locked( &ctx, file, sd_write_find( sd_write_buffers, key ), offset,
                                             copy, size, &fills );
        if (got < 0)
        {
            fills = 0;
            if (file) sd_cache_flush_path_locked( ctx.r, file->path );
            else sd_cache_empty_locked( ctx.r, sd_write_find( sd_write_buffers, key ) );
            /* The lock may have been let go of. */
            file = sd_cache_find( sd_cache_files, key );
        }
    }
    if (got < 0 && copy && file && file->cacheable && !sd_cache_off &&
        (file = sd_ahead_wait_locked( file, offset, size )) &&
        (got = sd_cache_read( file, &sd_cache_pool, offset, copy, size, sd_cache_fill, &ctx, &fills )) != SD_CACHE_BYPASS)
    {
        file->asked += size;
        sd_ahead_saw_locked( file, offset, got );
    }
    if (file && got != SD_CACHE_BYPASS) file->card += sd_cache_thread_card - card_before;
    pthread_mutex_unlock( &sd_cache_mutex );

    if (got >= 0)
    {
        memcpy( buf, copy, (size_t)got );
        if (!fills) __atomic_add_fetch( &wine_nx_sd_hits, 1, __ATOMIC_RELAXED );
    }
    else if (got == SD_CACHE_BYPASS)
    {
        /* What is held of it first, and the rest from the card. */
        got = sd_ahead_serve( key, offset, buf, size );
        if ((size_t)got == size || sd_cache_at_end( key, offset + got ))
            __atomic_add_fetch( &wine_nx_sd_hits, 1, __ATOMIC_RELAXED );
        else if (sd_cache_base->seek_r( ctx.r, ctx.fd, (off_t)(offset + got), SEEK_SET ) == -1) got = -1;
        while (got >= 0 && (size_t)got < size && !sd_cache_at_end( key, offset + got ))
        {
            ssize_t ret = sd_cache_base_read( ctx.r, ctx.fd, (char *)buf + got, size - (size_t)got );

            if (ret <= 0)
            {
                if (ret < 0) got = -1;
                break;
            }
            /* Fewer than asked for is the end of the file, if that is where it
             * is: asking for more there takes the card five requests. */
            if ((size_t)(got += ret) < size && !sd_cache_at_end( key, offset + got ) &&
                (sd_cache_base->seek_r( ctx.r, ctx.fd, 0, SEEK_END ) <= (off_t)(offset + got) ||
                 sd_cache_base->seek_r( ctx.r, ctx.fd, (off_t)(offset + got), SEEK_SET ) == -1))
                break;
        }
        pthread_mutex_lock( &sd_cache_mutex );
        sd_cache_account_locked( key, size, card_before );
        if ((file = sd_cache_find( sd_cache_files, key ))) sd_ahead_saw_locked( file, offset, got );
        pthread_mutex_unlock( &sd_cache_mutex );
    }
    free( copy );
    free( ctx.fd );
    return (ssize_t)got;
}

/* Copies the first size bytes of a file the program has open on the card, which
 * will not open it a second time while it is open for writing, as above. The
 * caller sees to it that the descriptor stays open. Returns 0 when fd is not a
 * file on the card, is not open for reading, or has fewer bytes. */
int wine_nx_sd_copy_open_file( int fd, void *buf, size_t size )
{
    __handle *handle = sd_cache_base ? __get_handle( fd ) : NULL;
    struct _reent *r = _REENT;
    struct sd_write_buffer *wb;
    size_t done = 0;
    ssize_t ret;
    void *own;
    int cut;

    if (!handle || devoptab_list[handle->device] != &sd_cache_device ||
        !(own = malloc( sd_cache_base->structSize ))) return 0;
    pthread_mutex_lock( &sd_cache_mutex );
    /* What is held goes out, after what the flusher is sending, and the window
     * stays for the writer. */
    if ((wb = sd_write_settle_locked( sd_write_find( sd_write_buffers, handle->fileStruct )))) sd_cache_send_locked( r, wb );
    cut = !sd_trunc_send_locked( r, sd_cache_find( sd_cache_files, handle->fileStruct ) );
    memcpy( own, handle->fileStruct, sd_cache_base->structSize );
    pthread_mutex_unlock( &sd_cache_mutex );
    if (cut && sd_cache_base->seek_r( r, own, 0, SEEK_SET ) != -1)
        while (done < size && (ret = sd_cache_base_read( r, own, (char *)buf + done, size - done )) > 0) done += ret;
    free( own );
    return done == size;
}

/* A file opened only to read is what stat said of its path, which Wine asked
 * for just before it opened it: libnx answers fstat with four requests, the
 * size and a conversion for each of the three times. */
static int sd_cache_fstat( struct _reent *r, void *fd, struct stat *st )
{
    struct sd_write_buffer *wb;
    struct sd_cache_file *file;
    struct stat kept;
    int error;

    pthread_mutex_lock( &sd_cache_mutex );
    wb = sd_write_find( sd_write_buffers, fd );
    if ((file = sd_cache_find( sd_cache_files, fd )) && file->plain_read && !sd_cache_off &&
        sd_stat_lookup( &sd_stat_cache, file->path, &kept, &error ) && !error && S_ISREG( kept.st_mode ))
    {
        sd_cache_held_size_path_locked( file->path, &kept );
        pthread_mutex_unlock( &sd_cache_mutex );
        *st = kept;
        __atomic_add_fetch( &wine_nx_sd_fstat_hits, 1, __ATOMIC_RELAXED );
        return 0;
    }
    /* One that still owes its truncation, or whose flusher sends it, is what
     * it holds. Asked under the lock, so nothing else sends the truncation
     * and the flusher's cannot land while the card answers. */
    if (file && (file->trunc_pending || (wb && wb->trunc_flight)))
    {
        int ret = sd_cache_base->fstat_r( r, fd, st );

        if (!ret)
        {
            st->st_size = (off_t)(file->trunc_pending ? file->trunc_len : wb->trunc_len);
            sd_cache_held_size( st, wb );
        }
        pthread_mutex_unlock( &sd_cache_mutex );
        return ret;
    }
    pthread_mutex_unlock( &sd_cache_mutex );
    if (sd_cache_base->fstat_r( r, fd, st ) == -1) return -1;
    if (!__atomic_load_n( &sd_write_buffers, __ATOMIC_RELAXED )) return 0;
    pthread_mutex_lock( &sd_cache_mutex );
    sd_cache_held_size( st, sd_write_find( sd_write_buffers, fd ) );
    pthread_mutex_unlock( &sd_cache_mutex );
    return 0;
}

static int sd_cache_fsync( struct _reent *r, void *fd )
{
    if (sd_cache_flush_fd( r, fd )) return -1;
    return sd_cache_base->fsync_r( r, fd );
}

static void sd_cache_held_size_path( const char *path, struct stat *st )
{
    if (!__atomic_load_n( &sd_write_buffers, __ATOMIC_RELAXED ) && !__atomic_load_n( &sd_parked_count, __ATOMIC_RELAXED ) &&
        !__atomic_load_n( &sd_trunc_count, __ATOMIC_RELAXED ))
        return;
    pthread_mutex_lock( &sd_cache_mutex );
    sd_cache_held_size_path_locked( path, st );
    pthread_mutex_unlock( &sd_cache_mutex );
}

/* What stat says of a path a close is parked for, from the parked handle:
 * libnx's stat opens the file to read its size, which the card refuses with
 * EIO while another handle has it open for writing. The launcher found the
 * FEX module it had just unpacked missing that way, and called the download
 * invalid. One request, where a stat is five. 1 when it answered; 0 when no
 * close of the path is parked, once any being sent has gone. Called without
 * the lock. */
static int sd_parked_stat( struct _reent *r, const char *path, struct stat *st )
{
    struct sd_parked *park;
    int answered = 0, err = r->_errno;

    if (!__atomic_load_n( &sd_parked_count, __ATOMIC_RELAXED )) return 0;
    pthread_mutex_lock( &sd_cache_mutex );
    for (;;)
    {
        int waiting = 0;

        for (park = sd_parked; park; park = park->next)
        {
            if (!sd_cache_same_path( park->path, path )) continue;
            if (!park->busy) break;
            waiting = 1;
        }
        if (park || !waiting) break;
        pthread_cond_wait( &sd_parked_sent, &sd_cache_mutex );
    }
    if (!park)
    {
        pthread_mutex_unlock( &sd_cache_mutex );
        return 0;
    }
    /* Busy, it stays on the list with its handle open while the lock is let go. */
    park->busy = 1;
    pthread_mutex_unlock( &sd_cache_mutex );
    answered = !sd_cache_base->fstat_r( r, park->data, st );
    r->_errno = err;
    pthread_mutex_lock( &sd_cache_mutex );
    park->busy = 0;
    pthread_cond_broadcast( &sd_parked_sent );
    if (answered) sd_cache_held_size_path_locked( path, st );
    pthread_mutex_unlock( &sd_cache_mutex );
    /* Or it goes out, and the card is asked. */
    if (!answered) sd_parked_finish( r, path );
    return answered;
}

/* Every 500th path stat-ed is named: the card answers each with up to five
 * requests, and a program that asks about the same files again and again is
 * worth a cache of its own. */
static void sd_cache_count_stat( const char *path )
{
    unsigned int n = __atomic_add_fetch( &wine_nx_sd_stats, 1, __ATOMIC_RELAXED );
    char message[384];

    if (n % 500) return;
    snprintf( message, sizeof(message), "[FS] stat %u: %s", n, path );
    wine_nx_runtime_trace( message );
}

/* The name at the end of path has an ending, as those of files do. */
static int sd_name_has_ending( const char *path )
{
    const char *name = strrchr( path, '/' );

    return name && strchr( name + 1, '.' );
}

/* The last name with an ending the card was asked for was that of a file. */
static int sd_stat_found_file;

/* Lists a directory for sd_stat_cache.h, up to most names of it. Called without
 * the lock, and counted in sd_dirs_listing by the caller. */
static void sd_cache_list_dir( struct _reent *r, const char *path, unsigned int listing, unsigned int most )
{
    unsigned int *names = NULL, count = 0, seen = 0, hash;
    int err = r->_errno, all = 0;
    u64 start = armGetSystemTick();
    char name[NAME_MAX + 1];
    DIR_ITER iter = {0};
    struct stat st;

    if (sd_cache_base->diropen_r && sd_cache_base->dirnext_r && sd_cache_base->dirclose_r &&
        (names = malloc( most * sizeof(*names) )) && (iter.dirStruct = malloc( sd_cache_base->dirStateSize )))
    {
        r->_errno = 0;
        if (sd_cache_base->diropen_r( r, &iter, path ))
        {
            for (; seen < most && !sd_cache_base->dirnext_r( r, &iter, name, &st ); seen++)
                if ((hash = sd_dir_name_hash( name ))) names[count++] = hash;
            all = seen < most && r->_errno == ENOENT;  /* what libnx says at the end */
            sd_cache_base->dirclose_r( r, &iter );
        }
        else all = r->_errno == ENOENT;  /* nothing is in a directory that is not there, or is a file */
    }
    free( iter.dirStruct );
    r->_errno = err;
    if (!all)
    {
        free( names );
        names = NULL;
    }
    pthread_mutex_lock( &sd_cache_mutex );
    sd_dirs_listed++;
    sd_dirs_listed_ns += armTicksToNs( armGetSystemTick() - start );
    sd_dir_listed( &sd_stat_cache, path, listing, names, count );
    __atomic_store_n( &sd_dirs_listing, sd_dirs_listing - 1, __ATOMIC_RELAXED );
    pthread_cond_broadcast( &sd_kept_opened );
    pthread_mutex_unlock( &sd_cache_mutex );
}

/* A stat from the cache, or from the card and then kept. What held writes
 * will add is added either way. There are no links on the card, so stat and
 * lstat say the same. */
static int sd_cache_stat_path( struct _reent *r, const char *path, struct stat *st,
                               int (*base)( struct _reent *, const char *, struct stat * ) )
{
    unsigned int generation, listing = 0, most = 0;
    char parent[SD_DIR_PATH_MAX];
    int error, ret;

    pthread_mutex_lock( &sd_cache_mutex );
    if (sd_stat_lookup( &sd_stat_cache, path, st, &error ))
    {
        pthread_mutex_unlock( &sd_cache_mutex );
        __atomic_add_fetch( &wine_nx_sd_stat_hits, 1, __ATOMIC_RELAXED );
        if (error)
        {
            r->_errno = error;
            return -1;
        }
        sd_cache_held_size_path( path, st );
        return 0;
    }
    generation = sd_stat_generation;
    pthread_mutex_unlock( &sd_cache_mutex );

    /* Not the card for a file a parked close holds open (sd_parked_stat). A
     * relative path could name any of them, which go out first. */
    if (!sd_stat_cacheable( path )) sd_parked_finish( r, path );
    else if (sd_parked_stat( r, path, st )) return 0;
    sd_cache_count_stat( path );
    if (__atomic_load_n( &sd_stat_found_file, __ATOMIC_RELAXED ) && sd_name_has_ending( path ) &&
        sd_stat_by_opening( r, path, st, 1 ))
        __atomic_add_fetch( &sd_stats_opened, 1, __ATOMIC_RELAXED );
    else
    {
        error = (ret = base( r, path, st )) ? r->_errno : 0;
        pthread_mutex_lock( &sd_cache_mutex );
        /* Not if the card changed while it was asked. */
        if (generation == sd_stat_generation) sd_stat_store( &sd_stat_cache, path, st, error );
        if (error == ENOENT && sd_names_on && (listing = sd_dir_missed( &sd_stat_cache, path, parent, &most )))
        {
            __atomic_store_n( &sd_dirs_listing, sd_dirs_listing + 1, __ATOMIC_RELAXED );
            __atomic_store_n( &sd_openings, sd_openings + 1, __ATOMIC_RELAXED );
        }
        pthread_mutex_unlock( &sd_cache_mutex );
        if (sd_name_has_ending( path ))
            __atomic_store_n( &sd_stat_found_file, !ret && S_ISREG( st->st_mode ), __ATOMIC_RELAXED );
        if (listing) sd_cache_list_dir( r, parent, listing, most );
        if (ret) return -1;
    }
    sd_cache_held_size_path( path, st );
    return 0;
}

static int sd_cache_stat( struct _reent *r, const char *path, struct stat *st )
{
    return sd_cache_stat_path( r, path, st, sd_cache_base->stat_r );
}

static int sd_cache_lstat( struct _reent *r, const char *path, struct stat *st )
{
    return sd_cache_stat_path( r, path, st, sd_cache_base->lstat_r );
}

static int sd_cache_mkdir( struct _reent *r, const char *path, int mode )
{
    int ret = sd_cache_base->mkdir_r( r, path, mode );

    if (ret) sd_cache_name_error( r );
    pthread_mutex_lock( &sd_cache_mutex );
    sd_stat_changed( path );
    sd_dir_made( &sd_stat_cache, path );
    pthread_mutex_unlock( &sd_cache_mutex );
    return ret;
}

static int sd_cache_rmdir( struct _reent *r, const char *path )
{
    unsigned int openings = __atomic_load_n( &sd_openings, __ATOMIC_RELAXED );
    int ret;

    /* The card refuses a folder with a file in it open. */
    sd_parked_finish( r, NULL );
    sd_dirs_listed_wait();
    if ((ret = sd_cache_base->rmdir_r( r, path )) && sd_kept_again( r, NULL, openings ))
        ret = sd_cache_base->rmdir_r( r, path );

    pthread_mutex_lock( &sd_cache_mutex );
    sd_stat_changed( NULL );
    pthread_mutex_unlock( &sd_cache_mutex );
    return ret;
}

static DIR_ITER *sd_cache_diropen( struct _reent *r, DIR_ITER *dir, const char *path )
{
    sd_cache_flush_all( r );
    sd_parked_finish( r, NULL );
    pthread_mutex_lock( &sd_cache_mutex );
    sd_dir_forget( &sd_stat_cache, path );
    pthread_mutex_unlock( &sd_cache_mutex );
    return sd_cache_base->diropen_r( r, dir, path );
}

/* What a folder's listing said of the name this thread read from it last. The
 * card tells a file's size with its name, and readdir drops it. */
static __thread struct
{
    int known, dir;
    unsigned long long size;
} sd_listed;

static int sd_cache_dirnext( struct _reent *r, DIR_ITER *dir, char *name, struct stat *st )
{
    int ret;

    /* The device sets no size for a folder. */
    st->st_size = 0;
    ret = sd_cache_base->dirnext_r( r, dir, name, st );
    sd_listed.known = !ret;
    if (!ret)
    {
        sd_listed.dir = S_ISDIR( st->st_mode );
        sd_listed.size = st->st_size;
    }
    return ret;
}

/* Whether the last readdir of this thread read the card, and what of. Once:
 * the next one may be of another device. */
int wine_nx_sd_listed( unsigned int *dir, unsigned long long *size )
{
    if (!sd_listed.known || !__atomic_load_n( &sd_names_on, __ATOMIC_RELAXED )) return 0;
    sd_listed.known = 0;
    *dir = sd_listed.dir;
    *size = sd_listed.size;
    return 1;
}

/* A stat of a path from what its folder's listing said of it, without the
 * card: 1 with st as the device's own, but for a file's times, which only the
 * card knows, a file at a time. Looking a name up takes the card the longer
 * the more names its folder has: 11 ms each in Morrowind's Textures, of 4,856
 * files, and OpenMW lists them all at each start. A file whose stat is known
 * has its own times; any other the first day a FAT card can write down
 * (January 2, 1980, so that no time zone makes it earlier). 0 when the card is
 * to be asked: a file open for writing, or whose close is still on its way,
 * may have grown since. */
int wine_nx_sd_listed_stat( const char *path, unsigned int dir, unsigned long long size, struct stat *st )
{
    const struct sd_parked *park;
    int error, known;

    if (!sd_stat_cacheable( path )) return 0;
    pthread_mutex_lock( &sd_cache_mutex );
    known = !sd_cache_open_to_write_locked( path );
    for (park = sd_parked; known && park; park = park->next)
        if (sd_cache_same_path( park->path, path )) known = 0;
    if (known && (!sd_stat_lookup( &sd_stat_cache, path, st, &error ) || error))
    {
        memset( st, 0, sizeof(*st) );
        st->st_nlink = 1;
        if (dir) st->st_mode = S_IFDIR | S_IRWXU | S_IRWXG | S_IRWXO;
        else
        {
            st->st_mode = S_IFREG | S_IRUSR | S_IWUSR | S_IRGRP | S_IWGRP | S_IROTH | S_IWOTH;
            st->st_size = size;
            st->st_atime = st->st_mtime = st->st_ctime = 315619200;
        }
    }
    pthread_mutex_unlock( &sd_cache_mutex );
    if (known) __atomic_add_fetch( &sd_stats_listed, 1, __ATOMIC_RELAXED );
    return known;
}

static int sd_cache_rename( struct _reent *r, const char *old_name, const char *new_name )
{
    unsigned int openings = __atomic_load_n( &sd_openings, __ATOMIC_RELAXED );
    int ret;

    /* Every one: a folder renamed takes the files under it along. */
    sd_parked_finish( r, NULL );
    pthread_mutex_lock( &sd_cache_mutex );
    sd_cache_flush_path_locked( r, old_name );
    sd_cache_flush_path_locked( r, new_name );
    sd_cache_forget_path( sd_cache_files, &sd_cache_pool, old_name );
    sd_cache_forget_path( sd_cache_files, &sd_cache_pool, new_name );
    pthread_mutex_unlock( &sd_cache_mutex );
    /* Of a folder too, which takes the files under it along. */
    sd_kept_close( r, NULL );
    sd_dirs_listed_wait();
    if ((ret = sd_cache_base->rename_r( r, old_name, new_name )) && sd_kept_again( r, NULL, openings ))
        ret = sd_cache_base->rename_r( r, old_name, new_name );
    /* Everything under a directory renamed moves with it. */
    pthread_mutex_lock( &sd_cache_mutex );
    sd_stat_changed( NULL );
    pthread_mutex_unlock( &sd_cache_mutex );
    return ret;
}

static int sd_cache_unlink( struct _reent *r, const char *name )
{
    unsigned int openings = __atomic_load_n( &sd_openings, __ATOMIC_RELAXED );
    int ret;

    sd_parked_finish( r, name );
    pthread_mutex_lock( &sd_cache_mutex );
    sd_cache_flush_path_locked( r, name );
    sd_cache_forget_path( sd_cache_files, &sd_cache_pool, name );
    pthread_mutex_unlock( &sd_cache_mutex );
    sd_kept_close( r, name );
    if ((ret = sd_cache_base->unlink_r( r, name )) && sd_kept_again( r, name, openings ))
        ret = sd_cache_base->unlink_r( r, name );
    pthread_mutex_lock( &sd_cache_mutex );
    sd_stat_changed( name );
    pthread_mutex_unlock( &sd_cache_mutex );
    return ret;
}

static int sd_cache_ftruncate( struct _reent *r, void *fd, off_t len )
{
    struct sd_write_buffer *wb;
    struct sd_cache_file *file;
    long long from, to;
    int ret = 0, cut;

    pthread_mutex_lock( &sd_cache_mutex );
    /* Not while the flusher sends through the handle. */
    wb = sd_write_settle_locked( sd_write_find( sd_write_buffers, fd ) );
    if ((file = sd_cache_find( sd_cache_files, fd )) && sd_trunc_length_locked( r, file, wb, len ))
    {
        pthread_mutex_unlock( &sd_cache_mutex );
        return 0;
    }
    /* The truncation the open owes goes first: the new size keeps none of
     * what the file had. */
    if (sd_trunc_send_locked( r, file ))
    {
        pthread_mutex_unlock( &sd_cache_mutex );
        return -1;
    }
    /* What is held from the new end on goes with the truncation instead of
     * reaching the card first: Wine truncates a file it replaces right after
     * it opens it, which may have taken a parked close's window back. Under
     * the lock, so the flusher cannot send it after the truncation, and only
     * once the card has truncated, so a failure leaves the file as it was. */
    if ((cut = sd_write_span( wb, &from, &to ) && len >= 0 && (long long)len <= from))
    {
        long long pos = wb->pos;
        int err;

        if (!(ret = sd_cache_base_truncate( r, fd, len )))
        {
            err = r->_errno;
            sd_write_discard( wb, &sd_write_queued );
            sd_cache_base->seek_r( r, fd, pos, SEEK_SET );
            r->_errno = err;
        }
    }
    else if (sd_cache_flush_locked( r, wb ))
    {
        pthread_mutex_unlock( &sd_cache_mutex );
        return -1;
    }
    if (file) sd_cache_forget_path( sd_cache_files, &sd_cache_pool, file->path );
    sd_stat_changed( file ? file->path : NULL );
    pthread_mutex_unlock( &sd_cache_mutex );
    return cut ? ret : sd_cache_base_truncate( r, fd, len );
}

/* Replace the sdmc device in place: its index is the default device, which
 * paths without a device name rely on. Returns 0 when there is no sdmc. */
int wine_nx_sd_cache_install(void)
{
    int device = FindDevice( "sdmc:" );

    if (device < 0 || !devoptab_list[device] || sd_cache_base) return 0;
    sd_cache_base = devoptab_list[device];
    sd_cache_device = *sd_cache_base;
    sd_cache_device.open_r = sd_cache_open;
    sd_cache_device.close_r = sd_cache_close;
    sd_cache_device.read_r = sd_cache_read_file;
    if (sd_cache_base->write_r) sd_cache_device.write_r = sd_cache_write_file;
    /* Holding writes back needs every way of seeing a file to send them first. */
    if (sd_cache_base->write_r && sd_cache_base->seek_r && sd_cache_base->fstat_r && sd_cache_base->stat_r)
    {
        sd_write_hold = 1;
        sd_cache_device.seek_r = sd_cache_seek;
        sd_cache_device.fstat_r = sd_cache_fstat;
        sd_cache_device.stat_r = sd_cache_stat;
        if (sd_cache_base->lstat_r) sd_cache_device.lstat_r = sd_cache_lstat;
        if (sd_cache_base->fsync_r) sd_cache_device.fsync_r = sd_cache_fsync;
        if (sd_cache_base->diropen_r) sd_cache_device.diropen_r = sd_cache_diropen;
        if (sd_cache_base->diropen_r && sd_cache_base->dirnext_r) sd_cache_device.dirnext_r = sd_cache_dirnext;
        /* A stat kept is only right while every change on the card is seen. */
        if (sd_cache_base->mkdir_r) sd_cache_device.mkdir_r = sd_cache_mkdir;
        if (sd_cache_base->rmdir_r) sd_cache_device.rmdir_r = sd_cache_rmdir;
    }
    /* Keeping handles needs every change to the card seen (sd_stat_changed),
     * and the per-open data to fit a slot. */
    sd_kept_on = sd_write_hold && sd_cache_base->close_r && sd_cache_base->structSize > 0 &&
                 sd_cache_base->structSize <= SD_KEPT_BYTES;
    if (sd_cache_base->rename_r) sd_cache_device.rename_r = sd_cache_rename;
    if (sd_cache_base->unlink_r) sd_cache_device.unlink_r = sd_cache_unlink;
    if (sd_cache_base->ftruncate_r) sd_cache_device.ftruncate_r = sd_cache_ftruncate;
    devoptab_list[device] = &sd_cache_device;
    return 1;
}
