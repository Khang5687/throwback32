// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// The host's pthread mutexes (runtime/src/hle/guest_pthread.cpp) against a
// model of owner, depth and sleepers. Four threads take one step at a time, so
// each order is the seed's and no lock is a race.
//   - an unlock hands the mutex to one of its sleepers, until none is left
//     (ed8d2c3: the thread that got it forgot the others, and they slept on);
//   - the owner of a recursive mutex may lock it again while others wait
//     (ed8d2c3: it went to sleep on its own lock).
#include "property.h"

#include <array>
#include <chrono>
#include <climits>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <linux/futex.h>
#include <memory>
#include <mutex>
#include <string>
#include <sys/syscall.h>
#include <thread>
#include <unistd.h>
#include <vector>

#include "armbat/a32_machine.h"
#include "armbat/guest_arena.h"
#include "armbat/guest_pthread.h"
#include "armbat/hle.h"
#include "armbat/log.h"

namespace {

using armbat::A32Machine;

constexpr std::uint32_t kTrap = 0x00100000;
constexpr std::uint32_t kWords = 0x00110000;
constexpr std::uint32_t kStacks = 0x00200000;
constexpr std::uint32_t kStubs = 0x00d00000;
constexpr int kThreads = 4;
constexpr std::uint32_t kBusy = 16;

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
    bool Done(std::chrono::milliseconds limit = std::chrono::milliseconds(0)) {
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

struct World {
    armbat::GuestArena arena;
    std::vector<std::unique_ptr<A32Machine>> machines;
    std::unique_ptr<armbat::HleRegistry> hle;
    std::unique_ptr<armbat::GuestPthread> pthread;
    std::vector<std::unique_ptr<Worker>> workers;
    std::array<std::uint32_t, kThreads> results{};
    std::uint32_t init = 0, lock = 0, trylock = 0, unlock = 0;

    bool Build() {
        arena.Map(kTrap, 0x1000);
        arena.Map(kWords, 0x1000);
        arena.Map(kStacks, kThreads * 0x1000);
        *reinterpret_cast<std::uint32_t*>(arena.Ptr(kTrap)) = 0xEFFFFFFF;
        for (int i = 0; i < kThreads; ++i) {
            machines.push_back(std::make_unique<A32Machine>(arena));
            machines[i]->SetReturnTrap(kTrap);
            machines[i]->SetSp(kStacks + 0x1000 * static_cast<std::uint32_t>(i + 1) - 0x100);
            workers.push_back(std::make_unique<Worker>());
        }
        hle = std::make_unique<armbat::HleRegistry>(*machines[0], arena, kStubs);
        pthread = std::make_unique<armbat::GuestPthread>(*hle);
        armbat::GuestThreadConfig config;
        config.main_machine = machines[0].get();
        std::uint32_t pointer = 0;
        std::string error;
        if (!pthread->Install(config, &pointer, &error) || !hle->Prepare(&error)) {
            std::printf("%s\n", error.c_str());
            return false;
        }
        for (int i = 1; i < kThreads; ++i) {
            machines[i]->CopySvcHandlersFrom(*machines[0]);
        }
        init = hle->Resolve("pthread_mutex_init");
        lock = hle->Resolve("pthread_mutex_lock");
        trylock = hle->Resolve("pthread_mutex_trylock");
        unlock = hle->Resolve("pthread_mutex_unlock");
        return init != 0 && lock != 0 && trylock != 0 && unlock != 0;
    }
    std::uint32_t* Word(int mutex) { return reinterpret_cast<std::uint32_t*>(arena.Ptr(kWords + 0x40 * mutex)); }
    void Start(int thread, std::uint32_t function, int mutex) {
        workers[thread]->Start([this, thread, function, mutex] {
            results[thread] = machines[thread]->CallFunction(function, {kWords + 0x40 * static_cast<std::uint32_t>(mutex)});
        });
    }
    // How many threads sleep on a word: a requeue onto itself moves them all.
    long Sleepers(int mutex) {
        return ::syscall(SYS_futex, Word(mutex), FUTEX_REQUEUE, 0, reinterpret_cast<void*>(static_cast<std::uintptr_t>(INT_MAX)),
                         Word(mutex), 0);
    }
};

struct Mutex {
    bool recursive = false;
    int owner = -1;
    int depth = 0;
    std::vector<int> waiters;
};

constexpr std::chrono::seconds kLong{10};

std::string Locks(World& world, prop::Random& random) {
    std::array<Mutex, 2> mutexes;
    std::array<int, kThreads> waits{-1, -1, -1, -1};
    std::string story;
    std::string broke;
    for (int i = 0; i < 2; ++i) {
        // The static initialisers of bionic: the type sits in the top two bits.
        mutexes[i].recursive = random.Chance(50);
        *world.Word(i) = mutexes[i].recursive ? 0x4000 : 0;
    }
    const auto name = [](int thread, const char* what, int mutex) {
        return " thread " + std::to_string(thread) + what + std::to_string(mutex) + ";";
    };
    const auto unlock = [&](int thread, int which) {
        Mutex& mutex = mutexes[which];
        story += name(thread, " unlocks ", which);
        world.Start(thread, world.unlock, which);
        if (!world.workers[thread]->Done(kLong) || world.results[thread] != 0) {
            broke = "an unlock does not return 0";
            return;
        }
        if (mutex.depth-- > 1) {
            return;
        }
        mutex.owner = -1;
        if (mutex.waiters.empty()) {
            return;
        }
        const auto end = std::chrono::steady_clock::now() + kLong;
        while (mutex.owner < 0) {
            for (std::size_t i = 0; i < mutex.waiters.size() && mutex.owner < 0; ++i) {
                if (world.workers[mutex.waiters[i]]->Done()) {
                    mutex.owner = mutex.waiters[i];
                    mutex.waiters.erase(mutex.waiters.begin() + static_cast<std::ptrdiff_t>(i));
                }
            }
            if (mutex.owner < 0 && std::chrono::steady_clock::now() > end) {
                broke = "mutex " + std::to_string(which) + " is free and " + std::to_string(mutex.waiters.size()) +
                        " threads still sleep on it";
                return;
            }
            std::this_thread::yield();
        }
        mutex.depth = 1;
        waits[mutex.owner] = -1;
        if (world.results[mutex.owner] != 0) {
            broke = "a lock that waited returned " + std::to_string(world.results[mutex.owner]);
        }
    };

    const int steps = 6 + static_cast<int>(random.Below(30));
    for (int step = 0; step < steps && broke.empty(); ++step) {
        const int thread = static_cast<int>(random.Below(kThreads));
        const int which = static_cast<int>(random.Below(2));
        Mutex& mutex = mutexes[which];
        if (waits[thread] >= 0) {
            continue;
        }
        const bool mine = mutex.owner == thread;
        const std::uint32_t kind = random.Below(5);
        if (kind == 0) {
            story += name(thread, " tries ", which);
            world.Start(thread, world.trylock, which);
            const bool gets = mutex.owner < 0 || (mine && mutex.recursive);
            if (!world.workers[thread]->Done(kLong)) {
                broke = "a trylock sleeps";
            } else if (world.results[thread] != (gets ? 0 : kBusy)) {
                broke = "a trylock returned " + std::to_string(world.results[thread]);
            } else if (gets) {
                mutex.owner = thread;
                ++mutex.depth;
            }
        } else if (kind <= 2) {
            if (mine && !mutex.recursive) {
                continue;  // it would wait for itself for ever
            }
            // Two threads that wait for each other never end: a thread that
            // holds a mutex waits for no other one.
            if (!mine && mutex.owner >= 0 && mutexes[1 - which].owner == thread) {
                continue;
            }
            story += name(thread, " locks ", which);
            world.Start(thread, world.lock, which);
            if (mutex.owner < 0 || mine) {
                if (!world.workers[thread]->Done(kLong)) {
                    broke = mine ? "the owner of a recursive mutex waits for itself" : "a free mutex cannot be locked";
                } else if (world.results[thread] != 0) {
                    broke = "a lock returned " + std::to_string(world.results[thread]);
                }
                mutex.owner = thread;
                ++mutex.depth;
            } else {
                mutex.waiters.push_back(thread);
                waits[thread] = which;
                const auto end = std::chrono::steady_clock::now() + kLong;
                while (world.Sleepers(which) < static_cast<long>(mutex.waiters.size())) {
                    if (world.workers[thread]->Done() || std::chrono::steady_clock::now() > end) {
                        broke = "a lock of a mutex that is held does not wait";
                        break;
                    }
                    std::this_thread::yield();
                }
            }
        } else if (mine) {
            unlock(thread, which);
        }
    }
    for (int which = 0; which < 2; ++which) {
        while (broke.empty() && mutexes[which].owner >= 0) {
            unlock(mutexes[which].owner, which);
        }
    }
    if (!broke.empty()) {
        // Let the sleepers go, so that the next case has its threads.
        for (int tries = 0; tries < 10000; ++tries) {
            bool busy = false;
            for (int which = 0; which < 2; ++which) {
                *world.Word(which) = 0;
                ::syscall(SYS_futex, world.Word(which), FUTEX_WAKE, INT_MAX, nullptr, nullptr, 0);
            }
            for (const auto& worker : world.workers) {
                busy = busy || !worker->Done(std::chrono::milliseconds(1));
            }
            if (!busy) {
                break;
            }
        }
        return broke + "; steps:" + story;
    }
    return "";
}

}  // namespace

int main() {
    armbat::LogSetLevels(armbat::LogLevel::Off, armbat::LogLevel::Off);
    World world;
    if (!world.arena.Ok() || !world.Build()) {
        std::printf("no guest\n");
        return 1;
    }
    prop::Check("mutexes of four threads", 400, [&](prop::Random& random) { return Locks(world, random); });
    return prop::Finish();
}
