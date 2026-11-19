// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// tb32-exclusive-aba: guest LDREX/STREX across threads, run through Dynarmic's
// arm64 backend (the x64 one in the host build, tools/host) with one shared
// ExclusiveMonitor and the STREX callback A32Machine uses (an atomic
// compare-exchange of the guest word).
//
// The stack test is a lock-free free list with no ABA tag, the shape of Unity's
// block allocator: pop is `ldrex head; ldr next,[head]; strex next`, push is
// `ldrex head; str head,[node]; strex node`. On hardware it is safe because a
// STREX fails after any store to the reserved word, even one that put the same
// value back. A monitor that only compares values lets thread A's STREX succeed
// after B popped X and Y and pushed X again: head becomes Y, which B still
// owns. Each node carries an owner word: a pop that finds it set has been
// handed a node someone else holds, and that is counted as a lost update.
//
// The counter test times LDREX/STREX increments: every thread on its own word
// (the uncontended cost of one exclusive pair) and all of them on one word.
//
// Usage: tb32-exclusive-aba [threads] [iterations] [delay]
//   delay: spins between reading next and the STREX, which widens the window
//   a real allocator has between those two (default 8).
// Exit status 1 when the stack lost an update or stopped making progress.
// Static, so qemu-aarch64 runs it on an x86 build host.

#include <sys/mman.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <optional>
#include <thread>
#include <vector>

#include "dynarmic/interface/A32/a32.h"
#include "dynarmic/interface/A32/config.h"
#include "dynarmic/interface/exclusive_monitor.h"

#if defined(__SANITIZE_THREAD__)
#define ARMBAT_GUEST_MEMORY_ACCESS __attribute__((no_sanitize("thread")))
#else
#define ARMBAT_GUEST_MEMORY_ACCESS
#endif

namespace {

constexpr std::uint32_t kCodeAddr = 0x00010000;
constexpr std::uint32_t kCodeSize = 0x1000;
constexpr std::uint32_t kDataAddr = 0x00020000;
constexpr std::uint32_t kDataSize = 0x10000;
constexpr std::uint32_t kHeadAddr = kDataAddr;            // the list head
constexpr std::uint32_t kNodeAddr = kDataAddr + 0x1000;   // nodes: {next, owner}
constexpr std::uint32_t kNodeStride = 16;
constexpr std::uint32_t kCounterAddr = kDataAddr + 0x8000;  // one word per 64 bytes
constexpr std::uint32_t kStackEntry = kCodeAddr + 0x00;
constexpr std::uint32_t kCountEntry = kCodeAddr + 0x94;

// ARM code, assembled with the NDK's clang (armv7a) and linked at kCodeAddr.
// stack_loop (r0 &head, r1 rounds, r2 owner tag, r10 delay; r11 counts pops
// that found a node already owned):
//   1: bl pop; mov r8,r3; bl pop; mov r4,r8; bl push; mov r4,r3; bl push
//      subs r1,r1,#1; bne 1b; svc #0
//   pop:  1: ldrex r3,[r0]; cmp r3,#0; beq 3f; ldr r4,[r3]; mov r9,r10
//         2: subs r9,r9,#1; bpl 2b; strex r5,r4,[r0]; cmp r5,#0; bne 1b
//         dmb ish; ldr r6,[r3,#4]; cmp r6,#0; addne r11,r11,#1
//         str r2,[r3,#4]; bx lr
//         3: clrex; b 1b
//   push: mov r6,#0; str r6,[r4,#4]; dmb ish
//         1: ldrex r5,[r0]; str r5,[r4]; strex r6,r4,[r0]; cmp r6,#0; bne 1b
//         bx lr
// count_loop (r0 &counter, r1 increments):
//   1: ldrex r3,[r0]; add r3,r3,#1; strex r5,r3,[r0]; cmp r5,#0; bne 1b
//      subs r1,r1,#1; bne 1b; svc #0
constexpr std::uint32_t kCode[] = {
    0xeb000008, 0xe1a08003, 0xeb000006, 0xe1a04008, 0xeb000016, 0xe1a04003,
    0xeb000014, 0xe2511001, 0x1afffff6, 0xef000000, 0xe1903f9f, 0xe3530000,
    0x0a00000c, 0xe5934000, 0xe1a0900a, 0xe2599001, 0x5afffffd, 0xe1805f94,
    0xe3550000, 0x1afffff5, 0xf57ff05b, 0xe5936004, 0xe3560000, 0x128bb001,
    0xe5832004, 0xe12fff1e, 0xf57ff01f, 0xeaffffed, 0xe3a06000, 0xe5846004,
    0xf57ff05b, 0xe1905f9f, 0xe5845000, 0xe1806f94, 0xe3560000, 0x1afffffa,
    0xe12fff1e, 0xe1903f9f, 0xe2833001, 0xe1805f93, 0xe3550000, 0x1afffffa,
    0xe2511001, 0x1afffff8, 0xef000000,
};
static_assert(sizeof(kCode) == 0xb4);

class Env final : public Dynarmic::A32::UserCallbacks {
public:
    explicit Env(std::uint8_t* base) : base_(base) {}

    Dynarmic::A32::Jit* jit = nullptr;
    bool failed = false;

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

    // STREX as A32Machine::WriteExclusive does it.
    bool MemoryWriteExclusive8(std::uint32_t a, std::uint8_t v, std::uint8_t e) override { return WriteExclusive(a, v, e); }
    bool MemoryWriteExclusive16(std::uint32_t a, std::uint16_t v, std::uint16_t e) override { return WriteExclusive(a, v, e); }
    bool MemoryWriteExclusive32(std::uint32_t a, std::uint32_t v, std::uint32_t e) override { return WriteExclusive(a, v, e); }
    bool MemoryWriteExclusive64(std::uint32_t a, std::uint64_t v, std::uint64_t e) override { return WriteExclusive(a, v, e); }

    void InterpreterFallback(std::uint32_t, std::size_t) override { Fail(); }
    void CallSVC(std::uint32_t) override { jit->HaltExecution(); }
    void ExceptionRaised(std::uint32_t, Dynarmic::A32::Exception e) override {
        using E = Dynarmic::A32::Exception;
        if (e != E::Yield && e != E::SendEvent && e != E::SendEventLocal) {
            Fail();
        }
    }
    void AddTicks(std::uint64_t) override {}
    std::uint64_t GetTicksRemaining() override { return 0; }

private:
    static bool InRange(std::uint32_t a, std::size_t n) {
        return a >= kDataAddr && a + n <= kDataAddr + kDataSize;
    }

    // Uninstrumented under ThreadSanitizer, as in A32Machine: the guest's own
    // races on its memory are the test's subject, not host bugs.
    template <typename T>
    ARMBAT_GUEST_MEMORY_ACCESS T Read(std::uint32_t a) {
        if (!InRange(a, sizeof(T))) {
            Fail();
            return 0;
        }
        T value;
        std::memcpy(&value, base_ + a, sizeof(T));
        return value;
    }

    template <typename T>
    ARMBAT_GUEST_MEMORY_ACCESS void Write(std::uint32_t a, T value) {
        if (!InRange(a, sizeof(T))) {
            Fail();
            return;
        }
        std::memcpy(base_ + a, &value, sizeof(T));
    }

    template <typename T>
    bool WriteExclusive(std::uint32_t a, T value, T expected) {
        if (!InRange(a, sizeof(T))) {
            Fail();
            return false;
        }
        T* const cell = reinterpret_cast<T*>(base_ + a);
        return __atomic_compare_exchange_n(cell, &expected, value, false, __ATOMIC_SEQ_CST,
                                           __ATOMIC_SEQ_CST);
    }

    void Fail() {
        failed = true;
        jit->HaltExecution(Dynarmic::HaltReason::UserDefined2);
    }

    std::uint8_t* base_;
};

struct Result {
    std::uint32_t r11 = 0;
    bool failed = false;
    bool finished = false;
};

// Runs `entry` on `threads` guest threads, each with its own Jit and monitor
// slot; regs(i) gives thread i's r0-r15. Stops them all after `limit`.
template <typename Regs>
std::vector<Result> RunThreads(std::uint8_t* base, unsigned threads, std::uint32_t entry,
                               Regs regs, std::chrono::seconds limit, double* ms) {
    Dynarmic::ExclusiveMonitor monitor(threads);
    std::vector<Result> results(threads);
    std::vector<std::atomic<Dynarmic::A32::Jit*>> jits(threads);
    std::atomic<unsigned> ready{0};
    std::atomic<bool> go{false};
    std::atomic<unsigned> done{0};
    std::vector<std::thread> pool;
    for (unsigned i = 0; i < threads; ++i) {
        pool.emplace_back([&, i] {
            Env env(base);
            // The A32Machine settings (runtime/src/cpu/a32_machine.cpp).
            Dynarmic::A32::UserConfig config{};
            config.callbacks = &env;
            config.global_monitor = &monitor;
            config.processor_id = i;
            config.arch_version = Dynarmic::A32::ArchVersion::v7;
            config.always_little_endian = true;
            // A32Machine's nested-call size: the x64 backend (the host build)
            // keeps 2 MiB of the cache for constants and empties the whole
            // cache before every compile once less than 1 MiB is left, so 4 MiB
            // recompiled the loop on every pass.
            config.code_cache_size = 16 * 1024 * 1024;
            config.check_halt_on_memory_access = true;
            config.enable_cycle_counting = false;  // runs until the SVC or the watchdog
            config.fastmem_pointer = reinterpret_cast<std::uintptr_t>(base);
            Dynarmic::A32::Jit jit(config);
            env.jit = &jit;
            const auto start = regs(i);
            std::copy(start.begin(), start.end(), jit.Regs().begin());
            jit.Regs()[15] = entry;
            jit.SetCpsr(0x10);
            jits[i].store(&jit);
            ready.fetch_add(1);
            while (!go.load()) {
                std::this_thread::yield();
            }
            const Dynarmic::HaltReason why = jit.Run();
            results[i].r11 = jit.Regs()[11];
            results[i].failed = env.failed;
            results[i].finished = !Dynarmic::Has(why, Dynarmic::HaltReason::UserDefined3);
            done.fetch_add(1);
            // The watchdog may still reach for this Jit; it lives until all are done.
            while (done.load() < threads) {
                std::this_thread::yield();
            }
            jits[i].store(nullptr);
        });
    }
    while (ready.load() < threads) {
        std::this_thread::yield();
    }
    const auto t0 = std::chrono::steady_clock::now();
    go.store(true);
    const auto deadline = t0 + limit;
    bool timed_out = false;
    while (done.load() < threads) {
        if (std::chrono::steady_clock::now() > deadline) {
            for (auto& jit : jits) {
                if (Dynarmic::A32::Jit* const j = jit.load()) {
                    j->HaltExecution(Dynarmic::HaltReason::UserDefined3);
                }
            }
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    while (done.load() < threads) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    *ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    for (auto& thread : pool) {
        thread.join();
    }
    if (timed_out) {
        for (Result& result : results) {
            result.finished = false;
        }
    }
    return results;
}

std::uint32_t Word(const std::uint8_t* base, std::uint32_t address) {
    std::uint32_t value;
    std::memcpy(&value, base + address, 4);
    return value;
}

}  // namespace

int main(int argc, char** argv) {
    const unsigned threads = argc > 1 ? static_cast<unsigned>(std::atoi(argv[1])) : 8;
    const std::uint32_t rounds = argc > 2 ? static_cast<std::uint32_t>(std::atoi(argv[2])) : 100000;
    const std::uint32_t delay = argc > 3 ? static_cast<std::uint32_t>(std::atoi(argv[3])) : 8;
    if (threads < 2 || threads > 64 || rounds == 0) {
        std::fprintf(stderr, "usage: %s [threads 2-64] [rounds] [delay]\n", argv[0]);
        return 2;
    }

    void* space = ::mmap(nullptr, 1ull << 32, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE,
                         -1, 0);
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
    std::memcpy(base + kCodeAddr, kCode, sizeof(kCode));

    // The stack: two nodes per thread, so a thread holding two never starves
    // the others, and few enough that the head comes back to the same node often.
    const std::uint32_t nodes = 2 * threads;
    for (std::uint32_t n = 0; n < nodes; ++n) {
        const std::uint32_t node = kNodeAddr + n * kNodeStride;
        const std::uint32_t next = n + 1 < nodes ? node + kNodeStride : 0;
        std::memcpy(base + node, &next, 4);
        std::memset(base + node + 4, 0, 4);
    }
    std::memcpy(base + kHeadAddr, &kNodeAddr, 4);

    double ms = 0;
    auto stack = RunThreads(
        base, threads, kStackEntry,
        [&](unsigned i) {
            std::array<std::uint32_t, 16> r{};
            r[0] = kHeadAddr;
            r[1] = rounds;
            r[2] = i + 1;
            r[10] = delay;
            return r;
        },
        std::chrono::seconds(120), &ms);
    std::uint64_t lost = 0;
    bool stalled = false;
    bool faulted = false;
    for (const Result& result : stack) {
        lost += result.r11;
        stalled |= !result.finished;
        faulted |= result.failed;
    }
    // What is left must be every node once, all free.
    std::uint32_t found = 0;
    std::uint32_t held = 0;
    std::vector<bool> seen(nodes, false);
    bool broken = false;
    for (std::uint32_t at = Word(base, kHeadAddr); at != 0 && found <= nodes; at = Word(base, at)) {
        const std::uint32_t index = (at - kNodeAddr) / kNodeStride;
        if (at < kNodeAddr || index >= nodes || (at - kNodeAddr) % kNodeStride != 0 || seen[index]) {
            broken = true;
            break;
        }
        seen[index] = true;
        held += Word(base, at + 4) != 0 ? 1 : 0;
        ++found;
    }
    const bool stack_ok = lost == 0 && !stalled && !faulted && !broken && found == nodes && held == 0;
    std::printf("stack: %u threads x %u rounds, delay %u: lost updates %llu, nodes left %u/%u%s%s%s, "
                "%.0f ms -> %s\n",
                threads, rounds, delay, static_cast<unsigned long long>(lost), found, nodes,
                broken ? ", list broken" : "", stalled ? ", stalled" : "",
                faulted ? ", faulted" : "", ms, stack_ok ? "PASS" : "FAIL");

    // Exclusive increments: every thread on its own word, then all on one.
    const std::uint32_t increments = rounds * 4;
    bool count_ok = true;
    for (const bool shared : {false, true}) {
        std::memset(base + kCounterAddr, 0, 64 * threads);
        auto counted = RunThreads(
            base, threads, kCountEntry,
            [&](unsigned i) {
                std::array<std::uint32_t, 16> r{};
                r[0] = kCounterAddr + (shared ? 0 : 64 * i);
                r[1] = increments;
                return r;
            },
            std::chrono::seconds(120), &ms);
        std::uint64_t total = 0;
        for (unsigned i = 0; i < (shared ? 1u : threads); ++i) {
            total += Word(base, kCounterAddr + 64 * i);
        }
        bool finished = true;
        for (const Result& result : counted) {
            finished &= result.finished && !result.failed;
        }
        const std::uint64_t want = static_cast<std::uint64_t>(increments) * threads;
        const bool ok = finished && total == want;
        count_ok &= ok;
        std::printf("counter (%s): %u threads x %u ldrex/strex adds = %llu (want %llu), %.0f ms, "
                    "%.1f ns per add per thread -> %s\n",
                    shared ? "one shared word" : "a word each", threads, increments,
                    static_cast<unsigned long long>(total), static_cast<unsigned long long>(want), ms,
                    ms * 1e6 / increments, ok ? "PASS" : "FAIL");
    }
    return stack_ok && count_ok ? 0 : 1;
}
