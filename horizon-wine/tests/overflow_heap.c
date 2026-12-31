/* The small allocations out of the aligned heap's holes: random ones against a
 * model, none overlapping or misaligned, and everything given back at the end. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "overflow_heap.h"

#define UNITS 512
#define LIVE  4000

int main(void)
{
    static struct backing_block blocks[UNITS];
    static struct { unsigned char *data; size_t size; } live[LIVE];
    struct overflow_heap overflow = {0};
    struct backing_heap heap;
    char *base = aligned_alloc( BACKING_UNIT, UNITS * BACKING_UNIT );
    unsigned int i, round, refused = 0;
    void *holes[UNITS / 2];
    size_t used;

    assert( base );
    backing_init( &heap, blocks, (uintptr_t)base, UNITS );
    /* The heap filled from end to end, every second block then given back:
     * nothing is left but holes. */
    for (i = 0; i < UNITS / 2; i++)
    {
        assert( backing_alloc( &heap, (uintptr_t)base, BACKING_UNIT, BACKING_UNIT ) );
        assert( (holes[i] = backing_alloc( &heap, (uintptr_t)base, BACKING_UNIT, BACKING_UNIT )) );
    }
    assert( !backing_alloc( &heap, (uintptr_t)base, BACKING_UNIT, 1 ) );
    assert( !overflow_alloc( &overflow, &heap, (uintptr_t)base, 16, 100 ) );
    for (i = 0; i < UNITS / 2; i++) backing_free( &heap, holes[i] );
    used = heap.used;

    srand( 1 );
    for (round = 0; round < 400000; round++)
    {
        i = rand() % LIVE;
        if (live[i].data)
        {
            size_t at;
            for (at = 0; at < live[i].size; at += 61) assert( live[i].data[at] == (unsigned char)i );
            if (overflow_owns( live[i].data ))
            {
                assert( overflow_size( live[i].data ) >= live[i].size );
                overflow_free( &overflow, &heap, live[i].data );
            }
            else
            {
                assert( backing_size( &heap, live[i].data ) >= live[i].size );
                backing_free( &heap, live[i].data );
            }
            live[i].data = NULL;
        }
        else
        {
            size_t alignment = (size_t)16 << rand() % 9;
            live[i].size = rand() % 100 ? 1 + rand() % (1 << rand() % 13) : 1 + rand() % (int)BACKING_UNIT;
            live[i].data = overflow_alloc( &overflow, &heap, (uintptr_t)base, alignment, live[i].size );
            if (!live[i].data) { refused++; continue; }
            assert( !((uintptr_t)live[i].data & (alignment - 1)) );
            memset( live[i].data, i, live[i].size );
        }
    }
    for (i = 0; i < LIVE; i++)
        if (live[i].data && overflow_owns( live[i].data )) overflow_free( &overflow, &heap, live[i].data );
        else if (live[i].data) backing_free( &heap, live[i].data );
    assert( heap.used == used && !overflow.slabs );
    for (i = 0; i < OVERFLOW_CLASSES; i++) assert( !overflow.partial[i] );
    free( base );
    printf( "overflow heap: small allocations from the holes, %u refused\n", refused );
    return 0;
}
