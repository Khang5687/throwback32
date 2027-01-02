// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// Signals for a guest thread that is out of guest code: inside a library call
// (Java, a platform wait), or a platform thread between two calls on a borrowed
// context. A collector stops every thread and waits for each one's handler, so
// a proxy runs it at once (8d7617f: it waited for the call to return;
// 71dcdc1: it went to the parked lender while the borrower ran on). Whatever
// is sent when, on real threads whose steps are ordered by hand:
//   - each signal's handler runs once, while the call is still open;
//   - its frame holds the registers and the mask of the interrupted thread;
//   - no guest code of that thread runs before the handler is done, and the
//     call's results, the registers and the stack are as the call left them.
#include "property.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>

#include "armbat/a32_machine.h"
#include "armbat/guest_arena.h"
#include "armbat/guest_kernel.h"
#include "armbat/guest_modules.h"
#include "armbat/guest_pthread.h"
#include "armbat/guest_signal.h"
#include "armbat/log.h"

namespace {

using armbat::A32Machine;
using Context = A32Machine::GuestContext;

constexpr std::uint32_t kMain = 0x00100000;           // svc 4; svc 1; svc 3; bx lr
constexpr std::uint32_t kCallback = kMain + 0x20;     // svc 5; bx lr
constexpr std::uint32_t kHandler = kMain + 0x30;      // svc 2; svc 6; bx lr
constexpr std::uint32_t kRestorer = kMain + 0x40;     // mov r7, #173; svc 0
constexpr std::uint32_t kCodeEnd = kMain + 0x50;
constexpr std::uint32_t kTrap = kMain + 0x60;
constexpr std::uint32_t kNothing = kMain + 0x70;      // bx lr
constexpr std::uint32_t kStackLow = 0x00200000;
constexpr std::uint32_t kStackTop = 0x00220000;
constexpr std::uint32_t kAlt = 0x00300000;
constexpr std::uint32_t kAltSize = 0x10000;
constexpr std::uint32_t kTls = 0x00400000;

constexpr std::uint32_t kSiginfo = 4, kHasRestorer = 0x04000000, kOnstack = 0x08000000, kNodefer = 0x40000000;
constexpr std::uint32_t kFlags = 0xf80f0000;  // N Z C V Q and GE

constexpr std::uint64_t Bit(int signal) { return 1ull << (signal - 1); }

std::string Hex(std::uint64_t value) {
    char text[24];
    std::snprintf(text, sizeof text, "0x%llx", static_cast<unsigned long long>(value));
    return text;
}

// One host thread that does one job at a time.
class Worker {
public:
    Worker() : thread_([this] { Loop(); }) {}
    ~Worker() {
        Do(nullptr);
        thread_.join();
    }
    void Do(std::function<void()> job) {
        std::unique_lock lock(mutex_);
        const bool last = !job;
        job_ = std::move(job);
        busy_ = true;
        changed_.notify_all();
        changed_.wait(lock, [&] { return !busy_ || last; });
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

struct Features {
    bool mask = false;  // a handler changes the mask in its frame
    bool vfp = false;   // the frame's d8-d15 are looked at
};

// The thread's registers when it left guest code, and what the call made of
// them. A proxy interrupts the first, a safe point after the call the second.
struct Open {
    Context before;
    Context after;
};

constexpr int kSignals[] = {SIGHUP, SIGALRM, SIGTERM, SIGPWR, SIGXCPU, 34};

struct Plan {
    std::uint32_t flags = 0;
    std::uint64_t mask = 0;
    int resend = 0;              // its first run sends this one too
    std::uint64_t new_mask = 0;  // what it puts in its frame
    bool changes_mask = false;
};

class Guest {
public:
    Guest(armbat::GuestArena& arena, bool borrowed) : arena_(arena), owner_(arena), borrowed_(borrowed) {
        owner_.SetReturnTrap(kTrap);
        owner_.SetSp(kStackTop);
        owner_.SetTlsBase(kTls);
        owner_.AddSvcHandler([this](std::uint32_t svc, A32Machine& machine) { return Svc(svc, machine); });
        kernel_ = std::make_unique<armbat::GuestKernel>(owner_, arena_);
        std::string error;
        if (!kernel_->Prepare(&error)) {
            std::printf("kernel: %s\n", error.c_str());
        }
        owner_.SetSafePointHandler(&armbat::DeliverGuestSignals);
        target_ = static_cast<std::uint32_t>(::gettid());
        if (borrowed_) {
            lender_ = std::make_unique<A32Machine>(arena_);
            lender_->SetTlsBase(kTls);
            lender_thread_ = std::make_unique<Worker>();
            lender_thread_->Do([this] {
                target_ = static_cast<std::uint32_t>(::gettid());
                armbat::RegisterLiveGuestThread(*lender_);
            });
            owner_.EnableEntryGate(&armbat::StartGuestSignalProxy);
            armbat::SetGuestSignalRedirect([this](A32Machine& machine) { return &machine == lender_.get() ? &owner_ : nullptr; });
        }
        armbat::RegisterLiveGuestThread(owner_);
    }
    ~Guest() {
        armbat::UnregisterLiveGuestThread(owner_);
        if (borrowed_) {
            armbat::SetGuestSignalRedirect(nullptr);
            armbat::UnregisterLiveGuestThread(*lender_);
            owner_.CloseEntryGate();
        }
    }

    std::string Run(prop::Random& random, const Features& features) {
        random_ = &random;
        features_ = features;
        broke_.clear();
        story_.clear();
        open_.clear();
        ops_ = 3 + static_cast<int>(random.Below(8));
        for (int signal = 1; signal <= 64; ++signal) {
            sent_[signal] = entered_[signal] = 0;
            exact_[signal] = true;
            armbat::SetGuestSignalAction(signal, {});
        }
        const auto any_mask = [&] {
            std::uint64_t mask = 0;
            for (const int signal : kSignals) {
                mask |= random.Chance(25) ? Bit(signal) : 0;
            }
            return mask;
        };
        for (const int signal : kSignals) {
            Plan& plan = plans_[signal];
            plan = {};
            plan.flags = kSiginfo | kHasRestorer | (random.Chance(30) ? kOnstack : 0) | (random.Chance(20) ? kNodefer : 0);
            plan.mask = any_mask();
            plan.resend = !features.mask && random.Chance(25) ? kSignals[random.Below(std::size(kSignals))] : 0;
            plan.changes_mask = features.mask && random.Chance(50);
            plan.new_mask = any_mask();
            armbat::GuestSigaction action;
            action.handler = kHandler;
            action.flags = plan.flags;
            action.restorer = kRestorer;
            action.mask = plan.mask;
            armbat::SetGuestSignalAction(signal, action);
        }
        mask_ = any_mask();
        owner_.SetBlockedSignals(mask_);
        owner_.SetSignalAltStack(random.Chance(50) ? A32Machine::AltStack{kAlt, kAltSize, 0} : A32Machine::AltStack{});
        owner_.ClearError();
        const int calls = 1 + static_cast<int>(random.Below(3));
        for (int call = 0; call < calls && Fine(); ++call) {
            if (borrowed_ && random.Chance(60)) {
                Send();  // it is in Java: nobody runs its machine
            }
            Tell("call");
            const std::uint32_t result = owner_.CallFunction(kMain, {});
            {
                const std::lock_guard lock(mutex_);
                open_.clear();
            }
            if (!owner_.LastError().empty()) {
                Broke("the call ended with: " + owner_.LastError());
            } else if (result != result_) {
                Broke("the call returned " + Hex(result) + ", not " + Hex(result_));
            }
        }
        // The proxies are done with the machine before anything is taken apart.
        if (borrowed_ && Fine()) {
            Idle();
            owner_.CallFunction(kNothing, {});
        }
        // A handler on the way out may have blocked what still waits: that one is not lost.
        const std::uint64_t left = features.mask ? owner_.PendingSignals() & owner_.BlockedSignals() : 0;
        if (features.mask) {
            owner_.SetBlockedSignals(0);
            while (owner_.TakePendingSignal() != 0) {
            }
        }
        for (const int signal : kSignals) {
            const std::uint32_t sent = sent_[signal];
            const std::uint32_t runs = entered_[signal] + ((left & Bit(signal)) != 0 ? 1 : 0);
            if (Fine() && (runs > sent || (sent != 0 && runs == 0) || (exact_[signal] && runs != sent))) {
                Broke("signal " + std::to_string(signal) + " was sent " + std::to_string(sent) + " times and ran " +
                      std::to_string(runs) + " times");
            }
        }
        const std::lock_guard lock(mutex_);
        return broke_.empty() ? "" : broke_ + "; steps:" + story_;
    }

private:
    bool Fine() {
        const std::lock_guard lock(mutex_);
        return broke_.empty();
    }
    void Broke(const std::string& what) {
        const std::lock_guard lock(mutex_);
        if (broke_.empty()) {
            broke_ = what;
        }
    }
    void Tell(const std::string& what) {
        const std::lock_guard lock(mutex_);
        story_ += " " + what + ";";
    }

    static std::string Differ(const Context& got, const Context& want, int registers, int from, int to) {
        for (int i = 0; i < registers; ++i) {
            if (got.regs[i] != want.regs[i]) {
                return "r" + std::to_string(i) + " is " + Hex(got.regs[i]) + ", not " + Hex(want.regs[i]);
            }
        }
        if (((got.cpsr ^ want.cpsr) & kFlags) != 0) {
            return "cpsr is " + Hex(got.cpsr) + ", not " + Hex(want.cpsr);
        }
        for (int i = from; i < to; ++i) {
            if (got.ext[i] != want.ext[i]) {
                return "s" + std::to_string(i) + " is " + Hex(got.ext[i]) + ", not " + Hex(want.ext[i]);
            }
        }
        return got.fpscr == want.fpscr ? "" : "fpscr is " + Hex(got.fpscr) + ", not " + Hex(want.fpscr);
    }

    // One signal from another thread, and mostly a wait for its handler.
    void Send() {
        const int signal = kSignals[random_->Below(std::size(kSignals))];
        const bool blocked = (mask_ & Bit(signal)) != 0;
        const bool wait = features_.mask || random_->Chance(60);
        Tell((wait ? "send " : "send without a wait ") + std::to_string(signal) + (blocked ? " (blocked)" : ""));
        {
            const std::lock_guard lock(mutex_);
            // Sent again while it is pending, it still runs once.
            exact_[signal] = exact_[signal] && wait && !(blocked && sent_[signal] != 0);
            ++sent_[signal];
        }
        int result = 0;
        sender_.Do([&] { result = armbat::SendGuestThreadSignal(target_, signal); });
        if (result != 0) {
            Broke("tkill answered " + std::to_string(result));
        }
        if (!wait || blocked) {
            return;
        }
        const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        for (;;) {
            {
                const std::lock_guard lock(mutex_);
                if (!broke_.empty() || entered_[signal] >= (exact_[signal] ? sent_[signal] : 1)) {
                    break;
                }
            }
            if (std::chrono::steady_clock::now() > end) {
                Broke("signal " + std::to_string(signal) + " waits for the thread to come back");
                break;
            }
            std::this_thread::yield();
        }
        if (features_.mask) {
            Idle(true);
        }
    }

    // Until no handler runs, and in a library call until its proxy is gone.
    void Idle(bool in_call = false) {
        const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while ((running_ != 0 || (in_call && !owner_.HostCallLendable())) && std::chrono::steady_clock::now() < end) {
            std::this_thread::yield();
        }
    }

    bool Svc(std::uint32_t svc, A32Machine& machine) {
        switch (svc) {
        case 1:
        case 5:
            Library(machine, svc == 5);
            return true;
        case 2:
            Entered(machine);
            return true;
        case 3:
            After(machine);
            return true;
        case 4:
            Setup(machine);
            return true;
        case 6:
            --running_;
            return true;
        default:
            return false;
        }
    }

    void Alone(const char* where) {
        if (running_ != 0) {
            Broke(std::string(where) + " runs while a handler of its thread does");
        }
    }

    Context AnyRegisters(const Context& now) {
        Context context = now;
        for (int i = 0; i < 13; ++i) {
            context.regs[i] = random_->Word();
        }
        for (std::uint32_t& word : context.ext) {
            word = static_cast<std::uint32_t>(random_->Next());
        }
        context.cpsr = (now.cpsr & ~kFlags) | (random_->Word() & kFlags);
        context.fpscr = random_->Below(8) << 22 | random_->Below(16) << 28;
        return context;
    }

    void Setup(A32Machine& machine) {
        Alone("a call");
        Context context = AnyRegisters(machine.SaveContext());
        context.regs[13] = kStackTop - 8 * random_->Below(200);
        for (std::uint32_t at = context.regs[13]; at < kStackTop; at += 4) {
            const std::uint32_t word = random_->Word();
            std::memcpy(arena_.Ptr(at), &word, 4);
        }
        stack_.resize(kStackTop - context.regs[13]);
        std::memcpy(stack_.data(), arena_.Ptr(context.regs[13]), stack_.size());
        machine.RestoreContext(context);
        wanted_ = context;
    }

    // A library call: the thread is inside it while signals come.
    void Library(A32Machine& machine, bool callback) {
        Alone(callback ? "a callback" : "a call");
        Tell(callback ? "callback" : "library call");
        const Context before = machine.SaveContext();
        if (!callback) {
            if (const std::string wrong = Differ(before, wanted_, 15, 0, 64); !wrong.empty()) {
                Broke("before the library call, " + wrong);
            }
        }
        {
            const std::lock_guard lock(mutex_);
            open_.push_back({before, before});
        }
        const int count = static_cast<int>(random_->Below(4));
        for (int i = 0; i < count && ops_ > 0 && Fine(); ++i) {
            --ops_;
            if (random_->Chance(20)) {
                machine.CallNested(kCallback, {random_->Word(), random_->Word()});
                {
                    const std::lock_guard lock(mutex_);
                    open_.pop_back();
                }
                machine.RestoreContext(before);
            } else {
                Send();
            }
        }
        // What the library returns.
        Context after = before;
        if (random_->Chance(70)) {
            after.regs[0] = random_->Word();
            after.regs[1] = random_->Word();
            after.ext[0] = random_->Word();
        }
        {
            const std::lock_guard lock(mutex_);
            open_.back().after = after;
        }
        machine.RestoreContext(after);
        if (!callback) {
            wanted_ = after;
        }
        Tell("return");
    }

    // The first instruction after the library call.
    void After(A32Machine& machine) {
        Alone("the code after a library call");
        Context now = machine.SaveContext();
        if (const std::string wrong = Differ(now, wanted_, 15, 0, 64); !wrong.empty()) {
            Broke("after the library call, " + wrong);
        }
        if (std::memcmp(stack_.data(), arena_.Ptr(now.regs[13]), stack_.size()) != 0) {
            Broke("the stack changed during a library call");
        }
        if (machine.BlockedSignals() != mask_) {
            Broke("the mask is " + Hex(machine.BlockedSignals()) + " after the library call, not " + Hex(mask_));
        }
        // What was blocked is due now, on the thread itself.
        mask_ = 0;
        machine.SetBlockedSignals(0);
        now.regs[13] = kStackTop;
        now.regs[14] = kTrap;
        result_ = random_->Word();
        now.regs[0] = result_;
        machine.RestoreContext(now);
        const std::lock_guard lock(mutex_);
        open_.clear();
        open_.push_back({now, now});
        machine.Redispatch();
    }

    void Entered(A32Machine& machine) {
        ++running_;
        Context now = machine.SaveContext();
        const int signal = static_cast<int>(now.regs[0]);
        const std::uint32_t uc = now.regs[2];
        if (signal < 1 || signal > 64 || plans_[signal].flags == 0 || uc < kStackLow || uc > kAlt + kAltSize) {
            Broke("a handler starts with r0 " + Hex(now.regs[0]) + " and r2 " + Hex(uc));
            return;
        }
        const Plan& plan = plans_[signal];
        Context frame;
        std::uint64_t mask = 0;
        std::memcpy(frame.regs.data(), arena_.Ptr(uc + 0x20), 64);
        std::memcpy(&frame.cpsr, arena_.Ptr(uc + 0x60), 4);
        std::memcpy(&mask, arena_.Ptr(uc + 0x68), 8);
        std::memcpy(frame.ext.data(), arena_.Ptr(uc + 0xf0), 256);
        std::memcpy(&frame.fpscr, arena_.Ptr(uc + 0x1f0), 4);
        if (&machine == lender_.get()) {
            Broke("the parked lender runs the handler");
        }
        if (machine.TlsBase() != kTls) {
            Broke("a handler has another thread pointer");
        }
        int resend = 0;
        {
            const std::lock_guard lock(mutex_);
            resend = entered_[signal] == 0 ? plan.resend : 0;
            ++entered_[signal];
        }
        Tell("handler " + std::to_string(signal) + (&machine == &owner_ ? "" : " on a stand-in"));
        const std::uint32_t pc = frame.regs[15];
        const bool in_handler = pc >= kHandler && pc < kCodeEnd;
        const bool idle = [&] {
            const std::lock_guard lock(mutex_);
            return open_.empty();
        }();
        if (!in_handler && !idle && (pc < kMain + 4 || pc > kMain + 12) && pc != kCallback + 4 && pc != kCallback) {
            Broke("signal " + std::to_string(signal) + " interrupted the thread at " + Hex(pc));
        }
        if (!in_handler && !idle && pc != kCallback && pc != kMain + 4) {
            // The call it interrupted, by its stack pointer: a callback's calls
            // lie below, and a proxy may start just before they are popped.
            const Open open = [&] {
                const std::lock_guard lock(mutex_);
                for (std::size_t i = open_.size(); i > 0; --i) {
                    if (open_[i - 1].before.regs[13] == frame.regs[13]) {
                        return open_[i - 1];
                    }
                }
                return open_.back();
            }();
            const Context& want = &machine == &owner_ ? open.after : open.before;
            const bool whole = &machine == &owner_;
            const bool vfp = whole || features_.vfp;
            // d8-d15 are all of d0-d31 that a call keeps.
            if (const std::string wrong = Differ(frame, want, 15, vfp && !whole ? 16 : 0, whole ? 64 : vfp ? 32 : 0);
                !wrong.empty()) {
                Broke("in the frame of signal " + std::to_string(signal) + (whole ? "" : " during a library call") + ", " +
                      wrong);
            }
            if (mask != mask_) {
                Broke("the frame's mask is " + Hex(mask) + ", not the thread's " + Hex(mask_));
            }
        }
        if ((machine.BlockedSignals() & plan.mask) != plan.mask) {
            Broke("a handler runs without its mask");
        }
        if (plan.changes_mask && !in_handler) {
            std::memcpy(arena_.Ptr(uc + 0x68), &plan.new_mask, 8);
            mask_ = plan.new_mask;
        }
        if (resend != 0) {
            {
                const std::lock_guard lock(mutex_);
                exact_[resend] = false;
                ++sent_[resend];
            }
            armbat::SendGuestThreadSignal(target_, resend);
        }
        for (int i = 0; i < 13; ++i) {
            now.regs[i] = ~static_cast<std::uint32_t>(i);
        }
        now.ext.fill(0x55555555);
        machine.RestoreContext(now);
        // Time for the thread to run on, if nothing stops it.
        for (int i = 0; i < 3; ++i) {
            std::this_thread::yield();
        }
    }

    armbat::GuestArena& arena_;
    A32Machine owner_;
    bool borrowed_;
    std::unique_ptr<A32Machine> lender_;
    std::unique_ptr<Worker> lender_thread_;
    std::unique_ptr<armbat::GuestKernel> kernel_;
    std::uint32_t target_ = 0;
    Worker sender_;
    prop::Random* random_ = nullptr;
    Features features_;

    std::mutex mutex_;  // for what the proxies touch too
    std::string broke_;
    std::string story_;
    std::vector<Open> open_;
    std::array<std::uint32_t, 65> sent_{};
    std::array<std::uint32_t, 65> entered_{};
    std::array<bool, 65> exact_{};
    std::array<Plan, 65> plans_{};
    std::atomic<std::uint64_t> mask_{0};
    std::atomic<int> running_{0};

    int ops_ = 0;
    std::vector<std::uint8_t> stack_;
    Context wanted_;
    std::uint32_t result_ = 0;
};

// A platform thread ends while a proxy still takes a signal on its borrowed
// machine: closing the gate waits for the proxy, and the machine is freed right
// after it. The proxy once read the freed machine to wake the owner;
// ThreadSanitizer sees that in any order of the threads.
std::string Leaves(armbat::GuestArena& arena, prop::Random& random) {
    auto machine = std::make_unique<A32Machine>(arena);
    std::atomic<int> taken{0};
    const auto yields = random.Below(4);
    machine->SetSafePointHandler([&taken, yields](A32Machine& of) {
        for (std::uint32_t i = 0; i < yields; ++i) {
            std::this_thread::yield();
        }
        while (of.TakePendingSignal() != 0) {
            ++taken;
        }
    });
    machine->EnableEntryGate(&armbat::StartGuestSignalProxy);
    const int signal = kSignals[random.Below(std::size(kSignals))];
    Worker sender;
    sender.Do([&] {
        machine->RequestSignal(static_cast<std::uint32_t>(signal));
        armbat::StartGuestSignalProxy(*machine);
    });
    machine->CloseEntryGate();
    machine.reset();
    return taken == 1 ? "" : "the gate closed with signal " + std::to_string(signal) + " taken " + std::to_string(taken) + " times";
}

// The list of threads is in the log of every crash report: threads that wait in
// one place share a line, and none goes missing.
std::string Places(armbat::GuestArena& arena, prop::Random& random) {
    std::vector<std::unique_ptr<A32Machine>> machines;
    std::map<std::string, int> expected;
    const std::uint32_t count = 1 + random.Below(6);
    for (std::uint32_t i = 0; i < count; ++i) {
        machines.push_back(std::make_unique<A32Machine>(arena));
        Context context = machines.back()->SaveContext();
        context.regs[15] = kMain + 4 * random.Below(3);
        machines.back()->RestoreContext(context);
        ++expected[armbat::DescribeGuestAddress(context.regs[15])];
        armbat::RegisterLiveGuestThread(*machines.back());
    }
    const std::vector<std::string> lines = armbat::GuestThreadLocations();
    for (const auto& machine : machines) {
        armbat::UnregisterLiveGuestThread(*machine);
    }
    std::string all;
    for (const std::string& line : lines) {
        all += line + "\n";
    }
    if (lines.size() != expected.size() + 1) {
        return std::to_string(expected.size()) + " places in " + std::to_string(lines.size()) + " lines:\n" + all;
    }
    const std::string tid = " " + std::to_string(::gettid());
    for (const auto& [place, threads] : expected) {
        std::string want = ": " + std::to_string(threads) + (threads == 1 ? " thread, tid" : " threads, tid");
        for (int i = 0; i < threads; ++i) {
            want += tid;
        }
        if (std::none_of(lines.begin(), lines.end(), [&](const std::string& line) {
                return line.rfind("pc=" + place + " ", 0) == 0 && line.ends_with(want);
            })) {
            return "no line for the " + std::to_string(threads) + " at " + place + ":\n" + all;
        }
    }
    return "";
}

}  // namespace

int main() {
    armbat::LogSetLevels(armbat::LogLevel::Off, armbat::LogLevel::Off);
    armbat::GuestArena arena;
    if (!arena.Ok() || !arena.Map(kMain, 0x1000) || !arena.Map(kStackLow, kStackTop - kStackLow) ||
        !arena.Map(kAlt, kAltSize) || !arena.Map(kTls, 0x1000)) {
        std::printf("no guest memory\n");
        return 1;
    }
    armbat::InitGuestSignals(arena);
    const auto code = [&](std::uint32_t at, std::initializer_list<std::uint32_t> words) {
        std::memcpy(arena.Ptr(at), words.begin(), 4 * words.size());
    };
    code(kMain, {0xEF000004, 0xEF000001, 0xEF000003, 0xE12FFF1E});
    code(kCallback, {0xEF000005, 0xE12FFF1E});
    code(kHandler, {0xEF000002, 0xEF000006, 0xE12FFF1E});
    code(kRestorer, {0xE3A070AD, 0xEF000000});
    code(kTrap, {0xEFFFFFFF});
    code(kNothing, {0xE12FFF1E});

    std::unique_ptr<Guest> guest;
    const auto check = [&](bool borrowed, const Features& features) {
        guest.reset();
        return [&guest, &arena, borrowed, features](prop::Random& random) {
            if (guest == nullptr) {
                guest = std::make_unique<Guest>(arena, borrowed);
            }
            const std::string broke = guest->Run(random, features);
            if (!broke.empty()) {
                guest.reset();
            }
            return broke;
        };
    };
    prop::Check("signals during a library call", 60, check(false, {}));
    prop::Check("signals for a borrowed context", 60, check(true, {}));
    prop::Check("the frame of a signal during a library call has d8-d15", 20, check(false, {.vfp = true}));
    prop::Check("a handler during a library call changes the thread's mask", 20, check(false, {.mask = true}));
    guest.reset();
    prop::Check("a borrowed machine is freed once its gate is closed", 10,
                [&](prop::Random& random) { return Leaves(arena, random); });
    prop::Check("threads that wait in one place are one line", 20,
                [&](prop::Random& random) { return Places(arena, random); });
    return prop::Finish();
}
