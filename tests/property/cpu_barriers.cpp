// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// The ARMv6 barriers (MCR p15, 0, Rt, c7, ...) give the host code of DMB and
// DSB, in ARM (0051) and Thumb (0062); every other MCR reaches the coprocessor
// with its own fields, and an undefined word whose condition fails does nothing
// (0070).
#include "property.h"

#include <sys/mman.h>
#include <unistd.h>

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
#include "dynarmic/interface/A32/coprocessor.h"

namespace {

using Dynarmic::A32::CoprocReg;

// Notes which MCR the translator handed over.
class Notebook final : public Dynarmic::A32::Coprocessor {
public:
    std::string seen;

    std::optional<Callback> CompileInternalOperation(bool, unsigned, CoprocReg, CoprocReg, CoprocReg, unsigned) override {
        return std::nullopt;
    }
    CallbackOrAccessOneWord CompileSendOneWord(bool two, unsigned opc1, CoprocReg CRn, CoprocReg CRm, unsigned opc2) override {
        seen += Name(two, opc1, static_cast<unsigned>(CRn), static_cast<unsigned>(CRm), opc2);
        return &word_;
    }
    CallbackOrAccessTwoWords CompileSendTwoWords(bool, unsigned, CoprocReg) override { return {}; }
    CallbackOrAccessOneWord CompileGetOneWord(bool, unsigned, CoprocReg, CoprocReg, unsigned) override { return {}; }
    CallbackOrAccessTwoWords CompileGetTwoWords(bool, unsigned, CoprocReg) override { return {}; }
    std::optional<Callback> CompileLoadWords(bool, bool, CoprocReg, std::optional<std::uint8_t>) override { return std::nullopt; }
    std::optional<Callback> CompileStoreWords(bool, bool, CoprocReg, std::optional<std::uint8_t>) override { return std::nullopt; }

    static std::string Name(bool two, unsigned opc1, unsigned n, unsigned m, unsigned opc2) {
        char text[48];
        std::snprintf(text, sizeof text, "mcr%s p15, %u, c%u, c%u, %u;", two ? "2" : "", opc1, n, m, opc2);
        return text;
    }
    std::uint32_t word() const { return word_; }

private:
    std::uint32_t word_ = 0;
};

class Env final : public Dynarmic::A32::UserCallbacks {
public:
    Dynarmic::A32::Jit* jit = nullptr;
    std::array<std::uint32_t, 4> code{};
    bool refused = false;

    std::optional<std::uint32_t> MemoryReadCode(std::uint32_t at) override { return code[at / 4 % code.size()]; }
    std::uint8_t MemoryRead8(std::uint32_t) override { return 0; }
    std::uint16_t MemoryRead16(std::uint32_t) override { return 0; }
    std::uint32_t MemoryRead32(std::uint32_t) override { return 0; }
    std::uint64_t MemoryRead64(std::uint32_t) override { return 0; }
    void MemoryWrite8(std::uint32_t, std::uint8_t) override {}
    void MemoryWrite16(std::uint32_t, std::uint16_t) override {}
    void MemoryWrite32(std::uint32_t, std::uint32_t) override {}
    void MemoryWrite64(std::uint32_t, std::uint64_t) override {}
    void InterpreterFallback(std::uint32_t, std::size_t) override { Refuse(); }
    void CallSVC(std::uint32_t) override { jit->HaltExecution(); }
    void ExceptionRaised(std::uint32_t, Dynarmic::A32::Exception) override { Refuse(); }
    void AddTicks(std::uint64_t) override {}
    std::uint64_t GetTicksRemaining() override { return 100; }

private:
    void Refuse() {
        refused = true;
        jit->HaltExecution();
    }
};

class Machine {
public:
    Machine() {
        Dynarmic::A32::UserConfig config{};
        config.callbacks = &env;
        config.arch_version = Dynarmic::A32::ArchVersion::v7;
        config.always_little_endian = true;
        config.code_cache_size = 8 * 1024 * 1024;
        config.coprocessors[15] = notebook;
        jit = std::make_unique<Dynarmic::A32::Jit>(config);
        env.jit = jit.get();
    }

    // Runs one word and an SVC, each time at a new address, so nothing is flushed.
    void Run(std::uint32_t word, bool thumb, std::uint32_t cpsr = 0) {
        env.refused = false;
        notebook->seen.clear();
        env.code = {thumb ? word >> 16 | word << 16 : word, thumb ? 0xDF00DF00u : 0xEF000000u, 0, 0};
        for (std::uint32_t r = 0; r < 15; ++r) {
            jit->Regs()[r] = 0x1000 + r;
        }
        jit->Regs()[15] = static_cast<std::uint32_t>(runs++ * sizeof env.code);
        jit->SetCpsr(cpsr | 0x10u | (thumb ? 0x20u : 0u));
        jit->Run();
        jit->ClearHalt(static_cast<Dynarmic::HaltReason>(~0u));
    }

    // The fences in all code this Jit made, in order.
    std::string Fences() const {
#ifdef __aarch64__
        return "";  // dynarmic's A32 Jit prints no code on arm64: only who gets the MCR is tested there
#else
        const int file = ::memfd_create("code", 0);
        std::fflush(stdout);
        const int out = ::dup(1);
        ::dup2(file, 1);
        jit->DumpDisassembly();
        std::fflush(stdout);
        ::dup2(out, 1);
        ::close(out);
        std::string text(static_cast<std::size_t>(::lseek(file, 0, SEEK_END)), '\0');
        const bool read = ::pread(file, text.data(), text.size(), 0) == static_cast<ssize_t>(text.size());
        ::close(file);
        std::string fences = read ? "" : "unreadable";
        for (std::size_t at = 0; at < text.size();) {
            const std::size_t end = text.find('\n', at);
            const std::string line = text.substr(at, end - at);
            for (const char* fence : {"mfence", "lfence", "sfence", "dmb", "dsb", "isb"}) {
                if (line.find(fence) != std::string::npos) {
                    fences += std::string(fence) + ' ';
                }
            }
            at = end == std::string::npos ? text.size() : end + 1;
        }
        return fences;
#endif
    }

    Env env;
    std::uint32_t runs = 0;
    std::shared_ptr<Notebook> notebook = std::make_shared<Notebook>();
    std::unique_ptr<Dynarmic::A32::Jit> jit;
};

std::string FencesOf(std::uint32_t word, bool thumb) {
    Machine machine;
    machine.Run(word, thumb);
    return machine.Fences();
}

std::string OneMcr(Machine& machine, const std::string& dmb, const std::string& dsb, prop::Random& random) {
    const bool thumb = random.Chance(50);
    const std::uint32_t t = random.Below(15);
    // Near the barriers most of the time: one field off is another register.
    const std::uint32_t opc1 = random.Chance(75) ? 0 : random.Below(8);
    const std::uint32_t n = random.Chance(75) ? 7 : random.Below(16);
    const std::uint32_t m = random.Chance(80) ? 5 + 5 * random.Below(2) : random.Below(16);
    const std::uint32_t opc2 = random.Chance(80) ? 4 + random.Below(2) : random.Below(8);
    const bool two = random.Chance(15);
    const std::uint32_t top = two ? 0xF0000000u : 0xE0000000u;
    const std::uint32_t word = top | 0x0E000F10u | opc1 << 21 | n << 16 | t << 12 | opc2 << 5 | m;
    // The manual's names: c7, c10, 5 is DMB, c7, c10, 4 is DSB, c7, c5, 4 is ISB.
    const bool is_dmb = !two && opc1 == 0 && n == 7 && m == 10 && opc2 == 5;
    const bool is_dsb = !two && opc1 == 0 && n == 7 && (m == 10 || m == 5) && opc2 == 4;

    machine.Run(word, thumb);
    const std::string name = Notebook::Name(two, opc1, n, m, opc2);
    char hex[32];
    std::snprintf(hex, sizeof hex, " (%08x, %s)", word, thumb ? "thumb" : "arm");
    if (machine.env.refused) {
        return name + hex + " is refused";
    }
    if (is_dmb || is_dsb) {
        if (!machine.notebook->seen.empty()) {
            return name + hex + " is a barrier, and went to the coprocessor";
        }
        // A Jit of its own, for its code alone, takes a while: a few are enough.
        if (random.Chance(3)) {
            const std::string fences = FencesOf(word, thumb);
            if (const std::string& want = is_dmb ? dmb : dsb; fences != want) {
                return name + hex + " makes the fences [" + fences + "], not [" + want + "]";
            }
        }
        return {};
    }
    if (machine.notebook->seen != name || machine.notebook->word() != 0x1000 + t) {
        return name + hex + " reached the coprocessor as [" + machine.notebook->seen + "]";
    }
    return {};
}

bool Passes(std::uint32_t cond, std::uint32_t cpsr) {
    const bool n = cpsr >> 31 & 1, z = cpsr >> 30 & 1, c = cpsr >> 29 & 1, v = cpsr >> 28 & 1;
    const bool table[] = {z, !z, c, !c, n, !n, v, !v, c && !z, !c || z, n == v, n != v, !z && n == v, z || n != v};
    return cond >= 14 || table[cond];
}

std::string OneUndefined(Machine& machine, prop::Random& random) {
    // Media words the manual leaves unallocated: {fixed bits, free bits}. The
    // parallel adds have no op1 0 or 4 and no op2 5 or 6, the signed multiplies
    // no op1 2 or 6. (A word of a known instruction with a field that makes it
    // undefined still traps under a false condition; the manual allows both.)
    static constexpr std::uint32_t kSpaces[][2] = {{0x06000010, 0x004FFFEF}, {0x061000B0, 0x006FFF0F}, {0x061000D0, 0x006FFF0F},
                                                   {0x07200010, 0x004FFFEF}};
    const auto& space = kSpaces[random.Below(std::size(kSpaces))];
    const std::uint32_t operands = static_cast<std::uint32_t>(random.Next());
    const std::uint32_t word = space[0] | (operands & space[1]);
    const std::uint32_t cond = random.Below(14);
    const std::uint32_t cpsr = random.Below(16) << 28;

    machine.Run(word | 0xE0000000u, false, cpsr);
    char text[96];
    if (!machine.env.refused) {
        std::snprintf(text, sizeof text, "%08x is not refused", word | 0xE0000000u);
        return text;
    }
    machine.Run(word | cond << 28, false, cpsr);
    if (machine.env.refused == Passes(cond, cpsr)) {
        return {};
    }
    std::snprintf(text, sizeof text, "%08x with flags %x: %s", word | cond << 28, cpsr >> 28,
                  machine.env.refused ? "refused, though its condition fails" : "not refused");
    return text;
}

}  // namespace

int main() {
    const std::string dmb = FencesOf(0xF57FF05B, false);
    const std::string dsb = FencesOf(0xF57FF04B, false);
    const std::string nop = FencesOf(0xE320F000, false);
#ifdef __aarch64__
    constexpr bool kShowsCode = false;  // see Fences
#else
    constexpr bool kShowsCode = true;
#endif
    if (kShowsCode && (dmb == nop || dsb == nop)) {
        std::printf("FAIL no fence seen for DMB [%s] or DSB [%s]\n", dmb.c_str(), dsb.c_str());
        return 1;
    }
    Machine machine;
    prop::Check("ARMv6 barriers are barriers, any other MCR p15 reaches the coprocessor", 3000,
                [&](prop::Random& random) { return OneMcr(machine, dmb, dsb, random); });
    prop::Check("an undefined word whose condition fails does nothing", 3000,
                [&](prop::Random& random) { return OneUndefined(machine, random); });
    return prop::Finish();
}
