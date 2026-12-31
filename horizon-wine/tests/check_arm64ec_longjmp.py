#!/usr/bin/env python3
"""Run ntdll's ARM64EC longjmp, its unwinder and register restore replaced.

A buffer without a frame is returned to at once: an unwind has no frame to stop
at, goes past the end of the stack and faults for ever. One with a frame is
unwound to, unless the unwind would not meet it: RealRTCW unloads its game
module under the module's own call and then jumps back to its main loop.
"""
from pathlib import Path
import os
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
source = (root / 'dlls/ntdll/signal_arm64ec.c').read_text()
function = ''
for name in ('static BOOL frame_can_be_reached( ULONG_PTR end_frame, ULONG_PTR target_ip )',
             'void __cdecl NTDLL_longjmp( _JUMP_BUFFER *buf, int retval )'):
    start = source.index(name)
    function += source[start:source.index('\n}', start) + 2] + '\n'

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
typedef int BOOL, NTSTATUS;
typedef uintptr_t ULONG_PTR;
typedef uint64_t ULONG64;
#define TRUE 1
#define FALSE 0
#define UNW_FLAG_NHANDLER 0
#define WARN(...) do {} while (0)
typedef struct { CONTEXT AMD64_Context; uint64_t Sp; } ARM64EC_NT_CONTEXT;
typedef struct { unsigned char Buffer[8]; } DISPATCHER_CONTEXT_NONVOLREG_ARM64;
typedef struct {
    uint64_t ControlPc, ImageBase, EstablisherFrame, TargetIp;
    CONTEXT *ContextRecord;
    void *HistoryTable;
    unsigned char *NonVolatileRegisters;
} DISPATCHER_CONTEXT_ARM64EC;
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
/* the frames an unwind goes through, the first of them longjmp's own */
static const struct frame { uint64_t pc, base, establisher, sp; int status; } *frames;
static unsigned int frame_count, frame_pos;
static void RtlCaptureContext(CONTEXT *context)
{
    memset(context, 0, sizeof(*context));
    context->captured = 1;
    /* the stack pointer of the context this one is part of */
    if (frames && !frame_pos) ((ARM64EC_NT_CONTEXT *)context)->Sp = 0x1000;
}
static int RtlIsEcCode(uint64_t address) { return address == 0x140001234 ? ec : address >= 0x180000000; }
static int is_valid_arm64ec_frame(uint64_t frame) { return !(frame & 7) && frame >= 0x1000 && frame <= 0x9000; }
static NTSTATUS virtual_unwind(uint32_t type, DISPATCHER_CONTEXT_ARM64EC *dispatch, ARM64EC_NT_CONTEXT *context)
{
    const struct frame *frame = &frames[frame_pos < frame_count ? frame_pos : frame_count - 1];

    assert(type == UNW_FLAG_NHANDLER && context->AMD64_Context.captured);
    assert(frame_pos++ < 1000);
    if (frame->status) return frame->status;
    dispatch->ControlPc = frame->pc;
    if (frame->base) dispatch->ImageBase = frame->base;
    dispatch->EstablisherFrame = frame->establisher;
    context->Sp = frame->sp;
    return 0;
}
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
    /* longjmp, its entry thunk, the program's function, the one with the buffer */
#define CASE(expected, ...) do { \
        static const struct frame f[] = { { 0x180001000, 0x180000000, 0x1100, 0x1200, 0 }, __VA_ARGS__ }; \
        frames = f; frame_count = sizeof(f) / sizeof(f[0]); frame_pos = 0; \
        if (!(way = setjmp(out))) NTDLL_longjmp(&buf, 0); \
        assert(way == (expected) && record.ExceptionCode == STATUS_LONGJUMP); \
        if (way == 1) assert(restored.captured && restored.Rax == 1); \
    } while (0)
    ec = 0;
    CASE(2, { 0x140002000, 0x140000000, 0x2000, 0x3000, 0 }, { 0x140001200, 0x140000000, 0x5000, 0x5100, 0 });
    assert(unwound_frame == (void *)0x5000 && unwound_target == (void *)0x140001234 && unwound_value == (void *)1);
    /* a leaf leaves the stack where it is */
    CASE(2, { 0x180002000, 0x180000000, 0x1200, 0x1200, 0 }, { 0x140001200, 0x140000000, 0x5000, 0x5100, 0 });
    /* the frame first met on the way into x64 code is not the target's yet */
    CASE(1, { 0x180002000, 0x180000000, 0x5000, 0x5100, 0 }, { 0x140002000, 0x140000000, 0x6000, 0xa000, 0 });
    CASE(2, { 0x180002000, 0x180000000, 0x5000, 0x5000, 0 }, { 0x140001200, 0x140000000, 0x5000, 0x5100, 0 });
    /* code that is no longer there, though the frame might be met by luck */
    CASE(1, { 0x250b71000, 0, 0x2000, 0x2008, 0 }, { 0x140001200, 0x140000000, 0x5000, 0x5100, 0 });
    CASE(1, { 0x140002000, 0x140000000, 0x2000, 0x3000, 0xc0000005 });    /* unreadable */
    CASE(1, { 0x140002000, 0x140000000, 0, 0x3000, 0 });                  /* the last frame */
    CASE(1, { 0x140002000, 0x140000000, 0x2000, 0, 0 });                  /* no stack */
    CASE(1, { 0x140002000, 0x140000000, 0x2000, 0x3000, 0 });             /* never any further */
    puts("ARM64EC longjmp: straight to a buffer without a frame or with one out of reach, unwound to the others");
    return 0;
}
'''

with tempfile.TemporaryDirectory() as directory:
    test = Path(directory) / 'longjmp'
    subprocess.run([os.environ.get('WINE_NX_HOST_CC', 'clang'), '-std=gnu11', '-Wall', '-Wextra', '-Werror',
                    '-x', 'c', '-', '-o', test], input=fixture, text=True, check=True)
    subprocess.run([test], check=True)
