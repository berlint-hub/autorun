/* What a program writes to its view of a file, and only that, goes back to it.
 * Copyright 2026 Wine-NX contributors. LGPL-2.1-or-later.
 *
 * Horizon maps no files. A view is a copy of the file's bytes, read when it is
 * made, so what the program writes there has to be written to the file when the
 * view goes, when the program asks for it (FlushViewOfFile), and when it ends
 * with the view still there. Only what it changed: a program that maps an
 * archive for writing and then only reads it leaves the file alone, and what
 * something else wrote to the file meanwhile is not written over with what the
 * view was made from. And nothing behind the end of the file: a view is whole
 * pages, and written back whole it left zeros behind every file whose length
 * is not a multiple of a page's.
 *
 * Each page is known by a sum of what the file has of it. The caller locks. */
#ifndef WINE_HORIZON_FILE_VIEW_H
#define WINE_HORIZON_FILE_VIEW_H

#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#define HORIZON_FILE_VIEW_PAGE ((size_t)4096)
#define HORIZON_FILE_VIEW_COPY ((size_t)64 * 1024)  /* what of a live view is written at once */

struct horizon_file_view
{
    size_t size;               /* how much of the view the file has: the last page may be part of one */
    unsigned long long *sums;  /* one for each page of that, or NULL without memory: then all of it is written */
};

/* Whether size bytes, those at offset of the view, reached the file: 0 when
 * they did. */
typedef int (*horizon_file_view_write_fn)( void *context, const void *data, size_t size, size_t offset );

/* Two pages that differ in one word never have the same sum, since every step
 * can be undone; any others do once in 2^64. */
static inline unsigned long long horizon_page_sum( const void *data, size_t size )
{
    const unsigned long long factor = 0x9e3779b97f4a7c15ull;
    const unsigned char *bytes = data;
    unsigned long long sum = size, word;
    size_t i;

    for (i = 0; size - i >= sizeof(word); i += sizeof(word))
    {
        memcpy( &word, bytes + i, sizeof(word) );
        sum = (sum ^ word) * factor;
        sum ^= sum >> 32;
    }
    for (word = 0; i < size; i++) word = word << 8 | bytes[i];
    sum = (sum ^ word) * factor;
    return sum ^ sum >> 32;
}

/* data is the view as it was filled, size of it from the file. */
static inline void horizon_file_view_init( struct horizon_file_view *view, const void *data, size_t size )
{
    const size_t pages = size / HORIZON_FILE_VIEW_PAGE + !!(size % HORIZON_FILE_VIEW_PAGE);
    size_t i;

    view->size = size;
    if (!pages || !(view->sums = malloc( pages * sizeof(*view->sums) )))
    {
        view->sums = NULL;
        return;
    }
    for (i = 0; i < pages; i++)
        view->sums[i] = horizon_page_sum( (const char *)data + i * HORIZON_FILE_VIEW_PAGE,
                                          size - i * HORIZON_FILE_VIEW_PAGE < HORIZON_FILE_VIEW_PAGE ?
                                          size - i * HORIZON_FILE_VIEW_PAGE : HORIZON_FILE_VIEW_PAGE );
}

static inline void horizon_file_view_release( struct horizon_file_view *view )
{
    free( view->sums );
    view->sums = NULL;
    view->size = 0;
}

/* Writes the pages changed in [start, start + size) of the view, whose bytes
 * from start on are at data; start is a page's. While the program can still
 * write to them they are taken into copy first, HORIZON_FILE_VIEW_COPY bytes,
 * so what the file gets is what the sum is of; NULL once it cannot. Returns
 * how many bytes the file took, or -1 when it refused some: those are written
 * again the next time. */
static inline long long horizon_file_view_write( struct horizon_file_view *view, const char *data, size_t start,
                                                 size_t size, char *copy, horizon_file_view_write_fn write,
                                                 void *context )
{
    const size_t end = start < view->size && size < view->size - start ? start + size : view->size;
    size_t at = start, run = 0;
    long long written = 0;
    int failed = 0;

    while (at < end || run)
    {
        size_t length = at >= end ? 0 : end - at < HORIZON_FILE_VIEW_PAGE ? end - at : HORIZON_FILE_VIEW_PAGE;
        const size_t page = at / HORIZON_FILE_VIEW_PAGE;
        int changed = 0;

        /* A run that fills the copy goes out before the next page is taken. */
        if (length && (!copy || run + length <= HORIZON_FILE_VIEW_COPY))
        {
            const char *bytes = data + (at - start);
            unsigned long long sum;

            if (copy) bytes = memcpy( copy + run, bytes, length );
            if (!view->sums) changed = 1;
            else if ((sum = horizon_page_sum( bytes, length )) != view->sums[page])
            {
                view->sums[page] = sum;
                changed = 1;
            }
        }
        if (changed)
        {
            run += length;
            at += length;
            continue;
        }
        if (run)
        {
            const size_t from = at - run;

            if (!write( context, copy ? copy : data + (from - start), run, from )) written += run;
            else
            {
                size_t i;

                failed = 1;
                for (i = from / HORIZON_FILE_VIEW_PAGE; view->sums && i * HORIZON_FILE_VIEW_PAGE < at; i++)
                    view->sums[i] = ~view->sums[i];
            }
            run = 0;
            continue;
        }
        at += length;
    }
    return failed ? -1 : written;
}

#endif /* WINE_HORIZON_FILE_VIEW_H */
