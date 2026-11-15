// Modified for Throwback32: kernel-style signal frames on the guest stack, sigreturn, masks, sigaltstack, SA_RESTART and SIG_DFL actions.
#pragma once

#include <cstdint>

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
// Must be called on the faulting thread after the JIT stopped on the fault.
// Returns true when the guest took the fault and the register file now holds
// where to continue; false means nobody took it and the caller reports the
// fault and ends the run.
bool DeliverGuestFault(A32Machine& machine, std::uint32_t address, bool write);

// tkill/tgkill: queues `signal` on the guest thread `tid` (a host tid, which is
// what the guest's clone() returned) and interrupts it. Signal 0 only checks
// that the thread exists. Returns 0 or -errno (ESRCH for a dead thread).
int SendGuestThreadSignal(std::uint32_t tid, int signal);

// kill() of the container's own process: the signal goes to the calling thread
// unless that thread blocks it, else to any live thread that does not.
int SendGuestProcessSignal(int signal);

// rt_sigprocmask on the calling thread. `how` is SIG_BLOCK/SIG_UNBLOCK/
// SIG_SETMASK; `set` may be null (query only).
int GuestSigprocmask(A32Machine& machine, std::uint32_t how, const std::uint64_t* set,
                     std::uint64_t* old_set);

// rt_sigsuspend: waits with `mask` in place until a signal it lets through is
// queued, and returns -EINTR. The handler runs on the way out of the syscall
// with `mask` still in place; its frame saves the mask from before the call,
// so the handler's return puts that one back.
int GuestSigsuspend(A32Machine& machine, std::uint64_t mask);

// sigreturn (`rt` false, frame = ucontext at sp) and rt_sigreturn (`rt` true,
// frame = siginfo then ucontext at sp). Ends the handler's run when it is the
// caller; otherwise restores the calling thread from the frame directly.
// Returns the value r0 must hold.
std::int32_t GuestSigreturn(A32Machine& machine, bool rt);

// sigaltstack on the calling thread; addresses are guest pointers to stack_t
// (ss_sp, ss_flags, ss_size). Returns 0 or -errno.
int GuestSigaltstack(A32Machine& machine, std::uint32_t new_stack, std::uint32_t old_stack);

}  // namespace armbat
