// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// tb32-a32-difftest: runs A32/T32 instruction sequences through Dynarmic's
// arm64 backend, configured as runtime/src/cpu/a32_machine.cpp configures it,
// and prints the state each one leaves. tests/difftest/difftest.py feeds it
// cases and compares the results with a reference CPU (Unicorn / QEMU).
//
// Input (stdin): CaseIn records. Output (stdout): one CaseOut per record, plus
// the data window when --dump is given. Built static so qemu-aarch64 runs it
// on an x86 host.
//
// Flags:
//   --ship        Advanced SIMD float ops run under the guest FPSCR (the
//                 A32Machine default, neon_guest_fpcr = true). Default: strict.
//   --no-fastmem  memory goes through the callbacks only.
//   --dump        append the data window to every record.
//   --trace       print "case N" to stderr before each record, so a Dynarmic
//                 assert names the record that hit it.

#include <sys/mman.h>
#include <unistd.h>

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <optional>
#include <vector>

#include "dynarmic/interface/A32/a32.h"
#include "dynarmic/interface/A32/config.h"
#include "dynarmic/interface/exclusive_monitor.h"

namespace {

constexpr std::uint32_t kCodeAddr = 0x00010000;
constexpr std::uint32_t kCodeSize = 0x1000;
constexpr std::uint32_t kDataAddr = 0x00020000;
constexpr std::uint32_t kDataSize = 0x2000;
constexpr std::uint32_t kMagic = 0x31435444;  // "DTC1"

struct CaseIn {
    std::uint32_t magic;
    std::uint32_t flags;  // bit 0: Thumb
    std::uint32_t code_len;  // bytes, terminator included
    std::uint32_t code[16];
    std::uint32_t regs[16];
    std::uint32_t cpsr;
    std::uint32_t fpscr;
    std::uint32_t ext[64];
    std::uint32_t pad;  // keeps mem_seed at the offset difftest.py packs it
    std::uint64_t mem_seed;
};

enum Status : std::uint32_t {
    kReachedEnd = 0,
    kUndefined = 1,
    kUnpredictable = 2,
    kDecodeError = 3,
    kMemoryFault = 4,
    kOtherException = 5,
    kInterpreterFallback = 6,
    kStoppedElsewhere = 7,
};

struct CaseOut {
    std::uint32_t status;
    std::uint32_t pc;
    std::uint32_t regs[16];
    std::uint32_t cpsr;
    std::uint32_t fpscr;
    std::uint32_t ext[64];
    std::uint64_t mem_hash;
    std::uint32_t fault_addr;
    std::uint32_t exception;
};

std::uint64_t SplitMix(std::uint64_t& state) {
    std::uint64_t z = (state += 0x9E3779B97F4A7C15ull);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}

// FNV-1a over the data window; difftest.py computes the same.
std::uint64_t Hash(const std::uint8_t* bytes, std::size_t length) {
    std::uint64_t hash = 0xCBF29CE484222325ull;
    for (std::size_t i = 0; i < length; ++i) {
        hash = (hash ^ bytes[i]) * 0x100000001B3ull;
    }
    return hash;
}

class Env final : public Dynarmic::A32::UserCallbacks {
public:
    explicit Env(std::uint8_t* base) : base_(base) {}

    Dynarmic::A32::Jit* jit = nullptr;
    std::uint32_t status = kReachedEnd;
    std::uint32_t fault_addr = 0;
    std::uint32_t exception = 0;

    std::optional<std::uint32_t> MemoryReadCode(std::uint32_t vaddr) override {
        if (vaddr < kCodeAddr || vaddr + 4 > kCodeAddr + kCodeSize) {
            return std::nullopt;
        }
        std::uint32_t value;
        std::memcpy(&value, base_ + vaddr, 4);
        return value;
    }

    std::uint8_t MemoryRead8(std::uint32_t a) override { return Read<std::uint8_t>(a); }
    std::uint16_t MemoryRead16(std::uint32_t a) override { return Read<std::uint16_t>(a); }
    std::uint32_t MemoryRead32(std::uint32_t a) override { return Read<std::uint32_t>(a); }
    std::uint64_t MemoryRead64(std::uint32_t a) override { return Read<std::uint64_t>(a); }
    void MemoryWrite8(std::uint32_t a, std::uint8_t v) override { Write(a, v); }
    void MemoryWrite16(std::uint32_t a, std::uint16_t v) override { Write(a, v); }
    void MemoryWrite32(std::uint32_t a, std::uint32_t v) override { Write(a, v); }
    void MemoryWrite64(std::uint32_t a, std::uint64_t v) override { Write(a, v); }

    // STREX, as A32Machine does it: the monitor has checked the reservation;
    // the store happens only if memory still holds the value LDREX saw. Without
    // these the base class fails every STREX.
    bool MemoryWriteExclusive8(std::uint32_t a, std::uint8_t v, std::uint8_t e) override { return WriteExclusive(a, v, e); }
    bool MemoryWriteExclusive16(std::uint32_t a, std::uint16_t v, std::uint16_t e) override { return WriteExclusive(a, v, e); }
    bool MemoryWriteExclusive32(std::uint32_t a, std::uint32_t v, std::uint32_t e) override { return WriteExclusive(a, v, e); }
    bool MemoryWriteExclusive64(std::uint32_t a, std::uint64_t v, std::uint64_t e) override { return WriteExclusive(a, v, e); }

    void InterpreterFallback(std::uint32_t pc, std::size_t) override {
        Stop(kInterpreterFallback, pc);
    }
    void CallSVC(std::uint32_t) override {
        if (status == kReachedEnd) {
            jit->HaltExecution();
        }
    }
    void ExceptionRaised(std::uint32_t pc, Dynarmic::A32::Exception e) override {
        using E = Dynarmic::A32::Exception;
        switch (e) {
            case E::PreloadData:
            case E::PreloadDataWithIntentToWrite:
            case E::PreloadInstruction:
            case E::SendEvent:
            case E::SendEventLocal:
            case E::Yield:
                return;  // hints: no architectural effect
            case E::UndefinedInstruction: Stop(kUndefined, pc); break;
            case E::UnpredictableInstruction: Stop(kUnpredictable, pc); break;
            case E::DecodeError: Stop(kDecodeError, pc); break;
            default: Stop(kOtherException, pc); break;
        }
        exception = static_cast<std::uint32_t>(e);
    }
    // A case whose branch lands back in the code page (MOV pc, r10 with r10
    // there) would loop forever; the budget stops it, and the PC it stops at
    // makes it "stopped elsewhere", as the reference's 64-instruction cap does.
    std::uint64_t ticks_left = 0;
    void AddTicks(std::uint64_t ticks) override {
        ticks_left = ticks >= ticks_left ? 0 : ticks_left - ticks;
    }
    std::uint64_t GetTicksRemaining() override { return ticks_left; }

private:
    // The data window, and the code page too: a literal VLDR reads it, and the
    // reference maps both.
    static bool InData(std::uint32_t a, std::size_t n) {
        const auto in = [&](std::uint32_t start, std::uint32_t size) {
            return a >= start && a + n <= start + size && a + n > a;
        };
        return in(kDataAddr, kDataSize) || in(kCodeAddr, kCodeSize);
    }

    template <typename T>
    T Read(std::uint32_t a) {
        if (!InData(a, sizeof(T))) {
            Fault(a);
            return 0;
        }
        T value;
        std::memcpy(&value, base_ + a, sizeof(T));
        return value;
    }

    template <typename T>
    void Write(std::uint32_t a, T value) {
        if (!InData(a, sizeof(T))) {
            Fault(a);
            return;
        }
        std::memcpy(base_ + a, &value, sizeof(T));
    }

    template <typename T>
    bool WriteExclusive(std::uint32_t a, T value, T expected) {
        if (!InData(a, sizeof(T))) {
            Fault(a);
            return false;
        }
        T now;
        std::memcpy(&now, base_ + a, sizeof(T));
        if (now != expected) {
            return false;
        }
        std::memcpy(base_ + a, &value, sizeof(T));
        return true;
    }

    void Fault(std::uint32_t a) {
        if (status == kReachedEnd) {
            status = kMemoryFault;
            fault_addr = a;
        }
        jit->HaltExecution(Dynarmic::HaltReason::UserDefined2);
    }

    void Stop(std::uint32_t why, std::uint32_t pc) {
        if (status == kReachedEnd) {
            status = why;
            fault_addr = pc;
        }
        jit->HaltExecution(Dynarmic::HaltReason::UserDefined3);
    }

    std::uint8_t* base_;
};

}  // namespace

int main(int argc, char** argv) {
    bool ship = false;
    bool fastmem = true;
    bool dump = false;
    bool trace = false;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--ship") == 0) {
            ship = true;
        } else if (std::strcmp(argv[i], "--no-fastmem") == 0) {
            fastmem = false;
        } else if (std::strcmp(argv[i], "--dump") == 0) {
            dump = true;
        } else if (std::strcmp(argv[i], "--trace") == 0) {
            trace = true;
        } else {
            std::fprintf(stderr, "usage: %s [--ship] [--no-fastmem] [--dump] [--trace] < cases\n", argv[0]);
            return 2;
        }
    }

    void* space = ::mmap(nullptr, 1ull << 32, PROT_NONE,
                         MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (space == MAP_FAILED) {
        std::perror("mmap");
        return 1;
    }
    auto* base = static_cast<std::uint8_t*>(space);
    if (::mprotect(base + kCodeAddr, kCodeSize, PROT_READ | PROT_WRITE) != 0 ||
        ::mprotect(base + kDataAddr, kDataSize, PROT_READ | PROT_WRITE) != 0) {
        std::perror("mprotect");
        return 1;
    }

    Env env(base);
    Dynarmic::ExclusiveMonitor monitor(1);
    // The A32Machine settings (runtime/src/cpu/a32_machine.cpp AddJit).
    Dynarmic::A32::UserConfig config{};
    config.callbacks = &env;
    config.global_monitor = &monitor;
    config.processor_id = 0;
    config.arch_version = Dynarmic::A32::ArchVersion::v7;
    config.enable_cycle_counting = true;  // the per-case budget (Env::ticks_left)
    config.always_little_endian = true;
    config.code_cache_size = 16 * 1024 * 1024;
    config.check_halt_on_memory_access = true;
    if (fastmem) {
        config.fastmem_pointer = reinterpret_cast<std::uintptr_t>(base);
    }
    if (ship) {
        config.unsafe_optimizations = true;
        config.optimizations |= Dynarmic::OptimizationFlag::Unsafe_IgnoreStandardFPCRValue;
    }
    Dynarmic::A32::Jit jit(config);
    env.jit = &jit;

    std::setvbuf(stdout, nullptr, _IOFBF, 1 << 20);
    CaseIn in;
    std::size_t index = 0;
    while (std::fread(&in, sizeof(in), 1, stdin) == 1) {
        if (in.magic != kMagic || in.code_len == 0 || in.code_len > sizeof(in.code)) {
            std::fprintf(stderr, "bad record\n");
            return 1;
        }
        if (trace) {
            std::fflush(stdout);
            std::fprintf(stderr, "case %zu\n", index);
        }
        ++index;
        // The whole page: a literal load may read past the block, and an earlier
        // case may have stored there (on one CPU only, if the other refused it).
        std::memset(base + kCodeAddr, 0, kCodeSize);
        std::memcpy(base + kCodeAddr, in.code, in.code_len);
        std::uint64_t seed = in.mem_seed;
        for (std::uint32_t off = 0; off < kDataSize; off += 8) {
            const std::uint64_t word = SplitMix(seed);
            std::memcpy(base + kDataAddr + off, &word, 8);
        }
        jit.InvalidateCacheRange(kCodeAddr, kCodeSize);
        jit.ClearExclusiveState();

        const bool thumb = (in.flags & 1) != 0;
        std::copy(std::begin(in.regs), std::end(in.regs), jit.Regs().begin());
        jit.Regs()[15] = kCodeAddr;
        jit.SetCpsr((in.cpsr & 0xF80F0000u) | 0x10u | (thumb ? 0x20u : 0u));
        jit.SetFpscr(in.fpscr);
        std::copy(std::begin(in.ext), std::end(in.ext), jit.ExtRegs().begin());

        env.status = kReachedEnd;
        env.fault_addr = 0;
        env.exception = 0;
        env.ticks_left = 1000;
        jit.Run();

        CaseOut out{};
        const std::uint32_t end = kCodeAddr + in.code_len;  // just past the SVC
        out.pc = jit.Regs()[15];
        out.status = env.status;
        if (out.status == kReachedEnd && out.pc != end) {
            out.status = kStoppedElsewhere;
        }
        std::copy(jit.Regs().begin(), jit.Regs().end(), out.regs);
        out.cpsr = jit.Cpsr();
        out.fpscr = jit.Fpscr();
        std::copy(jit.ExtRegs().begin(), jit.ExtRegs().end(), out.ext);
        out.mem_hash = Hash(base + kDataAddr, kDataSize);
        out.fault_addr = env.fault_addr;
        out.exception = env.exception;
        std::fwrite(&out, sizeof(out), 1, stdout);
        if (dump) {
            std::fwrite(base + kDataAddr, kDataSize, 1, stdout);
        }
    }
    std::fflush(stdout);
    return 0;
}
