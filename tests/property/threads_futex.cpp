// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// clone, the thread id words and futex (runtime/src/kernel/guest_kernel.cpp)
// against a model of the words and of who sleeps on them. The orders of start,
// detach, end and reuse are stepped by hand on real threads, one at a time.
//   - clone stores the id before the child runs, and a word an ended thread
//     cleared stays clear (229a08d: the parent stored it after the child's end
//     and the join waited for ever);
//   - an ended thread clears its own word once and no other (229a08d: a zero
//     landed in the memory of a thread that took over an unmapped stack);
//   - whoever sleeps in a join wakes up, a detached thread's too;
//   - futex reads the arguments the operation has, and no others (4ea3289:
//     requeue counts taken for pointers, junk in unused registers for EFAULT).
#include "property.h"

#include <array>
#include <atomic>
#include <cerrno>
#include <climits>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <linux/futex.h>
#include <memory>
#include <mutex>
#include <string>
#include <sys/syscall.h>
#include <thread>
#include <time.h>
#include <unistd.h>
#include <vector>

#include "armbat/a32_machine.h"
#include "armbat/guest_arena.h"
#include "armbat/guest_kernel.h"
#include "armbat/log.h"

namespace {

using armbat::A32Machine;
using armbat::GuestKernel;
using CloneStart = GuestKernel::CloneStart;

constexpr std::uint32_t kCode = 0x00100000;  // svc 1; svc 0; bx lr
constexpr std::uint32_t kThumbCode = kCode + 0x10;
constexpr std::uint32_t kTrap = kCode + 0x20;
constexpr std::uint32_t kStacks = 0x00200000;
constexpr std::uint32_t kWords = 0x00300000;
constexpr std::uint32_t kNowhere = 0x00800000;
constexpr int kThreads = 4;
constexpr int kWordCount = 6;

constexpr std::uint32_t kCloneVm = 0x100, kSettls = 0x80000, kParentSettid = 0x100000, kChildCleartid = 0x200000,
                        kChildSettid = 0x1000000;

thread_local std::array<std::uint32_t, 13> t_registers;
thread_local A32Machine::GuestContext t_at_call;

// One host thread that does what it is told, one job at a time.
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
    // False when the job is still not done after ten seconds.
    bool Wait() {
        std::unique_lock lock(mutex_);
        return changed_.wait_for(lock, std::chrono::seconds(10), [this] { return !busy_; });
    }
    void Do(std::function<void()> job) {
        Start(std::move(job));
        std::unique_lock lock(mutex_);
        changed_.wait(lock, [this] { return !busy_; });
    }

private:
    void Loop() {
        for (;;) {
            std::unique_lock lock(mutex_);
            changed_.wait(lock, [this] { return busy_; });
            const std::function<void()> job = std::move(job_);
            lock.unlock();
            if (!job) {
                return;
            }
            job();
            lock.lock();
            busy_ = false;
            lock.unlock();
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
    std::unique_ptr<GuestKernel> kernel;
    std::vector<std::unique_ptr<Worker>> workers;

    bool Build() {
        if (!arena.Map(kCode, 0x1000) || !arena.Map(kStacks, kThreads * 0x1000) || !arena.Map(kWords, 0x1000)) {
            return false;
        }
        const std::uint32_t arm[] = {0xEF000001, 0xEF000000, 0xE12FFF1E};
        const std::uint32_t thumb[] = {0xDF00DF01, 0x00004770};
        const std::uint32_t trap = 0xEFFFFFFF;
        std::memcpy(arena.Ptr(kCode), arm, sizeof arm);
        std::memcpy(arena.Ptr(kThumbCode), thumb, sizeof thumb);
        std::memcpy(arena.Ptr(kTrap), &trap, 4);
        for (int i = 0; i < kThreads; ++i) {
            machines.push_back(std::make_unique<A32Machine>(arena));
            A32Machine& machine = *machines.back();
            machine.SetReturnTrap(kTrap);
            machine.SetSp(kStacks + 0x1000 * (i + 1) - 0x100);
            workers.push_back(std::make_unique<Worker>());
        }
        machines[0]->AddSvcHandler([](std::uint32_t svc, A32Machine& machine) {
            if (svc != 1) {
                return false;
            }
            A32Machine::GuestContext context = machine.SaveContext();
            std::copy(t_registers.begin(), t_registers.end(), context.regs.begin());
            machine.RestoreContext(context);
            t_at_call = context;
            return true;
        });
        kernel = std::make_unique<GuestKernel>(*machines[0], arena);
        std::string error;
        if (!kernel->Prepare(&error)) {
            return false;
        }
        for (int i = 1; i < kThreads; ++i) {
            machines[i]->CopySvcHandlersFrom(*machines[0]);
        }
        return true;
    }

    std::uint32_t* Word(int i) { return reinterpret_cast<std::uint32_t*>(arena.Ptr(kWords + 0x40 * i)); }

    // A system call of guest thread `i`, on the host thread that is it.
    std::int32_t Call(int i, std::uint32_t number, std::array<std::uint32_t, 6> args, bool thumb = false) {
        t_registers = {};
        std::copy(args.begin(), args.end(), t_registers.begin());
        t_registers[7] = number;
        return static_cast<std::int32_t>(machines[i]->CallFunction(thumb ? kThumbCode | 1 : kCode, {}));
    }

    // How many threads sleep on a word: a requeue onto itself moves them all.
    // Only a sleeper with the same `flag` counts: a private futex is another one.
    long Sleepers(int word, int flag) {
        return ::syscall(SYS_futex, Word(word), FUTEX_REQUEUE | flag, 0,
                         reinterpret_cast<void*>(static_cast<std::uintptr_t>(INT_MAX)), Word(word), 0);
    }
    // False when they still do not sleep after five seconds.
    bool WaitForSleepers(int word, long count, int flag) {
        const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (Sleepers(word, flag) < count) {
            if (std::chrono::steady_clock::now() > end) {
                return false;
            }
            std::this_thread::yield();
        }
        return true;
    }
};

// --- the thread id words -----------------------------------------------------

struct Guest {
    bool runs = false;
    std::uint32_t tid = 0;
    int clear = -1;  // the word its end clears
    int join = -1;   // the word a join of it sleeps on
};

std::string TidWords(World& world, prop::Random& random) {
    std::array<Guest, kThreads> guests;
    std::array<std::uint32_t, kWordCount> model{};
    std::string story;
    std::string broke;
    std::array<std::uint32_t, kThreads> tids{};
    for (int i = 0; i < kThreads; ++i) {
        world.workers[i]->Do([&, i] { tids[i] = static_cast<std::uint32_t>(::gettid()); });
    }
    for (int i = 0; i < kWordCount; ++i) {
        model[i] = *world.Word(i) = 0x1000u + static_cast<std::uint32_t>(i);
    }
    guests[0].runs = true;
    const auto broken = [&](const std::string& what) {
        if (broke.empty()) {
            broke = what;
        }
    };
    const auto check = [&](const std::string& step) {
        story += " " + step + ";";
        for (int i = 0; i < kWordCount; ++i) {
            if (*world.Word(i) != model[i]) {
                broken("word " + std::to_string(i) + " is " + std::to_string(*world.Word(i)) + ", not " +
                       std::to_string(model[i]));
            }
        }
    };
    // The end of a guest thread, on its own host thread.
    const auto end = [&](int i) {
        world.kernel->FinishThread();
        if (guests[i].clear >= 0) {
            model[guests[i].clear] = 0;
        }
        guests[i] = {};
    };

    const int steps = 4 + static_cast<int>(random.Below(12));
    for (int step = 0; step < steps && broke.empty(); ++step) {
        std::vector<int> running;
        std::vector<int> free;
        for (int i = 0; i < kThreads; ++i) {
            (guests[i].runs ? running : free).push_back(i);
        }
        const int one = random.Pick(running);
        switch (random.Below(4)) {
        case 0:
        case 1: {  // clone
            if (free.empty()) {
                break;
            }
            const int child = random.Pick(free);
            // Two threads never share a word here: the words would tell less.
            const int word = static_cast<int>(random.Below(kWordCount));
            bool taken = false;
            for (const Guest& guest : guests) {
                taken = taken || (guest.runs && (guest.clear == word || guest.join == word));
            }
            if (taken) {
                break;
            }
            const bool parent_settid = random.Chance(70);
            const bool child_settid = random.Chance(40);
            const bool cleartid = random.Chance(80);
            const bool settls = random.Chance(70);
            const bool thumb = random.Chance(50);
            const int parent_word = random.Chance(70) ? word : static_cast<int>(random.Below(kWordCount));
            // Its whole life may be over before clone returns to the parent.
            const bool short_life = random.Chance(40);
            const std::uint32_t tls = random.Word();
            const std::uint32_t stack = kStacks + 0x1000 * static_cast<std::uint32_t>(child + 1) - 8 * random.Below(16);
            const std::uint32_t flags = kCloneVm | (parent_settid ? kParentSettid : 0) | (child_settid ? kChildSettid : 0) |
                                        (cleartid ? kChildCleartid : 0) | (settls ? kSettls : 0);
            world.machines[one]->SetTlsBase(0x5000u + static_cast<std::uint32_t>(one));
            world.machines[one]->SetBlockedSignals(random.Next());
            const std::uint64_t mask = world.machines[one]->BlockedSignals();
            CloneStart got;
            A32Machine::GuestContext at_call;
            world.kernel->SetThreadSpawner([&](const CloneStart& start) {
                got = start;
                at_call = t_at_call;
                world.workers[child]->Do([&] {
                    world.kernel->PrepareThread(start);
                    guests[child] = {true, tids[child], cleartid ? word : -1, cleartid ? word : -1};
                    for (const std::uint32_t address : {parent_settid ? parent_word : -1, child_settid ? word : -1}) {
                        if (address != ~0u) {
                            model[address] = tids[child];
                        }
                    }
                    if (short_life) {
                        end(child);
                    }
                });
                return tids[child];
            });
            std::int32_t result = 0;
            world.workers[one]->Do([&] {
                result = world.Call(one, 120, {flags, stack, kWords + 0x40 * static_cast<std::uint32_t>(parent_word), tls,
                                               kWords + 0x40 * static_cast<std::uint32_t>(word), random.Word()}, thumb);
            });
            check("thread " + std::to_string(one) + " clones " + std::to_string(child) + " with flags " +
                  std::to_string(flags >> 16) + " word " + std::to_string(word) + (short_life ? ", which ends at once" : ""));
            if (result != static_cast<std::int32_t>(tids[child])) {
                broken("clone returned " + std::to_string(result) + ", not the thread id");
            }
            // What the child starts with: the parent's registers, but r0, sp and pc.
            for (int i = 1; i < 13; ++i) {
                if (got.regs[i] != at_call.regs[i]) {
                    broken("a new thread starts with another r" + std::to_string(i));
                }
            }
            if (got.regs[0] != 0 || got.regs[13] != stack || got.sp != stack || got.thumb != thumb ||
                got.tls != (settls ? tls : 0x5000u + static_cast<std::uint32_t>(one)) || got.blocked_signals != mask ||
                (got.entry & ~1u) != (thumb ? kThumbCode + 4 : kCode + 8)) {
                broken("a new thread starts with the wrong r0, stack, thread pointer, mask or pc");
            }
            break;
        }
        case 2: {  // detach: the thread takes its word back, and its memory goes to someone else
            if (guests[one].clear < 0 || one == 0) {
                break;
            }
            world.workers[one]->Do([&] { world.Call(one, 256, {0, 0, 0, 0, 0, 0}); });
            guests[one].clear = -1;
            const int word = guests[one].join;
            model[word] = *world.Word(word) = random.Chance(50) ? 0 : random.Word();
            check("thread " + std::to_string(one) + " detaches, word " + std::to_string(word) + " is reused");
            break;
        }
        default: {  // the end, perhaps with a join waiting for it
            if (one == 0) {
                break;
            }
            const int word = guests[one].join;
            const std::uint32_t seen = word < 0 ? 0 : model[word];
            // The joiner went to sleep on the value from before a detach.
            const bool joined = word >= 0 && seen != 0 && random.Chance(60);
            const bool detached = joined && guests[one].clear < 0;
            const int joiner = free.empty() ? -1 : free[0];
            if (joined && joiner >= 0) {
                world.workers[joiner]->Start([&world, joiner, word, seen, detached] {
                    // Atomic: the end of the other thread writes it at any time.
                    while (__atomic_load_n(world.Word(word), __ATOMIC_ACQUIRE) == seen) {
                        world.Call(joiner, 240, {kWords + 0x40 * static_cast<std::uint32_t>(word),
                                                 FUTEX_WAIT, seen, 0, 0, 0});  // as bionic joins: not private
                        if (detached) {
                            break;  // awake is all this one asks for
                        }
                    }
                });
                if (!world.WaitForSleepers(word, 1, 0)) {
                    broken("a join does not sleep");
                }
            }
            world.workers[one]->Do([&] { end(one); });
            if (joined && joiner >= 0 && !world.workers[joiner]->Wait()) {
                broken("the join of an ended thread still sleeps");
                ::syscall(SYS_futex, world.Word(word), FUTEX_WAKE, INT_MAX, nullptr, nullptr, 0);
                __atomic_store_n(world.Word(word), seen + 1, __ATOMIC_RELEASE);
                ::syscall(SYS_futex, world.Word(word), FUTEX_WAKE, INT_MAX, nullptr, nullptr, 0);
                world.workers[joiner]->Wait();
            }
            check("thread " + std::to_string(one) + " ends" + (joined ? ", joined" : ""));
            break;
        }
        }
    }
    for (int i = 0; i < kThreads; ++i) {
        if (guests[i].runs) {
            world.workers[i]->Do([&] { end(i); });
            check("thread " + std::to_string(i) + " ends");
        }
    }
    return broke.empty() ? "" : broke + "; steps:" + story;
}

// --- futex -------------------------------------------------------------------

std::string Futex(World& world, prop::Random& random) {
    const int kind = random.Chance(50) ? FUTEX_PRIVATE_FLAG : 0;
    // Up to three threads sleep on word 0, up to one on word 1.
    std::array<long, 2> sleeps{static_cast<long>(random.Below(3)), static_cast<long>(random.Below(2))};
    std::uint32_t* const words[2] = {world.Word(0), world.Word(1)};
    for (std::uint32_t* const word : words) {
        *word = random.Word();
    }
    const std::uint32_t before[2] = {*words[0], *words[1]};
    bool asleep = true;
    int worker = 1;
    for (int word = 0; word < 2; ++word) {
        for (long i = 0; i < sleeps[word]; ++i, ++worker) {
            world.workers[worker]->Start([&world, worker, word, kind, value = before[word], junk = random.Word()] {
                world.Call(worker, 240, {kWords + 0x40 * static_cast<std::uint32_t>(word), FUTEX_WAIT | kind,
                                         value, 0, junk, junk});
            });
        }
        asleep = asleep && world.WaitForSleepers(word, sleeps[word], kind);
    }

    const std::uint32_t at[2] = {kWords, kWords + 0x40};
    const std::uint32_t wake = random.Below(3);
    const std::uint32_t second = random.Below(3);
    std::array<std::uint32_t, 6> args{};
    long expect = 0;
    std::uint32_t after = before[1];
    std::array<long, 2> left = sleeps;
    const auto wake_from = [&](int word, std::uint32_t count) {
        const long woken = std::min<long>(left[word], count);
        left[word] -= woken;
        return woken;
    };
    std::string what;
    switch (random.Below(5)) {
    case 0:  // three arguments; the rest is what the registers hold
        args = {at[0], FUTEX_WAKE | kind, wake, random.Word(), random.Word(), random.Word()};
        // The host's kernel wakes one for a count of zero.
        expect = wake_from(0, std::max(wake, 1u));
        what = "wake";
        break;
    case 1:
    case 2: {
        const bool same = random.Chance(75);
        const std::uint32_t value = same ? before[0] : before[0] + 1;
        args = {at[0], FUTEX_CMP_REQUEUE | kind, wake, second, at[1], value};
        if (same) {
            expect = wake_from(0, wake);
            const long moved = std::min<long>(left[0], second);
            left[0] -= moved;
            left[1] += moved;
            expect += moved;
        } else {
            expect = -EAGAIN;
        }
        what = "requeue " + std::to_string(second);
        break;
    }
    case 3: {
        const std::uint32_t op = random.Below(5);
        const std::uint32_t compare = random.Below(6);
        const bool shift = random.Chance(20);
        const std::int32_t operand = shift ? static_cast<std::int32_t>(random.Below(31))
                                           : static_cast<std::int32_t>(random.Below(4096)) - 2048;
        const std::int32_t against = random.Chance(50) && before[1] < 2048 ? static_cast<std::int32_t>(before[1])
                                                                          : static_cast<std::int32_t>(random.Below(4096)) - 2048;
        args = {at[0], FUTEX_WAKE_OP | kind, 1 + wake, 1 + second, at[1],
                ((op | (shift ? 8u : 0u)) << 28) | (compare << 24) | ((static_cast<std::uint32_t>(operand) & 0xfff) << 12) |
                    (static_cast<std::uint32_t>(against) & 0xfff)};
        const std::uint32_t old = before[1];
        const auto with = shift ? 1u << operand : static_cast<std::uint32_t>(operand);
        after = op == 0 ? with : op == 1 ? old + with : op == 2 ? old | with : op == 3 ? old & ~with : old ^ with;
        const auto signed_old = static_cast<std::int32_t>(old);
        const bool holds = compare == 0   ? signed_old == against
                           : compare == 1 ? signed_old != against
                           : compare == 2 ? signed_old < against
                           : compare == 3 ? signed_old <= against
                           : compare == 4 ? signed_old > against
                                          : signed_old >= against;
        expect = wake_from(0, 1 + wake);
        if (holds) {
            expect += wake_from(1, 1 + second);
        }
        what = "wake with operation " + std::to_string(op) + " compare " + std::to_string(compare);
        break;
    }
    default:  // a wait on a value that is not there, or on a word that is not
        args = {at[0], FUTEX_WAIT | kind, before[0] + 1, 0, random.Word(), random.Word()};
        expect = -EAGAIN;
        if (random.Chance(30)) {
            args[0] = kNowhere;
            expect = -EFAULT;
        }
        what = "wait";
        break;
    }
    std::int32_t result = 0;
    world.workers[0]->Do([&] { result = world.Call(0, 240, args); });
    std::string broke;
    if (!asleep) {
        broke = "found a wait that does not sleep";
    } else if (result != expect) {
        broke = "returned " + std::to_string(result) + ", not " + std::to_string(expect);
    } else if (*words[0] != before[0] || *words[1] != after) {
        broke = "left " + std::to_string(*words[1]) + " in the second word, not " + std::to_string(after);
    } else if (world.Sleepers(0, kind) != left[0] || world.Sleepers(1, kind) != left[1]) {
        broke = "left " + std::to_string(world.Sleepers(0, kind)) + " and " + std::to_string(world.Sleepers(1, kind)) + " asleep, not " +
                std::to_string(left[0]) + " and " + std::to_string(left[1]);
    }
    // Everyone up again for the next case.
    for (int i = 1; i < worker; ++i) {
        for (std::uint32_t* const word : words) {
            ::syscall(SYS_futex, word, FUTEX_WAKE | kind, INT_MAX, nullptr, nullptr, 0);
        }
        world.workers[i]->Wait();
    }
    return broke.empty() ? "" : "a " + what + " of " + std::to_string(wake) + " with " + std::to_string(sleeps[0]) + " and " +
                                    std::to_string(sleeps[1]) + " asleep " + broke;
}

}  // namespace

int main() {
    armbat::LogSetLevels(armbat::LogLevel::Off, armbat::LogLevel::Off);
    World world;
    if (!world.Build()) {
        std::printf("FAIL: no guest\n");
        return 1;
    }
    prop::Check("thread id words", 500, [&](prop::Random& random) { return TidWords(world, random); });
    prop::Check("futex", 500, [&](prop::Random& random) { return Futex(world, random); });
    world.workers.clear();
    return prop::Finish();
}
