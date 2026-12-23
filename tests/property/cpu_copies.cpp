// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// memcpy and memmove of runtime/guest/fastmem.c on the translator alone, where
// a page of the ranges can be closed. The bytes are the host's memmove's for
// every size, distance and alignment; no access leaves the two ranges; and a
// copy that runs into a closed page stops there, has changed nothing outside its
// destination, and ends right when the page is opened and it goes on, as after
// a guest's SIGSEGV handler. libc_guest compares the same functions with the
// guest libc's, in a whole guest.
#include "property.h"

#include <elf.h>
#include <sys/mman.h>
#include <unistd.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "dynarmic/interface/A32/a32.h"
#include "dynarmic/interface/A32/config.h"
#include "dynarmic/interface/exclusive_monitor.h"
#include "guest_fastmem.h"

namespace {

using Dynarmic::HaltReason;

constexpr std::uint32_t kLibrary = 0x00100000;
constexpr std::uint32_t kEnd = 0x00200000;    // an SVC to come back to
constexpr std::uint32_t kStack = 0x00210000;  // one page, below this
constexpr std::uint32_t kPage = 0x1000;
constexpr std::uint32_t kData = 0x00300000;
constexpr std::uint32_t kPages = 6;
constexpr std::uint32_t kSpan = kPages * kPage;
constexpr std::uint32_t kSpace = kData + kSpan;

struct Range {
    std::uint32_t at;
    std::uint32_t size;
    bool Holds(std::uint32_t from, std::uint32_t bytes) const { return from >= at && from + bytes <= at + size; }
};

class Env final : public Dynarmic::A32::UserCallbacks {
public:
    explicit Env(std::uint8_t* base) : base_(base) {}

    Dynarmic::A32::Jit* jit = nullptr;
    Range source{};
    Range target{};
    int closed = -1;  // a page of the data
    bool aborted = false;
    bool ended = false;
    std::string broke;

    std::optional<std::uint32_t> MemoryReadCode(std::uint32_t at) override {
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

    void InterpreterFallback(std::uint32_t, std::size_t) override { Refuse("an instruction Dynarmic does not know"); }
    void CallSVC(std::uint32_t number) override {
        if (number == 0xFFFE) {
            // The host half of a long call (fast_calls.cpp), always willing.
            auto& r = jit->Regs();
            std::memmove(base_ + r[0], base_ + r[1], r[2]);
            r[0] = 1;
            return;
        }
        ended = true;
        jit->HaltExecution(HaltReason::UserDefined1);
    }
    void ExceptionRaised(std::uint32_t, Dynarmic::A32::Exception) override { Refuse("an exception"); }
    void AddTicks(std::uint64_t) override {}
    std::uint64_t GetTicksRemaining() override { return 1000; }

private:
    void Refuse(const char* why) {
        broke = why;
        jit->HaltExecution(HaltReason::UserDefined1);
    }
    bool Fits(std::uint32_t at, std::uint32_t size, bool write) {
        if (at < kData || at >= kSpace) {
            return true;  // the library's own data, the stack
        }
        if (!target.Holds(at, size) && (write || !source.Holds(at, size))) {
            char text[80];
            std::snprintf(text, sizeof text, "a %s of %u at +%u is outside the ranges", write ? "store" : "load", size, at - kData);
            Refuse(text);
        }
        const auto page = [](std::uint32_t where) { return static_cast<int>((where - kData) / kPage); };
        if (closed >= 0 && (page(at) == closed || page(at + size - 1) == closed)) {
            aborted = true;
            jit->HaltExecution(HaltReason::MemoryAbort);
            return false;
        }
        return true;
    }
    template <typename T>
    T Read(std::uint32_t at) {
        T value{};
        if (Fits(at, sizeof(T), false)) {
            std::memcpy(&value, base_ + at, sizeof(T));
        }
        return value;
    }
    template <typename T>
    void Write(std::uint32_t at, T value) {
        if (Fits(at, sizeof(T), true)) {
            std::memcpy(base_ + at, &value, sizeof(T));
        }
    }

    std::uint8_t* base_;
};

// The library where it stands in the file: it has no relocation these need, and
// its pointers to bionic's functions stay null, so it answers all by itself.
std::uint32_t LoadLibrary(std::uint8_t* base, const char* name) {
    const auto* const file = reinterpret_cast<const std::uint8_t*>(armbat::guest_fastmem::kFastImage);
    Elf32_Ehdr head;
    std::memcpy(&head, file, sizeof head);
    std::uint32_t found = 0;
    for (std::uint32_t i = 0; i < head.e_phnum; ++i) {
        Elf32_Phdr part;
        std::memcpy(&part, file + head.e_phoff + i * sizeof part, sizeof part);
        if (part.p_type == PT_LOAD) {
            std::memcpy(base + kLibrary + part.p_vaddr, file + part.p_offset, part.p_filesz);
        }
    }
    for (std::uint32_t i = 0; i < head.e_shnum; ++i) {
        Elf32_Shdr table;
        std::memcpy(&table, file + head.e_shoff + i * sizeof table, sizeof table);
        if (table.sh_type != SHT_DYNSYM) {
            continue;
        }
        Elf32_Shdr names;
        std::memcpy(&names, file + head.e_shoff + table.sh_link * sizeof names, sizeof names);
        for (std::uint32_t at = 0; at < table.sh_size; at += sizeof(Elf32_Sym)) {
            Elf32_Sym symbol;
            std::memcpy(&symbol, file + table.sh_offset + at, sizeof symbol);
            if (std::strcmp(reinterpret_cast<const char*>(file + names.sh_offset + symbol.st_name), name) == 0) {
                found = kLibrary + symbol.st_value;
            }
        }
    }
    return found;
}

void* Map(void* at, std::size_t size, int protection, int flags, int file) {
    void* const memory = ::mmap(at, size, protection, flags, file, 0);
    if (memory == MAP_FAILED) {
        std::perror("mmap");
        std::exit(1);
    }
    return memory;
}

// All the guest has, twice: for the callbacks, and as the translated code
// reaches it, where a page can be closed.
struct Memory {
    Memory() {
        const int file = ::memfd_create("cpu_copies", MFD_CLOEXEC);
        if (file < 0 || ::ftruncate(file, kSpace) != 0) {
            std::perror("memfd_create");
            std::exit(1);
        }
        base = static_cast<std::uint8_t*>(Map(nullptr, kSpace, PROT_READ | PROT_WRITE, MAP_SHARED, file));
        direct = static_cast<std::uint8_t*>(
            Map(nullptr, std::size_t{1} << 32, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1));
        Map(direct, kSpace, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, file);
        const std::uint32_t svc = 0xEF000000;
        std::memcpy(base + kEnd, &svc, 4);
    }
    void Protect(int page, int protection) const {
        if (page >= 0 && ::mprotect(direct + kData + static_cast<std::uint32_t>(page) * kPage, kPage, protection) != 0) {
            std::perror("mprotect");
            std::exit(1);
        }
    }
    std::uint8_t* base;
    std::uint8_t* direct;
};

class Machine {
public:
    // `fastmem` 0: every access is a callback, which sees where it goes. 1: a
    // block keeps its direct accesses after a fault. 2: it gives them up.
    Machine(const Memory& memory, int fastmem) : memory_(memory), monitor_(1), env(memory.base) {
        Dynarmic::A32::UserConfig config{};
        config.callbacks = &env;
        config.global_monitor = &monitor_;
        config.arch_version = Dynarmic::A32::ArchVersion::v7;
        config.always_little_endian = true;
        config.check_halt_on_memory_access = true;
        config.code_cache_size = 16 * 1024 * 1024;
        if (fastmem != 0) {
            config.fastmem_pointer = reinterpret_cast<std::uintptr_t>(memory.direct);
            config.recompile_on_fastmem_failure = fastmem == 2;
        }
        jit_ = std::make_unique<Dynarmic::A32::Jit>(config);
        env.jit = jit_.get();
    }
    void Start(std::uint32_t function, std::uint32_t to, std::uint32_t from, std::uint32_t size) {
        env.ended = false;
        env.broke.clear();
        auto& r = jit_->Regs();
        r.fill(0xA5A5A5A5);
        r[0] = to;
        r[1] = from;
        r[2] = size;
        r[13] = kStack;
        r[14] = kEnd;
        r[15] = function;
        jit_->SetCpsr(0x10);
    }
    // To the end, or to an access of the closed page.
    void Run() {
        env.aborted = false;
        for (int i = 0; i < 100 && !env.ended && !env.aborted && env.broke.empty(); ++i) {
            jit_->Run();
            jit_->ClearHalt(static_cast<HaltReason>(~0u));
        }
    }
    void Close(int page) {
        env.closed = page;
        memory_.Protect(page, PROT_NONE);
    }
    void Open() {
        memory_.Protect(env.closed, PROT_READ | PROT_WRITE);
        env.closed = -1;
    }
    std::uint32_t Answer() const { return jit_->Regs()[0]; }

private:
    const Memory& memory_;
    Dynarmic::ExclusiveMonitor monitor_;
    std::unique_ptr<Dynarmic::A32::Jit> jit_;

public:
    Env env;
};

int g_stops = 0;

std::string OneCopy(Machine& machine, const Memory& memory, prop::Random& random) {
    static const std::uint32_t functions[2] = {LoadLibrary(memory.base, "memcpy"), LoadLibrary(memory.base, "memmove")};
    static const std::vector<std::uint32_t> kEdges = {0,   1,   3,   4,   8,   16,  32,  64,  96,   128,
                                                      192, 256, 320, 384, 512, 960, 1024, 1984, 2048};
    const bool move = random.Chance(50);
    std::uint32_t size = random.Chance(60) ? random.Pick(kEdges) + random.Below(3) : random.Below(2300);
    size -= size != 0 && random.Chance(30) ? 1 : 0;
    const std::uint32_t last = kSpan - size;
    std::uint32_t to = random.Below(last + 1);
    std::uint32_t from = random.Below(last + 1);
    if (random.Chance(40)) {
        from = std::min(last, to + random.Below(280) - std::min(to, 140u));  // less than one block away, or two
    }
    const bool closes = random.Chance(50) && size != 0;
    if (closes && random.Chance(50)) {
        // Over a page's end by a few bytes: inside one access.
        std::uint32_t& one = random.Chance(50) ? to : from;
        one = std::min(last, (1 + random.Below(kPages - 1)) * kPage - std::min(random.Below(size + 1), kPage));
    }
    const std::uint32_t stop = (random.Chance(50) ? to : from) + (size == 0 ? 0 : random.Below(size));

    std::vector<std::uint8_t> before(kSpan);
    std::uint64_t bits = 0;
    for (std::uint32_t i = 0; i < kSpan; ++i) {
        bits = i % 8 == 0 ? random.Next() : bits >> 8;
        before[i] = static_cast<std::uint8_t>(bits);
    }
    std::vector<std::uint8_t> want = before;
    std::memmove(want.data() + to, before.data() + from, size);
    std::uint8_t* const data = memory.base + kData;
    std::memcpy(data, before.data(), kSpan);

    char text[160];
    std::snprintf(text, sizeof text, "%s to +%u from +%u size %u: ", move ? "memmove" : "memcpy", to, from, size);
    machine.env.source = {kData + from, size};
    machine.env.target = {kData + to, size};
    machine.Start(functions[move ? 1 : 0], kData + to, kData + from, size);
    if (closes && size < 2048) {  // longer ones are the host's
        machine.Close(static_cast<int>(stop / kPage));
        machine.Run();
        const bool aborted = machine.env.aborted;
        const std::uint32_t page = stop / kPage;
        machine.Open();
        if (!machine.env.broke.empty()) {
            return text + machine.env.broke;
        }
        if (!aborted) {
            return std::string(text) + "went through closed page " + std::to_string(page);
        }
        ++g_stops;
        for (std::uint32_t i = 0; i < kSpan; ++i) {
            if (data[i] != before[i] && (i < to || i >= to + size || data[i] != want[i])) {
                return std::string(text) + "stopped at page " + std::to_string(page) + " with a wrong byte at +" + std::to_string(i);
            }
        }
    }
    machine.Run();
    if (!machine.env.broke.empty()) {
        return text + machine.env.broke;
    }
    if (!machine.env.ended) {
        return std::string(text) + "did not end";
    }
    if (machine.Answer() != kData + to) {
        return std::string(text) + "gave another pointer";
    }
    const auto differs = std::mismatch(want.begin(), want.end(), data).first - want.begin();
    return differs == kSpan ? "" : std::string(text) + "another byte at +" + std::to_string(differs);
}

}  // namespace

int main() {
    const Memory memory;
    Machine calls(memory, 0);
    Machine faults(memory, 1);
    Machine gives_up(memory, 2);
    prop::Check("a copy stays in its ranges", 6000, [&](prop::Random& random) { return OneCopy(calls, memory, random); });
    prop::Check("a copy the translated code does itself", 12000,
                [&](prop::Random& random) { return OneCopy(faults, memory, random); });
    prop::Check("a copy in blocks that are made again", 6000,
                [&](prop::Random& random) { return OneCopy(gives_up, memory, random); });
    std::printf("%d stops at a closed page\n", g_stops);
    return prop::Finish();
}
