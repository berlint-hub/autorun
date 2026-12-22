#ifndef HORIZON_HEAP_BLOCKS_H
#define HORIZON_HEAP_BLOCKS_H

/* Memory of the program's that lies in the runtime's own heap.
 *
 * In a 32-bit address space the kernel's heap region is 2 GB of the 4, and the
 * kernel maps nothing else into it. What is left around it is in pieces, the
 * largest some 300 to 600 MB: DiRT reserves 640 MB at once as it starts, was
 * refused and died of it, with 1.8 GB of the heap unused. The kernel does let
 * the permission of heap pages be changed where they are, which is all a
 * reservation needs. A block is taken from the heap whole, so unlike other
 * reservations it costs its memory at once: virtual.c asks for one only when
 * no free range is large enough.
 *
 * svcSetMemoryPermission takes a range only when all of it has one state, so
 * the state of every page is kept here, and changes go out in runs. Heap memory
 * is not cleared: a page is cleared when it is first made accessible, and again
 * after a decommit. The caller holds a lock of its own around every call. */

#define HEAP_BLOCK_PAGE     0x1000u
#define HEAP_BLOCK_PERM     0x03u  /* Perm_R, Perm_W as the kernel has them */
#define HEAP_BLOCK_CLEAR    0x04u  /* to be cleared before the program sees it */
#define HEAP_BLOCK_RELEASED 0x08u  /* given up by the program */

struct horizon_heap_block
{
    struct horizon_heap_block *next;
    char *base;
    size_t size;
    size_t released;          /* pages */
    unsigned char *pages;
};

static struct horizon_heap_block *horizon_heap_blocks;

/* The block holding part of the range; *whole says whether it holds all of it. */
static struct horizon_heap_block *heap_block_find( const void *addr, size_t size, int *whole )
{
    const char *start = addr;
    struct horizon_heap_block *block;

    for (block = horizon_heap_blocks; block; block = block->next)
    {
        if (start >= block->base + block->size || block->base >= start + size) continue;
        *whole = start >= block->base && size <= (size_t)(block->base + block->size - start);
        return block;
    }
    return NULL;
}

/* One permission for pages first to end, in runs of one permission each. A run
 * the kernel refuses (lent to a device or a service) keeps what it had. */
static int heap_block_permission( struct horizon_heap_block *block, size_t first, size_t end, unsigned int perm )
{
    size_t run, i;
    int ret = 0;

    for (; first < end; first = run)
    {
        unsigned int old = block->pages[first] & HEAP_BLOCK_PERM;

        for (run = first + 1; run < end && (block->pages[run] & HEAP_BLOCK_PERM) == old; run++) ;
        if (old == perm) continue;
        if (R_FAILED( svcSetMemoryPermission( block->base + first * HEAP_BLOCK_PAGE,
                                              (run - first) * HEAP_BLOCK_PAGE, perm ) ))
        {
            ret = -1;
            continue;
        }
        for (i = first; i < run; i++) block->pages[i] = (block->pages[i] & ~HEAP_BLOCK_PERM) | perm;
    }
    return ret;
}

/* mprotect: perm 0, Perm_R or Perm_Rw. */
static int heap_block_protect( struct horizon_heap_block *block, void *addr, size_t size, unsigned int perm )
{
    size_t first = ((char *)addr - block->base) / HEAP_BLOCK_PAGE, end = first + size / HEAP_BLOCK_PAGE, i, run;

    for (i = first; i < end; i++) if (block->pages[i] & HEAP_BLOCK_RELEASED) return -1;
    if (perm)
        for (i = first; i < end; i = run)
        {
            run = i + 1;
            if (!(block->pages[i] & HEAP_BLOCK_CLEAR)) continue;
            while (run < end && (block->pages[run] & HEAP_BLOCK_CLEAR)) run++;
            if (heap_block_permission( block, i, run, Perm_Rw )) return -1;
            memset( block->base + i * HEAP_BLOCK_PAGE, 0, (run - i) * HEAP_BLOCK_PAGE );
            for (size_t page = i; page < run; page++) block->pages[page] &= ~HEAP_BLOCK_CLEAR;
        }
    return heap_block_permission( block, first, end, perm );
}

/* New pages in place of the old: a decommit, for perm 0. */
static int heap_block_renew( struct horizon_heap_block *block, void *addr, size_t size, unsigned int perm )
{
    size_t first = ((char *)addr - block->base) / HEAP_BLOCK_PAGE, end = first + size / HEAP_BLOCK_PAGE, i;

    for (i = first; i < end; i++) if (block->pages[i] & HEAP_BLOCK_RELEASED) return -1;
    for (i = first; i < end; i++) block->pages[i] |= HEAP_BLOCK_CLEAR;
    return heap_block_protect( block, addr, size, perm );
}

/* A block of size bytes, inaccessible; NULL when the heap has none, or the
 * kernel would not change its permission. */
static struct horizon_heap_block *heap_block_create( size_t size, size_t align )
{
    struct horizon_heap_block *block = calloc( 1, sizeof(*block) );
    size_t count = size / HEAP_BLOCK_PAGE;

    if (!block) return NULL;
    if ((block->pages = malloc( count )) && (block->base = memalign( align, size )))
    {
        block->size = size;
        memset( block->pages, Perm_Rw | HEAP_BLOCK_CLEAR, count );
        if (!heap_block_permission( block, 0, count, Perm_None ))
        {
            block->next = horizon_heap_blocks;
            horizon_heap_blocks = block;
            return block;
        }
        free( block->base );  /* one run, so nothing of it was changed */
    }
    free( block->pages );
    free( block );
    return NULL;
}

/* munmap. The memory goes back to the heap with the block's last page; one the
 * kernel will not make plain again is kept out of the heap instead. */
static void heap_block_release( struct horizon_heap_block *block, void *addr, size_t size )
{
    size_t first = ((char *)addr - block->base) / HEAP_BLOCK_PAGE, end = first + size / HEAP_BLOCK_PAGE, i;
    struct horizon_heap_block **link;

    heap_block_permission( block, first, end, Perm_None );
    for (i = first; i < end; i++)
    {
        if (block->pages[i] & HEAP_BLOCK_RELEASED) continue;
        block->pages[i] |= HEAP_BLOCK_RELEASED;
        block->released++;
    }
    if (block->released * HEAP_BLOCK_PAGE < block->size) return;
    if (heap_block_permission( block, 0, block->size / HEAP_BLOCK_PAGE, Perm_Rw )) return;
    for (link = &horizon_heap_blocks; *link != block; link = &(*link)->next) ;
    *link = block->next;
    free( block->base );
    free( block->pages );
    free( block );
}

/* At the program's end: the loader starts the next one in this process with the
 * heap whole again, and it would fault on a page left inaccessible. */
static unsigned int heap_blocks_make_plain(void)
{
    struct horizon_heap_block *block;
    unsigned int failed = 0;

    for (block = horizon_heap_blocks; block; block = block->next)
        if (heap_block_permission( block, 0, block->size / HEAP_BLOCK_PAGE, Perm_Rw )) failed++;
    return failed;
}

#endif
