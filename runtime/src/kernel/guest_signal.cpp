// Modified for Throwback32: kernel-style signal frames on the guest stack (siginfo, ucontext with the interrupted registers, mask and VFP state), sigreturn, per-thread masks, sigaltstack, SA_RESTART/SA_NODEFER/SA_RESETHAND, SIG_DFL actions and longjmp out of a handler; a fatal signal logs the guest's recent paths; a lost wakeup is re-sent; a fault inside a SIGSEGV handler follows the signal mask; pselect6/ppoll wait with the guest's temporary mask; a fault in a crash dumper's child ends only that child; an undefined instruction or BKPT reaches the guest's SIGILL/SIGTRAP handler; an alternate stack that is no longer mapped is logged and the handler runs on the thread stack; sigaltstack registrations are traced; a fault taken by the guest is logged, with its registers, before the handler runs; the first queued signals are traced with their target (a context lender is named), and a sigreturn that hands back an empty context is described; a signal for a context lender goes to the machine borrowing it (logged with its sender, and flagged when that is the sender itself), and a proxy thread takes the signals of a borrowed machine whose thread is out of guest code; the thread dump names where each running handler interrupted its thread; the resend thread's mutex and condition variable are never destroyed (exit used to destroy them under the waiting thread, which hangs glibc). A thread inside a library call (an HLE or JNI svc) has its signals taken by a proxy thread on a stand-in machine (StartHostCallSignalProxy), so a collector's suspend signal no longer waits for a Java call to return.
// Also: a SIGABRT a thread sends itself (abort) is logged with the guest frames above the call; a touch past the end of a mapped file is SIGBUS.
// Also: rt_sigtimedwait; POSIX timers (timer_create and friends) on host timers, whose signals carry SI_TIMER siginfo and count overruns while queued (a fatal one names the timer as its sender); a process signal every thread blocks goes to a thread waiting for it in rt_sigtimedwait, or to any thread when no guest thread sent it.
// Also: with SetGuestFatalAbort, a guest crash ends in abort() with the guest report as the abort message.
// Also: a guest crash leaves the app's crash record (WriteGuestCrash), with the registers and address of the fault behind it even when the game's own handler ran first.
// Also: a crash on memory that was the guest's copy of a mapped GL buffer says which one, and when it was unmapped.
#include "armbat/guest_signal.h"

#include <signal.h>
#include <string.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <array>
#include <atomic>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <chrono>
#include <condition_variable>
#include <ctime>
#include <iterator>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include <android/log.h>
#if defined(__ANDROID__)
#include <android/set_abort_message.h>
#endif

#include "armbat/log.h"

#include "armbat/a32_machine.h"
#include "armbat/crash_handler.h"
#include "armbat/guest_arena.h"
#include "armbat/guest_modules.h"
#include "armbat/guest_pthread.h"
#include "armbat/guest_ptrace.h"
#include "armbat/hle.h"

namespace armbat {
namespace {

// The sigreturn trampolines a handler returns through when it did not supply
// its own restorer (bionic before Android P does not). The page sits between the
// page the platform lended contexts use (0x00d00000) and the HLE stub region,
// which nothing else claims. ARM code: mov r7, #nr; svc #0.
constexpr std::uint32_t kTrampolinePage = 0x00d80000;
constexpr std::uint32_t kTrampolinePageSize = 0x1000;
constexpr std::uint32_t kSigreturnStub = kTrampolinePage;
constexpr std::uint32_t kRtSigreturnStub = kTrampolinePage + 8;
constexpr std::uint32_t kArmMovR7 = 0xe3a07000u;
constexpr std::uint32_t kArmSvc0 = 0xef000000u;
constexpr std::uint32_t kNrSigreturn = 119;
constexpr std::uint32_t kNrRtSigreturn = 173;

// The host signal that breaks a guest thread out of a blocking syscall. It has
// to be one the platform does not use for anything else and whose handler may
// return: SIGUSR2 is free on Android, SIGSEGV belongs to the JIT's fault path.
constexpr int kWakeupSignal = SIGUSR2;

// sa_flags as the ARM kernel defines them.
constexpr std::uint32_t kSaSiginfo = 0x00000004u;
constexpr std::uint32_t kSaRestorer = 0x04000000u;
constexpr std::uint32_t kSaOnstack = 0x08000000u;
constexpr std::uint32_t kSaRestart = 0x10000000u;
constexpr std::uint32_t kSaNodefer = 0x40000000u;
constexpr std::uint32_t kSaResethand = 0x80000000u;
constexpr std::uint32_t kSigDfl = 0;
constexpr std::uint32_t kSigIgn = 1;

constexpr std::int32_t kSiUser = 0;
constexpr std::int32_t kSiTkill = -6;
constexpr std::int32_t kSiTimer = -2;

// sigev_notify values the kernel accepts for timer_create.
constexpr std::int32_t kSigevSignal = 0;
constexpr std::int32_t kSigevNone = 1;
constexpr std::int32_t kSigevThreadId = 4;
constexpr std::int32_t kSegvMaperr = 1;  // the page is not mapped at all
constexpr std::int32_t kBusAdrerr = 2;   // the page is mapped, the file under it has ended

constexpr std::uint32_t kSsOnstack = 1;
constexpr std::uint32_t kSsDisable = 2;
constexpr std::uint32_t kSsAutodisarm = 1u << 31;
constexpr std::uint32_t kMinSigstksz = 2048;

// The frames of arch/arm/kernel/signal.c, byte for byte:
//   struct sigframe    { struct ucontext uc; unsigned long retcode[4]; };
//   struct rt_sigframe { struct siginfo info; struct sigframe sig; };
// ucontext: flags, link, stack_t, sigcontext, a 128-byte sigset area, then
// uc_regspace (8-aligned) holding the VFP block and an end marker.
constexpr std::uint32_t kSiginfoSize = 128;
constexpr std::uint32_t kUcLink = 0x04;
constexpr std::uint32_t kUcStack = 0x08;
constexpr std::uint32_t kUcMcontext = 0x14;
constexpr std::uint32_t kUcSigmask = 0x68;
constexpr std::uint32_t kUcRegspace = 0xe8;
constexpr std::uint32_t kUcontextSize = 0x2e8;
constexpr std::uint32_t kSigframeSize = kUcontextSize + 16;
constexpr std::uint32_t kRtSigframeSize = kSiginfoSize + kSigframeSize;
// sigcontext words: trap_no, error_code, oldmask, r0-r10, fp, ip, sp, lr, pc,
// cpsr, fault_address.
constexpr std::uint32_t kScTrapNo = 0;
constexpr std::uint32_t kScErrorCode = 1;
constexpr std::uint32_t kScOldmask = 2;
constexpr std::uint32_t kScR0 = 3;
constexpr std::uint32_t kScCpsr = 19;
constexpr std::uint32_t kScFaultAddress = 20;
// struct vfp_sigframe: magic, size, d0-d31, fpscr, then fpexc/fpinst/fpinst2.
constexpr std::uint32_t kVfpMagic = 0x56465001u;
constexpr std::uint32_t kVfpSize = 0x120;
constexpr std::uint32_t kVfpRegs = 8;
constexpr std::uint32_t kVfpFpscr = 8 + 256;
constexpr std::uint32_t kVfpFpexc = 272;
constexpr std::uint32_t kFpexcEnable = 0x40000000u;

constexpr std::uint32_t kTrapUndefined = 6;
constexpr std::uint32_t kTrapDataAbort = 14;
constexpr std::uint32_t kFsrWrite = 1u << 11;

constexpr std::uint32_t kThumbBit = 0x20u;
constexpr std::uint32_t kUserMode = 0x10u;
// What user code may set in CPSR: N Z C V Q, IT, GE, E and T.
constexpr std::uint32_t kCpsrUserBits = 0xfe0ffe20u;
constexpr std::uint32_t kCpsrItBits = 0x0600fc00u;
constexpr std::uint32_t kCpsrEBit = 0x00000200u;

constexpr std::uint64_t Bit(int signal) {
    return 1ull << (signal - 1);
}

GuestArena* g_arena = nullptr;
std::mutex g_actions_mutex;
GuestSigaction g_actions[65];
std::atomic<bool> g_ready{false};

// rt_sigsuspend's caller mask, which the frame of the signal that ends the
// suspend saves instead of the temporary one (the kernel's saved_sigmask).
thread_local std::optional<std::uint64_t> t_suspend_mask;

// The ucontext each handler running on this thread returned through, innermost
// last; 0 until its sigreturn.
thread_local std::vector<std::uint32_t> t_returns;

// Where each handler running now interrupted its thread, innermost last, for
// the thread dump (DescribeGuestSignalFrames). A thread a collector stopped
// sits in sigsuspend inside its handler, and its own pc only names that; a
// lock it held when the signal came is what the rest of the process waits on.
struct HandlerFrame {
    const A32Machine* machine;
    int signal;
    std::uint32_t pc;
    std::uint32_t lr;
};
std::mutex g_frames_mutex;
std::vector<HandlerFrame> g_frames;

class HandlerFrameNote {
public:
    HandlerFrameNote(const A32Machine& machine, int signal, std::uint32_t pc, std::uint32_t lr)
        : machine_(&machine) {
        const std::lock_guard lock(g_frames_mutex);
        g_frames.push_back(HandlerFrame{&machine, signal, pc, lr});
    }
    ~HandlerFrameNote() {
        const std::lock_guard lock(g_frames_mutex);
        for (auto it = g_frames.rbegin(); it != g_frames.rend(); ++it) {
            if (it->machine == machine_) {
                g_frames.erase(std::next(it).base());
                return;
            }
        }
    }
    HandlerFrameNote(const HandlerFrameNote&) = delete;
    HandlerFrameNote& operator=(const HandlerFrameNote&) = delete;

private:
    const A32Machine* machine_;
};

void WakeupHandler(int) {
    // The syscall that was interrupted returns EINTR by itself. The guest signal
    // handler runs later, on the guest thread, at a safe point.
}

std::uint32_t* Words(std::uint32_t address) {
    return reinterpret_cast<std::uint32_t*>(g_arena->Ptr(address));
}

std::uint64_t SteadyNanos() {
    timespec now{};
    ::clock_gettime(CLOCK_MONOTONIC, &now);
    return static_cast<std::uint64_t>(now.tv_sec) * 1'000'000'000ull +
           static_cast<std::uint64_t>(now.tv_nsec);
}

// The wakeup of a thread in a syscall can be lost: it may land after the svc's
// entry looked for a deliverable signal and before the host syscall blocks, and
// the empty handler leaves nothing behind for the syscall to see. A collector
// would wait for that thread forever, so a thread whose signal is still waiting
// after this long is woken again. Only threads in guest code or a guest svc:
// one inside a host call would get EINTR in library code that never expects it.
constexpr std::uint64_t kResendNanos = 50'000'000ull;
// Never destroyed: the resend thread waits on them for the process's life, and
// destroying a condition variable with a waiter is undefined. glibc's
// pthread_cond_destroy blocks until the waiter leaves, so exit() hung in this
// object's static destructor (the x86_64 host build; bionic returns at once).
std::mutex& g_resend_mutex = *new std::mutex;
std::condition_variable& g_resend_cv = *new std::condition_variable;
std::uint64_t g_resend_generation = 0;  // bumped by every wakeup sent
bool g_resend_armed = false;

void StartHostCallSignalProxy(A32Machine& machine);

void ResendLoop() {
    std::unique_lock lock(g_resend_mutex);
    for (;;) {
        g_resend_cv.wait(lock, [] { return g_resend_armed; });
        const std::uint64_t generation = g_resend_generation;
        lock.unlock();
        std::this_thread::sleep_for(std::chrono::nanoseconds(kResendNanos));
        bool waiting = false;
        const std::uint64_t now = SteadyNanos();
        VisitLiveGuestThreads([&](A32Machine& machine, std::uint32_t tid) {
            if (!machine.HasPendingSignal()) {
                return false;
            }
            waiting = true;
            const std::uint64_t since = machine.PendingSignalSince();
            if (since != 0 && now > since && now - since >= kResendNanos) {
                const std::uint32_t busy = machine.BusyThread();
                if (machine.HostCallLendable()) {
                    StartHostCallSignalProxy(machine);  // its thread is in a library call
                } else if (machine.HleCallName() != nullptr) {
                    // inside an HLE call that is not lent: EINTR would land in
                    // library code that never expects it
                } else if (machine.EntryGated() && busy == 0) {
                    StartGuestSignalProxy(machine);  // its thread is in Java
                } else {
                    ::syscall(__NR_tgkill, ::getpid(),
                              static_cast<int>(machine.EntryGated() ? busy : tid), kWakeupSignal);
                }
            }
            return false;
        });
        lock.lock();
        // A wakeup sent while the table was being read arms the next round.
        if (!waiting && generation == g_resend_generation) {
            g_resend_armed = false;
        }
    }
}

void ArmResend() {
    {
        const std::lock_guard lock(g_resend_mutex);
        g_resend_armed = true;
        ++g_resend_generation;
    }
    g_resend_cv.notify_one();
}

// The kernel's default action for a signal nobody handles.
enum class Default { kIgnore, kStop, kTerminate };

Default DefaultAction(int signal) {
    switch (signal) {
    case SIGCHLD:
    case SIGURG:
    case SIGWINCH:
    case SIGCONT:
    // Android's runtime blocks these three in every app thread before any app
    // code runs (ART's Runtime::BlockSignals), so in an app process they never
    // terminate it.
    case SIGPIPE:
    case SIGQUIT:
    case SIGUSR1:
        return Default::kIgnore;
    case SIGSTOP:
    case SIGTSTP:
    case SIGTTIN:
    case SIGTTOU:
        return Default::kStop;
    default:
        return Default::kTerminate;
    }
}

// Linux discards a signal at generation when it would be ignored anyway, unless
// it is blocked: then it waits, because the disposition may change first.
bool Discarded(int signal, const GuestSigaction& action) {
    if (action.handler == kSigIgn) {
        return true;
    }
    return action.handler == kSigDfl && DefaultAction(signal) == Default::kIgnore;
}

// Drops what is due and has nothing to run, as the kernel does before it
// decides whether a wait has ended.
void DropDiscarded(A32Machine& machine) {
    const std::uint64_t due = machine.PendingSignals() & ~machine.BlockedSignals();
    for (int signal = 1; due != 0 && signal <= 64; ++signal) {
        if ((due & Bit(signal)) != 0 && Discarded(signal, GetGuestSignalAction(signal))) {
            machine.TakePendingSignalIn(Bit(signal));
        }
    }
}

std::atomic<bool> g_fatal_abort{false};

// The signals the platform's crash_dump takes (bionic's debuggerd handler).
bool CrashSignal(int signal) {
    switch (signal) {
    case SIGSEGV:
    case SIGBUS:
    case SIGILL:
    case SIGFPE:
    case SIGABRT:
    case SIGTRAP:
    case SIGSYS:
    case SIGSTKFLT:
        return true;
    default:
        return false;
    }
}

// The fault this thread's handler was last given. A crash reporter (bionic's
// linker installs one, games add their own) sees the fault first and then lets
// the default action end the process, by a signal it sends itself: by then the
// address is gone, and the registers are often the reporter's.
struct TakenFault {
    const A32Machine* machine = nullptr;  // null: none, or the handler recovered from it
    GuestCrash crash;
    bool in_handler = false;
};
thread_local TakenFault t_fault;

void RecordGuestCrash(const A32Machine& machine, int signal) {
    const A32Machine::GuestContext context = machine.SaveContext();
    GuestCrash crash;
    if (t_fault.machine == &machine &&
        (t_fault.in_handler || t_fault.crash.regs[15] == context.regs[15])) {
        crash = t_fault.crash;
    } else {
        crash.regs = context.regs;
        crash.cpsr = context.cpsr;
    }
    crash.signal = signal;
    // Logged first: the record ends with the log's last lines.
    char was[128];
    if (crash.fault_signal == SIGSEGV && DescribeReturnedGlBuffer(crash.fault_address, was, sizeof(was))) {
        ARMBAT_LOG_ERROR("Armbat", "fault: 0x%08x was %s", crash.fault_address, was);
    }
    WriteGuestCrash(machine, crash);
}

// Ends the container's process the way an unhandled fatal signal ends one on a
// device. The frames of the thread that took it are the only record of why.
[[noreturn]] void KillGuestProcess(A32Machine& machine, int signal, std::uint32_t origin) {
    // First: what follows takes locks and allocates, and a signal like SIGKILL
    // or SIGTERM is how some games quit.
    if (CrashSignal(signal)) {
        RecordGuestCrash(machine, signal);
    }
    const std::uint32_t sp = machine.Reg(13);
    std::string frames;
    for (std::uint32_t address : machine.GuestReturnAddresses(sp, 0x800)) {
        frames += " " + DescribeGuestAddress(address);
        if (frames.size() > 600) {
            break;
        }
    }
    const bool timer = (origin & A32Machine::kSignalFromTimer) != 0;
    // About one logcat line: the frames are the record of why, so they must not be cut short.
    char report[4000];
    std::snprintf(report, sizeof(report),
                  "guest killed by signal %d (%s, SIG_DFL) on tid %d, sender %s %u%s, pc %s, frames:%s",
                  signal, ::strsignal(signal), ::gettid(), timer ? "timer" : "tid",
                  timer ? origin & A32Machine::kSignalTimerIdMask
                        : origin & ~A32Machine::kSignalFromProcess,
                  !timer && (origin & A32Machine::kSignalFromProcess) != 0 ? " (kill)" : "",
                  DescribeGuestAddress(machine.Reg(15)).c_str(), frames.c_str());
    ARMBAT_LOG_ERROR("Armbat", "signal: %s", report);
    // An abort is nearly always a failed check, and the frame that failed it is
    // just above the abort frames: enough of the stack to see what was written.
    for (int row = 0; row < 24; ++row) {
        std::uint32_t words[8];
        bool ok = true;
        for (int word = 0; word < 8 && ok; ++word) {
            ok = machine.ReadGuestWord(sp + static_cast<std::uint32_t>(row * 32 + word * 4),
                                       &words[word]);
        }
        if (!ok) {
            break;
        }
        ARMBAT_LOG_WARN("Armbat", "signal stack +%03x: %08x %08x %08x %08x %08x %08x %08x %08x",
                        row * 32, words[0], words[1], words[2], words[3], words[4], words[5],
                        words[6], words[7]);
    }
    // A crash handler that re-raises a SIGSEGV ends here, not in the fault
    // report; the failed lookup (" = -2") often names the file behind it.
    LogGuestPathTrace("signal ");
    LogFlush();
#if defined(__ANDROID__)
    if (g_fatal_abort.load() && CrashSignal(signal)) {
        android_set_abort_message(report);
        ::abort();
    }
#endif
    ::kill(::getpid(), SIGKILL);
    for (;;) {
        ::pause();
    }
}

// Syscalls the kernel restarts after a SA_RESTART handler instead of failing
// them with EINTR (ERESTARTSYS). Sleeps, polls, sigsuspend and timed waits are
// not among them: they return EINTR whatever the flag says.
bool Restartable(const A32Machine& machine, std::uint32_t number) {
    switch (number) {
    case 3:    // read
    case 4:    // write
    case 5:    // open
    case 54:   // ioctl
    case 55:   // fcntl (F_SETLKW)
    case 114:  // wait4
    case 143:  // flock
    case 145:  // readv
    case 146:  // writev
    case 180:  // pread64
    case 181:  // pwrite64
    case 221:  // fcntl64
    case 280:  // waitid
    case 283:  // connect
    case 285:  // accept
    case 289:  // send
    case 290:  // sendto
    case 291:  // recv
    case 292:  // recvfrom
    case 296:  // sendmsg
    case 297:  // recvmsg
    case 322:  // openat
    case 366:  // accept4
        return true;
    case 240: {  // futex: a wait without a timeout
        const std::uint32_t op = machine.Reg(1) & 0x7f;
        return (op == 0 /* FUTEX_WAIT */ || op == 9 /* FUTEX_WAIT_BITSET */) &&
               machine.Reg(3) == 0;
    }
    default:
        return false;
    }
}

// What the kernel does to an interrupted syscall before it builds the frame:
// with SA_RESTART (or no handler at all) a restartable call goes back to its
// svc with its first argument, otherwise it returns EINTR.
void RestartIfDue(A32Machine& machine, const A32Machine::InterruptedSyscall& call,
                  const GuestSigaction* action) {
    if (static_cast<std::int32_t>(machine.Reg(0)) != -EINTR ||
        call.number == kNrSigreturn || call.number == kNrRtSigreturn ||
        !Restartable(machine, call.number)) {
        return;
    }
    if (action != nullptr && (action->flags & kSaRestart) == 0) {
        return;
    }
    machine.SetReg(0, call.entry_r0);
    machine.SetReg(15, call.svc_pc);
}

// Reads a ucontext back into `context` and `mask`, as rt_sigreturn does.
void ReadUcontext(std::uint32_t uc, A32Machine::GuestContext& context, std::uint64_t* mask) {
    const std::uint32_t* sc = Words(uc + kUcMcontext);
    for (std::uint32_t index = 0; index < 16; ++index) {
        context.regs[index] = sc[kScR0 + index];
    }
    std::uint32_t cpsr = (sc[kScCpsr] & kCpsrUserBits) | kUserMode;
    std::uint32_t& pc = context.regs[15];
    if ((pc & 1u) != 0) {
        // An exception handler is often a Thumb pointer with the bit still in it.
        pc &= ~1u;
        cpsr |= kThumbBit;
    }
    context.cpsr = cpsr;
    std::memcpy(mask, g_arena->Ptr(uc + kUcSigmask), sizeof(*mask));
    const std::uint32_t* vfp = Words(uc + kUcRegspace);
    if (vfp[0] == kVfpMagic && vfp[1] == kVfpSize) {
        std::memcpy(context.ext.data(), g_arena->Ptr(uc + kUcRegspace + kVfpRegs), 256);
        context.fpscr = vfp[kVfpFpscr / 4];
    }
}

// SIGSEGV details of a fault; zero for an asynchronous signal.
struct FaultDetail {
    std::uint32_t address = 0;
    std::uint32_t trap_no = 0;
    std::uint32_t error_code = 0;
};

enum class Outcome {
    kResumed,    // the handler returned and the thread continues where it says
    kUnchanged,  // the handler returned the context it was given
    kFailed,     // no frame could be built, or the handler's run was stopped
};

// Builds the kernel's frame for `signal` on this thread's stack, runs the
// handler and applies what its sigreturn hands back.
Outcome RunHandler(A32Machine& machine, int signal, const GuestSigaction& action,
                   const std::array<std::uint32_t, 6>& info, const FaultDetail& fault) {
    const A32Machine::GuestContext interrupted = machine.SaveContext();
    const std::uint64_t saved_mask = t_suspend_mask.value_or(machine.BlockedSignals());
    t_suspend_mask.reset();

    // The frame goes below the interrupted sp, or at the top of the alternate
    // stack when the handler asked for it and the thread is not already on it.
    const A32Machine::AltStack alt = machine.SignalAltStack();
    const std::uint32_t interrupted_sp = interrupted.regs[13];
    const bool alt_enabled = (alt.flags & kSsDisable) == 0 && alt.size != 0;
    const bool on_alt = alt_enabled && interrupted_sp - alt.sp < alt.size;
    std::uint32_t sp = interrupted_sp;
    bool frame_on_alt = on_alt;
    if ((action.flags & kSaOnstack) != 0 && alt_enabled && !on_alt) {
        sp = alt.sp + alt.size;
        frame_on_alt = true;
    }
    const bool rt = (action.flags & kSaSiginfo) != 0;
    const std::uint32_t size = rt ? kRtSigframeSize : kSigframeSize;
    std::uint32_t frame = (sp - size) & ~7u;
    if (frame_on_alt && !on_alt && !g_arena->IsMapped(frame, size)) {
        // The alternate stack the guest registered is gone: a sigaltstack
        // pointing at memory that was unmapped (or never mapped) since. The
        // kernel would kill the thread here. Running the handler on the
        // interrupted stack instead lets the guest's crash reporter say what
        // happened, which is the only thing it was going to do.
        const std::uint32_t fallback = (interrupted_sp - size) & ~7u;
        ARMBAT_LOG_WARN("Armbat",
                        "signal: the alternate stack 0x%08x+0x%x of tid %d is not mapped; "
                        "signal %d runs on the thread stack at sp 0x%08x",
                        alt.sp, alt.size, ::gettid(), signal, interrupted_sp);
        if (g_arena->IsMapped(fallback, size)) {
            sp = interrupted_sp;
            frame = fallback;
            frame_on_alt = false;
        }
    }
    if (!g_arena->IsMapped(frame, size)) {
        ARMBAT_LOG_WARN("Armbat",
                        "signal: no room for the frame of signal %d below sp 0x%08x on tid %d",
                        signal, sp, ::gettid());
        machine.SetBlockedSignals(saved_mask);
        return Outcome::kFailed;
    }
    std::memset(g_arena->Ptr(frame), 0, size);
    const std::uint32_t uc = rt ? frame + kSiginfoSize : frame;
    if (rt) {
        std::memcpy(g_arena->Ptr(frame), info.data(), sizeof(info));
    }

    std::uint32_t* const stack = Words(uc + kUcStack);
    stack[0] = alt.sp;
    stack[1] = on_alt ? kSsOnstack : (alt_enabled ? 0u : kSsDisable);
    stack[2] = alt.size;
    Words(uc + kUcLink)[0] = 0;

    std::uint32_t* const sc = Words(uc + kUcMcontext);
    sc[kScTrapNo] = fault.trap_no;
    sc[kScErrorCode] = fault.error_code;
    sc[kScOldmask] = static_cast<std::uint32_t>(saved_mask);
    for (std::uint32_t index = 0; index < 16; ++index) {
        sc[kScR0 + index] = interrupted.regs[index];
    }
    sc[kScCpsr] = interrupted.cpsr;
    sc[kScFaultAddress] = fault.address;
    std::memcpy(g_arena->Ptr(uc + kUcSigmask), &saved_mask, sizeof(saved_mask));

    std::uint32_t* const vfp = Words(uc + kUcRegspace);
    vfp[0] = kVfpMagic;
    vfp[1] = kVfpSize;
    std::memcpy(g_arena->Ptr(uc + kUcRegspace + kVfpRegs), interrupted.ext.data(), 256);
    vfp[kVfpFpscr / 4] = interrupted.fpscr;
    vfp[kVfpFpexc / 4] = kFpexcEnable;
    // vfp[kVfpSize / 4] stays 0: the end marker.

    // retcode, as the kernel writes it for a debugger's benefit; the handler
    // returns through the restorer or the trampoline page.
    std::uint32_t* const retcode = Words(uc + kUcontextSize);
    retcode[0] = kArmMovR7 | (rt ? kNrRtSigreturn : kNrSigreturn);
    retcode[1] = kArmSvc0;

    std::uint64_t handler_mask = machine.BlockedSignals() | action.mask;
    if ((action.flags & kSaNodefer) == 0) {
        handler_mask |= Bit(signal);
    }
    machine.SetBlockedSignals(handler_mask);
    if ((action.flags & kSaResethand) != 0) {
        const std::lock_guard lock(g_actions_mutex);
        g_actions[signal] = GuestSigaction{};
    }

    // The handler starts with the interrupted register file: the kernel only
    // sets the arguments, sp, lr and pc, so r3-r12 are the code's own.
    A32Machine::GuestContext entry = interrupted;
    entry.regs[0] = static_cast<std::uint32_t>(signal);
    if (rt) {
        entry.regs[1] = frame;
        entry.regs[2] = uc;
    }
    entry.regs[13] = frame;
    entry.regs[14] = (action.flags & kSaRestorer) != 0 && action.restorer != 0
                         ? action.restorer
                         : (rt ? kRtSigreturnStub : kSigreturnStub);
    entry.regs[15] = action.handler & ~1u;
    entry.cpsr = (interrupted.cpsr & ~(kCpsrItBits | kThumbBit | kCpsrEBit)) |
                 ((action.handler & 1u) != 0 ? kThumbBit : 0u);
    machine.ClearExclusiveState();

    t_returns.push_back(0);
    const HandlerFrameNote note(machine, signal, interrupted.regs[15], interrupted.regs[14]);
    const A32Machine::ContextEnd end = machine.RunGuestContext(
        entry, frame_on_alt ? alt.sp : 0u, frame + size);
    const std::uint32_t returned_uc = t_returns.back();
    t_returns.pop_back();

    const bool frame_lost = end == A32Machine::ContextEnd::kReturned && returned_uc == 0;
    switch (frame_lost ? A32Machine::ContextEnd::kStopped : end) {
    case A32Machine::ContextEnd::kReturned: {
        A32Machine::GuestContext resumed = interrupted;
        std::uint64_t mask = saved_mask;
        ReadUcontext(returned_uc, resumed, &mask);
        if (resumed.regs[15] == 0 && resumed.regs[13] == 0) {
            // A sigreturn that hands back an empty register file ends the thread
            // at address 0 with nothing else to say. Which frame it read, and
            // whether that is the frame this delivery wrote, tells a frame
            // overwritten while the handler ran from a sigreturn of another one.
            const std::uint32_t* words = Words(returned_uc + kUcMcontext);
            ARMBAT_LOG_ERROR("Armbat",
                             "signal: handler for %d on tid %d returned an empty context: "
                             "frame 0x%08x uc 0x%08x, sigreturn read 0x%08x (%s), alt %d "
                             "0x%08x+0x%x, interrupted pc=0x%08x sp=0x%08x, words %08x %08x "
                             "%08x %08x",
                             signal, ::gettid(), frame, uc, returned_uc,
                             returned_uc == uc ? "same" : "another", frame_on_alt ? 1 : 0,
                             alt.sp, alt.size, interrupted.regs[15], interrupted_sp, words[0],
                             words[1], words[2], words[3]);
        }
        machine.RestoreContext(resumed);
        machine.SetBlockedSignals(mask);
        return resumed.regs[15] == interrupted.regs[15] && resumed.cpsr == interrupted.cpsr
                   ? Outcome::kUnchanged
                   : Outcome::kResumed;
    }
    case A32Machine::ContextEnd::kAbandoned: {
        // A longjmp out of the handler: the code it jumped to has been running
        // on the handler's Jit and continues on this one. The mask is whatever
        // that code left (siglongjmp restores its own with sigprocmask).
        static thread_local bool logged = false;
        if (!logged) {
            logged = true;
            ARMBAT_LOG_INFO("Armbat", "signal: handler for %d left by longjmp on tid %d", signal,
                            ::gettid());
        }
        machine.RestoreContext(entry);
        return Outcome::kResumed;
    }
    case A32Machine::ContextEnd::kStopped:
        break;
    }
    // The handler's run was stopped (its thread exited, or it failed): so is the
    // code it interrupted.
    machine.SetBlockedSignals(saved_mask);
    machine.Stop();
    return Outcome::kFailed;
}

// Who stands behind a context lender (see SetGuestSignalRedirect).
std::mutex g_redirect_mutex;
GuestSignalRedirect g_redirect;

A32Machine* Redirected(A32Machine& machine) {
    GuestSignalRedirect redirect;
    {
        const std::lock_guard lock(g_redirect_mutex);
        redirect = g_redirect;
    }
    return redirect ? redirect(machine) : nullptr;
}

// A thread inside a library call: a proxy thread takes its deliverable signals
// on the call's stand-in machine (see A32Machine::HostCallLendable) and gives
// the call back when none is left. The owner cannot finish the call, and so
// cannot go away, before then, so the thread may keep a plain reference.
void StartHostCallSignalProxy(A32Machine& machine) {
    if (!machine.TakeHostCall()) {
        return;  // the call ended, or a proxy already has it
    }
    static std::atomic<int> logged{0};
    if (logged.fetch_add(1, std::memory_order_relaxed) < 20) {
        const char* hle = machine.HleCallName();
        ARMBAT_LOG_INFO("Armbat",
                        "signal: tid %u is inside a library call (%s); a proxy thread takes its "
                        "signals on a stand-in",
                        machine.BusyThread(), hle != nullptr ? hle : "JNI or HLE svc");
    }
    std::thread([&machine] {
        UnblockGuestSignalWakeup();
        do {
            machine.HostCallStandIn().RunSafePoint();
        } while (!machine.ReturnHostCall());
    }).detach();
}

// Queues `signal` on `target`, run by host thread `tid`, and interrupts it.
int QueueSignal(A32Machine& target, std::uint32_t tid, int signal, std::uint32_t origin) {
    const GuestSigaction action = GetGuestSignalAction(signal);
    const bool blocked = (target.BlockedSignals() & Bit(signal)) != 0;
    if (!blocked && Discarded(signal, action)) {
        return 0;
    }
    if (signal == SIGKILL) {
        KillGuestProcess(target, signal, origin);
    }
    if (signal == SIGSTOP) {
        ARMBAT_LOG_INFO("Armbat", "signal: SIGSTOP to tid %u dropped: job control not emulated",
                        tid);
        return 0;
    }
    // A thread whose library call a proxy has: the stand-in takes the signal
    // (a collector's restart reaches the suspend handler running there).
    if (A32Machine* const stand_in = target.ForwardSignalToStandIn(
            static_cast<std::uint32_t>(signal), origin)) {
        const std::uint32_t runner = stand_in->BusyThread();
        if (stand_in->HostCallLendable()) {
            StartHostCallSignalProxy(*stand_in);  // the handler made a library call
        } else if (runner != 0 && runner != static_cast<std::uint32_t>(::gettid())) {
            ::syscall(__NR_tgkill, ::getpid(), static_cast<int>(runner), kWakeupSignal);
        }
        return 0;
    }
    target.RequestSignal(static_cast<std::uint32_t>(signal), origin);
    // Which thread a signal lands on. A context lender is a guest thread parked
    // for good whose TLS a platform thread borrows: a collector that stops
    // "that" thread by its pthread reaches the lender, and the borrower, which
    // runs the code, goes on unstopped and unscanned.
    {
        const std::string where = DescribeGuestAddress(target.Reg(15));
        const bool lender = where.rfind("libarmbat_attach.so", 0) == 0;
        static std::atomic<int> traced{0};
        static std::atomic<int> lenders{0};
        const bool timer = (origin & A32Machine::kSignalFromTimer) != 0;
        if (timer) {
            // A timer may fire every few milliseconds; its signals would use up
            // the budget the rare ones need.
        } else if (lender ? lenders.fetch_add(1, std::memory_order_relaxed) < 40
                          : traced.fetch_add(1, std::memory_order_relaxed) < 40) {
            // abort() is a SIGABRT a thread sends itself; the pc is always
            // tgkill, and only the frames above it name the code that gave up.
            std::string frames;
            if (signal == SIGABRT && (origin & ~A32Machine::kSignalFromProcess) == tid) {
                frames = ", frames:";
                for (std::uint32_t address :
                     target.GuestReturnAddresses(target.Reg(13), 0x800)) {
                    frames += " " + DescribeGuestAddress(address);
                    if (frames.size() > 600) {
                        break;
                    }
                }
            }
            ARMBAT_LOG_INFO("Armbat", "signal: %d from tid %u to tid %u at %s%s%s%s", signal,
                            origin & ~A32Machine::kSignalFromProcess, tid, where.c_str(),
                            blocked ? " (blocked)" : "",
                            lender ? " (a context lender: its borrower is not stopped)" : "",
                            frames.c_str());
        }
    }
    if (blocked) {
        return 0;  // a wakeup would only make the thread's syscall fail with EINTR
    }

    // A collector waits for every thread it signalled; a thread that does not
    // come to a safe point (a long host call, a JNI call into Java) is the
    // next hang, and this line names it.
    const std::uint64_t since = target.PendingSignalSince();
    const std::uint64_t now = SteadyNanos();
    if (since != 0 && now > since && now - since > 200'000'000ull) {
        static std::atomic<std::uint64_t> last_report{0};
        std::uint64_t last = last_report.load(std::memory_order_relaxed);
        if (now - last > 1'000'000'000ull && last_report.compare_exchange_strong(last, now)) {
            const char* hle = target.HleCallName();
            ARMBAT_LOG_WARN("Armbat",
                            "signal: tid %u has had a signal waiting %llu ms (inside %s, last "
                            "syscall %u, executing %d)",
                            tid, static_cast<unsigned long long>((now - since) / 1'000'000ull),
                            hle != nullptr ? hle : "guest code", target.LastSyscall(),
                            target.Executing() ? 1 : 0);
        }
    }

    // A machine a platform thread borrows, between its calls into guest code:
    // nobody runs it, so a proxy takes the signal on it (see
    // StartGuestSignalProxy). Inside a call, the thread running it is woken.
    if (target.EntryGated()) {
        const std::uint32_t busy = target.BusyThread();
        if (busy == 0) {
            StartGuestSignalProxy(target);
            return 0;
        }
        tid = busy;
    }

    // A thread blocked in a syscall has no instruction stream to interrupt: the
    // host signal makes that syscall fail with EINTR, and its way out is the
    // safe point where the handler is delivered. One inside a library call
    // (Java, a platform wait) has no syscall to interrupt either: a proxy
    // takes the signal for it, as the kernel would run the handler there.
    if (!blocked && tid != static_cast<std::uint32_t>(::gettid()) && target.HostCallLendable()) {
        StartHostCallSignalProxy(target);
        return 0;
    }
    if (tid != static_cast<std::uint32_t>(::gettid())) {
        ::syscall(__NR_tgkill, ::getpid(), static_cast<int>(tid), kWakeupSignal);
        ArmResend();
    }
    return 0;
}

// POSIX timers. A host timer on the guest's clock calls FireGuestTimer (on a
// host thread) for each expiry, with the guest timer id as its value.
struct GuestTimer {
    timer_t host{};
    std::int32_t notify = kSigevSignal;
    int signo = SIGALRM;
    std::uint32_t value = 0;
    std::uint32_t tid = 0;
    // Expiries since its signal was queued (the kernel's it_overrun), and the
    // count the last delivered signal carried (timer_getoverrun).
    std::uint32_t overrun = 0;
    std::uint32_t overrun_last = 0;
};
std::mutex g_timers_mutex;
std::map<std::int32_t, GuestTimer> g_timers;
std::int32_t g_next_timer_id = 0;

std::uint32_t AddOverrun(std::uint32_t total, std::uint32_t more) {
    // DELAYTIMER_MAX is INT_MAX.
    const std::uint64_t sum = static_cast<std::uint64_t>(total) + more;
    return sum > 0x7fffffffu ? 0x7fffffffu : static_cast<std::uint32_t>(sum);
}

// The siginfo words of a signal being taken (delivered or waited for): an
// SI_TIMER one for a timer's signal, which also takes the overruns counted
// while it was queued; SI_USER (kill) or SI_TKILL otherwise. Empty for the
// signal of a timer deleted since: the kernel drops it with the timer.
std::optional<std::array<std::uint32_t, 6>> TakeSiginfo(int signal, std::uint32_t origin) {
    if ((origin & A32Machine::kSignalFromTimer) != 0) {
        const auto id = static_cast<std::int32_t>(origin & A32Machine::kSignalTimerIdMask);
        const std::lock_guard lock(g_timers_mutex);
        const auto it = g_timers.find(id);
        if (it == g_timers.end()) {
            return std::nullopt;
        }
        GuestTimer& timer = it->second;
        timer.overrun_last = timer.overrun;
        timer.overrun = 0;
        return std::array<std::uint32_t, 6>{static_cast<std::uint32_t>(signal), 0,
                                            static_cast<std::uint32_t>(kSiTimer),
                                            static_cast<std::uint32_t>(id), timer.overrun_last,
                                            timer.value};
    }
    return std::array<std::uint32_t, 6>{
        static_cast<std::uint32_t>(signal), 0,
        static_cast<std::uint32_t>((origin & A32Machine::kSignalFromProcess) != 0 ? kSiUser
                                                                                  : kSiTkill),
        static_cast<std::uint32_t>(::getpid()), static_cast<std::uint32_t>(::getuid()), 0};
}

// Threads inside rt_sigtimedwait and the sets they wait for. A process signal
// that every thread blocks waits in the kernel's shared queue, where such a
// thread takes it.
std::mutex g_waiters_mutex;
std::vector<std::pair<const A32Machine*, std::uint64_t>> g_waiters;

bool WaitsFor(const A32Machine& machine, int signal) {
    const std::lock_guard lock(g_waiters_mutex);
    for (const auto& [waiter, set] : g_waiters) {
        if (waiter == &machine && (set & Bit(signal)) != 0) {
            return true;
        }
    }
    return false;
}

int SendThreadSignalFrom(std::uint32_t tid, int signal, std::uint32_t origin) {
    if (signal < 0 || signal > 64) {
        return -EINVAL;
    }
    const std::uint32_t sender = static_cast<std::uint32_t>(::gettid());
    int result = -ESRCH;
    VisitLiveGuestThreads([&](A32Machine& machine, std::uint32_t registered) {
        // The machine records the thread that is actually running it, which is
        // more reliable than the tid captured at registration.
        const std::uint32_t busy = machine.BusyThread();
        if (busy != tid && registered != tid) {
            return false;
        }
        if (signal == 0) {
            result = 0;
        } else if (A32Machine* const borrower = Redirected(machine)) {
            // The lender's identity is the borrower's now: the code a
            // collector means to stop runs there. A borrower that is the
            // sender itself stops its own thread, which a collector never
            // asks for: that case has its own log budget, so the common case
            // cannot use it up.
            const std::uint32_t busy = borrower->BusyThread();
            static std::atomic<int> logged{0};
            static std::atomic<int> logged_self{0};
            if (busy == sender ? logged_self.fetch_add(1, std::memory_order_relaxed) < 20
                               : logged.fetch_add(1, std::memory_order_relaxed) < 20) {
                ARMBAT_LOG_INFO("Armbat",
                                "signal: %d from tid %u for tid %u (a context lender) goes to "
                                "the thread borrowing its context (tid %u%s)",
                                signal, sender, tid, busy,
                                busy == sender ? ", the sender itself" : "");
            }
            result = QueueSignal(*borrower, borrower->BusyThread(), signal, origin);
        } else {
            result = QueueSignal(machine, tid, signal, origin);
        }
        return true;
    });
    return result;
}

int SendProcessSignalFrom(int signal, std::uint32_t origin) {
    if (signal < 0 || signal > 64) {
        return -EINVAL;
    }
    if (signal == 0) {
        return 0;
    }
    const std::uint32_t self = static_cast<std::uint32_t>(::gettid());
    A32Machine* const caller = CurrentGuestMachine();
    int result = 0;
    const auto accepts = [&](A32Machine& machine) {
        return (machine.BlockedSignals() & Bit(signal)) == 0;
    };
    const auto queue_on = [&](A32Machine& machine, std::uint32_t registered) {
        A32Machine* const borrower = Redirected(machine);
        A32Machine& target = borrower != nullptr ? *borrower : machine;
        const std::uint32_t busy = target.BusyThread();
        result = QueueSignal(target, busy != 0 ? busy : registered, signal, origin);
    };
    // The kernel prefers the thread that sent it, then any thread that does not
    // block it. When all of them do, it waits in the process's queue: a thread
    // in rt_sigtimedwait for it takes it, else it waits on the caller -- or,
    // sent by no guest thread (a timer), on any thread.
    bool sent =
        (caller != nullptr && accepts(*caller) &&
         VisitLiveGuestThreads([&](A32Machine& machine, std::uint32_t) {
             if (&machine != caller) {
                 return false;
             }
             result = QueueSignal(machine, self, signal, origin);
             return true;
         })) ||
        VisitLiveGuestThreads([&](A32Machine& machine, std::uint32_t registered) {
            if (!accepts(machine)) {
                return false;
            }
            queue_on(machine, registered);
            return true;
        });
    if (!sent) {
        sent = VisitLiveGuestThreads([&](A32Machine& machine, std::uint32_t) {
            if (!WaitsFor(machine, signal)) {
                return false;
            }
            const std::uint32_t busy = machine.BusyThread();
            result = QueueSignal(machine, busy != 0 ? busy : self, signal, origin);
            return true;
        });
    }
    if (!sent) {
        VisitLiveGuestThreads([&](A32Machine& machine, std::uint32_t registered) {
            if (caller == nullptr) {
                queue_on(machine, registered);
                return true;
            }
            if (&machine != caller) {
                return false;
            }
            result = QueueSignal(machine, self, signal, origin);
            return true;
        });
    }
    return result;
}

// Whether a timer's signal is still queued on some thread.
bool TimerSignalQueued(int signal, std::uint32_t origin) {
    return VisitLiveGuestThreads([&](A32Machine& machine, std::uint32_t) {
        return (machine.PendingSignals() & Bit(signal)) != 0 &&
               machine.SignalOrigin(static_cast<std::uint32_t>(signal)) == origin;
    });
}

void FireGuestTimer(sigval value) {
    const std::int32_t id = value.sival_int;
    int signo = 0;
    std::uint32_t tid = 0;
    std::uint32_t origin = 0;
    {
        const std::lock_guard lock(g_timers_mutex);
        const auto it = g_timers.find(id);
        if (it == g_timers.end()) {
            return;  // deleted while this expiry was on its way
        }
        GuestTimer& timer = it->second;
        const int missed = ::timer_getoverrun(timer.host);
        if (missed > 0) {
            timer.overrun = AddOverrun(timer.overrun, static_cast<std::uint32_t>(missed));
        }
        const bool thread = (timer.notify & kSigevThreadId) != 0;
        origin = A32Machine::kSignalFromTimer | (thread ? 0u : A32Machine::kSignalFromProcess) |
                 static_cast<std::uint32_t>(id);
        if (TimerSignalQueued(timer.signo, origin)) {
            timer.overrun = AddOverrun(timer.overrun, 1);
            return;
        }
        signo = timer.signo;
        tid = thread ? timer.tid : 0;
    }
    if (tid != 0) {
        SendThreadSignalFrom(tid, signo, origin);
    } else {
        SendProcessSignalFrom(signo, origin);
    }
}

}  // namespace

std::string DescribeGuestSignalFrames(const A32Machine& machine) {
    std::vector<HandlerFrame> frames;
    {
        const std::lock_guard lock(g_frames_mutex);
        for (const HandlerFrame& frame : g_frames) {
            if (frame.machine == &machine) {
                frames.push_back(frame);
            }
        }
    }
    std::string out;
    for (auto it = frames.rbegin(); it != frames.rend(); ++it) {
        out += " in handler " + std::to_string(it->signal) + " from pc=" +
               DescribeGuestAddress(it->pc) + " lr=" + DescribeGuestAddress(it->lr);
    }
    return out;
}

void SetGuestSignalRedirect(GuestSignalRedirect redirect) {
    const std::lock_guard lock(g_redirect_mutex);
    g_redirect = std::move(redirect);
}

void StartGuestSignalProxy(A32Machine& machine) {
    if (!machine.HoldEntryGate()) {
        return;  // its thread runs it (and takes the signal), or a proxy already does
    }
    static std::atomic<int> logged{0};
    if (logged.fetch_add(1, std::memory_order_relaxed) < 20) {
        const std::uint64_t since = machine.PendingSignalSince();
        ARMBAT_LOG_INFO("Armbat",
                        "signal: a borrowed context between calls takes its signals on a proxy "
                        "thread (pending %llu ms)",
                        static_cast<unsigned long long>(
                            since != 0 ? (SteadyNanos() - since) / 1'000'000ull : 0ull));
    }
    // The gate is held from here until the proxy lets go; the owner waits at
    // its next call into guest code, and the machine lives until the gate
    // closes (CloseEntryGate), so the thread may keep a plain reference.
    std::thread([&machine] {
        UnblockGuestSignalWakeup();
        A32Machine::SetEntryGateHolder(&machine);
        do {
            // The frame goes below the stack pointer of the last call, which
            // is the context's base between calls; a machine that never ran
            // has none yet.
            if (machine.Reg(13) == 0) {
                machine.SetReg(13, machine.Sp());
            }
            machine.RunSafePoint();
        } while (!machine.ReleaseEntryGate());
        A32Machine::SetEntryGateHolder(nullptr);
    }).detach();
}

void InitGuestSignals(GuestArena& arena) {
    g_arena = &arena;
    if (!arena.IsMapped(kTrampolinePage, kTrampolinePageSize) &&
        !arena.Map(kTrampolinePage, kTrampolinePageSize)) {
        ARMBAT_LOG_ERROR("Armbat", "signals: cannot map the sigreturn trampolines");
        return;
    }
    std::uint32_t* const stubs = Words(kTrampolinePage);
    stubs[0] = kArmMovR7 | kNrSigreturn;
    stubs[1] = kArmSvc0;
    stubs[2] = kArmMovR7 | kNrRtSigreturn;
    stubs[3] = kArmSvc0;

    struct sigaction action {};
    action.sa_handler = WakeupHandler;
    sigemptyset(&action.sa_mask);
    // No SA_RESTART: a guest thread parked in a syscall must wake up with EINTR
    // so it can reach the safe point that runs the handler.
    action.sa_flags = 0;
    if (::sigaction(kWakeupSignal, &action, nullptr) != 0) {
        ARMBAT_LOG_ERROR("Armbat", "signals: cannot install the wakeup handler");
        return;
    }
    UnblockGuestSignalWakeup();
    static std::once_flag resend_started;
    std::call_once(resend_started, [] { std::thread(ResendLoop).detach(); });
    g_ready.store(true, std::memory_order_release);
}

void UnblockGuestSignalWakeup() {
    sigset_t set;
    sigemptyset(&set);
    sigaddset(&set, kWakeupSignal);
    ::pthread_sigmask(SIG_UNBLOCK, &set, nullptr);
}

void SetGuestFatalAbort(bool abort) {
    g_fatal_abort.store(abort);
}

GuestSigaction GetGuestSignalAction(int signal) {
    if (signal <= 0 || signal >= 65) {
        return {};
    }
    const std::lock_guard lock(g_actions_mutex);
    return g_actions[signal];
}

int SetGuestSignalAction(int signal, const GuestSigaction& action) {
    if (signal <= 0 || signal >= 65 || signal == SIGKILL || signal == SIGSTOP) {
        return -EINVAL;
    }
    // A guest that installs a handler for a fault signal is a guest that expects
    // faults to become its exceptions; one line names it at boot, which is the
    // difference between "the runtime took the fault" and "nobody was there".
    if (signal == SIGSEGV && action.handler != kSigDfl && action.handler != kSigIgn) {
        static std::atomic<bool> reported{false};
        if (!reported.exchange(true)) {
            ARMBAT_LOG_INFO("Armbat", "signals: SIGSEGV handler at 0x%08x flags=0x%x",
                            action.handler, action.flags);
        }
    }
    GuestSigaction stored = action;
    stored.mask &= ~(Bit(SIGKILL) | Bit(SIGSTOP));
    {
        const std::lock_guard lock(g_actions_mutex);
        g_actions[signal] = stored;
    }
    if (Discarded(signal, stored)) {
        // POSIX: a signal that waits when its action becomes "ignore" is
        // dropped, blocked or not.
        VisitLiveGuestThreads([&](A32Machine& machine, std::uint32_t) {
            while (machine.TakePendingSignalIn(Bit(signal)) != 0) {
            }
            return false;
        });
    }
    return 0;
}

void DeliverGuestSignals(A32Machine& machine) {
    if (!g_ready.load(std::memory_order_acquire) || g_arena == nullptr) {
        // Nothing can run a handler yet; the signals have to go anyway, or the
        // svc that is waiting behind them would be retried forever.
        while (machine.TakePendingSignal() != 0) {
        }
        return;
    }
    A32Machine::InterruptedSyscall call;
    bool interrupted = machine.TakeInterruptedSyscall(&call);
    for (;;) {
        const int signal = static_cast<int>(machine.TakePendingSignal());
        if (signal == 0) {
            break;
        }
        // A deleted timer's signal is dropped with the timer, whatever its action.
        const auto info = TakeSiginfo(signal, machine.TakenSignalOrigin());
        if (!info.has_value()) {
            continue;
        }
        const GuestSigaction action = GetGuestSignalAction(signal);
        if (action.handler == kSigIgn) {
            continue;
        }
        if (action.handler == kSigDfl) {
            switch (DefaultAction(signal)) {
            case Default::kIgnore:
                continue;
            case Default::kStop:
                ARMBAT_LOG_INFO("Armbat", "signal: %d stops nothing: job control not emulated",
                                signal);
                continue;
            case Default::kTerminate:
                KillGuestProcess(machine, signal, machine.TakenSignalOrigin());
            }
        }
        if (interrupted) {
            RestartIfDue(machine, call, &action);
            interrupted = false;
        }
        RunHandler(machine, signal, action, *info, FaultDetail{});
    }
    if (interrupted) {
        // Only ignored signals interrupted the call: the kernel restarts it.
        RestartIfDue(machine, call, nullptr);
    }
    if (t_suspend_mask.has_value()) {
        machine.SetBlockedSignals(*t_suspend_mask);
        t_suspend_mask.reset();
    }
}

namespace {

// A signal raised by the instruction at r15 (a fault, an undefined
// instruction, a breakpoint) goes to this thread's handler at once.
bool DeliverSynchronous(A32Machine& machine, int signal, std::uint32_t code,
                        std::uint32_t address, const FaultDetail& detail) {
    // A crash dumper's child is a process of its own: a fault there kills only
    // it (the parent's wait sees the signal) and never runs the parent's handlers.
    if (guest_ptrace::CurrentPid() != 0) {
        ARMBAT_LOG_WARN("Armbat", "clone: child pid %d took signal %d at 0x%08x; it ends alone",
                        guest_ptrace::CurrentPid(), signal, address);
        guest_ptrace::NoteFatalSignal(signal);
        return false;
    }
    // A fault while its signal is blocked is fatal on a device (the kernel
    // resets the action and kills the process); that is the case inside the
    // same handler, unless it was installed with SA_NODEFER. Nested deliveries
    // are capped: each one is a host frame as well as a guest one.
    constexpr int kMaxFaultNesting = 8;
    static thread_local int depth = 0;
    // A handler that returns the context unchanged is a handler that only
    // watched (or repaired the page). Retrying is what a device does, but it
    // has to end: the same pc faulting again and again is a run that would
    // never report anything.
    static thread_local std::uint32_t retry_pc = 0;
    static thread_local int retries = 0;

    if ((machine.BlockedSignals() & Bit(signal)) != 0 || depth >= kMaxFaultNesting ||
        !g_ready.load(std::memory_order_acquire) || g_arena == nullptr) {
        ARMBAT_LOG_WARN("Armbat",
                        "fault: signal %d at 0x%08x is not offered to the guest: blocked mask "
                        "0x%llx, %d handler(s) deep",
                        signal, address,
                        static_cast<unsigned long long>(machine.BlockedSignals()), depth);
        return false;
    }
    const GuestSigaction action = GetGuestSignalAction(signal);
    if (action.handler == kSigDfl || action.handler == kSigIgn) {
        return false;
    }
    const std::uint32_t fault_pc = machine.Reg(15);
    const std::array<std::uint32_t, 6> info{static_cast<std::uint32_t>(signal), 0, code, address,
                                            0, 0};

    // One line for the first one a thread takes per signal: a runtime that
    // converts faults into exceptions does it often, and each one is normal there.
    // Logged before the handler runs: a crash reporter's handler may never return.
    static thread_local std::uint64_t logged = 0;
    if ((logged & Bit(signal)) == 0) {
        logged |= Bit(signal);
        const char* const name = signal == SIGSEGV ? "sigsegv"
                                 : signal == SIGBUS ? "sigbus"
                                 : signal == SIGILL ? "sigill"
                                                    : "sigtrap";
        ARMBAT_LOG_INFO("Armbat",
                        "fault: %s at 0x%08x taken by the guest, pc=0x%08x lr=0x%08x sp=0x%08x "
                        "r0=0x%08x r1=0x%08x r2=0x%08x r3=0x%08x",
                        name, address, fault_pc, machine.Reg(14), machine.Reg(13), machine.Reg(0),
                        machine.Reg(1), machine.Reg(2), machine.Reg(3));
    }

    const TakenFault outer = t_fault;
    {
        const A32Machine::GuestContext context = machine.SaveContext();
        t_fault.machine = &machine;
        t_fault.crash.regs = context.regs;
        t_fault.crash.cpsr = context.cpsr;
        t_fault.crash.fault_signal = signal;
        t_fault.crash.fault_code = static_cast<int>(code);
        t_fault.crash.fault_address = address;
        t_fault.in_handler = true;
    }
    ++depth;
    const Outcome outcome = RunHandler(machine, signal, action, info, detail);
    --depth;
    t_fault.in_handler = false;
    if (outcome == Outcome::kResumed) {
        t_fault = outer;
    }

    switch (outcome) {
    case Outcome::kFailed:
        return false;
    case Outcome::kUnchanged:
        if (retry_pc == fault_pc) {
            if (++retries > 4) {
                return false;
            }
        } else {
            retry_pc = fault_pc;
            retries = 0;
        }
        break;  // retry the instruction: the handler left the context alone
    case Outcome::kResumed:
        retry_pc = 0;
        retries = 0;
        break;
    }
    if (machine.HasPendingSignal()) {
        machine.Redispatch();  // the handler's return let it through
    }
    return true;
}

}  // namespace

bool DeliverGuestFault(A32Machine& machine, std::uint32_t address, bool write, bool past_file) {
    FaultDetail detail;
    detail.address = address;
    detail.trap_no = kTrapDataAbort;
    detail.error_code = write ? kFsrWrite : 0u;
    return DeliverSynchronous(machine, past_file ? SIGBUS : SIGSEGV,
                              static_cast<std::uint32_t>(past_file ? kBusAdrerr : kSegvMaperr), address, detail);
}

bool DeliverGuestTrap(A32Machine& machine, int signal, int code, std::uint32_t pc) {
    // As the ARM kernel reports them: si_addr is the instruction, and an
    // undefined instruction is trap 6 with no fault status.
    FaultDetail detail;
    detail.trap_no = signal == SIGILL ? kTrapUndefined : 0u;
    return DeliverSynchronous(machine, signal, static_cast<std::uint32_t>(code), pc, detail);
}

int SendGuestThreadSignal(std::uint32_t tid, int signal) {
    return SendThreadSignalFrom(tid, signal, static_cast<std::uint32_t>(::gettid()));
}

int SendGuestProcessSignal(int signal) {
    return SendProcessSignalFrom(
        signal, static_cast<std::uint32_t>(::gettid()) | A32Machine::kSignalFromProcess);
}

int GuestSigprocmask(A32Machine& machine, std::uint32_t how, const std::uint64_t* set,
                     std::uint64_t* old_set) {
    const std::uint64_t current = machine.BlockedSignals();
    if (set != nullptr) {
        std::uint64_t next = current;
        switch (how) {
        case SIG_BLOCK:
            next = current | *set;
            break;
        case SIG_UNBLOCK:
            next = current & ~*set;
            break;
        case SIG_SETMASK:
            next = *set;
            break;
        default:
            return -EINVAL;
        }
        machine.SetBlockedSignals(next);
        // siglongjmp out of the handler: RunHandler notices that later, and
        // what the thread dies of until then is not this fault.
        if (t_fault.in_handler && (next & Bit(t_fault.crash.fault_signal)) == 0) {
            t_fault = TakenFault{};
        }
    }
    if (old_set != nullptr) {
        *old_set = current;
    }
    // A signal this unblocked is delivered on the way out of the syscall.
    return 0;
}

int GuestSigsuspend(A32Machine& machine, std::uint64_t mask) {
    t_suspend_mask = machine.BlockedSignals();
    machine.SetBlockedSignals(mask);
    // Read the ticket before looking at the pending set: a signal queued in
    // between bumps the ticket, so the wait returns instead of sleeping through
    // it. A signal the temporary mask blocks bumps it too; the loop goes back
    // to sleep then.
    for (;;) {
        const std::uint32_t ticket = machine.SignalTicket();
        DropDiscarded(machine);
        if (machine.HasPendingSignal()) {
            break;
        }
        machine.WaitForSignal(ticket);
    }
    return -EINTR;
}

int GuestSigtimedwait(A32Machine& machine, std::uint64_t set, std::array<std::uint32_t, 6>* info,
                      std::optional<std::chrono::nanoseconds> timeout) {
    set &= ~(Bit(SIGKILL) | Bit(SIGSTOP));
    const auto deadline = std::chrono::steady_clock::now() +
                          timeout.value_or(std::chrono::nanoseconds::zero());
    {
        const std::lock_guard lock(g_waiters_mutex);
        g_waiters.emplace_back(&machine, set);
    }
    int result = 0;
    for (;;) {
        // The ticket first: a signal queued after it is read moves it, so the
        // wait below cannot sleep through it.
        const std::uint32_t ticket = machine.SignalTicket();
        if (const std::uint32_t signal = machine.TakePendingSignalIn(set); signal != 0) {
            const auto taken = TakeSiginfo(static_cast<int>(signal), machine.TakenSignalOrigin());
            if (!taken.has_value()) {
                continue;  // a deleted timer's
            }
            if (info != nullptr) {
                *info = *taken;
            }
            result = static_cast<int>(signal);
            break;
        }
        if (machine.HasPendingSignal()) {
            result = -EINTR;
            break;
        }
        if (!timeout.has_value()) {
            machine.WaitForSignal(ticket);
            continue;
        }
        const auto left = deadline - std::chrono::steady_clock::now();
        if (left <= std::chrono::nanoseconds::zero() ||
            (!machine.WaitForSignalFor(
                 ticket, std::chrono::duration_cast<std::chrono::nanoseconds>(left)) &&
             (machine.PendingSignals() & set) == 0 && !machine.HasPendingSignal())) {
            result = -EAGAIN;
            break;
        }
    }
    {
        const std::lock_guard lock(g_waiters_mutex);
        for (auto it = g_waiters.begin(); it != g_waiters.end(); ++it) {
            if (it->first == &machine && it->second == set) {
                g_waiters.erase(it);
                break;
            }
        }
    }
    return result;
}

bool GuestBeginMaskedWait(A32Machine& machine, std::uint64_t mask) {
    t_suspend_mask = machine.BlockedSignals();
    machine.SetBlockedSignals(mask);
    DropDiscarded(machine);
    // A signal queued after this check wakes the host wait with EINTR (or the
    // resend loop does, if the wakeup lands before the wait blocks).
    return !machine.HasPendingSignal();
}

void GuestEndMaskedWait(A32Machine& machine, bool interrupted) {
    if (!t_suspend_mask.has_value()) {
        return;
    }
    // As restore_saved_sigmask_unless(ret == -EINTR): only a wait a signal
    // ended keeps the temporary mask for the delivery on the way out.
    if (interrupted && machine.HasPendingSignal()) {
        return;
    }
    machine.SetBlockedSignals(*t_suspend_mask);
    t_suspend_mask.reset();
}

std::int32_t GuestSigreturn(A32Machine& machine, bool rt) {
    const std::uint32_t uc = machine.Reg(13) + (rt ? kSiginfoSize : 0u);
    if (g_arena == nullptr || !g_arena->IsMapped(uc, kUcontextSize)) {
        ARMBAT_LOG_WARN("Armbat", "signal: sigreturn with no frame at sp 0x%08x on tid %d",
                        machine.Reg(13), ::gettid());
        return static_cast<std::int32_t>(machine.Reg(0));
    }
    if (!t_returns.empty() && machine.EndGuestContext()) {
        // The delivery that ran this handler applies the frame.
        t_returns.back() = uc;
        return static_cast<std::int32_t>(machine.Reg(0));
    }
    // A sigreturn outside any delivery (a user-level context switch): the frame
    // replaces this thread's state right here.
    A32Machine::GuestContext context = machine.SaveContext();
    std::uint64_t mask = machine.BlockedSignals();
    ReadUcontext(uc, context, &mask);
    machine.RestoreContext(context);
    machine.SetBlockedSignals(mask);
    machine.Redispatch();
    return static_cast<std::int32_t>(context.regs[0]);
}

int GuestSigaltstack(A32Machine& machine, std::uint32_t new_stack, std::uint32_t old_stack) {
    const A32Machine::AltStack current = machine.SignalAltStack();
    const std::uint32_t sp = machine.Reg(13);
    const bool enabled = (current.flags & kSsDisable) == 0 && current.size != 0;
    const bool on = enabled && sp - current.sp < current.size;

    std::optional<A32Machine::AltStack> next;
    if (new_stack != 0) {
        if (g_arena == nullptr || !g_arena->IsMapped(new_stack, 12)) {
            return -EFAULT;
        }
        const std::uint32_t* words = Words(new_stack);
        const std::uint32_t flags = words[1];
        if (on) {
            return -EPERM;
        }
        if ((flags & ~(kSsDisable | kSsOnstack | kSsAutodisarm)) != 0) {
            return -EINVAL;
        }
        if ((flags & kSsDisable) != 0) {
            next = A32Machine::AltStack{};
        } else {
            if (words[2] < kMinSigstksz) {
                return -ENOMEM;
            }
            next = A32Machine::AltStack{words[0], words[2], 0};
        }
    }
    if (old_stack != 0) {
        if (g_arena == nullptr || !g_arena->IsMapped(old_stack, 12)) {
            return -EFAULT;
        }
        std::uint32_t* words = Words(old_stack);
        words[0] = current.sp;
        words[1] = on ? kSsOnstack : (enabled ? 0u : kSsDisable);
        words[2] = current.size;
    }
    if (next.has_value()) {
        machine.SetSignalAltStack(*next);
        // A bounded trace: an alternate stack that is gone by the time a
        // signal needs it is only explained by who registered it, and where.
        static std::atomic<int> reported{0};
        if (next->size != 0 && reported.fetch_add(1) < 32) {
            ARMBAT_LOG_INFO("Armbat",
                            "signal: tid %d set its alternate stack 0x%08x+0x%x (%s) lr=0x%08x",
                            ::gettid(), next->sp, next->size,
                            g_arena->IsMapped(next->sp, next->size) ? "mapped" : "not mapped",
                            machine.Reg(14));
        }
    }
    return 0;
}

int GuestTimerCreate(std::int32_t clock, const GuestSigevent* event, std::int32_t* id) {
    GuestTimer timer;
    if (event != nullptr) {
        timer.notify = event->notify;
        timer.signo = event->signo;
        timer.value = event->value;
        switch (event->notify) {
        case kSigevNone:
            break;
        case kSigevThreadId:
            // The thread has to be one of this process's.
            if (event->tid <= 0 ||
                SendThreadSignalFrom(static_cast<std::uint32_t>(event->tid), 0, 0) != 0) {
                return -EINVAL;
            }
            timer.tid = static_cast<std::uint32_t>(event->tid);
            [[fallthrough]];
        case kSigevSignal:
            if (event->signo < 1 || event->signo > 64) {
                return -EINVAL;
            }
            break;
        default:
            return -EINVAL;  // SIGEV_THREAD is the C library's, never the kernel's
        }
    }
    const std::lock_guard lock(g_timers_mutex);
    std::int32_t next = g_next_timer_id;
    while (g_timers.count(next) != 0) {
        next = next == static_cast<std::int32_t>(A32Machine::kSignalTimerIdMask) ? 0 : next + 1;
    }
    if (event == nullptr) {
        timer.value = static_cast<std::uint32_t>(next);
    }
    sigevent host{};
    if (timer.notify == kSigevNone) {
        host.sigev_notify = SIGEV_NONE;
    } else {
        host.sigev_notify = SIGEV_THREAD;
        host.sigev_notify_function = FireGuestTimer;
        host.sigev_value.sival_int = next;
    }
    if (::timer_create(static_cast<clockid_t>(clock), &host, &timer.host) != 0) {
        return -errno;
    }
    g_timers.emplace(next, timer);
    g_next_timer_id =
        next == static_cast<std::int32_t>(A32Machine::kSignalTimerIdMask) ? 0 : next + 1;
    *id = next;
    return 0;
}

int GuestTimerSettime(std::int32_t id, int flags, const itimerspec& value, itimerspec* old_value) {
    const std::lock_guard lock(g_timers_mutex);
    const auto it = g_timers.find(id);
    if (it == g_timers.end()) {
        return -EINVAL;
    }
    itimerspec old{};
    if (::timer_settime(it->second.host, flags & TIMER_ABSTIME, &value, &old) != 0) {
        return -errno;
    }
    if (old_value != nullptr) {
        *old_value = old;
    }
    return 0;
}

int GuestTimerGettime(std::int32_t id, itimerspec* value) {
    const std::lock_guard lock(g_timers_mutex);
    const auto it = g_timers.find(id);
    if (it == g_timers.end()) {
        return -EINVAL;
    }
    return ::timer_gettime(it->second.host, value) == 0 ? 0 : -errno;
}

int GuestTimerGetoverrun(std::int32_t id) {
    const std::lock_guard lock(g_timers_mutex);
    const auto it = g_timers.find(id);
    if (it == g_timers.end()) {
        return -EINVAL;
    }
    return static_cast<int>(it->second.overrun_last);
}

int GuestTimerDelete(std::int32_t id) {
    timer_t host{};
    {
        const std::lock_guard lock(g_timers_mutex);
        const auto it = g_timers.find(id);
        if (it == g_timers.end()) {
            return -EINVAL;
        }
        host = it->second.host;
        g_timers.erase(it);
    }
    // Outside the lock: an expiry already on its way waits for it, finds no
    // timer and does nothing.
    ::timer_delete(host);
    return 0;
}

}  // namespace armbat
