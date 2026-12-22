// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// Guest signals (runtime/src/kernel/guest_signal.cpp, a32_machine.cpp) against
// a small model of what Linux on ARM does. One guest thread makes made-up
// system calls, faults, handler returns, longjmps and context switches. At
// every svc and every handler entry the model says what must be true:
//   - a signal that is not blocked runs its handler before the next
//     instruction, once, and a blocked one stays pending;
//   - the frame holds the interrupted r0-r15, CPSR, d0-d31, FPSCR and mask;
//   - what the frame holds at sigreturn is what the thread goes on with;
//   - each call answers what Linux answers, and writes no byte more.
// The order of several signals that are due at once is left open, as in POSIX.
#include "property.h"

#include <array>
#include <cerrno>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <string>
#include <sys/epoll.h>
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
using Context = A32Machine::GuestContext;
using Words = std::vector<std::uint32_t>;

constexpr std::uint32_t kCode = 0x00100000;
constexpr std::uint32_t kStackLow = 0x00200000;
constexpr std::uint32_t kStackTop = 0x00240000;
constexpr std::uint32_t kAlt[] = {0x00300000, 0x00320000, 0x00900000};  // the last one is not mapped any more
constexpr std::uint32_t kAltSize = 0x10000;
constexpr std::uint32_t kScratch = 0x00400000;
constexpr std::uint32_t kNowhere = 0x00800000;  // nothing is mapped from here for 4 MiB

// The guest's code. The hooks (svc #1 to #3) are host functions of this test:
// 1 sets the registers up for a step, 2 is a handler's first instruction, 3
// looks at what the step left.
constexpr std::uint32_t kLoop = kCode;             // svc 1; bxeq lr; svc 0; svc 3; b kLoop
constexpr std::uint32_t kThumbLoop = kCode + 0x40;
constexpr std::uint32_t kLoad = kCode + 0x80;      // ldr r0, [r1]; nop; svc 3; b kLoop
constexpr std::uint32_t kStore = kCode + 0xa0;     // str r0, [r1]; nop; svc 3; b kLoop
constexpr std::uint32_t kUndefined = kCode + 0xc0;  // udf; nop; svc 3; b kLoop
constexpr std::uint32_t kBreak = kCode + 0xe0;     // bkpt; nop; svc 3; b kLoop
constexpr std::uint32_t kReturn = kCode + 0x100;   // bx lr
constexpr std::uint32_t kTrap = kCode + 0x110;     // the host's return trap
constexpr std::uint32_t kRestorer = kCode + 0x120;    // the app's own sigreturn
constexpr std::uint32_t kRtRestorer = kCode + 0x130;  // and rt_sigreturn
constexpr std::uint32_t kHandlers = kCode + 0x200;    // four ARM, then four Thumb
constexpr std::uint32_t kHandlerSize = 0x10;

// Where bionic's restorer is missing, the runtime's own page takes its place.
constexpr std::uint32_t kStub = 0x00d80000;

constexpr std::uint32_t kSiginfo = 4;
constexpr std::uint32_t kHasRestorer = 0x04000000;
constexpr std::uint32_t kOnstack = 0x08000000;
constexpr std::uint32_t kRestart = 0x10000000;
constexpr std::uint32_t kNodefer = 0x40000000;
constexpr std::uint32_t kResethand = 0x80000000;

// N Z C V Q, GE and T: the CPSR bits this test varies.
constexpr std::uint32_t kFlags = 0xf80f0000;
constexpr std::uint32_t kZ = 0x40000000;
constexpr std::uint32_t kT = 0x20;

constexpr std::uint64_t Bit(int signal) { return 1ull << (signal - 1); }
constexpr std::uint64_t kNeverBlocked = Bit(SIGKILL) | Bit(SIGSTOP);

std::string Hex(std::uint64_t value) {
    char text[24];
    std::snprintf(text, sizeof text, "0x%llx", static_cast<unsigned long long>(value));
    return text;
}

// Android ignores SIGPIPE, SIGQUIT and SIGUSR1 too: ART blocks them everywhere.
bool IgnoredByDefault(int signal) {
    switch (signal) {
    case SIGCHLD: case SIGURG: case SIGWINCH: case SIGCONT: case SIGPIPE: case SIGQUIT: case SIGUSR1:
        return true;
    default:
        return false;
    }
}

// signal(7): the calls SA_RESTART restarts, and some it never does.
struct Slow {
    std::uint32_t number;
    bool restarts;
    std::uint32_t r1, r3;
    const char* name;
};
const std::vector<Slow> kSlow = {
    {3, true, 0, 0, "read"},          {4, true, 0, 0, "write"},         {114, true, 0, 0, "wait4"},
    {291, true, 0, 0, "recv"},        {285, true, 0, 0, "accept"},      {240, true, 0, 0, "futex wait"},
    {240, false, 0, 64, "futex wait with a timeout"},                   {162, false, 0, 0, "nanosleep"},
    {168, false, 0, 0, "poll"},       {252, false, 0, 0, "epoll_wait"}, {143, true, 0, 0, "flock"},
};

struct Action {
    std::uint32_t handler = 0;
    std::uint32_t flags = 0;
    std::uint32_t restorer = 0;
    std::uint64_t mask = 0;
};

// What a level (the thread itself, or a handler on top of it) must look like
// at its next instruction.
struct Level {
    Context want;
    std::uint64_t mask = 0;
    std::uint32_t top = 0;  // its stack pointer when it started
    int signal = 0;
    bool rt = false;
    bool started = true;
    bool synchronous = false;  // its return must go past the instruction
    std::uint32_t lr = 0;
    std::map<std::uint32_t, Words> writes;  // what the running call must leave
};

// Rules that today's code broke have a check of their own (see main).
struct Features {
    bool ignore_drops = false;   // an action of "ignore" set while the signal is pending
    bool rt_queue = false;       // a real-time signal sent again while pending
    bool ignored_wait = false;   // a wait whose mask lets only an ignored signal through
    bool late_unblock = false;   // a fault's handler that unblocks a pending signal
    bool old_suspend = false;    // sigsuspend by its old number, 72
    bool epoll_mask = false;     // epoll_pwait with a mask
    // A longjmp out of a handler into the one it interrupted, or a context
    // switch right after a longjmp, or a slow call after one over two handlers.
    bool outer_handler = false;
    // Not a broken one, only aimed: a longjmp out of a fault onto the next
    // fault, many times over (71dcdc1: each was one level deeper).
    bool fault_chain = false;
};

class Thread {
public:
    explicit Thread(armbat::GuestArena& arena) : arena_(arena), machine_(arena) {
        machine_.SetReturnTrap(kTrap);
        machine_.SetSp(kStackTop);
        machine_.AddSvcHandler([this](std::uint32_t svc, A32Machine&) { return Svc(svc); });
        kernel_ = std::make_unique<armbat::GuestKernel>(machine_, arena_);
        std::string error;
        if (!kernel_->Prepare(&error)) {
            std::printf("kernel: %s\n", error.c_str());
        }
        machine_.SetSafePointHandler(&armbat::DeliverGuestSignals);
        armbat::RegisterLiveGuestThread(machine_);
    }
    ~Thread() {
        armbat::UnregisterLiveGuestThread(machine_);
        ::close(epoll_);
    }

    std::string Run(prop::Random& random, const Features& features) {
        random_ = &random;
        features_ = features;
        broke_.clear();
        story_.clear();
        levels_.clear();
        pending_.clear();
        maybe_ = 0;
        alt_ = {};
        suspended_ = false;
        jumped_ = false;
        far_jump_ = false;
        landed_ = false;
        machine_.ClearError();
        machine_.SetSignalAltStack({});
        machine_.SetBlockedSignals(0);
        for (int signal = 1; signal <= 64; ++signal) {
            actions_[signal] = {};
            armbat::SetGuestSignalAction(signal, {});
        }
        while (machine_.TakePendingSignalIn(~0ull) != 0) {
        }
        signals_.clear();
        // Few signals, so that they meet. Real-time ones among them.
        static const std::vector<int> kAll = {SIGHUP, SIGINT, SIGQUIT, SIGUSR1, SIGPIPE, SIGALRM, SIGTERM, SIGCHLD,
                                              SIGCONT, SIGURG, SIGPROF, SIGPWR, SIGSEGV, SIGILL, SIGTRAP, SIGABRT,
                                              32, 33, 34, 35, 63, 64};
        const std::uint32_t count = 3 + random.Below(4);
        for (std::uint32_t i = 0; i < count; ++i) {
            signals_.push_back(random.Pick(kAll));
        }
        steps_ = 6 + static_cast<int>(random.Below(40));

        Level base;
        base.top = kStackTop;
        base.want = machine_.SaveContext();
        base.want.regs.fill(0);
        const std::uint32_t argument = random.Word();
        base.want.regs[0] = argument;
        base.want.regs[13] = kStackTop;
        base.want.regs[14] = kTrap;
        base.want.regs[15] = kLoop;
        base.want.cpsr = 0x10;
        base.lr = kTrap;
        levels_.push_back(base);
        const std::uint32_t result = machine_.CallFunction(kLoop, {argument});
        if (broke_.empty() && !machine_.LastError().empty()) {
            broke_ = "the run ended with: " + machine_.LastError();
        }
        if (broke_.empty() && !ended_) {
            broke_ = "the run ended early";
        }
        if (broke_.empty() && result != result_) {
            broke_ = "the call returned " + Hex(result) + ", not " + Hex(result_);
        }
        ended_ = false;
        return broke_.empty() ? "" : broke_ + "; steps:" + story_;
    }

private:
    Level& Top() { return levels_.back(); }
    std::uint32_t* At(std::uint32_t address) { return reinterpret_cast<std::uint32_t*>(arena_.Ptr(address)); }

    bool Broke(const std::string& what) {
        if (broke_.empty()) {
            broke_ = what;
        }
        machine_.Stop();
        return true;
    }
    void Tell(const std::string& what) { story_ += " " + what + ";"; }

    bool Ignored(int signal) const {
        const Action& action = actions_[signal];
        return action.handler == 1 || (action.handler == 0 && IgnoredByDefault(signal));
    }
    bool Handled(int signal) const { return actions_[signal].handler > 1; }

    // Signals that are due but ignored go away without a trace.
    void Settle() {
        for (auto it = pending_.begin(); it != pending_.end();) {
            if ((Top().mask & Bit(it->first)) == 0 && Ignored(it->first)) {
                maybe_ |= Bit(it->first);
                it = pending_.erase(it);
            } else {
                ++it;
            }
        }
    }
    int Due() const {
        for (const auto& [signal, codes] : pending_) {
            if ((levels_.back().mask & Bit(signal)) == 0) {
                return signal;
            }
        }
        return 0;
    }

    static std::string Differ(const Context& got, const Context& want) {
        for (int i = 0; i < 16; ++i) {
            if (got.regs[i] != want.regs[i]) {
                return "r" + std::to_string(i) + " is " + Hex(got.regs[i]) + ", not " + Hex(want.regs[i]);
            }
        }
        if (((got.cpsr ^ want.cpsr) & (kFlags | kT)) != 0) {
            return "cpsr is " + Hex(got.cpsr) + ", not " + Hex(want.cpsr);
        }
        for (int i = 0; i < 64; ++i) {
            if (got.ext[i] != want.ext[i]) {
                return "s" + std::to_string(i) + " is " + Hex(got.ext[i]) + ", not " + Hex(want.ext[i]);
            }
        }
        return got.fpscr == want.fpscr ? "" : "fpscr is " + Hex(got.fpscr) + ", not " + Hex(want.fpscr);
    }

    // The context a frame holds.
    Context Frame(std::uint32_t uc, std::uint64_t* mask) {
        Context context;
        std::memcpy(context.regs.data(), At(uc + 0x20), 64);
        context.cpsr = *At(uc + 0x60);
        std::memcpy(mask, At(uc + 0x68), 8);
        std::memcpy(context.ext.data(), At(uc + 0xf0), 256);
        context.fpscr = *At(uc + 0x1f0);
        return context;
    }

    bool Svc(std::uint32_t svc) {
        if (!broke_.empty()) {
            machine_.Stop();
            return true;
        }
        switch (svc) {
        case 0:
            return Call();
        case 1:
            return Step();
        case 2:
            return Entered();
        case 3:
            return After();
        default:
            return false;
        }
    }

    static bool IsHandler(std::uint32_t pc) { return pc >= kHandlers && pc < kHandlers + 8 * kHandlerSize && pc % kHandlerSize == 0; }

    // A handler's first instruction.
    bool Entered() {
        Context now = machine_.SaveContext();
        now.regs[15] -= (now.cpsr & kT) != 0 ? 2 : 4;
        if (Top().started || now.regs[13] != Top().want.regs[13]) {
            if (!Deliver(now)) {
                return true;
            }
        } else if (const std::string wrong = Differ(now, Top().want); !wrong.empty()) {
            return Broke("a handler that was interrupted at its start goes on, but " + wrong);
        }
        Top().started = true;
        now.regs[15] = (now.cpsr & kT) != 0 ? kThumbLoop : kLoop;  // the branch after the svc
        Top().want = now;
        return true;
    }

    // Checks the frame of the handler that starts with `now`, and enters it.
    bool Deliver(const Context& now) {
        const int signal = static_cast<int>(now.regs[0]);
        if (signal < 1 || signal > 64) {
            return !Broke("a handler got signal " + std::to_string(signal));
        }
        const Action action = actions_[signal];
        const bool rt = (action.flags & kSiginfo) != 0;
        const std::uint32_t frame = now.regs[13];
        const std::uint32_t uc = frame + (rt ? 128 : 0);
        std::uint64_t saved_mask = 0;
        const Context interrupted = Frame(uc, &saved_mask);
        const std::string what = "signal " + std::to_string(signal);
        // Another handler may have been about to start: its frame comes first.
        if (IsHandler(interrupted.regs[15]) &&
            (Top().started || Top().want.regs[13] != interrupted.regs[13])) {
            if (!Deliver(interrupted)) {
                return false;
            }
        }
        Level& below = Top();
        const auto due = pending_.find(signal);
        const bool raised = signal == raised_;
        if (!raised && due == pending_.end()) {
            return !Broke(what + " ran its handler, but nobody sent it (or it ran already)");
        }
        if ((below.mask & Bit(signal)) != 0) {
            return !Broke(what + " ran its handler while it was blocked");
        }
        if (const std::string wrong = Differ(interrupted, below.want); !wrong.empty()) {
            return !Broke("the frame of " + what + " does not hold what it interrupted: " + wrong);
        }
        const std::uint64_t before = suspended_ ? suspend_mask_ : below.mask;
        suspended_ = false;
        if (saved_mask != before) {
            return !Broke("the frame of " + what + " saves the mask " + Hex(saved_mask) + ", not " + Hex(before));
        }
        if ((now.regs[15] | ((now.cpsr & kT) != 0 ? 1u : 0u)) != action.handler) {
            return !Broke(what + " went to " + Hex(now.regs[15]) + ", not its handler " + Hex(action.handler));
        }
        // Where the frame is: below the interrupted stack pointer, or at the top
        // of the alternate stack when the action asks and the thread is not on it.
        const std::uint32_t old_sp = below.want.regs[13];
        const bool on_alt = alt_.size != 0 && old_sp - alt_.sp < alt_.size;
        // An alternate stack that was unmapped is passed over (71dcdc1: the thread died there).
        const bool to_alt = alt_.size != 0 && !on_alt && (action.flags & kOnstack) != 0 && alt_.sp != kAlt[2];
        const std::uint32_t size = 0x2e8 + 16 + (rt ? 128 : 0);
        const std::uint32_t place = ((to_alt ? alt_.sp + alt_.size : old_sp) - size) & ~7u;
        if (frame != place) {
            return !Broke("the frame of " + what + " is at " + Hex(frame) + ", not " + Hex(place));
        }
        const std::uint32_t* const stack = At(uc + 8);
        const std::uint32_t stack_flags = on_alt ? 1 : alt_.size == 0 ? 2 : 0;
        if (stack[0] != alt_.sp || stack[1] != stack_flags || stack[2] != alt_.size) {
            return !Broke("the frame of " + what + " names the alternate stack " + Hex(stack[0]) + " flags " +
                          Hex(stack[1]) + " size " + Hex(stack[2]));
        }
        Context want = below.want;
        want.regs[0] = static_cast<std::uint32_t>(signal);
        if (rt) {
            want.regs[1] = frame;
            want.regs[2] = uc;
        }
        want.regs[13] = frame;
        want.regs[14] = (action.flags & kHasRestorer) != 0 ? action.restorer : kStub + (rt ? 8 : 0);
        want.regs[15] = action.handler & ~1u;
        want.cpsr = (below.want.cpsr & ~kT) | ((action.handler & 1) != 0 ? kT : 0);
        if (const std::string wrong = Differ(now, want); !wrong.empty()) {
            return !Broke("the handler of " + what + " starts wrong: " + wrong);
        }
        const std::uint32_t* const sc = At(uc + 0x14);
        std::array<std::uint32_t, 6> info{};
        info[0] = static_cast<std::uint32_t>(signal);
        if (raised) {
            info[2] = static_cast<std::uint32_t>(signal == SIGILL ? ILL_ILLOPC : 1 /* MAPERR, BRKPT */);
            info[3] = raised_address_;
            if (signal == SIGSEGV && (sc[0] != 14 || ((sc[1] >> 11) & 1) != (raised_write_ ? 1u : 0u) || sc[20] != raised_address_)) {
                return !Broke("a fault at " + Hex(raised_address_) + " has trap_no " + Hex(sc[0]) + ", error_code " +
                              Hex(sc[1]) + " and fault_address " + Hex(sc[20]));
            }
        } else {
            info[2] = static_cast<std::uint32_t>(due->second.front());
            info[3] = static_cast<std::uint32_t>(::getpid());
            info[4] = static_cast<std::uint32_t>(::getuid());
            if (sc[0] != 0) {
                return !Broke("the frame of " + what + ", which no instruction raised, has trap_no " + Hex(sc[0]));
            }
        }
        if (rt && std::memcmp(At(frame), info.data(), sizeof info) != 0) {
            const std::uint32_t* const got = At(frame);
            return !Broke("the siginfo of " + what + " is " + Hex(got[0]) + " " + Hex(got[1]) + " " + Hex(got[2]) + " " +
                          Hex(got[3]) + " " + Hex(got[4]) + " " + Hex(got[5]) + ", not code " + Hex(info[2]) + " and " +
                          Hex(info[3]) + " " + Hex(info[4]));
        }

        if (raised) {
            raised_ = 0;
        } else {
            Take(signal);
        }
        Level level;
        level.want = want;
        level.mask = (below.mask | action.mask | ((action.flags & kNodefer) != 0 ? 0 : Bit(signal))) & ~kNeverBlocked;
        below.mask = before;
        level.top = frame;
        level.signal = signal;
        level.rt = rt;
        level.started = false;
        level.synchronous = raised;
        level.lr = want.regs[14];
        if ((action.flags & kResethand) != 0) {
            actions_[signal] = {};
        }
        levels_.push_back(level);
        Tell("[" + std::to_string(signal));
        return true;
    }

    void Take(int signal) {
        const auto it = pending_.find(signal);
        it->second.erase(it->second.begin());
        if (it->second.empty()) {
            pending_.erase(it);
        }
    }

    // The registers at the next svc's callback: past what lies before it (the
    // `bxeq lr` that is not taken, or the nop after a fault), and past the svc.
    static Context AtSvc(Context want) {
        std::uint32_t& pc = want.regs[15];
        if (pc == kThumbLoop + 2) {
            pc += 4;
        } else if (pc == kLoop + 4 || (pc >= kLoad && pc < kReturn && pc % 0x20 == 4)) {
            pc += 4;
        }
        pc += (want.cpsr & kT) != 0 ? 2 : 4;
        return want;
    }

    // What every hook of the running code looks at first.
    bool AsExpected() {
        const Context now = machine_.SaveContext();
        const Context want = AtSvc(Top().want);
        if (const int due = Due(); due != 0) {
            return !Broke("signal " + std::to_string(due) + " is not blocked, but the code goes on without its handler");
        }
        if (raised_ != 0) {
            return !Broke("no handler ran for the fault at " + Hex(raised_address_));
        }
        if (suspended_) {
            return !Broke("sigsuspend returned and no handler had run");
        }
        const std::string wrong = Differ(now, want);
        if (!wrong.empty()) {
            return !Broke("after " + std::string(levels_.size() > 1 ? "a step in a handler " : "a step ") + wrong);
        }
        maybe_ &= Top().mask;
        Top().want = want;
        return true;
    }

    bool After() {
        if (!AsExpected()) {
            return true;
        }
        for (const auto& [address, words] : Top().writes) {
            for (std::size_t i = 0; i < words.size(); ++i) {
                std::uint32_t got = At(address)[i];
                std::uint32_t want = words[i];
                if (loose_ != 0 && i < 2) {  // a set that may or may not name a signal just dropped
                    const auto part = static_cast<std::uint32_t>(i == 0 ? loose_ : loose_ >> 32);
                    got |= part;
                    want |= part;
                }
                if (got != want) {
                    return Broke("the call left " + Hex(got) + " in word " + std::to_string(i) + " of its answer, not " +
                                 Hex(want));
                }
            }
        }
        loose_ = 0;
        Top().writes.clear();
        // Back to the loop, in either instruction set.
        Context& want = Top().want;
        want.regs[15] = (want.cpsr & kT) != 0 ? kThumbLoop : kLoop;
        return true;
    }

    // Everything but sp and lr: any values. Z clear, so that `bxeq lr` stays.
    Context Any(bool thumb) {
        Context any;
        for (int i = 0; i < 13; ++i) {
            any.regs[i] = random_->Word();
        }
        for (std::uint32_t& word : any.ext) {
            word = static_cast<std::uint32_t>(random_->Next());
        }
        any.regs[14] = random_->Word();
        any.cpsr = 0x10 | (static_cast<std::uint32_t>(random_->Next()) & kFlags & ~kZ) | (thumb ? kT : 0);
        any.fpscr = static_cast<std::uint32_t>(random_->Next()) & 0xf0c00000;
        return any;
    }

    std::uint64_t AnyMask() {
        std::uint64_t mask = random_->Chance(20) ? random_->Next() : 0;
        for (const int signal : signals_) {
            if (random_->Chance(35)) {
                mask |= Bit(signal);
            } else if (random_->Chance(50)) {
                mask &= ~Bit(signal);
            }
        }
        return mask;
    }

    // The next step of the running code: registers for the call it is about to make.
    bool Step() {
        if (!AsExpected()) {
            return true;
        }
        Level& level = Top();
        const bool thumb = random_->Chance(35);
        Context next = Any(thumb);
        // The stack pointer moves, and need not be a multiple of 8.
        next.regs[13] = level.top - 4 * random_->Below(48);
        next.regs[15] = (thumb ? kThumbLoop + 2 : kLoop + 4);
        scratch_ = kScratch + static_cast<std::uint32_t>(levels_.size()) * 0x100;
        for (int i = 0; i < 64; ++i) {
            At(scratch_)[i] = 0xc5c5c5c5u;
        }
        level.writes.clear();
        --steps_;
        // For a jump into a handler that then returns: a few handlers deep first.
        const std::uint32_t leave = features_.fault_chain ? 80 : !features_.outer_handler ? 25 : landed_ ? 80 : levels_.size() < 4 ? 8 : 40;
        landed_ = false;
        if (steps_ < 0 || (levels_.size() > 1 && random_->Chance(leave))) {
            Leave(next);
        } else if (random_->Chance(features_.late_unblock || features_.outer_handler || features_.fault_chain ? 40 : 12)) {
            Fault(next);
        } else if (levels_.size() == 1 && random_->Chance(6) && (!jumped_ || features_.outer_handler)) {
            Switch(next);
        } else {
            Prepare(next);
        }
        machine_.RestoreContext(next);
        machine_.Redispatch();  // the pc or the instruction set may be another now
        Top().want = next;
        return true;
    }

    // Leaves the level: a handler by its lr or by a longjmp, the thread by its
    // return trap.
    void Leave(Context& next) {
        if (levels_.size() == 1) {
            Tell("end");
            next.regs[14] = kTrap;
            next.cpsr |= kZ;
            result_ = next.regs[0];
            ended_ = true;
            return;
        }
        if (random_->Chance(features_.fault_chain ? 95 : features_.outer_handler ? 50 : 20)) {
            // longjmp: the code of a lower level goes on with this level's mask.
            const std::size_t to = features_.outer_handler ? random_->Below(static_cast<std::uint32_t>(levels_.size() - 1)) : 0;
            jumped_ = true;
            landed_ = to > 0;
            far_jump_ = far_jump_ || levels_.size() > to + 2;
            const std::uint64_t mask = Top().mask;
            const bool synchronous = Top().synchronous;
            const std::uint32_t sp = levels_[to].want.regs[13];
            while (levels_.size() > to + 1) {
                levels_.pop_back();
            }
            Level& target = Top();
            target.mask = mask;
            target.writes.clear();
            next.regs[13] = sp;
            next.regs[15] = (next.cpsr & kT) != 0 ? kThumbLoop : kLoop;
            Tell("longjmp to " + std::to_string(to) + (synchronous ? " from a fault" : ""));
            if (features_.fault_chain && steps_ > 0 && Handled(SIGSEGV) && (mask & Bit(SIGSEGV)) == 0 && pending_.count(SIGSEGV) == 0) {
                Raise(next, kLoad, SIGSEGV);  // with no svc in between
                return;
            }
            if (to == 0 && random_->Chance(30)) {
                // The code it lands in returns at once, with no svc before the trap.
                Tell("and out");
                next.cpsr = 0x10;
                next.regs[14] = kTrap;
                next.regs[15] = kReturn;
                result_ = next.regs[0];
                ended_ = true;
            }
            return;
        }
        Level& level = Top();
        const std::uint32_t uc = level.top + (level.rt ? 128 : 0);
        std::uint64_t mask = 0;
        Context back = Frame(uc, &mask);
        // A handler may rewrite what the thread goes on with.
        if (random_->Chance(50)) {
            for (const int i : {4, 5, 6, 8, 9, 10, 11, 12}) {
                if (random_->Chance(30)) {
                    back.regs[i] = random_->Word();
                }
            }
            back.ext[random_->Below(64)] = static_cast<std::uint32_t>(random_->Next());
            back.cpsr ^= static_cast<std::uint32_t>(random_->Next()) & kFlags & ~kZ;
            back.fpscr ^= static_cast<std::uint32_t>(random_->Next()) & 0xf0c00000;
        }
        bool new_mask = false;
        if (random_->Chance(features_.late_unblock ? 80 : 30)) {
            const std::uint64_t any = features_.late_unblock && random_->Chance(50) ? 0 : AnyMask();
            if (features_.late_unblock || !level.synchronous || !Unblocks(any)) {
                mask = any;
                new_mask = true;
            }
        }
        if (level.synchronous) {
            back.regs[15] += 4;
        }
        std::memcpy(At(uc + 0x20), back.regs.data(), 64);
        *At(uc + 0x60) = back.cpsr;
        std::memcpy(At(uc + 0x68), &mask, 8);
        std::memcpy(At(uc + 0xf0), back.ext.data(), 256);
        *At(uc + 0x1f0) = back.fpscr;
        Tell("]" + (new_mask ? " with mask " + Hex(mask) : std::string()));
        next.regs[13] = level.top;
        next.regs[14] = level.lr;
        next.cpsr |= kZ;
    }

    // Whether `mask` lets a signal through that is pending now.
    bool Unblocks(std::uint64_t mask) const {
        for (const auto& [signal, codes] : pending_) {
            if ((mask & Bit(signal)) == 0) {
                return true;
            }
        }
        return false;
    }

    void Fault(Context& next) {
        struct Kind {
            std::uint32_t pc;
            int signal;
        };
        static const std::vector<Kind> kKinds = {{kLoad, SIGSEGV}, {kStore, SIGSEGV}, {kUndefined, SIGILL}, {kBreak, SIGTRAP}};
        const Kind kind = random_->Pick(kKinds);
        int deep = 0;
        for (const Level& level : levels_) {
            deep += level.synchronous ? 1 : 0;
        }
        // Without a handler the process ends, which is not this rule.
        if (!Handled(kind.signal) || (Top().mask & Bit(kind.signal)) != 0 || deep >= 6 || pending_.count(kind.signal) != 0) {
            Prepare(next);
            return;
        }
        Raise(next, kind.pc, kind.signal);
    }

    void Raise(Context& next, std::uint32_t pc, int signal) {
        raised_ = signal;
        raised_write_ = pc == kStore;
        next.cpsr &= ~kT;
        next.regs[15] = pc;
        next.regs[1] = kNowhere + 4 * random_->Below(0x100000);
        raised_address_ = signal == SIGSEGV ? next.regs[1] : pc;
        Tell("raise " + std::to_string(signal));
    }

    // A user-level context switch: sigreturn on a frame no signal built.
    void Switch(Context& next) {
        const bool rt = random_->Chance(50);
        Context other = Any(random_->Chance(50));
        const bool thumb = (other.cpsr & kT) != 0;
        other.regs[13] = kStackTop - 4 * random_->Below(48);
        other.regs[15] = thumb ? kThumbLoop : kLoop;
        const std::uint64_t mask = AnyMask();
        next.regs[13] = kStackTop - 0x1000;
        const std::uint32_t uc = next.regs[13] + (rt ? 128 : 0);
        std::memset(arena_.Ptr(next.regs[13]), 0, 0x380);
        std::memcpy(At(uc + 0x20), other.regs.data(), 64);
        if (thumb && random_->Chance(50)) {
            At(uc + 0x20)[15] |= 1;  // a Thumb pointer with its bit still in it
        }
        *At(uc + 0x60) = other.cpsr;
        std::memcpy(At(uc + 0x68), &mask, 8);
        At(uc + 0xe8)[0] = 0x56465001;
        At(uc + 0xe8)[1] = 0x120;
        std::memcpy(At(uc + 0xf0), other.ext.data(), 256);
        *At(uc + 0x1f0) = other.fpscr;
        next.regs[7] = rt ? 173 : 119;
        Tell("switch");
    }

    void PutSet(std::uint64_t set) { std::memcpy(At(scratch_), &set, 8); }

    // Registers for one system call.
    void Prepare(Context& next) {
        int signal = random_->Pick(signals_);
        const bool to_wait = features_.late_unblock && Top().synchronous && random_->Chance(60);
        for (int i = 0; to_wait && i < 8 && (!Handled(signal) || (Top().mask & Bit(signal)) == 0); ++i) {
            signal = random_->Pick(signals_);
        }
        std::uint32_t kind = to_wait ? 7 : random_->Below(12);
        if ((features_.late_unblock || features_.outer_handler || features_.fault_chain) && random_->Chance(50)) {
            for (const int needed : {SIGSEGV, signals_[0], signals_[1]}) {
                if (!Handled(needed) && (Bit(needed) & kNeverBlocked) == 0) {
                    signal = needed;
                    kind = 0;
                    break;
                }
            }
        }
        if (features_.ignore_drops && !pending_.empty() && random_->Chance(40)) {
            signal = pending_.begin()->first;
            kind = 0;
        }
        std::uint32_t* const r = next.regs.data();
        const bool rt = random_->Chance(60);
        switch (kind) {
        case 0:
        case 1: {  // sigaction
            r[7] = rt ? 174 : 67;
            r[0] = static_cast<std::uint32_t>(random_->Chance(5) ? SIGKILL : signal);
            r[1] = random_->Chance(85) ? scratch_ : 0;
            r[2] = random_->Chance(70) ? scratch_ + 0x40 : 0;
            r[3] = 8;
            Action action;
            action.handler = kHandlers + kHandlerSize * random_->Below(8);
            action.handler |= action.handler >= kHandlers + 4 * kHandlerSize ? 1 : 0;
            const bool queued = pending_.count(signal) != 0 || (maybe_ & Bit(signal)) != 0;
            if (random_->Chance(features_.ignore_drops ? 50 : 20)) {
                action.handler = random_->Below(2);
            }
            // "Default" would end the process for most signals. And see Features.
            if (action.handler == 0 && !IgnoredByDefault(signal)) {
                action.handler = 1;
            }
            if (queued && action.handler < 2 && !(features_.ignore_drops && (maybe_ & Bit(signal)) == 0)) {
                r[1] = 0;
            }
            if (queued && Ignored(signal)) {
                r[1] = 0;
            }
            for (const std::uint32_t flag : {kSiginfo, kOnstack, kRestart, kNodefer, kResethand, kHasRestorer}) {
                action.flags |= random_->Chance(40) ? flag : 0;
            }
            if (levels_.size() > 5) {
                action.flags &= ~kNodefer;
            }
            // The second of two would end the process: the first one's run resets the action.
            if (const auto it = pending_.find(signal); it != pending_.end() && it->second.size() > 1) {
                action.flags &= ~kResethand;
            }
            action.restorer = (action.flags & kSiginfo) != 0 ? kRtRestorer : kRestorer;
            action.mask = AnyMask();
            if (features_.fault_chain && signal == SIGSEGV) {
                action.flags = (action.flags | kNodefer) & ~kResethand;
                action.mask = 0;
            }
            if (features_.late_unblock && signal == SIGSEGV) {
                action.mask |= Bit(signals_[0]) | Bit(signals_[1]);
            }
            Words words = rt ? Words{action.handler, action.flags, action.restorer, static_cast<std::uint32_t>(action.mask),
                                     static_cast<std::uint32_t>(action.mask >> 32)}
                             : Words{action.handler, static_cast<std::uint32_t>(action.mask), action.flags, action.restorer};
            std::memcpy(At(scratch_), words.data(), 4 * words.size());
            Tell("sigaction " + std::to_string(r[0]) + (r[1] == 0 ? " asked" : " " + Hex(action.handler) + " flags " + Hex(action.flags) + " mask " + Hex(action.mask)));
            break;
        }
        case 2:
        case 3:
        case 4:  // sigprocmask
            r[7] = rt ? 175 : 126;
            r[0] = random_->Below(random_->Chance(5) ? 5 : 3);
            r[1] = random_->Chance(90) ? scratch_ : 0;
            r[2] = random_->Chance(70) ? scratch_ + 0x40 : 0;
            r[3] = 8;
            PutSet(AnyMask());
            Tell("sigprocmask " + std::to_string(r[0]) + (r[1] == 0 ? " asked" : " " + Hex(*reinterpret_cast<std::uint64_t*>(At(scratch_)))));
            break;
        case 5:  // sigpending
            r[7] = rt ? 176 : 73;
            r[0] = scratch_ + 0x40;
            r[1] = 8;
            Tell("sigpending");
            break;
        case 6:
        case 7:
        case 8: {  // a signal to this thread or this process
            const bool process = random_->Chance(30);
            const auto queued = pending_.find(signal);
            const bool again = queued != pending_.end();
            const bool due = (Top().mask & Bit(signal)) == 0;
            const bool many = levels_.size() > 6 && due;
            // One that would end the process, or run too deep, is not sent.
            if ((!Handled(signal) && !Ignored(signal)) || many || (again && signal >= 32 && (!features_.rt_queue || (actions_[signal].flags & kResethand) != 0))) {
                r[7] = 224;  // gettid
                Tell("gettid");
                break;
            }
            // The first of two is the one that stays, and which queue it is in
            // (the thread's or the process's) is not modelled.
            const bool as_process = again ? queued->second.front() == SI_USER : process;
            if (as_process) {
                r[7] = 37;
                r[0] = static_cast<std::uint32_t>(::getpid());
                r[1] = static_cast<std::uint32_t>(signal);
            } else if (random_->Chance(50)) {
                r[7] = 238;
                r[0] = static_cast<std::uint32_t>(::gettid());
                r[1] = static_cast<std::uint32_t>(signal);
            } else {
                r[7] = 268;
                r[0] = static_cast<std::uint32_t>(::getpid());
                r[1] = static_cast<std::uint32_t>(::gettid());
                r[2] = static_cast<std::uint32_t>(signal);
            }
            Tell(std::string(as_process ? "kill " : "tkill ") + std::to_string(signal));
            break;
        }
        case 9: {  // a wait with a mask of its own
            const std::uint64_t mask = AnyMask() & ~kNeverBlocked;
            const std::uint32_t kind = random_->Below(8);  // see below
            const std::uint64_t seen = kind == 0 ? mask & 0xffffffffu : mask;
            bool handled = false;
            bool ignored = (maybe_ & ~seen) != 0;
            for (const auto& [due, codes] : pending_) {
                if ((seen & Bit(due)) == 0) {
                    handled |= Handled(due);
                    ignored |= Ignored(due);
                }
            }
            const bool sleeps = kind < 4;  // it returns for a handler only
            if ((sleeps && !handled) || (ignored && !handled && !features_.ignored_wait) || levels_.size() > 6 ||
                (kind == 0 && !features_.old_suspend) || (kind == 1 && !features_.epoll_mask)) {
                r[7] = 224;
                Tell("gettid");
                break;
            }
            PutSet(mask);
            for (int i = 4; i < 8; ++i) {
                At(scratch_)[i] = 0;
            }
            if (kind == 0) {  // sigsuspend, the old one
                r[7] = 72;
                r[2] = static_cast<std::uint32_t>(mask);
            } else if (kind == 1) {  // epoll_pwait that waits a second at most
                r[7] = 346;
                r[0] = static_cast<std::uint32_t>(epoll_);
                r[1] = scratch_ + 0x40;
                r[2] = 1;
                r[3] = 1000;
                r[4] = scratch_;
                r[5] = 8;
            } else if (kind < 4) {  // rt_sigsuspend
                r[7] = 179;
                r[0] = scratch_;
                r[1] = 8;
            } else if (kind < 6) {  // pselect6 that looks and does not wait
                r[7] = 335;
                r[0] = r[1] = r[2] = r[3] = 0;
                r[4] = scratch_ + 0x10;
                r[5] = scratch_ + 0x20;
                At(scratch_)[8] = scratch_;
                At(scratch_)[9] = 8;
            } else {  // ppoll, the same
                r[7] = 336;
                r[0] = r[1] = 0;
                r[2] = scratch_ + 0x10;
                r[3] = scratch_;
                r[4] = 8;
            }
            Tell("wait " + std::to_string(r[7]) + " with mask " + Hex(seen));
            break;
        }
        case 10:
            if (random_->Chance(50)) {  // sigtimedwait that does not wait
                r[7] = 177;
                r[0] = scratch_;
                r[1] = random_->Chance(70) ? scratch_ + 0x40 : 0;
                r[2] = scratch_ + 0x10;
                r[3] = 8;
                At(scratch_)[4] = At(scratch_)[5] = 0;
                PutSet(AnyMask());
                Tell("sigtimedwait " + Hex(*reinterpret_cast<std::uint64_t*>(At(scratch_))));
                break;
            }
            // A slow call that a signal ends: this test stands in for it.
            slow_ = &random_->Pick(kSlow);
            slow_signal_ = 0;
            if (pending_.count(signal) == 0 && (Top().mask & Bit(signal)) == 0 && (Handled(signal) || Ignored(signal)) &&
                levels_.size() < 6 && (Handled(signal) || slow_->restarts) &&
                (!far_jump_ || !slow_->restarts || features_.outer_handler)) {
                slow_signal_ = signal;
            }
            r[7] = slow_->number;
            r[1] = slow_->r1;
            r[3] = slow_->r3;
            Tell(std::string(slow_->name) + " ended by " + std::to_string(slow_signal_));
            break;
        default: {  // sigaltstack
            r[7] = 186;
            r[0] = random_->Chance(80) ? scratch_ : 0;
            r[1] = random_->Chance(80) ? scratch_ + 0x40 : 0;
            At(scratch_)[0] = kAlt[random_->Chance(10) ? 2 : random_->Below(2)];
            At(scratch_)[1] = random_->Chance(20) ? 2 : random_->Chance(5) ? 8 : 0;
            At(scratch_)[2] = random_->Chance(10) ? 2047 : kAltSize - 8 * random_->Below(4);
            Tell("sigaltstack " + Hex(At(scratch_)[0]) + " flags " + std::to_string(At(scratch_)[1]) + " size " +
                 std::to_string(At(scratch_)[2]) + (r[0] == 0 ? " asked" : ""));
            break;
        }
        }
    }

    // The words at `address` after the call: `words`, and nothing after them.
    void Writes(std::uint32_t address, Words words) {
        words.resize(16, 0xc5c5c5c5u);
        Top().writes[address] = std::move(words);
    }

    // The call the code makes now, in the model. The real one runs after this.
    bool Call() {
        const Context now = machine_.SaveContext();
        const auto& r = now.regs;
        Level& level = Top();
        Context want = AtSvc(level.want);
        if (r[7] == 119 || r[7] == 173) {
            const bool synchronous = level.synchronous;
            const std::uint64_t mask = level.mask;
            const std::size_t deep = levels_.size();
            Returned(now);
            // A signal that arrives while the handler returns (71dcdc1: the
            // code after the handler's sigreturn ran on, and resumed at pc 0).
            const int signal = random_->Pick(signals_);
            if (broke_.empty() && deep > 1 && random_->Chance(15) && Handled(signal) && pending_.count(signal) == 0 &&
                (!synchronous || (mask & Bit(signal)) == 0)) {
                Tell("tkill " + std::to_string(signal) + " in the return");
                Send(signal, SI_TKILL);
                armbat::SendGuestThreadSignal(static_cast<std::uint32_t>(::gettid()), signal);
            }
            return false;
        }
        if (const std::string wrong = Differ(now, want); !wrong.empty()) {
            return Broke("before a system call " + wrong);
        }
        std::int32_t result = 0;
        bool real = true;
        // A handler may have run since the call was prepared: this is what it
        // finds, not what the step saw.
        switch (r[7]) {
        case 174:
        case 67: {
            const bool rt = r[7] == 174;
            const int signal = static_cast<int>(r[0]);
            const Action old = actions_[signal];
            if (r[1] != 0) {
                if (signal == SIGKILL) {
                    result = -EINVAL;
                } else {
                    const std::uint32_t* const words = At(r[1]);
                    Action action{words[0], words[rt ? 1 : 2], words[rt ? 2 : 3], words[rt ? 3 : 1]};
                    if (rt) {
                        action.mask |= static_cast<std::uint64_t>(words[4]) << 32;
                    }
                    action.mask &= ~kNeverBlocked;
                    actions_[signal] = action;
                    if (Ignored(signal) && features_.ignore_drops) {
                        pending_.erase(signal);  // POSIX: whether it is blocked or not
                    }
                }
            }
            if (r[2] != 0) {
                const auto low = static_cast<std::uint32_t>(old.mask);
                Words words = rt ? Words{old.handler, old.flags, old.restorer, low, static_cast<std::uint32_t>(old.mask >> 32)}
                                 : Words{old.handler, low, old.flags, old.restorer};
                Writes(r[2], result == 0 ? words : Words{});
            }
            break;
        }
        case 175:
        case 126: {
            const bool rt = r[7] == 175;
            const std::uint64_t old = level.mask;
            if (r[1] != 0) {
                std::uint64_t set = 0;
                std::memcpy(&set, At(r[1]), rt ? 8 : 4);
                switch (r[0]) {
                case SIG_BLOCK: level.mask |= set; break;
                case SIG_UNBLOCK: level.mask &= ~set; break;
                case SIG_SETMASK: level.mask = rt ? set : (level.mask & ~0xffffffffull) | set; break;
                default: result = -EINVAL; break;
                }
                level.mask &= ~kNeverBlocked;
            }
            if (r[2] != 0) {
                Words words{static_cast<std::uint32_t>(old)};
                if (rt) {
                    words.push_back(static_cast<std::uint32_t>(old >> 32));
                }
                Writes(r[2], result == 0 ? words : Words{});
            }
            break;
        }
        case 176:
        case 73: {
            std::uint64_t set = 0;
            for (const auto& [signal, codes] : pending_) {
                set |= Bit(signal);
            }
            set &= level.mask;
            loose_ = maybe_ & level.mask & ~set;
            Words words{static_cast<std::uint32_t>(set)};
            if (r[7] == 176) {
                words.push_back(static_cast<std::uint32_t>(set >> 32));
            } else {
                loose_ &= 0xffffffffu;
            }
            Writes(r[0], words);
            break;
        }
        case 37:
            Send(static_cast<int>(r[1]), SI_USER);
            break;
        case 238:
            Send(static_cast<int>(r[1]), SI_TKILL);
            break;
        case 268:
            Send(static_cast<int>(r[2]), SI_TKILL);
            break;
        case 72:
        case 179:
        case 335:
        case 336:
        case 346: {
            std::uint64_t mask = r[2];
            if (r[7] != 72) {
                std::memcpy(&mask, At(r[7] == 179 ? r[0] : r[7] == 335 ? *At(r[5]) : r[7] == 336 ? r[3] : r[4]), 8);
            }
            const std::uint64_t old = level.mask;
            level.mask = mask & ~kNeverBlocked;
            Settle();
            if (Due() != 0) {
                suspend_mask_ = old;
                suspended_ = true;
                result = -EINTR;
            } else {
                level.mask = old;  // nothing came: the wait is over at once
            }
            break;
        }
        case 177: {
            std::uint64_t set = 0;
            std::memcpy(&set, At(r[0]), 8);
            // Which of several it takes is open, so it is asked first; the
            // machine then has it again for the real call.
            std::uint64_t pending = 0;
            for (const auto& [signal, codes] : pending_) {
                pending |= Bit(signal);
            }
            if ((maybe_ & set) != 0) {
                machine_.SetReg(7, 224);  // may be gone or not: leave it
                want.regs[7] = 224;
                result = ::gettid();
                break;
            }
            result = -EAGAIN;
            if ((pending & set & ~kNeverBlocked) != 0) {
                result = __builtin_ctzll(pending & set & ~kNeverBlocked) + 1;
                const int code = pending_[result].front();
                Take(result);
                if (r[1] != 0) {
                    Words words(32, 0);
                    words[0] = static_cast<std::uint32_t>(result);
                    words[2] = static_cast<std::uint32_t>(code);
                    words[3] = static_cast<std::uint32_t>(::getpid());
                    words[4] = static_cast<std::uint32_t>(::getuid());
                    Top().writes[r[1]] = words;
                }
            }
            break;
        }
        case 186:
            result = AltStack(r[0], r[1], now.regs[13]);
            break;
        case 224:
            result = ::gettid();
            break;
        default: {  // the slow call
            real = false;
            result = 77;
            if (slow_signal_ != 0) {
                const int signal = slow_signal_;
                slow_signal_ = 0;
                result = -EINTR;
                Send(signal, SI_TKILL);
                armbat::SendGuestThreadSignal(static_cast<std::uint32_t>(::gettid()), signal);
                if (Ignored(signal)) {
                    // Nothing was queued: the call never ended.
                    result = 77;
                } else if (slow_->restarts && (actions_[signal].flags & kRestart) != 0) {
                    machine_.SetReg(0, static_cast<std::uint32_t>(-EINTR));
                    level.want.regs[15] = want.regs[15] - ((want.cpsr & kT) != 0 ? 2 : 4);
                    Tell("restarts");
                    return true;
                }
            }
            machine_.SetReg(0, static_cast<std::uint32_t>(result));
            break;
        }
        }
        want.regs[0] = static_cast<std::uint32_t>(result);
        level.want = want;
        Settle();
        return !real;
    }

    void Send(int signal, int code) {
        if (Ignored(signal) && (Top().mask & Bit(signal)) == 0) {
            return;
        }
        auto& codes = pending_[signal];
        if (codes.empty() || signal >= 32) {
            codes.push_back(code);
        }
    }

    std::int32_t AltStack(std::uint32_t set, std::uint32_t get, std::uint32_t sp) {
        const bool on = alt_.size != 0 && sp - alt_.sp < alt_.size;
        const A32Machine::AltStack old = alt_;
        std::int32_t result = 0;
        if (set != 0) {
            const std::uint32_t* const words = At(set);
            if (on) {
                result = -EPERM;
            } else if ((words[1] & ~3u) != 0) {
                result = -EINVAL;
            } else if ((words[1] & 2) != 0) {
                alt_ = {0, 0, 2};
            } else if (words[2] < 2048) {
                result = -ENOMEM;
            } else {
                alt_ = {words[0], words[2], 0};
            }
        }
        if (get != 0) {
            Writes(get, result == 0 ? Words{old.sp, on ? 1u : old.size == 0 ? 2u : 0u, old.size} : Words{});
        }
        return result;
    }

    // sigreturn: the level below goes on with what the frame at sp holds.
    void Returned(const Context& now) {
        const bool rt = now.regs[7] == 173;
        Level& level = Top();
        std::uint64_t mask = 0;
        Context back = Frame(now.regs[13] + (rt ? 128 : 0), &mask);
        if ((back.regs[15] & 1) != 0) {
            back.regs[15] &= ~1u;
            back.cpsr |= kT;
        }
        if (levels_.size() > 1) {
            if (now.regs[13] != level.top || rt != level.rt) {
                Broke("a handler came back through the wrong sigreturn");
                return;
            }
            levels_.pop_back();
        }
        Top().want = back;
        Top().mask = mask & ~kNeverBlocked;
        Settle();
    }

    armbat::GuestArena& arena_;
    A32Machine machine_;
    std::unique_ptr<armbat::GuestKernel> kernel_;
    prop::Random* random_ = nullptr;
    Features features_;
    std::string broke_;
    std::string story_;
    std::vector<Level> levels_;
    // Each pending signal and the si_code of every time it was sent.
    std::map<int, std::vector<int>> pending_;
    std::uint64_t maybe_ = 0;  // ignored ones that go when their level runs next
    std::uint64_t loose_ = 0;
    Action actions_[65];
    A32Machine::AltStack alt_;
    std::vector<int> signals_;
    int steps_ = 0;
    std::uint32_t scratch_ = 0;
    int raised_ = 0;
    bool raised_write_ = false;
    std::uint32_t raised_address_ = 0;
    bool suspended_ = false;
    std::uint64_t suspend_mask_ = 0;
    const Slow* slow_ = nullptr;
    int slow_signal_ = 0;
    int epoll_ = ::epoll_create1(EPOLL_CLOEXEC);
    bool ended_ = false;
    bool jumped_ = false;  // a longjmp left a handler in this case
    bool far_jump_ = false;  // one left two
    bool landed_ = false;    // the last step was one into a handler
    std::uint32_t result_ = 0;
};

void Load(armbat::GuestArena& arena) {
    const auto put = [&](std::uint32_t at, const Words& words) {
        std::memcpy(arena.Ptr(at), words.data(), 4 * words.size());
    };
    const auto branch = [](std::uint32_t from, std::uint32_t to) { return 0xEA000000u | (((to - from - 8) >> 2) & 0xffffff); };
    put(kLoop, {0xEF000001, 0x012FFF1E, 0xEF000000, 0xEF000003, branch(kLoop + 16, kLoop)});
    // The same in Thumb: svc 1; it eq; bxeq lr; svc 0; svc 3; b
    put(kThumbLoop, {0xBF08DF01, 0xDF004770, 0xE7F9DF03});
    const std::uint32_t faults[] = {kLoad, kStore, kUndefined, kBreak};
    const std::uint32_t raise[] = {0xE5910000, 0xE5810000, 0xE7F000F0, 0xE1200070};
    for (int i = 0; i < 4; ++i) {
        put(faults[i], {raise[i], 0xE1A00000, 0xEF000003, branch(faults[i] + 12, kLoop)});
    }
    put(kReturn, {0xE12FFF1E});
    put(kTrap, {0xEFFFFFFF});
    put(kRestorer, {0xE3A07077, 0xEF000000});
    put(kRtRestorer, {0xE3A070AD, 0xEF000000});
    for (std::uint32_t i = 0; i < 8; ++i) {
        const std::uint32_t at = kHandlers + i * kHandlerSize;
        if (i < 4) {
            put(at, {0xEF000002, branch(at + 4, kLoop)});
        } else {
            const std::uint32_t offset = ((kThumbLoop - (at + 2) - 4) >> 1) & 0x7ff;
            put(at, {((0xE000 | offset) << 16) | 0xDF02});
        }
    }
}

}  // namespace

int main() {
    armbat::LogSetLevels(armbat::LogLevel::Off, armbat::LogLevel::Off);
    armbat::GuestArena arena;
    if (!arena.Map(kCode, 0x1000) || !arena.Map(kStackLow, kStackTop - kStackLow + 0x1000) || !arena.Map(kAlt[0], kAltSize) ||
        !arena.Map(kAlt[1], kAltSize) || !arena.Map(kScratch, 0x4000)) {
        std::printf("FAIL: no guest memory\n");
        return 1;
    }
    Load(arena);
    armbat::InitGuestSignals(arena);

    auto thread = std::make_unique<Thread>(arena);
    const auto with = [&](Features features) {
        return [&, features](prop::Random& random) {
            const std::string broke = thread->Run(random, features);
            if (!broke.empty()) {
                thread.reset();
                thread = std::make_unique<Thread>(arena);
            }
            return broke;
        };
    };
    prop::Check("signals as Linux delivers them", 1500, with({}));
    prop::Check("a pending signal goes when its action becomes ignore", 200, with({.ignore_drops = true}));
    prop::Check("a real-time signal sent twice runs twice", 200, with({.rt_queue = true}));
    prop::Check("a fault's handler that unblocks a pending signal", 200, with({.late_unblock = true}));
    prop::Check("a wait that only an ignored signal ends goes on", 200, with({.ignored_wait = true}));
    prop::Check("the old sigsuspend", 200, with({.old_suspend = true}));
    prop::Check("epoll_pwait waits with its mask", 200, with({.epoll_mask = true}));
    prop::Check("a longjmp into the handler below", 200, with({.outer_handler = true}));
    prop::Check("faults that each end in a longjmp", 200, with({.fault_chain = true}));
    return prop::Finish();
}
