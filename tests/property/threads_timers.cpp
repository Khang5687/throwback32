// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// POSIX timers, kill and rt_sigtimedwait of two guest threads
// (runtime/src/kernel/guest_signal.cpp) against a model of the two signal
// queues and of the process's own (f28b9ea). The host's timer calls are this
// file's, so a timer expires when the seed says so and no clock is asked.
//   - an expiry queues the timer's signal once, with its id and value; the
//     expiries until that signal is taken are its overruns;
//   - the signal of a deleted timer is gone with it;
//   - a process signal goes to a thread that does not block it, else to the
//     one that waits for it, and is never lost.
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
#include <ctime>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>

#include "armbat/a32_machine.h"
#include "armbat/guest_arena.h"
#include "armbat/guest_pthread.h"
#include "armbat/guest_signal.h"
#include "armbat/log.h"

namespace {

// The host's timers as the test has them.
struct HostTimer {
    bool lives = false;
    sigevent event{};
    int missed = 0;  // what timer_getoverrun answers
    itimerspec value{};
    clockid_t clock = 0;
};
std::array<HostTimer, 4096> g_host;
std::size_t g_host_count = 0;

HostTimer& Host(timer_t timer) { return g_host[reinterpret_cast<std::uintptr_t>(timer) - 1]; }

}  // namespace

extern "C" {
int timer_create(clockid_t clock, sigevent* event, timer_t* timer) noexcept {
    HostTimer& host = g_host[g_host_count++ % g_host.size()];
    host = {};
    host.lives = true;
    host.clock = clock;
    host.event = *event;
    *timer = reinterpret_cast<timer_t>(static_cast<std::uintptr_t>(&host - g_host.data()) + 1);
    return 0;
}
int timer_settime(timer_t timer, int, const itimerspec* value, itimerspec* old_value) noexcept {
    if (old_value != nullptr) {
        *old_value = Host(timer).value;
    }
    Host(timer).value = *value;
    return 0;
}
int timer_gettime(timer_t timer, itimerspec* value) noexcept {
    *value = Host(timer).value;
    return 0;
}
int timer_getoverrun(timer_t timer) noexcept { return Host(timer).missed; }
int timer_delete(timer_t timer) noexcept {
    Host(timer).lives = false;
    return 0;
}
}

namespace {

using armbat::A32Machine;
using Info = std::array<std::uint32_t, 6>;

constexpr std::uint32_t kSiTimer = static_cast<std::uint32_t>(-2);
constexpr std::uint32_t kSiTkill = static_cast<std::uint32_t>(-6);
constexpr std::int32_t kSignal = 0, kNone = 1, kThreadId = 4;

constexpr std::uint64_t Bit(int signal) { return 1ull << (signal - 1); }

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
    void Do(std::function<void()> job) {
        Start(std::move(job));
        std::unique_lock lock(mutex_);
        changed_.wait(lock, [this] { return !busy_; });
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

struct World {
    explicit World(armbat::GuestArena& arena) {
        for (int i = 0; i < 2; ++i) {
            machines[i] = std::make_unique<A32Machine>(arena);
            threads[i].Do([this, i] {
                tids[i] = static_cast<std::uint32_t>(::gettid());
                armbat::RegisterLiveGuestThread(*machines[i]);
            });
        }
    }
    ~World() {
        for (auto& machine : machines) {
            armbat::UnregisterLiveGuestThread(*machine);
        }
    }
    std::array<std::unique_ptr<A32Machine>, 2> machines;
    std::array<Worker, 2> threads;
    Worker outside;  // a host thread that is no guest thread
    std::array<std::uint32_t, 2> tids{};
};

struct Timer {
    std::int32_t notify = kSignal;
    int signal = 0;
    int thread = 0;
    std::uint32_t value = 0;
    std::uint32_t overrun = 0;
    std::uint32_t last = 0;
    std::size_t host = 0;
};

// A signal that waits: on one thread, or (-1) on whichever the runtime chose.
struct Queued {
    int thread = 0;
    int timer = -1;
    std::uint32_t code = 0;
};

std::string Run(World& world, prop::Random& random) {
    // A timer has its signal alone; kills use the other ones.
    static constexpr int kTimerSignals[] = {SIGALRM, SIGPROF, SIGUSR2, 35, 64};
    static constexpr int kKillSignals[] = {SIGHUP, SIGTERM, SIGIO, 40};
    std::map<std::int32_t, Timer> timers;
    std::map<int, Queued> queued;
    std::array<std::uint64_t, 2> masks{};
    std::string story;
    const auto tell = [&](const std::string& what) { story += " " + what + ";"; };
    const auto broken = [&](const std::string& what) { return what + "; steps:" + story; };

    for (int signal = 1; signal <= 64; ++signal) {
        armbat::GuestSigaction action;
        action.handler = 0x1000;  // caught: never ignored, and nothing here runs it
        armbat::SetGuestSignalAction(signal, action);
    }
    const auto any_set = [&](std::uint32_t chance) {
        std::uint64_t set = 0;
        for (const int signal : kTimerSignals) {
            set |= random.Chance(chance) ? Bit(signal) : 0;
        }
        for (const int signal : kKillSignals) {
            set |= random.Chance(chance) ? Bit(signal) : 0;
        }
        return set;
    };
    for (int i = 0; i < 2; ++i) {
        masks[i] = random.Chance(50) ? ~0ull : any_set(60);
        world.machines[i]->SetBlockedSignals(masks[i]);
        while (world.machines[i]->TakePendingSignalIn(~0ull) != 0) {
        }
    }

    // Where a process signal goes. -1: any thread will do.
    const auto target = [&](int signal, int caller, int waiter) {
        if (caller >= 0 && (masks[caller] & Bit(signal)) == 0) {
            return caller;
        }
        const bool first = (masks[0] & Bit(signal)) == 0;
        const bool second = (masks[1] & Bit(signal)) == 0;
        if (first || second) {
            return first && second ? -1 : first ? 0 : 1;
        }
        return waiter >= 0 ? waiter : caller;
    };
    const auto expire = [&](std::int32_t id, int waiter) {
        Timer& timer = timers[id];
        HostTimer& host = g_host[timer.host];
        host.missed = random.Chance(60) ? 0 : static_cast<int>(random.Below(5));
        timer.overrun += static_cast<std::uint32_t>(host.missed);
        if (queued.count(timer.signal) != 0) {
            ++timer.overrun;
        } else {
            queued[timer.signal] = {timer.notify == kThreadId ? timer.thread : target(timer.signal, -1, waiter), id, kSiTimer};
        }
        world.outside.Do([&] { host.event.sigev_notify_function(host.event.sigev_value); });
    };
    const auto kill = [&](int from, int waiter) {
        const int signal = kKillSignals[random.Below(std::size(kKillSignals))];
        const bool one = random.Chance(40);
        const int to = static_cast<int>(random.Below(2));
        tell(std::string(one ? "tkill " : "kill ") + std::to_string(signal) + " by " + std::to_string(from));
        const int goes = one ? to : target(signal, from, waiter);
        // Sent again to another thread while it waits: a second one there.
        if (const auto it = queued.find(signal); it != queued.end()) {
            return 0;
        }
        queued[signal] = {goes, -1, one ? kSiTkill : 0u};
        int result = 0;
        const auto send = [&] {
            result = one ? armbat::SendGuestThreadSignal(world.tids[to], signal) : armbat::SendGuestProcessSignal(signal);
        };
        if (from >= 0) {
            world.threads[from].Do([&] {
                // The sender is a guest thread only while its machine runs.
                send();
            });
        } else {
            world.outside.Do(send);
        }
        return result;
    };
    // What a thread took, against the queue. An error text, or "".
    const auto took = [&](int thread, int signal, const Info& info) -> std::string {
        const auto it = queued.find(signal);
        if (it == queued.end()) {
            return "took signal " + std::to_string(signal) + ", which nobody sent";
        }
        const Queued entry = it->second;
        queued.erase(it);
        if (entry.thread >= 0 && entry.thread != thread) {
            return "thread " + std::to_string(thread) + " has signal " + std::to_string(signal) + ", which is for thread " +
                   std::to_string(entry.thread);
        }
        Info want{static_cast<std::uint32_t>(signal), 0, entry.code, static_cast<std::uint32_t>(::getpid()),
                  static_cast<std::uint32_t>(::getuid()), 0};
        if (entry.timer >= 0) {
            Timer& timer = timers[entry.timer];
            timer.last = timer.overrun;
            timer.overrun = 0;
            want[3] = static_cast<std::uint32_t>(entry.timer);
            want[4] = timer.last;
            want[5] = timer.value;
        }
        for (int i = 0; i < 6; ++i) {
            if (info[i] != want[i]) {
                static const char* const kNames[] = {"signo", "errno", "code", "pid or timer id", "uid or overrun", "value"};
                return "signal " + std::to_string(signal) + " has " + kNames[i] + " " + std::to_string(info[i]) + ", not " +
                       std::to_string(want[i]);
            }
        }
        return "";
    };
    // Every signal of `set` that waits on the thread, one by one.
    const auto drain = [&](int thread, std::uint64_t set, int most) -> std::string {
        for (int i = 0; i < most; ++i) {
            Info info{};
            int result = 0;
            world.threads[thread].Do([&] {
                result = armbat::GuestSigtimedwait(*world.machines[thread], set, &info, std::chrono::nanoseconds(0));
            });
            if (result > 0) {
                if ((set & Bit(result)) == 0) {
                    return "a wait took signal " + std::to_string(result) + ", which is not in its set";
                }
                if (const std::string wrong = took(thread, result, info); !wrong.empty()) {
                    return wrong;
                }
                continue;
            }
            for (const auto& [signal, entry] : queued) {
                if ((set & Bit(signal)) != 0 && entry.thread == thread) {
                    return "signal " + std::to_string(signal) + " waits for thread " + std::to_string(thread) +
                           " and its wait answered " + std::to_string(result);
                }
            }
            return result == -EAGAIN || result == -EINTR ? "" : "a wait answered " + std::to_string(result);
        }
        return "";
    };
    const auto any_timer = [&] {
        return std::next(timers.begin(), static_cast<std::ptrdiff_t>(random.Below(static_cast<std::uint32_t>(timers.size()))))->first;
    };

    std::string wrong;
    const int steps = 5 + static_cast<int>(random.Below(40));
    for (int step = 0; step < steps && wrong.empty(); ++step) {
        switch (random.Below(9)) {
        case 0: {  // timer_create
            if (timers.size() >= std::size(kTimerSignals)) {
                break;
            }
            int signal = SIGALRM;
            for (const int candidate : kTimerSignals) {
                bool used = queued.count(candidate) != 0;
                for (const auto& [id, timer] : timers) {
                    used = used || timer.signal == candidate;
                }
                if (!used && (random.Chance(50) || signal == 0)) {
                    signal = candidate;
                    break;
                }
                signal = used && signal == candidate ? 0 : signal;
            }
            bool free = signal != 0 && queued.count(signal) == 0;
            for (const auto& [id, timer] : timers) {
                free = free && timer.signal != signal;
            }
            if (!free) {
                break;
            }
            Timer timer;
            timer.signal = signal;
            timer.value = random.Word();
            const std::uint32_t kind = random.Below(4);
            timer.notify = kind == 0 ? kThreadId : kind == 1 ? kNone : kSignal;
            timer.thread = static_cast<int>(random.Below(2));
            const bool plain = signal == SIGALRM && timer.notify == kSignal && random.Chance(50);
            armbat::GuestSigevent event{timer.value, signal, timer.notify,
                                        timer.notify == kThreadId ? static_cast<std::int32_t>(world.tids[timer.thread]) : 0};
            std::int32_t id = -1;
            timer.host = g_host_count % g_host.size();
            const int result = armbat::GuestTimerCreate(CLOCK_MONOTONIC, plain ? nullptr : &event, &id);
            if (result != 0 || timers.count(id) != 0) {
                return broken("timer_create answered " + std::to_string(result) + " with id " + std::to_string(id));
            }
            if (plain) {
                timer.value = static_cast<std::uint32_t>(id);
            }
            timers[id] = timer;
            tell("timer " + std::to_string(id) + " with signal " + std::to_string(signal) +
                 (timer.notify == kNone ? " (never sent)" : timer.notify == kThreadId ? " to one thread" : ""));
            break;
        }
        case 1:
        case 2: {  // an expiry
            if (timers.empty()) {
                break;
            }
            const std::int32_t id = any_timer();
            if (timers[id].notify == kNone) {
                if (g_host[timers[id].host].event.sigev_notify != SIGEV_NONE) {
                    wrong = "a timer without a signal would send one";
                }
                break;
            }
            expire(id, -1);
            tell("timer " + std::to_string(id) + " expires, " + std::to_string(g_host[timers[id].host].missed) + " missed");
            break;
        }
        case 3: {  // timer_delete
            if (timers.empty() || random.Chance(50)) {
                break;
            }
            const std::int32_t id = any_timer();
            const std::size_t host = timers[id].host;
            if (const int result = armbat::GuestTimerDelete(id); result != 0 || g_host[host].lives) {
                wrong = "timer_delete answered " + std::to_string(result);
            }
            if (const auto it = queued.find(timers[id].signal); it != queued.end()) {
                queued.erase(it);
            }
            timers.erase(id);
            tell("timer " + std::to_string(id) + " is deleted");
            // An expiry that was on its way finds nothing.
            world.outside.Do([&] { g_host[host].event.sigev_notify_function != nullptr
                                       ? g_host[host].event.sigev_notify_function(g_host[host].event.sigev_value)
                                       : void(); });
            if (armbat::GuestTimerGetoverrun(id) != -EINVAL) {
                wrong = "a deleted timer still answers";
            }
            break;
        }
        case 4: {  // timer_settime and timer_gettime
            if (timers.empty()) {
                break;
            }
            const std::int32_t id = any_timer();
            const itimerspec before = g_host[timers[id].host].value;
            const itimerspec value{{static_cast<time_t>(random.Below(100)), 0}, {static_cast<time_t>(random.Below(100)), 5}};
            itimerspec old{};
            itimerspec now{};
            if (armbat::GuestTimerSettime(id, 0, value, &old) != 0 || armbat::GuestTimerGettime(id, &now) != 0 ||
                std::memcmp(&old, &before, sizeof old) != 0 || std::memcmp(&now, &value, sizeof now) != 0) {
                wrong = "timer_settime and timer_gettime do not reach the timer";
            }
            break;
        }
        case 5: {
            const int result = kill(-1, -1);
            if (result != 0) {
                wrong = "a kill answered " + std::to_string(result);
            }
            break;
        }
        case 6: {  // a thread sleeps in the wait, and the signal comes then
            const int thread = static_cast<int>(random.Below(2));
            const std::uint64_t set = any_set(70);
            wrong = drain(thread, ~0ull, 100);
            if (!wrong.empty()) {
                break;
            }
            Info info{};
            int result = 0;
            world.threads[thread].Start([&] {
                result = armbat::GuestSigtimedwait(*world.machines[thread], set, &info, std::nullopt);
            });
            // Asleep in the wait, not on its way there.
            const std::string path = "/proc/self/task/" + std::to_string(world.tids[thread]) + "/stat";
            for (int quiet = 0; quiet < 3;) {
                std::string stat;
                std::getline(std::ifstream(path), stat);
                quiet = stat.find(") S ") != std::string::npos ? quiet + 1 : 0;
                std::this_thread::yield();
            }
            tell("thread " + std::to_string(thread) + " waits");
            bool ends = false;
            for (int tries = 0; tries < 6 && !ends; ++tries) {
                const std::map<int, Queued> before = queued;
                if (!timers.empty() && random.Chance(50)) {
                    const std::int32_t id = any_timer();
                    if (timers[id].notify != kNone) {
                        expire(id, (set & Bit(timers[id].signal)) != 0 ? thread : -1);
                        tell("timer " + std::to_string(id) + " expires");
                    }
                } else {
                    // The set decides who waits for it: one signal, asked first.
                    const int signal = kKillSignals[random.Below(std::size(kKillSignals))];
                    if (queued.count(signal) != 0) {
                        continue;
                    }
                    queued[signal] = {target(signal, -1, (set & Bit(signal)) != 0 ? thread : -1), -1, 0};
                    tell("kill " + std::to_string(signal));
                    world.outside.Do([&] { armbat::SendGuestProcessSignal(signal); });
                }
                for (const auto& [signal, entry] : queued) {
                    if (before.count(signal) == 0 && entry.thread < 0) {
                        // Either thread: only the thread it is on can tell.
                        const bool here = (world.machines[thread]->PendingSignals() & Bit(signal)) != 0;
                        const bool there = (world.machines[1 - thread]->PendingSignals() & Bit(signal)) != 0;
                        if (!here && !there) {
                            queued[signal].thread = thread;  // taken already
                        } else {
                            queued[signal].thread = here ? thread : 1 - thread;
                        }
                    }
                    ends = ends || (entry.thread == thread &&
                                    ((set & Bit(signal)) != 0 || (masks[thread] & Bit(signal)) == 0));
                }
            }
            if (!ends) {
                // Let it go with a signal it must see.
                tell("thread " + std::to_string(thread) + " is let go");
                world.machines[thread]->SetBlockedSignals(0);
                world.outside.Do([&] { armbat::SendGuestThreadSignal(world.tids[thread], SIGWINCH); });
            }
            if (!world.threads[thread].Done(std::chrono::seconds(10))) {
                wrong = "thread " + std::to_string(thread) + " still waits for a signal that was sent";
                world.machines[thread]->SetBlockedSignals(0);
                world.outside.Do([&] { armbat::SendGuestThreadSignal(world.tids[thread], SIGWINCH); });
                world.threads[thread].Done(std::chrono::seconds(10));
                break;
            }
            if (!ends) {
                world.machines[thread]->SetBlockedSignals(masks[thread]);
                while (world.machines[thread]->TakePendingSignalIn(Bit(SIGWINCH)) != 0) {
                }
            } else if (result > 0) {
                wrong = took(thread, result, info);
            } else if (result != -EINTR) {
                wrong = "a wait answered " + std::to_string(result);
            } else {
                bool outside = false;
                for (const auto& [signal, entry] : queued) {
                    outside = outside || (entry.thread == thread && (masks[thread] & Bit(signal)) == 0);
                }
                if (!outside) {
                    wrong = "a wait answered EINTR and no handler is due";
                }
            }
            break;
        }
        default: {
            const int thread = static_cast<int>(random.Below(2));
            const std::uint64_t set = random.Chance(30) ? ~0ull : any_set(50);
            wrong = drain(thread, set, 1 + static_cast<int>(random.Below(3)));
            for (const auto& [id, timer] : timers) {
                const int answer = armbat::GuestTimerGetoverrun(id);
                if (wrong.empty() && answer != static_cast<int>(timer.last)) {
                    wrong = "timer_getoverrun answered " + std::to_string(answer) + ", not " + std::to_string(timer.last);
                }
            }
            tell("thread " + std::to_string(thread) + " takes some");
            break;
        }
        }
    }
    for (int thread = 0; thread < 2 && wrong.empty(); ++thread) {
        wrong = drain(thread, ~0ull, 100);
    }
    if (wrong.empty() && !queued.empty()) {
        wrong = "signal " + std::to_string(queued.begin()->first) + " is lost";
    }
    for (const auto& [id, timer] : timers) {
        armbat::GuestTimerDelete(id);
    }
    return wrong.empty() ? "" : broken(wrong);
}

}  // namespace

int main() {
    armbat::LogSetLevels(armbat::LogLevel::Off, armbat::LogLevel::Off);
    armbat::GuestArena arena;
    if (!arena.Ok()) {
        std::printf("no guest memory\n");
        return 1;
    }
    armbat::InitGuestSignals(arena);
    World world(arena);
    prop::Check("timers, kill and sigtimedwait", 400, [&](prop::Random& random) { return Run(world, random); });
    return prop::Finish();
}
