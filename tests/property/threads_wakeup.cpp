// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// The worst moment for a signal: after a system call looked for one and before
// it falls asleep (5446762: the wakeup was lost, a collector waited for that
// thread for ever). Six guest threads each make a made-up slow call, and this
// test's hook sends the signal in that gap, so the order is always the bad one.
//   - each call ends with EINTR and its handler has run, once.
// The program's own end is a rule too: the thread that sends wakeups again must
// not hold it up (3b7edba). So a child does the work, and has to end.
#include "property.h"

#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <linux/futex.h>
#include <memory>
#include <mutex>
#include <poll.h>
#include <string>
#include <sys/epoll.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>

#include "armbat/a32_machine.h"
#include "armbat/guest_arena.h"
#include "armbat/guest_kernel.h"
#include "armbat/guest_pthread.h"
#include "armbat/guest_signal.h"
#include "armbat/log.h"

namespace {

using armbat::A32Machine;

constexpr std::uint32_t kCode = 0x00100000;     // svc 1; svc 0; bx lr
constexpr std::uint32_t kHandler = kCode + 0x20;  // svc 2; bx lr
constexpr std::uint32_t kTrap = kCode + 0x40;
constexpr std::uint32_t kStacks = 0x00200000;
constexpr std::uint32_t kWords = 0x00300000;
constexpr int kThreads = 6;

struct Slow {
    const char* name;
    std::uint32_t number;
};
constexpr Slow kSlow[] = {{"read", 3},   {"nanosleep", 162},  {"poll", 168},        {"futex", 240},
                          {"futex", 240}, {"epoll_wait", 252}, {"rt_sigsuspend", 179}, {"rt_sigtimedwait", 177}};

// One host thread that does one job at a time.
class Worker {
public:
    Worker() : thread_([this] { Loop(); }) {}
    ~Worker() {
        Start(nullptr);
        thread_.join();
    }
    void Start(std::function<void()> job) {
        {
            const std::lock_guard lock(mutex_);
            job_ = std::move(job);
            busy_ = true;
        }
        changed_.notify_all();
    }
    bool Done(std::chrono::milliseconds limit) {
        std::unique_lock lock(mutex_);
        return changed_.wait_for(lock, limit, [this] { return !busy_; });
    }

private:
    void Loop() {
        std::unique_lock lock(mutex_);
        for (;;) {
            changed_.wait(lock, [this] { return busy_; });
            if (!job_) {
                return;
            }
            lock.unlock();
            job_();
            lock.lock();
            busy_ = false;
            changed_.notify_all();
        }
    }
    std::mutex mutex_;
    std::condition_variable changed_;
    std::function<void()> job_;
    bool busy_ = false;
    std::thread thread_;
};

struct Guest {
    std::unique_ptr<A32Machine> machine;
    std::unique_ptr<Worker> worker;
    std::unique_ptr<Worker> sender;
    int tid = 0;
    std::array<std::uint32_t, 8> registers{};
    int signal = 0;
    bool sent = false;
    std::atomic<int> handled{0};
    std::int32_t result = 0;
};

struct World {
    armbat::GuestArena arena;
    std::array<Guest, kThreads> guests;
    std::unique_ptr<armbat::GuestKernel> kernel;
    int pipe[2] = {-1, -1};
    int epoll = -1;

    bool Build() {
        if (!arena.Ok() || !arena.Map(kCode, 0x1000) || !arena.Map(kStacks, kThreads * 0x4000) || !arena.Map(kWords, 0x1000)) {
            return false;
        }
        armbat::InitGuestSignals(arena);
        const std::uint32_t code[] = {0xEF000001, 0xEF000000, 0xE12FFF1E};
        const std::uint32_t handler[] = {0xEF000002, 0xE12FFF1E};
        const std::uint32_t trap = 0xEFFFFFFF;
        std::memcpy(arena.Ptr(kCode), code, sizeof code);
        std::memcpy(arena.Ptr(kHandler), handler, sizeof handler);
        std::memcpy(arena.Ptr(kTrap), &trap, 4);
        for (int i = 0; i < kThreads; ++i) {
            Guest& guest = guests[i];
            guest.machine = std::make_unique<A32Machine>(arena);
            guest.machine->SetReturnTrap(kTrap);
            guest.machine->SetSp(kStacks + 0x4000 * static_cast<std::uint32_t>(i + 1) - 0x100);
            guest.machine->SetSafePointHandler(&armbat::DeliverGuestSignals);
            guest.worker = std::make_unique<Worker>();
            guest.sender = std::make_unique<Worker>();
        }
        guests[0].machine->AddSvcHandler([this](std::uint32_t svc, A32Machine& machine) { return Svc(svc, machine); });
        kernel = std::make_unique<armbat::GuestKernel>(*guests[0].machine, arena);
        std::string error;
        if (!kernel->Prepare(&error)) {
            std::printf("%s\n", error.c_str());
            return false;
        }
        for (int i = 1; i < kThreads; ++i) {
            guests[i].machine->CopySvcHandlersFrom(*guests[0].machine);
        }
        for (Guest& guest : guests) {
            guest.worker->Start([&guest] {
                guest.tid = ::gettid();
                armbat::UnblockGuestSignalWakeup();
                armbat::RegisterLiveGuestThread(*guest.machine);
            });
            guest.worker->Done(std::chrono::seconds(10));
        }
        epoll = ::epoll_create1(EPOLL_CLOEXEC);
        return ::pipe(pipe) == 0 && epoll >= 0;
    }
    ~World() {
        for (Guest& guest : guests) {
            if (guest.machine != nullptr) {
                armbat::UnregisterLiveGuestThread(*guest.machine);
            }
        }
        ::close(pipe[0]);
        ::close(pipe[1]);
        ::close(epoll);
    }

    bool Svc(std::uint32_t svc, A32Machine& machine) {
        Guest* guest = nullptr;
        for (Guest& one : guests) {
            guest = one.machine.get() == &machine ? &one : guest;
        }
        if (guest == nullptr) {
            return false;
        }
        switch (svc) {
        case 1:
            for (int i = 0; i < 8; ++i) {
                machine.SetReg(i, guest->registers[i]);
            }
            return true;
        case 2:
            ++guest->handled;
            return true;
        default:
            break;
        }
        // The kernel's hook runs next, and falls asleep. The wakeup is spent here.
        if (svc == 0 && !guest->sent) {
            guest->sent = true;
            guest->sender->Start([guest] {
                armbat::SendGuestThreadSignal(static_cast<std::uint32_t>(guest->tid), guest->signal);
            });
            guest->sender->Done(std::chrono::seconds(10));
        }
        return false;
    }
};

std::string Sleepers(World& world, prop::Random& random) {
    static constexpr int kSignals[] = {SIGHUP, SIGALRM, SIGTERM, SIGPWR, 34, 64};
    for (const int signal : kSignals) {
        armbat::GuestSigaction action;
        action.handler = kHandler;
        action.flags = random.Chance(50) ? 4 : 0;  // SA_SIGINFO
        armbat::SetGuestSignalAction(signal, action);
    }
    std::array<const char*, kThreads> names{};
    for (int i = 0; i < kThreads; ++i) {
        Guest& guest = world.guests[i];
        const Slow& slow = kSlow[random.Below(std::size(kSlow))];
        const std::uint32_t at = kWords + 0x100 * static_cast<std::uint32_t>(i);
        auto* const words = reinterpret_cast<std::uint32_t*>(world.arena.Ptr(at));
        std::memset(words, 0, 0x100);
        names[i] = slow.name;
        guest.signal = kSignals[random.Below(std::size(kSignals))];
        guest.sent = false;
        guest.handled = 0;
        guest.registers = {};
        auto& r = guest.registers;
        r[7] = slow.number;
        switch (slow.number) {
        case 3:
            r[0] = static_cast<std::uint32_t>(world.pipe[0]);
            r[1] = at;
            r[2] = 1 + random.Below(16);
            break;
        case 162:
            words[0] = 1000 + random.Below(1000);
            r[0] = at;
            r[1] = random.Chance(50) ? at + 0x20 : 0;
            break;
        case 168:
            words[0] = static_cast<std::uint32_t>(world.pipe[0]);
            words[1] = POLLIN;
            r[0] = at;
            r[1] = random.Below(2);
            r[2] = static_cast<std::uint32_t>(random.Chance(50) ? -1 : 1000000);
            break;
        case 240:
            words[0] = random.Word();
            r[0] = at;
            r[1] = FUTEX_WAIT | (random.Chance(50) ? FUTEX_PRIVATE_FLAG : 0);
            r[2] = words[0];
            if (random.Chance(50)) {
                words[4] = 1000;
                r[3] = at + 16;
            }
            break;
        case 252:
            r[0] = static_cast<std::uint32_t>(world.epoll);
            r[1] = at;
            r[2] = 1 + random.Below(4);
            r[3] = static_cast<std::uint32_t>(random.Chance(50) ? -1 : 1000000);
            break;
        case 179:
            r[0] = at;
            r[1] = 8;
            break;
        default:  // rt_sigtimedwait for a signal that never comes
            words[0] = 1u << (SIGWINCH - 1);
            r[0] = at;
            r[3] = 8;
            break;
        }
    }
    for (Guest& guest : world.guests) {
        guest.worker->Start([&guest] { guest.result = static_cast<std::int32_t>(guest.machine->CallFunction(kCode, {})); });
    }
    std::string broke;
    for (int i = 0; i < kThreads; ++i) {
        Guest& guest = world.guests[i];
        const std::string who = std::string(names[i]) + " of thread " + std::to_string(i);
        if (!guest.worker->Done(std::chrono::seconds(broke.empty() ? 10 : 0))) {
            broke = broke.empty() ? who + " sleeps on, signal " + std::to_string(guest.signal) + " waits" : broke;
            while (!guest.worker->Done(std::chrono::milliseconds(20))) {
                ::syscall(SYS_tgkill, ::getpid(), guest.tid, SIGUSR2);
            }
        } else if (broke.empty() && guest.result != -EINTR) {
            broke = who + " answered " + std::to_string(guest.result) + ", not EINTR";
        } else if (broke.empty() && guest.handled != 1) {
            broke = who + ": the handler ran " + std::to_string(guest.handled) + " times";
        }
    }
    return broke;
}

}  // namespace

int Work() {
    armbat::LogSetLevels(armbat::LogLevel::Off, armbat::LogLevel::Off);
    {
        World world;
        if (!world.Build()) {
            std::printf("no guest\n");
            return 1;
        }
        prop::Check("a signal just before a slow call sleeps", 12,
                    [&](prop::Random& random) { return Sleepers(world, random); });
    }
    return prop::Finish();
}

int main() {
    int done[2];
    if (::pipe(done) != 0) {
        return 1;
    }
    const pid_t child = ::fork();
    if (child == 0) {
        ::close(done[0]);
        const int failed = Work();
        std::fflush(stdout);
        ::close(done[1]);
        return failed;  // exit() and its destructors: the rule
    }
    ::close(done[1]);
    char byte = 0;
    (void)!::read(done[0], &byte, 1);  // the child's work is done, or it died
    int status = 0;
    for (int i = 0; i < 1000; ++i) {
        if (::waitpid(child, &status, WNOHANG) == child) {
            return WIFEXITED(status) ? WEXITSTATUS(status) : 1;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    ::kill(child, SIGKILL);
    ::waitpid(child, &status, 0);
    std::printf("FAIL the process ends: exit() still waits after ten seconds\n");
    return 1;
}
