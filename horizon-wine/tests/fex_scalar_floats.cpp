/* SSE maths on single floats, on every FEX: the float right and the rest of the
 * register kept or cleared as the program says, in the middle of a block, across
 * a jump and at the end. The experimental build (carafe/dlls/fex-experimental
 * 0013) keeps the rest only where something can still read it, which a random
 * program on few registers has in every combination. The same programs run on a
 * model of the registers here, without NaNs, whose sign differs between CPUs.
 * fex_scalar_floats <32|64> [dump]: "dump" runs one sum as compilers write it
 * and prints its IR, for check-fex-core.sh to count what is left. */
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
#include <random>
#include <sys/mman.h>
#include <vector>
#include "fex_test_compat.h"

using namespace FEXCore::X86State;

static constexpr uint32_t base = 0x1000000, size = 0x1800000;
static constexpr uint32_t entry = base, operands = base + 0x800000, results = base + 0x900000, stack = base + 0x17f0000;
static constexpr unsigned programs = 6000, vectors = 64;

class Syscalls final : public FEXCore::HLE::SyscallHandler {
public:
  void HandleSyscall(FEXCore::Core::CpuStateFrame*) override { std::abort(); }
  FEXCore::HLE::ExecutableRangeInfo QueryGuestExecutableRange(FEXCore::Core::InternalThreadState*, uint64_t) override { return {base, size, true}; }
  std::optional<FEXCore::ExecutableFileSectionInfo> LookupExecutableFileSection(FEXCore::Core::InternalThreadState*, uint64_t) override {
    return std::nullopt;
  }
};

union vector {
  uint32_t u[4];
  float f[4];
  double d[2];
};

static std::vector<uint8_t> code;
static std::mt19937 random_numbers(2612);
static bool wide;
static vector registers[16];
static vector memory[vectors];
static std::vector<vector> expected;

static unsigned pick(unsigned count) {
  return random_numbers() % count;
}

static void emit_value(uint32_t value) {
  for (int i = 0; i < 4; i++) code.push_back(static_cast<uint8_t>(value >> 8 * i));
}

/* prefix 0F op reg, rm or reg, [EBX + 16 * at] */
static void instruction(int prefix, int op, int reg, int rm, int at) {
  if (prefix) code.push_back(static_cast<uint8_t>(prefix));
  const int rex = (reg >> 3) << 2 | (at < 0 ? rm >> 3 : 0);
  if (rex) code.push_back(static_cast<uint8_t>(0x40 | rex));
  code.push_back(0x0f);
  code.push_back(static_cast<uint8_t>(op));
  if (at < 0) {
    code.push_back(static_cast<uint8_t>(0xc0 | (reg & 7) << 3 | (rm & 7)));
  } else {
    code.push_back(static_cast<uint8_t>(0x83 | (reg & 7) << 3));
    emit_value(at * 16);
  }
}

static double calculate(int op, double a, double b, bool single) {
  switch (op) {
  case 0x58: return single ? double(float(a) + float(b)) : a + b;
  case 0x59: return single ? double(float(a) * float(b)) : a * b;
  case 0x5c: return single ? double(float(a) - float(b)) : a - b;
  case 0x5e: return single ? double(float(a) / float(b)) : a / b;
  default: return single ? double(std::sqrt(float(b))) : std::sqrt(b);
  }
}

/* One instruction in the code and on the model, or none when its result would be no number. */
static void step(unsigned count) {
  static constexpr int maths[] = {0x58, 0x59, 0x5c, 0x5e, 0x51}, packed[] = {0x58, 0x59, 0x5c};
  const unsigned x = pick(count), y = pick(count);
  const int at = pick(3) ? -1 : int(pick(vectors));
  const bool single = pick(3) != 0;
  vector& to = registers[x];
  const vector from = at < 0 ? registers[y] : memory[at];
  const int prefix = single ? 0xf3 : 0xf2;
  const auto fine = [](double value, bool as_float) {
    return std::isfinite(value) && std::fabs(value) < (as_float ? 1e30 : 1e200) && (value == 0 || std::fabs(value) > (as_float ? 1e-30 : 1e-200));
  };
  /* What another width made of the bits may be anything. */
  if (single ? !fine(to.f[0], true) || !fine(from.f[0], true) : !fine(to.d[0], false) || !fine(from.d[0], false)) {
    const int load = int(pick(vectors));
    instruction(0, 0x28, x, 0, load); /* MOVAPS */
    to = memory[load];
    return;
  }

  switch (pick(12)) {
  case 0: /* MOVSS/MOVSD from memory: the rest is zero */
  case 1: {
    const int load = int(pick(vectors));
    instruction(prefix, 0x10, x, 0, load);
    to = {};
    memcpy(&to, &memory[load], single ? 4 : 8);
    break;
  }
  case 2: /* between registers: the rest stays */
    instruction(prefix, 0x10, x, y, -1);
    memcpy(&to, &registers[y], single ? 4 : 8);
    break;
  case 3: { /* MOVAPS */
    instruction(0, 0x28, x, y, at);
    to = from;
    break;
  }
  case 4: { /* CVTSS2SD, CVTSD2SS */
    if (!single && !fine(from.d[0], true)) return;
    instruction(prefix, 0x5a, x, y, at);
    if (single) to.d[0] = from.f[0];
    else to.f[0] = float(from.d[0]);
    break;
  }
  case 5: { /* CVTSI2SS/SD xmm, ECX */
    const int32_t value = int32_t(random_numbers()) >> pick(24);
    code.push_back(0xb9);
    emit_value(value);
    instruction(prefix, 0x2a, x, 1, -1);
    if (single) to.f[0] = float(value);
    else to.d[0] = value;
    break;
  }
  case 6: { /* MOVSS/MOVSD to memory */
    const int store = int(pick(vectors));
    instruction(prefix, 0x11, x, 0, store);
    memcpy(&memory[store], &to, single ? 4 : 8);
    break;
  }
  case 7: { /* ADDPS and the like read all of it */
    const int op = packed[pick(3)];
    vector value;
    for (int i = 0; i < 4; i++) {
      if (!fine(to.f[i], true) || !fine(from.f[i], true)) return;
      value.f[i] = float(calculate(op, to.f[i], from.f[i], true));
      if (!fine(value.f[i], true)) return;
    }
    instruction(0, op, x, y, at);
    to = value;
    break;
  }
  default: {
    const int op = maths[pick(5)];
    const double b = single ? from.f[0] : from.d[0];
    if ((op == 0x51 && (b < 0 || std::signbit(b))) || (op == 0x5e && b == 0)) return;
    const double value = calculate(op, single ? to.f[0] : to.d[0], b, single);
    if (!fine(value, single)) return;
    instruction(prefix, op, x, y, at);
    if (single) to.f[0] = float(value);
    else to.d[0] = value;
    break;
  }
  }
}

/* MOVUPS [EDI + 16 * i], xmm for each, then EDI past them. */
static void look(unsigned count) {
  for (unsigned i = 0; i < count; i++) {
    if (i > 7) code.push_back(0x44);
    code.insert(code.end(), {0x0f, 0x11, uint8_t(0x87 | (i & 7) << 3)});
    emit_value(i * 16);
    expected.push_back(registers[i]);
  }
  code.insert(code.end(), {0x81, 0xc7});
  emit_value(count * 16);
}

static int run(const char* instructions, bool dump) {
  FEXCore::Config::Initialize();
  FEXCore::Config::Load();
  FEXCore::Config::Set(FEXCore::Config::CONFIG_IS64BIT_MODE, wide ? "1" : "0");
  FEXCore::Config::Set(FEXCore::Config::CONFIG_TSOENABLED, "0");
  FEXCore::Config::Set(FEXCore::Config::CONFIG_MULTIBLOCK, "1");
  FEXCore::Config::Set(FEXCore::Config::CONFIG_MAXINST, instructions);
  FEXCore::Config::Set(FEXCore::Config::CONFIG_SMCCHECKS, "0");
  if (dump) {
    FEXCore::Config::Set(FEXCore::Config::CONFIG_DUMPIR, "stdout");
    FEXCore::Config::Set(FEXCore::Config::CONFIG_PASSMANAGERDUMPIR, "2"); // afteropt, as a number: Set takes no names
  }
  FEXCore::HostFeatures features {};
  features.DCacheLineLog2 = 4;
  fex_test_set_host_type(features, wide ? FEXCore::HostFeatures::HostTypeEnum::Arm64ec : FEXCore::HostFeatures::HostTypeEnum::Wow64);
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
  segments[0].L = wide;
  segments[0].D = !wide;
  FEXCore::Core::CPUState::SetGDTLimit(&segments[0], 0xfffff);
  state.segment_arrays[0] = state.segment_arrays[1] = segments;
  state.callret_sp = stack + 0x8000;
  state.rip = entry;
  state.gregs[REG_RSP] = stack;
  state.gregs[REG_RBX] = operands;
  state.gregs[REG_RDI] = results;
  context->SetFlagsFromCompactedEFLAGS(thread, 0x202);
  fex_test_execute(*context, thread);

  int failed = 0;
  const auto* found = reinterpret_cast<const vector*>(uintptr_t(results));
  const unsigned count = wide ? 16 : 8;
  for (size_t i = 0; i < expected.size(); i++) {
    if (!memcmp(&found[i], &expected[i], sizeof(vector))) continue;
    if (failed++ < 10) {
      fprintf(stderr, "program %zu, XMM%zu: %08x %08x %08x %08x, expected %08x %08x %08x %08x\n", i / count, i % count, found[i].u[0], found[i].u[1],
              found[i].u[2], found[i].u[3], expected[i].u[0], expected[i].u[1], expected[i].u[2], expected[i].u[3]);
    }
  }
  if (memcmp(reinterpret_cast<const void*>(uintptr_t(operands)), memory, sizeof(memory))) {
    fprintf(stderr, "the memory they wrote is not as expected\n");
    failed++;
  }
  fprintf(dump ? stderr : stdout, "scalar floats, %u-bit, blocks of up to %s instructions: %zu registers, %d wrong\n", wide ? 64 : 32, instructions,
          expected.size(), failed);
  context->DestroyThread(thread);
  return failed ? 1 : 0;
}

int main(int argc, char** argv) {
  wide = argc > 1 && !strcmp(argv[1], "64");
  const bool dump = argc > 2 && !strcmp(argv[2], "dump");
  LogMan::Throw::InstallHandler([](const char* message) { fprintf(stderr, "%s\n", message); std::abort(); });
  if (mmap(reinterpret_cast<void*>(uintptr_t(base)), size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0) == MAP_FAILED) {
    return 2;
  }
  /* Vectors of four floats and of two doubles. */
  for (unsigned i = 0; i < vectors; i++) {
    for (unsigned j = 0; j < 4; j++) {
      const double value = (int(pick(20001)) - 10000) / 64.0;
      if (i % 3) memory[i].f[j] = float(value);
      else memory[i].d[j / 2] = value;
    }
  }
  const std::vector<vector> first(memory, memory + vectors);

  const unsigned count = wide ? 16 : 8;
  /* What the registers hold at first is the program's too. */
  for (unsigned i = 0; i < count; i++) {
    instruction(0, 0x28, i, 0, i);
    registers[i] = memory[i];
  }
  if (dump) {
    /* (a - b) * (a - b) + (c - d) * (c - d), stored: five operations and none has to keep the rest. The
     * sixth is on a register from before the jump that stays as it is at the end. */
    code.insert(code.end(), {0xeb, 0x00});
    for (const int reg : {0, 1}) {
      instruction(0xf3, 0x10, reg, 0, 1 + reg);
      instruction(0xf3, 0x5c, reg, 0, 4 + reg);
      instruction(0xf3, 0x59, reg, reg, -1);
    }
    instruction(0xf3, 0x58, 0, 1, -1);
    instruction(0xf3, 0x11, 0, 0, 40);
    instruction(0xf3, 0x58, 7, 0, -1);
    const auto difference = [&](int i) { const float d = memory[i].f[0] - memory[i + 3].f[0]; return d * d; };
    registers[1] = {};
    registers[1].f[0] = difference(2);
    registers[0] = {};
    registers[0].f[0] = difference(1) + registers[1].f[0];
    memory[40].f[0] = registers[0].f[0];
    registers[7].f[0] += registers[0].f[0];
    look(count);
  }
  for (unsigned program = 0; !dump && program < programs; program++) {
    const unsigned steps = 4 + pick(28), few = pick(2) ? 3 : count;
    for (unsigned i = 0; i < steps; i++) {
      step(few);
      if (!pick(24)) code.insert(code.end(), {0xeb, 0x00}); /* JMP to the next */
    }
    look(count);
  }
  code.push_back(0xf4);
  if (entry + code.size() > operands || results + expected.size() * sizeof(vector) > stack - 0x1000) {
    fprintf(stderr, "scalar floats: %zu bytes of code and %zu results do not fit\n", code.size(), expected.size());
    return 2;
  }
  memcpy(reinterpret_cast<void*>(uintptr_t(entry)), code.data(), code.size());

  int status = 0;
  for (const char* instructions : {"200", "5000"}) {
    memcpy(reinterpret_cast<void*>(uintptr_t(operands)), first.data(), sizeof(memory));
    memset(reinterpret_cast<void*>(uintptr_t(results)), 0xee, expected.size() * sizeof(vector));
    status |= run(instructions, dump);
    if (dump) break;
  }
  return status;
}
