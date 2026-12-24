/* Compares and tests of bytes, words and whole registers, on every FEX: each
 * condition right for every way the operands can reach them, with anything above
 * them in their registers, and for a jump with other instructions between, which
 * may change the register compared or read the flags too. For all of the flags
 * the operands have to go to the top of a register; the experimental build
 * (carafe/dlls/fex-experimental 0010) compares them as they are when a program
 * reads only ZF and CF or a signed condition, which is nearly always, and a jump
 * on a compare with zero or on one bit takes the register itself (0012), on one
 * bit in short blocks only. So all of it runs in short blocks and in long ones.
 * "dump" runs a few such compares alone and prints their IR, for
 * check-fex-core.sh to count what is left. */
#include <FEXCore/Config/Config.h>
#include <FEXCore/Core/Context.h>
#include <FEXCore/Core/HostFeatures.h>
#include <FEXCore/Debug/InternalThreadState.h>
#include <FEXCore/HLE/SyscallHandler.h>
#include <FEXCore/Utils/LogManager.h>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sys/mman.h>
#include <vector>
#include "fex_test_compat.h"

using namespace FEXCore::X86State;

/* Code from 0x1000000, the operands in memory, and what is found at results. */
static constexpr uint32_t base = 0x1000000, size = 0x800000;
static constexpr uint32_t entry = base, operands = base + 0x600000, results = base + 0x680000, stack = base + 0x7f0000;

class Syscalls final : public FEXCore::HLE::SyscallHandler {
public:
  void HandleSyscall(FEXCore::Core::CpuStateFrame*) override { std::abort(); }
  FEXCore::HLE::ExecutableRangeInfo QueryGuestExecutableRange(FEXCore::Core::InternalThreadState*, uint64_t) override { return {base, size, true}; }
  std::optional<FEXCore::ExecutableFileSectionInfo> LookupExecutableFileSection(FEXCore::Core::InternalThreadState*, uint64_t) override {
    return std::nullopt;
  }
};

static std::vector<uint8_t> code;
static std::vector<uint16_t> memory;

static void emit(std::initializer_list<uint8_t> bytes) {
  code.insert(code.end(), bytes);
}

static void emit_value(uint32_t value, unsigned bytes) {
  while (bytes--) {
    code.push_back(static_cast<uint8_t>(value));
    value >>= 8;
  }
}

/* An operand in memory, with other bytes around it. */
static uint32_t in_memory(uint32_t value, unsigned width) {
  const uint32_t address = operands + memory.size() * 2;
  memory.push_back(static_cast<uint16_t>(value));
  memory.push_back(width == 4 ? static_cast<uint16_t>(value >> 16) : 0xa5a5);
  return address;
}

struct expectation {
  uint32_t value, mask;
  char what[72];
};
static std::vector<expectation> expected;

static uint32_t expect(uint32_t value, uint32_t mask, const char* format, ...) __attribute__((format(printf, 3, 4)));
static uint32_t expect(uint32_t value, uint32_t mask, const char* format, ...) {
  expectation e {value, mask, {}};
  va_list args;
  va_start(args, format);
  vsnprintf(e.what, sizeof(e.what), format, args);
  va_end(args);
  expected.push_back(e);
  return results + (expected.size() - 1) * 4;
}

enum flag : uint32_t { CF = 1, PF = 4, AF = 0x10, ZF = 0x40, SF = 0x80, OF = 0x800 };

/* What the program finds in EFLAGS. AF is not looked at after a TEST. */
static uint32_t flags_of(unsigned width, bool compare, uint32_t a, uint32_t b) {
  const uint32_t mask = width == 1 ? 0xff : width == 2 ? 0xffff : ~0u, sign = mask ^ mask >> 1;
  const uint32_t result = (compare ? a - b : a & b) & mask;
  uint32_t flags = (result ? 0u : ZF) | (result & sign ? SF : 0u) | (__builtin_popcount(result & 0xff) & 1 ? 0u : PF);
  if (compare) flags |= (a < b ? CF : 0u) | ((a ^ b) & (a ^ result) & sign ? OF : 0u) | ((a ^ b ^ result) & 0x10 ? AF : 0u);
  return flags;
}

static bool condition(unsigned cc, uint32_t flags) {
  const bool less = !(flags & SF) != !(flags & OF);
  const bool is[] = {bool(flags & OF), bool(flags & CF), bool(flags & ZF), (flags & (CF | ZF)) != 0, bool(flags & SF), bool(flags & PF), less,
                     less || (flags & ZF)};
  return is[cc >> 1] != (cc & 1);
}

/* How the operands reach the compare. */
enum form { REGISTER_IMMEDIATE, MEMORY_IMMEDIATE, REGISTER_MEMORY, MEMORY_REGISTER, REGISTER_REGISTER, LOADED_REGISTER, LOADED_LOW, LOADED_WIDER,
            HIGH_IMMEDIATE, TEST_ITSELF, TEST_LOADED, TEST_IMMEDIATE, TEST_MEMORY, AND_IMMEDIATE, FORMS };
/* A byte of the word compared, a register of which a part is compared, and AH. */
static bool exists(int form, unsigned width) {
  return form == LOADED_LOW ? width == 2 : form == LOADED_WIDER ? width != 4 : form != HIGH_IMMEDIATE || width == 1;
}
/* Conditions by SETcc, by a jump, by a jump after the register has got another value, by both SETcc and a jump, and all of the flags. */
enum reader { SETCC = 0, JUMP = 16, JUMP_LATER = 32, BOTH = 48, FLAGS = 64, READERS };

/* With apart the registers get their values in a block before, so nothing is known of them. */
static void compare(int form, unsigned width, uint32_t a, uint32_t b, int reader, bool apart) {
  static constexpr const char* names[] = {"cmp r, i", "cmp [m], i", "cmp r, [m]", "cmp [m], r", "cmp r, r", "mov r, [m]; cmp r, i",
                                          "mov al, [m]; cmp r, i", "mov eax, [m]; cmp r, i", "cmp h, i",
                                          "test r, r", "mov r, [m]; test r, r", "test r, i", "test [m], i", "and r, i"};
  const uint32_t above = width == 1 ? 0xa5a5a500 : width == 2 ? 0xa5a50000 : 0, wide = width == 1 ? 0 : 1;
  const bool is_test = form >= TEST_ITSELF, itself = form == TEST_ITSELF || form == TEST_LOADED;
  if (itself) b = a;
  const uint32_t flags = flags_of(width, !is_test, a, b);
  const auto sized = [&] { if (width == 2) emit({0x66}); };

  emit({0xb8}); /* MOV EAX, a */
  emit_value(form == HIGH_IMMEDIATE ? 0xa5a500a5 | a << 8 : above | a, 4);
  emit({0xb9}); /* MOV ECX, b */
  emit_value(above | b, 4);
  if (apart) emit({0xeb, 0x00}); /* JMP to the next */
  if (form == LOADED_REGISTER || form == TEST_LOADED) { /* MOV AL/AX, [a] */
    emit({0xb8});
    emit_value(width == 4 ? ~a : ~above, 4);
    sized();
    emit({uint8_t(0x8a | wide), 0x05});
    emit_value(in_memory(a, width), 4);
  } else if (form == LOADED_LOW) { /* MOV AL, [a] */
    emit({0xb8});
    emit_value(above | (a ^ 0xff), 4);
    emit({0x8a, 0x05});
    emit_value(in_memory(a, 1), 4);
  } else if (form == LOADED_WIDER) { /* MOV EAX, [a, with what is above it] */
    emit({0xb8});
    emit_value(~a, 4);
    emit({0x8b, 0x05});
    emit_value(in_memory(above | a, 4), 4);
  }
  sized();
  switch (form) {
  case REGISTER_IMMEDIATE:
  case LOADED_REGISTER:
  case LOADED_LOW:
  case LOADED_WIDER:
    emit({uint8_t(0x80 | wide), 0xf8});
    emit_value(b, width);
    break;
  case MEMORY_IMMEDIATE:
    emit({uint8_t(0x80 | wide), 0x3d});
    emit_value(in_memory(a, width), 4);
    emit_value(b, width);
    break;
  case REGISTER_MEMORY:
    emit({uint8_t(0x3a | wide), 0x05});
    emit_value(in_memory(b, width), 4);
    break;
  case MEMORY_REGISTER:
    emit({uint8_t(0x38 | wide), 0x0d});
    emit_value(in_memory(a, width), 4);
    break;
  case REGISTER_REGISTER: emit({uint8_t(0x38 | wide), 0xc8}); break;
  case HIGH_IMMEDIATE:
    emit({0x80, 0xfc});
    emit_value(b, 1);
    break;
  case TEST_ITSELF:
  case TEST_LOADED: emit({uint8_t(0x84 | wide), 0xc0}); break;
  case TEST_IMMEDIATE:
    emit({uint8_t(0xf6 | wide), 0xc0});
    emit_value(b, width);
    break;
  case TEST_MEMORY:
    emit({uint8_t(0xf6 | wide), 0x05});
    emit_value(in_memory(a, width), 4);
    emit_value(b, width);
    break;
  case AND_IMMEDIATE:
    emit({uint8_t(0x80 | wide), 0xe0});
    emit_value(b, width);
    break;
  }

  if (reader == FLAGS) { /* PUSHFD; POP [result] */
    emit({0x9c, 0x8f, 0x05});
    emit_value(expect(flags, CF | PF | ZF | SF | OF | (is_test ? 0 : AF), "%s of %u: %x and %x: flags", names[form], width, a, b), 4);
  } else if (reader >= BOTH) { /* SETcc DL; MOVZX EDX, DL; Jcc over the next; OR EDX, 2; MOV [result], EDX */
    const unsigned cc = reader % 16;
    emit({0x0f, uint8_t(0x90 | cc), 0xc2, 0x0f, 0xb6, 0xd2, uint8_t(0x70 | cc), 3, 0x83, 0xca, 2, 0x89, 0x15});
    emit_value(expect(condition(cc, flags) ? 1 : 2, ~0u, "%s of %u: %x and %x: condition and jump %x", names[form], width, a, b, cc), 4);
  } else if (reader >= JUMP_LATER) { /* MOV EDX, 1; MOV EAX, other; Jcc over the next; MOV EDX, 0; ADD EDX, EAX; MOV [result], EDX */
    const unsigned cc = reader % 16;
    /* Zero when it was not and the other way round, or each bit another. */
    const uint32_t other = !b || itself ? (a ? 0 : ~0u) : ~a;
    emit({0xba, 1, 0, 0, 0, 0xb8});
    emit_value(other, 4);
    emit({uint8_t(0x70 | cc), 5, 0xba, 0, 0, 0, 0, 0x01, 0xc2, 0x89, 0x15});
    emit_value(expect(other + condition(cc, flags), ~0u, "%s of %u: %x and %x: jump later %x", names[form], width, a, b, cc), 4);
  } else if (reader >= JUMP) { /* MOV EDX, 1; Jcc over the next; MOV EDX, 0; MOV [result], EDX */
    const unsigned cc = reader % 16;
    emit({0xba, 1, 0, 0, 0, uint8_t(0x70 | cc), 5, 0xba, 0, 0, 0, 0, 0x89, 0x15});
    emit_value(expect(condition(cc, flags), ~0u, "%s of %u: %x and %x: jump %x", names[form], width, a, b, cc), 4);
  } else { /* SETcc [result] */
    emit({0x0f, uint8_t(0x90 | reader), 0x05});
    emit_value(expect(condition(reader, flags), 0xff, "%s of %u: %x and %x: condition %x", names[form], width, a, b, unsigned(reader)), 4);
  }
  emit({0x31, 0xc0}); /* XOR EAX, EAX: the flags are dead */
}

/* Runs the code in blocks of up to so many instructions and looks at the results. */
static int run(const char* instructions, bool dump) {
  FEXCore::Config::Initialize();
  FEXCore::Config::Load();
  FEXCore::Config::Set(FEXCore::Config::CONFIG_IS64BIT_MODE, "0");
  FEXCore::Config::Set(FEXCore::Config::CONFIG_TSOENABLED, "0");
  FEXCore::Config::Set(FEXCore::Config::CONFIG_MULTIBLOCK, "1");
  FEXCore::Config::Set(FEXCore::Config::CONFIG_MAXINST, instructions);
  FEXCore::Config::Set(FEXCore::Config::CONFIG_SMCCHECKS, "0");
#ifdef FEX_TEST_CARAFE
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

  memset(reinterpret_cast<void*>(uintptr_t(results)), 0xee, expected.size() * 4);
  auto thread = context->CreateThread();
  auto& state = thread->CurrentFrame->State;
  FEXCore::Core::CPUState::gdt_segment segments[32] {};
  segments[0].D = 1;
  FEXCore::Core::CPUState::SetGDTLimit(&segments[0], 0xfffff);
  state.segment_arrays[0] = state.segment_arrays[1] = segments;
  state.callret_sp = stack + 0x8000;
  state.rip = entry;
  state.gregs[REG_RSP] = stack;
  context->SetFlagsFromCompactedEFLAGS(thread, 0x202);
  fex_test_execute(*context, thread);

  int failed = 0;
  for (size_t i = 0; i < expected.size(); i++) {
    const auto& e = expected[i];
    const uint32_t value = *reinterpret_cast<const uint32_t*>(uintptr_t(results + i * 4));
    if (((value ^ e.value) & e.mask) == 0) continue;
    if (failed++ < 10) fprintf(stderr, "%s: %x, expected %x\n", e.what, value & e.mask, e.value & e.mask);
  }
  fprintf(dump ? stderr : stdout, "compares and tests, blocks of up to %s instructions: %zu results, %d wrong\n", instructions, expected.size(), failed);
  context->DestroyThread(thread);
  return failed ? 1 : 0;
}

int main(int argc, char** argv) {
  const bool dump = argc > 1 && !strcmp(argv[1], "dump");
  LogMan::Throw::InstallHandler([](const char* message) { fprintf(stderr, "%s\n", message); std::abort(); });
  if (mmap(reinterpret_cast<void*>(uintptr_t(base)), size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0) == MAP_FAILED) {
    return 2;
  }

  if (dump) {
    /* Six of bytes and words: none of them has to go to the top of a register. */
    compare(MEMORY_IMMEDIATE, 1, 0x41, 0, JUMP + 4, true);      /* je */
    compare(MEMORY_IMMEDIATE, 1, 0x41, 0x20, JUMP + 5, true);   /* jne */
    compare(REGISTER_IMMEDIATE, 1, 0x41, 0x61, JUMP + 2, true); /* jb */
    compare(LOADED_REGISTER, 2, 0x41, 0x1000, JUMP + 7, true);  /* ja */
    compare(MEMORY_IMMEDIATE, 1, 0x41, 0xf0, JUMP + 12, true);  /* jl */
    compare(TEST_LOADED, 1, 0x41, 0, JUMP + 4, true);           /* je */
    /* Five more that are the jump's own test, with the two from above that compare with zero. */
    compare(MEMORY_IMMEDIATE, 4, 0x41, 0, JUMP + 4, true);      /* je */
    compare(TEST_ITSELF, 4, 0x41, 0, JUMP + 5, true);           /* jne */
    compare(TEST_IMMEDIATE, 1, 0x41, 0x40, JUMP + 4, true);     /* je */
    compare(AND_IMMEDIATE, 4, 0x41, 0x40, JUMP + 5, true);      /* jne */
    compare(TEST_ITSELF, 4, 0x41, 0, JUMP + 8, true);           /* js */
  } else {
    static constexpr uint32_t bytes[] = {0, 1, 2, 0x7f, 0x80, 0x81, 0xfe, 0xff};
    static constexpr uint32_t words[] = {0, 1, 0xfff, 0x1000, 0x7fff, 0x8000, 0x8001, 0xffff};
    static constexpr uint32_t doubles[] = {0, 1, 0xfffff, 0x100000, 0x7fffffff, 0x80000000, 0x80000001, 0xffffffff};
    unsigned turn = 0;
    /* Each form and reader with a quarter of the pairs of values. */
    for (unsigned width = 1; width <= 4; width *= 2) for (int form = 0; form < FORMS; form++) for (int reader = 0; reader < READERS; reader++) {
      if (!exists(form, width)) continue;
      for (unsigned pair = turn++ % 4; pair < 64; pair += 4) {
        const auto& values = width == 1 ? bytes : width == 2 ? words : doubles;
        /* The other half of the numbers' pairs comes with the next reader. */
        const unsigned mixed = pair ^ (pair >> 3 & 3);
        for (const bool apart : {false, true}) compare(form, width, values[mixed >> 3], values[mixed & 7], reader, apart);
      }
    }
  }
  emit({0xf4});
  if (entry + code.size() > operands || operands + memory.size() * 2 > results || results + expected.size() * 4 > stack - 0x1000) {
    fprintf(stderr, "compares: %zu bytes of code, %zu operands and %zu results do not fit\n", code.size(), memory.size() / 2, expected.size());
    return 2;
  }
  memcpy(reinterpret_cast<void*>(uintptr_t(entry)), code.data(), code.size());
  memcpy(reinterpret_cast<void*>(uintptr_t(operands)), memory.data(), memory.size() * 2);

  if (dump) return run("5000", true);
  const int shorter = run("200", false), longer = run("5000", false);
  return shorter ? shorter : longer;
}
