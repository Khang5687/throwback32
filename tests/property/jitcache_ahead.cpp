// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// The threads that translate ahead (StartAhead in a32_machine.cpp) outlive
// every machine and are never stopped: a process may exit under them, the
// machine that started them may be gone before they run, and there may be no
// thread to be had. The game must not notice any of it, nor its next launch. Only an ARM machine
// has these threads; on x86_64 the same steps run without them.
#include "property.h"

#include <sched.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>
#if defined(__GLIBC__)
#include <malloc.h>
#endif

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <thread>

#include "armbat/a32_machine.h"
#include "armbat/guest_arena.h"
#include "armbat/log.h"
#include "dynarmic/interface/exclusive_monitor.h"
#include "dynarmic/interface/translation_stats.h"

namespace {

using armbat::A32Machine;
using armbat::GuestArena;

constexpr std::uint32_t kCode = 0x40000000;
constexpr std::uint32_t kThumbCode = 0x40040000;
constexpr std::uint32_t kTrap = 0x40080000;
constexpr std::uint32_t kStack = 0x50000000;
constexpr std::uint32_t kStackSize = 0x10000;
constexpr std::uint32_t kBlocks = 8192;        // of four words each
constexpr std::uint32_t kThumbBlocks = 16384;  // of eight halfwords each
constexpr std::uint32_t kRun = 400;            // the blocks that really run

// Blocks that run one after the other, each with a branch that is never taken
// to one of the rest. The rest never runs: ARM, VFP, NEON and Thumb, each with
// two ways on, so there is always more to translate ahead.
void WriteCode(GuestArena& arena, prop::Random& random) {
    arena.Map(kCode, 0x81000);
    arena.Map(kStack, kStackSize);
    auto* const arm = reinterpret_cast<std::uint32_t*>(arena.Ptr(kCode));
    for (std::uint32_t block = 0; block < kBlocks; ++block) {
        std::uint32_t* const words = arm + block * 4;
        for (std::uint32_t i = 0; i < 3; ++i) {
            const std::uint32_t kind = random.Below(4);
            const std::uint32_t reg = random.Below(4);
            words[i] = kind == 0   ? 0xe2800000 | reg << 12 | random.Below(256)  // add rN, r0, #n
                       : kind == 1 ? 0xe0200000 | reg << 12 | random.Below(4)    // eor rN, r0, rM
                       : kind == 2 ? 0xee300a00 | reg << 12 | random.Below(4)    // vadd.f32 sN, s0, sM
                                   : 0xf2200840 | reg << 13 | random.Below(4) << 1;  // vadd.i32 qN, q0, qM
        }
        const std::uint32_t at = kCode + block * 16 + 12;
        if (block >= kRun && random.Chance(40)) {
            const std::uint32_t to = kThumbCode + random.Below(kThumbBlocks) * 16;
            words[3] = 0xfa000000 | (((to - at - 8) >> 2) & 0x00ffffff);  // blx
        } else {
            const std::uint32_t to = kCode + (kRun + random.Below(kBlocks - kRun)) * 16;
            words[3] = 0x1a000000 | (((to - at - 8) >> 2) & 0x00ffffff);  // bne
        }
    }
    const std::uint32_t back = 0xe12fff1e;  // bx lr
    arm[kRun * 4] = back;
    auto* const thumb = reinterpret_cast<std::uint16_t*>(arena.Ptr(kThumbCode));
    for (std::uint32_t block = 0; block < kThumbBlocks; ++block) {
        std::uint16_t* const halves = thumb + block * 8;
        for (std::uint32_t i = 0; i < 6; i += 2) {
            if (random.Chance(50)) {
                halves[i] = static_cast<std::uint16_t>(0x3000 | random.Below(8) << 8 | random.Below(256));  // adds
                halves[i + 1] = static_cast<std::uint16_t>(0x4040 | random.Below(64));                    // eors
            } else {
                halves[i] = static_cast<std::uint16_t>(0xf100 | random.Below(8));  // add.w rN, rM, #n
                halves[i + 1] = static_cast<std::uint16_t>(random.Below(8) << 8 | random.Below(256));
            }
        }
        const std::uint32_t jump = 2 + random.Below(120);
        halves[6] = static_cast<std::uint16_t>(0xd100 | jump);  // bne, forward
        halves[7] = 0x4770;                                      // bx lr
    }
    const std::uint32_t trap = 0xefffffff;  // svc #0xffffff
    std::memcpy(arena.Ptr(kTrap), &trap, 4);
}

std::unique_ptr<A32Machine> Machine(GuestArena& arena, bool block_linking = true) {
    A32Machine::Config config;
    config.block_linking = block_linking;
    config.exclusive_monitor = std::make_shared<Dynarmic::ExclusiveMonitor>(A32Machine::Config::kProcessorLimit);
    auto machine = std::make_unique<A32Machine>(arena, config);
    machine->SetSp(kStack + kStackSize);
    machine->SetReturnTrap(kTrap);
    return machine;
}

// r1 = 0 with the flags of it, then the blocks.
std::string RunCode(GuestArena& arena, A32Machine& machine) {
    constexpr std::uint32_t kStart = kTrap + 16;
    // movs r1, #0; b kCode
    const std::uint32_t words[2] = {0xe3b01000, 0xea000000 | (((kCode - (kStart + 4) - 8) >> 2) & 0x00ffffff)};
    std::memcpy(arena.Ptr(kStart), words, sizeof words);
    machine.CallFunction(kStart, {1});
    return machine.LastError();
}

// Two threads ahead, whatever the machine has.
void TwoAhead(const std::string& folder) {
    std::filesystem::create_directories(folder + "/switches");
    std::ofstream(folder + "/switches/debug.armbat.ahead") << "2";
    armbat::LogSwitchesFrom(folder);
}

// Destroyed after everything of the runtime: the time that the exit code of
// libraries loaded earlier takes, with the guest's threads still running.
bool g_long_exit = false;
struct LongExit {
    ~LongExit() {
        if (g_long_exit) {
            ::usleep(5000);
        }
    }
};
__attribute__((init_priority(101))) LongExit g_exits_last;

// What `body` says, or how its process ended. `body` leaves through exit().
char* g_said;

// Exits with something translated ahead. On a busy machine the threads may get
// no turn before a process ends, so only the sum is checked.
int* g_exits_ahead;
template <typename Body>
std::string InChild(Body&& body) {
    std::memset(g_said, 0, 4096);
    std::fflush(stdout);
    std::fflush(stderr);
    const pid_t child = ::fork();
    if (child == 0) {
        const rlimit none{1, 1};  // at 0 a core_pattern that is a pipe still runs
        ::setrlimit(RLIMIT_CORE, &none);
        ::alarm(120);
#if defined(__GLIBC__)
        ::mallopt(M_PERTURB, 0xa5);  // what is freed does not look right by chance
#endif
        std::strncpy(g_said, body().c_str(), 4095);
        std::exit(0);
    }
    int status = 0;
    if (child < 0 || ::waitpid(child, &status, 0) != child) {
        return "no process";
    }
    if (WIFSIGNALED(status)) {
        return "the process died of signal " + std::to_string(WTERMSIG(status));
    }
    if (g_said[0] == '\0' && WEXITSTATUS(status) != 0) {
        return "the process ended with " + std::to_string(WEXITSTATUS(status));
    }
    return g_said;
}

// The guest ends the process a moment after new code, as System.exit does.
std::string OneExit(prop::Random& random, const std::string& folder) {
    const std::uint32_t wait = random.Below(300);
    return InChild([&]() -> std::string {
        // Registered before anything is translated, so it runs after all that
        // translating registered: the time that other libraries' exit code takes.
        std::atexit([] {
            for (int i = 0; i < 20; ++i) {
                void* const other = std::malloc(100000);  // uses what was freed
                std::memset(other, 0xa5, 100000);
                ::usleep(200);
                std::free(other);
            }
#if defined(__aarch64__)
            if (Dynarmic::GetTranslationStats().ahead_made != 0) {
                ++*g_exits_ahead;
            }
#endif
        });
        TwoAhead(folder);
        armbat::LogStart(folder);  // its writer runs on as well
        g_long_exit = true;
        auto* const arena = new GuestArena;  // the game's container stays too
        WriteCode(*arena, random);
        A32Machine* const machine = Machine(*arena).release();
        // A thread of the game that maps and unmaps memory without code.
        std::thread([machine] {
            for (;;) {
                machine->InvalidateCacheRange(kStack, 4096);
                armbat::ForgetCodeImage(kStack, 4096);
            }
        }).detach();
        const std::string error = RunCode(*arena, *machine);
        ::usleep(wait);
        return error;
    });
}

// One core, so the threads get their first turn when the machine is gone.
std::string OneEarlyDeath(prop::Random& random, const std::string& folder) {
    return InChild([&]() -> std::string {
        cpu_set_t cores;
        if (::sched_getaffinity(0, sizeof cores, &cores) == 0) {
            for (int core = 0, seen = 0; core < CPU_SETSIZE; ++core) {
                if (CPU_ISSET(core, &cores) && seen++ != 0) {
                    CPU_CLR(core, &cores);
                }
            }
            ::sched_setaffinity(0, sizeof cores, &cores);
        }
        TwoAhead(folder);
        auto* const arena = new GuestArena;
        WriteCode(*arena, random);
        Machine(*arena).reset();
#if defined(__SANITIZE_ADDRESS__)
        ::usleep(2000000);  // an exit during the sanitizer's report would hide it
#else
        ::usleep(20000);
#endif
        return RunCode(*arena, *Machine(*arena).release());  // the next one is served as ever
    });
}

// A game whose process may not have one more thread. The first machine starts
// the runtime's other threads; one with other settings has a store of its own,
// and threads ahead for it.
std::string OneRefusedThread(prop::Random& random, const std::string& folder) {
    return InChild([&]() -> std::string {
        TwoAhead(folder);
        auto* const arena = new GuestArena;
        WriteCode(*arena, random);
        Machine(*arena).release();
        const rlimit none{0, 0};  // says nothing to root
        ::setrlimit(RLIMIT_NPROC, &none);
        return RunCode(*arena, *Machine(*arena, false).release());
    });
}

// The threads ahead hold the store of translations, which writes its last
// blocks when it ends: exit() has to see to that. The run is far too short for
// the store to have written any before.
std::string OneSavedLaunch(prop::Random& random, const std::string& folder, bool by_exit) {
    std::error_code ignored;
    std::filesystem::remove_all(folder + "/saved", ignored);
    const std::string first = InChild([&]() -> std::string {
        TwoAhead(folder);
        armbat::LogStart(folder);
        armbat::SaveTranslations(folder + "/saved", "game");
        auto* const arena = new GuestArena;
        WriteCode(*arena, random);
        const std::string error = RunCode(*arena, *Machine(*arena));
        if (!by_exit && error.empty()) {
            armbat::FinishTranslations();
            ::_exit(0);
        }
        return error;
    });
    if (!first.empty()) {
        return first;
    }
    return InChild([&]() -> std::string {
        TwoAhead(folder);
        armbat::SaveTranslations(folder + "/saved", "game");
        auto* const arena = new GuestArena;
        Machine(*arena);
#if defined(__aarch64__)
        if (const std::uint64_t saved = Dynarmic::GetTranslationStats().saved_indexed; saved < kRun) {
            return "the next launch finds " + std::to_string(saved) + " blocks of " + std::to_string(kRun) + " that ran";
        }
#endif
        return "";
    });
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: %s <cache folder>\n", argv[0]);
        return 2;
    }
    const std::string folder = std::string(argv[1]) + "/prop-jitcache-ahead";
    g_said = static_cast<char*>(::mmap(nullptr, 4096, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0));
#if defined(__aarch64__)
    constexpr int kExits = 100;
#else
    constexpr int kExits = 4;
#endif
    g_exits_ahead = static_cast<int*>(::mmap(nullptr, 4096, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0));
    int exits = 0;
    prop::Check("a process exits while it translates ahead", kExits, [&](prop::Random& r) {
        ++exits;
        return OneExit(r, folder);
    });
#if defined(__aarch64__)
    prop::Check("most of those exits had something translated ahead", 1, [&](prop::Random&) {
        return *g_exits_ahead * 2 >= exits ? std::string()
                                           : std::to_string(*g_exits_ahead) + " of " + std::to_string(exits);
    });
#endif
    prop::Check("the first machine is gone at once", kExits / 4, [&](prop::Random& r) { return OneEarlyDeath(r, folder); });
    prop::Check("no thread is to be had", 3, [&](prop::Random& r) { return OneRefusedThread(r, folder); });
    prop::Check("what ran is saved at the exit", 3, [&](prop::Random& r) { return OneSavedLaunch(r, folder, true); });
    prop::Check("what ran is saved before a kill", 3, [&](prop::Random& r) { return OneSavedLaunch(r, folder, false); });
    std::error_code ignored;
    std::filesystem::remove_all(folder, ignored);
    return prop::Finish();
}
