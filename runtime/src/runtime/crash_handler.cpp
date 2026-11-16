// Modified for Throwback32: a SIGBUS on an address inside the guest arena (a shared file mapping whose file shrank under it) is reported as the guest's fault, in the "guest killed by signal" form, instead of as a container crash. The fatal report names the crashing thread's own guest machine (the one running on it, cloned and attached threads included) with its tid, registers and stack words.
#include "armbat/crash_handler.h"

#include <atomic>
#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <vector>
#include <sys/syscall.h>
#include <unistd.h>
#include <ucontext.h>
#include <unwind.h>
#include <dirent.h>
#include <dlfcn.h>

#include <android/log.h>

#include "armbat/log.h"

#include "armbat/a32_machine.h"

namespace armbat {
namespace {

A32Machine* g_machine = nullptr;
thread_local A32Machine* t_machine = nullptr;
// The crashing thread's own machine: the one running guest code on this host
// thread (set for every thread that runs any, clone()d and attached ones
// included), else the one this thread registered, else the process's.
A32Machine* CurrentMachine() {
    if (A32Machine* running = CurrentGuestMachine(); running != nullptr) {
        return running;
    }
    return t_machine != nullptr ? t_machine : g_machine;
}

// The guest arena, so a fault address can be told apart from the container's.
std::atomic<std::uintptr_t> g_arena_base{0};
std::atomic<std::uint64_t> g_arena_size{0};

char* AppendText(char* out, const char* text) {
    while (*text != '\0') {
        *out++ = *text++;
    }
    return out;
}

char* AppendHex(char* out, std::uintptr_t value) {
    static const char kDigits[] = "0123456789abcdef";
    *out++ = '0';
    *out++ = 'x';
    char digits[16];
    int count = 0;
    do {
        digits[count++] = kDigits[value & 0xF];
        value >>= 4;
    } while (value != 0);
    while (count > 0) {
        *out++ = digits[--count];
    }
    return out;
}

char* AppendDec(char* out, std::uintptr_t value) {
    char digits[20];
    int count = 0;
    do {
        digits[count++] = static_cast<char>('0' + value % 10);
        value /= 10;
    } while (value != 0);
    while (count > 0) {
        *out++ = digits[--count];
    }
    return out;
}

void Handler(int signal, siginfo_t* info, void* context) {
    const auto* uc = static_cast<const ucontext_t*>(context);
    std::uintptr_t pc = 0;
#if defined(__aarch64__)
    pc = static_cast<std::uintptr_t>(uc->uc_mcontext.pc);
#endif
    const std::uintptr_t address =
        reinterpret_cast<std::uintptr_t>(info != nullptr ? info->si_addr : nullptr);
    const std::uintptr_t arena_base = g_arena_base.load(std::memory_order_relaxed);
    const std::uint64_t arena_size = g_arena_size.load(std::memory_order_relaxed);

    char buffer[3072];
    char* end = buffer;
    if (signal == SIGBUS && arena_base != 0 && address >= arena_base &&
        address - arena_base < arena_size) {
        // Every page of the arena is either anonymous memory or a guest's
        // MAP_SHARED file; only the second can raise SIGBUS, when the guest
        // shrank the file under its own mapping. A device kills the guest for
        // that touch too, wherever it happens -- here it can be inside the JIT's
        // fastmem path or an HLE memcpy, which is still the guest's access.
        end = AppendText(end, "signal: guest killed by signal 7 (SIGBUS) at guest address ");
        end = AppendHex(end, address - arena_base);
        end = AppendText(end, ": a MAP_SHARED file mapping past the end of its file (the guest "
                              "truncated the file under it); host pc=");
        end = AppendHex(end, pc);
    } else {
        end = AppendText(end, "fatal: host signal ");
        end = AppendDec(end, static_cast<std::uintptr_t>(signal));
        end = AppendText(end, " at host pc=");
        end = AppendHex(end, pc);
        end = AppendText(end, " addr=");
        end = AppendHex(end, address);
    }
    if (A32Machine* machine = CurrentMachine(); machine != nullptr) {
        end = AppendText(end, "\nguest thread tid=");
        end = AppendDec(end, static_cast<std::uintptr_t>(::syscall(SYS_gettid)));
        end = AppendText(end, "\nRegs:");
        for (std::size_t i = 0; i < 16; ++i) {
            const std::uint32_t value = machine->Reg(i);
            end = AppendText(end, " r");
            end = AppendDec(end, i);
            end = AppendText(end, "=");
            end = AppendHex(end, value);
        }
        const std::uint32_t guest_pc = machine->Reg(15);
        std::uint32_t instruction = 0;
        if (machine->ReadGuestWord(guest_pc, &instruction)) {
            end = AppendText(end, "\nguest insn at ");
            end = AppendHex(end, guest_pc);
            end = AppendText(end, " = ");
            end = AppendHex(end, instruction);
            std::uint32_t second = 0;
            if (machine->ReadGuestWord(guest_pc + 4, &second)) {
                *end++ = ' ';
                end = AppendHex(end, second);
            }
        }
        // This thread's stack words (return addresses among them): the frame
        // walk that names them allocates and locks, which a fatal signal
        // handler must not, so the words go out raw. 16 rows of 8.
        const std::uint32_t sp = machine->Reg(13);
        for (std::uint32_t row = 0; row < 16; ++row) {
            std::uint32_t words[8];
            bool ok = true;
            for (std::uint32_t word = 0; word < 8 && ok; ++word) {
                ok = machine->ReadGuestWord(sp + row * 32 + word * 4, &words[word]);
            }
            if (!ok) {
                break;
            }
            end = AppendText(end, "\nguest stack +");
            end = AppendHex(end, row * 32);
            end = AppendText(end, ":");
            for (std::uint32_t value : words) {
                *end++ = ' ';
                end = AppendHex(end, value);
            }
        }
    }
    *end = '\0';

    (void)!::write(2, buffer, static_cast<std::size_t>(end - buffer));
    armbat::LogPanic(buffer);

    // The report is out; let the default action kill the process the way the
    // platform expects, so a tombstone is still produced.
    ::signal(signal, SIG_DFL);
    ::raise(signal);
}

}  // namespace


namespace {

// SIGUSR1 belongs to the runtime (it forces a GC), so the dump uses a
// real-time signal the platform leaves alone.
const int kDumpSignal = SIGRTMIN + 6;

struct BacktraceState {
    int depth = 0;
};

_Unwind_Reason_Code CollectFrame(_Unwind_Context* context, void* argument) {
    auto* state = static_cast<BacktraceState*>(argument);
    if (state->depth >= 24) {
        return _URC_END_OF_STACK;
    }
    const std::uintptr_t pc = static_cast<std::uintptr_t>(_Unwind_GetIP(context));
    Dl_info info{};
    if (pc != 0 && ::dladdr(reinterpret_cast<void*>(pc), &info) != 0 && info.dli_sname != nullptr) {
        ARMBAT_LOG_INFO("Armbat", "  #%02d %s+0x%lx (%s)", state->depth,
                            info.dli_fname != nullptr ? info.dli_fname : "?", 
                            static_cast<unsigned long>(pc - reinterpret_cast<std::uintptr_t>(info.dli_fbase)),
                            info.dli_sname);
    } else if (pc != 0) {
        ARMBAT_LOG_INFO("Armbat", "  #%02d 0x%lx", state->depth,
                            static_cast<unsigned long>(pc));
    }
    ++state->depth;
    return _URC_NO_REASON;
}

void StackHandler(int, siginfo_t*, void* context) {
    const auto* uc = static_cast<const ucontext_t*>(context);
    std::uintptr_t pc = 0;
    std::uintptr_t sp = 0;
#if defined(__aarch64__)
    pc = static_cast<std::uintptr_t>(uc->uc_mcontext.pc);
    sp = static_cast<std::uintptr_t>(uc->uc_mcontext.sp);
#endif
    Dl_info where{};
    const char* image = "anonymous";
    if (pc != 0 && ::dladdr(reinterpret_cast<void*>(pc), &where) != 0 && where.dli_fname != nullptr) {
        image = where.dli_fname;
    }
    ARMBAT_LOG_INFO("Armbat", "thread %d: pc=%p sp=%p in %s", ::gettid(),
                        reinterpret_cast<void*>(pc), reinterpret_cast<void*>(sp), image);
    BacktraceState state;
    _Unwind_Backtrace(&CollectFrame, &state);
}

void InstallStackHandler() {
    struct sigaction action {};
    action.sa_sigaction = &StackHandler;
    action.sa_flags = SA_SIGINFO | SA_ONSTACK;
    ::sigaction(kDumpSignal, &action, nullptr);
}

}  // namespace

void DumpThreadStacks() {
    static bool installed = false;
    if (!installed) {
        InstallStackHandler();
        installed = true;
    }
    const int pid = ::getpid();
    DIR* tasks = ::opendir("/proc/self/task");
    if (tasks == nullptr) {
        return;
    }
    std::vector<int> tids;
    while (dirent* entry = ::readdir(tasks)) {
        const int tid = std::atoi(entry->d_name);
        if (tid > 0 && tid != static_cast<int>(::gettid())) {
            tids.push_back(tid);
        }
    }
    ::closedir(tasks);
    ARMBAT_LOG_INFO("Armbat", "stacks of %zu threads:", tids.size() + 1);
    for (int tid : tids) {
        ::syscall(SYS_tgkill, pid, tid, kDumpSignal);
        ::usleep(20000);
    }
}

void SetCrashMachine(A32Machine* machine) {
    t_machine = machine;
}

namespace {
std::atomic<bool> g_sample{false};
}

void RequestGuestSample() { g_sample.store(true); }
bool TakeGuestSample() {
    // The JIT asks once per instruction it translates, which is millions of
    // times while a game loads. The exchange only has to happen when a sample
    // was actually requested: a relaxed load is a plain move.
    if (!g_sample.load(std::memory_order_relaxed)) {
        return false;
    }
    return g_sample.exchange(false);
}

void InstallCrashHandler(A32Machine* machine) {
    g_machine = machine;
    struct sigaction action {};
    action.sa_sigaction = &Handler;
    action.sa_flags = SA_SIGINFO | SA_ONSTACK;
    for (int signal : {SIGILL, SIGSEGV, SIGBUS, SIGFPE}) {
        ::sigaction(signal, &action, nullptr);
    }
}

void SetCrashArena(const void* base, std::uint64_t size) {
    g_arena_base.store(reinterpret_cast<std::uintptr_t>(base), std::memory_order_relaxed);
    g_arena_size.store(size, std::memory_order_relaxed);
}

}  // namespace armbat
