/*
 * What the program will ask a file on the SD card for next, so that a thread
 * can bring it before the program does (sd_cache.c).
 *
 * A request costs the card 0.85 ms and another for each 65 KB, and until now
 * the program waited for all of it, one request after the other: 16 to 25% of
 * the time of Doom 3's main thread while a level loads, which reads 64 KB of an
 * archive, unpacks them, and reads the next. The card can bring those while the
 * first are unpacked.
 *
 * A file read in order is taken to be read on in order. Nothing is read ahead
 * until two reads and SD_AHEAD_START bytes followed one another, or the first
 * read was at the start of the file, and then about as much as was read in
 * order so far, so what is brought for nothing stays in proportion to what was
 * brought for something. A file in a zip archive (Doom 3, Prey and Quake 4's
 * pk4, Quake III and Call of Duty's pk3 and iwd) says itself what comes: the
 * header the program reads first holds its size, and all of it is read next,
 * and nothing behind it, unless the program reads one archived file after the
 * other.
 *
 * What was read ahead is put on the chunks' shelf (sd_cache_shelf_add), where
 * small reads find it as they find what an earlier open of the file left, and
 * large ones take it from (sd_ahead_take). They went to the card before, past
 * every chunk; now they take what is held first, also when a small read
 * brought it: the header of an archived file brings the 128 KB behind it too.
 *
 * The caller locks around these functions.
 */
#ifndef WINE_NX_SD_READ_AHEAD_H
#define WINE_NX_SD_READ_AHEAD_H

#include "sd_read_cache.h"

#define SD_AHEAD_START   (32 * 1024)        /* read in order before anything is read ahead */
#define SD_AHEAD_GAP     (32 * 1024)        /* skipped by the program, and still in order */
#define SD_AHEAD_MIN     (128 * 1024)       /* the least worth a request of its own */
#define SD_AHEAD_ENTRY   (512 * 1024)       /* at once of a file in an archive, whose header says it comes */
#define SD_AHEAD_MAX     (1024 * 1024)      /* kept ahead of a program that reads a little at a time, */
#define SD_AHEAD_MOST    (4 * 1024 * 1024)  /* and of one that reads a lot */
#define SD_AHEAD_STEP    (256 * 1024)       /* one request: 4.2 ms, that another file's reader may have to wait */
#define SD_AHEAD_STEP_MAX (512 * 1024)      /* for a program whose own are as large */
#define SD_AHEAD_PAGE    4096               /* what the C library reads for a FILE at a time */
#define SD_AHEAD_HEADER  30                 /* bytes of a local header in a zip archive, before the name */

/* Where a file in a zip archive ends whose local header is at offset and whose
 * first len bytes are at head, or 0 when that is no such header or does not say. */
static inline long long sd_ahead_entry_end( const char *head, size_t len, long long offset )
{
    const unsigned char *b = (const unsigned char *)head;
    unsigned int size;

    if (len < SD_AHEAD_HEADER || b[0] != 'P' || b[1] != 'K' || b[2] != 3 || b[3] != 4) return 0;
    if (b[6] & 8) return 0;  /* the size follows the data */
    size = b[18] | (unsigned int)b[19] << 8 | (unsigned int)b[20] << 16 | (unsigned int)b[21] << 24;
    if (!size || size == 0xffffffffu) return 0;
    return offset + SD_AHEAD_HEADER + (b[26] | b[27] << 8) + (b[28] | b[29] << 8) + (long long)size;
}

/* The way through the file that a read at offset goes on with: from where its
 * last read ended, a little after that, or a little before. NULL for none. */
static inline struct sd_ahead *sd_ahead_way( struct sd_cache_file *file, long long offset )
{
    struct sd_ahead *best = NULL;
    long long off, nearest = 0;
    unsigned int i;

    for (i = 0; i < SD_AHEAD_WAYS; i++)
    {
        struct sd_ahead *way = &file->ahead[i];

        off = offset - way->at;
        if (!way->reads || off > SD_AHEAD_GAP || off < -SD_CACHE_CHUNK) continue;
        if (off < 0) off = SD_AHEAD_GAP - off;  /* one it comes after goes first */
        if (best && off >= nearest) continue;
        best = way;
        nearest = off;
    }
    return best;
}

/* Where reading ahead for way stops: at the end of the archived file it is in,
 * or of the file; 0 when neither is known. The C library reads an archive a
 * page at a time and goes past the end of an archived file with the last. */
static inline long long sd_ahead_last( const struct sd_cache_file *file, const struct sd_ahead *way )
{
    long long last = 0;

    if (way->end && way->through < 2) last = (way->end + 2 * SD_AHEAD_PAGE - 1) & ~(SD_AHEAD_PAGE - 1ll);
    if (file->size_known && (!last || last > file->size)) last = file->size;
    return last;
}

/* The program read got bytes at offset. Returns the way of the file that goes
 * with it when there is something to read ahead for it, or NULL. */
static inline struct sd_ahead *sd_ahead_note( struct sd_cache_file *file, long long offset, size_t got )
{
    long long to = offset + (long long)got, end = 0, window, most, last;
    struct sd_ahead *way;
    unsigned int i;

    if (offset < 0 || !got) return NULL;
    file->read_at = to;
    if (!(way = sd_ahead_way( file, offset )))
    {
        /* A new one, in place of the one not read on for longest. */
        way = &file->ahead[0];
        for (i = 1; i < SD_AHEAD_WAYS; i++) if (file->ahead[i].used < way->used) way = &file->ahead[i];
        memset( way, 0, sizeof(*way) );
        way->at = way->next = offset;
        if (!offset) way->reads = 1;  /* a file read from its start is likely read whole */
    }
    /* A small read left a chunk with what comes behind it: the header can be
     * read there even when the program reads it a few bytes at a time. */
    for (i = 0; i < SD_CACHE_LINES && !end; i++)
    {
        const struct sd_cache_line *line = &file->lines[i];

        if (line->data && line->start >= 0 && offset >= line->start && offset < line->start + (long long)line->len)
            end = sd_ahead_entry_end( line->data + (offset - line->start),
                                      line->len - (size_t)(offset - line->start), offset );
    }
    if (end)
    {
        if (way->end && offset >= way->end && offset - way->end <= SD_AHEAD_GAP) way->through++;
        else
        {
            way->through = way->reads = 0;
            way->run = 0;
            way->at = way->next = offset;
        }
        way->end = end;
    }
    way->used = ++file->ahead_reads;
    way->size = got > SD_AHEAD_MOST ? SD_AHEAD_MOST : (unsigned int)got;
    if (to > way->at)
    {
        way->reads++;
        way->run += to - way->at;
        way->at = to;
    }
    if (way->next < way->at) way->next = way->at;
    /* Read on past the archived file, the program is not after that alone. */
    if (way->end && way->at > way->end + SD_CACHE_CHUNK) way->end = way->through = 0;
    way->want = 0;
    if (way->end && way->through < 2)
    {
        if (way->at >= way->end) return NULL;
    }
    else if (way->reads < 2 || way->run < SD_AHEAD_START) return NULL;

    most = 2 * (long long)way->size;
    if (most < SD_AHEAD_MAX) most = SD_AHEAD_MAX;
    if (most > SD_AHEAD_MOST) most = SD_AHEAD_MOST;
    window = way->run > SD_AHEAD_MIN ? way->run : SD_AHEAD_MIN;
    if (way->end && way->through < 2 && window < SD_AHEAD_ENTRY) window = SD_AHEAD_ENTRY;
    if (window > most) window = most;
    way->want = way->at + window;
    if ((last = sd_ahead_last( file, way )) && way->want > last) way->want = last;
    return way->next < way->want ? way : NULL;
}

/* The program reads size bytes at offset from the card itself: they are not
 * to be read ahead at the same time. */
static inline void sd_ahead_claim( struct sd_cache_file *file, long long offset, size_t size )
{
    struct sd_ahead *way = sd_ahead_way( file, offset );

    if (way && way->next < offset + (long long)size) way->next = offset + (long long)size;
}

/* The line of file that holds offset, or the shelved one of its path. */
static inline const struct sd_cache_line *sd_ahead_held( const struct sd_cache_file *file,
                                                         struct sd_cache_pool *pool, long long offset )
{
    struct sd_cache_shelved *slot;
    unsigned int i;

    for (i = 0; i < SD_CACHE_LINES; i++)
    {
        const struct sd_cache_line *line = &file->lines[i];

        if (line->data && line->start >= 0 && offset >= line->start && offset < line->start + (long long)line->len)
            return line;
    }
    if (!pool->shelf || !(slot = sd_cache_shelf_find( pool, file->path, offset ))) return NULL;
    return &slot->line;
}

/* The first of size bytes from offset on that no line holds, or where they end. */
static inline long long sd_ahead_missing( const struct sd_cache_file *file, struct sd_cache_pool *pool,
                                          long long offset, size_t size )
{
    long long end = offset + (long long)size;
    const struct sd_cache_line *line;

    while (offset < end && (line = sd_ahead_held( file, pool, offset ))) offset = line->start + (long long)line->len;
    return offset < end ? offset : end;
}

/* What to ask the card for next for way: bytes from *from on, their number
 * returned, or 0 for nothing now. *lead says how far that is ahead of the
 * program. A request waits until it can be a whole step, as two small ones
 * cost the card more than one, unless the program is close or no more follows. */
static inline size_t sd_ahead_plan( const struct sd_cache_file *file, struct sd_cache_pool *pool,
                                    struct sd_ahead *way, long long *from, long long *lead )
{
    long long step = way->size >= SD_AHEAD_STEP ? SD_AHEAD_STEP_MAX : SD_AHEAD_STEP;
    long long low = 2 * (long long)way->size > SD_AHEAD_MIN ? 2 * (long long)way->size : SD_AHEAD_MIN;
    long long last = sd_ahead_last( file, way ), to;
    const struct sd_cache_line *line;

    if (last && way->want > last) way->want = last;
    for (;;)
    {
        if (way->next >= way->want) return 0;
        *lead = way->next - way->at;
        to = way->next + step;
        if (to > way->want)
        {
            to = way->want;
            if (!last || to < last)
            {
                if (*lead >= low) return 0;
                if (to < way->next + SD_AHEAD_MIN) to = way->next + SD_AHEAD_MIN;
                if (last && to > last) to = last;
            }
        }
        if (!(line = sd_ahead_held( file, pool, way->next ))) break;
        way->next = line->start + (long long)line->len;
    }
    *from = way->next & ~(SD_AHEAD_PAGE - 1ll);
    return (size_t)(sd_cache_until_held( file, pool, way->next, to ) - *from);
}

/* Copies what one line holds from offset on to buf, size bytes at most, for a
 * large read. Those went past the chunks before there was a thread to read
 * ahead, so a line it brought goes with its last byte; else a few archives read
 * through would take the place of all that small reads come back to. Returns
 * the bytes copied, 0 when no line holds offset. */
static inline size_t sd_ahead_take( struct sd_cache_file *file, struct sd_cache_pool *pool, long long offset,
                                    char *buf, size_t size )
{
    struct sd_cache_shelved *slot = NULL;
    struct sd_cache_line *line;
    size_t skip, count;

    if (!(line = sd_cache_line_for( file, offset )))
    {
        if (!pool->shelf || !(slot = sd_cache_shelf_find( pool, file->path, offset ))) return 0;
        line = &slot->line;
    }
    skip = (size_t)(offset - line->start);
    count = line->len - skip;
    if (count > size) count = size;
    memcpy( buf, line->data + skip, count );
    sd_cache_line_used( pool, line, SD_AHEAD_PASSING );
    if (line->ahead && skip + count == line->len)
    {
        if (slot) sd_cache_shelf_drop( pool, slot );
        else sd_cache_line_free( line, pool );
    }
    return count;
}

#endif
