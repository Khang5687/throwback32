// Modified for Throwback32: kernel-style signal frames on the guest stack, sigreturn, masks, sigaltstack, SA_RESTART and SIG_DFL actions; pselect6/ppoll wait with the guest's temporary mask; DeliverGuestTrap (SIGILL/SIGTRAP from an instruction); signals for a context lender go to its borrower, and a proxy thread takes them while the borrower is out of guest code; DescribeGuestSignalFrames for the thread dump.
// Also: rt_sigtimedwait (GuestSigtimedwait) and POSIX timers (GuestTimer*): a timer's signal carries an SI_TIMER siginfo; DeliverGuestFault gives SIGBUS too.
// Also: SetGuestFatalAbort (the root module ends a guest crash with abort, so the platform reports it).
#pragma once

#include <array>
#include <chrono>
#include <cstdint>
#include <ctime>
#include <functional>
#include <optional>
#include <string>

namespace armbat {

class A32Machine;
class GuestArena;

// Asynchronous signals as the ARM Linux kernel delivers them. The guest's own
// bionic installs handlers with sigaction and the platform delivers them with
// tkill/tgkill; a conservative garbage collector that stops the world (Mono's
// and IL2CPP's Boehm GC) depends on every detail below.
//
// A signal is queued on the target thread and delivered at its next safe point:
// between JIT slices, or around an SVC. The handler gets the kernel's frame on
// the thread's stack (or its sigaltstack) -- siginfo, ucontext with the
// interrupted r0-r15, CPSR, signal mask and VFP registers -- and starts with the
// interrupted r4-r12, exactly as on a device, so a collector that scans the
// stack from inside its handler finds every register of the code it stopped.
// The handler runs on a nested Jit; its return through sigreturn puts back
// whatever the frame then holds, so a handler that rewrites the context (Mono
// turning a fault into an exception) is honoured.
//
// Masks are per thread: rt_sigprocmask, sa_mask and SA_NODEFER while a handler
// runs, uc_sigmask on return, rt_sigsuspend's temporary mask. A blocked signal
// stays pending until it is unblocked.

// Maps the sigreturn trampolines and installs the host signal used to wake a
// guest thread out of a blocking syscall. Called once, after the arena exists.
void InitGuestSignals(GuestArena& arena);

// The host signal must be deliverable on every guest thread; a thread that
// inherits it blocked would never be woken.
void UnblockGuestSignalWakeup();

// How a guest crash (SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT, SIGTRAP, SIGSYS,
// SIGSTKFLT left at SIG_DFL) ends the process. Default false: SIGKILL, and the
// container's own crash watcher reports the death. True: abort() with the guest
// report as the abort message, so the platform's crash_dump writes a tombstone
// and ActivityManager handles a crash (the root module, which runs apps as
// themselves: a plain SIGKILL of the top app makes Android relaunch it at once,
// and a crashing app would loop). Other fatal signals end with SIGKILL either way.
void SetGuestFatalAbort(bool abort);

// A disposition, as rt_sigaction carries it. `handler` is a guest entry point,
// or SIG_DFL (0) / SIG_IGN (1).
struct GuestSigaction {
    std::uint32_t handler = 0;
    std::uint32_t flags = 0;
    std::uint32_t restorer = 0;
    std::uint64_t mask = 0;
};
GuestSigaction GetGuestSignalAction(int signal);
// Records an action the guest installed. Returns -EINVAL for a signal that
// cannot be caught (SIGKILL, SIGSTOP) or is out of range.
int SetGuestSignalAction(int signal, const GuestSigaction& action);

// Runs the handlers (or default actions) of every deliverable signal queued on
// this machine's thread. The safe point handler: called by RunJit with the JIT
// stopped and the register file complete.
void DeliverGuestSignals(A32Machine& machine);

// Reports a guest memory fault as the SIGSEGV a device would raise, so the
// guest's own handler decides what the fault means: Mono turns a read of a
// near-null address into a NullReferenceException and rewrites the context so
// the thread resumes at its thrower instead of at the instruction that faulted.
// `past_file` makes it the SIGBUS of a shared mapping past the end of its file.
// Must be called on the faulting thread after the JIT stopped on the fault.
// Returns true when the guest took the fault and the register file now holds
// where to continue; false means nobody took it and the caller reports the
// fault and ends the run.
bool DeliverGuestFault(A32Machine& machine, std::uint32_t address, bool write, bool past_file);

// The same for an instruction the CPU rejects: `signal` SIGILL (code
// ILL_ILLOPC) for an undefined instruction, SIGTRAP (TRAP_BRKPT) for BKPT;
// si_addr is `pc`. r15 must already hold `pc`. Same return as DeliverGuestFault.
bool DeliverGuestTrap(A32Machine& machine, int signal, int code, std::uint32_t pc);

// tkill/tgkill: queues `signal` on the guest thread `tid` (a host tid, which is
// what the guest's clone() returned) and interrupts it. Signal 0 only checks
// that the thread exists. Returns 0 or -errno (ESRCH for a dead thread).
int SendGuestThreadSignal(std::uint32_t tid, int signal);

// kill() of the container's own process: the signal goes to the calling thread
// unless that thread blocks it, else to any live thread that does not.
int SendGuestProcessSignal(int signal);

// A lent context: a platform thread runs guest code on the TLS of a parked
// guest thread (the lender), so to the guest it IS that thread, and a signal
// sent to the lender's tid means it. The container answers, for a machine,
// the machine borrowing its context, or null.
using GuestSignalRedirect = std::function<A32Machine*(A32Machine& machine)>;
void SetGuestSignalRedirect(GuestSignalRedirect redirect);

// For the thread dump: " in handler <signal> from pc=<where> lr=<where>" for
// each handler running on the machine now, innermost first, or "".
std::string DescribeGuestSignalFrames(const A32Machine& machine);

// For a machine with an entry gate (A32Machine::EnableEntryGate) whose thread
// is out of guest code: holds the gate and takes its deliverable signals on a
// new host thread, which waits in the handler as the stopped thread would.
// Does nothing while the owner runs the machine or a proxy already holds it.
void StartGuestSignalProxy(A32Machine& machine);

// rt_sigprocmask on the calling thread. `how` is SIG_BLOCK/SIG_UNBLOCK/
// SIG_SETMASK; `set` may be null (query only).
int GuestSigprocmask(A32Machine& machine, std::uint32_t how, const std::uint64_t* set,
                     std::uint64_t* old_set);

// rt_sigsuspend: waits with `mask` in place until a signal it lets through is
// queued, and returns -EINTR. The handler runs on the way out of the syscall
// with `mask` still in place; its frame saves the mask from before the call,
// so the handler's return puts that one back.
int GuestSigsuspend(A32Machine& machine, std::uint64_t mask);

// rt_sigtimedwait: takes a signal in `set` (blocked or not; SIGKILL and
// SIGSTOP are never taken) that is queued now or arrives within `timeout`
// (none: no limit), and returns its number with its siginfo words in `info`:
// signo, errno, code, then the code's fields (pid and uid for a kill,
// timer id, overrun and value for a timer). -EAGAIN when the time ran out,
// -EINTR when a signal outside `set` became deliverable first (its handler
// runs on the way out, and the call is not restarted).
int GuestSigtimedwait(A32Machine& machine, std::uint64_t set, std::array<std::uint32_t, 6>* info,
                      std::optional<std::chrono::nanoseconds> timeout);

// POSIX timers, as timer_create (257) and friends give them to the process.
// Each is a host timer on the same clock (the clock ids are the host's: the
// guest's tids and pid are host ones, so the CPU-time clocks name the same
// threads), so the host kernel answers for the clock, the arming and the
// overruns. An expiry queues the guest signal with an SI_TIMER siginfo;
// while that signal is still queued, further expiries count as overruns.
// The ARM struct sigevent fields that matter:
struct GuestSigevent {
    std::uint32_t value = 0;   // sigev_value
    std::int32_t signo = 0;    // sigev_signo
    std::int32_t notify = 0;   // SIGEV_SIGNAL 0, SIGEV_NONE 1, SIGEV_THREAD_ID 4
    std::int32_t tid = 0;      // sigev_notify_thread_id
};
// `event` null is SIGEV_SIGNAL with SIGALRM and the timer id as the value.
// Returns 0 with the id in `*id`, or -errno.
int GuestTimerCreate(std::int32_t clock, const GuestSigevent* event, std::int32_t* id);
int GuestTimerSettime(std::int32_t id, int flags, const itimerspec& value, itimerspec* old_value);
int GuestTimerGettime(std::int32_t id, itimerspec* value);
int GuestTimerGetoverrun(std::int32_t id);
int GuestTimerDelete(std::int32_t id);

// pselect6/ppoll with a sigset: `mask` replaces the calling thread's mask for
// the wait, as rt_sigsuspend's does. Returns false when a signal the new mask
// lets through is already pending: the call then returns -EINTR without
// waiting, and the delivery on the way out puts the caller's mask back.
// Returns true: wait, then call GuestEndMaskedWait.
bool GuestBeginMaskedWait(A32Machine& machine, std::uint64_t mask);

// After the wait: when it ended with EINTR (`interrupted`) and a signal the
// temporary mask lets through is pending, that signal is delivered on the way
// out with the temporary mask in place and its frame saves the caller's (the
// kernel's saved_sigmask). Otherwise the caller's mask is put back now, and a
// signal it blocks stays pending, as on Linux.
void GuestEndMaskedWait(A32Machine& machine, bool interrupted);

// sigreturn (`rt` false, frame = ucontext at sp) and rt_sigreturn (`rt` true,
// frame = siginfo then ucontext at sp). Ends the handler's run when it is the
// caller; otherwise restores the calling thread from the frame directly.
// Returns the value r0 must hold.
std::int32_t GuestSigreturn(A32Machine& machine, bool rt);

// sigaltstack on the calling thread; addresses are guest pointers to stack_t
// (ss_sp, ss_flags, ss_size). Returns 0 or -errno.
int GuestSigaltstack(A32Machine& machine, std::uint32_t new_stack, std::uint32_t old_stack);

}  // namespace armbat
