/* Copyright 2026 Wine-NX contributors. LGPL-2.1-or-later. */
/*
 * Writes held back from the SD card. Every write to the card is a request to
 * the FS service, which runs on the system core; a game that saves the way
 * LithTech games do, a value at a time, sends tens of thousands of them.
 * F.E.A.R.'s checkpoint at the start of a level is 262 KB, and writing it kept
 * the game's own cores idle while the system core sat at half its time.
 *
 * A window of the file, up to 1 MB, is kept here with the bytes the program
 * wrote into it and the file position it sees. Writes inside the window or
 * right after it stay here, and so does a seek, so a save that goes back to
 * fill in a length and carries on after it never reaches the card on its own:
 * LithTech's does, every few values. Sending the window out writes only the
 * part written since the last time and keeps the window, so the runtime's
 * periodic flush does not cut a save in two and send every length that falls
 * before the cut on its own. The caller drops the window before anything that
 * reads the file or moves its position on the card: a read, a seek from the
 * end, ftruncate or fsync, and opening, renaming or deleting it. Closing it
 * sends the window, or hands it on to be sent later (sd_write_detach).
 * It only holds writes for a file open once and not for appending (sd_cache.c).
 *
 * A write the window cannot take does not send it out either: what the window
 * holds goes to a queue behind it, and so does a write of SD_WRITE_DIRECT or
 * more, copied. The runtime's flusher sends the queue without the caller's
 * lock (sd_write_board, sd_write_landed), so the program's thread does not
 * wait for the card. Doom 3's first quicksave wrote 31 requests on the game's
 * thread and held the lock the flusher wanted, 3.2 s of it stopped in a few
 * seconds of play. Bytes reach the card in the order they were written: the
 * queue oldest first, then the window.
 *
 * Pure logic, so tests/sd_write_buffer.c can drive it on the host.
 */
#ifndef WINE_NX_SD_WRITE_BUFFER_H
#define WINE_NX_SD_WRITE_BUFFER_H

#include <stdlib.h>
#include <string.h>

#define SD_WRITE_BUFFER_SIZE (1024 * 1024)
/* A write this large is worth a request of its own, and goes to the queue. */
#define SD_WRITE_DIRECT      (64 * 1024)
/* A larger write goes straight out, as does one that would take what every
 * queue holds past SD_WRITE_QUEUE_MAX: the caller sends what is held first. */
#define SD_WRITE_QUEUE_ONE   (8 * 1024 * 1024)
#define SD_WRITE_QUEUE_MAX   (32 * 1024 * 1024)

/* sd_write_take: the caller sends what is held for the file, then asks again. */
#define SD_WRITE_SEND_FIRST  2

/* Bytes on their way to the card, behind the window. */
struct sd_write_extent
{
    long long offset;        /* where in the file they go */
    size_t len;
    const char *data;
    void *block;             /* a window's buffer data lies in, freed with it; NULL when data follows this */
    size_t cost;             /* the memory it holds, against SD_WRITE_QUEUE_MAX */
    struct sd_write_extent *next;
};

struct sd_write_buffer
{
    void *key;               /* libnx's per-open file data */
    long long start;         /* where in the file data[0] goes */
    size_t len;              /* bytes in the window, 0 for none */
    size_t dirty_from;       /* the part not on the card yet, */
    size_t dirty_to;         /* from data + dirty_from to data + dirty_to */
    long long pos;           /* the file position the program sees, while sd_write_held */
    char *data;              /* SD_WRITE_BUFFER_SIZE bytes, NULL while there is no window and none was needed */
    struct sd_write_extent *queue;   /* written before the window's dirty part, oldest first */
    struct sd_write_extent *flight;  /* taken off the queue by a thread sending them */
    int busy;                /* that thread is sending them, without the caller's lock */
    /* sd_cache.c's: the truncation the file's open owed goes with flight, and
     * the length that follows it, the parked close the buffer went to while
     * busy, the flusher's last round. */
    int trunc_flight;
    long long trunc_len;
    void *parked;
    unsigned int round;
    int error;               /* why the card refused bytes the program was told were written: for its next call */
    struct sd_write_buffer *next;
};

/* Writes size bytes at offset in the file under key. The bytes written, or -1. */
typedef long long (*sd_write_out_fn)( void *ctx, void *key, long long offset, const char *buf, size_t size );

static inline struct sd_write_buffer *sd_write_find( struct sd_write_buffer *list, void *key )
{
    for (; list; list = list->next) if (list->key == key) return list;
    return NULL;
}

static inline int sd_write_dirty( const struct sd_write_buffer *wb )
{
    return wb && wb->dirty_to > wb->dirty_from;
}

/* Something is held for the file, in the window, queued or being sent: the
 * position the program sees is kept here, and the card's means nothing. */
static inline int sd_write_held( const struct sd_write_buffer *wb )
{
    return wb && (wb->len || wb->queue || wb->busy);
}

/* Where the next plain write to the file lands: the position kept here while
 * something is held, or where the card says the file position is. */
static inline long long sd_write_position( const struct sd_write_buffer *wb, long long card_position )
{
    return sd_write_held( wb ) ? wb->pos : card_position;
}

/* A seek while something is held moves only the position kept here. */
static inline void sd_write_seek( struct sd_write_buffer *wb, long long pos )
{
    wb->pos = pos;
}

/* Where what is held starts and ends, the window's clean part too. 0 when
 * nothing is. */
static inline int sd_write_span( const struct sd_write_buffer *wb, long long *from, long long *to )
{
    const struct sd_write_extent *lists[2], *e;
    unsigned int i;
    int any = 0;

    if (!wb) return 0;
    if (wb->len)
    {
        *from = wb->start;
        *to = wb->start + (long long)wb->len;
        any = 1;
    }
    lists[0] = wb->queue;
    lists[1] = wb->flight;
    for (i = 0; i < 2; i++)
        for (e = lists[i]; e; e = e->next)
        {
            if (!any || e->offset < *from) *from = e->offset;
            if (!any || e->offset + (long long)e->len > *to) *to = e->offset + (long long)e->len;
            any = 1;
        }
    return any;
}

/* A copy of a large write, made before the caller takes its lock: the
 * program's buffer may fault. NULL without memory. */
static inline struct sd_write_extent *sd_write_extent_copy( const char *ptr, size_t len )
{
    struct sd_write_extent *e = malloc( sizeof(*e) + len );

    if (!e) return NULL;
    memcpy( (char *)(e + 1), ptr, len );
    e->offset = 0;
    e->len = len;
    e->data = (const char *)(e + 1);
    e->block = NULL;
    e->cost = len;
    e->next = NULL;
    return e;
}

/* Frees extents that were counted in *queued. */
static inline void sd_write_extents_free( struct sd_write_extent *e, size_t *queued )
{
    while (e)
    {
        struct sd_write_extent *next = e->next;

        *queued -= e->cost;
        free( e->block );
        free( e );
        e = next;
    }
}

static inline void sd_write_queue_add( struct sd_write_buffer *wb, struct sd_write_extent *e, size_t *queued )
{
    struct sd_write_extent **tail = &wb->queue;

    while (*tail) tail = &(*tail)->next;
    e->next = NULL;
    *tail = e;
    *queued += e->cost;
}

/* Forgets the window, once what it held is on the card or queued. */
static inline void sd_write_drop( struct sd_write_buffer *wb )
{
    if (!wb) return;
    wb->len = 0;
    wb->dirty_from = wb->dirty_to = 0;
}

/* Puts the window's dirty part at the end of the queue: the window stays
 * (keep, for the flusher) or goes. A window that goes takes its buffer along
 * when most of it is dirty, and has a new one when a write needs it. One that
 * stays is copied: a later dirty part can take in bytes from before, between
 * two writes, which have to be the file's. 0 when memory cannot be had or the
 * queues would go past limit (0 for none); nothing changed then. */
static inline int sd_write_queue_window( struct sd_write_buffer *wb, size_t *queued, size_t limit, int keep )
{
    size_t n = wb->dirty_to - wb->dirty_from;
    struct sd_write_extent *e;

    if (!sd_write_dirty( wb ))
    {
        if (!keep) sd_write_drop( wb );
        return 1;
    }
    if (!keep && n > SD_WRITE_BUFFER_SIZE / 4)
    {
        if (limit && *queued + SD_WRITE_BUFFER_SIZE > limit) return 0;
        if (!(e = malloc( sizeof(*e) ))) return 0;
        e->block = wb->data;
        e->data = wb->data + wb->dirty_from;
        e->cost = SD_WRITE_BUFFER_SIZE;
        wb->data = NULL;
    }
    else
    {
        if (limit && *queued + n > limit) return 0;
        if (!(e = malloc( sizeof(*e) + n ))) return 0;
        memcpy( (char *)(e + 1), wb->data + wb->dirty_from, n );
        e->block = NULL;
        e->data = (const char *)(e + 1);
        e->cost = n;
    }
    e->offset = wb->start + (long long)wb->dirty_from;
    e->len = n;
    sd_write_queue_add( wb, e, queued );
    wb->dirty_from = wb->dirty_to = 0;
    if (!keep) wb->len = 0;
    return 1;
}

/* Writes extents out in order under key. 0, or -1 when the card took less
 * than all of them: the rest is not sent. */
static inline int sd_write_send( const struct sd_write_extent *e, void *key, sd_write_out_fn out, void *ctx )
{
    for (; e; e = e->next)
    {
        size_t done;

        for (done = 0; done < e->len;)
        {
            long long ret = out( ctx, key, e->offset + (long long)done, e->data + done, e->len - done );

            if (ret <= 0) return -1;
            done += (size_t)ret;
        }
    }
    return 0;
}

/* Sends the queue and what was written into the window since the last time,
 * and keeps the window. Not while busy. 0, or -1 when the card took less
 * than all of it: what was not written is dropped, as a later write cannot
 * make up for it and the program is told at the call that sent it out. */
static inline int sd_write_flush( struct sd_write_buffer *wb, sd_write_out_fn out, void *ctx, size_t *queued )
{
    size_t done;

    if (!wb) return 0;
    if (wb->queue)
    {
        int failed = sd_write_send( wb->queue, wb->key, out, ctx );

        sd_write_extents_free( wb->queue, queued );
        wb->queue = NULL;
        if (failed)
        {
            wb->dirty_from = wb->dirty_to = 0;
            return -1;
        }
    }
    if (!sd_write_dirty( wb )) return 0;
    for (done = wb->dirty_from; done < wb->dirty_to;)
    {
        long long ret = out( ctx, wb->key, wb->start + (long long)done, wb->data + done, wb->dirty_to - done );

        if (ret <= 0)
        {
            wb->dirty_from = wb->dirty_to = 0;
            return -1;
        }
        done += (size_t)ret;
    }
    wb->dirty_from = wb->dirty_to = 0;
    return 0;
}

/* Drops everything held, the queue too: what a truncation throws away. Not
 * while busy. */
static inline void sd_write_discard( struct sd_write_buffer *wb, size_t *queued )
{
    if (!wb) return;
    sd_write_extents_free( wb->queue, queued );
    wb->queue = NULL;
    sd_write_drop( wb );
}

/* Takes the queue for the caller to send without its lock: busy until
 * sd_write_landed. The caller puts the window's dirty part at its end first
 * (sd_write_queue_window, keep). */
static inline struct sd_write_extent *sd_write_board( struct sd_write_buffer *wb )
{
    wb->flight = wb->queue;
    wb->queue = NULL;
    wb->busy = 1;
    return wb->flight;
}

/* What sd_write_board took is on the card, or failed. */
static inline void sd_write_landed( struct sd_write_buffer *wb, size_t *queued )
{
    sd_write_extents_free( wb->flight, queued );
    wb->flight = NULL;
    wb->busy = 0;
}

static inline struct sd_write_buffer *sd_write_new( struct sd_write_buffer **list, void *key )
{
    struct sd_write_buffer *wb = calloc( 1, sizeof(*wb) );

    if (!wb) return NULL;
    wb->key = key;
    wb->next = *list;
    *list = wb;
    return wb;
}

/* Takes a write of len bytes at pos, the file's position, for the file under
 * key. Returns 1 when it is held: in the window, or for one of
 * SD_WRITE_DIRECT or more, *copy (made with sd_write_extent_copy, which goes
 * to NULL) in the queue. 0 when the caller has to write it itself at pos,
 * with nothing held for the file. SD_WRITE_SEND_FIRST when it would go
 * straight out but something is held, or the window cannot be queued: the
 * caller sends what is held and asks again. queued is what every queue
 * holds; NULL lets nothing be queued. */
static inline int sd_write_take( struct sd_write_buffer **list, void *key, long long pos, const char *ptr,
                                 size_t len, struct sd_write_extent **copy, size_t *queued )
{
    struct sd_write_buffer *wb = sd_write_find( *list, key );
    size_t at, end;

    if (!len) return 0;
    /* A write the window cannot take puts what it holds in the queue. */
    if (wb && wb->len &&
        (len >= SD_WRITE_DIRECT || pos < wb->start || pos > wb->start + (long long)wb->len ||
         pos - wb->start + (long long)len > SD_WRITE_BUFFER_SIZE))
    {
        if (!sd_write_dirty( wb )) sd_write_drop( wb );
        else if (!queued || !sd_write_queue_window( wb, queued, SD_WRITE_QUEUE_MAX, 0 )) return SD_WRITE_SEND_FIRST;
    }
    if (len >= SD_WRITE_DIRECT)
    {
        if (!queued || !copy || !*copy || (*copy)->len != len || *queued + (*copy)->cost > SD_WRITE_QUEUE_MAX)
            return sd_write_held( wb ) ? SD_WRITE_SEND_FIRST : 0;
        if (!wb && !(wb = sd_write_new( list, key ))) return 0;
        (*copy)->offset = pos;
        sd_write_queue_add( wb, *copy, queued );
        *copy = NULL;
        wb->pos = pos + (long long)len;
        return 1;
    }

    if (!wb && !(wb = sd_write_new( list, key ))) return 0;
    /* Without memory the write goes out as it always did, after what is held. */
    if (!wb->data && !(wb->data = malloc( SD_WRITE_BUFFER_SIZE ))) return sd_write_held( wb ) ? SD_WRITE_SEND_FIRST : 0;
    if (!wb->len) wb->start = pos;
    at = (size_t)(pos - wb->start);
    end = at + len;
    memcpy( wb->data + at, ptr, len );
    if (end > wb->len) wb->len = end;
    if (!sd_write_dirty( wb ))
    {
        wb->dirty_from = at;
        wb->dirty_to = end;
    }
    else
    {
        if (at < wb->dirty_from) wb->dirty_from = at;
        if (end > wb->dirty_to) wb->dirty_to = end;
    }
    wb->pos = pos + (long long)len;
    return 1;
}

/* Takes the buffer of key off the list without freeing it, for its bytes to
 * be sent later under another key (a close sd_cache.c sends later). */
static inline struct sd_write_buffer *sd_write_detach( struct sd_write_buffer **list, void *key )
{
    struct sd_write_buffer **prev, *wb;

    for (prev = list; (wb = *prev); prev = &wb->next)
    {
        if (wb->key != key) continue;
        *prev = wb->next;
        wb->next = NULL;
        return wb;
    }
    return NULL;
}

/* Frees a buffer off the list, and what it holds: sent first, or thrown away.
 * Not while busy. */
static inline void sd_write_free( struct sd_write_buffer *wb, size_t *queued )
{
    if (!wb) return;
    sd_write_extents_free( wb->queue, queued );
    free( wb->data );
    free( wb );
}

/* Frees the buffer of a file being closed; what it held has to be sent first. */
static inline void sd_write_forget( struct sd_write_buffer **list, void *key, size_t *queued )
{
    sd_write_free( sd_write_detach( list, key ), queued );
}

#endif
