// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// Which float mode a vector instruction runs in. VFP follows the FPSCR. NEON
// gives what VFP gives for each lane under the standard FPSCR value (flush,
// default NaN, nearest), and with Unsafe_IgnoreStandardFPCRValue, as games run,
// what VFP gives under the guest's own FPSCR (Dynarmic patch 0001: arm64 did
// not know the option). VFP and NEON take turns, so a mode that stays set after
// the one shows in the other (patch 0076). A mode set by VMSR counts from the
// next instruction on (patch 0064: arm64 went on in the old one).
#include "property.h"

#include <array>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "dynarmic/interface/A32/a32.h"
#include "dynarmic/interface/A32/config.h"

namespace {

constexpr std::uint32_t kStandard = 0x03000000;  // DN and FZ, round to nearest
constexpr std::uint32_t kSteps = 8;
constexpr std::uint32_t kSlot = 0x80;  // a program is at a new address each time, so nothing is flushed

class Env final : public Dynarmic::A32::UserCallbacks {
public:
    Dynarmic::A32::Jit* jit = nullptr;
    std::vector<std::uint32_t> code;

    std::optional<std::uint32_t> MemoryReadCode(std::uint32_t a) override {
        const std::uint32_t i = a % kSlot / 4;
        return i < code.size() ? code[i] : 0xEF000000u;
    }
    std::uint8_t MemoryRead8(std::uint32_t) override { return 0; }
    std::uint16_t MemoryRead16(std::uint32_t) override { return 0; }
    std::uint32_t MemoryRead32(std::uint32_t) override { return 0; }
    std::uint64_t MemoryRead64(std::uint32_t) override { return 0; }
    void MemoryWrite8(std::uint32_t, std::uint8_t) override {}
    void MemoryWrite16(std::uint32_t, std::uint16_t) override {}
    void MemoryWrite32(std::uint32_t, std::uint32_t) override {}
    void MemoryWrite64(std::uint32_t, std::uint64_t) override {}
    void InterpreterFallback(std::uint32_t, std::size_t) override { jit->HaltExecution(); }
    void CallSVC(std::uint32_t) override { jit->HaltExecution(); }
    void ExceptionRaised(std::uint32_t, Dynarmic::A32::Exception) override { jit->HaltExecution(); }
    void AddTicks(std::uint64_t) override {}
    std::uint64_t GetTicksRemaining() override { return 1000; }
};

struct Machine {
    explicit Machine(bool guest_mode) {
        Dynarmic::A32::UserConfig config{};
        config.callbacks = &env;
        config.arch_version = Dynarmic::A32::ArchVersion::v7;
        config.code_cache_size = 16 * 1024 * 1024;
        if (guest_mode) {
            config.unsafe_optimizations = true;
            config.optimizations |= Dynarmic::OptimizationFlag::Unsafe_IgnoreStandardFPCRValue;
        }
        jit = std::make_unique<Dynarmic::A32::Jit>(config);
        env.jit = jit.get();
    }

    // d8 to d15 after the program.
    std::array<std::uint32_t, 2 * kSteps> Run(std::vector<std::uint32_t> code, const std::array<std::uint32_t, 16>& in, std::uint32_t fpscr, std::uint32_t r1 = 0) {
        env.code = std::move(code);
        for (std::size_t i = 0; i < in.size(); ++i) {
            jit->ExtRegs()[i] = in[i];
        }
        jit->SetCpsr(0x10);
        jit->SetFpscr(fpscr);
        jit->Regs()[1] = r1;
        jit->Regs()[15] = kSlot * runs++;
        jit->Run();
        std::array<std::uint32_t, 2 * kSteps> out;
        for (std::size_t i = 0; i < out.size(); ++i) {
            out[i] = jit->ExtRegs()[16 + i];
        }
        return out;
    }

    Env env;
    std::uint32_t runs = 0;
    std::unique_ptr<Dynarmic::A32::Jit> jit;
};

std::uint32_t S(std::uint32_t r, unsigned high, unsigned low) { return r >> 1 << high | (r & 1) << low; }

int g_mode_matters = 0;

std::string One(Machine& machine, bool guest_mode, prop::Random& random) {
    static constexpr std::uint32_t kVfp[] = {0xEE300A00, 0xEE300A40, 0xEE200A00};   // VADD, VSUB, VMUL
    static constexpr std::uint32_t kNeon[] = {0xF2000D00, 0xF2200D00, 0xF3000D10};  // on two lanes
    std::array<std::uint32_t, 16> in;
    for (auto& word : in) {
        // Numbers around 1, whose sums and products round, and ones around the
        // smallest normal one, which flush.
        const auto bits = static_cast<std::uint32_t>(random.Next());
        const std::uint32_t exponent = random.Chance(50) ? 120 + bits % 12 : bits % 4;
        word = (bits & 0x807FFFFFu) | exponent << 23;
    }
    const std::uint32_t fpscr = static_cast<std::uint32_t>(random.Below(16)) << 22;

    std::vector<std::uint32_t> mixed, scalar;
    std::array<bool, kSteps> neon;
    for (std::uint32_t i = 0; i < kSteps; ++i) {
        const auto op = random.Below(3);
        const auto n = static_cast<std::uint32_t>(random.Below(8)), m = static_cast<std::uint32_t>(random.Below(8));
        neon[i] = random.Chance(50);
        if (neon[i]) {
            mixed.push_back(kNeon[op] | n << 16 | (8 + i) << 12 | m);
        }
        for (std::uint32_t lane = 0; lane < 2; ++lane) {
            const std::uint32_t word = kVfp[op] | S(2 * n + lane, 16, 7) | S(16 + 2 * i + lane, 12, 22) | S(2 * m + lane, 0, 5);
            scalar.push_back(word);
            if (!neon[i]) {
                mixed.push_back(word);
            }
        }
    }
    const auto under_guest = machine.Run(scalar, in, fpscr);
    const auto under_standard = machine.Run(scalar, in, kStandard);
    std::uint32_t start = fpscr;
    if (random.Chance(50)) {
        start = static_cast<std::uint32_t>(random.Below(16)) << 22;
        mixed.insert(mixed.begin(), 0xEEE11A10);  // vmsr fpscr, r1
    }
    const auto got = machine.Run(mixed, in, start, fpscr);
    g_mode_matters += under_guest != under_standard;
    for (std::uint32_t i = 0; i < got.size(); ++i) {
        const bool standard = neon[i / 2] && !guest_mode;
        const std::uint32_t want = standard ? under_standard[i] : under_guest[i];
        if (got[i] != want) {
            char text[160];
            std::snprintf(text, sizeof text, "from FPSCR %08x, r1 %08x, %s, lane %u of step %u of", start, fpscr, neon[i / 2] ? "NEON" : "VFP", i % 2, i / 2);
            std::string message = text;
            for (const std::uint32_t word : mixed) {
                std::snprintf(text, sizeof text, " %08x", word);
                message += text;
            }
            std::snprintf(text, sizeof text, ": %08x, not %08x", got[i], want);
            return message + text;
        }
    }
    return {};
}

}  // namespace

int main() {
    Machine strict(false), guest(true);
    prop::Check("a NEON lane is VFP under the standard FPSCR", 1200,
                [&](prop::Random& random) { return One(strict, false, random); });
    prop::Check("a NEON lane is VFP under the guest's FPSCR, as games run", 1200,
                [&](prop::Random& random) { return One(guest, true, random); });
    std::printf("%d programs with a result that depends on the mode\n", g_mode_matters);
    return prop::Finish();
}
