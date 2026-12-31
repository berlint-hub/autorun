#!/usr/bin/env python3
"""Run ntdll's ARM64EC longjmp, its unwinder and register restore replaced.

A buffer without a frame, as MinGW's setjmp makes, is returned to at once: an
unwind has no frame to stop at, goes past the end of the stack and faults for
ever. One with a frame is unwound to.
"""
from pathlib import Path
import os
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
source = (root / 'dlls/ntdll/signal_arm64ec.c').read_text()
start = source.index('void __cdecl NTDLL_longjmp( _JUMP_BUFFER *buf, int retval )')
function = source[start:source.index('\n}', start) + 2]

fixture = r'''
#include <assert.h>
#include <setjmp.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#define __cdecl
#define STATUS_LONGJUMP 0x80000026u
#define DWORD_PTR uintptr_t
#define IntToPtr(x) ((void *)(intptr_t)(x))
typedef struct { uint64_t Frame, Rbx, Rsp, Rbp, Rsi, Rdi, R12, R13, R14, R15, Rip; } _JUMP_BUFFER;
typedef struct { uint64_t Rax, Rcx, captured; } CONTEXT;
typedef struct {
    uint32_t ExceptionCode, ExceptionFlags;
    void *ExceptionRecord, *ExceptionAddress;
    uint32_t NumberParameters;
    uintptr_t ExceptionInformation[15];
} EXCEPTION_RECORD;
static jmp_buf out;
static CONTEXT restored;
static EXCEPTION_RECORD record;
static void *unwound_frame, *unwound_target, *unwound_value;
static int ec;
static void RtlCaptureContext(CONTEXT *context) { memset(context, 0, sizeof(*context)); context->captured = 1; }
static int RtlIsEcCode(uint64_t address) { assert(address == 0x140001234); return ec; }
static void RtlRestoreContext(CONTEXT *context, EXCEPTION_RECORD *rec)
{
    restored = *context;
    record = *rec;
    longjmp(out, 1);
}
static void RtlUnwind(void *frame, void *target, EXCEPTION_RECORD *rec, void *value)
{
    unwound_frame = frame;
    unwound_target = target;
    unwound_value = value;
    record = *rec;
    longjmp(out, 2);
}
''' + function + r'''
int main(void)
{
    _JUMP_BUFFER buf = { .Rip = 0x140001234 };
    int way;

    for (ec = 0; ec < 2; ec++)
    {
        if (!(way = setjmp(out))) NTDLL_longjmp(&buf, 7);
        assert(way == 1 && restored.captured);
        assert(ec ? restored.Rcx == 7 && !restored.Rax : restored.Rax == 7 && !restored.Rcx);
        assert(record.ExceptionCode == STATUS_LONGJUMP && record.NumberParameters == 1);
        assert(record.ExceptionInformation[0] == (uintptr_t)&buf);
        if (!(way = setjmp(out))) NTDLL_longjmp(&buf, 0);
        assert(way == 1 && (ec ? restored.Rcx : restored.Rax) == 1);
    }
    buf.Frame = 0x5000;
    if (!(way = setjmp(out))) NTDLL_longjmp(&buf, 0);
    assert(way == 2 && unwound_frame == (void *)0x5000 && unwound_target == (void *)0x140001234);
    assert(unwound_value == (void *)1 && record.ExceptionCode == STATUS_LONGJUMP);
    puts("ARM64EC longjmp: straight to a buffer without a frame, unwound to one with a frame");
    return 0;
}
'''

with tempfile.TemporaryDirectory() as directory:
    test = Path(directory) / 'longjmp'
    subprocess.run([os.environ.get('WINE_NX_HOST_CC', 'clang'), '-std=gnu11', '-Wall', '-Wextra', '-Werror',
                    '-x', 'c', '-', '-o', test], input=fixture, text=True, check=True)
    subprocess.run([test], check=True)
