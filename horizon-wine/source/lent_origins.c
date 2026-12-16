/* Where heap pages that are still lent out at the end came from.
 *
 * The way back to the launcher goes through the loader, which refuses a heap
 * with a page that is not plain memory: a page still lent makes the runtime
 * close the application instead, and the console goes to the HOME menu. The
 * kernel only says that a page is borrowed, not who borrowed it. These wraps
 * note each call that lends heap pages -- a transfer memory, a code memory, the
 * mirror of a thread's stack, a mapping into this or another process -- with
 * the code that made it and when, and memory_left_behind_ex (runtime.c) names
 * the one that covers each page still held. Nothing here changes what the
 * calls do. */
#include <switch.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "runtime_symbols.h"

#define LENT_RECORDS 512

#define LENT_DEPTH 4

struct lent_record
{
    uint64_t addr, size, tick;
    uintptr_t callers[LENT_DEPTH];
    char kind;
};

static struct lent_record lent_records[LENT_RECORDS];
static unsigned int lent_next;

static int readable( uintptr_t address )
{
    MemoryInfo info;
    u32 page;

    if (!address || (address & 15)) return 0;
    if (R_FAILED( svcQueryMemory( &info, &page, address ) )) return 0;
    return (info.perm & Perm_R) && address + 16 <= info.addr + info.size;
}

/* The wrap's caller (a libnx function, mostly) and the frames above it, by
 * the frame records the AArch64 calling convention chains through x29. */
static void note( char kind, const void *addr, uint64_t size, uintptr_t caller, const uintptr_t *frame )
{
    unsigned int i = __atomic_fetch_add( &lent_next, 1, __ATOMIC_RELAXED ) % LENT_RECORDS, depth;
    struct lent_record *r = &lent_records[i];

    __atomic_store_n( &r->kind, 0, __ATOMIC_RELEASE );
    r->addr = (uintptr_t)addr;
    r->size = size;
    r->tick = armGetSystemTick();
    memset( r->callers, 0, sizeof(r->callers) );
    r->callers[0] = caller;
    /* frame is the wrap's own record: [0] the caller's frame, [1] our return. */
    for (depth = 1; depth < LENT_DEPTH && readable( (uintptr_t)frame ); depth++)
    {
        const uintptr_t *next = (const uintptr_t *)frame[0];

        if (!readable( (uintptr_t)next ) || next <= frame) break;
        r->callers[depth] = next[1];
        frame = next;
    }
    __atomic_store_n( &r->kind, kind, __ATOMIC_RELEASE );
}

#define CALLER ((uintptr_t)__builtin_extract_return_addr( __builtin_return_address( 0 ) )), \
               ((const uintptr_t *)__builtin_frame_address( 0 ))

extern Result __real_svcCreateTransferMemory( Handle *, void *, size_t, u32 );
Result __wrap_svcCreateTransferMemory( Handle *out, void *addr, size_t size, u32 permission )
{
    Result rc = __real_svcCreateTransferMemory( out, addr, size, permission );
    if (R_SUCCEEDED( rc )) note( 't', addr, size, CALLER );
    return rc;
}

extern Result __real_svcCreateCodeMemory( Handle *, void *, u64 );
Result __wrap_svcCreateCodeMemory( Handle *out, void *addr, u64 size )
{
    Result rc = __real_svcCreateCodeMemory( out, addr, size );
    if (R_SUCCEEDED( rc )) note( 'c', addr, size, CALLER );
    return rc;
}

extern Result __real_svcMapMemory( void *, void *, u64 );
Result __wrap_svcMapMemory( void *dst, void *src, u64 size )
{
    Result rc = __real_svcMapMemory( dst, src, size );
    if (R_SUCCEEDED( rc )) note( 'm', src, size, CALLER );
    return rc;
}

extern Result __real_svcMapProcessCodeMemory( Handle, u64, u64, u64 );
Result __wrap_svcMapProcessCodeMemory( Handle process, u64 dst, u64 src, u64 size )
{
    Result rc = __real_svcMapProcessCodeMemory( process, dst, src, size );
    if (R_SUCCEEDED( rc )) note( 'p', (void *)(uintptr_t)src, size, CALLER );
    return rc;
}

/* Says what made the region [addr, addr + size) borrowed: the newest record
 * that covers any of it. Returns 0 when nothing here lent it. */
int wine_nx_lent_origin( uint64_t addr, uint64_t size, char *out, size_t length )
{
    static const char *const kinds[] = { "transfer memory", "code memory", "a mirror (thread stack)",
                                         "process code memory" };
    unsigned int count = __atomic_load_n( &lent_next, __ATOMIC_RELAXED ), i, n;
    const struct lent_record *best = NULL;
    char where[LENT_DEPTH][96], chain[400];
    unsigned int depth;

    n = count < LENT_RECORDS ? count : LENT_RECORDS;
    for (i = 0; i < n; i++)
    {
        const struct lent_record *r = &lent_records[(count - 1 - i) % LENT_RECORDS];

        if (!__atomic_load_n( &r->kind, __ATOMIC_ACQUIRE )) continue;
        if (r->addr < addr + size && addr < r->addr + r->size) { best = r; break; }
    }
    if (!best) return 0;
    chain[0] = 0;
    for (depth = 0; depth < LENT_DEPTH && best->callers[depth]; depth++)
    {
        wine_nx_runtime_symbol( best->callers[depth], where[depth], sizeof(where[depth]) );
        snprintf( chain + strlen( chain ), sizeof(chain) - strlen( chain ), "%s%s", depth ? "<" : "", where[depth] );
    }
    snprintf( out, length, "%s of %lluKB at %010llx made at %.1f s by %s",
              best->kind == 't' ? kinds[0] : best->kind == 'c' ? kinds[1] : best->kind == 'm' ? kinds[2] : kinds[3],
              (unsigned long long)(best->size / 1024), (unsigned long long)best->addr,
              (double)armTicksToNs( best->tick ) / 1e9, chain );
    return 1;
}
