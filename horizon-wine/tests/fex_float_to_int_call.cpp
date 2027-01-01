/* A float turned into an integer by a function called through a pointer, as the
 * engines of Quake III's family do for every vertex they light: on every FEX the
 * result is that of the function the pointer leads to at that moment. The
 * experimental build (carafe/dlls/fex-experimental 0014) converts in place when
 * the function is CVTTSS2SI EAX, XMM0 and RET, so the same translated code is run
 * here with the pointer on that function, on others, inside it, at the end of a
 * page, and with the function changed where it is.
 * fex_float_to_int_call [dump]: "dump" prints the IR of the loop, for
 * check-fex-core.sh to count the conversions in it. */
#include <FEXCore/Config/Config.h>
#include <FEXCore/Core/Context.h>
#include <FEXCore/Core/HostFeatures.h>
#include <FEXCore/Debug/InternalThreadState.h>
#include <FEXCore/HLE/SyscallHandler.h>
#include <FEXCore/Utils/LogManager.h>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <sys/mman.h>
#include "fex_test_compat.h"

using namespace FEXCore::X86State;

static constexpr uint32_t base = 0x1000000, size = 0x100000;
static constexpr uint32_t entry = base, helpers = base + 0x10000, table = base + 0x20000, inputs = base + 0x21000;
static constexpr uint32_t results = base + 0x22000, stack = base + 0x80000, last_page = base + 0xf0000;

class Syscalls final : public FEXCore::HLE::SyscallHandler {
public:
  void HandleSyscall(FEXCore::Core::CpuStateFrame*) override { std::abort(); }
  FEXCore::HLE::ExecutableRangeInfo QueryGuestExecutableRange(FEXCore::Core::InternalThreadState*, uint64_t) override { return {base, size, true}; }
  std::optional<FEXCore::ExecutableFileSectionInfo> LookupExecutableFileSection(FEXCore::Core::InternalThreadState*, uint64_t) override {
    return std::nullopt;
  }
};

static constexpr uint8_t program[] = {
  0xf3, 0x0f, 0x10, 0x36,                   //  0 movss  xmm6, [rsi]
  0x41, 0x83, 0xfc, 0x05,                   //    cmp    r12d, 5
  0x0f, 0x28, 0xc6,                         //    movaps xmm0, xmm6
  0xff, 0x93, 0x18, 0x01, 0x00, 0x00,       //    call   [rbx+0x118]
  0x0f, 0x28, 0xc6,                         //    movaps xmm0, xmm6
  0x89, 0x07,                               //    mov    [rdi], eax
  0x0f, 0x92, 0x47, 0x0c,                   //    setb   [rdi+12]      the flags are those of before the call
  0x0f, 0x94, 0x47, 0x0d,                   //    sete   [rdi+13]
  0x0f, 0x9a, 0x47, 0x0e,                   //    setp   [rdi+14]
  0x0f, 0x9c, 0x47, 0x0f,                   //    setl   [rdi+15]
  0x4c, 0x8b, 0x93, 0x18, 0x01, 0x00, 0x00, //    mov    r10, [rbx+0x118]
  0xf3, 0x0f, 0x58, 0xc7,                   //    addss  xmm0, xmm7
  0x41, 0xff, 0xd2,                         //    call   r10
  0xba, 0xff, 0x00, 0x00, 0x00,             //    mov    edx, 255
  0x39, 0xd0,                               //    cmp    eax, edx
  0x0f, 0x4f, 0xc2,                         //    cmovg  eax, edx
  0x89, 0x47, 0x04,                         //    mov    [rdi+4], eax
  0x89, 0x67, 0x08,                         //    mov    [rdi+8], esp
  0x41, 0x0f, 0x54, 0xf0,                   //    andps  xmm6, xmm8
  0x0f, 0x28, 0xc6,                         //    movaps xmm0, xmm6
  0xff, 0x93, 0x20, 0x01, 0x00, 0x00,       //    call   [rbx+0x120]    a float back, not an integer
  0xf3, 0x0f, 0x11, 0x47, 0x10,             //    movss  [rdi+16], xmm0
  0x48, 0x83, 0xc6, 0x04,                   //    add    rsi, 4
  0x48, 0x83, 0xc7, 0x14,                   //    add    rdi, 20
  0x41, 0x83, 0xec, 0x01,                   //    sub    r12d, 1
  0x75, 0x9c,                               //    jnz    0
  0xf4,                                     //    hlt
};

struct result {
  int32_t first, second;
  uint32_t stack;
  uint8_t below, equal, parity, less;
  float root;
};

static const float values[] = {
  0.0f, -0.0f, 0.5f, -0.5f, 1.5f, 2.5f, -1.5f, 254.99f, 255.0f, 256.0f, 1e6f, -1e6f, 16777217.0f,
  2147483520.0f, 2147483648.0f, -2147483648.0f, 4294967296.0f, -4294967296.0f, 1e20f, -1e20f, 1e-40f,
  std::numeric_limits<float>::infinity(), -std::numeric_limits<float>::infinity(), std::numeric_limits<float>::quiet_NaN(),
};
static constexpr unsigned count = sizeof(values) / sizeof(values[0]);

static int32_t whole(float value) {
  return value >= -2147483648.0f && value < 2147483648.0f ? int32_t(value) : INT32_MIN;
}
static int32_t truncated(float value) { return whole(value); }
static int32_t nearest(float value) { return whole(std::nearbyint(value)); }
static int32_t constant(float) { return 42; }

static void put(uint32_t address, std::initializer_list<uint8_t> bytes) {
  memcpy(reinterpret_cast<void*>(uintptr_t(address)), bytes.begin(), bytes.size());
}

int main(int argc, char** argv) {
  const bool dump = argc > 1 && !strcmp(argv[1], "dump");
  LogMan::Throw::InstallHandler([](const char* message) { fprintf(stderr, "%s\n", message); std::abort(); });
  if (mmap(reinterpret_cast<void*>(uintptr_t(base)), size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0) == MAP_FAILED) {
    return 2;
  }
  /* Nothing behind the last page: a function in its last eight bytes. */
  mprotect(reinterpret_cast<void*>(uintptr_t(last_page + 0x1000)), base + size - last_page - 0x1000, PROT_NONE);

  FEXCore::Config::Initialize();
  FEXCore::Config::Load();
  FEXCore::Config::Set(FEXCore::Config::CONFIG_IS64BIT_MODE, "1");
  FEXCore::Config::Set(FEXCore::Config::CONFIG_TSOENABLED, "0");
  FEXCore::Config::Set(FEXCore::Config::CONFIG_MULTIBLOCK, "1");
  FEXCore::Config::Set(FEXCore::Config::CONFIG_MAXINST, "5000");
  FEXCore::Config::Set(FEXCore::Config::CONFIG_SMCCHECKS, "0");
#ifdef FEX_TEST_EXPERIMENTAL
  // The loop reads flags from before its call, to see that the conversion in
  // place leaves them alone. No compiler does that (fex_calls64.cpp has those).
  FEXCore::Config::Set(FEXCore::Config::CONFIG_ABILOCALFLAGS, "0");
#endif
  if (dump) {
    FEXCore::Config::Set(FEXCore::Config::CONFIG_DUMPIR, "stdout");
    FEXCore::Config::Set(FEXCore::Config::CONFIG_PASSMANAGERDUMPIR, "2"); // afteropt, as a number: Set takes no names
  }
  FEXCore::HostFeatures features {};
  features.DCacheLineLog2 = 4;
  fex_test_set_host_type(features, FEXCore::HostFeatures::HostTypeEnum::Arm64ec);
  features.CPUMIDRs.assign(4, 0x411fd071);
  auto context = FEXCore::Context::Context::CreateNewContext(features);
  Syscalls syscalls;
  FEXCore::SignalDelegator signals;
  context->SetSignalDelegator(&signals);
  context->SetSyscallHandler(&syscalls);
  fex_test_exit_on_hlt(*context);
  if (!context->InitCore()) return 2;
  auto thread = context->CreateThread();
  auto& state = thread->CurrentFrame->State;
  FEXCore::Core::CPUState::gdt_segment segments[32] {};
  segments[0].L = 1;
  FEXCore::Core::CPUState::SetGDTLimit(&segments[0], 0xfffff);
  state.segment_arrays[0] = state.segment_arrays[1] = segments;

  memcpy(reinterpret_cast<void*>(uintptr_t(entry)), program, sizeof(program));
  memcpy(reinterpret_cast<void*>(uintptr_t(inputs)), values, sizeof(values));
  put(helpers + 0x00, {0xf3, 0x0f, 0x2c, 0xc0, 0xc3, 0x66, 0x2e, 0x0f});                   // the helper, and padding
  put(helpers + 0x20, {0xf3, 0x0f, 0x2c, 0xc0, 0xc3, 0xb8, 0x2a, 0x00, 0x00, 0x00, 0xc3}); // the helper; at 5 MOV EAX, 42; RET
  put(helpers + 0x44, {0xf3, 0x0f, 0x2c, 0xc0, 0xc3});                                     // the helper, not at eight bytes
  put(helpers + 0x60, {0xf3, 0x0f, 0x2d, 0xc0, 0xc3});                                     // CVTSS2SI: to the nearest
  put(helpers + 0x80, {0xf3, 0x0f, 0x51, 0xc0, 0xc3});                                     // SQRTSS
  put(helpers + 0xa0, {0xf3, 0x0f, 0x2c, 0xc0, 0xc3});                                     // the helper, changed below
  put(helpers + 0xc0, {0xf3, 0x0f, 0x2c, 0xc0, 0x90, 0x89, 0xc0, 0xc3});                   // no return where the helper has it
  put(last_page + 0xff8, {0xf3, 0x0f, 0x2c, 0xc0, 0xc3});                                  // the helper, the last there is
  *reinterpret_cast<uint64_t*>(uintptr_t(table + 0x120)) = helpers + 0x80;

  const struct {
    const char* name;
    uint32_t function;
    int32_t (*expected)(float);
  } runs[] = {
    {"the helper", helpers, truncated},
    {"another function", helpers + 0x60, nearest},
    {"the helper again", helpers + 0x20, truncated},
    {"a function behind the helper", helpers + 0x25, constant},
    {"the helper at four bytes", helpers + 0x44, truncated},
    {"the helper at the end of a page", last_page + 0xff8, truncated},
    {"the helper, to be changed", helpers + 0xa0, truncated},
    {"the helper changed where it is", helpers + 0xa0, constant},
    {"a longer function", helpers + 0xc0, truncated},
  };
  int failed = 0;
  for (const auto& run : runs) {
    if (run.expected == constant && run.function == helpers + 0xa0) {
      /* What a program does that writes code: FEX is told (the call may have been translated). */
      put(helpers + 0xa0, {0xb8, 0x2a, 0x00, 0x00, 0x00, 0xc3});
      const auto lock = std::unique_lock(context->GetCodeInvalidationMutex());
      context->InvalidateCodeBuffersCodeRange(helpers + 0xa0, 8);
      context->InvalidateThreadCachedCodeRange(thread, helpers + 0xa0, 8);
    }
    *reinterpret_cast<uint64_t*>(uintptr_t(table + 0x118)) = run.function;
    memset(reinterpret_cast<void*>(uintptr_t(results)), 0xee, count * sizeof(result));
    state.callret_sp = stack + 0x8000;
    state.rip = entry;
    state.gregs[REG_RSP] = stack;
    state.gregs[REG_RBX] = table;
    state.gregs[REG_RSI] = inputs;
    state.gregs[REG_RDI] = results;
    state.gregs[REG_R12] = count;
    state.gregs[REG_RAX] = ~0ULL;
    memset(state.xmm.sse.data, 0, sizeof(state.xmm.sse.data));
    const float ten = 10.0f;
    const uint32_t positive = 0x7fffffff;
    memcpy(state.xmm.sse.data[7], &ten, 4);
    memcpy(state.xmm.sse.data[8], &positive, 4);
    context->SetFlagsFromCompactedEFLAGS(thread, 0x202);
    fex_test_execute(*context, thread);

    const auto* found = reinterpret_cast<const result*>(uintptr_t(results));
    for (unsigned i = 0; i < count; i++) {
      const int left = int(count - i) - 5;
      const int32_t second = run.expected(values[i] + ten);
      const float root = std::sqrt(std::fabs(values[i]));
      const bool even = __builtin_popcount(left & 0xff) % 2 == 0;
      if (found[i].first == run.expected(values[i]) && found[i].second == (second > 255 ? 255 : second) && found[i].stack == stack &&
          found[i].below == (left < 0) && found[i].equal == !left && found[i].parity == even && found[i].less == (left < 0) &&
          (found[i].root == root || (std::isnan(found[i].root) && std::isnan(root)))) continue;
      if (failed++ < 10) {
        fprintf(stderr, "%s, %g: %d %d, stack %x, flags %d%d%d%d, root %g\n", run.name, values[i], found[i].first, found[i].second,
                found[i].stack, found[i].below, found[i].equal, found[i].parity, found[i].less, found[i].root);
      }
    }
    if (dump) break;
  }
  fprintf(dump ? stderr : stdout, "float to integer calls: %zu functions, %u floats, %d wrong\n", sizeof(runs) / sizeof(runs[0]), count, failed);
  context->DestroyThread(thread);
  return failed ? 1 : 0;
}
