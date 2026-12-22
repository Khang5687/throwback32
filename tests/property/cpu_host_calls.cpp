// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// A call out of translated code (an SVC, a memory callback) does not touch the
// guest's float state: a program with calls in it ends as the same program with
// a NOP in their place, in every FPSCR mode, with cycle counting on or off.
// Lost before: IXC of a vector int to float after a memory callback (0079), and
// the host's float mode after a VMSR (0064).
#include "property.h"

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "dynarmic/interface/A32/a32.h"
#include "dynarmic/interface/A32/config.h"

namespace {

constexpr std::uint32_t kCode = 0x1000;
constexpr std::uint32_t kPrograms = 32;  // each on its own page, so no flush is needed
constexpr std::uint32_t kData = kCode + kPrograms * 0x1000;
constexpr std::uint32_t kEndSvc = 0xFF;

class Env final : public Dynarmic::A32::UserCallbacks {
public:
    Dynarmic::A32::Jit* jit = nullptr;
    bool ended = false;
    bool failed = false;
    std::vector<std::uint8_t> memory = std::vector<std::uint8_t>(kData + 0x1000);

    std::optional<std::uint32_t> MemoryReadCode(std::uint32_t at) override { return Read<std::uint32_t>(at); }
    std::uint8_t MemoryRead8(std::uint32_t at) override { return Read<std::uint8_t>(at); }
    std::uint16_t MemoryRead16(std::uint32_t at) override { return Read<std::uint16_t>(at); }
    std::uint32_t MemoryRead32(std::uint32_t at) override { return Read<std::uint32_t>(at); }
    std::uint64_t MemoryRead64(std::uint32_t at) override { return Read<std::uint64_t>(at); }
    void MemoryWrite8(std::uint32_t at, std::uint8_t value) override { Write(at, value); }
    void MemoryWrite16(std::uint32_t at, std::uint16_t value) override { Write(at, value); }
    void MemoryWrite32(std::uint32_t at, std::uint32_t value) override { Write(at, value); }
    void MemoryWrite64(std::uint32_t at, std::uint64_t value) override { Write(at, value); }
    void InterpreterFallback(std::uint32_t, std::size_t) override { Fail(); }
    void CallSVC(std::uint32_t number) override {
        if (number == kEndSvc) {
            ended = true;
            jit->HaltExecution();
        }
    }
    void ExceptionRaised(std::uint32_t, Dynarmic::A32::Exception) override { Fail(); }
    void AddTicks(std::uint64_t) override {}
    std::uint64_t GetTicksRemaining() override { return 1000; }

private:
    void Fail() {
        failed = true;
        jit->HaltExecution();
    }
    template <typename T>
    T Read(std::uint32_t at) {
        T value{};
        if (at + sizeof(T) <= memory.size()) {
            std::memcpy(&value, &memory[at], sizeof(T));
        }
        return value;
    }
    template <typename T>
    void Write(std::uint32_t at, T value) {
        if (at >= kData && at + sizeof(T) <= memory.size()) {
            std::memcpy(&memory[at], &value, sizeof(T));
        }
    }
};

struct Machine {
    explicit Machine(bool count_cycles, bool guest_neon) {
        Dynarmic::A32::UserConfig config{};
        config.callbacks = &env;
        config.arch_version = Dynarmic::A32::ArchVersion::v7;
        config.enable_cycle_counting = count_cycles;
        config.always_little_endian = true;
        config.check_halt_on_memory_access = true;
        config.code_cache_size = 32 * 1024 * 1024;
        if (guest_neon) {
            config.unsafe_optimizations = true;
            config.optimizations |= Dynarmic::OptimizationFlag::Unsafe_IgnoreStandardFPCRValue;
        }
        jit = std::make_unique<Dynarmic::A32::Jit>(config);
        env.jit = jit.get();
    }

    struct End {
        std::array<std::uint32_t, 64> ext;
        std::uint32_t fpscr;
        bool operator==(const End&) const = default;
    };

    End Run(const std::vector<std::uint32_t>& code, const std::array<std::uint32_t, 64>& ext, std::uint32_t fpscr) {
        const std::uint32_t at = kCode + programs++ % kPrograms * 0x1000;
        std::memcpy(&env.memory[at], code.data(), code.size() * 4);
        jit->InvalidateCacheRange(at, 0x1000);
        jit->Regs().fill(kData);
        jit->Regs()[1] = 0x03C00000;
        jit->Regs()[2] = 0x00800000;
        jit->Regs()[15] = at;
        jit->ExtRegs() = ext;
        jit->SetCpsr(0x10);
        jit->SetFpscr(fpscr);
        env.ended = false;
        while (!env.ended && !env.failed) {
            jit->Run();
            jit->ClearHalt(static_cast<Dynarmic::HaltReason>(~0u));
        }
        return {jit->ExtRegs(), jit->Fpscr()};
    }

    Env env;
    std::unique_ptr<Dynarmic::A32::Jit> jit;
    std::uint32_t programs = 0;
};

constexpr std::uint32_t kNop = 0xE320F000;

// d0 to d7 only, so each result is the next one's input.
std::uint32_t Float(prop::Random& random) {
    const std::uint32_t d = random.Below(8) << 12;
    const std::uint32_t n = random.Below(8) << 16;
    const std::uint32_t m = random.Below(8);
    static constexpr std::uint32_t kThree[] = {
        0xEE300A00, 0xEE200A00, 0xEE800A00, 0xEE300B00, 0xEE200B00, 0xEE800B00,  // vadd, vmul, vdiv .f32 .f64
        0xF2000D00, 0xF3000D10,                                                  // vadd.f32, vmul.f32, vector
    };
    static constexpr std::uint32_t kTwo[] = {
        0xF3BB0600, 0xF3BB0680,              // vcvt.f32.s32, .u32, vector
        0xF3BB0700, 0xF3BB0780,              // vcvt.s32.f32, .u32, vector
        0xEEB80AC0, 0xEEBD0AC0, 0xEEBD0A40,  // vcvt.f32.s32, vcvt.s32.f32, vcvtr
        0xEEB70BC0, 0xEEB10BC0,              // vcvt.f32.f64, vsqrt.f64
    };
    if (random.Chance(8)) {
        return random.Chance(50) ? 0xEEE11A10u : 0xEEE12A10u;  // vmsr fpscr, r1 or r2
    }
    return random.Chance(50) ? kThree[random.Below(std::size(kThree))] | d | n | m : kTwo[random.Below(std::size(kTwo))] | d | m;
}

std::string OneProgram(Machine& machine, prop::Random& random) {
    std::vector<std::uint32_t> with, without;
    for (std::uint32_t i = 2 + random.Below(8); i > 0; --i) {
        if (random.Chance(35)) {
            // svc, ldr r5, [r4], str r5, [r4]: r4 and r5 are nobody's.
            static constexpr std::uint32_t kCalls[] = {0xEF000001, 0xE5945000, 0xE5845000};
            with.push_back(kCalls[random.Below(3)]);
            without.push_back(kNop);
        } else {
            const std::uint32_t word = Float(random);
            with.push_back(word);
            without.push_back(word);
        }
    }
    with.push_back(0xEF000000u | kEndSvc);
    without.push_back(0xEF000000u | kEndSvc);
    std::array<std::uint32_t, 64> ext;
    for (auto& word : ext) {
        const std::uint32_t any = random.Word();
        const std::uint32_t exponent = 120 + random.Below(24);
        word = random.Chance(40) ? any : (any & 0x807FFFFFu) | exponent << 23;
    }
    const std::uint32_t mode = random.Below(4) << 22 | random.Below(4) << 24;

    const Machine::End want = machine.Run(without, ext, mode);
    const Machine::End got = machine.Run(with, ext, mode);
    if (want == got && !machine.env.failed) {
        return {};
    }
    char line[128];
    std::snprintf(line, sizeof line, "%s differ, fpscr %08x at the end, %08x without the calls, %08x at the start:",
                  got.ext == want.ext ? "flags" : "registers", got.fpscr, want.fpscr, mode);
    std::string text = line;
    for (const std::uint32_t word : with) {
        std::snprintf(line, sizeof line, " %08x", word);
        text += line;
    }
    machine.env.failed = false;
    return text;
}

}  // namespace

int main() {
    for (const bool count_cycles : {true, false}) {
        for (const bool guest_neon : {false, true}) {
            Machine machine(count_cycles, guest_neon);
            const std::string name = std::string("a host call keeps the float state, cycle counting ") +
                                     (count_cycles ? "on" : "off") + (guest_neon ? ", NEON under the guest's FPSCR" : "");
            prop::Check(name.c_str(), 2000, [&](prop::Random& random) { return OneProgram(machine, random); });
        }
    }
    return prop::Finish();
}
