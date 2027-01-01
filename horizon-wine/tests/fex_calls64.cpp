/* Calls and returns of 64-bit programs (fex-experimental 0015 to 0017).
 *
 * The code after a call and the code a function returns to are made without the
 * flags that nobody is handed there, calls through a pointer to native code skip
 * the lookup table, and returns store no block header. What a program computes
 * has to stay what it is:
 *
 *   fex_calls64 [seed [programs]]   random programs of functions that call each
 *                                   other in every way, against a model; and
 *                                   flags handed over on purpose
 *   fex_calls64 dump                a function whose flags nobody reads, for the
 *                                   caller to count in the IR what writes them
 *
 * With FEX_TEST_EXPERIMENTAL the options of the experimental build are on and
 * off in turn; without, the program is the same on every build. */
#include <FEXCore/Config/Config.h>
#include <FEXCore/Core/Context.h>
#include <FEXCore/Core/HostFeatures.h>
#include <FEXCore/Debug/InternalThreadState.h>
#include <FEXCore/HLE/SyscallHandler.h>
#include <FEXCore/Utils/LogManager.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <random>
#include <set>
#include <sys/mman.h>
#include <unistd.h>
#include <vector>

#include "fex_test_compat.h"

using namespace FEXCore::X86State;

namespace {
constexpr uint32_t code_base = 0x10000000, code_size = 0x400000, pointers = code_base + 0x300000;
constexpr uint32_t stack = code_base + 0x500000, whole = 0x600000;

/* The addresses said to be native code. They aren't: where a call through a
 * pointer goes must not depend on what was believed when it was translated. */
std::set<uint64_t> native;
#ifdef FEX_TEST_EXPERIMENTAL
unsigned asked;
#endif

class Syscalls final : public FEXCore::HLE::SyscallHandler {
public:
  void HandleSyscall(FEXCore::Core::CpuStateFrame*) override { std::abort(); }
  FEXCore::HLE::ExecutableRangeInfo QueryGuestExecutableRange(FEXCore::Core::InternalThreadState*, uint64_t) override {
    return {code_base, code_size, true};
  }
  std::optional<FEXCore::ExecutableFileSectionInfo> LookupExecutableFileSection(FEXCore::Core::InternalThreadState*, uint64_t) override {
    return std::nullopt;
  }
#ifdef FEX_TEST_EXPERIMENTAL
  FEXCore::HLE::ExecutableRangeInfo QueryGuestReadableRange(uint64_t) override { return {code_base, whole, true}; }
  bool IsNativeCode(uint64_t address) override {
    ++asked;
    return native.contains(address);
  }
#endif
};

struct Code {
  std::vector<uint8_t> bytes;
  uint32_t at() const { return code_base + bytes.size(); }
  void put(std::initializer_list<int> list) {
    for (int b : list) bytes.push_back(b);
  }
  void dword(uint32_t value) {
    for (int i = 0; i < 4; ++i) bytes.push_back(value >> (8 * i));
  }
  void relative(uint32_t target) { dword(target - (at() + 4)); }
};

/* Runs the code from there to its HLT and gives the registers it ends with. */
struct Machine {
  Syscalls syscalls;
  FEXCore::SignalDelegator signals;
  std::invoke_result_t<decltype(&FEXCore::Context::Context::CreateNewContext), const FEXCore::HostFeatures&> context;
  FEXCore::Core::CPUState::gdt_segment segments[32] {};

  Machine(bool experimental, bool multiblock, bool dump = false) {
    namespace C = FEXCore::Config;
    C::Initialize();
    C::Load();
    C::Set(C::CONFIG_IS64BIT_MODE, "1");
    C::Set(C::CONFIG_TSOENABLED, "0");
    C::Set(C::CONFIG_MULTIBLOCK, multiblock ? "1" : "0");
    C::Set(C::CONFIG_SMCCHECKS, "0");
#ifdef FEX_TEST_EXPERIMENTAL
    const char* on = experimental ? "1" : "0";
    C::Set(C::CONFIG_FLAGSWITHOUTFLAGM, "1");
    C::Set(C::CONFIG_ABILOCALFLAGS, on);
    C::Set(C::CONFIG_SLIMRETURNPOINTS, on);
    C::Set(C::CONFIG_LAZYSUSPENDCHECKS, on);
    C::Set(C::CONFIG_COMPACTRETURNS, on);
#else
    (void)experimental;
#endif
    if (dump) {
      C::Set(C::CONFIG_DUMPIR, "stderr");
      C::Set(C::CONFIG_PASSMANAGERDUMPIR, "2");
    }
    FEXCore::HostFeatures features {};
    features.DCacheLineLog2 = 4;
    fex_test_set_host_type(features, FEXCore::HostFeatures::HostTypeEnum::Arm64ec);
    fex_test_fault_path(features);
    features.CPUMIDRs.assign(4, 0x411fd071);
    context = FEXCore::Context::Context::CreateNewContext(features);
    context->SetSignalDelegator(&signals);
    context->SetSyscallHandler(&syscalls);
    fex_test_exit_on_hlt(*context);
    if (!context->InitCore()) std::abort();
    segments[0].L = 1;
    FEXCore::Core::CPUState::SetGDTLimit(&segments[0], 0xfffff);
  }

  void run(uint32_t entry, uint64_t (&registers)[16]) {
    auto* thread = context->CreateThread();
    constexpr auto size = FEXCore::Core::InternalThreadState::CALLRET_STACK_SIZE;
    auto* callret = static_cast<char*>(mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    if (callret == MAP_FAILED) std::abort();
    thread->CallRetStackBase = callret;
    auto& state = thread->CurrentFrame->State;
    state.segment_arrays[0] = state.segment_arrays[1] = segments;
    state.callret_sp = reinterpret_cast<uintptr_t>(callret) + size / 4;
    state.rip = entry;
    for (unsigned i = 0; i < 16; ++i) state.gregs[i] = registers[i];
    state.gregs[REG_RSP] = stack;
    context->SetFlagsFromCompactedEFLAGS(thread, 0x202);
    fex_test_execute(*context, thread);
    for (unsigned i = 0; i < 16; ++i) registers[i] = state.gregs[i];
    context->DestroyThread(thread);
    munmap(callret, size);
  }
};

/* ---- Random programs ---- */

enum Kind {
  Move, Constant, Alu, AluConstant, Shift, Lea, Multiply, CompareSet, CompareMove, CompareSkip, AddCarry, StoreLoad, /* work */
  CallDirect, CallPointer, CallRegister, /* one function calls another */
  Kinds
};
enum Operation { Add, Or, And, Sub, Xor };
constexpr int operation_code[] = {0, 1, 4, 5, 6};

struct Step {
  Kind kind;
  int a, b, operation, condition;
  bool whole; /* 64 bits */
  uint32_t value;
  unsigned target;
};
/* How a function ends: compilers return after ADD RSP, or jump to another. */
enum End { ReturnFrame, ReturnPlain, ReturnPops, ReturnDrop, TailJump, TailPointer, TailRegister, Ends };
struct Function {
  std::vector<Step> steps;
  End end;
  unsigned target;
  uint32_t address, pointer;
  uint64_t cost;
};

using Registers = uint64_t[16];

bool holds(int condition, uint64_t x, uint64_t y, bool whole) { /* after CMP x, y */
  if (!whole) {
    x = uint64_t(int64_t(int32_t(x)));
    y = uint64_t(int64_t(int32_t(y)));
  }
  const uint64_t ux = whole ? x : uint32_t(x), uy = whole ? y : uint32_t(y);
  const int64_t sx = x, sy = y;
  const uint64_t difference = whole ? x - y : uint64_t(int64_t(int32_t(uint32_t(x) - uint32_t(y))));
  bool result {};
  switch (condition >> 1) {
  case 1: result = ux < uy; break;                                         /* B */
  case 2: result = ux == uy; break;                                        /* E */
  case 3: result = ux <= uy; break;                                        /* BE */
  case 4: result = int64_t(difference) < 0; break;                         /* S */
  case 5: result = !(__builtin_popcount(difference & 0xff) & 1); break;    /* P */
  case 6: result = sx < sy; break;                                         /* L */
  case 7: result = sx <= sy; break;                                        /* LE */
  case 0: result = ((sx < sy) != (int64_t(difference) < 0)); break;        /* O */
  }
  return result != bool(condition & 1);
}

uint64_t compute(int operation, uint64_t x, uint64_t y, bool whole) {
  uint64_t r {};
  switch (operation) {
  case Add: r = x + y; break;
  case Or: r = x | y; break;
  case And: r = x & y; break;
  case Sub: r = x - y; break;
  case Xor: r = x ^ y; break;
  }
  return whole ? r : uint32_t(r);
}

struct Program {
  Code code;
  std::vector<Function> functions;
  std::mt19937& random;
  explicit Program(std::mt19937& random) : random(random) {}
  unsigned any(unsigned n) { return random() % n; }
  /* Not RSP, nor R11 and R10, which the calls and loads go through. */
  int reg() {
    static constexpr int all[] = {0, 1, 2, 3, 5, 6, 7, 8, 9, 12, 13, 14, 15};
    return all[any(sizeof(all) / sizeof(all[0]))];
  }
  void modrm(bool whole, int opcode, int reg, int rm) {
    const int rex = (whole ? 8 : 0) | (reg >> 3 << 2) | rm >> 3;
    if (rex) code.put({0x40 | rex});
    code.put({opcode, 0xc0 | (reg & 7) << 3 | (rm & 7)});
  }
  void prefixed(bool whole, int opcode, int reg, int rm, bool byte = false) {
    const int rex = (whole ? 8 : 0) | (reg >> 3 << 2) | rm >> 3;
    if (rex || byte) code.put({0x40 | rex});
    code.put({0x0f, opcode, 0xc0 | (reg & 7) << 3 | (rm & 7)});
  }

  void emit(const Step& s) {
    switch (s.kind) {
    case Move: modrm(s.whole, 0x89, s.b, s.a); break;
    case Constant:
      if (s.a > 7) code.put({0x41});
      code.put({0xb8 | (s.a & 7)});
      code.dword(s.value);
      break;
    case Alu: modrm(s.whole, operation_code[s.operation] << 3 | 1, s.b, s.a); break;
    case AluConstant:
      modrm(s.whole, 0x81, operation_code[s.operation], s.a);
      code.dword(s.value);
      break;
    case Shift:
      modrm(s.whole, 0xc1, s.operation & 1 ? 5 : 4, s.a);
      code.put({int(s.value & 31)});
      break;
    case Lea: /* lea a, [b + value] */
      code.put({(s.whole ? 0x48 : 0x40) | (s.a >> 3 << 2) | s.b >> 3, 0x8d, 0x80 | (s.a & 7) << 3 | (s.b & 7)});
      if ((s.b & 7) == 4) code.put({0x24});
      code.dword(s.value);
      break;
    case Multiply: prefixed(s.whole, 0xaf, s.a, s.b); break;
    case CompareSet:
      modrm(s.whole, 0x39, s.b, s.a); /* cmp a, b; mov r10d, 0; setcc r10b; add a, r10 */
      code.put({0x41, 0xba, 0, 0, 0, 0});
      prefixed(false, 0x90 | s.condition, 0, 10, true);
      modrm(true, 0x01, 10, s.a);
      break;
    case CompareMove:
      modrm(s.whole, 0x39, s.b, s.a);
      prefixed(true, 0x40 | s.condition, s.a, s.b);
      break;
    case CompareSkip: { /* cmp a, b; jcc +; add a, value */
      modrm(s.whole, 0x39, s.b, s.a);
      code.put({0x70 | s.condition, 0});
      const auto from = code.bytes.size();
      modrm(true, 0x81, 0, s.a);
      code.dword(s.value);
      code.bytes[from - 1] = code.bytes.size() - from;
      break;
    }
    case AddCarry: /* add a, b; adc b, value */
      modrm(true, 0x01, s.b, s.a);
      modrm(true, 0x81, 2, s.b);
      code.dword(s.value & 0x7fffffff);
      break;
    case StoreLoad: /* push a; xor a, a; pop r10; lea a, [r10 + 1] */
      if (s.a > 7) code.put({0x41});
      code.put({0x50 | (s.a & 7)});
      modrm(false, 0x31, s.a, s.a);
      code.put({0x41, 0x5a});
      code.put({0x49 | (s.a >> 3 << 2), 0x8d, 0x42 | (s.a & 7) << 3, 1});
      break;
    case CallDirect:
      code.put({0xe8});
      code.relative(functions[s.target].address);
      break;
    case CallPointer:
      code.put({0xff, 0x15});
      code.relative(functions[s.target].pointer);
      break;
    case CallRegister:
      code.put({0x4c, 0x8b, 0x1d}); /* mov r11, [rip + ...] */
      code.relative(functions[s.target].pointer);
      code.put({0x41, 0xff, 0xd3});
      break;
    case Kinds: break;
    }
  }

  void work(const Step& s, Registers& r) const {
    auto& a = r[s.a];
    auto& b = r[s.b];
    const uint64_t extended = int64_t(int32_t(s.value));
    switch (s.kind) {
    case Move: a = s.whole ? b : uint32_t(b); break;
    case Constant: a = s.value; break;
    case Alu: a = compute(s.operation, a, b, s.whole); break;
    case AluConstant: a = compute(s.operation, a, extended, s.whole); break;
    case Shift: {
      const uint64_t x = s.whole ? a : uint32_t(a);
      const auto by = s.value & 31;
      const uint64_t shifted = s.operation & 1 ? x >> by : x << by;
      a = s.whole ? shifted : uint32_t(shifted);
      break;
    }
    case Lea: a = s.whole ? b + extended : uint32_t(b + extended); break;
    case Multiply: a = s.whole ? a * b : uint32_t(a * b); break;
    case CompareSet: a += holds(s.condition, a, b, s.whole); break;
    case CompareMove:
      if (holds(s.condition, a, b, s.whole)) a = b;
      break;
    case CompareSkip:
      if (!holds(s.condition, a, b, s.whole)) a += extended;
      break;
    case AddCarry: {
      const uint64_t x = a, y = b;
      a = x + y;
      b = b + (s.value & 0x7fffffff) + (a < x);
      break;
    }
    case StoreLoad: a += 1; break;
    default: run(s.target, r); break;
    }
  }

  void run(unsigned index, Registers& r) const {
    const auto& f = functions[index];
    for (const auto& s : f.steps) work(s, r);
    if (f.end >= TailJump) run(f.target, r);
  }

  Step step(unsigned index, uint64_t& cost) {
    Step s {};
    s.kind = Kind(any(index ? Kinds + 3 : CallDirect));
    if (s.kind >= Kinds) s.kind = Kind(CallDirect + any(3));
    s.a = reg();
    do s.b = reg();
    while (s.kind == AddCarry && s.b == s.a);
    s.operation = any(5);
    s.condition = any(16);
    s.whole = any(2);
    s.value = any(3) ? any(256) : random();
    if (s.kind >= CallDirect) {
      s.target = any(index);
      if (cost + functions[s.target].cost > 3000) s.kind = Move;
      else cost += functions[s.target].cost;
    }
    ++cost;
    return s;
  }

  void build(unsigned count) {
    for (unsigned index = 0; index < count; ++index) {
      Function f {};
      f.cost = 1;
      f.end = End(any(index ? Ends : TailJump));
      if (f.end >= TailJump) {
        f.target = any(index);
        if (functions[f.target].cost > 1500) f.end = ReturnFrame;
        else f.cost += functions[f.target].cost;
      }
      for (unsigned i = 0, n = any(12); i < n; ++i) f.steps.push_back(step(index, f.cost));
      while (code.bytes.size() & 15) code.put({0xcc});
      f.address = code.at();
      f.pointer = pointers + 8 * index;
      *reinterpret_cast<uint64_t*>(uintptr_t(f.pointer)) = f.address;
      if (any(2)) native.insert(f.address);

      if (f.end == ReturnPops) code.put({0x55, 0x41, 0x56}); /* push rbp; push r14: what it pops goes to R10 */
      else code.put({0x48, 0x83, 0xec, 0x28});              /* sub rsp, 0x28 */
      for (const auto& s : f.steps) emit(s);
      if (f.end == ReturnPops) code.put({0x41, 0x5a, 0x41, 0x5a});
      else if (f.end == ReturnDrop) code.put({0x48, 0x8d, 0x64, 0x24, 0x28}); /* lea rsp, [rsp + 0x28] */
      else code.put({0x48, 0x83, 0xc4, 0x28});
      switch (f.end) {
      case TailJump:
        code.put({0xe9});
        code.relative(functions[f.target].address);
        break;
      case TailPointer:
        code.put({0xff, 0x25});
        code.relative(functions[f.target].pointer);
        break;
      case TailRegister:
        code.put({0x4c, 0x8b, 0x1d});
        code.relative(functions[f.target].pointer);
        code.put({0x41, 0xff, 0xe3});
        break;
      default: code.put({0xc3}); break;
      }
      functions.push_back(f);
    }
  }
};

bool random_program(std::mt19937& random, unsigned number) {
  native.clear();
  Program program(random);
  program.build(40);
  auto& code = program.code;
  const uint32_t entry = code.at();
  /* Three times each: looked up, linked and found again. */
  code.put({0xbb, 3, 0, 0, 0, 0x53}); /* mov ebx, 3; push rbx */
  const uint32_t loop = code.at();
  for (unsigned i = 0; i < 8; ++i) {
    Step s {};
    s.kind = Kind(CallDirect + random() % 3);
    s.target = 32 + i;
    program.emit(s);
  }
  code.put({0x48, 0xff, 0x0c, 0x24, 0x0f, 0x85}); /* dec qword [rsp]; jnz */
  code.relative(loop);
  code.put({0x41, 0x5a, 0xf4}); /* pop r10; hlt */
  if (code.bytes.size() > pointers - code_base) std::abort();
  memcpy(reinterpret_cast<void*>(uintptr_t(code_base)), code.bytes.data(), code.bytes.size());

  Registers start;
  for (auto& r : start) r = (uint64_t(random()) << 32 | random()) >> random() % 64;
  Registers expected;
  memcpy(expected, start, sizeof(start));
  expected[3] = 3;
  for (unsigned round = 0; round < 3; ++round) {
    for (unsigned i = 0; i < 8; ++i) program.run(32 + i, expected);
  }
  bool right = true;
  for (const bool experimental : {true, false}) {
    for (const bool multiblock : {true, false}) {
      Registers found;
      memcpy(found, start, sizeof(start));
      Machine machine(experimental, multiblock);
      machine.run(entry, found);
      for (int i : {0, 1, 2, 3, 5, 6, 7, 8, 9, 12, 13, 14, 15}) {
        if (found[i] == expected[i]) continue;
        printf("program %u, options %s, multiblock %d: register %d is %llx, not %llx\n", number, experimental ? "on" : "off", multiblock, i,
               (unsigned long long)found[i], (unsigned long long)expected[i]);
        right = false;
      }
      if (found[REG_RSP] != stack) {
        printf("program %u: the stack ends at %llx\n", number, (unsigned long long)found[REG_RSP]);
        right = false;
      }
    }
  }
  return right;
}

/* ---- Flags handed over on purpose ---- */

struct HandedOver {
  const char* name;
  std::vector<uint8_t> function; /* with its RET */
  bool always;                   /* also where flags are taken to end at a return */
  uint32_t undefined {};         /* flags that are anything after it */
};

/* RCX and RDX are two numbers; what each function returns in the flags is read
 * by its caller, and compared with the same instructions without the call. */
bool handed_over() {
  const std::vector<HandedOver> list = {
    {"stc", {0xf9, 0xc3}, true},
    {"clc", {0xf8, 0xc3}, true},
    {"cmc after the caller's cmp", {0xf5, 0xc3}, true},
    {"cmp", {0x48, 0x39, 0xd1, 0xc3}, true},
    {"cmp, a pointer moved on", {0x48, 0x39, 0xd1, 0x48, 0x8d, 0x76, 0x08, 0xc3}, true},
    {"cmp, two registers back from the stack", {0x53, 0x57, 0x48, 0x39, 0xd1, 0x5f, 0x5b, 0xc3}, true},
    {"cmp with a constant", {0x48, 0x83, 0xf9, 0x05, 0xc3}, true},
    {"cmp of a byte", {0x80, 0xf9, 0x80, 0xc3}, true},
    {"test", {0x48, 0x85, 0xc9, 0xc3}, true, 0x10},
    {"test with a constant", {0xf7, 0xc1, 0x01, 0x00, 0x00, 0x80, 0xc3}, true, 0x10},
    {"bt", {0x48, 0x0f, 0xa3, 0xd1, 0xc3}, true},
    {"bt with a constant", {0x48, 0x0f, 0xba, 0xe1, 0x07, 0xc3}, true},
    {"a sum of two words", {0x49, 0x89, 0xc8, 0x49, 0x01, 0xd0, 0x49, 0x89, 0xc9, 0x49, 0x11, 0xd1, 0xc3}, true},
    {"a difference of two words", {0x49, 0x89, 0xc8, 0x49, 0x29, 0xd0, 0x49, 0x89, 0xc9, 0x49, 0x19, 0xd1, 0xc3}, true},
    {"comisd", {0x66, 0x48, 0x0f, 0x6e, 0xc1, 0x66, 0x48, 0x0f, 0x6e, 0xca, 0x66, 0x0f, 0x2f, 0xc1, 0xc3}, true},
    {"ucomisd", {0x66, 0x48, 0x0f, 0x6e, 0xc1, 0x66, 0x48, 0x0f, 0x6e, 0xca, 0x66, 0x0f, 0x2e, 0xc1, 0xc3}, true},
    {"popf", {0x68, 0x41, 0x02, 0x00, 0x00, 0x9d, 0xc3}, true},
    {"sahf", {0x88, 0xcc, 0x9e, 0xc3}, true},
    {"add", {0x49, 0x89, 0xc8, 0x49, 0x01, 0xd0, 0xc3}, false},
    {"sub", {0x49, 0x89, 0xc8, 0x49, 0x29, 0xd0, 0xc3}, false},
    {"and", {0x49, 0x89, 0xc8, 0x49, 0x21, 0xd0, 0xc3}, false, 0x10},
    {"dec", {0x49, 0x89, 0xc8, 0x49, 0xff, 0xc8, 0xc3}, false},
  };
  const uint64_t numbers[][2] = {{5, 5}, {5, 7}, {7, 5}, {0, 1}, {0x8000000000000000, 1}, {~0ull, 1}, {0x80, 0xff}, {0x7ff8000000000000, 0}, {0, 0}, {0xd5, 3}};
  bool right = true;
  unsigned compared = 0;
  for (const bool experimental : {true, false}) {
    Code code;
    struct Place {
      const HandedOver* what;
      uint32_t called, jumped, same;
    };
    std::vector<Place> places;
    /* cmp rcx, rdx is what the flags are before; the caller reads them with PUSHF. */
    const std::initializer_list<int> before = {0x48, 0x39, 0xd1}, after = {0x9c, 0x58, 0xf4}; /* cmp rcx, rdx ... pushf; pop rax; hlt */
    for (const auto& f : list) {
      if (experimental && !f.always) continue;
      Place place {&f, 0, 0, 0};
      const uint32_t function = code.at();
      for (int b : f.function) code.put({b});
      place.called = code.at();
      code.put(before);
      code.put({0xe8});
      code.relative(function);
      code.put(after);
      place.jumped = code.at(); /* push the place after it; jmp function: no call the translator knows */
      code.put({0x4c, 0x8d, 0x1d, 0, 0, 0, 0});
      const auto fix = code.bytes.size();
      code.put({0x41, 0x53});
      code.put(before);
      code.put({0xe9});
      code.relative(function);
      const uint32_t distance = code.bytes.size() - fix;
      memcpy(&code.bytes[fix - 4], &distance, 4);
      code.put(after);
      place.same = code.at();
      code.put(before);
      for (size_t i = 0; i + 1 < f.function.size(); ++i) code.put({f.function[i]});
      code.put(after);
      places.push_back(place);
    }
    /* A return that is a jump: sub r8, rdx; push the place; ret; there the flags are read. */
    static const HandedOver jump {"push and ret", {}, true, 0}, stored {"an address put over the top of the stack and ret", {}, true, 0};
    for (const auto* what : {&jump, &stored}) {
      Place place {what, 0, 0, 0};
      place.called = code.at();
      code.put({0x49, 0x89, 0xc8, 0x4c, 0x8d, 0x1d, 0, 0, 0, 0});
      const auto fix = code.bytes.size();
      if (what == &stored) code.put({0x50});
      code.put({0x49, 0x29, 0xd0});
      if (what == &jump) code.put({0x41, 0x53});
      else code.put({0x4c, 0x89, 0x1c, 0x24});
      code.put({0xc3, 0xcc});
      const uint32_t distance = code.bytes.size() - fix;
      memcpy(&code.bytes[fix - 4], &distance, 4);
      code.put(after);
      place.jumped = place.called;
      place.same = code.at();
      code.put({0x49, 0x89, 0xc8, 0x49, 0x29, 0xd0});
      code.put(after);
      places.push_back(place);
    }
    /* Flags handed to a function: cmp; call, and the function reads them. */
    static const HandedOver taken {"a function that reads its caller's cmp", {}, true, 0};
    {
      Place place {&taken, 0, 0, 0};
      const uint32_t function = code.at();
      code.put({0x9c, 0x58, 0xc3});
      place.called = place.jumped = code.at();
      code.put(before);
      code.put({0xe8});
      code.relative(function);
      code.put({0xf4});
      place.same = code.at();
      code.put(before);
      code.put(after);
      places.push_back(place);
    }
    memcpy(reinterpret_cast<void*>(uintptr_t(code_base)), code.bytes.data(), code.bytes.size());
    for (const bool multiblock : {true, false}) {
      Machine machine(experimental, multiblock);
      for (const auto& place : places) {
        for (const auto& pair : numbers) {
          uint64_t flags[3];
          const uint32_t entries[] = {place.called, place.jumped, place.same};
          for (unsigned i = 0; i < 3; ++i) {
            Registers r {};
            r[REG_RCX] = pair[0];
            r[REG_RDX] = pair[1];
            machine.run(entries[i], r);
            flags[i] = r[REG_RAX] & 0x8d5 & ~uint64_t(place.what->undefined); /* OF SF ZF AF PF CF */
          }
          ++compared;
          if (flags[0] == flags[2] && flags[1] == flags[2]) continue;
          printf("%s, options %s, multiblock %d, %llx and %llx: flags %llx after a call, %llx after a jump, not %llx\n", place.what->name,
                 experimental ? "on" : "off", multiblock, (unsigned long long)pair[0], (unsigned long long)pair[1], (unsigned long long)flags[0],
                 (unsigned long long)flags[1], (unsigned long long)flags[2]);
          right = false;
        }
      }
    }
  }
  if (right) printf("flags handed over on purpose: %u compared, all right\n", compared);
  return right;
}

/* A compiler's function: its epilogue's flags and those of its work are read by nobody. */
void dump() {
  Code code;
  code.put({0xe8, 0x01, 0, 0, 0, 0xf4});       /* call 6; hlt */
  code.put({0x48, 0x83, 0xec, 0x28});          /* sub rsp, 0x28 */
  code.put({0x48, 0x01, 0xd1});                /* add rcx, rdx */
  code.put({0x48, 0x31, 0xc8});                /* xor rax, rcx */
  code.put({0x48, 0x83, 0xc4, 0x28, 0xc3});    /* add rsp, 0x28; ret */
  memcpy(reinterpret_cast<void*>(uintptr_t(code_base)), code.bytes.data(), code.bytes.size());
  Registers r {};
  Machine(true, true, true).run(code_base, r);
}
} // namespace

int main(int argc, char** argv) {
  setvbuf(stdout, nullptr, _IOLBF, 0);
  LogMan::Throw::InstallHandler([](const char* message) {
    fprintf(stderr, "%s\n", message);
    std::abort();
  });
  if (mmap(reinterpret_cast<void*>(uintptr_t(code_base)), whole, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1,
           0) == MAP_FAILED) {
    perror("mmap");
    return 2;
  }
  if (argc > 1 && !strcmp(argv[1], "dump")) {
    dump();
    return 0;
  }
  const unsigned seed = argc > 1 ? strtoul(argv[1], nullptr, 0) : 1, programs = argc > 2 ? strtoul(argv[2], nullptr, 0) : 40;
  std::mt19937 random(seed);
  bool right = handed_over();
  for (unsigned i = 0; i < programs; ++i) right &= random_program(random, i);
  if (!right) return 1;
#ifdef FEX_TEST_EXPERIMENTAL
  if (!asked) {
    printf("no call through a pointer asked where it leads\n");
    return 1;
  }
#endif
  printf("calls and returns, 64-bit: %u programs of 40 functions, all right\n", programs);
  return 0;
}
