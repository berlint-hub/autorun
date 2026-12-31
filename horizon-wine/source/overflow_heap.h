#ifndef WINE_NX_OVERFLOW_HEAP_H
#define WINE_NX_OVERFLOW_HEAP_H

#include "backing_heap.h"

/* Small allocations out of the aligned heap's holes, for when newlib's heap has
 * grown up to it and has nothing left: the holes can still be hundreds of
 * megabytes. A slab is one unit cut into slots of a power of two, the first of
 * them its header; a slot's address is therefore never a unit's, as a block of
 * the aligned heap's own is, and always a multiple of its size. Everything here
 * is called with newlib's lock held. */
#define OVERFLOW_SHIFT_MIN 5
#define OVERFLOW_SHIFT_MAX 14
#define OVERFLOW_CLASSES   (OVERFLOW_SHIFT_MAX - OVERFLOW_SHIFT_MIN + 1)

struct overflow_slab
{
    struct overflow_slab *next, *previous;  /* among those of its class with a free slot */
    void *freed;                            /* slots given back */
    uint16_t used, fresh, shift;            /* fresh: the first slot never given out */
};

struct overflow_heap
{
    struct overflow_slab *partial[OVERFLOW_CLASSES];
    size_t slabs;
};

static inline int overflow_owns( const void *pointer )
{
    return ((uintptr_t)pointer & (BACKING_UNIT - 1)) != 0;
}

static inline struct overflow_slab *overflow_slab_of( const void *pointer )
{
    return (struct overflow_slab *)((uintptr_t)pointer & ~(uintptr_t)(BACKING_UNIT - 1));
}

static inline size_t overflow_size( const void *pointer )
{
    return (size_t)1 << overflow_slab_of( pointer )->shift;
}

static inline void overflow_link( struct overflow_heap *overflow, struct overflow_slab *slab )
{
    struct overflow_slab **head = &overflow->partial[slab->shift - OVERFLOW_SHIFT_MIN];

    slab->previous = NULL;
    if ((slab->next = *head)) slab->next->previous = slab;
    *head = slab;
}

static inline void overflow_unlink( struct overflow_heap *overflow, struct overflow_slab *slab )
{
    if (slab->previous) slab->previous->next = slab->next;
    else overflow->partial[slab->shift - OVERFLOW_SHIFT_MIN] = slab->next;
    if (slab->next) slab->next->previous = slab->previous;
}

/* A slot, or whole units for what no slot holds. */
static inline void *overflow_alloc( struct overflow_heap *overflow, struct backing_heap *heap,
                                    uintptr_t floor, size_t alignment, size_t size )
{
    unsigned int shift = OVERFLOW_SHIFT_MIN, slots;
    struct overflow_slab *slab;
    void *slot;

    if (!alignment || (alignment & (alignment - 1))) return NULL;
    if (!size) size = 1;
    if (size > (size_t)1 << OVERFLOW_SHIFT_MAX || alignment > (size_t)1 << OVERFLOW_SHIFT_MAX)
        return backing_alloc( heap, floor, alignment, size );
    while ((size_t)1 << shift < size || (size_t)1 << shift < alignment) shift++;
    slots = BACKING_UNIT >> shift;
    if (!(slab = overflow->partial[shift - OVERFLOW_SHIFT_MIN]))
    {
        if (!(slab = backing_alloc( heap, floor, BACKING_UNIT, BACKING_UNIT ))) return NULL;
        slab->freed = NULL;
        slab->used = 0;
        slab->shift = shift;
        slab->fresh = (sizeof(*slab) + ((size_t)1 << shift) - 1) >> shift;
        overflow_link( overflow, slab );
        overflow->slabs++;
    }
    if ((slot = slab->freed)) slab->freed = *(void **)slot;
    else slot = (char *)slab + ((size_t)slab->fresh++ << shift);
    slab->used++;
    if (!slab->freed && slab->fresh == slots) overflow_unlink( overflow, slab );
    return slot;
}

static inline void overflow_free( struct overflow_heap *overflow, struct backing_heap *heap, void *pointer )
{
    struct overflow_slab *slab = overflow_slab_of( pointer );
    int full = !slab->freed && slab->fresh == BACKING_UNIT >> slab->shift;

    *(void **)pointer = slab->freed;
    slab->freed = pointer;
    if (full) overflow_link( overflow, slab );
    if (--slab->used) return;
    overflow_unlink( overflow, slab );
    overflow->slabs--;
    backing_free( heap, slab );
}

#endif
