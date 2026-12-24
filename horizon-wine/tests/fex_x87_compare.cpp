/* x87 compares and the branches on them, and x87 maths on floats, on every
 * FEX: right whatever is read afterwards, and on whichever way of the branch.
 * The experimental build (carafe/dlls/fex-experimental 0006, 0009) makes FCOMP,
 * FNSTSW AX, TEST AH and a jump one compare and one branch, makes AX, the
 * condition bits and the flags only on the ways that read them, and works out
 * one operation on two floats in single precision (0007). FISTP rounds as the
 * control word says. 32-bit code with the options Prey and Doom 3 run with on
 * the console. "dump" runs four such compares and three such operations alone
 * and prints their IR, for check-fex-core.sh to count what is left. */
#include <FEXCore/Config/Config.h>
#include <FEXCore/Core/Context.h>
#include <FEXCore/Core/HostFeatures.h>
#include <FEXCore/Debug/InternalThreadState.h>
#include <FEXCore/HLE/SyscallHandler.h>
#include <FEXCore/Utils/LogManager.h>
#include <cfenv>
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
    return {0x100000, 0x80000, true};
  }
  std::optional<FEXCore::ExecutableFileSectionInfo> LookupExecutableFileSection(FEXCore::Core::InternalThreadState*, uint64_t) override {
    return std::nullopt;
  }
};

/* Code from 0x100000, what it reads at floats and doubles, what it writes at
 * results. */
static constexpr uint32_t entry = 0x100000, floats = 0x15f000, doubles = 0x15f400, results = 0x168000, sp = 0x167f00;
static constexpr uint32_t results_end = 0x177000, memory_size = 0x80000;
/* What is at a result nothing has written, and the control words of the four
 * roundings, before the doubles' end. */
static constexpr uint32_t untouched = 0x5a5a5a5a, controls = 0x15f480;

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
/* Halves, and what is not whole on both sides of zero; at the control words' end. */
static const double rounded_values[] = {0.5, 1.5, 2.5, -0.5, -1.5, 0.75, -0.75, 1e9 + 0.25, -1e9 - 0.75, 0.0, 1099511627777.5, -1099511627777.5};
static constexpr uint32_t rounded = controls + 8;
static const int pairs[][2] = {{0, 1}, {0, 0}, {1, 0}, {0, 13}, {3, 4}, {2, 5}};

/* How the operands reach the compare. */
enum compare { FCOMP_M32, FCOM_M32_POP, FCOMPP, FUCOMPP, FTST, FCOMP_M64, COMPARES };
/* What is read, and where: once the branch is over, or on one way of it. */
enum after { NOTHING, AX, FLAGS, STATUS, AX_STATUS, AFTERS };
enum where { OVER, TAKEN, NOT_TAKEN, WHERES };

/* Stores what is to be read, which is only there when the code is run. TOP was
 * that at the FNSTSW AX. */
static void emit_read(int read, uint8_t ah, uint8_t mask, unsigned top, bool run, const char* name) {
  const uint8_t result = ah & mask;
  const auto stored = [&](uint32_t value) { return run ? value : untouched; };
  if (read == AX || read == AX_STATUS) emit_abs({0xa3}, expect(stored(static_cast<uint32_t>(ah) << 8 | top << 11), 0x7f00, false, "%s: AX", name));
  if (read == FLAGS) {
    /* ZF and PF, and SF, CF and OF cleared. */
    const uint32_t flags = (result ? 0 : 0x40) | (__builtin_popcount(result) & 1 ? 0 : 0x04);
    emit({0x9c});
    emit_abs({0x8f, 0x05}, expect(stored(flags), 0x8c5, false, "%s: flags", name));
  }
  if (read == STATUS || read == AX_STATUS) {
    emit({0xb8});
    emit32(0);
    emit({0xdf, 0xe0});
    emit_abs({0xa3}, expect(stored(static_cast<uint32_t>(ah) << 8), 0x4500, false, "%s: status word", name));
  }
}

/* Whether JZ, JNZ, JP or JNP is taken after a TEST with this result. */
static bool jumps(uint8_t result, uint8_t jump) {
  const bool zero = !result, parity = !(__builtin_popcount(result) & 1);
  return jump == 0x74 ? zero : jump == 0x75 ? !zero : jump == 0x7a ? parity : !parity;
}

static void compare_and_branch(int kind, int a, int b, uint8_t mask, uint8_t jump, int read, bool other_block, int where = OVER) {
  const double left = float_values[a];
  const double right = kind == FTST ? 0.0 : kind == FCOMP_M64 ? double_values[b % 5] : float_values[b];
  const uint8_t ah = status(left, right);
  const bool taken = jumps(ah & mask, jump);
  const unsigned top = kind == FCOM_M32_POP || kind == FTST ? 7 : 0;
  static constexpr const char* places[] = {"", " when taken", " when not taken"};
  char name[80];
  snprintf(name, sizeof(name), "compare %d of %d,%d mask %02x jump %02x read %d%s%s", kind, a, b, mask, jump, read, places[where],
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
  const size_t branch = code.size();
  emit({jump, 0x00});
  emit({0xba});                        /* MOV EDX, 0 */
  emit32(0);
  if (where == NOT_TAKEN) emit_read(read, ah, mask, top, !taken, name);
  const size_t over = code.size();
  emit({0xeb, 0x00});
  code[branch + 1] = static_cast<uint8_t>(code.size() - branch - 2);
  emit({0xba});                        /* MOV EDX, 1 */
  emit32(1);
  if (where == TAKEN) emit_read(read, ah, mask, top, taken, name);
  code[over + 1] = static_cast<uint8_t>(code.size() - over - 2);
  emit_abs({0x89, 0x15}, expect(taken, ~0u, false, "%s", name));
  if (where == OVER) emit_read(read, ah, mask, top, true, name);
  if (kind == FCOM_M32_POP || kind == FTST) emit({0xdd, 0xd8}); /* FSTP ST0 */
  emit({0x31, 0xc0});                                          /* XOR EAX, EAX: AX and the flags are dead */
}

/* Compares in a row, each with a jump to the place behind them all, where it is
 * read which of them went there and what it left behind. Between the FNSTSW AX
 * and the TEST AH may be an FSTP ST0, after which TOP is another one than in AX,
 * or a compare of integers with its SETB. */
enum between { DIRECT, POPPED, COMPARED };
struct step {
  const int* pair;
  uint8_t mask, jump;
  int between;
};
static void row(std::initializer_list<step> steps, int read) {
  char name[80];
  int length = 0;
  for (const auto& s : steps) {
    length += snprintf(name + length, sizeof(name) - length, "%s%d,%d&%02x:%02x%s", length ? " " : "row ", s.pair[0], s.pair[1], s.mask, s.jump,
                       s.between == POPPED ? "p" : s.between == COMPARED ? "c" : "");
  }
  std::vector<size_t> branches;
  uint32_t went = 0;
  uint8_t ah = 0, mask = 0;
  unsigned top = 0, number = 0;
  for (const auto& s : steps) {
    ++number;
    if (!went) {
      ah = status(float_values[s.pair[0]], float_values[s.pair[1]]);
      mask = s.mask;
      top = s.between == POPPED ? 7 : 0;
      if (jumps(ah & mask, s.jump) || number == steps.size()) went = number;
    }
    emit({0xba}); /* MOV EDX, number */
    emit32(number);
    emit_abs({0xd9, 0x05}, floats + s.pair[0] * 4);
    emit_abs({0xd8, uint8_t(s.between == POPPED ? 0x15 : 0x1d)}, floats + s.pair[1] * 4);
    emit({0xdf, 0xe0});
    if (s.between == POPPED) emit({0xdd, 0xd8});
    if (s.between == COMPARED) { /* CMP DWORD [0.0], 1; SETB [result] */
      emit_abs({0x83, 0x3d}, floats + 3 * 4);
      emit({1});
      emit_abs({0x0f, 0x92, 0x05}, expect(went && went < number ? untouched : 1, 0xff, false, "%s: %u is less", name, number));
    }
    emit({0xf6, 0xc4, s.mask, 0x0f, uint8_t(s.jump + 0x10)}); /* TEST AH, mask; Jcc, a long one */
    branches.push_back(code.size());
    emit32(0);
  }
  for (const auto branch : branches) {
    const uint32_t distance = code.size() - branch - 4;
    memcpy(&code[branch], &distance, 4);
  }
  emit_abs({0x89, 0x15}, expect(went, ~0u, false, "%s", name));
  emit_read(read, ah, mask, top, true, name);
  emit({0x31, 0xc0});
}

/* FLDCW with a rounding; FLD a; FISTP DWORD or QWORD; FLDCW with the nearest. */
static void conversion(int rounding, double value, bool wide, uint32_t address) {
  static constexpr int host[] = {FE_TONEAREST, FE_DOWNWARD, FE_UPWARD, FE_TOWARDZERO};
  fesetround(host[rounding]);
  const auto whole = static_cast<int64_t>(std::nearbyint(value));
  fesetround(FE_TONEAREST);
  emit_abs({0xd9, 0x2d}, controls + rounding * 2);
  emit_abs({0xdd, 0x05}, address);
  const uint32_t low = expect(static_cast<uint32_t>(whole), ~0u, false, "%g rounded by %d", value, rounding);
  if (wide) expect(static_cast<uint32_t>(whole >> 32), ~0u, false, "%g rounded by %d: upper half", value, rounding);
  emit_abs({static_cast<uint8_t>(wide ? 0xdf : 0xdb), static_cast<uint8_t>(wide ? 0x3d : 0x1d)}, low);
  emit_abs({0xd9, 0x2d}, controls);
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
  if (mmap(reinterpret_cast<void*>(entry), memory_size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE,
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
  FEXCore::Config::Set(FEXCore::Config::CONFIG_X87CONVERSIONROUNDING, "1");
  const int roundings = 4;
#else
  const int roundings = 1;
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
  static_assert(doubles + sizeof(double_values) <= controls);
  for (uint16_t rounding = 0; rounding < 4; rounding++) reinterpret_cast<uint16_t*>(controls)[rounding] = 0x027f | rounding << 10;
  memcpy(reinterpret_cast<void*>(rounded), rounded_values, sizeof(rounded_values));
  memset(reinterpret_cast<void*>(results), 0x5a, results_end - results);

  if (dump) {
    compare_and_branch(FCOMP_M32, 0, 1, 0x41, 0x74, NOTHING, false);
    compare_and_branch(FCOMP_M32, 0, 1, 0x05, 0x7a, NOTHING, false);
    compare_and_branch(FCOMPP, 0, 1, 0x44, 0x7b, NOTHING, false);
    compare_and_branch(FTST, 0, 1, 0x01, 0x75, NOTHING, false);
    operation(0, 0, 1);
    operation(2, 0, 1);
    operation(4, 0, 0);
  } else {
    static constexpr uint8_t masks[] = {0x01, 0x04, 0x05, 0x40, 0x41, 0x44, 0x45}, opcodes[] = {0x74, 0x75, 0x7a, 0x7b};
    int turn = 0;
    /* Every mask, jump and outcome with nothing read afterwards, and each
     * with one of the other things in turn, after the branch and on each way. */
    for (uint8_t mask : masks) for (uint8_t jump : opcodes) for (const auto& pair : pairs) {
      compare_and_branch(turn % COMPARES, pair[0], pair[1], mask, jump, NOTHING, false);
      for (int where = OVER; where < WHERES; where++) {
        compare_and_branch((turn / 5) % COMPARES, pair[0], pair[1], mask, jump, 1 + (turn + where) % (AFTERS - 1), (turn + where) % 4 == 0, where);
      }
      turn++;
    }
    for (int read = AX; read < AFTERS; read++) for (const auto& pair : pairs) {
      /* Each outcome goes another way, and in the end to the same place. */
      row({{pair, 0x41, 0x74, DIRECT}, {pair, 0x05, 0x7b, POPPED}, {pair, 0x44, 0x7b, DIRECT}}, read);
      /* The same test, and what is left behind is another number. */
      row({{pair, 0x45, 0x74, DIRECT}, {pair, 0x45, 0x7b, DIRECT}}, read);
      /* The same test and the same way, but AX is the one of another TOP. */
      for (const auto& other : pairs) row({{pair, 0x41, 0x74, DIRECT}, {other, 0x41, 0x74, POPPED}, {pair, 0x41, 0x75, DIRECT}}, read);
      for (uint8_t mask : masks) row({{pair, mask, opcodes[mask % 4], COMPARED}, {pair, mask, opcodes[(mask + 1) % 4], DIRECT}}, read);
    }
    for (int which = 0; which < 5; which++) for (int a = 0; a < float_count; a++) for (int b = 0; b < float_count; b++) {
      if (which < 4 || !b) operation(which, a, b);
    }
    for (int a = 0; a < float_count; a++) chain(a, (a + 1) % float_count, 11);
    chain(0, 1, 1);
    chain(10, 5, 11);
    for (int rounding = 0; rounding < roundings; rounding++) for (size_t i = 0; i < std::size(rounded_values); i++) {
      if (std::abs(rounded_values[i]) < 2e9) conversion(rounding, rounded_values[i], false, rounded + i * 8);
      conversion(rounding, rounded_values[i], true, rounded + i * 8);
    }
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
  state.callret_sp = results_end + 0x1000;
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
