// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// A load or store that faults has not happened: at the abort every register is
// as before the instruction (but for the ones it loads, which the ARM manual
// leaves unknown), and once the page is there the instruction runs again and
// all ends as if the page had been there from the start. Boehm's collector and
// every guest SIGSEGV handler live by this. So does an access the host's page
// refuses although the guest may make it: the callbacks do it, and it aborts
// nothing. Without fastmem, with it, and with blocks that give it up. And a load
// that would fault does, also when its value is written over at once.
#include "property.h"

#include <sys/mman.h>
#include <unistd.h>

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "dynarmic/frontend/A32/a32_location_descriptor.h"
#include "dynarmic/frontend/A32/translate/a32_translate.h"
#include "dynarmic/frontend/A32/translate/translate_callbacks.h"
#include "dynarmic/interface/A32/a32.h"
#include "dynarmic/interface/A32/config.h"
#include "dynarmic/interface/exclusive_monitor.h"
#include "dynarmic/ir/basic_block.h"
#include "dynarmic/ir/opt/passes.h"

namespace {

using Dynarmic::HaltReason;

constexpr std::uint32_t kCode = 0x00100000;
constexpr std::uint32_t kCodeSlots = 64;  // a program has its page to itself, so no flush is needed
constexpr std::uint32_t kEndArm = 0x00200000;
constexpr std::uint32_t kEndThumb = 0x00200010;
constexpr std::uint32_t kData = 0x00300000;
constexpr std::uint32_t kEdge = kData + 0x1000;  // the page from here on faults
constexpr std::uint32_t kDataEnd = kEdge + 0x1000;

class Env final : public Dynarmic::A32::UserCallbacks {
public:
    explicit Env(std::uint8_t* base) : base_(base) {}

    Dynarmic::A32::Jit* jit = nullptr;
    std::uint32_t code = kCode;
    bool edge_mapped = true;
    bool aborted = false;
    bool ended = false;
    bool refused = false;

    std::optional<std::uint32_t> MemoryReadCode(std::uint32_t at) override {
        // A wild jump finds this program and the two ends, never an older one.
        if (at / 0x1000 != code / 0x1000 && at / 0x1000 != kEndArm / 0x1000) {
            return std::nullopt;
        }
        std::uint32_t word;
        std::memcpy(&word, base_ + at, 4);
        return word;
    }
    std::uint8_t MemoryRead8(std::uint32_t at) override { return Read<std::uint8_t>(at); }
    std::uint16_t MemoryRead16(std::uint32_t at) override { return Read<std::uint16_t>(at); }
    std::uint32_t MemoryRead32(std::uint32_t at) override { return Read<std::uint32_t>(at); }
    std::uint64_t MemoryRead64(std::uint32_t at) override { return Read<std::uint64_t>(at); }
    void MemoryWrite8(std::uint32_t at, std::uint8_t value) override { Write(at, value); }
    void MemoryWrite16(std::uint32_t at, std::uint16_t value) override { Write(at, value); }
    void MemoryWrite32(std::uint32_t at, std::uint32_t value) override { Write(at, value); }
    void MemoryWrite64(std::uint32_t at, std::uint64_t value) override { Write(at, value); }
    bool MemoryWriteExclusive8(std::uint32_t at, std::uint8_t value, std::uint8_t) override { return Write(at, value); }
    bool MemoryWriteExclusive32(std::uint32_t at, std::uint32_t value, std::uint32_t) override { return Write(at, value); }

    void InterpreterFallback(std::uint32_t, std::size_t) override { Refuse(); }
    void CallSVC(std::uint32_t) override {
        ended = true;
        jit->HaltExecution(HaltReason::UserDefined1);
    }
    void ExceptionRaised(std::uint32_t, Dynarmic::A32::Exception) override { Refuse(); }
    void AddTicks(std::uint64_t) override {}
    std::uint64_t GetTicksRemaining() override { return 1000; }

private:
    void Refuse() {
        refused = true;
        jit->HaltExecution(HaltReason::UserDefined1);
    }
    bool Fits(std::uint32_t at, std::size_t size) {
        if (at >= kData && at + size <= (edge_mapped ? kDataEnd : kEdge)) {
            return true;
        }
        aborted = true;
        jit->HaltExecution(HaltReason::MemoryAbort);
        return false;
    }
    template <typename T>
    T Read(std::uint32_t at) {
        T value{};
        if (Fits(at, sizeof(T))) {
            std::memcpy(&value, base_ + at, sizeof(T));
        }
        return value;
    }
    template <typename T>
    bool Write(std::uint32_t at, T value) {
        const bool fits = Fits(at, sizeof(T));
        if (fits) {
            std::memcpy(base_ + at, &value, sizeof(T));
        }
        return fits;
    }

    std::uint8_t* base_;
};

struct State {
    std::array<std::uint32_t, 16> regs;
    std::array<std::uint32_t, 64> ext;
    std::uint32_t cpsr;
    std::uint32_t fpscr;
};

// `x` is a free operand bit, `n` the base register field.
struct Form {
    const char* name;
    const char* bits;
};

constexpr Form kArmMemory[] = {
    {"ldr/str imm", "cccc010xxxxxnnnnxxxx00000xxxxxxx"},
    {"ldr/str reg", "cccc011xxxxxnnnnxxxx00000000xxxx"},
    {"ldrh/strh", "cccc000xx1xxnnnnxxxx00001011xxxx"},
    {"ldrd/strd", "cccc000xx1x0nnnnxxx0000011x1xxxx"},
    {"ldrsb/ldrsh", "cccc000xx1x1nnnnxxxx000011x1xxxx"},
    {"ldm/stm", "cccc100xx0xxnnnnxxxxxxxxxxxxxxxx"},
    {"swp", "cccc00010x00nnnnxxxx00001001xxxx"},
    {"vldr/vstr", "cccc1101xx0xnnnnxxxx101x00000xxx"},
    {"vldm/vstm up", "cccc11001xxxnnnnxxxx10110000xxx0"},
    {"vldm/vstm down", "cccc11010x1xnnnnxxxx10110000xxx0"},
    {"vldm/vstm up s", "cccc11001xxxnnnnxxxx10100000xxxx"},
    {"vldm/vstm down s", "cccc11010x1xnnnnxxxx10100000xxxx"},
    {"vld/vst many", "111101000xx0nnnnxxxxxxxxxxxxxxxx"},
    {"vld1/vst1 quads", "1111010001x0nnnnxxx0x010xx00xxxx"},  // q8 up: one host access each
    {"vld/vst one", "111101001xx0nnnnxxxxxxxxxxxxxxxx"},
};
constexpr Form kThumb32Memory[] = {
    {"ldr/str imm8", "111110000xxxnnnnxxxx1xxxxxxxxxxx"},
    {"ldrsb/ldrsh imm8", "1111100100x1nnnnxxxx1xxxxxxxxxxx"},
    {"ldrd/strd", "1110100xx1xxnnnnxxxxxxxx0000xxxx"},
    {"ldm/stm up", "1110100010xxnnnnxxxxxxxxxxxxxxxx"},
    {"ldm/stm down", "1110100100xxnnnnxxxxxxxxxxxxxxxx"},
    {"vldr/vstr", "11101101xx0xnnnnxxxx101x00000xxx"},
    {"vldm/vstm up", "111011001xxxnnnnxxxx10110000xxx0"},
    {"vldm/vstm down", "111011010x1xnnnnxxxx10110000xxx0"},
    {"vld/vst many", "111110010xx0nnnnxxxxxxxxxxxxxxxx"},
    {"vld1/vst1 quads", "1111100101x0nnnnxxx0x010xx00xxxx"},
    {"vld/vst one", "111110011xx0nnnnxxxxxxxxxxxxxxxx"},
};

std::uint32_t Fill(prop::Random& random, const char* bits, std::uint32_t base) {
    std::uint32_t word = 0;
    std::uint32_t cond = random.Chance(80) ? 14 : random.Below(14);
    int base_bit = 3;
    int cond_bit = 3;
    for (const char* c = bits; *c != '\0'; ++c) {
        const std::uint32_t bit = *c == '1' ? 1u : *c == 'x' ? random.Below(2)
                                : *c == 'n'                  ? base >> base_bit-- & 1u
                                : *c == 'c'                  ? cond >> cond_bit-- & 1u
                                                             : 0u;
        word = word << 1 | bit;
    }
    return word;
}

struct Program {
    bool thumb;
    std::vector<std::uint16_t> code;
    State start;
};

void Put(Program& program, std::uint32_t word) {
    const auto low = static_cast<std::uint16_t>(word);
    const auto high = static_cast<std::uint16_t>(word >> 16);
    program.code.push_back(program.thumb ? high : low);
    program.code.push_back(program.thumb ? low : high);
}

// Plain work around the access, on few registers: what an optimizer may drop or
// move over the access is a write to a register that is written again.
void PutWork(prop::Random& random, Program& program) {
    const std::uint32_t rd = random.Below(6);
    const std::uint32_t rm = random.Below(6);
    const std::uint32_t imm = random.Below(256);
    const std::uint32_t dd = random.Below(8);
    switch (random.Below(6)) {
    case 0: Put(program, (program.thumb ? 0xF04F0000u | rd << 8 : 0xE3A00000u | rd << 12) | imm); break;               // mov
    case 1: Put(program, (program.thumb ? 0xF1100000u | rm << 16 | rd << 8 : 0xE2900000u | rm << 16 | rd << 12) | imm); break;  // adds
    case 2: Put(program, program.thumb ? 0xEA100000u | rm << 16 | rd << 8 | rm : 0xE0100000u | rm << 16 | rd << 12 | rm); break;  // ands
    case 3: Put(program, (program.thumb ? 0xEF800010u : 0xF2800010u) | dd << 12 | (imm & 15)); break;                   // vmov.i32
    case 4: Put(program, 0xEE300B00u | dd << 12 | (rd << 16) | rm); break;                                             // vadd.f64
    default: Put(program, 0xEEB40A40u | rd << 12 | rm); break;                                                         // vcmp.f32
    }
}

struct Access {
    const char* name;
    std::uint32_t base;
};

Access PutAccess(prop::Random& random, Program& program) {
    if (program.thumb && random.Chance(35)) {
        // push, pop, ldmia, stmia, ldr and str of 16 bits.
        const std::uint32_t list = 1 + random.Below(255);
        const std::uint32_t low = random.Below(8);
        const std::uint32_t kind = random.Below(6);
        const std::uint32_t extra = random.Below(2) << 8;
        const std::uint32_t imm = random.Below(8) << 6;
        static constexpr std::uint32_t kWords[] = {0xB400, 0xBC00, 0xC800, 0xC000, 0x6800, 0x6000};
        static constexpr const char* kNames[] = {"push", "pop", "ldmia t16", "stmia t16", "ldr t16", "str t16"};
        const std::uint32_t rest = kind < 2 ? extra | list : kind < 4 ? low << 8 | list : imm | low << 3 | (list & 7);
        program.code.push_back(static_cast<std::uint16_t>(kWords[kind] | rest));
        return {kNames[kind], kind < 2 ? 13 : low};
    }
    const std::uint32_t base = random.Chance(15) ? 13 : random.Below(13);
    const Form& form = program.thumb ? kThumb32Memory[random.Below(std::size(kThumb32Memory))]
                                     : kArmMemory[random.Below(std::size(kArmMemory))];
    Put(program, Fill(random, form.bits, base));
    return {form.name, base};
}

// The guest's data as the translated code reaches it: the same memory as the
// callbacks have, with the page at kEdge closed as the host pleases.
class DirectMemory {
public:
    explicit DirectMemory(int file) {
        void* const all = ::mmap(nullptr, std::size_t{1} << 32, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
        at = static_cast<std::uint8_t*>(all);
        if (all == MAP_FAILED || ::mmap(at + kData, kDataEnd - kData, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, file, kData) == MAP_FAILED) {
            std::perror("mmap");
            std::exit(1);
        }
    }
    void Protect(int protection) const {
        if (::mprotect(at + kEdge, kDataEnd - kEdge, protection) != 0) {
            std::perror("mprotect");
            std::exit(1);
        }
    }

    std::uint8_t* at;
};

class Machine {
public:
    Machine(std::uint8_t* base, const DirectMemory* direct, bool recompile) : base_(base), direct_(direct), monitor_(1), env_(base) {
        Dynarmic::A32::UserConfig config{};
        config.callbacks = &env_;
        config.global_monitor = &monitor_;
        config.arch_version = Dynarmic::A32::ArchVersion::v7;
        config.always_little_endian = true;
        config.check_halt_on_memory_access = true;
        config.code_cache_size = 32 * 1024 * 1024;
        if (direct != nullptr) {
            config.fastmem_pointer = reinterpret_cast<std::uintptr_t>(direct->at);
            config.recompile_on_fastmem_failure = recompile;
        }
        jit_ = std::make_unique<Dynarmic::A32::Jit>(config);
        env_.jit = jit_.get();
        const std::uint32_t svc_arm = 0xEF000000;
        const std::uint32_t svc_thumb = 0xDF00DF00;
        std::memcpy(base_ + kEndArm, &svc_arm, 4);
        std::memcpy(base_ + kEndThumb, &svc_thumb, 4);
    }

    Env& env() { return env_; }
    bool fastmem() const { return direct_ != nullptr; }

    // Whether the page at kEdge is there. If it is, the host may refuse it.
    void MapEdge(bool mapped, prop::Random& random) {
        env_.edge_mapped = mapped;
        if (direct_ != nullptr) {
            const std::uint32_t kind = mapped ? random.Below(4) : 0;
            direct_->Protect(kind == 0 ? PROT_NONE : kind == 1 ? PROT_READ : PROT_READ | PROT_WRITE);
        }
    }

    void Load(const std::vector<std::uint16_t>& code) {
        jit_->InvalidateCacheRange(at_, 0x1000);
        at_ = kCode + ++programs_ % kCodeSlots * 0x1000;
        env_.code = at_;
        std::memcpy(base_ + at_, code.data(), code.size() * 2);
    }
    std::uint32_t at() const { return at_; }

    void Set(const State& state) {
        jit_->Regs() = state.regs;
        jit_->ExtRegs() = state.ext;
        jit_->SetCpsr(state.cpsr);
        jit_->SetFpscr(state.fpscr);
    }
    State Get() const { return {jit_->Regs(), jit_->ExtRegs(), jit_->Cpsr(), jit_->Fpscr()}; }

    void Run() {
        Begin();
        // A jump back into the program may go round for ever: 20 slices are enough.
        for (int i = 0; i < 20 && !env_.aborted && !env_.ended && !env_.refused; ++i) {
            jit_->Run();
        }
        jit_->ClearHalt(static_cast<HaltReason>(~0u));
    }
    void Step() {
        Begin();
        jit_->Step();
        jit_->ClearHalt(static_cast<HaltReason>(~0u));
    }

private:
    void Begin() {
        env_.aborted = false;
        env_.ended = false;
        env_.refused = false;
        jit_->ClearExclusiveState();
    }

    std::uint8_t* base_;
    const DirectMemory* direct_;
    Dynarmic::ExclusiveMonitor monitor_;
    Env env_;
    std::unique_ptr<Dynarmic::A32::Jit> jit_;
    std::uint32_t at_ = kCode;
    std::uint32_t programs_ = 0;
};

std::string Different(const State& want, const State& got) {
    char line[96];
    for (std::uint32_t r = 0; r < 16; ++r) {
        if (want.regs[r] != got.regs[r]) {
            std::snprintf(line, sizeof line, "r%u is %08x, not %08x", r, got.regs[r], want.regs[r]);
            return line;
        }
    }
    for (std::uint32_t s = 0; s < 64; ++s) {
        if (want.ext[s] != got.ext[s]) {
            std::snprintf(line, sizeof line, "d%u[%u] is %08x, not %08x", s / 2, s % 2, got.ext[s], want.ext[s]);
            return line;
        }
    }
    if (want.cpsr != got.cpsr || want.fpscr != got.fpscr) {
        std::snprintf(line, sizeof line, "cpsr %08x, not %08x, fpscr %08x, not %08x", got.cpsr, want.cpsr, got.fpscr,
                      want.fpscr);
        return line;
    }
    return {};
}

int g_aborts = 0;

std::string OneAbort(Machine& machine, std::uint8_t* base, prop::Random& random) {
    Program program{};
    program.thumb = random.Chance(50);
    for (auto& r : program.start.regs) {
        // Most registers point just below or at the edge: any of them may be a base.
        const std::uint32_t below = random.Below(16) * 4;
        const std::uint32_t small = random.Below(16);
        r = random.Chance(75) ? kEdge + 8 - below : small;
    }
    for (auto& e : program.start.ext) {
        e = random.Word();
    }
    program.start.cpsr = (random.Word() & 0xF80F0000u) | 0x10u | (program.thumb ? 0x20u : 0u);
    program.start.fpscr = 0;

    for (std::uint32_t i = random.Below(4); i > 0; --i) {
        PutWork(random, program);
    }
    const Access access = PutAccess(random, program);
    if (machine.fastmem() && std::string(access.name) == "swp") {
        return {};  // at an odd address the host's own exclusives are a SIGBUS; cpu_exclusive has them
    }
    for (std::uint32_t i = random.Below(4); i > 0; --i) {
        PutWork(random, program);
    }
    // svc, twice for a Thumb block that ends off a word.
    Put(program, program.thumb ? 0xDF00DF00u : 0xEF000000u);
    machine.Load(program.code);
    program.start.regs[15] = machine.at();

    std::vector<std::uint32_t> memory((kDataEnd - kData) / 4);
    for (auto& word : memory) {
        // Good places to go to, for a load into the pc.
        const std::uint32_t kind = random.Below(4);
        word = kind == 0 ? random.Word() : kind == 1 ? kEndArm : kEndThumb | 1;
    }
    const auto fill = [&] { std::memcpy(base + kData, memory.data(), memory.size() * 4); };

    Env& env = machine.env();
    machine.MapEdge(true, random);
    fill();
    machine.Set(program.start);
    machine.Run();
    if (!env.ended) {
        return {};  // not an instruction, or it left the data
    }
    const State want = machine.Get();
    std::vector<std::uint8_t> want_memory(base + kData, base + kDataEnd);

    machine.MapEdge(false, random);
    fill();
    machine.Set(program.start);
    machine.Run();
    if (!env.aborted) {
        // Alone in its block an instruction has nothing around it to drop it for.
        fill();
        machine.Set(program.start);
        for (std::size_t i = 0; i < program.code.size() && !env.ended && !env.refused; ++i) {
            machine.Step();
            if (env.aborted) {
                return std::string(access.name) + (program.thumb ? ", thumb" : ", arm") + ": faults alone, not in its block";
            }
        }
        return {};
    }
    ++g_aborts;
    const State at_abort = machine.Get();
    const std::vector<std::uint8_t> abort_memory(base + kData, base + kDataEnd);

    // One instruction at a time up to the one that aborted, then over it.
    machine.MapEdge(true, random);
    fill();
    machine.Set(program.start);
    State before = machine.Get();
    for (std::size_t i = 0; i < program.code.size() && before.regs[15] != at_abort.regs[15]; ++i) {
        machine.Step();
        before = machine.Get();
    }
    machine.Step();
    const State after = machine.Get();
    // Over it again with other data: a register may load the value it had.
    for (std::uint32_t at = kData; at < kDataEnd; ++at) {
        base[at] = static_cast<std::uint8_t>(~base[at]);
    }
    machine.Set(before);
    machine.Step();
    const State other = machine.Get();

    std::string code = std::string(access.name) + (program.thumb ? ", thumb" : ", arm");
    for (const std::uint16_t half : program.code) {
        char hex[8];
        std::snprintf(hex, sizeof hex, " %04x", half);
        code += hex;
    }
    // A register the access loads may hold anything now, its base may not.
    State want_abort = before;
    for (std::uint32_t r = 0; r < 15; ++r) {
        if ((before.regs[r] != after.regs[r] || before.regs[r] != other.regs[r]) && r != access.base) {
            want_abort.regs[r] = at_abort.regs[r];
        }
    }
    for (std::uint32_t s = 0; s < 64; ++s) {
        if (before.ext[s] != after.ext[s] || before.ext[s] != other.ext[s]) {
            want_abort.ext[s] = at_abort.ext[s];
        }
    }
    if (const std::string broke = Different(want_abort, at_abort); !broke.empty()) {
        return code + ": at the abort " + broke;
    }

    // The handler mapped the page and returned: the instruction runs again.
    std::memcpy(base + kData, abort_memory.data(), abort_memory.size());
    machine.MapEdge(true, random);
    machine.Set(at_abort);
    machine.Run();
    if (!env.ended) {
        return code + ": did not end after the page was mapped";
    }
    if (const std::string broke = Different(want, machine.Get()); !broke.empty()) {
        return code + ": after the page was mapped " + broke;
    }
    if (std::memcmp(want_memory.data(), base + kData, want_memory.size()) != 0) {
        return code + ": after the page was mapped the memory differs";
    }
    return {};
}

// The passes of the arm64 backend, which can be run on any host: a load whose
// register the block writes again is not one to leave out, it may fault.
struct Words final : Dynarmic::A32::TranslateCallbacks {
    std::vector<std::uint32_t> code;

    std::optional<std::uint32_t> MemoryReadCode(std::uint32_t at) override {
        const std::size_t index = (at - kCode) / 4;
        return index < code.size() ? code[index] : 0xEF000000u;  // svc
    }
    bool PreCodeReadHook(bool, std::uint32_t, Dynarmic::A32::IREmitter&) override { return true; }
    void PreCodeTranslationHook(bool, std::uint32_t, Dynarmic::A32::IREmitter&) override {}
    std::uint64_t GetTicksForCode(bool, std::uint32_t, std::uint32_t) override { return 1; }
};

std::string DeadLoads(prop::Random& random) {
    struct Load {
        const char* name;
        std::uint32_t load;
        std::uint32_t over;  // writes what it loaded
        int reads;
    };
    static constexpr Load kLoads[] = {
        {"ldr", 0xE5940000, 0xE3A00000, 1},           // ldr r0, [r4]; mov r0, #0
        {"ldrb", 0xE5D40000, 0xE3A00000, 1},
        {"ldrsh", 0xE1D400F0, 0xE3A00000, 1},
        {"ldm", 0xE8940001, 0xE3A00000, 1},           // ldm r4, {r0}
        {"vldr d0", 0xED940B00, 0xF2800010, 1},       // vldr d0, [r4]; vmov.i32 d0, #0
        {"vld1 q8", 0xF4640A8F, 0xF2C00050, 1},       // vld1.32 {d16, d17}, [r4]; vmov.i32 q8, #0
    };
    const Load& form = kLoads[random.Below(std::size(kLoads))];
    Words words;
    for (std::uint32_t i = random.Below(3); i > 0; --i) {
        words.code.push_back(0xE2855001);  // add r5, r5, #1
    }
    words.code.push_back(form.load);
    for (std::uint32_t i = random.Below(3); i > 0; --i) {
        words.code.push_back(0xE2866001);
    }
    words.code.push_back(form.over);
    const Dynarmic::A32::LocationDescriptor at{kCode, Dynarmic::A32::PSR{0x10}, Dynarmic::A32::FPSCR{}};
    Dynarmic::IR::Block block = Dynarmic::A32::Translate(
        at, &words, {.arch_version = Dynarmic::A32::ArchVersion::v7, .vfp_doubleword_accesses = true, .quad_accesses = true});
    namespace Opt = Dynarmic::Optimization;
    Opt::PolyfillPass(block, {});
    Opt::A32GetSetElimination(block, {.convert_nzc_to_nz = true, .memory_access_is_barrier = true, .forward_fpscr_flags = true});
    Opt::DeadCodeElimination(block);
    Opt::ConstantPropagation(block);
    Opt::DeadCodeElimination(block);
    int reads = 0;
    for (const auto& inst : block) {
        reads += inst.IsMemoryRead() ? 1 : 0;
    }
    if (reads != form.reads) {
        return std::string(form.name) + ": " + std::to_string(reads) + " memory reads are left, not " + std::to_string(form.reads);
    }
    return {};
}

}  // namespace

int main() {
    const int file = ::memfd_create("cpu_abort", MFD_CLOEXEC);
    void* const memory = file < 0 || ::ftruncate(file, kDataEnd) != 0
                             ? MAP_FAILED
                             : ::mmap(nullptr, kDataEnd, PROT_READ | PROT_WRITE, MAP_SHARED, file, 0);
    if (memory == MAP_FAILED) {
        std::perror("mmap");
        return 1;
    }
    auto* const base = static_cast<std::uint8_t*>(memory);
    const DirectMemory direct(file);
    Machine calls(base, nullptr, false);
    Machine faults(base, &direct, false);  // every time
    Machine gives_up(base, &direct, true);
    prop::Check("a load or store that faults has not happened", 9000,
                [&](prop::Random& random) { return OneAbort(calls, base, random); });
    prop::Check("nor has one the translated code does itself", 9000,
                [&](prop::Random& random) { return OneAbort(faults, base, random); });
    prop::Check("nor one in a block that is made again without", 9000,
                [&](prop::Random& random) { return OneAbort(gives_up, base, random); });
    prop::Check("a load nobody reads is still a load", 200, DeadLoads);
    std::printf("%d aborts\n", g_aborts);
    return prop::Finish();
}
