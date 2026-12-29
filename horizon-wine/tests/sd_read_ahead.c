/*
 * Host test for reading ahead of the program: what is read ahead of whom
 * (source/sd_read_ahead.h), and the thread that does it (source/sd_cache.c)
 * over a card in memory (sd_card.h). Every test is a process of its own, as
 * the thread starts and ends once in one. "sd_read_ahead model" compares how
 * long a level takes to load on a card as fast as the console's.
 */
#define SD_CACHE_TEST_REAL_CLOCK
#include "../source/sd_cache.c"
#include "sd_card.h"

/***********************************************************************
 * What is read ahead, without the thread
 */

static void put16( unsigned char *at, unsigned int value ) { at[0] = value; at[1] = value >> 8; }
static void put32( unsigned char *at, unsigned int value ) { put16( at, value ); put16( at + 2, value >> 16 ); }

/* A local header in a zip archive. Returns its size. */
static size_t put_header( unsigned char *at, const char *name, unsigned int size, unsigned int flags )
{
    size_t len = strlen( name );

    memset( at, 0, 30 );
    memcpy( at, "PK\3\4", 4 );
    put16( at + 4, 20 );
    put16( at + 6, flags );
    put16( at + 8, 8 );
    put32( at + 18, size );
    put32( at + 22, size * 3 );
    put16( at + 26, (unsigned int)len );
    memcpy( at + 30, name, len );
    return 30 + len;
}

static void test_headers(void)
{
    unsigned char head[64];
    size_t size = put_header( head, "maps/a.map", 5000, 0 );

    assert( size == 40 );
    assert( sd_ahead_entry_end( (char *)head, sizeof(head), 1000 ) == 1000 + 40 + 5000 );
    assert( sd_ahead_entry_end( (char *)head, 30, 1000 ) == 1000 + 40 + 5000 );
    assert( !sd_ahead_entry_end( (char *)head, 29, 1000 ) );
    put16( head + 28, 7 );  /* extra field */
    assert( sd_ahead_entry_end( (char *)head, sizeof(head), 0 ) == 47 + 5000 );
    put_header( head, "a", 5000, 8 );  /* the size comes after the data */
    assert( !sd_ahead_entry_end( (char *)head, sizeof(head), 0 ) );
    put_header( head, "a", 0, 0 );
    assert( !sd_ahead_entry_end( (char *)head, sizeof(head), 0 ) );
    put_header( head, "a", 0xffffffffu, 0 );  /* zip64 */
    assert( !sd_ahead_entry_end( (char *)head, sizeof(head), 0 ) );
    put_header( head, "a", 0xfffffffeu, 0 );
    assert( sd_ahead_entry_end( (char *)head, sizeof(head), 0 ) == 31ll + 0xfffffffeu );
    head[3] = 2;
    assert( !sd_ahead_entry_end( (char *)head, sizeof(head), 0 ) );
    put_header( head, "a", 5000, 0 );  /* names and fields longer than 255 bytes */
    put16( head + 26, 300 );
    put16( head + 28, 515 );
    assert( sd_ahead_entry_end( (char *)head, sizeof(head), 0 ) == 30 + 300 + 515 + 5000 );
}

/* Tells the logic of a read, with nothing held: what it would ask for now. */
static size_t told( struct sd_cache_file *file, struct sd_cache_pool *pool, long long offset, size_t size,
                    long long *from, long long *lead )
{
    struct sd_ahead *way = sd_ahead_note( file, offset, size );

    return way ? sd_ahead_plan( file, pool, way, from, lead ) : 0;
}

static void test_order(void)
{
    struct sd_cache_pool pool = { .max = 64, .cap = 64 };
    struct sd_cache_file file;
    long long from, lead, at;
    unsigned int i;
    size_t size;

    /* From the start of the file, the first read is enough. */
    memset( &file, 0, sizeof(file) );
    file.path = (char *)"/a";
    assert( told( &file, &pool, 0, 64 * KB, &from, &lead ) == 128 * KB && from == 64 * KB && !lead );
    /* Unless it is small: then 32 KB in order. */
    memset( &file, 0, sizeof(file) );
    file.path = (char *)"/a";
    for (i = 0; i < 7; i++) assert( !told( &file, &pool, i * 4 * KB, 4 * KB, &from, &lead ) );
    assert( told( &file, &pool, i * 4 * KB, 4 * KB, &from, &lead ) == 128 * KB && from == 32 * KB );

    /* Elsewhere, two in order. */
    memset( &file, 0, sizeof(file) );
    file.path = (char *)"/a";
    assert( !told( &file, &pool, 10 * MB, 64 * KB, &from, &lead ) );
    assert( told( &file, &pool, 10 * MB + 64 * KB, 64 * KB, &from, &lead ) == 128 * KB && from == 10 * MB + 128 * KB );
    /* The same again, or a little back, changes nothing. */
    assert( told( &file, &pool, 10 * MB + 64 * KB, 64 * KB, &from, &lead ) == 128 * KB && from == 10 * MB + 128 * KB );
    assert( told( &file, &pool, 10 * MB + 50 * KB, 4 * KB, &from, &lead ) == 128 * KB && from == 10 * MB + 128 * KB );
    /* A gap of up to 32 KB is still in order, and a larger one is not. */
    assert( told( &file, &pool, 10 * MB + 160 * KB, 64 * KB, &from, &lead ) && from == 10 * MB + 224 * KB );
    assert( !told( &file, &pool, 10 * MB + 224 * KB + 33 * KB, 64 * KB, &from, &lead ) );

    /* Scattered and backwards: nothing. */
    memset( &file, 0, sizeof(file) );
    file.path = (char *)"/a";
    for (i = 0; i < 1000; i++)
        assert( !told( &file, &pool, MB + (i * 7919ll % 1000) * 200 * KB, 64 * KB, &from, &lead ) );
    memset( &file, 0, sizeof(file) );
    file.path = (char *)"/a";
    for (i = 200; i > 100; i--) assert( !told( &file, &pool, i * 64ll * KB, 64 * KB, &from, &lead ) );

    /* The longer a file is read in order, the further ahead, up to 1 MB and
     * in requests of 256 KB; more for one read in large pieces. What was
     * asked for is never more than was read so far, from 128 KB on. */
    memset( &file, 0, sizeof(file) );
    file.path = (char *)"/a";
    for (at = 100 * MB, i = 0; i < 100; i++, at += 64 * KB)
    {
        struct sd_ahead *way = sd_ahead_note( &file, at, 64 * KB );

        while (way && (size = sd_ahead_plan( &file, &pool, way, &from, &lead )))
        {
            assert( from == way->next && lead == from - (at + 64 * KB) );
            way->next = from + (long long)size;
            assert( way->next - way->at <= (way->run > 256 * KB ? way->run : 256 * KB) );
            assert( i < 20 || size == 256 * KB );
        }
        assert( i < 20 || (way->next - way->at > 768 * KB && way->next - way->at <= MB) );
    }
    memset( &file, 0, sizeof(file) );
    file.path = (char *)"/a";
    for (at = 100 * MB, i = 0; i < 20; i++, at += 500 * KB)
    {
        struct sd_ahead *way = sd_ahead_note( &file, at, 500 * KB );

        while (way && (size = sd_ahead_plan( &file, &pool, way, &from, &lead )))
        {
            assert( size <= 512 * KB + 4 * KB );
            way->next = from + (long long)size;
        }
        /* The next read of this size and one more are there or on their way. */
        assert( i < 3 || way->next - way->at >= 1000 * KB );
    }

    /* Requests begin on whole pages. */
    memset( &file, 0, sizeof(file) );
    file.path = (char *)"/a";
    assert( !told( &file, &pool, 10 * MB + 777, 64 * KB, &from, &lead ) );
    assert( told( &file, &pool, 10 * MB + 777 + 64 * KB, 64 * KB, &from, &lead ) == 129 * KB - 1024 + 777 );
    assert( from == 10 * MB + 128 * KB && lead == 0 );

    /* What the program reads itself is not asked for too, */
    memset( &file, 0, sizeof(file) );
    file.path = (char *)"/a";
    for (i = 0; i < 6; i++) size = told( &file, &pool, i * 64 * KB, 64 * KB, &from, &lead );
    assert( size && from == 384 * KB && file.ahead[0].want == 768 * KB );
    sd_ahead_claim( &file, 384 * KB, 100 * KB );
    assert( sd_ahead_plan( &file, &pool, &file.ahead[0], &from, &lead ) == 256 * KB && from == 484 * KB && lead == 100 * KB );
    sd_ahead_claim( &file, 384 * KB, 50 * KB );
    sd_ahead_claim( &file, 50 * MB, 100 * KB );  /* nowhere near */
    assert( file.ahead[0].next == 484 * KB && !file.ahead[1].reads );
    /* nor is what a chunk holds: the request ends where one begins, and the
     * next one goes on behind it. */
    file.ahead[0].next = 384 * KB;
    file.lines[3].data = buffer;
    file.lines[3].start = 512 * KB;
    file.lines[3].len = 128 * KB;
    assert( sd_ahead_plan( &file, &pool, &file.ahead[0], &from, &lead ) == 128 * KB && from == 384 * KB );
    file.ahead[0].next = 512 * KB;
    file.ahead[0].want = MB;
    assert( sd_ahead_plan( &file, &pool, &file.ahead[0], &from, &lead ) == 256 * KB && from == 640 * KB );

    /* A file is not read past its end. */
    memset( &file, 0, sizeof(file) );
    file.path = (char *)"/a";
    file.size = 100 * KB;
    file.size_known = 1;
    assert( told( &file, &pool, 0, 64 * KB, &from, &lead ) == 36 * KB && from == 64 * KB );
    file.ahead[0].next = 100 * KB;
    assert( !told( &file, &pool, 64 * KB, 36 * KB, &from, &lead ) );
    memset( file.ahead, 0, sizeof(file.ahead) );
    assert( !told( &file, &pool, 0, 100 * KB, &from, &lead ) );

    /* Two places read by turns are both followed, and up to four. */
    memset( &file, 0, sizeof(file) );
    file.path = (char *)"/a";
    for (i = 0; i < 40; i++)
    {
        unsigned int place = i % 4;

        size = told( &file, &pool, (place + 1) * 50ll * MB + (i / 4) * 64 * KB, 64 * KB, &from, &lead );
        assert( !size == (i < 4) );
    }
    /* A fifth takes the place of the one not read on for longest. */
    assert( !told( &file, &pool, 400 * MB, 64 * KB, &from, &lead ) );
    assert( told( &file, &pool, 400 * MB + 64 * KB, 64 * KB, &from, &lead ) );
    assert( told( &file, &pool, 200 * MB + 640 * KB, 64 * KB, &from, &lead ) );
    assert( !told( &file, &pool, 50 * MB + 640 * KB, 64 * KB, &from, &lead ) );
}

/* A large read takes what is held, up to the first byte that is not. A chunk
 * that was read ahead goes with its last byte, and one that small reads
 * brought stays for them. */
static void test_taken(void)
{
    struct sd_cache_pool pool = { .max = 64, .cap = 64 };
    char *own = malloc( 128 * KB ), *ahead[2], got[128 * KB];
    struct sd_cache_file file = {0};
    unsigned int i;

    file.path = (char *)"/a";
    file.cacheable = file.plain_read = 1;
    for (i = 0; i < 2; i++)
    {
        ahead[i] = malloc( 128 * KB );
        memset( ahead[i], 'a' + (int)i, 128 * KB );
        assert( sd_cache_shelf_add( &pool, "/a", (i + 1) * 128 * KB, ahead[i], 128 * KB ) );
    }
    assert( pool.used == 2 );
    memset( own, 'o', 128 * KB );
    pool.held = realloc( pool.held, pool.cap * sizeof(*pool.held) );
    file.lines[0].data = own;
    file.lines[0].start = 0;
    file.lines[0].len = 128 * KB;
    sd_cache_held_add( &pool, &file.lines[0] );

    assert( sd_ahead_missing( &file, &pool, 5, 500 * KB ) == 384 * KB );
    assert( sd_ahead_missing( &file, &pool, 5, 50 * KB ) == 5 + 50 * KB );
    assert( sd_ahead_missing( &file, &pool, 400 * KB, 50 * KB ) == 400 * KB );
    assert( sd_ahead_take( &file, &pool, 100 * KB, got, 128 * KB ) == 28 * KB && got[0] == 'o' && got[28 * KB - 1] == 'o' );
    assert( file.lines[0].data == own && pool.used == 3 );
    assert( sd_ahead_take( &file, &pool, 128 * KB, got, 100 * KB ) == 100 * KB && got[0] == 'a' && pool.used == 3 );
    assert( sd_ahead_take( &file, &pool, 228 * KB, got, 100 * KB ) == 28 * KB && got[0] == 'a' && pool.used == 2 );
    assert( !sd_ahead_take( &file, &pool, 228 * KB, got, 100 * KB ) );
    assert( sd_ahead_take( &file, &pool, 256 * KB, got, 128 * KB ) == 128 * KB && got[0] == 'b' && pool.used == 1 );
    assert( pool.ahead_used == 256 * KB );
    sd_cache_line_free( &file.lines[0], &pool );
    assert( !pool.used && !pool.held );
}

/* The header of an archived file, in the chunk its read brought. */
static void hold_header( struct sd_cache_file *file, char *chunk, long long at, unsigned int size )
{
    memset( chunk, 0, 128 * KB );
    put_header( (unsigned char *)chunk + (at & 4095), "textures/base/a.tga", size, 0 );
    file->lines[0].data = chunk;
    file->lines[0].start = at & ~4095ll;
    file->lines[0].len = 128 * KB;
}

static void test_archives(void)
{
    static char chunk[128 * KB];
    struct sd_cache_pool pool = { .max = 64, .cap = 64 };
    long long from, lead, at = 5 * MB + 1234, end;
    struct sd_cache_file file;
    struct sd_ahead *way;
    size_t size, sum = 0;

    /* All of it at once, up to 512 KB, and nothing behind it but the page
     * its last read goes past it with. */
    memset( &file, 0, sizeof(file) );
    file.path = (char *)"/base/pak000.pk4";
    hold_header( &file, chunk, at, 400 * KB );
    end = at + 30 + 19 + 400 * KB;
    way = sd_ahead_note( &file, at, 4 * KB );
    assert( way && way->end == end );
    while ((size = sd_ahead_plan( &file, &pool, way, &from, &lead )))
    {
        if (!sum) assert( from == file.lines[0].start + 128 * KB );
        sum += size;
        way->next = from + (long long)size;
    }
    assert( way->next >= end + 4 * KB && way->next < end + 8 * KB );
    assert( file.lines[0].start + 128 * KB + (long long)sum == way->next );
    /* Its data, which begins within the page the header came with, asks for
     * no more, nor does the end of it. */
    assert( !told( &file, &pool, at + 49, 64 * KB, &from, &lead ) );
    assert( !told( &file, &pool, at + 49 + 64 * KB, 336 * KB, &from, &lead ) );
    assert( !told( &file, &pool, end - 1000, 4 * KB, &from, &lead ) );

    /* A small one is in the chunk with its header. */
    memset( &file, 0, sizeof(file) );
    file.path = (char *)"/base/pak000.pk4";
    hold_header( &file, chunk, at, 60 * KB );
    assert( !told( &file, &pool, at, 4 * KB, &from, &lead ) );
    /* The header may be read a few bytes at a time. */
    memset( &file, 0, sizeof(file) );
    file.path = (char *)"/base/pak000.pk4";
    hold_header( &file, chunk, at, 400 * KB );
    assert( told( &file, &pool, at, 4, &from, &lead ) == 256 * KB && from == file.lines[0].start + 128 * KB );

    /* Archived files read one after the other are read ahead as one from the
     * third on, once they are 32 KB. */
    memset( &file, 0, sizeof(file) );
    file.path = (char *)"/base/pak000.pk4";
    hold_header( &file, chunk, 0, 20 * KB );
    assert( !told( &file, &pool, 0, 24 * KB, &from, &lead ) );
    hold_header( &file, chunk, 20 * KB + 49, 20 * KB );
    assert( !told( &file, &pool, 20 * KB + 49, 24 * KB, &from, &lead ) );
    hold_header( &file, chunk, 40 * KB + 98, 20 * KB );
    assert( told( &file, &pool, 40 * KB + 98, 24 * KB, &from, &lead ) == 128 * KB && from == 168 * KB );
    /* Not when they are in no order. */
    memset( &file, 0, sizeof(file) );
    file.path = (char *)"/base/pak000.pk4";
    for (at = 90 * MB; at > 0; at -= 21 * KB)
    {
        hold_header( &file, chunk, at, 20 * KB );
        assert( !told( &file, &pool, at, 24 * KB, &from, &lead ) );
    }

    /* A miss in an archive reads from there on, and one a little before the
     * last read, as for its list of files at the end, the chunk before too. */
    memset( &file, 0, sizeof(file) );
    file.path = (char *)"/base/pak000.pk4";
    file.forward = 1;
    file.read_at = 0;
    {
        unsigned int window;

        assert( sd_cache_plan( &file, &pool, 5 * MB + 100 * KB + 5, &from, &size, &window ) );
        assert( from == 5 * MB + 100 * KB && size == 128 * KB );
        file.read_at = 5 * MB + 100 * KB;
        assert( sd_cache_plan( &file, &pool, 5 * MB + 90 * KB, &from, &size, &window ) );
        assert( from == 5 * MB && size == 128 * KB );
        file.forward = 0;
        assert( sd_cache_plan( &file, &pool, 5 * MB + 100 * KB + 5, &from, &size, &window ) );
        assert( from == 5 * MB && size == 128 * KB );
    }
}

/***********************************************************************
 * With the thread
 */

/* A file read in 64 KB pieces, with time for the card between them. */
static void test_reads_ahead(void)
{
    struct card_node *node = add_file( "/game/data.bin", 6 * MB + 1000, 1 );
    long long at = 0;
    ssize_t got;

    start( 1 );
    stat_file( "/game/data.bin" );
    card_forget_counts();
    open_file( 1, "/game/data.bin", O_RDONLY );
    for (;;)
    {
        got = read_next( 1, buffer, 64 * KB );
        assert( got == (ssize_t)(node->size - at > 64 * KB ? 64 * KB : node->size - at) );
        assert( is_right( buffer, 1, at, got ) );
        if (!got) break;
        at += got;
        settle();
    }
    /* Only the first one waited for the card. */
    assert( asked( 1 ) == 1 && brought( 1 ) == 64 * KB );
    assert( brought( 0 ) >= node->size - 64 * KB && brought( 0 ) < node->size - 64 * KB + 24 * 4 * KB );
    assert( asked( 0 ) <= 26 );
    assert( !card_requests[1][CARD_SIZE] );  /* the end is known */
    /* What large reads passed is gone, and nothing was kept of the file. */
    assert( !sd_cache_pool.used );
    close_file( 1 );

    /* The same through pread(), which leaves the position alone, */
    card_forget_counts();
    open_file( 1, "/game/data.bin", O_RDONLY );
    seek_to( 1, 777 );
    for (at = 3; at < (long long)node->size; at += got)
    {
        got = wine_nx_sd_read_open_file( 1, buffer, 100 * KB, at );
        assert( got == (ssize_t)(node->size - at > 100 * KB ? 100 * KB : node->size - at) );
        assert( is_right( buffer, 1, at, got ) );
        settle();
    }
    assert( asked( 1 ) <= 3 && !card_requests[1][CARD_SIZE] );
    assert( !wine_nx_sd_read_open_file( 1, buffer, 100 * KB, at ) );
    assert( asked( 1 ) <= 3 );
    assert( read_next( 1, buffer, 100 ) == 100 && is_right( buffer, 1, 777, 100 ) );
    close_file( 1 );

    /* and 4 KB at a time: the first chunk is the program's, and the rest came
     * ahead of it. They stay, but no more than a file's eight chunks do. */
    pthread_mutex_lock( &sd_cache_mutex );
    sd_cache_shelf_forget( &sd_cache_pool, NULL );
    pthread_mutex_unlock( &sd_cache_mutex );
    card_forget_counts();
    open_file( 1, "/game/data.bin", O_RDONLY );
    for (at = 0; (got = read_next( 1, buffer, 4 * KB )) > 0; at += got)
    {
        assert( is_right( buffer, 1, at, got ) );
        if (!(at % (32 * KB))) settle();
    }
    assert( at == (long long)node->size );
    assert( asked( 1 ) == 1 && brought( 1 ) == 128 * KB );
    assert( brought( 0 ) == node->size - 128 * KB );
    assert( sd_cache_pool.used <= SD_CACHE_LINES );
    close_file( 1 );
    wine_nx_sd_ahead_stop();
}

struct entry { long long at, data; size_t size; };

/* A pk4 of count files of the sizes given, over and over. */
static struct card_node *add_archive( const char *path, struct entry *entries, unsigned int count,
                                      const unsigned int *sizes, unsigned int size_count )
{
    unsigned long long total = 0;
    struct card_node *node;
    unsigned int i;
    char name[32];

    for (i = 0; i < count; i++) total += 30 + 17 + sizes[i % size_count];
    node = add_file( path, total + 1 * MB, 1 );
    for (i = 0, total = 0; i < count; i++)
    {
        snprintf( name, sizeof(name), "textures/%04u.tga", i );
        entries[i].at = total;
        entries[i].size = sizes[i % size_count];
        entries[i].data = total + put_header( node->data + total, name, entries[i].size, 0 );
        total = entries[i].data + entries[i].size;
    }
    return node;
}

/* As Doom 3 reads one: the archive opened anew, the header with a page of the
 * C library's, then 64 KB at a time, the last of them whole pages and one more
 * that goes past the end. think is the time it takes over 64 KB, or -1 for as
 * long as the thread has something to do. */
static void read_entry( int fd, const char *path, const struct card_node *node, const struct entry *entry, double think )
{
    size_t left = entry->size, piece, whole;
    long long at = entry->data;

    open_file( fd, path, O_RDONLY );
    seek_to( fd, entry->at );
    assert( read_next( fd, buffer, 4096 ) == 4096 && !memcmp( buffer, node->data + entry->at, 4096 ) );
    if (think < 0) settle();
    seek_to( fd, at );
    while (left)
    {
        piece = left > 65536 ? 65536 : left;
        whole = piece & ~4095u;
        if (whole)
        {
            assert( read_next( fd, buffer, whole ) == (ssize_t)whole );
            assert( !memcmp( buffer, node->data + at, whole ) );
        }
        if (whole < piece)
        {
            assert( read_next( fd, buffer, 4096 ) == 4096 );
            assert( !memcmp( buffer, node->data + at + whole, 4096 ) );
        }
        at += piece;
        left -= piece;
        if (think > 0) card_take( think * piece / 65536 );
        else if (think < 0) settle();
    }
    close_file( fd );
}

static void test_archive(void)
{
    static const unsigned int sizes[] = { 5000, 700000, 90000, 40000, 2000000, 131072, 12345, 262144 };
    struct entry entries[64];
    struct card_node *node = add_archive( "/base/pak000.pk4", entries, 64, sizes, 8 );
    unsigned int i, order;

    start( 1 );
    stat_file( "/base/pak000.pk4" );
    for (i = 0; i < 64; i++)
    {
        const struct entry *entry = &entries[order = i * 29 % 64];
        unsigned long long both;

        card_forget_counts();
        /* One request of the program's at most, and none behind the file. */
        read_entry( 1, "/base/pak000.pk4", node, entry, -1 );
        assert( asked( 1 ) <= 1 );
        both = brought( 0 ) + brought( 1 );
        assert( both <= 128 * KB || both <= entry->size + 49 + 8 * KB + 4 * KB * (asked( 0 ) + 1) );
        /* A small one is one request, or the thread's when the end of the one
         * before it brought the header along. */
        assert( asked( 0 ) + asked( 1 ) <= entry->size / (256 * KB) + (entry->size > 100000 ? 3 : 1) );
    }
    /* The handle was kept: opened once. */
    assert( !card_requests[1][CARD_OPEN] );
    /* Without a pause between its reads the program asks for some itself,
     * and gets the right bytes all the same. */
    for (i = 0; i < 64; i++) read_entry( 1, "/base/pak000.pk4", node, &entries[i * 13 % 64], 0 );
    wine_nx_sd_ahead_stop();
}

static void *hold_open_gate( void *arg )
{
    (void)arg;
    usleep( 20000 );
    card_hold_ahead( 0 );
    return NULL;
}

/* A read that catches up with the thread waits for the bytes under way. */
static void test_waits(void)
{
    pthread_t thread;

    add_file( "/game/data.bin", 6 * MB, 1 );
    start( 1 );
    stat_file( "/game/data.bin" );
    card_forget_counts();
    open_file( 1, "/game/data.bin", O_RDONLY );
    card_hold_ahead( 1 );
    assert( read_next( 1, buffer, 64 * KB ) == 64 * KB );
    wait_for_gate( 1 );  /* 64 KB..192 KB are on their way */
    assert( !pthread_create( &thread, NULL, hold_open_gate, NULL ) );
    assert( read_next( 1, buffer, 64 * KB ) == 64 * KB && is_right( buffer, 1, 64 * KB, 64 * KB ) );
    pthread_join( thread, NULL );
    assert( asked( 1 ) == 1 && sd_ahead_waits == 1 && sd_ahead_wait_ns > 5000000 );
    settle();
    /* So does a small one, */
    card_hold_ahead( 1 );
    pthread_mutex_lock( &sd_cache_mutex );
    sd_cache_shelf_forget( &sd_cache_pool, "/game/other.bin" );  /* not this one */
    pthread_mutex_unlock( &sd_cache_mutex );
    wait_for_gate( 1 );
    {
        long long from;

        pthread_mutex_lock( &sd_cache_mutex );
        from = sd_ahead_from;
        pthread_mutex_unlock( &sd_cache_mutex );
        assert( !pthread_create( &thread, NULL, hold_open_gate, NULL ) );
        assert( wine_nx_sd_read_open_file( 1, buffer, 5000, from + 10 ) == 5000 && is_right( buffer, 1, from + 10, 5000 ) );
        pthread_join( thread, NULL );
        assert( asked( 1 ) == 1 && sd_ahead_waits == 2 );
        /* and one of bytes not under way does not. */
        settle();
        card_hold_ahead( 1 );
        wait_for_gate( 1 );
        assert( wine_nx_sd_read_open_file( 1, buffer, 5000, 5 * MB + 5 ) == 5000 && is_right( buffer, 1, 5 * MB + 5, 5000 ) );
        assert( sd_ahead_waits == 2 );
    }
    card_hold_ahead( 0 );
    close_file( 1 );
    wine_nx_sd_ahead_stop();
}

/* What comes for a file that was written, deleted or renamed meanwhile is
 * thrown away, and a handle is not closed while the card reads through it. */
static void test_changes(void)
{
    struct card_node *node = add_file( "/game/save/data.bin", 3 * MB, 1 );
    pthread_t thread;
    unsigned int i;

    card_add_dir( "/game" );
    card_add_dir( "/game/save" );
    start( 1 );
    for (i = 0; i < 4; i++)
    {
        const char *path = i == 3 ? "/game/older/data.bin" : "/game/save/data.bin";

        stat_file( "/game/save/data.bin" );
        open_file( 1, "/game/save/data.bin", O_RDONLY );
        card_hold_ahead( 1 );
        assert( read_next( 1, buffer, 64 * KB ) == 64 * KB && is_right( buffer, 1 + i, 0, 64 * KB ) );
        wait_for_gate( 1 );
        close_file( 1 );
        assert( sd_kept_count == 1 );
        assert( !pthread_create( &thread, NULL, hold_open_gate, NULL ) );
        /* The handle kept has to go first, with the card still at it. */
        if (i == 1) assert( !devoptab_list[0]->unlink_r( _REENT, path ) );
        else if (i == 2)
        {
            card_add_dir( "/game/old" );
            assert( !devoptab_list[0]->rename_r( _REENT, "/game/save/data.bin", "/game/old/data.bin" ) );
        }
        else if (i == 3)
        {
            assert( !devoptab_list[0]->rename_r( _REENT, "/game/save", "/game/older" ) );
            node = card_find( path );
        }
        pthread_join( thread, NULL );
        open_file( 1, path, O_WRONLY | O_CREAT | O_TRUNC );
        fill( (unsigned char *)buffer, 3 * MB, 2 + i );
        assert( devoptab_list[0]->write_r( _REENT, &files[1], buffer, 3 * MB ) == 3 * MB );
        close_file( 1 );
        wine_nx_sd_cache_flush();
        settle();
        open_file( 1, path, O_RDONLY );
        assert( read_next( 1, buffer, 256 * KB ) == 256 * KB && is_right( buffer, 2 + i, 0, 256 * KB ) );
        assert( wine_nx_sd_read_open_file( 1, buffer, 9000, 70 * KB ) == 9000 && is_right( buffer, 2 + i, 70 * KB, 9000 ) );
        settle();
        close_file( 1 );
    }
    (void)node;
    assert( !card_refused );
    wine_nx_sd_ahead_stop();
}

/***********************************************************************
 * What the thread and the program tell each other, with the thread asleep and
 * the request under way made up
 */
static void under_way( const char *path, long long from, long long to )
{
    pthread_mutex_lock( &sd_cache_mutex );
    free( sd_ahead_path );
    sd_ahead_path = path ? strdup( path ) : NULL;
    sd_ahead_from = from;
    sd_ahead_to = to;
    sd_ahead_stale = 0;
    pthread_cond_broadcast( &sd_ahead_landed );
    pthread_mutex_unlock( &sd_cache_mutex );
}

static int is_stale(void)
{
    int stale;

    pthread_mutex_lock( &sd_cache_mutex );
    stale = sd_ahead_stale;
    sd_ahead_stale = 0;
    pthread_mutex_unlock( &sd_cache_mutex );
    return stale;
}

static struct sd_cache_file *file_of( int fd )
{
    struct sd_cache_file *file = sd_cache_find( sd_cache_files, &files[fd] );

    assert( file );
    return file;
}

static void *ends_later( void *arg )
{
    (void)arg;
    usleep( 20000 );
    under_way( NULL, 0, 0 );
    return NULL;
}

static void *closes_later( void *arg )
{
    (void)arg;
    usleep( 20000 );
    pthread_mutex_lock( &sd_cache_mutex );
    sd_cache_closed( &sd_cache_files, &sd_cache_pool, &files[1] );
    pthread_mutex_unlock( &sd_cache_mutex );
    under_way( NULL, 0, 0 );
    return NULL;
}

static void test_told(void)
{
    static const struct { long long offset, size; int waits; } reads[] =
    {
        /* Held are the first 128 KB, and under way are 256 KB to 512 KB. */
        { 0, 1000, 0 }, { 100 * KB, 100 * KB, 0 }, { 128 * KB, 200 * KB, 0 }, { 200 * KB, 100 * KB, 0 },
        { 256 * KB, 1000, 1 }, { 300 * KB, 500 * KB, 1 }, { 511 * KB, 1024, 1 }, { 512 * KB, 1000, 0 }, { 5 * MB, 10, 0 },
    };
    struct sd_ahead *way;
    struct sd_cache_file *file;
    long long from;
    pthread_t thread;
    unsigned int i, waits;
    size_t size;

    card_add_dir( "/s" );
    add_file( "/s/a.bin", 3 * MB, 1 );
    add_file( "/s/b.bin", 3 * MB, 2 );
    add_file( "/s/c.bin", 3 * MB, 3 );
    start( 1 );

    /* Every change to the file, or to a folder above it, is seen, wherever it
     * comes from. */
    under_way( "/s/a.bin", 1 * MB, 1 * MB + 256 * KB );
    open_file( 1, "/s/b.bin", O_RDWR | O_TRUNC );
    assert( devoptab_list[0]->write_r( _REENT, &files[1], "x", 1 ) == 1 );
    close_file( 1 );
    wine_nx_sd_cache_flush();
    open_file( 1, "/s/a.bin", O_RDONLY );
    assert( read_next( 1, buffer, 100 ) == 100 );
    close_file( 1 );
    assert( !is_stale() );
    open_file( 1, "/S/A.bin", O_WRONLY );  /* whatever it writes comes after this */
    assert( is_stale() );
    assert( !devoptab_list[0]->ftruncate_r( _REENT, &files[1], 3 * MB ) );
    assert( is_stale() );
    close_file( 1 );
    wine_nx_sd_cache_flush();
    is_stale();
    assert( !devoptab_list[0]->rename_r( _REENT, "/s/a.bin", "/s/d.bin" ) && is_stale() );
    assert( !devoptab_list[0]->rename_r( _REENT, "/s/d.bin", "/s/a.bin" ) && is_stale() );
    assert( !devoptab_list[0]->rename_r( _REENT, "/s", "/t" ) && is_stale() );
    assert( !devoptab_list[0]->rename_r( _REENT, "/t", "/s" ) && is_stale() );
    assert( !devoptab_list[0]->rename_r( _REENT, "/s/b.bin", "/s/e.bin" ) && !is_stale() );
    assert( !devoptab_list[0]->unlink_r( _REENT, "/s/e.bin" ) && !is_stale() );
    under_way( "/s/c.bin", 1 * MB, 1 * MB + 256 * KB );
    assert( !devoptab_list[0]->unlink_r( _REENT, "/s/c.bin" ) && is_stale() );

    /* A request that brought less than it asked for found the end of the file,
     * unless the file is another by now. */
    under_way( NULL, 0, 0 );
    open_file( 1, "/s/a.bin", O_RDONLY );
    file = file_of( 1 );
    file->size_known = file->told = file->size = 0;
    under_way( "/s/a.bin", 1 * MB, 1 * MB + 256 * KB );
    sd_ahead_stale = 1;
    sd_ahead_answered_locked( 1000 );
    sd_ahead_answered_locked( -1 );
    assert( !file->size_known && !file->no_ahead );
    sd_ahead_stale = 0;
    sd_ahead_answered_locked( 256 * KB );
    assert( !file->size_known );
    sd_ahead_answered_locked( 1000 );
    assert( file->size_known && file->size == 1 * MB + 1000 && !file->no_ahead && sd_ahead_may( file ) );
    sd_ahead_answered_locked( -1 );
    assert( file->no_ahead && !sd_ahead_may( file ) );
    under_way( NULL, 0, 0 );
    close_file( 1 );

    /* A read waits when the request brings the first byte it has not got. */
    open_file( 1, "/s/a.bin", O_RDONLY );
    assert( wine_nx_sd_read_open_file( 1, buffer, 10, 60 * KB ) == 10 );
    settle();
    assert( file_of( 1 )->lines[0].len == 128 * KB );
    pthread_mutex_lock( &sd_cache_mutex );
    sd_cache_shelf_forget( &sd_cache_pool, "/s/a.bin" );
    pthread_mutex_unlock( &sd_cache_mutex );
    for (i = 0; i < sizeof(reads) / sizeof(reads[0]); i++)
    {
        under_way( "/s/a.bin", 256 * KB, 512 * KB );
        waits = sd_ahead_waits;
        assert( !pthread_create( &thread, NULL, ends_later, NULL ) );
        pthread_mutex_lock( &sd_cache_mutex );
        assert( sd_ahead_wait_locked( file_of( 1 ), reads[i].offset, reads[i].size ) == file_of( 1 ) );
        assert( (int)(sd_ahead_waits - waits) == reads[i].waits && (sd_ahead_path ? 0 : 1) == reads[i].waits );
        pthread_mutex_unlock( &sd_cache_mutex );
        pthread_join( thread, NULL );
    }
    /* Nothing is left of the file when the program closed it meanwhile. */
    under_way( "/s/a.bin", 256 * KB, 512 * KB );
    assert( !pthread_create( &thread, NULL, closes_later, NULL ) );
    pthread_mutex_lock( &sd_cache_mutex );
    assert( !sd_ahead_wait_locked( file_of( 1 ), 256 * KB, 1000 ) );
    pthread_mutex_unlock( &sd_cache_mutex );
    pthread_join( thread, NULL );
    close_file( 1 );

    /* What a large read is about to ask the card for itself is not for the
     * thread to ask for as well. */
    open_file( 1, "/s/a.bin", O_RDONLY );
    pthread_mutex_lock( &sd_cache_mutex );
    way = &file_of( 1 )->ahead[0];
    way->reads = 5;
    way->size = 64 * KB;
    way->at = way->next = 384 * KB;
    way->want = 1 * MB;
    pthread_mutex_unlock( &sd_cache_mutex );
    assert( !sd_ahead_serve( &files[1], 384 * KB, buffer, 200 * KB ) );
    pthread_mutex_lock( &sd_cache_mutex );
    assert( way->next == 584 * KB );
    memset( way, 0, sizeof(*way) );
    pthread_mutex_unlock( &sd_cache_mutex );
    close_file( 1 );

    /* Of several files, the one whose reader is closest to the end of what
     * was read ahead for it comes first. */
    add_file( "/s/f.bin", 3 * MB, 1 );
    add_file( "/s/g.bin", 3 * MB, 1 );
    open_file( 1, "/s/a.bin", O_RDONLY );
    open_file( 2, "/s/f.bin", O_RDONLY );
    open_file( 3, "/s/g.bin", O_RDONLY );
    pthread_mutex_lock( &sd_cache_mutex );
    for (i = 1; i <= 3; i++)
    {
        file = file_of( (int)i );
        memset( file->ahead, 0, sizeof(file->ahead) );
        file->ahead[1].reads = 5;
        file->ahead[1].size = 64 * KB;
        file->ahead[1].at = i * MB;
        file->ahead[1].next = i * MB + (i == 2 ? 64 * KB : 256 * KB);
        file->ahead[1].want = i * MB + 600 * KB;
    }
    assert( sd_ahead_pick_locked( &way, &from, &size ) == file_of( 2 ) && way == &file_of( 2 )->ahead[1] );
    assert( from == 2 * MB + 64 * KB && size == 256 * KB );
    file_of( 3 )->ahead[1].next = 3 * MB + 4 * KB;
    assert( sd_ahead_pick_locked( &way, &from, &size ) == file_of( 3 ) );
    file_of( 3 )->no_ahead = 1;
    assert( sd_ahead_pick_locked( &way, &from, &size ) == file_of( 2 ) );
    for (i = 1; i <= 3; i++) memset( file_of( (int)i )->ahead, 0, sizeof(file->ahead) );
    assert( !sd_ahead_pick_locked( &way, &from, &size ) );
    pthread_mutex_unlock( &sd_cache_mutex );
    for (i = 1; i <= 3; i++) close_file( (int)i );

    /* A file that is open for writing too, which the card does not allow: not
     * read ahead, whichever came first. */
    for (i = 0; i < 2; i++)
    {
        struct card_node *node = card_find( "/s/f.bin" );
        int opens;

        open_file( 1, "/s/f.bin", i ? O_RDWR : O_RDONLY );
        assert( sd_ahead_may( file_of( 1 ) ) == !i );
        opens = node->opens;
        node->opens = node->writers = 0;
        open_file( 2, "/s/f.bin", i ? O_RDONLY : O_RDWR );
        assert( !sd_ahead_may( file_of( 1 ) ) && !sd_ahead_may( file_of( 2 ) ) );
        node->opens += opens;
        node->writers = 1;
        close_file( 1 );
        close_file( 2 );
    }
    wine_nx_sd_ahead_stop();
}

/* A file closed with the card still reading through its handle: when there is
 * no room to keep that, it is closed only after the card answered. */
static void test_closed_meanwhile(void)
{
    pthread_t thread;
    unsigned int i;

    add_file( "/game/data.bin", 3 * MB, 1 );
    start( 1 );
    stat_file( "/game/data.bin" );
    open_file( 1, "/game/data.bin", O_RDONLY );
    card_hold_ahead( 1 );
    assert( read_next( 1, buffer, 64 * KB ) == 64 * KB );
    wait_for_gate( 1 );
    for (i = 0; i < SD_KEPT_HANDLES; i++)
    {
        sd_kept[i].path = strdup( "/another" );
        sd_kept[i].opening = 1;
    }
    sd_kept_count = SD_KEPT_HANDLES;
    assert( !pthread_create( &thread, NULL, hold_open_gate, NULL ) );
    close_file( 1 );  /* the card in memory says so if it is too early */
    pthread_join( thread, NULL );
    for (i = 0; i < SD_KEPT_HANDLES; i++)
    {
        free( sd_kept[i].path );
        sd_kept[i].path = NULL;
        sd_kept[i].opening = 0;
    }
    sd_kept_count = 0;
    settle();
    wine_nx_sd_ahead_stop();
}

/* The file changes when the card has just answered, before the thread came to
 * keep what it brought: that is of the file as it was, and goes. */
static void test_changed_at_landing(void)
{
    static const char * const paths[] = { "/game/data.bin", "/game/more.bin" };
    unsigned int i, used;

    for (i = 0; i < 2; i++) add_file( paths[i], 3 * MB, 1 );
    start( 1 );
    for (i = 0; i < 2; i++)
    {
        stat_file( paths[i] );
        open_file( 1, paths[i], O_RDONLY );
        card_hold_ahead( 1 );
        assert( read_next( 1, buffer, 64 * KB ) == 64 * KB );
        wait_for_gate( 1 );
        close_file( 1 );
        pthread_mutex_lock( &sd_cache_mutex );
        assert( sd_kept_count == 1 && sd_ahead_reads( paths[i] ) );
        card_hold_ahead( 0 );
        sd_kept_close_locked( _REENT, paths[i] );  /* waits for the card */
        assert( sd_ahead_path && !sd_kept_count );
        if (i) sd_cache_shelf_forget( &sd_cache_pool, "/GAME" );
        used = sd_cache_pool.used;
        pthread_mutex_unlock( &sd_cache_mutex );
        settle();
        pthread_mutex_lock( &sd_cache_mutex );
        assert( i ? sd_cache_pool.used == used : sd_cache_pool.used > used );
        pthread_mutex_unlock( &sd_cache_mutex );
    }
    wine_nx_sd_ahead_stop();
}

/* A file nobody asked the size of: the first request that brings less than it
 * asked for says where it ends, and nothing is asked for behind that. */
static void test_unknown_size(void)
{
    struct card_node *node = add_file( "/game/data.bin", 2 * MB + 1000, 1 );
    unsigned int before;
    long long at = 0;
    ssize_t got;

    start( 1 );
    open_file( 1, "/game/data.bin", O_RDONLY );
    assert( !file_of( 1 )->size_known );
    while ((got = read_next( 1, buffer, 60 * KB )) > 0)
    {
        assert( is_right( buffer, 1, at, got ) );
        at += got;
        settle();
    }
    assert( at == (long long)node->size && file_of( 1 )->size == at );
    assert( asked( 0 ) <= 10 && brought( 0 ) < node->size + 64 * KB );
    before = asked( 0 );
    seek_to( 1, 0 );
    for (at = 0; (got = read_next( 1, buffer, 60 * KB )) > 0; at += got, settle()) assert( is_right( buffer, 1, at, got ) );
    assert( at == (long long)node->size && asked( 0 ) - before <= 10 );
    close_file( 1 );
    wine_nx_sd_ahead_stop();
}

/* A file someone writes too is not read ahead, nor one the card refuses. */
static void test_not_ahead(void)
{
    unsigned int i;

    add_file( "/game/a.bin", 3 * MB, 1 );
    add_file( "/game/b.bin", 3 * MB, 2 );
    add_file( "/game/c.bin", 3 * MB, 3 );
    start( 1 );
    for (i = 0; i < 3; i++) stat_file( i == 0 ? "/game/a.bin" : i == 1 ? "/game/b.bin" : "/game/c.bin" );
    card_forget_counts();
    open_file( 1, "/game/a.bin", O_RDWR );
    for (i = 0; i < 20; i++) assert( read_next( 1, buffer, 64 * KB ) == 64 * KB && is_right( buffer, 1, i * 64 * KB, 64 * KB ) );
    settle();
    assert( !asked( 0 ) && asked( 1 ) == 20 );
    close_file( 1 );

    /* The card fails: the program gets every byte all the same. */
    card_forget_counts();
    card_fail_ahead = 1;
    open_file( 1, "/game/b.bin", O_RDONLY );
    for (i = 0; i < 20; i++)
    {
        assert( read_next( 1, buffer, 64 * KB ) == 64 * KB && is_right( buffer, 2, i * 64 * KB, 64 * KB ) );
        settle();
    }
    assert( asked( 0 ) == 1 && asked( 1 ) == 20 );
    close_file( 1 );
    card_fail_ahead = 0;

    /* It gives less than asked for before the end of the file: as before, the
     * program is told of what came, and goes on. */
    card_forget_counts();
    card_most = 100 * KB;
    open_file( 1, "/game/c.bin", O_RDONLY );
    for (i = 0; i < 3 * MB;)
    {
        ssize_t got = read_next( 1, buffer, 64 * KB );

        assert( got > 0 && is_right( buffer, 3, i, got ) );
        i += got;
        settle();
    }
    close_file( 1 );
    card_most = 0;
    wine_nx_sd_ahead_stop();
}

/* Scattered reads ask the card for nothing more than they did. */
static void test_scattered(void)
{
    unsigned int i;

    add_file( "/game/a.bin", 60 * MB, 1 );
    start( 1 );
    stat_file( "/game/a.bin" );
    card_forget_counts();
    open_file( 1, "/game/a.bin", O_RDONLY );
    for (i = 0; i < 300; i++)
    {
        long long at = MB + (i * 7919ll % 300) * 200 * KB + i % 5;

        assert( wine_nx_sd_read_open_file( 1, buffer, i & 1 ? 3000 : 70 * KB, at ) > 0 );
        assert( is_right( buffer, 1, at, 3000 ) );
    }
    settle();
    assert( !asked( 0 ) );
    assert( asked( 1 ) <= 300 );
    close_file( 1 );
    wine_nx_sd_ahead_stop();
}

/* The pool goes by what is left of the heap also while the program reads in
 * large pieces alone, which come to it only through the thread. */
static void test_room(void)
{
    unsigned int i, most;

    add_file( "/game/data.bin", 30 * MB, 1 );
    start( 1 );
    stat_file( "/game/data.bin" );
    open_file( 1, "/game/data.bin", O_RDONLY );
    /* Much of it is left. */
    fake_heap_end = (char *)((uintptr_t)fake_heap_start + 4096ull * MB);
    for (i = 0; i < 4; i++, settle()) assert( read_next( 1, buffer, 500 * KB ) == 500 * KB );
    most = sd_cache_pool.max;
    assert( most > SD_CACHE_POOL_MIN + SD_CACHE_STEP );
    /* The program takes it: seen when it is looked at again, in 5 s. */
    fake_heap_end = fake_heap_start;
    for (i = 0; i < 4; i++, settle()) assert( read_next( 1, buffer, 500 * KB ) == 500 * KB );
    assert( sd_cache_pool.max == most );
    sd_cache_settled_at -= 5000000000ull;
    for (i = 0; i < 4; i++, settle()) assert( read_next( 1, buffer, 500 * KB ) == 500 * KB );
    assert( sd_cache_pool.max == SD_CACHE_POOL_MIN );
    close_file( 1 );
    wine_nx_sd_ahead_stop();
}

/* On the way out the thread ends, also with a request under way, and files are
 * read as before without it. */
static void test_stops(void)
{
    pthread_t thread;
    unsigned int i;

    add_file( "/game/data.bin", 3 * MB, 1 );
    start( 1 );
    stat_file( "/game/data.bin" );
    open_file( 1, "/game/data.bin", O_RDONLY );
    card_hold_ahead( 1 );
    assert( read_next( 1, buffer, 64 * KB ) == 64 * KB );
    wait_for_gate( 1 );
    assert( !pthread_create( &thread, NULL, hold_open_gate, NULL ) );
    wine_nx_sd_ahead_stop();
    pthread_join( thread, NULL );
    assert( sd_ahead_ended && !sd_ahead_path && !sd_ahead_on );
    card_forget_counts();
    for (i = 1; i < 30; i++) assert( read_next( 1, buffer, 64 * KB ) == 64 * KB && is_right( buffer, 1, i * 64 * KB, 64 * KB ) );
    assert( !asked( 0 ) && asked( 1 ) == 29 );
    close_file( 1 );
    wine_nx_sd_ahead_stop();  /* again is nothing */
    assert( !wine_nx_sd_ahead_start() );
}

/* Without the setting nothing changes: every read is the program's. */
static void test_off(void)
{
    unsigned int i;

    add_file( "/game/data.pk4", 3 * MB, 1 );
    start( 0 );
    open_file( 1, "/game/data.pk4", O_RDONLY );
    for (i = 0; i < 30; i++) assert( read_next( 1, buffer, 64 * KB ) == 64 * KB && is_right( buffer, 1, i * 64 * KB, 64 * KB ) );
    assert( !asked( 0 ) && asked( 1 ) == 30 && !sd_cache_pool.used );
    /* Chunks begin where they always did. */
    assert( wine_nx_sd_read_open_file( 1, buffer, 10, 100 * KB ) == 10 );
    assert( sd_cache_files->lines[0].start == 0 && sd_cache_files->lines[0].len == 128 * KB );
    close_file( 1 );
    wine_nx_sd_ahead_stop();
}

/***********************************************************************
 * Everything at once
 */
#define STRESS_FILES 6
#define STRESS_READERS 3
static struct { pthread_rwlock_t lock; unsigned int version; size_t size; char path[64]; } stress[STRESS_FILES];
static int stress_done;
static unsigned int stress_rounds = 400;

static unsigned int next_random( unsigned int *state )
{
    *state = *state * 1103515245u + 12345u;
    return *state >> 8;
}

static void *stress_reader( void *arg )
{
    unsigned int id = (unsigned int)(size_t)arg, state = id * 77 + 5, round;
    char *buf = malloc( 600 * KB );
    int fd = 10 + id;

    card_program = 1;
    for (round = 0; round < stress_rounds; round++)
    {
        unsigned int which = next_random( &state ) % STRESS_FILES, way = next_random( &state ) % 4, i, count;
        size_t step = way == 0 ? 64 * KB : way == 1 ? 4 * KB : way == 2 ? 300 * KB : 1 + next_random( &state ) % (90 * KB);
        long long at;

        pthread_rwlock_rdlock( &stress[which].lock );
        open_file( fd, stress[which].path, O_RDONLY );
        at = next_random( &state ) % 3 ? next_random( &state ) % stress[which].size : 0;
        seek_to( fd, at );
        count = 1 + next_random( &state ) % 20;
        for (i = 0; i < count; i++)
        {
            size_t left = at < (long long)stress[which].size ? stress[which].size - at : 0;
            ssize_t got;

            if (next_random( &state ) % 16 == 0) seek_to( fd, at = next_random( &state ) % stress[which].size );
            left = at < (long long)stress[which].size ? stress[which].size - at : 0;
            got = way == 3 && (i & 1) ? wine_nx_sd_read_open_file( fd, buf, step, at ) : read_next( fd, buf, step );
            assert( got == (ssize_t)(left < step ? left : step) );
            assert( is_right( buf, stress[which].version, at, got ) );
            if (!(way == 3 && (i & 1))) at += got;
            if (next_random( &state ) % 8 == 0) usleep( next_random( &state ) % 300 );
        }
        close_file( fd );
        pthread_rwlock_unlock( &stress[which].lock );
    }
    free( buf );
    return NULL;
}

/* Writes a file anew, or deletes and renames it, when no reader has it open:
 * the program may, whatever is kept or read ahead of it. */
static void *stress_writer( void *arg )
{
    char *buf = malloc( 3 * MB );
    unsigned int state = 99;
    int fd = 20;

    (void)arg;
    card_program = 1;
    while (!__atomic_load_n( &stress_done, __ATOMIC_ACQUIRE ))
    {
        unsigned int which = next_random( &state ) % STRESS_FILES, how = next_random( &state ) % 4;
        size_t done = 0, step;

        pthread_rwlock_wrlock( &stress[which].lock );
        stress[which].version++;
        stress[which].size = 1 * KB + next_random( &state ) % (2 * MB);
        fill( (unsigned char *)buf, stress[which].size, stress[which].version );
        if (how == 1) assert( !devoptab_list[0]->unlink_r( _REENT, stress[which].path ) );
        open_file( fd, how == 2 ? "/s/new.bin" : stress[which].path, O_WRONLY | O_CREAT | O_TRUNC );
        while (done < stress[which].size)
        {
            step = next_random( &state ) % 2 ? 200 : 200 * KB;
            if (step > stress[which].size - done) step = stress[which].size - done;
            if (step == 200 && done > 20 * KB) step = stress[which].size - done;
            assert( devoptab_list[0]->write_r( _REENT, &files[fd], buf + done, step ) == (ssize_t)step );
            done += step;
        }
        close_file( fd );
        if (how == 2)
        {
            assert( !devoptab_list[0]->unlink_r( _REENT, stress[which].path ) );
            assert( !devoptab_list[0]->rename_r( _REENT, "/s/new.bin", stress[which].path ) );
        }
        pthread_rwlock_unlock( &stress[which].lock );
        usleep( 1000 + next_random( &state ) % 2000 );
    }
    free( buf );
    return NULL;
}

static void *stress_flusher( void *arg )
{
    (void)arg;
    card_program = 1;
    while (!__atomic_load_n( &stress_done, __ATOMIC_ACQUIRE ))
    {
        wine_nx_sd_cache_flush();
        wine_nx_sd_cache_report_files();
        wine_nx_sd_cache_reclaim( 200 * KB );
        usleep( 3000 );
    }
    return NULL;
}

static void test_together(void)
{
    pthread_t readers[STRESS_READERS], writer, flusher;
    unsigned int i;

    card_add_dir( "/s" );
    for (i = 0; i < STRESS_FILES; i++)
    {
        pthread_rwlock_init( &stress[i].lock, NULL );
        stress[i].version = i * 1000;
        stress[i].size = 300 * KB + i * 350 * KB;
        snprintf( stress[i].path, sizeof(stress[i].path), "/s/%u.%s", i, i & 1 ? "pk4" : "bin" );
        add_file( stress[i].path, stress[i].size, stress[i].version );
    }
    start( 1 );
    for (i = 0; i < STRESS_READERS; i++) assert( !pthread_create( &readers[i], NULL, stress_reader, (void *)(size_t)i ) );
    assert( !pthread_create( &writer, NULL, stress_writer, NULL ) );
    assert( !pthread_create( &flusher, NULL, stress_flusher, NULL ) );
    for (i = 0; i < STRESS_READERS; i++) pthread_join( readers[i], NULL );
    __atomic_store_n( &stress_done, 1, __ATOMIC_RELEASE );
    pthread_join( writer, NULL );
    pthread_join( flusher, NULL );
    wine_nx_sd_ahead_stop();
    assert( asked( 0 ) );
}

/***********************************************************************
 * How long a level takes to load
 */
static double model( int ahead, double think, double scale )
{
    static const unsigned int sizes[] = { 3000, 700000, 22000, 90000, 9000, 40000, 5000, 1400000, 170000, 12345, 60000, 262144 };
    static struct entry entries[240];
    struct card_node *node = add_archive( "/base/pak000.pk4", entries, 240, sizes, 12 );
    unsigned long long begun, spent;
    unsigned int i;

    start( ahead );
    stat_file( "/base/pak000.pk4" );
    card_forget_counts();
    card_timed = scale;
    begun = card_now();
    for (i = 0; i < 80; i++) read_entry( 1, "/base/pak000.pk4", node, &entries[i * 77 % 240], think * scale );
    spent = card_now() - begun;
    card_timed = 0;
    printf( "  %s: %.0f ms; the program asked the card %u times for %llu KB, the thread %u times for %llu KB, "
            "%u waits of %.0f ms in all\n",
            ahead ? "read ahead " : "as it asks", spent / scale / 1e6, asked( 1 ), brought( 1 ) / KB, asked( 0 ),
            brought( 0 ) / KB, sd_ahead_waits, sd_ahead_wait_ns / scale / 1e6 );
    fflush( stdout );
    wine_nx_sd_ahead_stop();
    return spent / scale / 1e6;
}

static double model_think;
static void model_before(void) { model( 0, model_think, 1 ); }
static void model_after(void) { model( 1, model_think, 1 ); }

int main( int argc, char **argv )
{
    static const struct card_test tests[] =
    {
        { "headers", test_headers }, { "order", test_order }, { "archives", test_archives }, { "taken", test_taken },
        { "reads-ahead", test_reads_ahead }, { "archive", test_archive }, { "waits", test_waits },
        { "changes", test_changes }, { "told", test_told }, { "closed-meanwhile", test_closed_meanwhile },
        { "changed-at-landing", test_changed_at_landing }, { "unknown-size", test_unknown_size },
        { "not-ahead", test_not_ahead }, { "scattered", test_scattered }, { "room", test_room },
        { "stops", test_stops }, { "off", test_off }, { "together", test_together },
    };

    if (argc > 1 && !strcmp( argv[1], "model" ))
    {
        for (model_think = 3000; model_think <= 12000; model_think *= 2)
        {
            printf( "%.0f ms of its own work for every 64 KB:\n", model_think / 1000 );
            in_child( model_before );
            in_child( model_after );
        }
        return 0;
    }
    if (argc > 2) stress_rounds = atoi( argv[2] );
    return card_run( tests, sizeof(tests) / sizeof(tests[0]), argc > 1 ? argv[1] : NULL );
}
