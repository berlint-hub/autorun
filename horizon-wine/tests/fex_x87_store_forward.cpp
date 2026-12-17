/* The experimental FEX's x87 store-to-load forwarding (carafe/dlls/
 * fex-experimental, X87StoreLoadForwarding.cpp): a float stored with FSTP and
 * loaded straight back with FLD comes from the register it was stored from,
 * and anything that may change the memory in between keeps the load. 32-bit
 * code with x87 reduced precision, as Prey and Doom 3 run on the console. */
#include <FEXCore/Config/Config.h>
#include <FEXCore/Core/Context.h>
#include <FEXCore/Core/HostFeatures.h>
#include <FEXCore/Debug/InternalThreadState.h>
#include <FEXCore/HLE/SyscallHandler.h>
#include <FEXCore/Utils/LogManager.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sys/mman.h>
#include <vector>
#include "fex_test_compat.h"

using namespace FEXCore::X86State;

class Syscalls final : public FEXCore::HLE::SyscallHandler {
public:
  void HandleSyscall(FEXCore::Core::CpuStateFrame*) override { std::abort(); }
  FEXCore::HLE::ExecutableRangeInfo QueryGuestExecutableRange(FEXCore::Core::InternalThreadState*, uint64_t) override {
    return {0x100000, 0x140000, true};
  }
  std::optional<FEXCore::ExecutableFileSectionInfo> LookupExecutableFileSection(FEXCore::Core::InternalThreadState*, uint64_t) override {
    return std::nullopt;
  }
};

static constexpr uint32_t data = 0x110100, sp = 0x120f00;

static void emit(std::vector<uint8_t>& code, std::initializer_list<uint8_t> bytes) {
  code.insert(code.end(), bytes);
}

/* An instruction with a 32-bit absolute address after its opcode bytes. */
static void emit_abs(std::vector<uint8_t>& code, std::initializer_list<uint8_t> bytes, uint32_t address) {
  emit(code, bytes);
  for (int i = 0; i < 4; i++) code.push_back(static_cast<uint8_t>(address >> (8 * i)));
}

static uint32_t bits(float value) {
  uint32_t result;
  memcpy(&result, &value, sizeof(result));
  return result;
}

int main(int argc, char** argv) {
  const bool dump = argc > 1 && !strcmp(argv[1], "dump");
  LogMan::Throw::InstallHandler([](const char* message) { fprintf(stderr, "%s\n", message); std::abort(); });
  if (mmap(reinterpret_cast<void*>(0x100000), 0x40000, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE,
           -1, 0) == MAP_FAILED) {
    return 2;
  }
  FEXCore::Config::Initialize();
  FEXCore::Config::Load();
  FEXCore::Config::Set(FEXCore::Config::CONFIG_IS64BIT_MODE, "0");
  FEXCore::Config::Set(FEXCore::Config::CONFIG_TSOENABLED, "0");
  FEXCore::Config::Set(FEXCore::Config::CONFIG_X87REDUCEDPRECISION, "1");
  /* No code checks: with them each instruction of code in writable memory is
   * checked and a block of its own, as no game's code is. */
  FEXCore::Config::Set(FEXCore::Config::CONFIG_SMCCHECKS, "0");
  if (dump) {
    FEXCore::Config::Set(FEXCore::Config::CONFIG_DUMPIR, "stdout");
    FEXCore::Config::Set(FEXCore::Config::CONFIG_PASSMANAGERDUMPIR, "2"); // afteropt, as a number: Set takes no names
  }
  FEXCore::HostFeatures features {};
  features.DCacheLineLog2 = 4;
  fex_test_set_host_type(features, FEXCore::HostFeatures::HostTypeEnum::Wow64);
  features.CPUMIDRs.assign(4, 0x411fd071);
  auto context = FEXCore::Context::Context::CreateNewContext(features);
  Syscalls syscalls;
  FEXCore::SignalDelegator signals;
  context->SetSignalDelegator(&signals);
  context->SetSyscallHandler(&syscalls);
  fex_test_exit_on_hlt(*context);
  if (!context->InitCore()) return 2;

  const float a = 1.1f, b = 3.7f, c = -42.25f;
  memcpy(reinterpret_cast<void*>(data), &a, 4);
  memcpy(reinterpret_cast<void*>(data + 4), &b, 4);
  memcpy(reinterpret_cast<void*>(sp + 24), &c, 4);

  std::vector<uint8_t> code;
  /* 0: FLD a; FMUL b; FSTP [ESP+12]; FLD [ESP+12]; FSTP r0: forwarded. */
  emit_abs(code, {0xd9, 0x05}, data);
  emit_abs(code, {0xd8, 0x0d}, data + 4);
  emit(code, {0xd9, 0x5c, 0x24, 0x0c});
  emit(code, {0xd9, 0x44, 0x24, 0x0c});
  emit_abs(code, {0xd9, 0x1d}, data + 0x10);
  /* 1: a byte stored into the float between: the load sees it. */
  emit_abs(code, {0xd9, 0x05}, data);
  emit_abs(code, {0xd8, 0x0d}, data + 4);
  emit(code, {0xd9, 0x5c, 0x24, 0x10});
  emit(code, {0xc6, 0x44, 0x24, 0x13, 0xc1});
  emit(code, {0xd9, 0x44, 0x24, 0x10});
  emit_abs(code, {0xd9, 0x1d}, data + 0x14);
  /* 2: another address loaded after the store. */
  emit_abs(code, {0xd9, 0x05}, data);
  emit(code, {0xd9, 0x5c, 0x24, 0x14});
  emit(code, {0xd9, 0x44, 0x24, 0x18});
  emit_abs(code, {0xd9, 0x1d}, data + 0x18);
  /* 3: the float's bits read by MOV after the store. */
  emit_abs(code, {0xd9, 0x05}, data);
  emit_abs(code, {0xd8, 0x0d}, data + 4);
  emit(code, {0xd9, 0x5c, 0x24, 0x1c});
  emit(code, {0x8b, 0x44, 0x24, 0x1c});
  emit_abs(code, {0xa3}, data + 0x1c);
  /* 4: a chain, the reloaded value squared: FLD a; FDIV b; FSTP; FLD; FMUL ST0,ST0. */
  emit_abs(code, {0xd9, 0x05}, data);
  emit_abs(code, {0xd8, 0x35}, data + 4);
  emit(code, {0xd9, 0x5c, 0x24, 0x0c});
  emit(code, {0xd9, 0x44, 0x24, 0x0c});
  emit(code, {0xd8, 0xc8});
  emit_abs(code, {0xd9, 0x1d}, data + 0x20);
  /* 5: ESP moved between: [ESP+12] is another address then. */
  emit_abs(code, {0xd9, 0x05}, data);
  emit(code, {0xd9, 0x5c, 0x24, 0x0c});
  emit(code, {0x83, 0xc4, 0x04});
  emit(code, {0xd9, 0x44, 0x24, 0x0c});
  emit(code, {0x83, 0xec, 0x04});
  emit_abs(code, {0xd9, 0x1d}, data + 0x24);
  /* 6: FNSTCW then MOVZX of it, as the C runtime's _ftol does: forwarded. */
  emit(code, {0xd9, 0x7c, 0x24, 0x08});
  emit(code, {0x0f, 0xb7, 0x44, 0x24, 0x08});
  emit_abs(code, {0xa3}, data + 0x28);
  /* 7: FNSTCW, its rounding bits set by OR in memory, then MOVZX: not. */
  emit(code, {0xd9, 0x7c, 0x24, 0x08});
  emit(code, {0x80, 0x4c, 0x24, 0x09, 0x0c});
  emit(code, {0x0f, 0xb7, 0x44, 0x24, 0x08});
  emit_abs(code, {0xa3}, data + 0x2c);
  emit(code, {0xf4});

  const uintptr_t entry = 0x100000;
  memcpy(reinterpret_cast<void*>(entry), code.data(), code.size());
  auto thread = context->CreateThread();
  auto& state = thread->CurrentFrame->State;
  FEXCore::Core::CPUState::gdt_segment segments[32] {};
  segments[0].D = 1;
  FEXCore::Core::CPUState::SetGDTLimit(&segments[0], 0xfffff);
  state.segment_arrays[0] = state.segment_arrays[1] = segments;
  state.callret_sp = 0x138000;
  state.rip = entry;
  state.gregs[REG_RSP] = sp;
  context->SetFlagsFromCompactedEFLAGS(thread, 0x246);
  fex_test_execute(*context, thread);

  uint32_t r[8];
  memcpy(r, reinterpret_cast<void*>(data + 0x10), sizeof(r));
  const float product = static_cast<float>(static_cast<double>(a) * static_cast<double>(b));
  const float quotient = static_cast<float>(static_cast<double>(a) / static_cast<double>(b));
  const float square = static_cast<float>(static_cast<double>(quotient) * static_cast<double>(quotient));
  float a_at_16;
  memcpy(&a_at_16, reinterpret_cast<void*>(sp + 16), 4);
  /* The control word a thread starts with, and with rounding toward zero. */
  const uint32_t expect[8] = {bits(product), (bits(product) & 0x00ffffffu) | 0xc1000000u, bits(c), bits(product), bits(square),
                              bits(a_at_16), 0x037f, 0x0f7f};
  const char* names[8] = {"forwarded", "byte between", "other address", "bits by MOV", "chain", "ESP moved",
                          "control word", "control word changed"};
  bool passed = true;
  for (int i = 0; i < 8; i++) {
    const bool ok = r[i] == expect[i];
    passed &= ok;
    fprintf(dump ? stderr : stdout, "x87 store forwarding %s: %s %08x expected %08x\n", names[i], ok ? "PASS" : "FAIL", r[i],
            expect[i]);
  }
  context->DestroyThread(thread);
  return passed ? 0 : 1;
}
