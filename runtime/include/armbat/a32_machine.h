// Modified for Throwback32: cycle counting off in release builds; neon_guest_fpcr option (on); guest signal state (masks, origins, interrupted syscalls) and RunGuestContext for kernel-style signal frames.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <memory>
#include <string>
#include <vector>

#include "armbat/guest_arena.h"

namespace Dynarmic {
class ExclusiveMonitor;
}

namespace armbat {

// Thin owning wrapper around dynarmic's A32 JIT. Everything 32-bit stays on the
// guest side; the only host-visible state is the register file and the arena.
class A32Machine {
public:
    struct Config {
        // Direct host loads: dynarmic adds the guest address to the arena base
        // and lets the load itself fault. A guest access to a page the container
        // never committed therefore arrives at dynarmic's own SIGSEGV handler,
        // which marks that access site for the callback path and recompiles it,
        // so a miss costs one fault and every later access goes through the
        // container's checks again.
        bool fastmem = true;
        // Guest-visible architecture: ARMv7-A covers the armeabi-v7a target.
        bool enable_vfp = true;
        // Cycle counting keeps guest time, but it costs host calls per block.
        // Release builds leave it off: RunJit resets the budget to one slice on
        // every pass, so the count only feeds the crash trail of recent blocks
        // and the sampler, which are debug aids.
#ifdef NDEBUG
        bool cycle_counting = false;
#else
        bool cycle_counting = true;
#endif
        // AArch32 Advanced SIMD float ops use the "standard FPSCR" (flush to
        // zero, default NaN, round to nearest), not the guest's FPSCR, so the
        // arm64 backend switches the host FPCR before and after every such op
        // when the two differ. True skips the switch and runs them under the
        // guest's FPSCR: faster, but denormal inputs/outputs, NaN payloads and
        // a non-nearest guest rounding mode can then give other bits than an
        // ARMv7 core. On by default: the switch made NEON float code 69-103x
        // native on the phone, and the speed tests' normal-range kernels
        // (tests/speed/neonf.c muladd, clamp) give the same bits either way.
        bool neon_guest_fpcr = true;
        // Block linking lets a compiled block jump straight to the next one. It
        // is what makes the JIT a JIT: without it every basic block returns to
        // the dispatcher, and a game's inner loops pay that on every iteration.
        bool block_linking = true;
        // LDREX/STREX reservations are process-wide: guest threads share one
        // monitor and each takes its own processor id. The monitor holds one
        // slot per id and indexes it without bounds checks, so it has to be
        // sized for every thread the container can ever hand out.
        static constexpr std::size_t kProcessorLimit = 256;
        std::shared_ptr<Dynarmic::ExclusiveMonitor> exclusive_monitor;
        std::size_t processor_id = 0;
    };

    explicit A32Machine(GuestArena& arena);
    A32Machine(GuestArena& arena, Config config);
    ~A32Machine();

    A32Machine(const A32Machine&) = delete;
    A32Machine& operator=(const A32Machine&) = delete;

    bool LoadCode(std::uint32_t addr, const void* data, std::size_t len);
    void SetSp(std::uint32_t sp);
    std::uint32_t Sp() const;

    // Address a returning function jumps to. The embedder maps a page with
    // `SVC #0` at that address; CallFunction sets LR to it.
    void SetReturnTrap(std::uint32_t addr);

    // Runs guest code at `entry` until it executes SVC, then returns r0.
    std::uint32_t Call(std::uint32_t entry, std::initializer_list<std::uint32_t> args);

    // Same, for real AAPCS functions that return with BX LR.
    std::uint32_t CallFunction(std::uint32_t entry, std::initializer_list<std::uint32_t> args);

    // Same, for a call whose arguments were assembled at runtime (the JNI bridge
    // builds them from a Java signature).
    std::uint32_t CallFunction(std::uint32_t entry, const std::vector<std::uint32_t>& args);

    // Calls guest code from inside an SVC handler. The outer run is suspended in
    // the JIT's host stack, so the register file is saved and restored around the
    // nested run and only r0 is left behind with the result.
    std::uint32_t CallNested(std::uint32_t entry, std::initializer_list<std::uint32_t> args);
    std::uint32_t CallNested(std::uint32_t entry, const std::vector<std::uint32_t>& args);

    // The complete user-visible CPU state of a guest thread: what a signal
    // frame saves and what rt_sigreturn puts back.
    struct GuestContext {
        std::array<std::uint32_t, 16> regs{};
        std::uint32_t cpsr = 0;
        std::array<std::uint32_t, 64> ext{};  // s0-s63, i.e. d0-d31
        std::uint32_t fpscr = 0;
    };
    GuestContext SaveContext() const;
    void RestoreContext(const GuestContext& context);

    // How a RunGuestContext run ended.
    enum class ContextEnd {
        kReturned,   // EndGuestContext: the handler's rt_sigreturn
        kAbandoned,  // the guest left the handler's stack range (siglongjmp)
        kStopped,    // anything else: Stop(), an error, a fatal fault
    };

    // Runs a guest signal handler on a nested Jit from a complete register file.
    // The interrupted run is suspended in the JIT's host stack and keeps its own
    // register file. `stack_low`/`stack_high` bound the handler's stack: a
    // handler that turns up outside them at an SVC has been left by a longjmp,
    // and the run ends after that SVC. `context` comes back with the nested
    // run's final state.
    ContextEnd RunGuestContext(GuestContext& context, std::uint32_t stack_low,
                               std::uint32_t stack_high);

    // Ends the innermost RunGuestContext run after the current SVC. Returns
    // false when the calling code is not that run's own (no handler is active,
    // or a host call nested deeper is running).
    bool EndGuestContext();

    // Halts the running Jit after the current SVC, so a pc changed inside an
    // SVC handler is fetched afresh. Pending signals are delivered on the way.
    void Redispatch();

    // Forgets the exclusive monitor reservation of the running code: an
    // ldrex/strex pair that a signal interrupted has to fail, as on a device.
    void ClearExclusiveState();

    // Called from the JIT's memory callbacks when the arena cannot serve an
    // access. The run then stops at the faulting instruction, and the fault is
    // what the guest's own signal handler is allowed to answer first.
    void NoteMemoryFault(std::uint32_t address, std::uint32_t size, bool write);
    bool HasMemoryFault() const;
    std::uint32_t MemoryFaultAddress() const;
    void ClearMemoryFault();

    // Guest CPSR of the code that is running. A signal context carries it, and
    // the handler's copy decides which instruction set the thread resumes in.
    std::uint32_t Cpsr() const;
    void SetCpsr(std::uint32_t value);

    // Guest signal state of this thread. Sets are bit (signal - 1), signals
    // 1-64. A signal is queued from any thread; it is taken only while it is
    // not blocked, and SIGKILL/SIGSTOP can never be blocked.
    //
    // `origin` is the sender's tid, with kSignalFromProcess set when it was a
    // process-directed kill() rather than tkill/tgkill. The JIT of every level
    // is halted, so a thread running guest code that a host call called back
    // notices the signal too, at its next slice boundary.
    static constexpr std::uint32_t kSignalFromProcess = 0x80000000u;
    void RequestSignal(std::uint32_t signal, std::uint32_t origin = 0);
    std::uint32_t SignalOrigin(std::uint32_t signal) const;

    // Clears and returns the lowest queued signal that is not blocked, or 0.
    std::uint32_t TakePendingSignal();

    // True while a queued signal is not blocked.
    bool HasPendingSignal() const;

    // Every queued signal, blocked or not (sigpending answers the blocked part).
    std::uint64_t PendingSignals() const;

    // Steady-clock nanoseconds since a deliverable signal has been waiting, or 0.
    std::uint64_t PendingSignalSince() const;

    std::uint64_t BlockedSignals() const;
    void SetBlockedSignals(std::uint64_t mask);

    // sigaltstack of this thread (stack_t): base, size and SS_DISABLE (2) when
    // there is none. Owning thread only.
    struct AltStack {
        std::uint32_t sp = 0;
        std::uint32_t size = 0;
        std::uint32_t flags = 2;
    };
    AltStack SignalAltStack() const;
    void SetSignalAltStack(const AltStack& stack);

    // Monotonic counter that RequestSignal bumps. A thread that suspends on a
    // signal reads it first and then sleeps on it: a signal queued between the
    // two cannot be missed, which is what a collector's resume protocol needs.
    std::uint32_t SignalTicket() const;
    void WaitForSignal(std::uint32_t ticket);

    // A syscall that a deliverable signal is waiting behind. The SVC returned
    // (its result is in r0) and the signal is delivered before the next guest
    // instruction; the delivery decides whether the call restarts, which needs
    // the svc instruction's address and r0 as the call saw it.
    struct InterruptedSyscall {
        std::uint32_t svc_pc = 0;
        std::uint32_t entry_r0 = 0;
        std::uint32_t number = 0;  // r7
    };
    bool TakeInterruptedSyscall(InterruptedSyscall* out);

    // The function RunJit calls when a signal is deliverable. It runs on the
    // owning thread with the JIT stopped and the register file complete, and it
    // must take every deliverable signal: SVC entry rewinds to the svc and
    // re-executes it after the handler, which would loop on one left behind.
    using SafePointHandler = std::function<void(A32Machine&)>;
    void SetSafePointHandler(SafePointHandler handler);
    void CopySafePointHandlerFrom(const A32Machine& other);
    void RunSafePoint();

    // True when a signal is deliverable and a safe point handler can take it.
    bool SignalDeliverable() const;

    // Called by the SVC callback on entry and after a handled call. Entry first
    // checks whether a running signal handler was left by a longjmp; then, when
    // a signal is deliverable, it rewinds pc to the svc, halts the Jit and
    // returns false: the call is not made, and runs again after the handler.
    // Exit halts the Jit when a signal is deliverable and, for a Linux syscall
    // (svc #0), records it (see InterruptedSyscall). Neither does anything once
    // the running handler has returned or was left.
    bool SvcEntrySafePoint();
    void SvcExitSafePoint(std::uint32_t svc, std::uint32_t entry_r0);

    // Runs a clone()d guest thread: the register file is the parent's exactly as
    // the kernel left it, while the stack, the TLS base and the entry point are
    // the new thread's own. Called once per thread, on that thread's host
    // thread; returns when the thread executes its exit syscall.
    std::uint32_t EnterClonedThread(const std::array<std::uint32_t, 16>& regs,
                                    std::uint32_t entry, std::uint32_t sp, std::uint32_t tls,
                                    bool thumb);

    // Instruction set of the code that is running now. A cloned thread resumes
    // in the same one, so clone() has to tell the caller.
    bool Thumb() const;

    // True while guest code is running on this machine, i.e. while the caller is
    // inside one of its callbacks. A call back into a guest image from there has
    // to go through CallNested: dynarmic refuses to re-enter a running Jit.
    bool Executing() const;

    // Whether the JIT of this machine is running anywhere, on any thread. Only
    // for diagnostics: a machine must not be re-entered even when it is busy on
    // another thread, which is exactly what this shows.
    bool Busy() const;

    // Host thread that is running this machine, 0 when idle. Diagnostics only.
    std::uint32_t BusyThread() const;

    // Index this machine owns in the shared exclusive monitor. Every guest thread
    // needs a distinct one, and the container hands the index back when the
    // thread exits.
    std::uint32_t ProcessorId() const;

    // Name of the HLE handler currently running on this machine, null when the
    // guest itself is executing. Diagnostics only: a hang inside a host call
    // and a hang inside guest code look identical from the outside otherwise.
    void SetHleCall(const char* name);
    const char* HleCallName() const;

    // Stops the current run: the JIT returns from Call/CallFunction.
    void Stop();

    // Handles SVC #n with n != 0. Handlers are tried in registration order;
    // the first one that returns true wins. SVC #0 is the Linux syscall ABI and
    // is handled like any other number. Returning false aborts the run with an
    // "unhandled SVC" error.
    using SvcHandler = std::function<bool(std::uint32_t svc, A32Machine& machine)>;
    void AddSvcHandler(SvcHandler handler);

    // Reuses every handler installed on another machine. Guest threads are
    // separate machines, and they must trap into the same HLE table and the same
    // syscall dispatcher.
    void CopySvcHandlersFrom(const A32Machine& other);

    std::uint32_t Reg(std::size_t index) const;

    // Flushes the running code cache so the next fetch reports the guest pc
    // (see RequestGuestSample). Diagnostic only.
    void SampleNow();

    // Return addresses on the guest stack from `sp` up to `scan_bytes` later.
    // Only words that point into a loaded image and are preceded by a call are
    // kept, which turns a raw stack dump into a call chain.
    std::vector<std::uint32_t> GuestReturnAddresses(std::uint32_t sp,
                                                    std::uint32_t scan_bytes) const;
    void SetReg(std::size_t index, std::uint32_t value);

    // Reads one guest word, for diagnostics that run when the machine is stopped.
    bool ReadGuestWord(std::uint32_t address, std::uint32_t* value) const;

    // Guest thread pointer. ARMv7 code reads it with `mrc p15, 0, rX, c13, c0, 3`
    // and writes TPIDRURW through c13, c0, 2; the machine services both from this
    // value, so bionic-style TLS access works without running bionic.
    void SetTlsBase(std::uint32_t base);
    std::uint32_t TlsBase() const;

    // Guest cycles retired since the last ResetStats() (one tick ~= one instruction).
    std::uint64_t RetiredTicks() const;
    void ResetStats();

    // Calls that reached the host memory callbacks instead of fastmem.
    std::uint64_t CallbackReads() const;
    std::uint64_t CallbackWrites() const;

    const std::string& LastError() const;
    // Forgets the previous fault. CallFunction does not clear it, so a caller
    // that runs several independent entries must do it itself.
    void ClearError();
    std::string LastHaltReasonName() const;

    // Which system call this thread entered last, and how many it has made.
    // A thread stuck somewhere reports the same count twice, and the number
    // names the call it is blocked in.
    void NoteSyscall(std::uint32_t number);
    std::uint32_t LastSyscall() const;
    std::uint64_t SyscallCount() const;

    void InvalidateCacheRange(std::uint32_t addr, std::size_t len);
    void ClearCache();

    // Settings this machine was built with, so a guest thread can create its own
    // machine with the same behaviour and a shared exclusive monitor.
    const Config& Settings() const;

    // Address of the return trap installed with SetReturnTrap(), 0 if none.
    std::uint32_t ReturnTrap() const;

    // Caps how many guest cycles one run may retire. A watchdog, not a normal
    // control path: the JIT stops with a cycle-count halt when the budget is gone.
    void SetTickBudget(std::uint64_t ticks);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// The machine running guest code on this thread, or null when this thread is not
// inside guest code. A callback that Java makes into a guest image has to use
// this machine: a Jit belongs to the thread that is running it.
A32Machine* CurrentGuestMachine();

}  // namespace armbat
