/* Suspending threads in code without suspend checks (fex-experimental 0008 for
 * 32-bit programs, 0015 for 64-bit ones).
 *
 * The WOW64 module has the checks patched into all code before it waits for the
 * first thread to leave the JIT, and so has the ARM64EC module before ntdll asks
 * for a suspend. Every kind of loop, call, return and jump has to come to one
 * then, at an instruction the thread can go on from and with nothing of its
 * state lost. The threads here are suspended the way the modules do it, over and
 * over, in code compiled and linked before the first suspend, after it and in
 * between; then each is let go and has to end with the right result.
 *
 * WOW64's check stores to a page that is made read-only for a suspend, ARM64EC's
 * looks at the thread's doorbell and traps.
 *
 *   fex_lazy_suspend [seed [suspends of each thread [processes]]]
 *
 * With a number of processes: that many, each suspended for the first time soon
 * after its threads start.
 */
#include <FEXCore/Config/Config.h>
#include <FEXCore/Core/Context.h>
#include <FEXCore/Core/HostFeatures.h>
#include <FEXCore/Debug/InternalThreadState.h>
#include <FEXCore/HLE/SyscallHandler.h>
#include <FEXCore/Utils/LogManager.h>
#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <functional>
#include <memory>
#include <random>
#include <semaphore.h>
#include <span>
#include <string>
#include <sys/mman.h>
#include <thread>
#include <type_traits>
#include <ucontext.h>
#include <unistd.h>
#include <vector>
#include "fex_test_compat.h"

using namespace FEXCore::X86State;
using Bytes = std::vector<uint8_t>;

namespace {
FEXCore::Context::Context* context;
FEXCore::SignalDelegator signals;

/* Guest memory: each thread of a process has its code, its data (at EBP) and
 * its stack in a slot of its own. */
constexpr uint32_t guest_base = 0x10000000, slot_size = 0x100000, slots = 256;
bool wide; /* 64-bit programs, as the ARM64EC module runs them */
constexpr uint32_t code_offset = 0x1000, data_offset = 0x60000, stack_offset = 0xf0000;

class Syscalls final : public FEXCore::HLE::SyscallHandler {
public:
  void HandleSyscall(FEXCore::Core::CpuStateFrame*) override { std::abort(); }
  FEXCore::HLE::ExecutableRangeInfo QueryGuestExecutableRange(FEXCore::Core::InternalThreadState*, uint64_t) override {
    return {guest_base, uint64_t(slot_size) * slots, true};
  }
  /* A call through a pointer is taken for one to native code: the dispatcher
   * finds out that it isn't, and goes on there. */
  FEXCore::HLE::ExecutableRangeInfo QueryGuestReadableRange(uint64_t) override {
    return {guest_base, uint64_t(slot_size) * slots, true};
  }
  bool IsNativeCode(uint64_t) override { return true; }
  std::optional<FEXCore::ExecutableFileSectionInfo> LookupExecutableFileSection(FEXCore::Core::InternalThreadState*, uint64_t) override {
    return std::nullopt;
  }
};

struct Thread;
struct Registers {
  uint32_t eax {}, ecx {}, edx {}, ebx {}, esp {}, ebp {}, esi {}, edi {};
  uint64_t r14 {}, r15 {};
};

struct Program {
  const char* name;
  Bytes code;
  /* Where a suspended thread may go on, as offsets from the code's start. */
  std::vector<uint32_t> resume;
  /* Where else it may when each jump ends a block. */
  std::vector<uint32_t> blocks;
  /* What holds at such a place, given its offset. */
  std::function<bool(const Thread&, const Registers&, uint32_t)> holds;
  /* Sees to it that the thread comes to its end; it is suspended meanwhile. */
  std::function<void(Thread&)> release;
  /* What has to be true at the end. */
  std::function<bool(const Thread&, const Registers&)> result;
  Registers start {};
  /* A pointer in the code, at pointer_offset, to this offset of it. */
  uint32_t pointer {};
};
constexpr uint32_t pointer_offset = 0x40;

struct Thread {
  const Program* program {};
  uint32_t code {}, data {}, stack {};
  FEXCore::Core::InternalThreadState* fex {};
  FEXCore::Core::CPUState::gdt_segment segments[32] {};
  void* callret {};
  uint64_t host_sp {};
  sem_t stopped, go;
  std::thread host;
  std::atomic<bool> suspending {}, done {};
  uint32_t kept {}; /* a value of the release for the result */
  unsigned suspends {};

  FEXCore::Core::CPUState& state() { return fex->CurrentFrame->State; }
  const FEXCore::Core::CPUState& state() const { return fex->CurrentFrame->State; }
  Registers registers() const {
    const auto& g = state().gregs;
    return {uint32_t(g[REG_RAX]), uint32_t(g[REG_RCX]), uint32_t(g[REG_RDX]), uint32_t(g[REG_RBX]),
            uint32_t(g[REG_RSP]), uint32_t(g[REG_RBP]), uint32_t(g[REG_RSI]), uint32_t(g[REG_RDI]), g[REG_R14], g[REG_R15]};
  }
  uint32_t& word(uint32_t offset) const { return *reinterpret_cast<uint32_t*>(uintptr_t(data + offset)); }
  uint32_t flags() const { return context->ReconstructCompactedEFLAGS(fex, false, nullptr, 0); }
};

thread_local Thread* self;
bool multiblock;
std::atomic<unsigned> stack_resets;

void wait(sem_t* semaphore) {
  while (sem_wait(semaphore)) {
    if (errno != EINTR) _exit(20);
  }
}

void leave_jit(mcontext_t& host);

/* Context::HandleSuspendInterrupt and CallRetStack of the WOW64 module, and the
 * latter of the ARM64EC one. */
void fault_handler(int, siginfo_t* info, void* opaque) {
  auto& host = static_cast<ucontext_t*>(opaque)->uc_mcontext;
  const auto address = reinterpret_cast<uintptr_t>(info->si_addr);
  if (!self) _exit(21);
  const auto base = reinterpret_cast<uintptr_t>(self->callret);
  constexpr auto size = FEXCore::Core::InternalThreadState::CALLRET_STACK_SIZE;
  if (address >= base - 4096 && address < base + size + 4096) {
    host.regs[25] = base + size / 4;
    ++stack_resets;
    return;
  }
  const auto page = reinterpret_cast<uintptr_t>(&self->fex->InterruptFaultPage);
  if (wide || address != page || !self->suspending) {
    char line[128];
    const int length = snprintf(line, sizeof(line), "%s: fault at %lx, code %llx\n", self->program->name, long(address), (unsigned long long)host.pc);
    if (write(2, line, length) < 0) _exit(23);
    _exit(22);
  }
  if (!context->IsAddressInCodeBuffer(self->fex, host.pc)) {
    /* FEX itself stores there too, for Linux's signals; on Windows it does not. */
    host.pc += 4;
    return;
  }
  if (mprotect(reinterpret_cast<void*>(page), 4096, PROT_READ | PROT_WRITE)) _exit(24);
  leave_jit(host);
}

/* ResetToConsistentState of the ARM64EC module. */
void trap_handler(int, siginfo_t*, void* opaque) {
  auto& host = static_cast<ucontext_t*>(opaque)->uc_mcontext;
  constexpr uint32_t suspend_trap = 0xd4395fc0; /* brk #0xcafe */
  if (!self || !wide || !self->suspending || !context->IsAddressInCodeBuffer(self->fex, host.pc) ||
      *reinterpret_cast<const uint32_t*>(host.pc) != suspend_trap) {
    _exit(27);
  }
  self->fex->CurrentFrame->SuspendDoorbell = 0;
  leave_jit(host);
}

/* Saves the thread's state, waits to be resumed and goes on through the dispatcher. */
void leave_jit(mcontext_t& host) {
  const auto& mapping = signals.GetConfig();
  auto& state = self->state();
  state.rip = context->RestoreRIPFromHostPC(self->fex, host.pc);
  for (unsigned i = 0; i < mapping.SRAGPRCount; ++i) state.gregs[i] = host.regs[mapping.SRAGPRMapping[i]];
  const auto* record = reinterpret_cast<const _aarch64_ctx*>(host.__reserved);
  while (record->magic != FPSIMD_MAGIC) {
    if (!record->magic) _exit(25);
    record = reinterpret_cast<const _aarch64_ctx*>(reinterpret_cast<const char*>(record) + record->size);
  }
  const auto* vectors = reinterpret_cast<const fpsimd_context*>(record)->vregs;
  for (unsigned i = 0; i < mapping.SRAFPRCount; ++i) memcpy(state.xmm.sse.data[i], &vectors[mapping.SRAFPRMapping[i]], 16);
  uint64_t regs[31];
  memcpy(regs, host.regs, sizeof(regs));
  context->SetFlagsFromCompactedEFLAGS(self->fex, context->ReconstructCompactedEFLAGS(self->fex, true, regs, host.pstate));
  if (!self->host_sp) self->host_sp = host.sp;
  if (self->host_sp != host.sp) {
    fprintf(stderr, "%s: the host's stack moved by %lld\n", self->program->name, (long long)(host.sp - self->host_sp));
    _exit(26);
  }
  sem_post(&self->stopped);
  wait(&self->go);
  host.pc = mapping.AbsoluteLoopTopAddressFillSRA;
  host.regs[1] = 0;
}

/* BTCpuSuspendLocalThread of the WOW64 module, for a thread in the JIT, and
 * ntdll's and the runtime's NtSuspendThread for an ARM64EC one. */
bool suspend(Thread& thread) {
  thread.suspending = true;
  context->ArmSuspendChecks();
  if (wide) {
    std::atomic_ref<uint32_t>(thread.fex->CurrentFrame->SuspendDoorbell).store(1);
  } else if (mprotect(&thread.fex->InterruptFaultPage, 4096, PROT_READ)) {
    return false;
  }
  /* A core sees the code changed with its next interrupt at the latest. On Horizon
   * each core has one every 10 ms; here a signal is one, for qemu, whose block
   * that jumps to itself does so until then. */
  constexpr long interrupt = 10'000'000;
  for (unsigned waited = 0;;) {
    timespec until;
    clock_gettime(CLOCK_REALTIME, &until);
    until.tv_nsec += interrupt;
    until.tv_sec += until.tv_nsec / 1'000'000'000;
    until.tv_nsec %= 1'000'000'000;
    if (!sem_timedwait(&thread.stopped, &until)) break;
    if (errno != ETIMEDOUT) continue;
    if (++waited == 3000) {
      printf("%s: never came to a suspend check\n", thread.program->name);
      return false;
    }
    pthread_kill(thread.host.native_handle(), SIGUSR1);
  }
  ++thread.suspends;
  return true;
}

void resume(Thread& thread) {
  thread.suspending = false;
  sem_post(&thread.go);
}

/* A suspended thread is where it may go on, in the state it has there. */
bool check(const Thread& thread) {
  const auto offset = uint32_t(thread.state().rip) - thread.code;
  bool known = false;
  for (auto place : thread.program->resume) known |= place == offset;
  for (auto place : thread.program->blocks) known |= !multiblock && place == offset;
  const auto r = thread.registers();
  if (known && thread.program->holds(thread, r, offset)) return true;
  printf("%s: suspended at +%x%s, eax %x ecx %x edx %x ebx %x esp %x ebp %x esi %x edi %x flags %x\n", thread.program->name, offset,
         known ? " with a wrong state" : "", r.eax, r.ecx, r.edx, r.ebx, r.esp, r.ebp, r.esi, r.edi, thread.flags());
  return false;
}

/* What the programs have in common. */
const auto always = [](const Thread&, const Registers&, uint32_t) { return true; };
const auto flag = [](Thread& t) { t.word(0) = 1; };
const auto fine = [](const Thread&, const Registers&) { return true; };
const auto level = [](const Thread& t, const Registers& r, uint32_t) { return r.esp == t.stack; };
const auto called = [](uint32_t callee, uint32_t back) {
  return [=](const Thread& t, const Registers& r, uint32_t at) {
    if (at < callee) return r.esp == t.stack;
    return r.esp == t.stack - (wide ? 8 : 4) && *reinterpret_cast<uint32_t*>(uintptr_t(r.esp)) == t.code + back;
  };
};
const auto balanced = [](const Thread& t, const Registers& r) { return r.esp == t.stack; };
const auto counted = [](const Thread&, const Registers& r, uint32_t) { return r.ecx && r.eax == 3 * (0xffffffffu - r.ecx); };
const auto count_to_end = [](Thread& t) {
  t.kept = uint32_t(t.state().gregs[REG_RAX]);
  t.state().gregs[REG_RCX] = 1;
};
const auto count_ended = [](const Thread& t, const Registers& r) { return r.eax == t.kept + 3 && !r.ecx && (t.flags() & 0x40); };
const auto flipped = [](const Thread& t, const Registers& r, uint32_t) { return (t.flags() & 1) == ((0xffffffffu - r.ecx) & 1); };
const auto flip_to_end = [](Thread& t) {
  t.kept = t.flags() & 1;
  t.state().gregs[REG_RCX] = 1;
};
const auto flip_ended = [](const Thread& t, const Registers& r) { return !r.ecx && (t.flags() & 1) != t.kept; };

std::vector<Program> programs32() {
  std::vector<Program> list;

  list.push_back({"a jump to itself",
                  {0xeb, 0xfe,    /* 0: jmp 0 */
                   0xf4},         /* 2: hlt */
                  {0}, {}, level, [](Thread& t) { t.state().rip = t.code + 2; }, fine});
  list.push_back({"a counted loop",
                  {0x83, 0xc0, 0x03,    /* 0: add eax, 3 */
                   0x49,                /* 3: dec ecx */
                   0x75, 0xfa,          /* 4: jnz 0 */
                   0xf4},
                  {0}, {}, counted, count_to_end, count_ended, {.eax = 0, .ecx = 0xffffffff}});
  list.push_back({"a wait for memory",
                  {0x40,                        /* 0: inc eax */
                   0x83, 0x7d, 0x00, 0x00,      /* 1: cmp dword [ebp], 0 */
                   0x74, 0xf9,                  /* 5: je 0 */
                   0xf4},
                  {0}, {}, always, flag, fine});
  list.push_back({"a wait for a bit of memory",
                  {0x40,                        /* 0: inc eax */
                   0xf6, 0x45, 0x00, 0x01,      /* 1: test byte [ebp], 1 */
                   0x74, 0xf9,                  /* 5: jz 0 */
                   0xf4},
                  {0}, {}, always, flag, fine});
  list.push_back({"a wait for a sign",
                  {0x40,                        /* 0: inc eax */
                   0x83, 0x7d, 0x00, 0x00,      /* 1: cmp dword [ebp], 0 */
                   0x79, 0xf9,                  /* 5: jns 0 */
                   0xf4},
                  {0}, {}, always, [](Thread& t) { t.word(0) = 0x80000000; }, fine});
  list.push_back({"a loop with its exit in the middle",
                  {0x83, 0x7d, 0x00, 0x00,      /* 0: cmp dword [ebp], 0 */
                   0x75, 0x03,                  /* 4: jne 9 */
                   0x40,                        /* 6: inc eax */
                   0xeb, 0xf7,                  /* 7: jmp 0 */
                   0xf4},
                  {0}, {6}, always, flag, fine});
  list.push_back({"a flag kept around the loop",
                  {0xf5,                        /* 0: cmc */
                   0xe2, 0xfd,                  /* 1: loop 0 */
                   0xf4},
                  {0}, {}, flipped, flip_to_end, flip_ended, {.ecx = 0xffffffff}});
  list.push_back({"a loop of loopne",
                  {0x83, 0x7d, 0x00, 0x05,      /* 0: cmp dword [ebp], 5 */
                   0xe0, 0xfa,                  /* 4: loopne 0 */
                   0xf4},
                  {0}, {}, always, [](Thread& t) { t.word(0) = 5; }, [](const Thread& t, const Registers&) { return (t.flags() & 0x40) != 0; },
                  {.ecx = 0xffffffff}});
  list.push_back({"a loop in a loop",
                  {0xba, 0x05, 0x00, 0x00, 0x00,        /* 0: mov edx, 5 */
                   0x40,                                /* 5: inc eax */
                   0x4a,                                /* 6: dec edx */
                   0x75, 0xfc,                          /* 7: jnz 5 */
                   0x83, 0x7d, 0x00, 0x00,              /* 9: cmp dword [ebp], 0 */
                   0x74, 0xf1,                          /* d: je 0 */
                   0xf4},
                  {0, 5}, {9}, [](const Thread&, const Registers& r, uint32_t at) { return at == 5 ? r.edx && (r.eax + r.edx) % 5 == 0 : r.eax % 5 == 0; },
                  flag, [](const Thread&, const Registers& r) { return r.eax % 5 == 0 && !r.edx; }});
  list.push_back({"two ways back to one place",
                  {0x40,                        /* 0: inc eax */
                   0xa8, 0x01,                  /* 1: test al, 1 */
                   0x75, 0xfb,                  /* 3: jnz 0 */
                   0x83, 0x7d, 0x00, 0x00,      /* 5: cmp dword [ebp], 0 */
                   0x74, 0xf5,                  /* 9: je 0 */
                   0xf4},
                  {0}, {5}, always, flag, [](const Thread&, const Registers& r) { return !(r.eax & 1); }});
  list.push_back({"a call in a loop",
                  {0xe8, 0x07, 0x00, 0x00, 0x00,        /* 0: call c */
                   0x83, 0x7d, 0x00, 0x00,              /* 5: cmp dword [ebp], 0 */
                   0x74, 0xf5,                          /* 9: je 0 */
                   0xf4,
                   0x40,                                /* c: inc eax */
                   0xc3},                               /* d: ret */
                  {0, 5, 0xc}, {}, called(0xc, 5), flag, balanced});
  list.push_back({"calls of calls in a loop",
                  {0xe8, 0x07, 0x00, 0x00, 0x00,        /* 0: call c */
                   0x83, 0x7d, 0x00, 0x00,              /* 5: cmp dword [ebp], 0 */
                   0x74, 0xf5,                          /* 9: je 0 */
                   0xf4,
                   0xe8, 0x06, 0x00, 0x00, 0x00,        /* c: call 17 */
                   0xe8, 0x01, 0x00, 0x00, 0x00,        /* 11: call 17 */
                   0xc3,                                /* 16: ret */
                   0x40,                                /* 17: inc eax */
                   0xc3},                               /* 18: ret */
                  {0, 5, 0xc, 0x11, 0x16, 0x17}, {},
                  [](const Thread& t, const Registers& r, uint32_t at) {
                    const uint32_t depth = at < 0xc ? 0 : at < 0x17 ? 4 : 8;
                    return r.esp == t.stack - depth;
                  },
                  flag, [](const Thread& t, const Registers& r) { return r.esp == t.stack && !(r.eax & 1); }});
  list.push_back({"a call through a register",
                  {0xff, 0xd3,                  /* 0: call ebx */
                   0x83, 0x7d, 0x00, 0x00,      /* 2: cmp dword [ebp], 0 */
                   0x74, 0xf8,                  /* 6: je 0 */
                   0xf4,
                   0x40,                        /* 9: inc eax */
                   0xc3},                       /* a: ret */
                  {0, 2, 9}, {}, called(9, 2), flag, balanced, {.ebx = 9}});
  /* Loops of nothing but calls: each drops the address the one before pushed. */
  list.push_back({"calls that never return",
                  {0xe8, 0x01, 0x00, 0x00, 0x00,        /* 0: call 6 */
                   0xf4,
                   0x83, 0xc4, 0x04,                    /* 6: add esp, 4 */
                   0x40,                                /* 9: inc eax */
                   0x83, 0x7d, 0x00, 0x00,              /* a: cmp dword [ebp], 0 */
                   0x75, 0x05,                          /* e: jne 15 */
                   0xe8, 0xf1, 0xff, 0xff, 0xff,        /* 10: call 6 */
                   0xf4},
                  {0, 6}, {0x10}, [](const Thread& t, const Registers& r, uint32_t at) { return r.esp == t.stack - (at == 6 ? 4 : 0); }, flag, balanced});
  list.push_back({"calls through a register that never return",
                  {0xff, 0xd3,                          /* 0: call ebx */
                   0xf4,
                   0x83, 0xc4, 0x04,                    /* 3: add esp, 4 */
                   0x40,                                /* 6: inc eax */
                   0x83, 0x7d, 0x00, 0x00,              /* 7: cmp dword [ebp], 0 */
                   0x75, 0x02,                          /* b: jne f */
                   0xff, 0xd3,                          /* d: call ebx */
                   0xf4},
                  {0, 3}, {0xd}, [](const Thread& t, const Registers& r, uint32_t at) { return r.esp == t.stack - (at == 3 ? 4 : 0); }, flag, balanced,
                  {.ebx = 3}});
  list.push_back({"a jump through a register",
                  {0x40,                        /* 0: inc eax */
                   0x83, 0x7d, 0x00, 0x00,      /* 1: cmp dword [ebp], 0 */
                   0x75, 0x02,                  /* 5: jne 9 */
                   0xff, 0xe3,                  /* 7: jmp ebx */
                   0xf4},
                  {0}, {7}, always, flag, balanced, {.ebx = 0}});
  list.push_back({"a return to elsewhere",
                  {0x40,                        /* 0: inc eax */
                   0x83, 0x7d, 0x00, 0x00,      /* 1: cmp dword [ebp], 0 */
                   0x75, 0x02,                  /* 5: jne 9 */
                   0x53,                        /* 7: push ebx */
                   0xc3,                        /* 8: ret */
                   0xf4},
                  {0}, {7}, level, flag, balanced, {.ebx = 0}});
  list.push_back({"a compare of strings",
                  {0xb9, 0x00, 0x00, 0x01, 0x00,        /* 0: mov ecx, 0x10000 */
                   0x8d, 0x75, 0x40,                    /* 5: lea esi, [ebp + 0x40] */
                   0x8d, 0xbd, 0x40, 0x00, 0x02, 0x00,  /* 8: lea edi, [ebp + 0x20040] */
                   0xf3, 0xa6,                          /* e: repe cmpsb */
                   0x75, 0x07,                          /* 10: jne 19 */
                   0x40,                                /* 12: inc eax */
                   0x83, 0x7d, 0x00, 0x00,              /* 13: cmp dword [ebp], 0 */
                   0x74, 0xe7,                          /* 17: je 0 */
                   0xf4},
                  {0, 0xe}, {0x12},
                  [](const Thread& t, const Registers& r, uint32_t at) {
                    return at != 0xe || (r.ecx && r.ecx <= 0x10000 && r.esi == t.data + 0x40 + 0x10000 - r.ecx && r.edi == r.esi + 0x20000);
                  },
                  flag, [](const Thread& t, const Registers& r) { return !r.ecx && r.esi == t.data + 0x10040 && (t.flags() & 0xc5) == 0; }});
  list.push_back({"a search in a string",
                  {0xb9, 0x00, 0x00, 0x01, 0x00,        /* 0: mov ecx, 0x10000 */
                   0x8d, 0x7d, 0x40,                    /* 5: lea edi, [ebp + 0x40] */
                   0xb0, 0x01,                          /* 8: mov al, 1 */
                   0xf2, 0xae,                          /* a: repne scasb */
                   0x74, 0x07,                          /* c: je 15 */
                   0x42,                                /* e: inc edx */
                   0x83, 0x7d, 0x00, 0x00,              /* f: cmp dword [ebp], 0 */
                   0x74, 0xeb,                          /* 13: je 0 */
                   0xf4},
                  {0, 0xa}, {0xe},
                  [](const Thread& t, const Registers& r, uint32_t at) { return at != 0xa || (r.ecx && r.edi == t.data + 0x40 + 0x10000 - r.ecx); },
                  flag, [](const Thread& t, const Registers& r) { return !r.ecx && r.edi == t.data + 0x10040; }});
  list.push_back({"an x87 sum",
                  {0xd9, 0xee,                  /* 0: fldz */
                   0xd9, 0xe8,                  /* 2: fld1 */
                   0xdc, 0xc1,                  /* 4: fadd st(1), st(0) */
                   0x40,                        /* 6: inc eax */
                   0x83, 0x7d, 0x00, 0x00,      /* 7: cmp dword [ebp], 0 */
                   0x74, 0xf7,                  /* b: je 4 */
                   0xdd, 0xd8,                  /* d: fstp st(0) */
                   0xdf, 0x7d, 0x08,            /* f: fistp qword [ebp + 8] */
                   0xf4},
                  {0, 4}, {}, always, flag, [](const Thread& t, const Registers& r) { return r.eax && t.word(8) == r.eax; }});
  list.push_back({"an SSE sum",
                  {0xba, 0x01, 0x00, 0x00, 0x00,        /* 0: mov edx, 1 */
                   0x66, 0x0f, 0x6e, 0xca,              /* 5: movd xmm1, edx */
                   0x66, 0x0f, 0xef, 0xc0,              /* 9: pxor xmm0, xmm0 */
                   0x66, 0x0f, 0xfe, 0xc1,              /* d: paddd xmm0, xmm1 */
                   0x40,                                /* 11: inc eax */
                   0x83, 0x7d, 0x00, 0x00,              /* 12: cmp dword [ebp], 0 */
                   0x74, 0xf5,                          /* 16: je d */
                   0x66, 0x0f, 0x7e, 0x45, 0x08,        /* 18: movd [ebp + 8], xmm0 */
                   0xf4},
                  {0, 0xd}, {}, always, flag, [](const Thread& t, const Registers& r) { return r.eax && t.word(8) == r.eax; }});
  /* What an x87 compare leaves behind is put into place on the ways out of the
   * jump it's for (fex-experimental 0009): on the way back too, before the check.
   * It is another each time around, so what the one before left is never right. */
  const auto end = [](Thread& t) { t.word(4) = 0xc0000000; }; /* -2.0, less than both */
  const auto status = [](const Thread& t, bool before = false) { return (t.word(8) != 0) != before ? 0x100u : 0x4000u; };
  list.push_back({"an x87 compare whose AX the loop reads",
                  {0x89, 0xc2,                                  /* 0: mov edx, eax */
                   0x81, 0x75, 0x08, 0x00, 0x00, 0x80, 0xbf,    /* 2: xor dword [ebp + 8], 0xbf800000 (0 or -1.0) */
                   0xd9, 0x45, 0x08,                            /* 9: fld dword [ebp + 8] */
                   0xd8, 0x5d, 0x04,                            /* c: fcomp dword [ebp + 4] */
                   0xdf, 0xe0,                                  /* f: fnstsw ax */
                   0xf6, 0xc4, 0x41,                            /* 11: test ah, 0x41 */
                   0x75, 0xea,                                  /* 14: jnz 0 */
                   0xf4},
                  {0}, {}, [=](const Thread& t, const Registers& r, uint32_t) { return r.eax == (0x12340000 | status(t)); }, end,
                  [=](const Thread& t, const Registers& r) {
                    return r.eax == 0x12340000 && r.edx == (0x12340000 | status(t, true)) && (t.flags() & 0xc5) == 0x44;
                  },
                  {.eax = 0x12344000}});
  list.push_back({"an x87 compare that is the only way into the loop",
                  {0xeb, 0x02,                                  /* 0: jmp 4 */
                   0x89, 0xc2,                                  /* 2: mov edx, eax */
                   0x81, 0x75, 0x08, 0x00, 0x00, 0x80, 0xbf,    /* 4: xor dword [ebp + 8], 0xbf800000 (0 or -1.0) */
                   0xd9, 0x45, 0x08,                            /* b: fld dword [ebp + 8] */
                   0xd8, 0x5d, 0x04,                            /* e: fcomp dword [ebp + 4] */
                   0xdf, 0xe0,                                  /* 11: fnstsw ax */
                   0xf6, 0xc4, 0x41,                            /* 13: test ah, 0x41 */
                   0x75, 0xea,                                  /* 16: jnz 2 */
                   0xf4},
                  {0, 2}, {4}, [=](const Thread& t, const Registers& r, uint32_t at) { return at != 2 || r.eax == (0x12340000 | status(t)); }, end,
                  [=](const Thread& t, const Registers& r) {
                    return r.eax == 0x12340000 && (!r.edx || r.edx == (0x12340000 | status(t, true))) && (t.flags() & 0xc5) == 0x44;
                  },
                  {.eax = 0x12340000}});
  list.push_back({"an x87 compare whose status word the loop reads",
                  {0xd9, 0x45, 0x08,                            /* 0: fld dword [ebp + 8] */
                   0xd8, 0x5d, 0x04,                            /* 3: fcomp dword [ebp + 4] */
                   0xdf, 0xe0,                                  /* 6: fnstsw ax */
                   0x89, 0xc2,                                  /* 8: mov edx, eax */
                   0x81, 0x75, 0x08, 0x00, 0x00, 0x80, 0xbf,    /* a: xor dword [ebp + 8], 0xbf800000 (0 or -1.0) */
                   0xd9, 0x45, 0x08,                            /* 11: fld dword [ebp + 8] */
                   0xd8, 0x5d, 0x04,                            /* 14: fcomp dword [ebp + 4] */
                   0xdf, 0xe0,                                  /* 17: fnstsw ax */
                   0xf6, 0xc4, 0x41,                            /* 19: test ah, 0x41 */
                   0x75, 0xe8,                                  /* 1c: jnz 6 */
                   0xf4},
                  {0, 6}, {}, [=](const Thread& t, const Registers&, uint32_t at) { return !at || t.state().GetX87StatusWord() == status(t); }, end,
                  [=](const Thread& t, const Registers& r) { return !r.eax && (!r.edx || r.edx == status(t, true)); }});
  list.push_back({"an x87 compare whose flags the loop reads",
                  {0x9c,                                        /* 0: pushfd */
                   0x5a,                                        /* 1: pop edx */
                   0x81, 0x75, 0x08, 0x00, 0x00, 0xc0, 0x7f,    /* 2: xor dword [ebp + 8], 0x7fc00000 (0 or a NaN) */
                   0xd9, 0x45, 0x08,                            /* 9: fld dword [ebp + 8] */
                   0xd8, 0x5d, 0x04,                            /* c: fcomp dword [ebp + 4] */
                   0xdf, 0xe0,                                  /* f: fnstsw ax */
                   0xf6, 0xc4, 0x44,                            /* 11: test ah, 0x44 */
                   0x75, 0xea,                                  /* 14: jnz 0 */
                   0xf4},
                  {0}, {},
                  [](const Thread& t, const Registers& r, uint32_t) { return r.esp == t.stack && (t.flags() & 0xc5) == (t.word(8) ? 0x04 : 0x00); },
                  [](Thread& t) {
                    t.kept = t.flags() & 0xc5;
                    t.word(8) = 0x7fc00000 ^ 0x3f800000; /* 1.0 the next time */
                  },
                  [](const Thread& t, const Registers& r) {
                    return r.esp == t.stack && !r.eax && (r.edx & 0xc5) == t.kept && (t.flags() & 0xc5) == 0x44;
                  }});
  /* A jump on a compare with zero or a bit, with other instructions between (0012). */
  list.push_back({"a wait with other instructions before the jump",
                  {0x83, 0x7d, 0x00, 0x00,              /* 0: cmp dword [ebp], 0 */
                   0xba, 0x05, 0x00, 0x00, 0x00,        /* 4: mov edx, 5 */
                   0x8d, 0x40, 0x01,                    /* 9: lea eax, [eax + 1] */
                   0x74, 0xf2,                          /* c: je 0 */
                   0xf4},
                  {0}, {}, [](const Thread&, const Registers& r, uint32_t) { return r.edx == (r.eax ? 5 : 0); }, flag,
                  [](const Thread&, const Registers& r) { return r.eax && r.edx == 5; }});
  list.push_back({"a loop on one bit of a register",
                  {0x40,                        /* 0: inc eax */
                   0x89, 0xc1,                  /* 1: mov ecx, eax */
                   0x0b, 0x4d, 0x00,            /* 3: or ecx, [ebp] */
                   0x83, 0xc9, 0x01,            /* 6: or ecx, 1 */
                   0x89, 0xca,                  /* 9: mov edx, ecx */
                   0x83, 0xe1, 0x01,            /* b: and ecx, 1 */
                   0xf7, 0xc2, 0x00, 0x00, 0x00, 0x80,  /* e: test edx, 0x80000000 */
                   0x74, 0xea,                  /* 14: jz 0 */
                   0xf4},
                  {0}, {}, [](const Thread&, const Registers& r, uint32_t) { return !r.eax || (r.ecx == 1 && r.edx == (r.eax | 1)); },
                  [](Thread& t) { t.word(0) = 0x80000000; }, [](const Thread&, const Registers& r) { return r.edx >> 31 && r.ecx == 1; }});
  /* The checks are at the end of the block: farther than a branch on one bit
   * reaches, which the second's is. */
  const auto long_block = [&](const char* name, Bytes code) {
    for (unsigned i = 0; i < 700; ++i) code.insert(code.end(), {0x60, 0x61, 0x42}); /* pushad; popad; inc edx */
    code.push_back(0xf4);
    list.push_back({name, code, {0}, {}, always, flag, [](const Thread& t, const Registers& r) { return r.esp == t.stack && r.edx == 700; }});
  };
  long_block("a loop at the start of a long block",
             {0x40,                         /* 0: inc eax */
              0xf6, 0x45, 0x00, 0x01,       /* 1: test byte [ebp], 1 */
              0x74, 0xf9});                 /* 5: jz 0 */
  long_block("a loop on parity at the start of a long block",
             {0x40,                         /* 0: inc eax */
              0xf6, 0x45, 0x00, 0x01,       /* 1: test byte [ebp], 1 */
              0x7a, 0xf9});                 /* 5: jp 0 */
  return list;
}

/* The same for 64-bit code, where INC EAX is two bytes, a return address eight
 * and imported functions are called through a pointer beside the code. */
std::vector<Program> programs64() {
  std::vector<Program> list;
  list.push_back({"a jump to itself",
                  {0xeb, 0xfe,    /* 0: jmp 0 */
                   0xf4},         /* 2: hlt */
                  {0}, {}, level, [](Thread& t) { t.state().rip = t.code + 2; }, fine});
  list.push_back({"a counted loop",
                  {0x83, 0xc0, 0x03,    /* 0: add eax, 3 */
                   0xff, 0xc9,          /* 3: dec ecx */
                   0x75, 0xf9,          /* 5: jnz 0 */
                   0xf4},
                  {0}, {}, counted, count_to_end, count_ended, {.eax = 0, .ecx = 0xffffffff}});
  list.push_back({"a counted loop in high registers",
                  {0x4d, 0x8d, 0x7f, 0x03,      /* 0: lea r15, [r15 + 3] */
                   0x49, 0xff, 0xce,            /* 4: dec r14 */
                   0x75, 0xf7,                  /* 7: jnz 0 */
                   0xf4},
                  {0}, {}, [](const Thread&, const Registers& r, uint32_t) { return r.r14 && r.r15 == 3 * (0xffffffffffull - r.r14); },
                  [](Thread& t) {
                    t.kept = uint32_t(t.state().gregs[REG_R15]);
                    t.state().gregs[REG_R14] = 1;
                  },
                  [](const Thread& t, const Registers& r) { return uint32_t(r.r15) == t.kept + 3 && !r.r14; }, {.r14 = 0xffffffffff}});
  list.push_back({"a wait for memory",
                  {0xff, 0xc0,                  /* 0: inc eax */
                   0x83, 0x7d, 0x00, 0x00,      /* 2: cmp dword [rbp], 0 */
                   0x74, 0xf8,                  /* 6: je 0 */
                   0xf4},
                  {0}, {}, always, flag, fine});
  list.push_back({"a wait for a bit of memory",
                  {0xff, 0xc0,                  /* 0: inc eax */
                   0xf6, 0x45, 0x00, 0x01,      /* 2: test byte [rbp], 1 */
                   0x74, 0xf8,                  /* 6: jz 0 */
                   0xf4},
                  {0}, {}, always, flag, fine});
  list.push_back({"a loop with its exit in the middle",
                  {0x83, 0x7d, 0x00, 0x00,      /* 0: cmp dword [rbp], 0 */
                   0x75, 0x04,                  /* 4: jne a */
                   0xff, 0xc0,                  /* 6: inc eax */
                   0xeb, 0xf6,                  /* 8: jmp 0 */
                   0xf4},
                  {0}, {6}, always, flag, fine});
  list.push_back({"a flag kept around the loop",
                  {0xf5,                        /* 0: cmc */
                   0xe2, 0xfd,                  /* 1: loop 0 */
                   0xf4},
                  {0}, {}, flipped, flip_to_end, flip_ended, {.ecx = 0xffffffff}});
  list.push_back({"a loop in a loop",
                  {0xba, 0x05, 0x00, 0x00, 0x00,        /* 0: mov edx, 5 */
                   0xff, 0xc0,                          /* 5: inc eax */
                   0xff, 0xca,                          /* 7: dec edx */
                   0x75, 0xfa,                          /* 9: jnz 5 */
                   0x83, 0x7d, 0x00, 0x00,              /* b: cmp dword [rbp], 0 */
                   0x74, 0xef,                          /* f: je 0 */
                   0xf4},
                  {0, 5}, {0xb}, [](const Thread&, const Registers& r, uint32_t at) { return at == 5 ? r.edx && (r.eax + r.edx) % 5 == 0 : r.eax % 5 == 0; },
                  flag, [](const Thread&, const Registers& r) { return r.eax % 5 == 0 && !r.edx; }});
  list.push_back({"two ways back to one place",
                  {0xff, 0xc0,                  /* 0: inc eax */
                   0xa8, 0x01,                  /* 2: test al, 1 */
                   0x75, 0xfa,                  /* 4: jnz 0 */
                   0x83, 0x7d, 0x00, 0x00,      /* 6: cmp dword [rbp], 0 */
                   0x74, 0xf4,                  /* a: je 0 */
                   0xf4},
                  {0}, {6}, always, flag, [](const Thread&, const Registers& r) { return !(r.eax & 1); }});
  list.push_back({"a call in a loop",
                  {0xe8, 0x07, 0x00, 0x00, 0x00,        /* 0: call c */
                   0x83, 0x7d, 0x00, 0x00,              /* 5: cmp dword [rbp], 0 */
                   0x74, 0xf5,                          /* 9: je 0 */
                   0xf4,
                   0xff, 0xc0,                          /* c: inc eax */
                   0xc3},                               /* e: ret */
                  {0, 5, 0xc}, {}, called(0xc, 5), flag, balanced});
  list.push_back({"calls of calls in a loop",
                  {0xe8, 0x07, 0x00, 0x00, 0x00,        /* 0: call c */
                   0x83, 0x7d, 0x00, 0x00,              /* 5: cmp dword [rbp], 0 */
                   0x74, 0xf5,                          /* 9: je 0 */
                   0xf4,
                   0xe8, 0x06, 0x00, 0x00, 0x00,        /* c: call 17 */
                   0xe8, 0x01, 0x00, 0x00, 0x00,        /* 11: call 17 */
                   0xc3,                                /* 16: ret */
                   0xff, 0xc0,                          /* 17: inc eax */
                   0xc3},                               /* 19: ret */
                  {0, 5, 0xc, 0x11, 0x16, 0x17}, {},
                  [](const Thread& t, const Registers& r, uint32_t at) {
                    const uint32_t depth = at < 0xc ? 0 : at < 0x17 ? 8 : 16;
                    return r.esp == t.stack - depth;
                  },
                  flag, [](const Thread& t, const Registers& r) { return r.esp == t.stack && !(r.eax & 1); }});
  list.push_back({"a call through a register",
                  {0xff, 0xd3,                  /* 0: call rbx */
                   0x83, 0x7d, 0x00, 0x00,      /* 2: cmp dword [rbp], 0 */
                   0x74, 0xf8,                  /* 6: je 0 */
                   0xf4,
                   0xff, 0xc0,                  /* 9: inc eax */
                   0xc3},                       /* b: ret */
                  {0, 2, 9}, {}, called(9, 2), flag, balanced, {.ebx = 9}});
  list.push_back({"a call through a pointer beside the code",
                  {0xff, 0x15, 0x3a, 0x00, 0x00, 0x00,  /* 0: call [rip + 3a] (40) */
                   0x83, 0x7d, 0x00, 0x00,              /* 6: cmp dword [rbp], 0 */
                   0x74, 0xf4,                          /* a: je 0 */
                   0xf4,
                   0xff, 0xc0,                          /* d: inc eax */
                   0xc3},                               /* f: ret */
                  {0, 6, 0xd}, {}, called(0xd, 6), flag, balanced, {}, 0xd});
  list.push_back({"a function that jumps to another through a pointer",
                  {0xe8, 0x07, 0x00, 0x00, 0x00,        /* 0: call c */
                   0x83, 0x7d, 0x00, 0x00,              /* 5: cmp dword [rbp], 0 */
                   0x74, 0xf5,                          /* 9: je 0 */
                   0xf4,
                   0xff, 0x25, 0x2e, 0x00, 0x00, 0x00,  /* c: jmp [rip + 2e] (40) */
                   0xff, 0xc0,                          /* 12: inc eax */
                   0xc3},                               /* 14: ret */
                  {0, 5, 0xc, 0x12}, {}, called(0xc, 5), flag, balanced, {}, 0x12});
  /* The flags of what comes before a call or return are left out: what's in them
   * then doesn't matter, but the rest has to be right. */
  list.push_back({"a function with a frame of its own",
                  {0xe8, 0x07, 0x00, 0x00, 0x00,        /* 0: call c */
                   0x83, 0x7d, 0x00, 0x00,              /* 5: cmp dword [rbp], 0 */
                   0x74, 0xf5,                          /* 9: je 0 */
                   0xf4,
                   0x48, 0x83, 0xec, 0x20,              /* c: sub rsp, 0x20 */
                   0xe8, 0x05, 0x00, 0x00, 0x00,        /* 10: call 1a */
                   0x48, 0x83, 0xc4, 0x20,              /* 15: add rsp, 0x20 */
                   0xc3,                                /* 19: ret */
                   0x01, 0xc8,                          /* 1a: add eax, ecx */
                   0xc3},                               /* 1c: ret */
                  {0, 5, 0xc, 0x15, 0x1a}, {},
                  [](const Thread& t, const Registers& r, uint32_t at) {
                    const uint32_t depth = at < 0xc ? 0 : at == 0xc ? 8 : at == 0x15 ? 0x28 : 0x30;
                    return r.esp == t.stack - depth && r.eax % 5 == 0;
                  },
                  flag, [](const Thread& t, const Registers& r) { return r.esp == t.stack && r.eax % 5 == 0; }, {.ecx = 5}});
  list.push_back({"calls that never return",
                  {0xe8, 0x01, 0x00, 0x00, 0x00,        /* 0: call 6 */
                   0xf4,
                   0x48, 0x83, 0xc4, 0x08,              /* 6: add rsp, 8 */
                   0xff, 0xc0,                          /* a: inc eax */
                   0x83, 0x7d, 0x00, 0x00,              /* c: cmp dword [rbp], 0 */
                   0x75, 0x05,                          /* 10: jne 17 */
                   0xe8, 0xef, 0xff, 0xff, 0xff,        /* 12: call 6 */
                   0xf4},
                  {0, 6}, {0x12}, [](const Thread& t, const Registers& r, uint32_t at) { return r.esp == t.stack - (at == 6 ? 8 : 0); }, flag, balanced});
  list.push_back({"calls through a register that never return",
                  {0xff, 0xd3,                          /* 0: call rbx */
                   0xf4,
                   0x48, 0x83, 0xc4, 0x08,              /* 3: add rsp, 8 */
                   0xff, 0xc0,                          /* 7: inc eax */
                   0x83, 0x7d, 0x00, 0x00,              /* 9: cmp dword [rbp], 0 */
                   0x75, 0x02,                          /* d: jne 11 */
                   0xff, 0xd3,                          /* f: call rbx */
                   0xf4},
                  {0, 3}, {0xf}, [](const Thread& t, const Registers& r, uint32_t at) { return r.esp == t.stack - (at == 3 ? 8 : 0); }, flag, balanced,
                  {.ebx = 3}});
  list.push_back({"a jump through a register",
                  {0xff, 0xc0,                  /* 0: inc eax */
                   0x83, 0x7d, 0x00, 0x00,      /* 2: cmp dword [rbp], 0 */
                   0x75, 0x02,                  /* 6: jne a */
                   0xff, 0xe3,                  /* 8: jmp rbx */
                   0xf4},
                  {0}, {8}, always, flag, balanced, {.ebx = 0}});
  list.push_back({"a return to elsewhere",
                  {0xff, 0xc0,                  /* 0: inc eax */
                   0x83, 0x7d, 0x00, 0x00,      /* 2: cmp dword [rbp], 0 */
                   0x75, 0x02,                  /* 6: jne a */
                   0x53,                        /* 8: push rbx */
                   0xc3,                        /* 9: ret */
                   0xf4},
                  {0}, {8}, level, flag, balanced, {.ebx = 0}});
  list.push_back({"a compare of strings",
                  {0xb9, 0x00, 0x00, 0x01, 0x00,                /* 0: mov ecx, 0x10000 */
                   0x48, 0x8d, 0x75, 0x40,                      /* 5: lea rsi, [rbp + 0x40] */
                   0x48, 0x8d, 0xbd, 0x40, 0x00, 0x02, 0x00,    /* 9: lea rdi, [rbp + 0x20040] */
                   0xf3, 0xa6,                                  /* 10: repe cmpsb */
                   0x75, 0x08,                                  /* 12: jne 1c */
                   0xff, 0xc0,                                  /* 14: inc eax */
                   0x83, 0x7d, 0x00, 0x00,                      /* 16: cmp dword [rbp], 0 */
                   0x74, 0xe4,                                  /* 1a: je 0 */
                   0xf4},
                  {0, 0x10}, {0x14},
                  [](const Thread& t, const Registers& r, uint32_t at) {
                    return at != 0x10 || (r.ecx && r.ecx <= 0x10000 && r.esi == t.data + 0x40 + 0x10000 - r.ecx && r.edi == r.esi + 0x20000);
                  },
                  flag, [](const Thread& t, const Registers& r) { return !r.ecx && r.esi == t.data + 0x10040 && (t.flags() & 0xc5) == 0; }});
  list.push_back({"an SSE sum",
                  {0xba, 0x01, 0x00, 0x00, 0x00,        /* 0: mov edx, 1 */
                   0x66, 0x0f, 0x6e, 0xca,              /* 5: movd xmm1, edx */
                   0x66, 0x0f, 0xef, 0xc0,              /* 9: pxor xmm0, xmm0 */
                   0x66, 0x0f, 0xfe, 0xc1,              /* d: paddd xmm0, xmm1 */
                   0xff, 0xc0,                          /* 11: inc eax */
                   0x83, 0x7d, 0x00, 0x00,              /* 13: cmp dword [rbp], 0 */
                   0x74, 0xf4,                          /* 17: je d */
                   0x66, 0x0f, 0x7e, 0x45, 0x08,        /* 19: movd [rbp + 8], xmm0 */
                   0xf4},
                  {0, 0xd}, {}, always, flag, [](const Thread& t, const Registers& r) { return r.eax && t.word(8) == r.eax; }});
  const auto long_block = [&](const char* name, Bytes code) {
    for (unsigned i = 0; i < 1400; ++i) code.insert(code.end(), {0x53, 0x5b, 0xff, 0xc2}); /* push rbx; pop rbx; inc edx */
    code.push_back(0xf4);
    list.push_back({name, code, {0}, {}, always, flag, [](const Thread& t, const Registers& r) { return r.esp == t.stack && r.edx == 1400; }});
  };
  long_block("a loop at the start of a long block",
             {0xff, 0xc0,                   /* 0: inc eax */
              0xf6, 0x45, 0x00, 0x01,       /* 2: test byte [rbp], 1 */
              0x74, 0xf8});                 /* 6: jz 0 */
  long_block("a loop on parity at the start of a long block",
             {0xff, 0xc0,                   /* 0: inc eax */
              0xf6, 0x45, 0x00, 0x01,       /* 2: test byte [rbp], 1 */
              0x7a, 0xf8});                 /* 6: jp 0 */
  return list;
}

unsigned next_slot;

std::unique_ptr<Thread> start(const Program& program, uint32_t code = 0) {
  auto thread = std::make_unique<Thread>();
  if (next_slot == slots) std::abort();
  const uint32_t slot = guest_base + slot_size * next_slot++;
  thread->program = &program;
  thread->code = code ? code : slot + code_offset;
  thread->data = slot + data_offset;
  thread->stack = slot + stack_offset;
  memset(reinterpret_cast<void*>(uintptr_t(thread->data)), 0, stack_offset - data_offset);
  if (!code) {
    memcpy(reinterpret_cast<void*>(uintptr_t(thread->code)), program.code.data(), program.code.size());
    if (program.pointer) *reinterpret_cast<uint64_t*>(uintptr_t(thread->code + pointer_offset)) = thread->code + program.pointer;
  }
  sem_init(&thread->stopped, 0, 0);
  sem_init(&thread->go, 0, 0);
  auto* t = thread.get();
  t->fex = context->CreateThread();
  constexpr auto size = FEXCore::Core::InternalThreadState::CALLRET_STACK_SIZE;
  auto* area = static_cast<char*>(mmap(nullptr, size + 8192, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
  if (area == MAP_FAILED || mprotect(area + 4096, size, PROT_READ | PROT_WRITE)) std::abort();
  t->callret = area + 4096;
  t->fex->CallRetStackBase = t->callret;
  auto& state = t->state();
  if (wide) t->segments[0].L = 1;
  else t->segments[0].D = 1;
  FEXCore::Core::CPUState::SetGDTLimit(&t->segments[0], 0xfffff);
  state.segment_arrays[0] = state.segment_arrays[1] = t->segments;
  state.callret_sp = reinterpret_cast<uintptr_t>(t->callret) + size / 4;
  state.rip = t->code;
  const auto& r = program.start;
  state.gregs[REG_RAX] = r.eax;
  state.gregs[REG_RCX] = r.ecx;
  state.gregs[REG_RDX] = r.edx;
  state.gregs[REG_RBX] = t->code + r.ebx;
  state.gregs[REG_RSP] = t->stack;
  state.gregs[REG_RBP] = t->data;
  state.gregs[REG_RSI] = r.esi;
  state.gregs[REG_RDI] = r.edi;
  state.gregs[REG_R14] = r.r14;
  state.gregs[REG_R15] = r.r15;
  context->SetFlagsFromCompactedEFLAGS(t->fex, 0x202);
  t->host = std::thread([t] {
    self = t;
    fex_test_execute(*context, t->fex);
    t->done = true;
    self = nullptr;
  });
  return thread;
}

bool finish(std::unique_ptr<Thread>& thread) {
  thread->host.join();
  const auto r = thread->registers();
  const bool right = r.ebp == thread->data && thread->program->result(*thread, r);
  if (!right)
    printf("%s: ended with eax %x ecx %x edx %x esp %x flags %x, memory %x\n", thread->program->name, r.eax, r.ecx, r.edx, r.esp, thread->flags(),
           thread->word(8));
  context->DestroyThread(thread->fex);
  munmap(static_cast<char*>(thread->callret) - 4096, FEXCore::Core::InternalThreadState::CALLRET_STACK_SIZE + 8192);
  return right;
}

/* Suspends the threads that many times, in no order, all of them before the
 * first goes on, and lets them end. */
bool exercise(std::vector<std::unique_ptr<Thread>>& threads, unsigned times, std::mt19937& random) {
  std::vector<Thread*> turns;
  for (auto& thread : threads) turns.push_back(thread.get());
  while (times--) {
    std::shuffle(turns.begin(), turns.end(), random);
    for (auto* thread : turns) {
      if (!suspend(*thread) || !check(*thread)) return false;
      if (!times) thread->program->release(*thread);
    }
    for (auto* thread : turns) resume(*thread);
  }
  bool right = true;
  for (auto& thread : threads) right &= finish(thread);
  threads.clear();
  return right;
}
} // namespace

struct Mode {
  const char *lazy, *blocks, *cached;
  bool wide;
};

struct Process {
  Syscalls syscalls;
  std::invoke_result_t<decltype(&FEXCore::Context::Context::CreateNewContext), const FEXCore::HostFeatures&> owner;
  explicit Process(const Mode& mode) {
    namespace C = FEXCore::Config;
    wide = mode.wide;
    C::Initialize();
    C::Load();
    C::Set(C::CONFIG_IS64BIT_MODE, wide ? "1" : "0");
    C::Set(C::CONFIG_TSOENABLED, "0");
    C::Set(C::CONFIG_SMCCHECKS, "0"); /* or each instruction is a block, which it isn't on the console */
    C::Set(C::CONFIG_X87REDUCEDPRECISION, "1");
    C::Set(C::CONFIG_X87FASTSTACK, "1");
    C::Set(C::CONFIG_LAZYSUSPENDCHECKS, mode.lazy);
    C::Set(C::CONFIG_MULTIBLOCK, mode.blocks);
    C::Set(C::CONFIG_FLAGSWITHOUTFLAGM, "1");
    C::Set(C::CONFIG_COMPACTRETURNS, "1");
    C::Set(C::CONFIG_SLIMRETURNPOINTS, "1");
    C::Set(C::CONFIG_INDIRECTCALLCACHE, mode.cached);
    C::Set(C::CONFIG_GDBSERVER, wide ? "0" : "1"); /* has the checks, as the WOW64 module does */
    multiblock = *mode.blocks == '1';
    next_slot = 0;
    FEXCore::HostFeatures features {};
    features.DCacheLineLog2 = 4;
    fex_test_set_host_type(features, wide ? FEXCore::HostFeatures::HostTypeEnum::Arm64ec : FEXCore::HostFeatures::HostTypeEnum::Wow64);
    fex_test_fault_path(features);
    features.CPUMIDRs.assign(4, 0x411fd071);
    owner = FEXCore::Context::Context::CreateNewContext(features);
    context = owner.get();
    context->SetSignalDelegator(&signals);
    context->SetSyscallHandler(&syscalls);
    fex_test_exit_on_hlt(*context);
    if (!context->InitCore()) std::abort();
  }
};

int main(int argc, char** argv) {
  const unsigned seed = argc > 1 ? strtoul(argv[1], nullptr, 0) : 1, times = argc > 2 ? strtoul(argv[2], nullptr, 0) : 2;
  std::mt19937 random(seed);
  setvbuf(stdout, nullptr, _IOLBF, 0);
  LogMan::Throw::InstallHandler([](const char* message) { fprintf(stderr, "%s\n", message); std::abort(); });
  if (mmap(reinterpret_cast<void*>(uintptr_t(guest_base)), size_t(slot_size) * slots, PROT_READ | PROT_WRITE,
           MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0) == MAP_FAILED) {
    perror("mmap");
    return 2;
  }
  struct sigaction action {};
  action.sa_sigaction = fault_handler;
  action.sa_flags = SA_SIGINFO;
  sigaction(SIGSEGV, &action, nullptr);
  action.sa_sigaction = trap_handler;
  sigaction(SIGTRAP, &action, nullptr);
  struct sigaction interrupt {};
  interrupt.sa_handler = [](int) {};
  interrupt.sa_flags = SA_RESTART;
  sigaction(SIGUSR1, &interrupt, nullptr);
  const std::vector<Program> sizes[] = {programs32(), programs64()};
  size_t suspends = 0;

  /* The first suspend at any moment of the threads' first steps: before,
   * while and after code is compiled, linked and made to check. */
  if (argc > 3) {
    const unsigned rounds = strtoul(argv[3], nullptr, 0);
    for (unsigned round = 0; round < rounds; ++round) {
      const Mode mode {"1", random() & 1 ? "1" : "0", random() & 1 ? "1" : "0", (random() & 1) != 0};
      Process process(mode);
      const auto& all = sizes[mode.wide];
      std::vector<std::unique_ptr<Thread>> threads;
      const auto& program = all[random() % all.size()];
      for (unsigned i = 0; i < 3; ++i) threads.push_back(start(i ? all[random() % all.size()] : program));
      threads.push_back(start(program, threads[0]->code));
      if (const auto delay = random() % 4) usleep(random() % (delay * 1000));
      suspends += threads.size();
      if (!exercise(threads, 1, random)) return 1;
    }
    printf("%u first suspends of a process, %zu suspends: all right\n", rounds, suspends);
    return 0;
  }

  /* Blocks with their loops inside and blocks of one jump each, linked to each
   * other; calls through registers looked up and cached at the call. A few kinds
   * of code at a time: each thread waits for its turn on a core. */
  constexpr size_t together = 10;
  for (const auto& mode : std::initializer_list<Mode> {
         {"1", "1", "0", false}, {"1", "1", "1", false}, {"1", "0", "0", false}, {"1", "0", "1", false}, {"0", "1", "1", false}, {"0", "0", "0", false},
         {"1", "1", "0", true}, {"1", "0", "0", true}, {"0", "1", "0", true}, {"0", "0", "0", true}}) {
    const auto& all = sizes[mode.wide];
    for (size_t first = 0; first < all.size(); first += together) {
      const auto list = std::span(all).subspan(first, std::min(together, all.size() - first));
      Process process(mode);

      /* Half of the threads run on in the code buffer of before. */
      std::vector<std::unique_ptr<Thread>> threads;
      for (const auto& program : list) threads.push_back(start(program));
      usleep(100000);
      auto* other = context->CreateThread();
      context->ClearCodeCache(other);
      for (const auto& program : list) threads.push_back(start(program));
      usleep(100000);
      /* The first suspend comes while others compile and link. */
      std::vector<uint32_t> codes;
      for (auto& thread : threads) codes.push_back(thread->code);
      for (size_t i = 0; i < list.size(); ++i) threads.push_back(start(list[i], codes[i]));
      suspends += times * threads.size();
      if (!exercise(threads, times, random)) return 1;

      /* All code is made with its checks now. */
      for (size_t i = 0; i < list.size(); ++i) {
        threads.push_back(start(list[i]));
        threads.push_back(start(list[i], codes[i]));
        threads.push_back(start(list[i], codes[list.size() + i]));
      }
      suspends += times * threads.size();
      if (!exercise(threads, times, random)) return 1;
      context->DestroyThread(other);
    }
    printf("%d-bit, suspend checks %s, multiblock %s, call cache %s: %zu kinds of code, all right\n", mode.wide ? 64 : 32,
           *mode.lazy == '1' ? "patched in" : "in line", mode.blocks, mode.cached, all.size());
  }
  printf("%zu suspends, %u resets of the call-return stack\n", suspends, stack_resets.load());
  return 0;
}
