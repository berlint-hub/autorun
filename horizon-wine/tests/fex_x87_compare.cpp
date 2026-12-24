/* x87 compares and the branches on them, and x87 maths on floats, on every
 * FEX: right whatever is read afterwards. The experimental build
 * (carafe/dlls/fex-experimental 0006) makes FCOMP, FNSTSW AX, TEST AH and a
 * jump one compare and one branch, leaves out AX and the condition bits when
 * nothing reads them, and works out one operation on two floats in single
 * precision. 32-bit code with the options Prey and Doom 3 run with on the
 * console. "dump" runs four such compares and three such operations alone and
 * prints their IR, for check-fex-core.sh to count what is left. */
#include <FEXCore/Config/Config.h>
#include <FEXCore/Core/Context.h>
#include <FEXCore/Core/HostFeatures.h>
#include <FEXCore/Debug/InternalThreadState.h>
#include <FEXCore/HLE/SyscallHandler.h>
#include <FEXCore/Utils/LogManager.h>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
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

/* Code from 0x100000, what it reads at floats and doubles, what it writes at
 * results. */
static constexpr uint32_t entry = 0x100000, floats = 0x11f000, doubles = 0x11f400, results = 0x128000, sp = 0x127f00;
static constexpr uint32_t results_end = 0x137000;

static std::vector<uint8_t> code;

static void emit(std::initializer_list<uint8_t> bytes) {
  code.insert(code.end(), bytes);
}

static void emit32(uint32_t value) {
  for (int i = 0; i < 4; i++) code.push_back(static_cast<uint8_t>(value >> (8 * i)));
}

/* An instruction with a 32-bit absolute address after its opcode bytes. */
static void emit_abs(std::initializer_list<uint8_t> bytes, uint32_t address) {
  emit(bytes);
  emit32(address);
}

static uint32_t bits(float value) {
  uint32_t result;
  memcpy(&result, &value, sizeof(result));
  return result;
}

/* The condition codes of an x87 compare as FNSTSW puts them in AH. */
static uint8_t status(double a, double b) {
  if (std::isnan(a) || std::isnan(b)) return 0x45;
  return a < b ? 0x01 : a == b ? 0x40 : 0x00;
}

struct expectation {
  uint32_t address, value, mask;
  bool is_float;
  char what[96];
};
static std::vector<expectation> expected;
static uint32_t next_result = results;

static uint32_t expect(uint32_t value, uint32_t mask, bool is_float, const char* format, ...) __attribute__((format(printf, 4, 5)));
static uint32_t expect(uint32_t value, uint32_t mask, bool is_float, const char* format, ...) {
  expectation e {next_result, value, mask, is_float, {}};
  va_list args;
  va_start(args, format);
  vsnprintf(e.what, sizeof(e.what), format, args);
  va_end(args);
  expected.push_back(e);
  next_result += 4;
  return e.address;
}

static const float float_values[] = {1.1f, 3.7f, -42.25f, 0.0f, -0.0f, 1.0f, 1e-38f, 3e-39f, 1e-45f, 3.4e38f, 16777217.0f, 0.1f,
                                     std::numeric_limits<float>::infinity(), std::numeric_limits<float>::quiet_NaN()};
static constexpr int float_count = sizeof(float_values) / sizeof(float_values[0]);
/* Less, equal, greater, unordered; the last double is no float. */
static const double double_values[] = {1.1, 0.5, -3.0, 0.0, 0.10000000149011613};
static const int pairs[][2] = {{0, 1}, {0, 0}, {1, 0}, {0, 13}, {3, 4}, {2, 5}};

/* How the operands reach the compare. */
enum compare { FCOMP_M32, FCOM_M32_POP, FCOMPP, FUCOMPP, FTST, FCOMP_M64, COMPARES };
/* What is read once the branch is over. */
enum after { NOTHING, AX, FLAGS, STATUS, AFTERS };

static void compare_and_branch(int kind, int a, int b, uint8_t mask, uint8_t jump, int read, bool other_block) {
  const double left = float_values[a];
  const double right = kind == FTST ? 0.0 : kind == FCOMP_M64 ? double_values[b % 5] : float_values[b];
  const uint8_t ah = status(left, right), result = ah & mask;
  const bool zero = !result, parity = !(__builtin_popcount(result) & 1);
  const bool taken = jump == 0x74 ? zero : jump == 0x75 ? !zero : jump == 0x7a ? parity : !parity;
  char name[64];
  snprintf(name, sizeof(name), "compare %d of %d,%d mask %02x jump %02x read %d%s", kind, a, b, mask, jump, read,
           other_block ? " from another block" : "");

  switch (kind) {
  case FCOMP_M32:
    emit_abs({0xd9, 0x05}, floats + a * 4);
    emit_abs({0xd8, 0x1d}, floats + b * 4);
    break;
  case FCOM_M32_POP:
    emit_abs({0xd9, 0x05}, floats + a * 4);
    emit_abs({0xd8, 0x15}, floats + b * 4);
    break;
  case FCOMPP:
  case FUCOMPP:
    emit_abs({0xd9, 0x05}, floats + b * 4);
    emit_abs({0xd9, 0x05}, floats + a * 4);
    if (kind == FCOMPP) emit({0xde, 0xd9});
    else emit({0xda, 0xe9});
    break;
  case FTST:
    emit_abs({0xd9, 0x05}, floats + a * 4);
    emit({0xd9, 0xe4});
    break;
  case FCOMP_M64:
    emit_abs({0xd9, 0x05}, floats + a * 4);
    emit_abs({0xdc, 0x1d}, doubles + (b % 5) * 8);
    break;
  }
  if (other_block) emit({0xeb, 0x00}); /* JMP to the next instruction */
  emit({0xdf, 0xe0});                  /* FNSTSW AX */
  emit({0xf6, 0xc4, mask});            /* TEST AH, mask */
  emit({jump, 0x07});
  emit({0xba});                        /* MOV EDX, 0 */
  emit32(0);
  emit({0xeb, 0x05});
  emit({0xba});                        /* MOV EDX, 1 */
  emit32(1);
  emit_abs({0x89, 0x15}, expect(taken, ~0u, false, "%s", name));
  if (read == AX) emit_abs({0xa3}, expect(static_cast<uint32_t>(ah) << 8, 0x4500, false, "%s: AX", name));
  if (read == FLAGS) {
    /* ZF and PF, and SF, CF and OF cleared. */
    const uint32_t flags = (zero ? 0x40 : 0) | (parity ? 0x04 : 0);
    emit({0x9c});
    emit_abs({0x8f, 0x05}, expect(flags, 0x8c5, false, "%s: flags", name));
  }
  if (read == STATUS) {
    emit({0xb8});
    emit32(0);
    emit({0xdf, 0xe0});
    emit_abs({0xa3}, expect(static_cast<uint32_t>(ah) << 8, 0x4500, false, "%s: status word", name));
  }
  if (kind == FCOM_M32_POP || kind == FTST) emit({0xdd, 0xd8}); /* FSTP ST0 */
  emit({0x31, 0xc0});                                          /* XOR EAX, EAX: AX and the flags are dead */
}

/* FLD a; an operation with b; FSTP DWORD: the float a double's result rounds to. */
static void operation(int which, int a, int b) {
  volatile double left = float_values[a], right = float_values[b], result = 0.0;
  static constexpr uint8_t modrm[] = {0x05, 0x25, 0x0d, 0x35};
  switch (which) {
  case 0: result = left + right; break;
  case 1: result = left - right; break;
  case 2: result = left * right; break;
  case 3: result = left / right; break;
  case 4: result = std::sqrt(left); break;
  }
  const float rounded = static_cast<float>(result);
  emit_abs({0xd9, 0x05}, floats + a * 4);
  if (which == 4) emit({0xd9, 0xfa});
  else emit_abs({0xd8, modrm[which]}, floats + b * 4);
  emit_abs({0xd9, 0x1d}, expect(bits(rounded), ~0u, true, "operation %d of %d and %d", which, a, b));
}

/* (a + b) * c: a chain, worked out in doubles and rounded once. */
static void chain(int a, int b, int c) {
  volatile double sum = static_cast<double>(float_values[a]) + static_cast<double>(float_values[b]);
  volatile double product = sum * static_cast<double>(float_values[c]);
  const float rounded = static_cast<float>(product);
  emit_abs({0xd9, 0x05}, floats + a * 4);
  emit_abs({0xd8, 0x05}, floats + b * 4);
  emit_abs({0xd8, 0x0d}, floats + c * 4);
  emit_abs({0xd9, 0x1d}, expect(bits(rounded), ~0u, true, "chain of %d, %d and %d", a, b, c));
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
  FEXCore::Config::Set(FEXCore::Config::CONFIG_MULTIBLOCK, "1");
  FEXCore::Config::Set(FEXCore::Config::CONFIG_SMCCHECKS, "0");
#ifdef FEX_TEST_CARAFE
  FEXCore::Config::Set(FEXCore::Config::CONFIG_X87FASTSTACK, argc > 1 && !strcmp(argv[1], "slow") ? "0" : "1");
  FEXCore::Config::Set(FEXCore::Config::CONFIG_FLAGSWITHOUTFLAGM, "1");
#endif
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

  memcpy(reinterpret_cast<void*>(floats), float_values, sizeof(float_values));
  memcpy(reinterpret_cast<void*>(doubles), double_values, sizeof(double_values));

  if (dump) {
    compare_and_branch(FCOMP_M32, 0, 1, 0x41, 0x74, NOTHING, false);
    compare_and_branch(FCOMP_M32, 0, 1, 0x05, 0x7a, NOTHING, false);
    compare_and_branch(FCOMPP, 0, 1, 0x44, 0x7b, NOTHING, false);
    compare_and_branch(FTST, 0, 1, 0x01, 0x75, NOTHING, false);
    operation(0, 0, 1);
    operation(2, 0, 1);
    operation(4, 0, 0);
  } else {
    static constexpr uint8_t masks[] = {0x01, 0x04, 0x05, 0x40, 0x41, 0x44, 0x45}, jumps[] = {0x74, 0x75, 0x7a, 0x7b};
    int turn = 0;
    /* Every mask, jump and outcome with nothing read afterwards, and each
     * with one of the other things in turn. */
    for (uint8_t mask : masks) for (uint8_t jump : jumps) for (const auto& pair : pairs) {
      compare_and_branch(turn % COMPARES, pair[0], pair[1], mask, jump, NOTHING, false);
      compare_and_branch((turn / 5) % COMPARES, pair[0], pair[1], mask, jump, 1 + turn % (AFTERS - 1), turn % 4 == 0);
      turn++;
    }
    for (int which = 0; which < 5; which++) for (int a = 0; a < float_count; a++) for (int b = 0; b < float_count; b++) {
      if (which < 4 || !b) operation(which, a, b);
    }
    for (int a = 0; a < float_count; a++) chain(a, (a + 1) % float_count, 11);
    chain(0, 1, 1);
    chain(10, 5, 11);
  }
  emit({0xf4});
  if (entry + code.size() > floats || next_result > results_end) {
    fprintf(stderr, "x87 compares: %zu bytes of code and %u of results do not fit\n", code.size(), next_result - results);
    return 2;
  }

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

  int failed = 0;
  for (const auto& e : expected) {
    const uint32_t value = *reinterpret_cast<const uint32_t*>(e.address);
    const bool nan = e.is_float && (e.value & 0x7fffffff) > 0x7f800000;
    if (nan ? (value & 0x7fffffff) > 0x7f800000 : ((value ^ e.value) & e.mask) == 0) continue;
    if (failed++ < 10) fprintf(stderr, "x87 %s: %08x, expected %08x\n", e.what, value & e.mask, e.value);
  }
  fprintf(dump ? stderr : stdout, "x87 compares and operations%s: %zu results, %d wrong\n",
          argc > 1 && !dump ? " without the fast stack" : "", expected.size(), failed);
  context->DestroyThread(thread);
  return failed ? 1 : 0;
}
