/* Host test for the SD card write buffer (source/sd_write_buffer.h). */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../source/sd_write_buffer.h"

/* A file on the card: what the FS service would hold, and the requests it got. */
struct fake_card
{
    char data[2 << 20];
    long long size;
    long long pos;           /* the file position the card keeps */
    unsigned int requests;
    long long max_chunk;     /* the card takes at most this much per request, 0 for all */
    int fail;
};

static long long card_write_at( struct fake_card *card, long long offset, const char *buf, size_t size )
{
    card->requests++;
    if (card->fail) return -1;
    if (card->max_chunk && (long long)size > card->max_chunk) size = (size_t)card->max_chunk;
    assert( offset + (long long)size <= (long long)sizeof(card->data) );
    memcpy( card->data + offset, buf, size );
    if (offset + (long long)size > card->size) card->size = offset + (long long)size;
    card->pos = offset + (long long)size;
    return (long long)size;
}

static long long out( void *ctx, void *key, long long offset, const char *buf, size_t size )
{
    (void)key;
    return card_write_at( ctx, offset, buf, size );
}

/* What every queue holds, as sd_cache.c's sd_write_queued. */
static size_t queued;

/* What sd_cache.c does before a seek, a read or a close: everything out, and
 * the card's position is the program's again. */
static void program_flush( struct sd_write_buffer **list, struct fake_card *card, void *key )
{
    struct sd_write_buffer *wb = sd_write_find( *list, key );

    if (!sd_write_held( wb )) return;
    assert( !wb->busy );
    assert( !sd_write_flush( wb, out, card, &queued ) );
    sd_write_drop( wb );
    card->pos = wb->pos;
}

/* What sd_cache.c does with a write: hold or queue it, or send it at the file
 * position, once what is held is out. */
static void program_write( struct sd_write_buffer **list, struct fake_card *card, void *key,
                           const char *ptr, size_t len )
{
    long long at = sd_write_position( sd_write_find( *list, key ), card->pos );
    struct sd_write_extent *copy = len >= SD_WRITE_DIRECT ? sd_write_extent_copy( ptr, len ) : NULL;
    int held = sd_write_take( list, key, at, ptr, len, &copy, &queued );

    if (held == SD_WRITE_SEND_FIRST)
    {
        program_flush( list, card, key );
        held = sd_write_take( list, key, at, ptr, len, &copy, &queued );
        assert( held != SD_WRITE_SEND_FIRST );
    }
    free( copy );
    if (!held) card_write_at( card, at, ptr, len );
}

/* What sd_cache.c does with a seek from the start. */
static void program_seek( struct sd_write_buffer **list, struct fake_card *card, void *key, long long pos )
{
    struct sd_write_buffer *wb = sd_write_find( *list, key );

    if (sd_write_held( wb )) sd_write_seek( wb, pos );
    else card->pos = pos;
}

/* The flusher: the window's dirty part to the queue, the queue sent without
 * the lock while the program goes on (during), then landed. */
static void flusher( struct sd_write_buffer **list, struct fake_card *card, void *key, void (*during)(void) )
{
    struct sd_write_buffer *wb = sd_write_find( *list, key );
    struct sd_write_extent *flight;

    if (!wb || (!sd_write_dirty( wb ) && !wb->queue)) return;
    assert( !wb->busy && sd_write_queue_window( wb, &queued, 0, 1 ) );
    flight = sd_write_board( wb );
    assert( wb->busy && !wb->queue && sd_write_held( wb ) );
    if (during) during();
    assert( !sd_write_send( flight, key, out, card ) );
    sd_write_landed( wb, &queued );
    assert( !wb->busy && !wb->flight );
    if (!sd_write_held( wb )) card->pos = wb->pos;
}

static struct fake_card *new_card(void)
{
    struct fake_card *card = calloc( 1, sizeof(*card) );

    assert( card );
    return card;
}

static void fill( char *buf, size_t size, unsigned int seed )
{
    size_t i;

    for (i = 0; i < size; i++) buf[i] = (char)((i + seed) * 2654435761u >> 11);
}

/* A LithTech save: 262 KB, four bytes at a time. */
static void test_value_at_a_time(void)
{
    struct sd_write_buffer *list = NULL;
    struct fake_card *card = new_card(), *plain = new_card();
    static char save[262144];
    size_t i;
    int key;

    fill( save, sizeof(save), 1 );
    for (i = 0; i < sizeof(save); i += 4)
    {
        program_write( &list, card, &key, save + i, 4 );
        card_write_at( plain, plain->pos, save + i, 4 );
    }
    program_flush( &list, card, &key );

    assert( plain->requests == sizeof(save) / 4 );
    assert( card->requests == (sizeof(save) + SD_WRITE_BUFFER_SIZE - 1) / SD_WRITE_BUFFER_SIZE );
    assert( card->size == plain->size && !memcmp( card->data, plain->data, (size_t)plain->size ) );
    sd_write_forget( &list, &key, &queued );
    assert( !list );
    printf( "value at a time: %u requests instead of %u\n", card->requests, plain->requests );
    free( card );
    free( plain );
}

/* LithTech's save: a length left blank, the values, then back to fill in the
 * length and on again after them. */
static void test_fill_in_lengths(void)
{
    struct sd_write_buffer *list = NULL;
    struct fake_card *card = new_card(), *plain = new_card();
    unsigned int block, i, blank = 0;
    long long at, plain_at;
    char value[4];
    int key;

    for (block = 0; block < 2000; block++)
    {
        at = sd_write_position( sd_write_find( list, &key ), card->pos );
        plain_at = plain->pos;
        program_write( &list, card, &key, (const char *)&blank, 4 );
        card_write_at( plain, plain->pos, (const char *)&blank, 4 );
        for (i = 0; i < 1 + block % 40; i++)
        {
            fill( value, sizeof(value), block * 64 + i );
            program_write( &list, card, &key, value, sizeof(value) );
            card_write_at( plain, plain->pos, value, sizeof(value) );
        }
        {
            long long end = sd_write_position( sd_write_find( list, &key ), card->pos );
            long long plain_end = plain->pos;

            program_seek( &list, card, &key, at );
            program_write( &list, card, &key, (const char *)&i, 4 );
            program_seek( &list, card, &key, end );
            plain->pos = plain_at;
            card_write_at( plain, plain->pos, (const char *)&i, 4 );
            plain->pos = plain_end;
        }
    }
    program_flush( &list, card, &key );
    assert( card->size == plain->size && !memcmp( card->data, plain->data, (size_t)plain->size ) );
    /* A length that falls just before a new buffer sends the old one out, so
     * a few more than size / 64 KB. */
    assert( card->requests < plain->size / SD_WRITE_BUFFER_SIZE * 3 + 3 );
    printf( "filled-in lengths: %u requests instead of %u\n", card->requests, plain->requests );
    sd_write_forget( &list, &key, &queued );
    free( card );
    free( plain );
}

/* The runtime sends held bytes out every 200 ms, in the middle of a save. The
 * window stays, so a length filled in before the cut is one more small part
 * of the next send and not a new window. */
static void test_periodic_flush_mid_save(void)
{
    struct sd_write_buffer *list = NULL;
    struct fake_card *card = new_card(), *plain = new_card();
    unsigned int block, i, blank = 0, sends = 0;
    char value[4];
    int key;

    for (block = 0; block < 3000; block++)
    {
        long long at = sd_write_position( sd_write_find( list, &key ), card->pos ), end;

        program_write( &list, card, &key, (const char *)&blank, 4 );
        card_write_at( plain, at, (const char *)&blank, 4 );
        for (i = 0; i < 1 + block % 30; i++)
        {
            fill( value, sizeof(value), block * 64 + i );
            program_write( &list, card, &key, value, sizeof(value) );
            card_write_at( plain, plain->pos, value, sizeof(value) );
        }
        /* The timer, between a block's values and its length. */
        if (block % 50 == 49)
        {
            flusher( &list, card, &key, NULL );
            sends++;
        }
        end = sd_write_position( sd_write_find( list, &key ), card->pos );
        program_seek( &list, card, &key, at );
        program_write( &list, card, &key, (const char *)&i, 4 );
        program_seek( &list, card, &key, end );
        card_write_at( plain, at, (const char *)&i, 4 );
        plain->pos = end;
    }
    program_flush( &list, card, &key );
    assert( card->size == plain->size && !memcmp( card->data, plain->data, (size_t)plain->size ) );
    assert( card->requests == sends + 1 );
    printf( "periodic flush mid-save: %u requests instead of %u\n", card->requests, plain->requests );
    sd_write_forget( &list, &key, &queued );
    free( card );
    free( plain );
}

/* A zero-length write is nothing to hold and nothing to send. */
static void test_nothing_written(void)
{
    struct sd_write_buffer *list = NULL;
    struct fake_card *card = new_card();
    int key;

    assert( sd_write_take( &list, &key, 0, "", 0, NULL, &queued ) == 0 );
    assert( !list && card->requests == 0 );
    free( card );
}

/* Bytes reach the card in the order they were written, whatever their sizes. */
static void test_mixed_sizes_keep_order(void)
{
    struct sd_write_buffer *list = NULL;
    struct fake_card *card = new_card(), *plain = new_card();
    static char big[SD_WRITE_DIRECT + 64];
    char small[100];
    int key, round;

    fill( big, sizeof(big), 7 );
    for (round = 0; round < 12; round++)
    {
        size_t n = (size_t)(round * 7 + 1);

        fill( small, sizeof(small), (unsigned int)round );
        program_write( &list, card, &key, small, n );
        card_write_at( plain, plain->pos, small, n );
        if (round % 3 == 2)
        {
            /* A large write goes straight out, after what was held. */
            program_write( &list, card, &key, big, SD_WRITE_DIRECT + (size_t)round );
            card_write_at( plain, plain->pos, big, SD_WRITE_DIRECT + (size_t)round );
        }
    }
    program_flush( &list, card, &key );
    assert( card->size == plain->size && !memcmp( card->data, plain->data, (size_t)plain->size ) );
    sd_write_forget( &list, &key, &queued );
    free( card );
    free( plain );
}

/* A write somewhere else queues what was held, then is held itself: nothing
 * reaches the card until the queue is sent, first. */
static void test_jump_elsewhere(void)
{
    struct sd_write_buffer *list = NULL;
    struct fake_card *card = new_card();
    char a[10], b[10];
    long long from, to;
    int key;

    fill( a, sizeof(a), 3 );
    fill( b, sizeof(b), 4 );
    assert( sd_write_take( &list, &key, 0, a, sizeof(a), NULL, &queued ) == 1 );
    assert( card->requests == 0 );
    assert( sd_write_position( sd_write_find( list, &key ), 0 ) == 10 );
    assert( sd_write_take( &list, &key, 500, b, sizeof(b), NULL, &queued ) == 1 );
    assert( card->requests == 0 && queued == sizeof(a) && list->queue && list->queue->offset == 0 );
    assert( sd_write_position( sd_write_find( list, &key ), card->pos ) == 510 );
    assert( sd_write_span( list, &from, &to ) && from == 0 && to == 510 );
    program_flush( &list, card, &key );
    assert( card->requests == 2 && !memcmp( card->data, a, sizeof(a) ) && !memcmp( card->data + 500, b, sizeof(b) ) );
    assert( card->size == 510 && !queued && card->pos == 510 );
    /* Without a queue, the caller sends what is held first. */
    assert( sd_write_take( &list, &key, 600, a, sizeof(a), NULL, &queued ) == 1 );
    assert( sd_write_take( &list, &key, 0, b, sizeof(b), NULL, NULL ) == SD_WRITE_SEND_FIRST );
    assert( card->requests == 2 && list->len == sizeof(a) );
    sd_write_forget( &list, &key, &queued );
    free( card );
}

/* A full buffer goes to the queue whole, and the write that did not fit
 * starts the next. */
static void test_full_buffer(void)
{
    struct sd_write_buffer *list = NULL;
    struct fake_card *card = new_card();
    static char chunk[SD_WRITE_DIRECT - 1];
    size_t held = 0;
    int key;

    fill( chunk, sizeof(chunk), 5 );
    while (held + sizeof(chunk) <= SD_WRITE_BUFFER_SIZE)
    {
        program_write( &list, card, &key, chunk, sizeof(chunk) );
        held += sizeof(chunk);
    }
    assert( card->requests == 0 );
    program_write( &list, card, &key, chunk, sizeof(chunk) );
    assert( card->requests == 0 && list->queue && list->queue->len == held && list->queue->block );
    /* Its buffer went as it was, cost and all. */
    assert( queued == SD_WRITE_BUFFER_SIZE && sd_write_find( list, &key )->len == sizeof(chunk) );
    program_flush( &list, card, &key );
    assert( card->requests == 2 && card->size == (long long)(held + sizeof(chunk)) && !queued );
    sd_write_forget( &list, &key, &queued );
    free( card );
}

/* The card taking a little at a time still gets all of it, in place. */
static void test_card_takes_part(void)
{
    struct sd_write_buffer *list = NULL;
    struct fake_card *card = new_card(), *plain = new_card();
    char value[3];
    int key, i;

    card->max_chunk = 1000;
    for (i = 0; i < 5000; i++)
    {
        fill( value, sizeof(value), (unsigned int)i );
        program_write( &list, card, &key, value, sizeof(value) );
        card_write_at( plain, plain->pos, value, sizeof(value) );
    }
    program_flush( &list, card, &key );
    assert( card->size == plain->size && !memcmp( card->data, plain->data, (size_t)plain->size ) );
    sd_write_forget( &list, &key, &queued );
    free( card );
    free( plain );
}

/* A card that refuses is reported when the held bytes go out, and they are dropped. */
static void test_card_refuses(void)
{
    struct sd_write_buffer *list = NULL;
    struct fake_card *card = new_card();
    char value[8] = "abcdefg";
    int key;

    assert( sd_write_take( &list, &key, 0, value, sizeof(value), NULL, &queued ) == 1 );
    card->fail = 1;
    assert( sd_write_flush( sd_write_find( list, &key ), out, card, &queued ) == -1 );
    assert( !sd_write_dirty( sd_write_find( list, &key ) ) );
    /* Nothing held, so nothing more to send and nothing more to fail. */
    assert( sd_write_flush( sd_write_find( list, &key ), out, card, &queued ) == 0 );
    /* What was queued goes with a failure too, and the window after it. */
    card->fail = 0;
    assert( sd_write_take( &list, &key, 0, value, sizeof(value), NULL, &queued ) == 1 );
    assert( sd_write_take( &list, &key, 1000, value, sizeof(value), NULL, &queued ) == 1 && queued );
    card->fail = 1;
    assert( sd_write_flush( sd_write_find( list, &key ), out, card, &queued ) == -1 );
    assert( !queued && !list->queue && !sd_write_dirty( list ) && card->requests == 2 );
    sd_write_forget( &list, &key, &queued );
    free( card );
}

/* Each open file has a buffer of its own. */
static void test_two_files(void)
{
    struct sd_write_buffer *list = NULL;
    struct fake_card *one = new_card(), *two = new_card();
    int key_one, key_two, i;
    char a = 'a', b = 'b';

    for (i = 0; i < 100; i++)
    {
        program_write( &list, one, &key_one, &a, 1 );
        program_write( &list, two, &key_two, &b, 1 );
    }
    assert( one->requests == 0 && two->requests == 0 );
    program_flush( &list, one, &key_one );
    assert( one->size == 100 && two->size == 0 && sd_write_find( list, &key_two )->len == 100 );
    program_flush( &list, two, &key_two );
    for (i = 0; i < 100; i++) assert( one->data[i] == 'a' && two->data[i] == 'b' );
    sd_write_forget( &list, &key_one, &queued );
    assert( sd_write_find( list, &key_two ) && !sd_write_find( list, &key_one ) );
    sd_write_forget( &list, &key_two, &queued );
    assert( !list );
    free( one );
    free( two );
}

/* A file closed with bytes held: its buffer leaves the list, and is sent
 * later under another key (sd_cache.c's parked closes). */
static void test_detach(void)
{
    struct sd_write_buffer *list = NULL, *wb;
    struct fake_card *card = new_card();
    int key_one, key_two, later;
    char a = 'a', b = 'b';

    program_write( &list, card, &key_one, &a, 1 );
    program_write( &list, card, &key_two, &b, 1 );
    assert( !sd_write_detach( &list, &later ) );
    wb = sd_write_detach( &list, &key_one );
    assert( wb && !wb->next && !sd_write_find( list, &key_one ) && sd_write_find( list, &key_two ) );
    wb->key = &later;
    assert( !sd_write_flush( wb, out, card, &queued ) && card->requests == 1 && card->data[0] == 'a' );
    sd_write_free( wb, &queued );
    sd_write_forget( &list, &key_two, &queued );
    assert( !list );
    free( card );
}

/* A save written while the flusher sends what came before, a few times over:
 * windows left for a write elsewhere, large writes and lengths filled in go
 * to the queue, and land in the order they were written. The program's own
 * writes never reach the card. */
static struct sd_write_buffer *save_list;
static struct fake_card *save_card, *save_plain;
static int save_key;
static unsigned int save_block;

static void save_some(void)
{
    static char big[SD_WRITE_DIRECT * 2 + 5];
    unsigned int end = save_block + 40, blank = 0, requests = save_card->requests, i;
    char value[4];

    for (; save_block < end; save_block++)
    {
        long long at = sd_write_position( sd_write_find( save_list, &save_key ), save_card->pos ), after;

        program_write( &save_list, save_card, &save_key, (const char *)&blank, 4 );
        card_write_at( save_plain, at, (const char *)&blank, 4 );
        for (i = 0; i < 1 + save_block % 30; i++)
        {
            fill( value, sizeof(value), save_block * 64 + i );
            program_write( &save_list, save_card, &save_key, value, sizeof(value) );
            card_write_at( save_plain, save_plain->pos, value, sizeof(value) );
        }
        if (save_block % 29 == 5)
        {
            size_t n = SD_WRITE_DIRECT + save_block % 1000;

            fill( big, n, save_block );
            program_write( &save_list, save_card, &save_key, big, n );
            card_write_at( save_plain, save_plain->pos, big, n );
        }
        after = sd_write_position( sd_write_find( save_list, &save_key ), save_card->pos );
        program_seek( &save_list, save_card, &save_key, at );
        program_write( &save_list, save_card, &save_key, (const char *)&i, 4 );
        program_seek( &save_list, save_card, &save_key, after );
        card_write_at( save_plain, at, (const char *)&i, 4 );
        save_plain->pos = after;
    }
    assert( save_card->requests == requests );
}

static void test_written_behind(void)
{
    struct sd_write_buffer *wb;
    long long from, to;
    unsigned int round;

    save_list = NULL;
    save_card = new_card();
    save_plain = new_card();
    save_block = 0;
    save_some();
    for (round = 0; round < 6; round++) flusher( &save_list, save_card, &save_key, save_some );
    wb = sd_write_find( save_list, &save_key );
    assert( sd_write_held( wb ) && sd_write_span( wb, &from, &to ) && to == save_plain->size );
    program_flush( &save_list, save_card, &save_key );
    assert( !queued && save_card->size == save_plain->size );
    assert( !memcmp( save_card->data, save_plain->data, (size_t)save_plain->size ) );
    assert( save_card->pos == save_plain->pos );
    printf( "written behind: %u requests for %u blocks, none on the program's thread\n", save_card->requests, save_block );
    sd_write_forget( &save_list, &save_key, &queued );
    free( save_card );
    free( save_plain );
}

/* Nothing but a large write held: once it lands the card's position is the
 * one the program saw, which a seek moved while it was on its way. */
static void seek_back(void)
{
    program_seek( &save_list, save_card, &save_key, 7 );
}

static void test_position_after_landing(void)
{
    static char big[SD_WRITE_DIRECT];

    save_list = NULL;
    save_card = new_card();
    fill( big, sizeof(big), 9 );
    program_write( &save_list, save_card, &save_key, big, sizeof(big) );
    assert( !save_card->requests && !save_list->len && save_list->queue && queued == sizeof(big) );
    flusher( &save_list, save_card, &save_key, seek_back );
    assert( save_card->requests == 1 && !queued && !sd_write_held( save_list ) && save_card->pos == 7 );
    assert( !memcmp( save_card->data, big, sizeof(big) ) );
    sd_write_forget( &save_list, &save_key, &queued );
    free( save_card );
}

/* A large write that would take the queues past their limit, or one larger
 * than any queued, goes straight out after what is held. */
static void test_queue_limit(void)
{
    struct sd_write_buffer *list = NULL;
    struct fake_card *card = new_card();
    struct sd_write_extent *copy;
    static char big[SD_WRITE_DIRECT];
    int key;

    assert( sd_write_take( &list, &key, 0, "ab", 2, NULL, &queued ) == 1 );
    copy = sd_write_extent_copy( big, sizeof(big) );
    queued = SD_WRITE_QUEUE_MAX - 10;
    /* The window goes to the queue, which has room for it, not the write. */
    assert( sd_write_take( &list, &key, 2, big, sizeof(big), &copy, &queued ) == SD_WRITE_SEND_FIRST );
    assert( copy && list->queue && !list->len );
    queued -= SD_WRITE_QUEUE_MAX - 10;
    assert( !sd_write_flush( list, out, card, &queued ) && !queued && card->requests == 1 );
    assert( sd_write_take( &list, &key, 2, big, sizeof(big), &copy, &queued ) == 1 && !copy );
    assert( !sd_write_flush( list, out, card, &queued ) && !queued && card->requests == 2 );
    /* No copy: the caller writes it, nothing being held. */
    assert( sd_write_take( &list, &key, 2, big, sizeof(big), NULL, &queued ) == 0 );
    /* A window that cannot go to the queue: the caller sends it first. */
    assert( sd_write_take( &list, &key, 0, "ab", 2, NULL, &queued ) == 1 );
    queued = SD_WRITE_QUEUE_MAX;
    assert( sd_write_take( &list, &key, 50, "cd", 2, NULL, &queued ) == SD_WRITE_SEND_FIRST && list->len == 2 );
    queued = 0;
    sd_write_forget( &list, &key, &queued );
    assert( !queued );
    free( card );
}

/* What a truncation from before everything held throws away, the queue too. */
static void test_discard(void)
{
    struct sd_write_buffer *list = NULL;
    long long from, to;
    int key;

    assert( sd_write_take( &list, &key, 100, "ab", 2, NULL, &queued ) == 1 );
    assert( sd_write_take( &list, &key, 10, "cd", 2, NULL, &queued ) == 1 && list->queue );
    assert( sd_write_span( list, &from, &to ) && from == 10 && to == 102 );
    sd_write_discard( list, &queued );
    assert( !queued && !sd_write_held( list ) && !sd_write_span( list, &from, &to ) );
    sd_write_forget( &list, &key, &queued );
}

/* A window the flusher sent keeps its bytes: a later dirty part can take in
 * one from before, between two writes, which has to be the file's. */
static void test_gap_after_send(void)
{
    struct sd_write_buffer *list = NULL;
    struct fake_card *card = new_card();
    static char piece[SD_WRITE_DIRECT - 1];
    size_t done;
    char first;
    int key;

    for (done = 0; done < 300 * 1024; done += sizeof(piece))
    {
        fill( piece, sizeof(piece), (unsigned int)done );
        program_write( &list, card, &key, piece, sizeof(piece) );
    }
    flusher( &list, card, &key, NULL );
    first = card->data[1];
    assert( card->requests == 1 && list->len == done && !sd_write_dirty( list ) );
    program_seek( &list, card, &key, 0 );
    program_write( &list, card, &key, "X", 1 );
    program_seek( &list, card, &key, 2 );
    program_write( &list, card, &key, "Y", 1 );
    program_flush( &list, card, &key );
    assert( card->data[0] == 'X' && card->data[1] == first && card->data[2] == 'Y' );
    sd_write_forget( &list, &key, &queued );
    free( card );
}

int main(void)
{
    test_gap_after_send();
    test_written_behind();
    test_position_after_landing();
    test_queue_limit();
    test_discard();
    test_value_at_a_time();
    test_detach();
    test_mixed_sizes_keep_order();
    test_fill_in_lengths();
    test_periodic_flush_mid_save();
    test_nothing_written();
    test_jump_elsewhere();
    test_full_buffer();
    test_card_takes_part();
    test_card_refuses();
    test_two_files();
    assert( !queued );
    printf( "sd_write_buffer: all tests passed\n" );
    return 0;
}
