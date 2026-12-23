// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// Guest atomics of several CPUs, in every order the seed picks, against a slow
// model of the exclusive monitor: a STREX goes through when nobody stored to
// the address since its LDREX and fails after another CPU's exclusive store,
// also when the old value is back (0022, 0023), and a SWP is one step whatever
// another CPU does in its middle (0051). One host thread: the other CPU runs
// inside a memory callback, so no order depends on time.
//
// Then the same with fastmem, where the arm64 backend emits LDREX and STREX in
// place, on a page that is open, read only or closed to the guest's own
// accesses: a fault sends them to the callbacks, and nothing may be left behind.
#include "property.h"

#include <sys/mman.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "dynarmic/interface/A32/a32.h"
#include "dynarmic/interface/A32/config.h"
#include "dynarmic/interface/exclusive_monitor.h"

namespace {

constexpr std::uint32_t kCpus = 3;
constexpr std::uint32_t kData = 0x8000;
constexpr std::uint32_t kDataSize = 32;

enum Kind { kLdrex, kStrex, kSwap, kClrex, kStore, kKinds };

// r0 address, r2 r3 what to store, r4 r5 what was loaded, r6 the STREX status.
constexpr std::uint32_t kEnd = 0xEF000000;
constexpr std::uint32_t Word(Kind kind, std::uint32_t size_log) {
    constexpr std::uint32_t kLdrexWords[] = {0xE1D04F9F, 0xE1F04F9F, 0xE1904F9F, 0xE1B04F9F};
    constexpr std::uint32_t kStrexWords[] = {0xE1C06F92, 0xE1E06F92, 0xE1806F92, 0xE1A06F92};
    constexpr std::uint32_t kStoreWords[] = {0xE5C02000, 0xE1C020B0, 0xE5802000, 0xE1C020F0};
    switch (kind) {
    case kLdrex: return kLdrexWords[size_log];
    case kStrex: return kStrexWords[size_log];
    case kSwap: return size_log == 0 ? 0xE1404092u : 0xE1004092u;
    case kClrex: return 0xF57FF01F;
    default: return kStoreWords[size_log];
    }
}
constexpr std::uint32_t CodeAt(Kind kind, std::uint32_t size_log) { return 0x1000 + (kind * 4 + size_log) * 16; }

// One memory, seen twice: by the callbacks, and by fastmem.
struct Memory {
    static constexpr std::size_t kSize = 0x10000;
    std::uint8_t* bytes = nullptr;
    std::uint8_t* guest = nullptr;

    Memory() {
        const int file = static_cast<int>(::syscall(SYS_memfd_create, "cpu_exclusive", 0));
        if (file < 0 || ::ftruncate(file, kSize) != 0) {
            std::abort();
        }
        const auto map = [&] {
            void* const at = ::mmap(nullptr, kSize, PROT_READ | PROT_WRITE, MAP_SHARED, file, 0);
            if (at == MAP_FAILED) {
                std::abort();
            }
            return static_cast<std::uint8_t*>(at);
        };
        bytes = map();
        guest = map();
        ::close(file);
    }
    void Protect(int protection) { ::mprotect(guest, kSize, protection); }
};

class Env final : public Dynarmic::A32::UserCallbacks {
public:
    Memory* memory = nullptr;
    Dynarmic::A32::Jit* jit = nullptr;
    bool failed = false;
    std::function<void()> after_read;  // another CPU, once, between the load and the store

    std::uint8_t MemoryRead8(std::uint32_t at) override { return Read<std::uint8_t>(at); }
    std::uint16_t MemoryRead16(std::uint32_t at) override { return Read<std::uint16_t>(at); }
    std::uint32_t MemoryRead32(std::uint32_t at) override { return Read<std::uint32_t>(at); }
    std::uint64_t MemoryRead64(std::uint32_t at) override { return Read<std::uint64_t>(at); }
    std::optional<std::uint32_t> MemoryReadCode(std::uint32_t at) override {
        std::uint32_t word;
        std::memcpy(&word, &memory->bytes[at], 4);
        return word;
    }
    void MemoryWrite8(std::uint32_t at, std::uint8_t value) override { Write(at, value); }
    void MemoryWrite16(std::uint32_t at, std::uint16_t value) override { Write(at, value); }
    void MemoryWrite32(std::uint32_t at, std::uint32_t value) override { Write(at, value); }
    void MemoryWrite64(std::uint32_t at, std::uint64_t value) override { Write(at, value); }
    // As A32Machine: a compare and exchange of the guest's word.
    bool MemoryWriteExclusive8(std::uint32_t at, std::uint8_t value, std::uint8_t old) override { return Swap(at, value, old); }
    bool MemoryWriteExclusive16(std::uint32_t at, std::uint16_t value, std::uint16_t old) override { return Swap(at, value, old); }
    bool MemoryWriteExclusive32(std::uint32_t at, std::uint32_t value, std::uint32_t old) override { return Swap(at, value, old); }
    bool MemoryWriteExclusive64(std::uint32_t at, std::uint64_t value, std::uint64_t old) override { return Swap(at, value, old); }
    void InterpreterFallback(std::uint32_t, std::size_t) override { Fail(); }
    void CallSVC(std::uint32_t) override { jit->HaltExecution(); }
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
        T value;
        std::memcpy(&value, &memory->bytes[at], sizeof(T));
        if (after_read) {
            const auto other = std::move(after_read);
            after_read = nullptr;
            other();
        }
        return value;
    }
    template <typename T>
    void Write(std::uint32_t at, T value) {
        std::memcpy(&memory->bytes[at], &value, sizeof(T));
    }
    template <typename T>
    bool Swap(std::uint32_t at, T value, T old) {
        T now;
        std::memcpy(&now, &memory->bytes[at], sizeof(T));
        if (now != old) {
            return false;
        }
        Write(at, value);
        return true;
    }
};

struct Step {
    std::uint32_t cpu;
    Kind kind;
    std::uint32_t size_log;
    std::uint32_t at;  // offset in the data
    std::uint64_t value;
};

struct Result {
    std::uint64_t loaded;
    std::uint32_t status;
};

class Cpus {
public:
    explicit Cpus(bool use_fastmem) : fastmem(use_fastmem), monitor_(kCpus) {
        for (std::uint32_t kind = 0; kind < kKinds; ++kind) {
            for (std::uint32_t size_log = 0; size_log < 4; ++size_log) {
                const std::uint32_t code[] = {Word(static_cast<Kind>(kind), size_log), kEnd};
                std::memcpy(&memory.bytes[CodeAt(static_cast<Kind>(kind), size_log)], code, sizeof code);
            }
        }
        for (std::uint32_t i = 0; i < kCpus; ++i) {
            Dynarmic::A32::UserConfig config{};
            config.callbacks = &env_[i];
            config.processor_id = i;
            config.global_monitor = &monitor_;
            config.arch_version = Dynarmic::A32::ArchVersion::v7;
            config.always_little_endian = true;
            config.check_halt_on_memory_access = true;
            config.code_cache_size = 16 * 1024 * 1024;
            if (fastmem) {
                config.fastmem_pointer = reinterpret_cast<std::uintptr_t>(memory.guest);
                config.recompile_on_fastmem_failure = false;  // fault every time
            }
            jit_[i] = std::make_unique<Dynarmic::A32::Jit>(config);
            env_[i].jit = jit_[i].get();
            env_[i].memory = &memory;
        }
    }

    Result Do(const Step& step, const Step* in_the_middle = nullptr) {
        Dynarmic::A32::Jit& jit = *jit_[step.cpu];
        jit.Regs().fill(0);
        jit.Regs()[0] = kData + step.at;
        jit.Regs()[2] = static_cast<std::uint32_t>(step.value);
        jit.Regs()[3] = static_cast<std::uint32_t>(step.value >> 32);
        jit.Regs()[15] = CodeAt(step.kind, step.size_log);
        jit.SetCpsr(0x10);
        if (in_the_middle != nullptr) {
            env_[step.cpu].after_read = [this, in_the_middle] { middle_ = Do(*in_the_middle); };
        }
        jit.Run();
        jit.ClearHalt(static_cast<Dynarmic::HaltReason>(~0u));
        return {jit.Regs()[4] | static_cast<std::uint64_t>(jit.Regs()[5]) << 32, jit.Regs()[6]};
    }
    void Clear() {
        for (auto& jit : jit_) {
            jit->ClearExclusiveState();
        }
    }
    bool failed() const { return env_[0].failed || env_[1].failed || env_[2].failed; }
    Result middle() const { return middle_; }

    const bool fastmem;
    Memory memory;

private:
    Dynarmic::ExclusiveMonitor monitor_;
    std::array<Env, kCpus> env_;
    std::array<std::unique_ptr<Dynarmic::A32::Jit>, kCpus> jit_;
    Result middle_{};
};

// The architecture's side: who holds which address, and what became of it.
struct Model {
    enum Hold { kNone, kHeld, kMaybe, kLost };
    struct Reservation {
        Hold hold = kNone;
        std::uint32_t at = 0;
        std::uint32_t size_log = 0;
        std::uint64_t value = 0;
    };
    std::array<std::uint8_t, kDataSize> bytes{};
    std::array<Reservation, kCpus> cpus{};

    std::uint64_t Load(std::uint32_t at, std::uint32_t size_log) const {
        std::uint64_t value = 0;
        std::memcpy(&value, &bytes[at], std::size_t{1} << size_log);
        return value;
    }
    void Store(std::uint32_t cpu, std::uint32_t at, std::uint32_t size_log, std::uint64_t value, bool exclusive) {
        std::memcpy(&bytes[at], &value, std::size_t{1} << size_log);
        for (std::uint32_t other = 0; other < kCpus; ++other) {
            Reservation& r = cpus[other];
            if (r.hold == kNone || r.hold == kLost) {
                continue;
            }
            const bool overlap = r.at < at + (1u << size_log) && at < r.at + (1u << r.size_log);
            if (overlap && other != cpu && exclusive) {
                r.hold = kLost;
            } else if (r.at / 16 == at / 16) {
                // A neighbour in the granule may end it, and so may the CPU's own store.
                r.hold = kMaybe;
            }
        }
    }
    // What a STREX may answer: bit 0 = may store, bit 1 = may fail.
    std::uint32_t MayStore(const Step& step) const {
        const Reservation& r = cpus[step.cpu];
        if (r.hold == kNone || r.hold == kLost || r.at != step.at) {
            return 2;
        }
        if (r.size_log != step.size_log) {
            return 3;  // the manual leaves it open
        }
        // A plain store of another value is seen; of the same one, it need not be.
        if (Load(r.at, r.size_log) != r.value) {
            return 2;
        }
        return r.hold == kHeld ? 1 : 3;
    }
};

std::string Text(const Step& step) {
    static constexpr const char* kNames[] = {"ldrex", "strex", "swp", "clrex", "str"};
    char line[96];
    std::snprintf(line, sizeof line, " cpu%u %s%u +%u %llx;", step.cpu, kNames[step.kind], 8u << step.size_log, step.at,
                  static_cast<unsigned long long>(step.value));
    return line;
}

Step OneStep(prop::Random& random) {
    Step step{};
    step.cpu = random.Below(kCpus);
    const std::uint32_t kind = random.Below(100);
    step.kind = kind < 35 ? kLdrex : kind < 70 ? kStrex : kind < 85 ? kSwap : kind < 88 ? kClrex : kStore;
    step.size_log = random.Chance(70) ? 2 : random.Below(4);
    if (step.kind == kSwap && step.size_log != 0) {
        step.size_log = 2;
    }
    const std::uint32_t slot = random.Chance(70) ? 0 : random.Below(kDataSize >> step.size_log);
    step.at = slot << step.size_log;
    // Few values, so that an old one comes back often.
    const std::uint64_t low = random.Below(3);
    const std::uint64_t high = random.Below(2);
    step.value = low | high << 32;
    if (step.size_log < 3) {
        step.value = low;
    }
    return step;
}

// Runs the step on the model as the CPU answered it; what was wrong, or "".
std::string Follow(Model& model, const Step& step, const Result& got) {
    char line[96];
    const std::uint64_t now = step.kind == kClrex ? 0 : model.Load(step.at, step.size_log);
    switch (step.kind) {
    case kLdrex:
        model.cpus[step.cpu] = {Model::kHeld, step.at, step.size_log, now};
        break;
    case kStrex: {
        const std::uint32_t may = model.MayStore(step);
        model.cpus[step.cpu].hold = Model::kNone;
        if (got.status > 1 || !(may >> got.status & 1)) {
            std::snprintf(line, sizeof line, "strex answered %u", got.status);
            return line;
        }
        if (got.status == 0) {
            model.Store(step.cpu, step.at, step.size_log, step.value, true);
        }
        return {};
    }
    case kSwap:
        // It uses the CPU's one reservation: what was held may be gone.
        model.cpus[step.cpu].hold = Model::kNone;
        model.Store(step.cpu, step.at, step.size_log, step.value, true);
        break;
    case kClrex:
        model.cpus[step.cpu].hold = Model::kNone;
        return {};
    default:
        model.Store(step.cpu, step.at, step.size_log, step.value, false);
        return {};
    }
    if (got.loaded != now) {
        std::snprintf(line, sizeof line, "loaded %llx, not %llx", static_cast<unsigned long long>(got.loaded),
                      static_cast<unsigned long long>(now));
        return line;
    }
    return {};
}

int g_lost = 0, g_stored = 0, g_middles = 0;

std::string OneHistory(Cpus& cpus, prop::Random& random) {
    Model model;
    cpus.Clear();
    std::memset(&cpus.memory.bytes[kData], 0, kDataSize);
    std::string text;
    int protection = PROT_READ | PROT_WRITE;
    for (std::uint32_t i = 6 + random.Below(20); i > 0; --i) {
        const Step step = OneStep(random);
        Step other = OneStep(random);
        if (cpus.fastmem && random.Chance(30)) {
            const std::uint32_t kind = random.Below(3);
            protection = kind == 0 ? PROT_NONE : kind == 1 ? PROT_READ : PROT_READ | PROT_WRITE;
            cpus.memory.Protect(protection);
            text += kind == 0 ? " closed;" : kind == 1 ? " read only;" : " open;";
        }
        // The other CPU needs the load to go through a callback.
        const bool middle = step.kind == kSwap && random.Chance(60) && (!cpus.fastmem || protection == PROT_NONE);
        other.cpu = (step.cpu + 1 + other.cpu % (kCpus - 1)) % kCpus;
        if (middle && random.Chance(70)) {
            other.kind = random.Chance(50) ? kSwap : kStore;
            other.at = step.at;
            other.size_log = step.size_log;
        }
        text += Text(step);
        std::string broke;
        if (step.kind == kStrex && model.MayStore(step) == 2 && model.cpus[step.cpu].hold == Model::kLost) {
            ++g_lost;
        }
        if (!middle) {
            const Result got = cpus.Do(step);
            broke = Follow(model, step, got);
            g_stored += step.kind == kStrex && got.status == 0;
        } else {
            ++g_middles;
            text += " with inside" + Text(other);
            const Result got = cpus.Do(step, &other);
            // As if one of them came first: either order will do.
            Model first = model;
            broke = Follow(first, other, cpus.middle());
            if (broke.empty()) {
                broke = Follow(first, step, got);
            }
            const auto fits = [&](const Model& m) {
                return std::memcmp(m.bytes.data(), &cpus.memory.bytes[kData], kDataSize) == 0;
            };
            if (broke.empty() && fits(first)) {
                model = first;
            } else {
                Model second = model;
                std::string late = Follow(second, step, got);
                if (late.empty()) {
                    late = Follow(second, other, cpus.middle());
                }
                if (late.empty() && fits(second)) {
                    model = second;
                    broke.clear();
                } else if (broke.empty()) {
                    broke = "one of the two stores is lost";
                }
            }
        }
        if (broke.empty() && std::memcmp(model.bytes.data(), &cpus.memory.bytes[kData], kDataSize) != 0) {
            broke = "the memory differs";
        }
        if (broke.empty() && cpus.failed()) {
            broke = "an exception";
        }
        if (!broke.empty()) {
            return broke + " after" + text;
        }
    }
    return {};
}

}  // namespace

int main() {
    for (const bool fastmem : {false, true}) {
        Cpus cpus(fastmem);
        prop::Check(fastmem ? "exclusives and swaps of three CPUs, fastmem" : "exclusives and swaps of three CPUs", 12000,
                    [&](prop::Random& random) {
                        cpus.memory.Protect(PROT_READ | PROT_WRITE);
                        return OneHistory(cpus, random);
                    });
    }
    std::printf("%d stores through, %d after another CPU's store, %d swaps with another CPU inside\n", g_stored, g_lost,
                g_middles);
    return prop::Finish();
}
