#!/usr/bin/env python3
"""The profiler finds the block a FEX thread is in, and soon.

FEX's blocks need not tell the thread's state which of them runs: a block that
is entered by a call's return never did, and one without its suspend check
(FEX_LAZYSUSPENDCHECKS) never does. The profiler looks back from the PC to the
two instructions that name the block then, while the thread stands still, so it
remembers where it found them (source/thread_profile.c). Here its functions
look through code memory full of blocks laid out as FEX lays them out:

- every PC in a block gives that block and the guest instruction it belongs to,
  whether the block names itself at its beginning or at each of its entries,
  in a 32-bit program's register or a 64-bit one's, the first time and again;
- the second time nothing is looked through;
- code memory cleared and filled with other blocks gives those, whatever was
  remembered;
- a PC in a DLL is not looked back from at all."""
from pathlib import Path
import os
import re
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
wine = root / "horizon-wine"
source = (wine / "source/thread_profile.c").read_text()
compiler = os.environ.get("WINE_NX_HOST_CC", "clang")


def definition(start):
    """The function whose first line begins with start."""
    match = re.search("^" + re.escape(start) + r"[^;]*?\n\{", source, re.M)
    assert match, start
    pos, depth = match.end(), 1
    while depth:
        depth += (source[pos] == "{") - (source[pos] == "}")
        pos += 1
    return source[match.start():pos] + "\n"


defines = "\n".join(re.findall(r"^#define NX_PROF_FEX_\w+ .*", source, re.M))
found = re.search(r"^static struct nx_prof_fex_found\n\{.*?^\} fex_found\[NX_PROF_FEX_FOUND\];", source, re.M | re.S)
assert found, "what the profiler remembers"
fixture = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "thread_profile.h"
typedef uint32_t u32, Result;
typedef struct { uint64_t addr, size; u32 type, attr, perm; } MemoryInfo;
enum { Perm_R = 1, MemType_Unmapped = 0, MemType_ModuleCodeStatic = 8, MemType_ModuleCodeMutable = 9,
       MemType_CodeReadOnly = 0x14 };
#define R_FAILED(rc) (!!(rc))
''' + defines + "\n" + found.group(0) + r'''

#define CODE_SIZE 0x100000
static uint8_t *code;
static u32 code_type = MemType_CodeReadOnly;
static unsigned int words;

static Result svcQueryMemory( MemoryInfo *info, u32 *page, uint64_t address )
{
    *page = 0;
    memset( info, 0, sizeof(*info) );
    if (address - (uintptr_t)code >= CODE_SIZE)
    {
        info->addr = address & ~0xfffull;
        info->size = 0x1000;
        return 0;
    }
    info->addr = (uintptr_t)code;
    info->size = CODE_SIZE;
    info->type = code_type;
    info->perm = Perm_R;
    return 0;
}

static uint64_t read_word( uint64_t address )
{
    uint64_t value;
    assert( address - (uintptr_t)code <= CODE_SIZE - sizeof(value) );
    memcpy( &value, (void *)(uintptr_t)address, sizeof(value) );
    return value;
}
static uint32_t read_word32( uint64_t address )
{
    uint32_t value;
    assert( address - (uintptr_t)code <= CODE_SIZE - sizeof(value) );
    memcpy( &value, (void *)(uintptr_t)address, sizeof(value) );
    words++;
    return value;
}
static int in_runtime( uint64_t address ) { (void)address; return 0; }
''' + "".join(definition("static " + name) for name in (
    "int readable_size(", "int readable(", "size_t nx_prof_vl64pair_size(", "size_t nx_prof_vl64pair(",
    "int fex_block_pc_to_x86(", "int fex_stores_header(", "int64_t fex_header_offset(", "int fex_header_to_x86(",
    "int fex_scan_to_x86(")) + r'''

/* What a PC should give. */
static struct { uint64_t block; uint32_t guest; } truth[CODE_SIZE / 4];
static uint32_t state = 1;
static uint32_t random_below( uint32_t n )
{
    state ^= state << 13; state ^= state >> 17; state ^= state << 5;
    return state % n;
}
static void put32( uint64_t at, uint32_t value ) { memcpy( (void *)(uintptr_t)at, &value, sizeof(value) ); }
static void put64( uint64_t at, uint64_t value ) { memcpy( (void *)(uintptr_t)at, &value, sizeof(value) ); }
/* The register FEX uses for it: x0 in a 32-bit program, x10 in a 64-bit one. */
static uint32_t name_register;
static void name_block( uint64_t at, uint64_t block )
{
    uint32_t offset = (uint32_t)(block - at) & 0x1fffff;
    put32( at, 0x10000000u | ((offset & 3) << 29) | ((offset >> 2) << 5) | name_register );
    put32( at + 4, 0xf9000380u | name_register );
}

/* The whole of the code memory full of blocks; how many. */
static unsigned int fill( int entries_name_it )
{
    uint64_t at = (uintptr_t)code, end = at + CODE_SIZE;
    unsigned int count = 0, i;

    memset( truth, 0, sizeof(truth) );
    for (i = 0; i < CODE_SIZE / 4; i++) put32( at + i * 4, 0xd503201f );
    for (;;)
    {
        uint32_t size = 16 + random_below( count % 7 ? 900 : 20000 ) * 4, guest = 0x401000 + random_below( 0x100000 ), pieces = 0;
        uint64_t tail = (at + size + 7) & ~7ull, entry = tail + 40, pc, host;
        uint8_t *pair;

        if (entry + size + 16 > end) break;
        put32( at, (uint32_t)(tail - at) );
        name_block( at + 4, at );
        put64( tail, size );
        put64( tail + NX_PROF_FEX_TAIL_RIP, guest );
        put32( tail + NX_PROF_FEX_TAIL_ENTRY_OFFSET, 40 );
        pair = (uint8_t *)(uintptr_t)entry;
        /* As FEX does it: by how much the host's and the guest's place go on. */
        for (pc = host = at; host < at + size;)
        {
            uint32_t arm = 4 * (1 + random_below( 16 )), rip = 1 + random_below( 8 );

            if (host + arm > at + size) break;
            *pair++ = (uint8_t)(((rip - 1) << 4) | (arm / 4 - 1));
            host += arm;
            for (; pc < host; pc += 4)
            {
                truth[(pc - (uintptr_t)code) / 4].block = at;
                truth[(pc - (uintptr_t)code) / 4].guest = guest;
            }
            guest += rip;
            pieces++;
        }
        for (; pc < at + size; pc += 4)
        {
            truth[(pc - (uintptr_t)code) / 4].block = at;
            truth[(pc - (uintptr_t)code) / 4].guest = guest;
        }
        put32( tail + NX_PROF_FEX_TAIL_ENTRIES, pieces );
        if (entries_name_it)
            for (pc = at + 32 + random_below( 64 ) * 4; pc + 8 < at + size; pc += 32 + random_below( 2000 ) * 4)
                name_block( pc, at );
        at = ((uintptr_t)pair + 15) & ~15ull;
        count++;
    }
    return count;
}

static void look( unsigned int samples, unsigned int *again_words )
{
    unsigned int i;

    *again_words = 0;
    for (i = 0; i < samples; i++)
    {
        uint32_t slot = random_below( CODE_SIZE / 4 );
        uint64_t pc = (uintptr_t)code + slot * 4ull, start = 0;
        uintptr_t x86 = 0;
        int ok;

        /* Not the header and the two instructions that name the block. */
        if (truth[slot].block && pc < truth[slot].block + 12) continue;
        ok = fex_scan_to_x86( pc, &x86, &start );
        assert( ok == !!truth[slot].block );
        if (!ok) continue;
        assert( start == truth[slot].block && x86 == truth[slot].guest );
        x86 = start = 0;
        words = 0;
        assert( fex_scan_to_x86( pc, &x86, &start ) );
        assert( start == truth[slot].block && x86 == truth[slot].guest );
        if (words > *again_words) *again_words = words;
    }
}

int main(void)
{
    unsigned int round, blocks, again, most = 0;
    uintptr_t x86;
    uint64_t start;

    code = aligned_alloc( 0x1000, CODE_SIZE );
    assert( code );
    for (round = 0; round < 12; round++)
    {
        name_register = round & 2 ? 10 : 0;
        blocks = fill( round & 1 );
        assert( blocks > 50 );
        look( 5000, &again );
        if (again > most) most = again;
    }
    /* The two instructions and what the block's header and tail say. */
    assert( most <= 6 );
    code_type = MemType_ModuleCodeStatic;
    words = 0;
    assert( !fex_scan_to_x86( (uintptr_t)code + CODE_SIZE / 2, &x86, &start ) && !words );
    printf( "blocks found by the profiler: all right, at most %u words read when a place comes again\n", most );
    free( code );
    return 0;
}
'''

with tempfile.TemporaryDirectory() as directory:
    path = Path(directory)
    (path / "blocks.c").write_text(fixture)
    subprocess.run([compiler, "-std=gnu11", "-O2", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function",
                    f"-I{wine / 'source'}", str(path / "blocks.c"), "-o", str(path / "blocks")], check=True)
    subprocess.run([str(path / "blocks")], check=True)
