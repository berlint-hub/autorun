#include "config.h"
#include <errno.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include "ntstatus.h"
#define WIN32_NO_STATUS
#include "windef.h"
#include "winternl.h"
#include "wine/list.h"
#include "wine/unixlib.h"
#include "../fex/unixlib.h"
#include "fex_jit.h"

extern NTSTATUS wine_nx_set_fex_code_range( void *base, SIZE_T size, BOOL enable );
extern NTSTATUS wine_nx_fex_protect_code( void *base, BOOL enable );
extern int wine_nx_fex_exception_attach(void);
extern unsigned int wine_nx_virtual_get_guest_ctx(void);
extern unsigned int wine_nx_virtual_set_guest_ctx( unsigned int ctx );
static pthread_mutex_t allocation_lock = PTHREAD_MUTEX_INITIALIZER;

struct guest_code
{
    struct list entry;
    unsigned int ctx;
    void *rx;
    size_t size;
};

static struct list guest_code = LIST_INIT( guest_code );

static unsigned int amd64_guest_context(void)
{
    TEB *teb = NtCurrentTeb();
    return teb && !teb->WowTebOffset ? wine_nx_virtual_get_guest_ctx() : 0;
}

static NTSTATUS unsupported( void *args )
{
    (void)args;
    return STATUS_NOT_SUPPORTED;
}

static NTSTATUS query( void *args )
{
    struct wine_nx_fex_query *p = args;
    /* A FEX built before the engine views asks for the version before them. */
    if (!p || p->size != sizeof(*p) ||
        (p->version != WINE_NX_FEX_ABI_VERSION && p->version != WINE_NX_FEX_ABI_ENGINE_VIEWS))
        return STATUS_REVISION_MISMATCH;
    return wine_nx_fex_exception_attach() ? STATUS_NO_MEMORY : STATUS_SUCCESS;
}

static NTSTATUS attach_thread( void *args )
{
    (void)args;
    return wine_nx_fex_exception_attach() ? STATUS_NO_MEMORY : STATUS_SUCCESS;
}

static NTSTATUS protect_code( void *args )
{
    struct wine_nx_fex_protection *p = args;
    if (!p || p->enable > 1) return STATUS_INVALID_PARAMETER;
    return wine_nx_fex_protect_code( (void *)(uintptr_t)p->address, p->enable );
}

static NTSTATUS allocate_engine_view( void *args )
{
    struct wine_nx_fex_engine_view *p = args;
    MEM_ADDRESS_REQUIREMENTS requirements = {0};
    MEM_EXTENDED_PARAMETER parameter = {0};
    unsigned int previous;
    ULONG type = MEM_RESERVE | MEM_TOP_DOWN;
    NTSTATUS status;
    SIZE_T size;
    void *base;

    if (!p || !p->size || p->size > SIZE_MAX || p->commit > 1 || p->wide > 1) return STATUS_INVALID_PARAMETER;
    size = p->size;
    base = (void *)(uintptr_t)p->address;
    if (p->commit) type |= MEM_COMMIT;
    if (p->wide && !base)
    {
        requirements.LowestStartingAddress = (void *)(uintptr_t)0x100000000ull;
        parameter.Type = MemExtendedParameterAddressRequirements;
        parameter.Pointer = &requirements;
    }
    previous = wine_nx_virtual_set_guest_ctx( amd64_guest_context() );
    status = NtAllocateVirtualMemoryEx( NtCurrentProcess(), &base, &size, type, PAGE_READWRITE,
                                         parameter.Type ? &parameter : NULL, !!parameter.Type );
    wine_nx_virtual_set_guest_ctx( previous );
    if (!status) p->address = (uintptr_t)base;
    return status;
}

static NTSTATUS allocate( void *args )
{
    struct wine_nx_fex_memory *p = args;
    struct guest_code *code = NULL;
    unsigned int ctx = amd64_guest_context();
    void *rx, *rw;
    NTSTATUS status;
    int error;

    if (!p || !p->size || (p->size & 4095)) return STATUS_INVALID_PARAMETER;
    p->rx = p->rw = 0;
    if (ctx && !(code = malloc( sizeof(*code) ))) return STATUS_NO_MEMORY;
    pthread_mutex_lock( &allocation_lock );
    error = wine_nx_fex_jit_create( p->size, &rx, &rw );
    if (error)
    {
        free( code );
        pthread_mutex_unlock( &allocation_lock );
        return error == EINVAL ? STATUS_INVALID_PARAMETER : STATUS_NO_MEMORY;
    }
    status = wine_nx_set_fex_code_range( rx, p->size, TRUE );
    if (status)
    {
        wine_nx_fex_jit_close( rx );
        free( code );
        pthread_mutex_unlock( &allocation_lock );
        return status;
    }
    if (code)
    {
        code->ctx = ctx;
        code->rx = rx;
        code->size = p->size;
        list_add_head( &guest_code, &code->entry );
    }
    p->rx = (ULONG_PTR)rx;
    p->rw = (ULONG_PTR)rw;
    pthread_mutex_unlock( &allocation_lock );
    return STATUS_SUCCESS;
}

static NTSTATUS release_code_locked( void *rx, size_t size )
{
    NTSTATUS status;

    if (wine_nx_fex_jit_size( rx ) != size) return STATUS_INVALID_PARAMETER;
    if ((status = wine_nx_set_fex_code_range( rx, size, FALSE ))) return status;
    if (wine_nx_fex_jit_close( rx ))
    {
        wine_nx_set_fex_code_range( rx, size, TRUE );
        return STATUS_UNSUCCESSFUL;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS release( void *args )
{
    struct wine_nx_fex_memory *p = args;
    struct guest_code *code;
    NTSTATUS status;
    void *rx;

    if (!p || !p->size || !p->rx) return STATUS_INVALID_PARAMETER;
    rx = (void *)(ULONG_PTR)p->rx;
    pthread_mutex_lock( &allocation_lock );
    status = release_code_locked( rx, p->size );
    if (!status)
        LIST_FOR_EACH_ENTRY( code, &guest_code, struct guest_code, entry )
            if (code->rx == rx)
            {
                list_remove( &code->entry );
                free( code );
                break;
            }
    pthread_mutex_unlock( &allocation_lock );
    return status;
}

void wine_nx_fex_release_guest_code( unsigned int ctx )
{
    struct guest_code *code, *next;

    pthread_mutex_lock( &allocation_lock );
    LIST_FOR_EACH_ENTRY_SAFE( code, next, &guest_code, struct guest_code, entry )
        if (code->ctx == ctx && !release_code_locked( code->rx, code->size ))
        {
            list_remove( &code->entry );
            free( code );
        }
    pthread_mutex_unlock( &allocation_lock );
}

static NTSTATUS flush( void *args )
{
    struct wine_nx_fex_memory *p = args;
    if (!p || wine_nx_fex_jit_flush( (void *)(ULONG_PTR)p->rx, p->size )) return STATUS_INVALID_PARAMETER;
    return STATUS_SUCCESS;
}

static NTSTATUS heap_allocate( void *args )
{
    struct wine_nx_fex_heap *p = args;
    void *pointer;
    if (!p || !p->size || p->size > SIZE_MAX || p->zero > 1) return STATUS_INVALID_PARAMETER;
    pointer = p->zero ? calloc( 1, p->size ) : malloc( p->size );
    p->pointer = (ULONG_PTR)pointer;
    return pointer ? STATUS_SUCCESS : STATUS_NO_MEMORY;
}

static NTSTATUS heap_reallocate( void *args )
{
    struct wine_nx_fex_heap *p = args;
    void *pointer;
    if (!p || !p->size || p->size > SIZE_MAX || p->zero) return STATUS_INVALID_PARAMETER;
    pointer = realloc( (void *)(ULONG_PTR)p->pointer, p->size );
    if (!pointer) return STATUS_NO_MEMORY;
    p->pointer = (ULONG_PTR)pointer;
    return STATUS_SUCCESS;
}

static NTSTATUS heap_free( void *args )
{
    struct wine_nx_fex_heap *p = args;
    if (!p) return STATUS_INVALID_PARAMETER;
    free( (void *)(ULONG_PTR)p->pointer );
    p->pointer = 0;
    return STATUS_SUCCESS;
}

struct wine_nx_fex_stats_area
{
    void *base;
    UINT32 map_size;
    UINT32 max_size;
};

void *wine_nx_fex_stats_base;
UINT32 wine_nx_fex_stats_size;

static NTSTATUS stats_area( void *args )
{
    struct wine_nx_fex_stats_area *p = args;
    void *base;

    if (!p || !p->max_size || (p->max_size & 4095) || p->map_size > p->max_size) return STATUS_INVALID_PARAMETER;
    if (!p->base)
    {
        if (__atomic_load_n( &wine_nx_fex_stats_base, __ATOMIC_ACQUIRE )) return STATUS_INTERNAL_ERROR;
        if (!(base = aligned_alloc( 4096, p->max_size ))) return STATUS_NO_MEMORY;
        memset( base, 0, p->max_size );
        p->base = base;
        __atomic_store_n( &wine_nx_fex_stats_size, p->map_size, __ATOMIC_RELEASE );
        __atomic_store_n( &wine_nx_fex_stats_base, base, __ATOMIC_RELEASE );
        return STATUS_SUCCESS;
    }
    if (p->base != __atomic_load_n( &wine_nx_fex_stats_base, __ATOMIC_ACQUIRE )) return STATUS_INVALID_PARAMETER;
    __atomic_store_n( &wine_nx_fex_stats_size, p->map_size, __ATOMIC_RELEASE );
    return STATUS_SUCCESS;
}

static NTSTATUS stats_delete( void *args )
{
    (void)args;
    return STATUS_SUCCESS;
}

const unixlib_entry_t wine_nx_fex_unix_funcs[] =
{
    unsupported, unsupported, unsupported, unsupported, stats_area, stats_delete, unsupported,
    query, allocate, release, flush, attach_thread, heap_allocate, heap_reallocate, heap_free, protect_code,
    allocate_engine_view
};

C_ASSERT( sizeof(struct wine_nx_fex_query) == 8 );
C_ASSERT( sizeof(struct wine_nx_fex_memory) == 24 );
C_ASSERT( sizeof(struct wine_nx_fex_heap) == 24 );
C_ASSERT( sizeof(struct wine_nx_fex_protection) == 16 );
C_ASSERT( sizeof(struct wine_nx_fex_engine_view) == 32 );
C_ASSERT( sizeof(struct wine_nx_fex_stats_area) == 16 );
