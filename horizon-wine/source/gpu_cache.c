/* Copyright 2026 Wine-NX contributors. LGPL-2.1-or-later. */
#include <stdint.h>
#include <switch.h>

/* What the GPU wrote, made visible to the CPU without the kernel. From
 * qret/autorun.
 *
 * Before the CPU reads what the GPU wrote to memory it caches, the lines it
 * holds of it have to go. Mesa does that with svcInvalidateProcessDataCache
 * (nouveau_horizon_memory_sync_from_gpu: query results, buffers and textures
 * read back). For the calling process Mesosphere takes the page table's
 * general lock for the call, as every mapping and change of permissions does
 * (FEX's code, Wine's memory), checks the memory's state, and walks the lines
 * with dc ivac (KPageTableBase::InvalidateCurrentProcessDataCache). The same
 * walk is open to the process itself with dc civac (armDCacheFlush): no kernel
 * entry, and no wait for that lock. In DmC, qret measured, the call took 3 to
 * 9 % of the rendering thread.
 *
 * The two differ in a line the CPU changed and has not written back: dc ivac
 * drops it, dc civac writes it. Mesa writes a buffer's lines back before it
 * hands the buffer to the GPU, and Vulkan forbids a program to write what the
 * GPU writes, so none of those lines holds what the GPU has since changed;
 * one the CPU wrote beside it, in another part of the same buffer, was lost
 * with dc ivac and is kept with dc civac.
 *
 * gpu-cache-el0=false in settings.json goes back to the kernel. */
int wine_nx_gpu_cache_el0 = 1;

extern Result __real_svcInvalidateProcessDataCache( Handle process, uintptr_t address, size_t size );

Result __wrap_svcInvalidateProcessDataCache( Handle process, uintptr_t address, size_t size )
{
    /* Mesa names the process by its real handle, not by the pseudo one. */
    if (!wine_nx_gpu_cache_el0 || !size || (process != envGetOwnProcessHandle() && process != CUR_PROCESS_HANDLE))
        return __real_svcInvalidateProcessDataCache( process, address, size );
    armDCacheFlush( (void *)address, size );
    return 0;
}
