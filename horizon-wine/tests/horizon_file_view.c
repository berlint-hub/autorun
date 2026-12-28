/* What goes back to a file from a program's view of it
 * (dlls/ntdll/unix/horizon_file_view.h): the pages it changed and no others,
 * nothing past the end of the file, and what the file refused again. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../dlls/ntdll/unix/horizon_file_view.h"

#define PAGE HORIZON_FILE_VIEW_PAGE
#define PAGES 40

static unsigned char file[PAGES * PAGE + PAGE];
static size_t file_size, largest;
static unsigned int writes, refuse;  /* refuse: the write with this number, from 1 */
static unsigned int written_pages[PAGES];

static int write_file( void *context, const void *data, size_t size, size_t offset )
{
    size_t i;

    assert( context == file );
    assert( !(offset % PAGE) && size && offset + size <= file_size );
    writes++;
    if (size > largest) largest = size;
    if (refuse && writes == refuse) return -1;
    memcpy( file + offset, data, size );
    for (i = offset / PAGE; i * PAGE < offset + size; i++) written_pages[i]++;
    return 0;
}

static void start( struct horizon_file_view *view, unsigned char *data, size_t pages, size_t size )
{
    size_t i;

    file_size = size;
    for (i = 0; i < sizeof(file); i++) file[i] = i < size ? (unsigned char)(i * 7 + i / 251) : 0xee;
    memset( data, 0, pages * PAGE );
    memcpy( data, file, size );
    horizon_file_view_init( view, data, size );
    writes = refuse = largest = 0;
    memset( written_pages, 0, sizeof(written_pages) );
}

/* Nothing behind the file's end was written. */
static void check_end( void )
{
    size_t i;

    for (i = file_size; i < sizeof(file); i++) assert( file[i] == 0xee );
}

int main( void )
{
    static unsigned char data[PAGES * PAGE], copy[HORIZON_FILE_VIEW_COPY], other[PAGES * PAGE];
    struct horizon_file_view view;
    unsigned int i, round, seed;
    size_t size;

    /* Only read: the file is left alone, whichever way it is asked. */
    start( &view, data, 3, 2 * PAGE + 5 );
    assert( !horizon_file_view_write( &view, (char *)data, 0, 3 * PAGE, NULL, write_file, file ) );
    assert( !horizon_file_view_write( &view, (char *)data, 0, 3 * PAGE, (char *)copy, write_file, file ) );
    assert( !writes );

    /* The page changed goes, whole, and the file does not grow: what the
     * program wrote behind its end stays in the view, as on Windows. */
    data[PAGE + 3] ^= 1;
    data[2 * PAGE + 4] ^= 1;
    data[2 * PAGE + 5] = 9;
    file[7] = 1;  /* something else wrote to a page the program did not touch */
    assert( horizon_file_view_write( &view, (char *)data, 0, 3 * PAGE, NULL, write_file, file ) == PAGE + 5 );
    assert( writes == 1 && file[7] == 1 && !memcmp( file + PAGE, data + PAGE, PAGE + 5 ) );
    check_end();
    /* It is the file's now. */
    assert( !horizon_file_view_write( &view, (char *)data, 0, 3 * PAGE, NULL, write_file, file ) );
    /* Written back to what it was, it is a change again. */
    data[PAGE + 3] ^= 1;
    assert( horizon_file_view_write( &view, (char *)data, 0, 3 * PAGE, NULL, write_file, file ) == PAGE );
    horizon_file_view_release( &view );
    assert( !view.sums && !view.size );

    /* Bytes swapped between two words, or two pages, are a change. */
    start( &view, data, 2, 2 * PAGE );
    memcpy( data, file + 8, 8 );
    memcpy( data + 8, file, 8 );
    memcpy( data + PAGE, file, PAGE );
    assert( horizon_file_view_write( &view, (char *)data, 0, 2 * PAGE, NULL, write_file, file ) == 2 * PAGE );
    assert( !memcmp( file, data, 2 * PAGE ) );
    horizon_file_view_release( &view );

    /* A part of the view, from its own start: the rest waits. */
    start( &view, data, 6, 6 * PAGE );
    data[0] ^= 1;
    data[2 * PAGE] ^= 1;
    data[5 * PAGE] ^= 1;
    assert( horizon_file_view_write( &view, (char *)data + 2 * PAGE, 2 * PAGE, 3 * PAGE, (char *)copy, write_file, file ) == PAGE );
    assert( writes == 1 && written_pages[2] == 1 && file[0] != data[0] && file[5 * PAGE] != data[5 * PAGE] );
    assert( !horizon_file_view_write( &view, (char *)data + 5 * PAGE, 6 * PAGE, PAGE, (char *)copy, write_file, file ) );
    assert( horizon_file_view_write( &view, (char *)data, 0, 6 * PAGE, (char *)copy, write_file, file ) == 2 * PAGE );
    horizon_file_view_release( &view );

    /* What the file refused goes the next time, and what it took does not. */
    start( &view, data, 5, 4 * PAGE + 100 );
    data[0] ^= 1;
    data[2 * PAGE] ^= 1;
    data[3 * PAGE] ^= 1;
    data[4 * PAGE] ^= 1;
    refuse = 2;
    assert( horizon_file_view_write( &view, (char *)data, 0, 5 * PAGE, (char *)copy, write_file, file ) == -1 );
    assert( writes == 2 && written_pages[0] == 1 && !written_pages[2] );
    refuse = 0;
    assert( horizon_file_view_write( &view, (char *)data, 0, 5 * PAGE, (char *)copy, write_file, file ) == 2 * PAGE + 100 );
    assert( written_pages[0] == 1 && written_pages[2] == 1 && written_pages[3] == 1 && written_pages[4] == 1 );
    check_end();
    horizon_file_view_release( &view );

    /* A long run goes in pieces of the copy, and whole from memory that nothing
     * writes to any more. */
    start( &view, data, PAGES, PAGES * PAGE - 1 );
    for (i = 0; i < PAGES; i++) data[i * PAGE] ^= 1;
    assert( horizon_file_view_write( &view, (char *)data, 0, PAGES * PAGE, (char *)copy, write_file, file ) == PAGES * PAGE - 1 );
    assert( writes == (PAGES * PAGE + sizeof(copy) - 1) / sizeof(copy) && largest == sizeof(copy) );
    for (i = 0; i < PAGES; i++) data[i * PAGE] ^= 1;
    writes = 0;
    assert( horizon_file_view_write( &view, (char *)data, 0, PAGES * PAGE, NULL, write_file, file ) == PAGES * PAGE - 1 );
    assert( writes == 1 && !memcmp( file, data, file_size ) );
    check_end();

    /* Without the sums all of it goes, and still not past the end. */
    free( view.sums );
    view.sums = NULL;
    writes = 0;
    assert( horizon_file_view_write( &view, (char *)data, 0, PAGES * PAGE, NULL, write_file, file ) == PAGES * PAGE - 1 );
    refuse = 2;
    assert( horizon_file_view_write( &view, (char *)data, 0, PAGES * PAGE, NULL, write_file, file ) == -1 );
    check_end();
    horizon_file_view_release( &view );

    /* A view past the end of the file, or of an empty one, has nothing of it. */
    start( &view, data, 2, 0 );
    data[0] = 1;
    assert( !horizon_file_view_write( &view, (char *)data, 0, 2 * PAGE, NULL, write_file, file ) && !writes );
    horizon_file_view_release( &view );

    /* Whatever is changed and in whatever order it is written: the file has
     * what the view has once all of it was, and only changed pages went. */
    for (round = 0, seed = 1; round < 400; round++)
    {
        const size_t pages = 1 + (size_t)rand_r( &seed ) % PAGES;

        size = pages * PAGE - (size_t)rand_r( &seed ) % PAGE;
        start( &view, data, pages, size );
        memcpy( other, data, sizeof(other) );
        for (i = 0; i < 12; i++)
        {
            size_t at = (size_t)rand_r( &seed ) % (pages * PAGE), from = (size_t)rand_r( &seed ) % pages;
            size_t count = 1 + (size_t)rand_r( &seed ) % pages;

            data[at] ^= 1 + (unsigned char)(rand_r( &seed ) % 255);
            if (i % 3) continue;
            if (count > pages - from) count = pages - from;
            assert( horizon_file_view_write( &view, (char *)data + from * PAGE, from * PAGE, count * PAGE,
                                             (char *)copy, write_file, file ) >= 0 );
            for (at = from * PAGE; at < size && at < (from + count) * PAGE; at++) assert( file[at] == data[at] );
        }
        assert( horizon_file_view_write( &view, (char *)data, 0, pages * PAGE, round % 2 ? NULL : (char *)copy,
                                         write_file, file ) >= 0 );
        assert( !memcmp( file, data, size ) );
        check_end();
        for (i = 0; i < pages; i++)
            assert( written_pages[i] ||
                    !memcmp( data + i * PAGE, other + i * PAGE, size - i * PAGE < PAGE ? size - i * PAGE : PAGE ) );
        horizon_file_view_release( &view );
    }
    puts( "PASS: file views: only changed pages go to the file, none past its end, refused ones again" );
    return 0;
}
