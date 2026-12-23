// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// The kernel_* property tests' guest: a few ARM instructions that make one
// system call with the registers a test picks, as a guest program would.
//
// The reference is the kernel of the machine the test runs on. An x86-64 kernel
// also serves 32-bit programs, whose structures of 4-byte words are the ones a
// 32-bit ARM program uses (iovec, msghdr, cmsghdr, timespec, flock, ...), so
// `Kernel32` asks it the same question. Its memory lies at the same addresses as
// the guest's: a pointer inside a structure is right on both sides, and the
// whole memory can be compared after a call.
#pragma once

#include <cerrno>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "armbat/a32_machine.h"
#include "armbat/guest_arena.h"
#include "armbat/guest_kernel.h"
#include "property.h"

namespace kernel_guest {

// The memory both sides have: 64 KiB, a page that is not there, 16 KiB more.
constexpr std::uint32_t kData = 0x20000000;
constexpr std::uint32_t kDataSize = 0x10000;
constexpr std::uint32_t kHole = kData + kDataSize;
constexpr std::uint32_t kAfter = kHole + 0x1000;
constexpr std::uint32_t kAfterSize = 0x4000;

// What the running case did so far: printed when the container itself crashes,
// which no return value can tell.
inline std::string g_story;

struct CrashReport {
    CrashReport() {
        struct sigaction action {};
        action.sa_handler = [](int signal) {
            std::printf("FAIL the container crashed (signal %d) in:%s\n", signal, g_story.c_str());
            std::fflush(stdout);
            ::_exit(1);
        };
        ::sigaction(SIGSEGV, &action, nullptr);
        ::sigaction(SIGBUS, &action, nullptr);
    }
};

// CrashReport comes first: the JIT's own handler passes on what is not its.
class Guest : CrashReport {
public:
    Guest() : machine_(arena_), kernel_(std::make_unique<armbat::GuestKernel>(machine_, arena_)) {
        constexpr std::uint32_t kTrap = 0x00F00000;
        constexpr std::uint32_t kStack = 0x00800000;
        constexpr std::uint32_t kStackSize = 0x10000;
        constexpr std::uint32_t kHalt = 0xEFFFFFFFu;  // svc #0xFFFFFF
        // r0 points at r0 to r5 and the call's number.
        constexpr std::uint32_t kCallCode[] = {
            0xE92D40F0,  // push {r4-r7, lr}
            0xE1A0C000,  // mov ip, r0
            0xE59C7018,  // ldr r7, [ip, #24]
            0xE89C003F,  // ldm ip, {r0-r5}
            0xEF000000,  // svc #0
            0xE8BD80F0,  // pop {r4-r7, pc}
        };
        if (!arena_.Ok() || !arena_.Map(kTrap, 0x1000) || !arena_.Map(kStack, kStackSize) ||
            !arena_.Map(kCode, 0x1000) || !arena_.Map(kData, kDataSize) ||
            !arena_.Map(kAfter, kAfterSize)) {
            std::printf("FAIL the guest has no memory\n");
            std::exit(1);
        }
        std::memcpy(arena_.Ptr(kTrap), &kHalt, sizeof(kHalt));
        std::memcpy(arena_.Ptr(kCode), kCallCode, sizeof(kCallCode));
        machine_.SetSp(kStack + kStackSize - 64);
        machine_.SetReturnTrap(kTrap);
        std::string error;
        kernel_->Prepare(&error);
    }

    // The answer in r0 of ARM system call `number`.
    std::int32_t Call(std::uint32_t number, std::initializer_list<std::uint32_t> args) {
        std::uint32_t block[7] = {};
        std::size_t used = 0;
        for (const std::uint32_t value : args) {
            block[used++] = value;
        }
        // Registers past the call's own hold whatever the program left there.
        for (; used < 6; ++used) {
            block[used] = 0xDEAD0001u + static_cast<std::uint32_t>(used);
        }
        block[6] = number;
        std::memcpy(arena_.Ptr(kCode + kBlock), block, sizeof(block));
        return static_cast<std::int32_t>(machine_.CallFunction(kCode, {kCode + kBlock}));
    }

    void* At(std::uint32_t address) { return arena_.Ptr(address); }
    armbat::GuestKernel& Kernel() { return *kernel_; }
    armbat::GuestArena& Arena() { return arena_; }
    armbat::A32Machine& Machine() { return machine_; }

private:
    static constexpr std::uint32_t kCode = 0x00100000;
    static constexpr std::uint32_t kBlock = 0x800;

    armbat::GuestArena arena_;
    armbat::A32Machine machine_;
    std::unique_ptr<armbat::GuestKernel> kernel_;
};

// The machine's own kernel through its interface for 32-bit programs, with x86
// call numbers. Build with TB32_NO_KERNEL32 to be a machine that has none.
#if defined(__x86_64__) && !defined(TB32_NO_KERNEL32)
#define TB32_HAS_KERNEL32 1
#else
#define TB32_HAS_KERNEL32 0
#endif

class Kernel32 {
public:
    Kernel32() {
        if (!Attach()) {
            Anywhere();
        }
    }

    // False on another machine, or a kernel without it: such a property has no
    // reference there and says so.
    bool Ready() const { return ready_; }

    std::int32_t Call(std::uint32_t number, std::initializer_list<std::uint32_t> args) {
        std::uint32_t a[6] = {};
        std::size_t used = 0;
        for (const std::uint32_t value : args) {
            a[used++] = value;
        }
        std::int32_t result = -ENOSYS;
#if TB32_HAS_KERNEL32
        register std::uint64_t base __asm__("r12") = a[5];
        __asm__ volatile(
            "xchgq %%rbp, %%r12\n\t"
            "int $0x80\n\t"
            "xchgq %%rbp, %%r12"
            : "=a"(result), "+r"(base)
            : "a"(number), "b"(a[0]), "c"(a[1]), "d"(a[2]), "S"(a[3]), "D"(a[4])
            : "memory", "cc", "r8", "r9", "r10", "r11");
#else
        static_cast<void>(number);
#endif
        return result;
    }

    void* At(std::uint32_t address) { return reinterpret_cast<void*>(shift_ + address); }

private:
    // The memory at the guest's own addresses, and a kernel that answers.
    bool Attach() {
#if TB32_HAS_KERNEL32
        for (const auto& [start, size] : {std::pair{kData, kDataSize}, std::pair{kAfter, kAfterSize}}) {
            void* const want = reinterpret_cast<void*>(static_cast<std::uintptr_t>(start));
            if (::mmap(want, size, PROT_READ | PROT_WRITE,
                       MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0) != want) {
                return false;
            }
        }
        // A kernel built without it kills the caller, so a child asks first.
        const pid_t child = ::fork();
        if (child == 0) {
            ::_exit(Call(20 /* getpid */, {}) == ::getpid() ? 0 : 1);
        }
        int status = 1;
        ready_ = child > 0 && ::waitpid(child, &status, 0) == child && status == 0;
        return true;
#else
        return false;
#endif
    }

    // Both::Fill and Both::Put write this side too, in the properties that ask
    // no reference: without a kernel its memory lies wherever there is room.
    void Anywhere() {
        void* const memory = ::mmap(nullptr, kAfter + kAfterSize - kData, PROT_READ | PROT_WRITE,
                                    MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (memory == MAP_FAILED) {
            std::printf("FAIL the reference has no memory\n");
            std::exit(1);
        }
        shift_ = reinterpret_cast<std::uintptr_t>(memory) - kData;
    }

    std::uintptr_t shift_ = 0;
    bool ready_ = false;
};

// Both sides with the same bytes in memory.
struct Both {
    Guest guest;
    Kernel32 host;

    void Fill(prop::Random& random) {
        for (const auto& [start, size] : {std::pair{kData, kDataSize}, std::pair{kAfter, kAfterSize}}) {
            auto* const words = static_cast<std::uint64_t*>(host.At(start));
            for (std::uint32_t i = 0; i < size / 8; ++i) {
                words[i] = random.Next();
            }
            std::memcpy(guest.At(start), words, size);
        }
    }
    void Put(std::uint32_t address, const void* bytes, std::size_t size) {
        if (size != 0) {
            std::memcpy(host.At(address), bytes, size);
            std::memcpy(guest.At(address), bytes, size);
        }
    }
    void Word(std::uint32_t address, std::uint32_t value) { Put(address, &value, sizeof(value)); }
    // The same question to both: the guest by ARM number `arm`, the kernel by x86 number `x86`.
    std::pair<std::int32_t, std::int32_t> Ask(std::uint32_t arm, std::uint32_t x86,
                                              std::initializer_list<std::uint32_t> args) {
        const std::int32_t ours = guest.Call(arm, args);
        return {ours, host.Call(x86, args)};
    }
    // The first address where the two memories differ, or 0.
    std::uint32_t Differs() {
        for (const auto& [start, size] : {std::pair{kData, kDataSize}, std::pair{kAfter, kAfterSize}}) {
            const auto* const ours = static_cast<const std::uint8_t*>(guest.At(start));
            const auto* const theirs = static_cast<const std::uint8_t*>(host.At(start));
            if (std::memcmp(ours, theirs, size) == 0) {
                continue;
            }
            for (std::uint32_t i = 0; i < size; ++i) {
                if (ours[i] != theirs[i]) {
                    return start + i;
                }
            }
        }
        return 0;
    }
};

inline std::string Text(const char* format, auto... values) {
    char text[512];
    std::snprintf(text, sizeof(text), format, values...);
    return text;
}

}  // namespace kernel_guest
