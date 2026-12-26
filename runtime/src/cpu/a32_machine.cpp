// Modified for Throwback32: neon_guest_fpcr maps to Unsafe_IgnoreStandardFPCRValue; signals are delivered between JIT runs (SVC entry rewinds to the svc, SVC exit records the call for SA_RESTART), masks, origins and sigaltstack per thread, RunGuestContext replaces CallNestedPreservingRegisters, RequestSignal halts every Jit level; a fatal fault logs the guest's recent paths; ptrace-style trace stops park a thread at a safe point or when its host call returns; a fault off a handler's stack ends that handler's level as abandoned (longjmp), so the level below takes it; an undefined instruction or BKPT is the guest's SIGILL or SIGTRAP, hint exceptions are no-ops; an entry gate holds a borrowed machine's owner out while a proxy thread takes its signals; debug.armbat.probe code probes are patched into code fetches and logged, then resumed, on their BKPT; an error noted outside a run does not halt the idle Jit, so the next call on it runs; the guest-memory callbacks are left out of ThreadSanitizer (host build). The top of the Jit stack is published in an atomic (top_jit) for the threads that read another machine (watchdog sample, Reg, Stop). A library call (an HLE or JNI svc) lends the thread's signals to a proxy's stand-in machine, and the owner waits for it before it runs guest code again. Every Jit with the same settings shares translated blocks (Dynarmic::A32::SharedCode; switch debug.armbat.sharedcode).
// Also: TakePendingSignalIn and WaitForSignalFor (rt_sigtimedwait); an access to a shared view past the end of its file is a SIGBUS for the guest (NotePastFile).
// Also: ReadGuestWord and GuestReturnAddresses read through the kernel, so memory another thread takes away meanwhile is no crash.
// Also: Executing() is true while this thread is anywhere inside a run of the machine (between slices, in a signal handler's level), not only while the outermost Jit runs; a call's stack arguments go below its sp instead of over the caller's frame.
// Also: SaveTranslations attaches a saved-translations file per game and Jit settings to the shared block stores (switch debug.armbat.savedcode), keyed on this library's build id; it first drops other games' files, least recently played first, to keep the folder under 1 GB.
// Also: a code image is made of the saved translations while the game runs, and the next run runs it in place (KeepImages, switch debug.armbat.codeimage); cp15's words are named to dynarmic, so blocks that read the thread pointer are shared and saved too.
// Also: two threads of their own translate the blocks that guest threads are about to need (StartAhead, switch debug.armbat.ahead).
// Also: GuestCode gives dynarmic a block's guest code in one piece, for the hash a saved or shared block is checked with; the switches inside dynarmic that change its code (CodeFlags) are part of the store's settings and of the file's key.
// Also: a memory fault over a page edge reports the first byte that is not mapped, not the start of the access.
#include "armbat/a32_machine.h"
#include "armbat/crash_handler.h"
#include "armbat/guest_modules.h"
#include "armbat/guest_signal.h"
#include "armbat/hle.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <deque>
#include <csignal>
#include <ctime>
#include <condition_variable>
#include <mutex>

#include <android/log.h>

#include "armbat/log.h"
#include <climits>
#include <linux/futex.h>
#include <sys/syscall.h>
#include <unistd.h>
#include <functional>
#include <optional>
#include <vector>

#include <dynarmic/interface/A32/a32.h>
#include <dynarmic/interface/A32/config.h>
#include <dynarmic/interface/A32/coprocessor.h>
#include <dynarmic/interface/exclusive_monitor.h>
#include <dynarmic/interface/A32/shared_code.h>
#include <dynarmic/interface/translation_stats.h>
#include <dirent.h>
#include <fcntl.h>
#include <sys/resource.h>
#include <array>
#include <chrono>
#include <thread>
#include <link.h>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/uio.h>
#include <tuple>
#include "armbat/bench.h"

// The memory callbacks' guest-memory accessors stay uninstrumented under
// ThreadSanitizer (see Callbacks::Read).
#if defined(__SANITIZE_THREAD__)
#define ARMBAT_GUEST_MEMORY_ACCESS __attribute__((no_sanitize("thread")))
#else
#define ARMBAT_GUEST_MEMORY_ACCESS
#endif

namespace armbat {
namespace {

using Dynarmic::A32::CoprocReg;
using Dynarmic::A32::VAddr;
using Dynarmic::HaltReason;

// Guest code ends with SVC #0; the callback halts the JIT, so LR is never used
// to unwind. Kept as a distinct value so a stray return is detectable.
constexpr VAddr kSentinelLr = 0xFFFFFFF0u;
constexpr std::uint32_t kUserModeCpsr = 0x00000010u;
constexpr std::uint32_t kThumbBit = 0x00000020u;

std::uint64_t SteadyNanos() {
    timespec now{};
    ::clock_gettime(CLOCK_MONOTONIC, &now);
    return static_cast<std::uint64_t>(now.tv_sec) * 1'000'000'000ull +
           static_cast<std::uint64_t>(now.tv_nsec);
}

// Which machine is running guest code on this thread. A Java method the guest
// called can reach native code again, and that callback belongs to the machine
// of the thread that made the call: a Jit is owned by one OS thread, never
// shared. Null means "this thread is not inside guest code".
thread_local A32Machine* t_current_machine = nullptr;
// The machine whose entry gate this thread holds as a proxy (see
// A32Machine::EnableEntryGate): its runs on this thread pass the gate.
thread_local A32Machine* t_gate_holder = nullptr;

void WakeFutex(std::atomic<std::uint32_t>& word) {
    ::syscall(SYS_futex, reinterpret_cast<std::uint32_t*>(&word), FUTEX_WAKE_PRIVATE, INT_MAX,
              nullptr, nullptr, 0);
}

void WaitFutex(std::atomic<std::uint32_t>& word, std::uint32_t value) {
    ::syscall(SYS_futex, reinterpret_cast<std::uint32_t*>(&word), FUTEX_WAIT_PRIVATE, value,
              nullptr, nullptr, 0);
}

struct RunningMachine {
    A32Machine* previous;
    std::atomic<std::uint32_t>* owner_tid;
    std::uint32_t previous_tid;
    RunningMachine(A32Machine* machine, std::atomic<std::uint32_t>* tid)
        : previous(t_current_machine), owner_tid(tid), previous_tid(0) {
        t_current_machine = machine;
        previous_tid = owner_tid->exchange(::gettid());
        if (previous_tid != 0 && previous_tid != static_cast<std::uint32_t>(::gettid())) {
            ARMBAT_LOG_ERROR("Armbat",
                                "machine %p used by tid=%d while tid=%u runs it",
                                static_cast<void*>(machine), ::gettid(), previous_tid);
        }
    }
    ~RunningMachine() {
        owner_tid->store(previous_tid);
        t_current_machine = previous;
    }
};

// SVC #0xFFFFFF tells the host to stop; SVC #0 is the Linux syscall trap and
// every other immediate belongs to an HLE stub.
constexpr std::uint32_t kHaltSvc = 0x00FFFFFFu;

// CP15 as far as a user-mode ARMv7 program can see it. Only the thread pointer
// registers are meaningful here: TPIDRURW (c13, c0, 2) is writable and TPIDRURO
// (c13, c0, 3) is the read-only copy the kernel keeps in sync, which is what
// bionic's inlined TLS access reads.
class Cp15 final : public Dynarmic::A32::Coprocessor {
public:
    explicit Cp15(std::uint32_t* tls_base) : tls_base_(tls_base) {}

    // Every word handed out below that code may reach through the Jit state
    // (UserConfig::coprocessor_words) instead of by its address. A block with
    // an address of its own in it is this thread's alone.
    std::array<std::uint32_t*, 4> Words() const {
        return {tls_base_, &scratch_[0], &scratch_[1], &scratch_[2]};
    }

    std::optional<Callback> CompileInternalOperation(bool /*two*/, unsigned /*opc1*/,
                                                     CoprocReg /*CRd*/, CoprocReg /*CRn*/,
                                                     CoprocReg /*CRm*/,
                                                     unsigned /*opc2*/) override {
        // A data operation on cp15 has no meaning here; accept and ignore it
        // instead of raising a coprocessor exception the guest cannot handle.
        return Callback{&Cp15::Ignore, nullptr};
    }

    CallbackOrAccessOneWord CompileSendOneWord(bool /*two*/, unsigned opc1, CoprocReg CRn,
                                               CoprocReg CRm, unsigned opc2) override {
        if (opc1 == 0 && CRn == CoprocReg::C13 && CRm == CoprocReg::C0 && opc2 == 2) {
            return Callback{&Cp15::WriteThreadPointer, tls_base_};
        }
        // Writes to any other cp15 register are dropped: the guest asks for
        // features it cannot observe from inside the container.
        return &scratch_[2];
    }

    CallbackOrAccessTwoWords CompileSendTwoWords(bool /*two*/, unsigned /*opc*/,
                                                 CoprocReg /*CRm*/) override {
        return std::array<std::uint32_t*, 2>{&scratch_[2], &scratch_[3]};
    }

    CallbackOrAccessOneWord CompileGetOneWord(bool /*two*/, unsigned opc1, CoprocReg CRn,
                                              CoprocReg CRm, unsigned opc2) override {
        if (opc1 == 0 && CRn == CoprocReg::C13 && CRm == CoprocReg::C0 &&
            (opc2 == 2 || opc2 == 3)) {
            // Handing back the variable's address makes the JIT emit a direct
            // load, so a later SetTlsBase is visible to already-compiled code.
            return tls_base_;
        }
        return &scratch_[0];
    }

    CallbackOrAccessTwoWords CompileGetTwoWords(bool /*two*/, unsigned /*opc*/,
                                                CoprocReg /*CRm*/) override {
        // MRRC on cp15 reads a pair the container does not model (the counter
        // is the usual one); zeroes keep the code running.
        return std::array<std::uint32_t*, 2>{&scratch_[0], &scratch_[1]};
    }

    std::optional<Callback> CompileLoadWords(bool /*two*/, bool /*long_transfer*/,
                                             CoprocReg /*CRd*/,
                                             std::optional<std::uint8_t> /*option*/) override {
        return Callback{&Cp15::Ignore, nullptr};
    }

    std::optional<Callback> CompileStoreWords(bool /*two*/, bool /*long_transfer*/,
                                              CoprocReg /*CRd*/,
                                              std::optional<std::uint8_t> /*option*/) override {
        return Callback{&Cp15::Ignore, nullptr};
    }

private:
    static std::uint64_t WriteThreadPointer(void* user_arg, std::uint32_t value,
                                            std::uint32_t /*unused*/) {
        *static_cast<std::uint32_t*>(user_arg) = value;
        return 0;
    }

    static std::uint64_t Ignore(void*, std::uint32_t, std::uint32_t) { return 0; }

    // Reads and writes the container does not model land here. Static storage is
    // required: the JIT embeds these addresses in compiled code.
    inline static std::uint32_t scratch_[4] = {};

    std::uint32_t* tls_base_;
};

class Callbacks final : public Dynarmic::A32::UserCallbacks {
public:
    Callbacks(GuestArena& arena, std::uint64_t tick_budget)
        : arena_(arena), tick_budget_(tick_budget) {}

    void Attach(Dynarmic::A32::Jit* jit) { jit_ = jit; }

    std::uint8_t MemoryRead8(VAddr addr) override { return Read<std::uint8_t>(addr); }
    std::uint16_t MemoryRead16(VAddr addr) override { return Read<std::uint16_t>(addr); }
    std::uint32_t MemoryRead32(VAddr addr) override { return Read<std::uint32_t>(addr); }
    std::uint64_t MemoryRead64(VAddr addr) override { return Read<std::uint64_t>(addr); }

    void MemoryWrite8(VAddr addr, std::uint8_t value) override { Write(addr, value); }
    void MemoryWrite16(VAddr addr, std::uint16_t value) override { Write(addr, value); }
    void MemoryWrite32(VAddr addr, std::uint32_t value) override { Write(addr, value); }
    void MemoryWrite64(VAddr addr, std::uint64_t value) override { Write(addr, value); }

    // STREX. The exclusive monitor has already checked that the reservation is
    // intact; the callback still compares the value it saw at LDREX time with
    // what memory holds now, and only then stores. Returning false tells the
    // guest the store failed, which is a normal outcome it retries -- a callback
    // that always fails turns every atomic into an infinite loop.
    bool MemoryWriteExclusive8(VAddr addr, std::uint8_t value,
                               std::uint8_t expected) override {
        return WriteExclusive(addr, value, expected);
    }
    bool MemoryWriteExclusive16(VAddr addr, std::uint16_t value,
                                std::uint16_t expected) override {
        return WriteExclusive(addr, value, expected);
    }
    bool MemoryWriteExclusive32(VAddr addr, std::uint32_t value,
                                std::uint32_t expected) override {
        return WriteExclusive(addr, value, expected);
    }
    bool MemoryWriteExclusive64(VAddr addr, std::uint64_t value,
                                std::uint64_t expected) override {
        return WriteExclusive(addr, value, expected);
    }

    /**
     * The chain that led to a fault.
     *
     * A bare pc tells almost nothing: the instruction is usually a call
     * through a pointer that was never filled in, and the only record of who
     * asked for that call is the stack. A32 code keeps a frame chain -- r11
     * points at the saved r11 with its return address directly above -- and
     * Thumb and ARM agree on that layout, so the callers can be read without
     * symbols, debug data or a shadow stack.
     *
     * Frames without a pointer (leaf functions, hand-written assembly) end the
     * walk early; the stack is then scanned for words that land inside a
     * loaded image, which are return addresses and still name the callers
     * around the fault.
     */
    void DumpGuestTrace(std::uint32_t pc, std::uint32_t lr, std::uint32_t sp,
                        std::uint32_t fp) {
        const char* hle = machine != nullptr ? machine->HleCallName() : nullptr;
        ARMBAT_LOG_ERROR("Armbat",
                            "fault thread: tid=%d hle=%s fp=0x%08x sp=0x%08x", ::gettid(),
                            hle != nullptr ? hle : "-", fp, sp);
        ARMBAT_LOG_ERROR("Armbat", "fault trace:");
        ARMBAT_LOG_ERROR("Armbat", "  #00 pc  %s",
                            armbat::DescribeGuestAddress(pc).c_str());
        ARMBAT_LOG_ERROR("Armbat", "  #01 lr  %s",
                            armbat::DescribeGuestAddress(lr).c_str());
        int slot = 2;
        std::uint32_t frame = fp;
        while (slot < kMaxFrames) {
            if ((frame & 3u) != 0 || frame < sp || !arena_.IsMapped(frame, 8)) {
                break;
            }
            std::uint32_t pair[2];
            std::memcpy(pair, arena_.Ptr(frame), sizeof(pair));
            const std::uint32_t next = pair[0];
            const std::uint32_t ret = pair[1];
            if (ret == 0) {
                break;
            }
            ARMBAT_LOG_ERROR("Armbat", "  #%02d fp  %s", slot,
                                armbat::DescribeGuestAddress(ret).c_str());
            ++slot;
            if (next <= frame) {
                break;
            }
            frame = next;
        }
        if (slot == 2) {
            DumpStackFrames(sp, slot);
        }
    }

    // Without a frame pointer the callers are still on the stack: a call leaves
    // its return address there, and the four bytes in front of it are the call
    // itself. A32Machine does that test, so what lands here is a call chain and
    // not every pointer a frame happens to hold.
    //
    // One frame per line on purpose: logcat drops whatever does not fit into a
    // single entry, and a report that loses its last frames loses the caller
    // that explains the fault.
    void DumpStackFrames(std::uint32_t sp, int first) {
        if (machine == nullptr) {
            return;
        }
        const std::vector<std::uint32_t> frames = machine->GuestReturnAddresses(sp, 0x2000);
        if (frames.empty()) {
            return;
        }
        ARMBAT_LOG_ERROR("Armbat", "fault stack: %zu return addresses",
                            frames.size());
        int slot = first;
        std::uint32_t previous = 0;
        for (std::size_t i = 0; i < frames.size() && slot < kMaxFrames; ++i) {
            if (frames[i] == previous) {
                continue;
            }
            previous = frames[i];
            ARMBAT_LOG_ERROR("Armbat", "  #%02d stk %s", slot,
                                armbat::DescribeGuestAddress(frames[i]).c_str());
            ++slot;
        }
    }

    // The platform calls this thread made just before the fault. A null callback
    // is usually an answer the framework gave to one of them, and the call trail
    // is then the only record of what was asked.
    void DumpRecentCalls() {
        const std::vector<std::string> trail =
            armbat::RecentCallsOfThread(static_cast<std::int32_t>(::gettid()), 12);
        if (trail.empty()) {
            return;
        }
        std::string line;
        for (const std::string& call : trail) {
            if (!line.empty()) {
                line += ' ';
            }
            line += call;
        }
        ARMBAT_LOG_ERROR("Armbat", "fault calls: %s", line.c_str());
    }

    // A PLT stub loads its target from a GOT cell and leaves that cell's address
    // in r12, so the cell says whether the guest had no import resolved or the
    // stub computed the wrong address.
    void DumpImportCell(std::uint32_t cell) {
        const std::string where = armbat::DescribeGuestAddress(cell);
        if (!arena_.IsMapped(cell - 8, 24)) {
            ARMBAT_LOG_ERROR("Armbat", "fault got: r12=%s unreadable",
                                where.c_str());
            return;
        }
        std::uint32_t words[6];
        std::memcpy(words, arena_.Ptr(cell - 8), sizeof(words));
        ARMBAT_LOG_ERROR("Armbat",
                            "fault got: r12=%s target=%s cells: %08x %08x [%08x] %08x %08x %08x",
                            where.c_str(), armbat::DescribeGuestAddress(words[2]).c_str(),
                            words[0], words[1], words[2], words[3], words[4], words[5]);
    }

    std::optional<std::uint32_t> MemoryReadCode(VAddr addr) override {
        if (jit_ != nullptr) {
            recent_pcs_[recent_count_ & (kRecentPcs - 1)] = addr;
            ++recent_count_;
        }
        // Sampling: the JIT fetches code only after a cache flush, and the
        // watchdog flushes on demand, so this names the block a spinning guest
        // is in without stopping it.
        if (TakeGuestSample()) {
            ARMBAT_LOG_INFO("Armbat", "sample: block pc=0x%08x", addr);
        }
        if (!arena_.CanRead(addr, 4)) {
            // A jump to nothing is almost always a call through a pointer the
            // guest never filled in; the frames above still hold the call chain.
            Fail("instruction fetch from unmapped guest address " + Hex(addr));
            if (jit_ != nullptr) {
                DumpImportCell(jit_->Regs()[12]);
            }
            return std::nullopt;
        }
        std::uint32_t value;
        std::memcpy(&value, arena_.Ptr(addr), sizeof(value));
        return ApplyGuestProbes(addr, value);
    }

    // The guest code a saved block was made from is hashed straight from the
    // arena. Unmapped code has no hash; it is not a guest fault.
    const std::uint8_t* GuestCode(VAddr start, std::size_t size) override {
        return arena_.IsMapped(start, size) ? reinterpret_cast<const std::uint8_t*>(arena_.Ptr(start)) : nullptr;
    }

    void InterpreterFallback(VAddr pc, size_t num_instructions) override {
        Fail("interpreter fallback (unimplemented instruction) at " + Hex(pc) + ", " +
             std::to_string(num_instructions) + " instruction(s)");
    }

    void CallSVC(std::uint32_t svc) override {
        if (svc == kHaltSvc) {
            if (machine != nullptr) {
                machine->LeaveHandlerAtReturnTrap();
            }
            if (jit_ != nullptr) {
                jit_->HaltExecution(Dynarmic::HaltReason::UserDefined1);
            }
            return;
        }
        // A signal that is deliverable before the call runs is delivered as if
        // it had arrived just before the svc: the call has not started, so it
        // is simply executed again after the handler. Delivering it here, inside
        // the callback, would let the call run with whatever register file the
        // handler's sigreturn put back.
        if (machine != nullptr && !machine->SvcEntrySafePoint()) {
            return;
        }
        const std::uint32_t entry_r0 = machine != nullptr ? machine->Reg(0) : 0;
        // A Linux syscall is interrupted the kernel's way (EINTR, then the
        // handler); any other svc is a library call whose signals a proxy
        // may take meanwhile (see A32Machine::HostCallLendable).
        const bool lendable = svc != 0;
        if (svc_handlers != nullptr) {
            if (machine != nullptr) {
                machine->EnterHostCall(lendable);
            }
            for (auto& handler : *svc_handlers) {
                if (handler && handler(svc, *machine)) {
                    // A blocking syscall is where a parked thread learns it was
                    // signalled. On a device the handler runs on the way out of
                    // the syscall and only then does the caller see EINTR, so
                    // both happen together. Deferring the handler to the next
                    // SVC splits them: libmono's suspend loop re-entered
                    // sigsuspend before its restart flag was set and slept
                    // forever, waiting for a signal that had already arrived.
                    if (machine != nullptr) {
                        machine->LeaveHostCall(lendable);
                        machine->SvcExitSafePoint(svc, entry_r0);
                    }
                    return;
                }
            }
            if (machine != nullptr) {
                machine->LeaveHostCall(lendable);
            }
        }
        Fail("unhandled SVC #" + std::to_string(svc));
        if (jit_ != nullptr) {
            jit_->HaltExecution(Dynarmic::HaltReason::UserDefined1);
        }
    }

    void ExceptionRaised(VAddr pc, Dynarmic::A32::Exception exception) override {
        // A diagnostic probe (debug.armbat.probe) is not the guest's breakpoint:
        // log it, put the real instruction back and run it. Dynarmic has
        // already moved r15 past the BKPT; the flush makes the next fetch of
        // that block see the original code.
        if (exception == Dynarmic::A32::Exception::Breakpoint && jit_ != nullptr) {
            std::string label;
            if (const int probe = TakeGuestProbe(pc, &label); probe != 0) {
                if (probe == 1) {
                    const auto& r = jit_->Regs();
                    ARMBAT_LOG_INFO("Armbat",
                                    "probe: hit %s tid=%d pc=0x%08x lr=0x%08x sp=0x%08x "
                                    "r0=0x%08x r1=0x%08x r2=0x%08x r3=0x%08x r4=0x%08x "
                                    "r5=0x%08x r6=0x%08x r7=0x%08x r8=0x%08x r9=0x%08x "
                                    "r10=0x%08x r11=0x%08x r12=0x%08x",
                                    label.c_str(), static_cast<int>(::gettid()), pc, r[14], r[13],
                                    r[0], r[1], r[2], r[3], r[4], r[5], r[6], r[7], r[8], r[9],
                                    r[10], r[11], r[12]);
                }
                jit_->Regs()[15] = pc;
                if (machine != nullptr) {
                    machine->InvalidateCacheRange(pc & ~3u, 8);
                } else {
                    jit_->InvalidateCacheRange(pc & ~3u, 8);
                }
                return;
            }
        }
        std::uint32_t word = 0;
        (void)machine->ReadGuestWord(pc, &word);
        std::string around;
        for (std::uint32_t offset : {16u, 12u, 8u, 4u}) {
            std::uint32_t previous = 0;
            if (machine->ReadGuestWord(pc - offset, &previous)) {
                around += " " + Hex(previous);
            }
        }
        const std::string report = "guest exception " + std::to_string(static_cast<int>(exception)) +
                                   " at " + Hex(pc) + " word=" + Hex(word) + " before:" + around +
                                   " cpsr=" + Hex(jit_ != nullptr ? jit_->Cpsr() : 0);
        // A device's kernel turns these into signals for the guest's own
        // handler: a runtime probes for an instruction under SIGILL, and
        // __builtin_trap() is a UDF. Only an unanswered signal ends the run.
        int signal = 0;
        int code = 0;
        switch (exception) {
        case Dynarmic::A32::Exception::UndefinedInstruction:
        case Dynarmic::A32::Exception::UnpredictableInstruction:
        case Dynarmic::A32::Exception::DecodeError:
            signal = SIGILL;
            code = ILL_ILLOPC;
            break;
        case Dynarmic::A32::Exception::Breakpoint:
            signal = SIGTRAP;
            code = TRAP_BRKPT;
            break;
        case Dynarmic::A32::Exception::SendEvent:
        case Dynarmic::A32::Exception::SendEventLocal:
        case Dynarmic::A32::Exception::WaitForInterrupt:
        case Dynarmic::A32::Exception::WaitForEvent:
        case Dynarmic::A32::Exception::Yield:
        case Dynarmic::A32::Exception::PreloadData:
        case Dynarmic::A32::Exception::PreloadDataWithIntentToWrite:
        case Dynarmic::A32::Exception::PreloadInstruction:
            return;  // hints: the block already moved r15 past them
        default:
            break;
        }
        if (signal != 0 && machine != nullptr && jit_ != nullptr) {
            machine->NoteInstructionTrap(pc, signal, code, report);
            // The same halt as a memory fault: RunJit puts r15 back on the
            // instruction and offers the signal to the guest.
            jit_->HaltExecution(Dynarmic::HaltReason::MemoryAbort);
            return;
        }
        Fail(report);
        if (jit_ != nullptr) {
            jit_->HaltExecution(Dynarmic::HaltReason::UserDefined1);
        }
    }

    void AddTicks(std::uint64_t ticks) override {
        ticks_ += ticks;
        if (jit_ != nullptr) {
            recent_pcs_[recent_count_ & (kRecentPcs - 1)] = jit_->Regs()[15];
            ++recent_count_;
        }
        if (jit_ != nullptr && TakeGuestSample()) {
            ARMBAT_LOG_INFO("Armbat", "sample: pc=0x%08x lr=0x%08x sp=0x%08x",
                                jit_->Regs()[15], jit_->Regs()[14], jit_->Regs()[13]);
        }
    }

    // A guest that jumps to nothing leaves no trace of how it got there, so
    // every thread keeps the last few block addresses it ran.
    void DumpRecentBlocks() const {
        if (recent_count_ == 0) {
            return;
        }
        std::string line = "recent blocks:";
        const std::uint32_t samples = std::min<std::uint32_t>(recent_count_, kRecentPcs);
        for (std::uint32_t index = 0; index < samples; ++index) {
            const std::uint32_t slot = (recent_count_ - samples + index) & (kRecentPcs - 1);
            line += " " + armbat::DescribeGuestAddress(recent_pcs_[slot]);
        }
        ARMBAT_LOG_ERROR("Armbat", "%s", line.c_str());
    }

    std::uint64_t GetTicksRemaining() override {
        return tick_budget_ > ticks_ ? tick_budget_ - ticks_ : 0;
    }

    // Relative to now: the counter is cumulative across runs, so an absolute
    // budget would be silently useless after the first few million ticks.
    void SetTickBudget(std::uint64_t budget) { tick_budget_ = ticks_ + budget; }

    std::uint64_t RetiredTicks() const { return ticks_; }
    std::uint64_t CallbackReads() const { return reads_; }
    std::uint64_t CallbackWrites() const { return writes_; }
    void ResetTicks() { ticks_ = 0; }
    void ResetCounters() const { reads_ = 0; writes_ = 0; }

    const std::string& Error() const { return error_; }
    void ClearError() { error_.clear(); }
    // Outside a run: the Jit is idle, and a halt set now would end its next
    // run before the first block (the next call returned its first argument).
    void NoteError(std::string message) { Fail(std::move(message), false); }

private:
    // An access the arena cannot serve is a fault, not a value. The guest's own
    // signal handler is what turns it into an exception -- Mono converts a read
    // of a near-null address into a NullReferenceException and resumes at its
    // own thrower -- so the container reports the fault and stops the run at
    // the instruction that caused it instead of inventing a zero. A run that
    // carries on with a zero dies somewhere else entirely, which is a game that
    // quits and a stack that names nothing.
    // Guest memory is the guest's own shared memory: guest threads that race
    // on it race on the real CPU too, and the JIT's fastmem accesses are
    // generated code no sanitizer sees. ThreadSanitizer (tools/host) would
    // report every such guest race through this slow path, so it is left
    // uninstrumented there; the STREX compare-exchange below stays visible.
    template <typename T>
    ARMBAT_GUEST_MEMORY_ACCESS T Read(VAddr addr) {
        ++reads_;
        if (!arena_.IsMapped(addr, sizeof(T))) {
            NoteUnmapped(addr, sizeof(T), false);
            return 0;
        }
        if (NotePastFile(addr, sizeof(T), false)) {
            return 0;
        }
        T value;
        std::memcpy(&value, arena_.Ptr(addr), sizeof(value));
        return value;
    }

    template <typename T>
    ARMBAT_GUEST_MEMORY_ACCESS void Write(VAddr addr, T value) {
        ++writes_;
        if (!arena_.IsMapped(addr, sizeof(T))) {
            NoteUnmapped(addr, sizeof(T), true);
            return;
        }
        if (NotePastFile(addr, sizeof(T), true)) {
            return;
        }
        std::memcpy(arena_.Ptr(addr), &value, sizeof(value));
    }

    template <typename T>
    bool WriteExclusive(VAddr addr, T value, T expected) {
        ++writes_;
        if (!arena_.IsMapped(addr, sizeof(T))) {
            NoteUnmapped(addr, sizeof(T), true);
            return false;
        }
        if (NotePastFile(addr, sizeof(T), true)) {
            return false;
        }
        // A compare and a store are one step: another guest thread's plain
        // store between them would be lost, and the guest would be told the
        // reservation held when it no longer did.
        T* const cell = reinterpret_cast<T*>(arena_.Ptr(addr));
        if (!__atomic_compare_exchange_n(cell, &expected, value, false, __ATOMIC_SEQ_CST,
                                         __ATOMIC_SEQ_CST)) {
            return false;  // the reservation was lost to another writer
        }
        return true;
    }

    static std::string Hex(std::uint32_t value) {
        char buffer[16];
        std::snprintf(buffer, sizeof(buffer), "0x%08x", value);
        return buffer;
    }

    void Fail(std::string message, bool halt = true) {
        const bool first = error_.empty();
        // The JIT keeps the register file of the running block; r15 is the
        // instruction that faulted, which is the only way to tell where in
        // an initializer the container handed out a bad pointer.
        std::uint32_t pc = 0;
        std::uint32_t regs[16] = {};
        if (jit_ != nullptr) {
            for (std::size_t i = 0; i < 16; ++i) {
                regs[i] = jit_->Regs()[i];
            }
            pc = regs[15];
        }
        char suffix[288];
        std::snprintf(suffix, sizeof(suffix),
                      " (pc=0x%08x lr=0x%08x sp=0x%08x cpsr=0x%08x r0=0x%08x r1=0x%08x "
                      "r2=0x%08x r3=0x%08x r4=0x%08x r5=0x%08x r6=0x%08x r7=0x%08x "
                      "r8=0x%08x r12=0x%08x)",
                      pc, regs[14], regs[13], jit_ != nullptr ? jit_->Cpsr() : 0, regs[0],
                      regs[1], regs[2], regs[3], regs[4], regs[5], regs[6], regs[7], regs[8],
                      regs[12]);
        std::string text = std::move(message) + suffix;
        if (first) {
            error_ = text;
        }
        // Every error is printed, not only the first: an "unhandled SVC" that
        // ends a run after an earlier fault used to be dropped here, and the
        // line that explains the run was the one that never appeared.
        ARMBAT_LOG_ERROR("Armbat", "%s", text.c_str());

        if (first && jit_ != nullptr) {
            // Every fault gets the same report. A read of address zero used to
            // arrive with less than a jump to zero: the stack scan and the
            // blocks, but not the frame chain and not the calls that led here,
            // which are exactly what names the caller of the bad pointer.
            DumpGuestTrace(pc, regs[14], regs[13], regs[11]);
            DumpRecentBlocks();
            DumpRecentCalls();
            // A read through a stream the game failed to open faults far
            // from the open; the failed lookup (" = -2") names the file.
            armbat::LogGuestPathTrace("fault ");
            // TEMP: Subway Surfers 1.0.4 faults inside a stream reader and
            // the reader's own fields say where its position stopped, which
            // is the one fact the registers do not carry. Remove with the
            // fix.
            for (std::uint32_t base : {regs[4], regs[5]}) {
                if (!arena_.CanRead(base, 32)) {
                    continue;
                }
                std::uint32_t words[8];
                std::memcpy(words, arena_.Ptr(base), sizeof(words));
                ARMBAT_LOG_ERROR("Armbat",
                                 "fault words: %08x: %08x %08x %08x %08x %08x %08x %08x %08x",
                                 base, words[0], words[1], words[2], words[3], words[4],
                                 words[5], words[6], words[7]);
                // The reader's own fields look like {position, buffer, end}:
                // the buffer's first and last words say which asset this is
                // and whether the position is where the format says it is.
                for (std::uint32_t sample :
                     {words[1], words[0] >= 0x20 ? words[0] - 0x20 : 0}) {
                    if (sample == 0 || !arena_.CanRead(sample, 64)) {
                        continue;
                    }
                    std::uint32_t peek[16];
                    std::memcpy(peek, arena_.Ptr(sample), sizeof(peek));
                    std::string dump;
                    char cell[16];
                    for (std::uint32_t word : peek) {
                        std::snprintf(cell, sizeof(cell), "%08x ", word);
                        dump += cell;
                    }
                    ARMBAT_LOG_ERROR("Armbat", "fault data: %08x: %s", sample,
                                     dump.c_str());
                }
            }
        }
        // A fault has to stop the block. Running it again would re-execute
        // the same bad access forever: a load from an unmapped page returns
        // a value, and a store that cannot complete turns an atomic loop
        // into a spin that never reports anything.
        if (halt && jit_ != nullptr) {
            jit_->HaltExecution(Dynarmic::HaltReason::UserDefined1);
        }
        // The report is the reason this run is being read at all, and the
        // process may die before the writer thread drains its queue.
        armbat::LogFlush();
    }

    // An access over a page edge faults at its first byte that is not mapped, as
    // the kernel reports it: a handler that maps the page in reads that address.
    void NoteUnmapped(VAddr addr, std::uint32_t size, bool write) {
        constexpr auto kPage = static_cast<std::uint32_t>(GuestArena::kGuestPageSize);
        const std::uint32_t here = kPage - addr % kPage;  // up to the edge
        if (here < size && arena_.IsMapped(addr)) {
            addr += here;
            size -= here;
        }
        NoteFault(addr, size, write, false);
    }

    // An access to a shared view where its file has ended: SIGBUS on a device,
    // and here the reason the JIT asks a callback at all (dynarmic's handler
    // redoes an access that raised it).
    bool NotePastFile(VAddr addr, std::uint32_t size, bool write) {
        std::uint32_t at = 0;
        if (!arena_.PastFile(addr, size, &at)) [[likely]] {
            return false;
        }
        NoteFault(at, size - (at - addr), write, true);
        return true;
    }

    void NoteFault(VAddr addr, std::uint32_t size, bool write, bool past_file) {
        if (machine != nullptr) {
            machine->NoteMemoryFault(addr, size, write, past_file);
        }
        if (jit_ != nullptr) {
            // MemoryAbort is the only halt dynarmic reports from inside a
            // block, and the emitted check returns with r15 on the faulting
            // instruction, which is the pc the guest handler has to see.
            jit_->HaltExecution(Dynarmic::HaltReason::MemoryAbort);
        }
    }

    GuestArena& arena_;
    std::uint64_t tick_budget_;
    std::uint64_t ticks_ = 0;
    static constexpr std::uint32_t kRecentPcs = 8;
    // A report is read by a person and by tools/debug_log.py, not replayed: a
    // deep chain of static constructors says nothing past the first frames.
    static constexpr int kMaxFrames = 24;
    std::uint32_t recent_pcs_[kRecentPcs] = {};
    std::uint32_t recent_count_ = 0;
    mutable std::uint64_t reads_ = 0;
    mutable std::uint64_t writes_ = 0;
    Dynarmic::A32::Jit* jit_ = nullptr;
    std::string error_;

public:
    // Set by Impl; tried in order for SVC #n. First true wins.
    std::vector<A32Machine::SvcHandler>* svc_handlers = nullptr;
    A32Machine* machine = nullptr;
};

}  // namespace

namespace {

// Code memory is shared, translation caches are not: a machine keeps its own
// Jit, and dynarmic drops only the blocks of the Jit that was flushed. A guest
// that rewrites instructions at run time -- Mono emits and patches ARM callsites
// and flushes them immediately -- expects the new instructions to be what every
// thread runs next. Reaching only the flushing thread left the others running
// translations of code that no longer existed, and which thread held the stale
// block decided whether the guest worked at all.
//
// The lock also covers adding a nested Jit, because a flush from another thread
// walks the list that add grows.
//
// Never destroyed, and neither are the stores: guest threads run on during
// exit(), and Android aborts when one locks a destroyed mutex.
std::mutex& g_machines_mutex = *new std::mutex;
std::vector<A32Machine*>& g_machines = *new std::vector<A32Machine*>;

// What a Jit's code depends on: the fastmem arena, block linking, the FPCR for
// NEON, cycle counting, and CodeFlags().
using JitSettings = std::tuple<std::uintptr_t, bool, bool, bool, std::uint64_t>;

// The switches inside dynarmic that change the code it makes, among them which
// guest registers stay in host registers. A block made with others does not
// run slower, it runs wrong.
std::uint64_t CodeFlags(const Dynarmic::A32::UserConfig& config) {
    return static_cast<std::uint32_t>(config.optimizations) |
           (config.unsafe_optimizations ? 1ull << 32 : 0) |
           (config.very_verbose_debugging_output ? 1ull << 33 : 0);
}

// The shared block stores (SharedCodeFor), one per Jit settings.
std::mutex& g_stores_mutex = *new std::mutex;
using Stores = std::map<JitSettings, std::shared_ptr<Dynarmic::A32::SharedCode>>;
Stores& g_stores = *new Stores;  // under g_stores_mutex

struct FinishAtExit {
    ~FinishAtExit() { FinishTranslations(); }
} g_finish_at_exit;

// SaveTranslations: where the files go once the container names the game, and
// the Jit settings that already have a file (one store per file).
std::string& g_saved_directory = *new std::string;  // under g_stores_mutex
std::string& g_saved_game = *new std::string;
auto& g_saved_settings = *new std::set<std::tuple<bool, bool, bool, bool>>;

// One saved-translations file stops growing at kSavedCap; all of them in one
// folder (the container's: every game it runs) stay under kSavedTotal.
constexpr std::size_t kSavedCap = 256u << 20;
constexpr std::uint64_t kSavedTotal = 1ull << 30;
// The most a code image beside it takes (dynarmic code_image.cpp).
constexpr std::uint64_t kImageCap = 128u << 20;

// The switch debug.armbat.codeimage: "0" makes and uses no code images.
bool CodeImages() {
    static const bool on = [] {
        const bool chosen = LogSwitch("debug.armbat.codeimage") != "0";
        ARMBAT_LOG_INFO("Armbat", "jit: code image %s", chosen ? "on" : "off");
        return chosen;
    }();
    return on;
}

// Deletes other games' saved translations in `directory`, least recently
// played first (a file's time is set when its game opens it), until they and
// a full file and image of `game` fit in kSavedTotal. A file a running game holds
// (flock) stays. Under the root module the folder is the game's own, so
// there is nothing of other games to drop here; module/ksu/savedtrim.sh
// trims across games there.
void TrimSavedTranslations(const std::string& directory, const std::string& game) {
    struct File {
        std::string path;
        std::uint64_t bytes;
        std::int64_t played_ns;
    };
    std::vector<File> others;
    std::uint64_t total = kSavedCap + (CodeImages() ? kImageCap : 0);
    DIR* dir = ::opendir(directory.c_str());
    if (dir == nullptr) {
        return;
    }
    const std::string mine = game + "-";
    static constexpr char kSuffix[] = ".tb32code";
    constexpr std::size_t kSuffixLength = sizeof(kSuffix) - 1;
    while (const dirent* entry = ::readdir(dir)) {
        const std::string name = entry->d_name;
        if (name.size() <= kSuffixLength || name.compare(name.size() - kSuffixLength, kSuffixLength, kSuffix) != 0 ||
            name.compare(0, mine.size(), mine) == 0) {
            continue;
        }
        struct stat about {};
        const std::string path = directory + "/" + name;
        if (::stat(path.c_str(), &about) != 0 || !S_ISREG(about.st_mode)) {
            continue;
        }
        total += static_cast<std::uint64_t>(about.st_size);
        others.push_back({path, static_cast<std::uint64_t>(about.st_size),
                          static_cast<std::int64_t>(about.st_mtim.tv_sec) * 1000000000 + about.st_mtim.tv_nsec});
    }
    ::closedir(dir);
    std::sort(others.begin(), others.end(), [](const File& a, const File& b) { return a.played_ns < b.played_ns; });
    for (const File& file : others) {
        if (total <= kSavedTotal) {
            break;
        }
        const int fd = ::open(file.path.c_str(), O_RDONLY | O_CLOEXEC);
        if (fd < 0) {
            continue;
        }
        const bool idle = ::flock(fd, LOCK_EX | LOCK_NB) == 0;
        if (idle && ::unlink(file.path.c_str()) == 0) {
            total -= file.bytes;
            ARMBAT_LOG_INFO("Armbat", "jit: saved translations over %llu MB in all: dropped %s (%llu MB)",
                            static_cast<unsigned long long>(kSavedTotal >> 20), file.path.c_str(),
                            static_cast<unsigned long long>(file.bytes >> 20));
        }
        ::close(fd);
    }
}

// The GNU build id of the library this code is in, hashed: a saved block is
// only valid for the build that made it. 0 when there is none.
std::uint64_t RuntimeBuildKey() {
    struct Search {
        std::uintptr_t address;
        std::uint64_t hash;
    } search{reinterpret_cast<std::uintptr_t>(&RuntimeBuildKey), 0};
    dl_iterate_phdr(
        [](dl_phdr_info* info, std::size_t, void* data) -> int {
            auto& search = *static_cast<Search*>(data);
            bool inside = false;
            for (int i = 0; i < info->dlpi_phnum; ++i) {
                const auto& ph = info->dlpi_phdr[i];
                const std::uintptr_t start = info->dlpi_addr + ph.p_vaddr;
                if (ph.p_type == PT_LOAD && search.address >= start && search.address < start + ph.p_memsz) {
                    inside = true;
                }
            }
            if (!inside) {
                return 0;
            }
            for (int i = 0; i < info->dlpi_phnum; ++i) {
                const auto& ph = info->dlpi_phdr[i];
                if (ph.p_type != PT_NOTE) {
                    continue;
                }
                const auto* at = reinterpret_cast<const unsigned char*>(info->dlpi_addr + ph.p_vaddr);
                const auto* end = at + ph.p_memsz;
                while (end - at >= 12) {
                    std::uint32_t name_size, desc_size, type;
                    std::memcpy(&name_size, at, 4);
                    std::memcpy(&desc_size, at + 4, 4);
                    std::memcpy(&type, at + 8, 4);
                    const std::size_t name_room = (name_size + 3u) & ~3u;
                    const std::size_t desc_room = (desc_size + 3u) & ~3u;
                    if (static_cast<std::size_t>(end - at) < 12 + name_room + desc_room) {
                        break;
                    }
                    if (type == 3 /*NT_GNU_BUILD_ID*/ && name_size == 4 && std::memcmp(at + 12, "GNU", 4) == 0) {
                        std::uint64_t hash = 0xcbf29ce484222325ull;
                        for (std::size_t b = 0; b < desc_size; ++b) {
                            hash = (hash ^ at[12 + name_room + b]) * 0x100000001b3ull;
                        }
                        search.hash = hash;
                        return 1;
                    }
                    at += 12 + name_room + desc_room;
                }
            }
            return 1;
        },
        &search);
    return search.hash;
}

// Makes the code images for the next run (dynarmic SharedCode::UpdateImage),
// on a thread of its own at the lowest priority: first when the game has had
// a minute to load, then every few minutes while it still meets new code.
void KeepImages() {
    ::setpriority(PRIO_PROCESS, static_cast<id_t>(::gettid()), 19);
    for (std::chrono::seconds pause{60};; pause = std::chrono::seconds{180}) {
        std::this_thread::sleep_for(pause);
        std::vector<std::pair<std::uint64_t, std::shared_ptr<Dynarmic::A32::SharedCode>>> stores;
        {
            const std::lock_guard lock(g_stores_mutex);
            for (const auto& [settings, store] : g_stores) {
                stores.push_back({std::get<0>(settings), store});
            }
        }
        for (const auto& [arena, store] : stores) {
            if (arena == 0) {
                continue;
            }
            const auto start = std::chrono::steady_clock::now();
            const std::uint64_t worked = Dynarmic::ThreadCpuNs();
            // The image's writer reads through the kernel, so an address where
            // nothing is mapped (any more) is an answer to it, not a crash.
            const auto made = store->UpdateImage([arena](std::uint32_t at, std::size_t) {
                return reinterpret_cast<const std::uint8_t*>(arena + at);
            });
            armbat::bench::g_image_make_ns.fetch_add(Dynarmic::ThreadCpuNs() - worked, std::memory_order_relaxed);
            using Update = Dynarmic::A32::SharedCode::ImageUpdate;
            if (made == Update::Written || made == Update::Failed) {
                ARMBAT_LOG_INFO("Armbat", "jit: code image for the next run %s in %lld ms",
                                made == Update::Written ? "made" : "could not be made,",
                                static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                                           std::chrono::steady_clock::now() - start)
                                                           .count()));
            }
        }
    }
}

// Gives `store` the saved-translations file for its settings. Called with
// g_stores_mutex held, once the game is known.
void AttachSavedCode(const JitSettings& settings, Dynarmic::A32::SharedCode& store) {
    static const int mode = [] {
        const std::string value = LogSwitch("debug.armbat.savedcode");
        const int chosen = value == "0" ? 0 : value == "verify" ? 2 : 1;
        ARMBAT_LOG_INFO("Armbat", "jit: saved translations %s",
                        chosen == 0 ? "off" : chosen == 2 ? "verify" : "on");
        return chosen;
    }();
    static const std::uint64_t build = RuntimeBuildKey();
    if (mode == 0 || g_saved_game.empty()) {
        return;
    }
    if (build == 0) {
        static std::atomic<bool> told{false};
        if (!told.exchange(true)) {
            ARMBAT_LOG_WARN("Armbat", "jit: saved translations off: this build has no build id");
        }
        return;
    }
    const auto& [fastmem_pointer, block_linking, neon_guest_fpcr, cycle_counting, code_flags] = settings;
    // Two stores that differ only in the fastmem arena would write one file.
    if (!g_saved_settings.insert({fastmem_pointer != 0, block_linking, neon_guest_fpcr, cycle_counting}).second) {
        return;
    }
    char name[64];
    std::snprintf(name, sizeof(name), "-f%dl%dn%dc%d.tb32code", fastmem_pointer != 0 ? 1 : 0,
                  block_linking ? 1 : 0, neon_guest_fpcr ? 1 : 0, cycle_counting ? 1 : 0);
    const std::string path = g_saved_directory + "/" + g_saved_game + name;
    // Most settings are in the name; the key adds the build that made the code
    // and the code flags, so a file made with others is started over.
    const std::uint64_t key = (build ^ code_flags) * 0x9e3779b97f4a7c15ull;
    if (!store.SaveTo(path, key, kSavedCap, mode == 2, CodeImages())) {
        ARMBAT_LOG_WARN("Armbat", "jit: saved translations: can't use %s", path.c_str());
        return;
    }
    const Dynarmic::TranslationStats stats = Dynarmic::GetTranslationStats();
    ARMBAT_LOG_INFO("Armbat", "jit: saved translations in %s: %llu blocks in the code image, %llu beside it, opened in %.1f ms",
                    path.c_str(), static_cast<unsigned long long>(stats.image_blocks),
                    static_cast<unsigned long long>(stats.saved_indexed), stats.saved_open_ns / 1e6);
}

// Every guest thread has its own Jits, and each Jit its own code cache. Without
// sharing, each thread translated the same library code again: a Unity game
// made most of its blocks several times over in its first minute. Jits whose
// settings make the same code share one store of translated blocks and copy a
// block in instead of translating it (dynarmic interface/A32/shared_code.h).
// The switch debug.armbat.sharedcode: "0" turns it off, "verify" copies
// nothing and compares every repeat translation with the shared one instead,
// describing the first mismatches in the log.
std::shared_ptr<Dynarmic::A32::SharedCode> SharedCodeFor(const Dynarmic::A32::UserConfig& user_config,
                                                         const A32Machine::Config& config) {
    static const int mode = [] {
        const std::string value = LogSwitch("debug.armbat.sharedcode");
        const int chosen = value == "0" ? 0 : value == "verify" ? 2 : 1;
        ARMBAT_LOG_INFO("Armbat", "jit: shared code %s",
                        chosen == 0 ? "off" : chosen == 2 ? "verify" : "on");
        return chosen;
    }();
    if (mode == 0) {
        return nullptr;
    }
    const std::lock_guard lock(g_stores_mutex);
    const JitSettings settings{user_config.fastmem_pointer.value_or(0), config.block_linking,
                               config.neon_guest_fpcr, config.cycle_counting, CodeFlags(user_config)};
    auto& store = g_stores[settings];
    if (store == nullptr) {
        store = std::make_shared<Dynarmic::A32::SharedCode>(mode == 2, [](const std::string& text) {
            LogText(LogLevel::Info, "Armbat", text);
        });
        AttachSavedCode(settings, *store);
    }
    return store;
}

// The guest as a thread sees it that translates ahead: code only, and nothing
// at an address where nothing is mapped. It reads through the kernel, as the
// guest may take a page away at any moment.
class AheadCallbacks final : public Dynarmic::A32::UserCallbacks {
public:
    using VAddr = Dynarmic::A32::VAddr;

    explicit AheadCallbacks(const std::byte* arena) : arena_(arena) {}

    // Reads anew from here on.
    void Forget() { have_ = false; }

    std::optional<std::uint32_t> MemoryReadCode(VAddr addr) override {
        const VAddr from = addr & ~static_cast<VAddr>(sizeof(bytes_) - 1);
        if (!have_ || from != from_) {
            const iovec here{bytes_, sizeof(bytes_)};
            const iovec there{const_cast<std::byte*>(arena_ + from), sizeof(bytes_)};
            have_ = ::process_vm_readv(::getpid(), &here, 1, &there, 1, 0) == sizeof(bytes_);
            from_ = from;
        }
        if (!have_) {
            return std::nullopt;
        }
        std::uint32_t value;
        std::memcpy(&value, bytes_ + (addr - from), sizeof(value));
        return ApplyGuestProbes(addr, value);
    }

    std::uint8_t MemoryRead8(VAddr) override { return 0; }
    std::uint16_t MemoryRead16(VAddr) override { return 0; }
    std::uint32_t MemoryRead32(VAddr) override { return 0; }
    std::uint64_t MemoryRead64(VAddr) override { return 0; }
    void MemoryWrite8(VAddr, std::uint8_t) override {}
    void MemoryWrite16(VAddr, std::uint16_t) override {}
    void MemoryWrite32(VAddr, std::uint32_t) override {}
    void MemoryWrite64(VAddr, std::uint64_t) override {}
    void InterpreterFallback(VAddr, std::size_t) override {}
    void CallSVC(std::uint32_t) override {}
    void ExceptionRaised(VAddr, Dynarmic::A32::Exception) override {}
    void AddTicks(std::uint64_t) override {}
    std::uint64_t GetTicksRemaining() override { return 0; }

private:
    const std::byte* const arena_;
    alignas(4) std::byte bytes_[256];  // never over the edge of a page
    VAddr from_ = 0;
    bool have_ = false;
};

// Starts the threads that translate ahead of the guest's (dynarmic
// Jit::TranslateAhead), once for each store of shared blocks. They sleep while
// the guest meets no new code, and with a code image until a thousand blocks
// were new (SharedCode::Impl::WorthAhead). In a first start they make two thirds of the
// blocks that a guest thread would have stopped for. Nothing that goes wrong
// here is worth the game: it runs without them. They live until the process
// ends, so they hold nothing that a machine owns.
void StartAhead(const Dynarmic::A32::UserConfig& user_config) {
    // The x64 backend has no shared blocks.
#if defined(__aarch64__)
    static const int threads = [] {
        // An empty switch file reads as "1": on, as without the file.
        const std::string value = LogSwitch("debug.armbat.ahead");
        const unsigned cores = std::thread::hardware_concurrency();
        const int chosen = !value.empty() && value != "1" ? std::clamp(std::atoi(value.c_str()), 0, 4)
                           : cores >= 6                   ? 2
                           : cores >= 4                   ? 1
                                                          : 0;
        ARMBAT_LOG_INFO("Armbat", "jit: %d threads translate ahead", chosen);
        return chosen;
    }();
    if (threads == 0 || user_config.shared_code == nullptr || !user_config.fastmem_pointer) {
        return;
    }
    {
        static auto& started = *new std::set<const Dynarmic::A32::SharedCode*>;  // under g_stores_mutex
        const std::lock_guard lock(g_stores_mutex);
        if (!started.insert(user_config.shared_code.get()).second) {
            return;
        }
    }
    for (int i = 0; i < threads; ++i) {
        auto translate = [config = user_config]() mutable {
            ::pthread_setname_np(::pthread_self(), "tb32-ahead");
            // The guest's own threads come first.
            ::setpriority(PRIO_PROCESS, static_cast<id_t>(::gettid()), 10);
            AheadCallbacks callbacks(reinterpret_cast<const std::byte*>(*config.fastmem_pointer));
            std::uint32_t tls = 0;
            const auto cp15 = std::make_shared<Cp15>(&tls);
            config.callbacks = &callbacks;
            // The first machine's, which may be gone by now. No code runs here.
            config.global_monitor = nullptr;
            config.coprocessors[15] = cp15;
            config.coprocessor_words = cp15->Words();
            config.code_cache_size = 4 * 1024 * 1024;
            Dynarmic::A32::Jit jit(config);
            while (jit.TranslateAhead()) {
                callbacks.Forget();
            }
        };
        try {
            std::thread([translate]() mutable {
                try {
                    translate();
                } catch (...) {
                    ARMBAT_LOG_WARN("Armbat", "jit: a thread that translates ahead ended");
                }
            }).detach();
        } catch (const std::system_error&) {
            ARMBAT_LOG_WARN("Armbat", "jit: no thread to translate ahead");
            return;
        }
    }
#else
    static_cast<void>(user_config);
#endif
}

}  // namespace

struct A32Machine::Impl {
    // dynarmic drops its whole translation cache when less than a megabyte is
    // left, and re-translates everything the guest touches afterwards. A game
    // with tens of megabytes of armv7 code compiles into a cache this size many
    // times over, so a small cache turns into a permanent recompile loop: the
    // frame rate falls, the world takes longer to load, and the CPU is busy
    // translating code it had already translated a second earlier. This is the
    // largest cache dynarmic supports, and the pages behind it are only
    // committed as translation reaches them.
    static constexpr std::size_t kMainCodeCache = 128 * 1024 * 1024;
    static constexpr std::size_t kNestedCodeCache = 16 * 1024 * 1024;

    Impl(GuestArena& arena, const Config& settings)
        : arena(arena), config(settings) {
        if (config.exclusive_monitor == nullptr) {
            config.exclusive_monitor =
                std::make_shared<Dynarmic::ExclusiveMonitor>(Config::kProcessorLimit);
        }
        PushJit(AddJit(kMainCodeCache));
        // jits.front() is never replaced, so another thread may halt it without
        // walking the vector that nested calls grow.
        base_jit = jits.front().get();
    }

    // A Jit cannot be re-entered (dynarmic asserts on it), so a guest call made
    // from inside an SVC handler runs on its own Jit with its own register file.
    // The stack mirrors the nesting depth; nothing is copied between them except
    // the result and the thread-local state, which lives outside the register
    // file anyway.
    Dynarmic::A32::Jit* AddJit(std::size_t code_cache_size) {
        auto callbacks = std::make_unique<Callbacks>(arena, tick_budget);

        Dynarmic::A32::UserConfig user_config{};
        user_config.callbacks = callbacks.get();
        user_config.global_monitor = config.exclusive_monitor.get();
        user_config.processor_id = config.processor_id;
        user_config.arch_version = Dynarmic::A32::ArchVersion::v7;
        user_config.enable_cycle_counting = config.cycle_counting;
        user_config.always_little_endian = true;
        user_config.code_cache_size = code_cache_size;
        // A memory access the arena cannot serve has to end the block where it
        // happened. Without the emitted check the block runs to its terminal
        // with an invented zero, and the fault lands in the guest's lap at the
        // end of the block: an address it cannot explain and a pc that is not
        // the one that faulted. The check costs three host instructions on the
        // path that already made a host call, and only there.
        user_config.check_halt_on_memory_access = true;
        if (config.fastmem && arena.Ok()) {
            user_config.fastmem_pointer = reinterpret_cast<std::uintptr_t>(arena.Base());
        }
        if (!config.block_linking) {
            user_config.optimizations &= ~Dynarmic::OptimizationFlag::BlockLinking;
        }
        if (config.neon_guest_fpcr) {
            // See A32Machine::Config::neon_guest_fpcr. An unsafe flag only
            // counts when unsafe optimizations are on, and this is the only one
            // set, so turning them on enables nothing else.
            user_config.unsafe_optimizations = true;
            user_config.optimizations |= Dynarmic::OptimizationFlag::Unsafe_IgnoreStandardFPCRValue;
        }
        // cp15 must be installed before the Jit is built: the coprocessor table is
        // read when blocks are compiled, and `mrc p15` appears in ordinary code.
        const auto cp15 = std::make_shared<Cp15>(&tls_base);
        user_config.coprocessors[15] = cp15;
        user_config.coprocessor_words = cp15->Words();
        // debug.armbat.jitoff: hex mask of dynarmic's arm64 code-quality switches
        // to leave out (HostFlags 0x40 to PinSingles 0x4000), 0 or unset for none.
        // 0x4000 falls back to PinLowVectors: an int to float loop then takes 3.8
        // times as long and float adds 3.5 times (Neoverse N2).
        static const std::uint32_t jit_off = [] {
            const std::string mask = LogSwitch("debug.armbat.jitoff");
            return static_cast<std::uint32_t>(std::strtoul(mask.c_str(), nullptr, 16)) & 0x7FC0u;
        }();
        user_config.optimizations &= ~static_cast<Dynarmic::OptimizationFlag>(jit_off);
        user_config.shared_code = SharedCodeFor(user_config, config);
        StartAhead(user_config);
        auto jit = std::make_unique<Dynarmic::A32::Jit>(user_config);
        jit->SetCpsr(kUserModeCpsr);
        callbacks->Attach(jit.get());
        callbacks->svc_handlers = &svc_handlers;
        callbacks->machine = owner;
        callback_set.push_back(std::move(callbacks));
        // A flush on another thread walks this list, so it grows under the same
        // lock that a flush holds. A Jit added after a flush cannot be stale:
        // its cache is empty.
        const std::lock_guard lock(g_machines_mutex);
        jits.push_back(std::move(jit));
        return jits.back().get();
    }

    Dynarmic::A32::Jit& Current() { return *stack.back(); }

    // `stack` is the owner thread's alone. Other threads (the watchdog's
    // SampleNow and Reg, a hang report) read the top through `top_jit`: a
    // push_back that reallocates frees the buffer they would read.
    void PushJit(Dynarmic::A32::Jit* jit) {
        stack.push_back(jit);
        top_depth.store(stack.size(), std::memory_order_relaxed);
        top_jit.store(jit, std::memory_order_release);
    }
    void PopJit() {
        stack.pop_back();
        top_depth.store(stack.size(), std::memory_order_relaxed);
        top_jit.store(stack.back(), std::memory_order_release);
    }

    // Runs guest code at `entry` with the given AAPCS arguments. `lr` is the
    // address the callee returns to: either the SVC sentinel (blob routines that
    // end with SVC themselves) or the return trap (real library functions).
    std::uint32_t Invoke(Dynarmic::A32::Jit& target, std::uint32_t lr, std::uint32_t entry,
                         const std::vector<std::uint32_t>& args,
                         std::uint32_t stack_pointer) {
        if (target.IsExecuting()) {
            ARMBAT_LOG_ERROR("Armbat",
                                "run: jit already executing jit=%p tid=%d owner=%u depth=%zu "
                                "front=%p",
                                static_cast<void*>(&target), ::gettid(), running_tid.load(),
                                stack.size(), static_cast<void*>(stack.front()));
        }
        // A callback made from an open library call: its frames go below the
        // call's sp, where a proxy's handler frame may be.
        LendScope lend_scope(this);
        GateScope gate_scope(this);
        RunningMachine running(owner, &running_tid);
        auto& regs = target.Regs();
        regs.fill(0);
        regs[13] = stack_pointer;
        fault.pending = false;
        trap.pending = false;

        // Arguments past the fourth go on the stack, at the callee's sp and
        // up: the area is reserved below `stack_pointer`, which is the bottom
        // of whatever frame is live there (a nested call's caller).
        std::uint32_t sp = stack_pointer;
        if (args.size() > 4) {
            sp = (stack_pointer - static_cast<std::uint32_t>(4 * (args.size() - 4))) & ~7u;
            regs[13] = sp;
        }
        std::size_t index = 0;
        for (std::uint32_t arg : args) {
            if (index < 4) {
                regs[index] = arg;
            } else {
                const std::uint32_t slot = sp + static_cast<std::uint32_t>(4 * (index - 4));
                if (arena.IsMapped(slot, 4)) {
                    std::memcpy(arena.Ptr(slot), &arg, sizeof(arg));
                } else {
                    ARMBAT_LOG_ERROR("Armbat", "call: stack argument %zu at 0x%08x is not mapped",
                                     index, slot);
                }
            }
            ++index;
        }
        // A function pointer with bit 0 set means Thumb: the JIT selects the
        // decoder from CPSR.T, not from the address, so both have to be set up.
        const bool thumb = (entry & 1u) != 0;
        regs[14] = lr;
        regs[15] = entry & ~1u;
        target.SetCpsr(kUserModeCpsr | (thumb ? kThumbBit : 0u));
        return RunJit(target);
    }

    // A run is sliced. dynarmic re-reads the halt flag -- and therefore the
    // watchdog's stop request -- only where a block hands control back to it,
    // and a guest loop of linked blocks never does. A finite tick budget forces
    // that hand-back once per slice, which costs one return per few tens of
    // milliseconds of guest time and keeps Stop(), hang samples and cache
    // flushes as responsive as they were without linking.
    static constexpr std::uint64_t kSliceTicks = 20'000'000;

    // The first access of a run that the arena could not serve.
    struct Fault {
        std::uint32_t address = 0;
        std::uint32_t size = 0;
        bool write = false;
        bool past_file = false;  // SIGBUS, not SIGSEGV
        bool pending = false;
    };

    // An instruction the CPU rejected (see ExceptionRaised).
    struct Trap {
        std::uint32_t pc = 0;
        int signal = 0;
        int code = 0;
        std::string report;
        bool pending = false;
    };

    static std::string DescribeFault(const Fault& failed) {
        char address[16];
        std::snprintf(address, sizeof(address), "0x%08x", failed.address);
        return std::string(failed.write ? "write of " : "read of ") +
               std::to_string(failed.size) + (failed.write ? " bytes to " : " bytes from ") +
               (failed.past_file ? "a shared file mapping past the end of its file (SIGBUS), guest address "
                                 : "unmapped guest address ") +
               address;
    }

    // The JIT's run loop: CacheInvalidation is a normal exit path, not a failure.
    std::uint32_t RunJit(Dynarmic::A32::Jit& target) {
        LendScope lend_scope(this);
        GateScope gate_scope(this);
        RunningMachine running(owner, &running_tid);
        // A run that keeps faulting without making progress is a handler that
        // resumes somewhere that faults again; the report is worth more than
        // the answer it would eventually give.
        int delivered = 0;
        for (;;) {
            for (auto& callbacks : callback_set) {
                callbacks->SetTickBudget(kSliceTicks);
            }
            halt_reason = target.Run();
            if ((static_cast<std::uint32_t>(halt_reason) &
                 static_cast<std::uint32_t>(HaltReason::MemoryAbort)) != 0) {
                // dynarmic leaves r15 past a rejected instruction; the signal
                // context and a retry both need it on the instruction itself.
                if (trap.pending) {
                    target.Regs()[15] = trap.pc;
                }
                // A guest access the arena could not serve. On the device the
                // access raises SIGSEGV and the guest's own handler decides
                // what happens: Mono turns a near-null read into a
                // NullReferenceException and rewrites the context so the
                // thread resumes at its thrower. Only when there is no handler,
                // or the handler leaves the context alone, is the fault fatal
                // to the run -- which is what a device does as well.
                //
                // The run stopped on the faulting instruction and not at the
                // end of its block, so the context the handler is given is the
                // one the guest would have seen.
                // A handler left by longjmp is only noticed at an SVC whose sp is
                // off the handler's stack, and the code it jumped back to may
                // fault first: a loop that faults in the very frame the signal
                // interrupted (sigsetjmp; *NULL = 1) runs every SVC below that
                // frame, where the handler's frame was. Delivering there would
                // nest one host frame per fault until the cap stops the run
                // (t32hard segv_null_longjmp died silently after 8). A fault
                // whose sp is off the handler's stack ends this level as
                // abandoned instead; the level below takes the same fault again.
                if (!contexts.empty() && &target == stack.back() &&
                    contexts.back().depth + 1 == stack.size()) {
                    ContextRun& run = contexts.back();
                    const std::uint32_t sp = target.Regs()[13];
                    if (!run.returned && (sp < run.stack_low || sp >= run.stack_high)) {
                        run.abandoned = true;
                        fault.pending = false;
                        trap.pending = false;
                        break;
                    }
                }
                if (trap.pending) {
                    const Trap taken = trap;
                    trap.pending = false;
                    if (owner != nullptr && delivered < 4096 &&
                        DeliverGuestTrap(*owner, taken.signal, taken.code, taken.pc)) {
                        ++delivered;
                        continue;
                    }
                    CallbacksOf(target)->NoteError(taken.report);
                    break;
                }
                if (owner != nullptr && fault.pending && delivered < 4096 &&
                    DeliverGuestFault(*owner, fault.address, fault.write, fault.past_file)) {
                    fault.pending = false;
                    ++delivered;
                    continue;
                }
                const Fault failed = fault;
                fault.pending = false;
                // Report through the callbacks of the Jit that faulted: the pc
                // and the register file in the report are that run's.
                CallbacksOf(target)->NoteError(DescribeFault(failed));
                break;
            }
            // UserDefined1 ends the run (the return trap, Stop(), a handler's
            // sigreturn, a failure). A safe point asked for in the same slice
            // by another thread does not resume it: running on would execute
            // whatever follows the svc that ended it. After bionic's __restore
            // that is __restore_rt, an rt_sigreturn on a plain frame, which
            // reads the context 128 bytes off and resumes at pc 0 with every
            // register zero (SF3 and Stack Ball, after a GC restart signal).
            // The signal stays pending, and the request is set again (Run
            // took every flag): this level's next run starts with the safe
            // point, and a nested level that ended leaves it to the level below,
            // which RequestSignal halted as well.
            const bool ended = (static_cast<std::uint32_t>(halt_reason) &
                                static_cast<std::uint32_t>(HaltReason::UserDefined1)) != 0;
            if (!ended && (static_cast<std::uint32_t>(halt_reason) &
                           static_cast<std::uint32_t>(HaltReason::UserDefined2)) != 0) {
                // Another thread asked this machine to stop so it could run a
                // signal handler here. That is a safe point, not the end of the
                // run: deliver and continue with the same register file.
                target.ClearHalt(HaltReason::UserDefined2);
                if (owner != nullptr) {
                    owner->RunSafePoint();
                }
                continue;
            }
            if (ended && (static_cast<std::uint32_t>(halt_reason) &
                          static_cast<std::uint32_t>(HaltReason::UserDefined2)) != 0) {
                target.HaltExecution(HaltReason::UserDefined2);
            }
            // Run() cleared this reason together with the ranges it stood for.
            // Never clear it here: another thread may have asked for the next
            // flush since, and without the reason that one is not seen.
            if (halt_reason == HaltReason::CacheInvalidation) {
                continue;
            }
            if (static_cast<std::uint32_t>(halt_reason) != 0) {
                break;
            }
            // The slice ran out with nothing to report: the guest simply has
            // more work, so it gets another slice.
        }
        return target.Regs()[0];
    }

    Callbacks* CallbacksOf(const Dynarmic::A32::Jit& target) {
        for (std::size_t index = 0; index < jits.size(); ++index) {
            if (jits[index].get() == &target) {
                return callback_set[index].get();
            }
        }
        return callback_set.front().get();
    }

    GuestArena& arena;
    Config config;
    A32Machine* owner = nullptr;
    // The base JIT, for halting this machine from another thread.
    Dynarmic::A32::Jit* base_jit = nullptr;
    // Signals queued by other threads, one bit per signal number, and the
    // ones this thread blocks. Only the owning thread writes the blocked set;
    // senders read it to decide whether a wakeup would only cause an EINTR.
    std::atomic<std::uint64_t> pending_signals{0};
    std::atomic<std::uint64_t> blocked_signals{0};
    std::array<std::atomic<std::uint32_t>, 64> signal_origins{};
    // Orders senders and the taker; the atomics above are for readers.
    std::mutex signal_mutex;
    std::array<std::deque<std::uint32_t>, 33> realtime_again;  // origins, 32 to 64
    std::uint32_t taken_origin = 0;

    // Takes `signal` off the pending set; signal_mutex is held.
    void Take(std::uint32_t signal) {
        taken_origin = signal_origins[signal - 1].load(std::memory_order_relaxed);
        if (signal >= 32 && !realtime_again[signal - 32].empty()) {
            auto& again = realtime_again[signal - 32];
            signal_origins[signal - 1].store(again.front(), std::memory_order_relaxed);
            again.pop_front();
            return;  // the next one waits now
        }
        pending_signals.fetch_and(~(1ull << (signal - 1)), std::memory_order_acq_rel);
    }
    std::atomic<std::uint64_t> pending_since{0};
    // Bumped by RequestSignal and waited on by rt_sigsuspend, so a thread that
    // suspends on a signal is resumed by the sender rather than by a timeout.
    std::atomic<std::uint32_t> signal_ticket{0};
    // The syscall a deliverable signal is waiting behind; owning thread only.
    A32Machine::InterruptedSyscall interrupted;
    bool interrupted_valid = false;
    // Signal handlers running on this thread, innermost last. `depth` is the
    // index in `stack` of the handler's Jit.
    struct ContextRun {
        std::size_t depth = 0;
        std::uint32_t stack_low = 0;
        std::uint32_t stack_high = 0;
        bool returned = false;
        bool abandoned = false;
    };
    std::vector<ContextRun> contexts;
    A32Machine::AltStack alt_stack;
    A32Machine::SafePointHandler safe_point_handler;
    // Thread currently running this machine, so a machine that is busy can be
    // attributed instead of guessed at.
    std::atomic<std::uint32_t> running_tid{0};
    // The entry gate (see A32Machine::EnableEntryGate). Only the outermost
    // run of the owning thread passes it; nested runs and a proxy's runs are
    // already inside.
    static constexpr std::uint32_t kGateIdle = 0;
    static constexpr std::uint32_t kGateRunning = 1;
    static constexpr std::uint32_t kGateHeld = 2;
    static constexpr std::uint32_t kGateHeldAgain = 3;
    static constexpr std::uint32_t kGateClosed = 4;
    std::atomic<std::uint32_t> gate{kGateIdle};
    bool gated = false;
    A32Machine::SafePointHandler idle_signal_handler;

    bool EnterGate() {
        if (!gated || t_current_machine == owner || t_gate_holder == owner) {
            return false;
        }
        for (;;) {
            std::uint32_t state = kGateIdle;
            if (gate.compare_exchange_weak(state, kGateRunning)) {
                return true;
            }
            if (state == kGateRunning || state == kGateClosed) {
                return false;  // not this thread's gate to pass
            }
            if (state != kGateIdle) {
                WaitFutex(gate, state);  // a proxy is taking this thread's signals
            }
        }
    }

    void LeaveGate() {
        gate.store(kGateIdle);
        WakeFutex(gate);
        // A signal that came in after the last safe point would wait for the
        // next call into guest code, which may never come.
        if (idle_signal_handler && owner->SignalDeliverable()) {
            idle_signal_handler(*owner);
        }
    }

    struct GateScope {
        Impl* impl;
        bool entered;
        explicit GateScope(Impl* target) : impl(target), entered(target->EnterGate()) {}
        ~GateScope() {
            if (entered) {
                impl->LeaveGate();
            }
        }
        GateScope(const GateScope&) = delete;
        GateScope& operator=(const GateScope&) = delete;
    };

    // A library call lent to a proxy (see A32Machine::HostCallLendable).
    // Closed: the owner runs guest code or no library call is open. Open: one
    // is, and a proxy may take it. Taken: a proxy runs the thread's signals on
    // `stand_in`, and the owner waits before it runs guest code again.
    static constexpr std::uint32_t kLendClosed = 0;
    static constexpr std::uint32_t kLendOpen = 1;
    static constexpr std::uint32_t kLendTaken = 2;
    std::atomic<std::uint32_t> lend{kLendClosed};
    // The register file each open library call was made with, innermost last.
    // The owner changes it only while the call is closed, and a proxy reads
    // the last one only while it has the call taken.
    struct LendFrame {
        std::array<std::uint32_t, 16> regs{};
        std::uint32_t cpsr = 0;
        std::uint32_t fpscr = 0;
        std::array<std::uint32_t, 16> saved{};  // d8-d15: all a call keeps of the ext registers
    };
    std::vector<LendFrame> lend_frames;
    std::unique_ptr<A32Machine> stand_in;
    // Guards `lent_to`, which senders read to forward a signal to the stand-in.
    std::mutex lend_mutex;
    A32Machine* lent_to = nullptr;

    // The owner takes a lent call back before guest code runs on this machine
    // again: at the call's end, and when the call runs guest code itself (a
    // callback, a nested call), whose frames go where the stand-in's handler
    // frame is. True when it was open and is closed now.
    bool ReclaimLend() {
        std::uint32_t state = lend.load(std::memory_order_acquire);
        for (;;) {
            if (state == kLendClosed) {
                return false;
            }
            if (state == kLendOpen) {
                if (lend.compare_exchange_weak(state, kLendClosed, std::memory_order_acq_rel)) {
                    return true;
                }
                continue;
            }
            WaitFutex(lend, state);  // a proxy is taking this thread's signals
            state = lend.load(std::memory_order_acquire);
        }
    }

    // A guest run inside an open library call: the call is closed for the
    // run and open again after it.
    struct LendScope {
        Impl* impl;
        bool reopen;
        explicit LendScope(Impl* target) : impl(target), reopen(target->ReclaimLend()) {}
        ~LendScope() {
            if (reopen) {
                impl->lend.store(kLendOpen, std::memory_order_release);
            }
        }
        LendScope(const LendScope&) = delete;
        LendScope& operator=(const LendScope&) = delete;
    };

    std::atomic<const char*> hle_call{nullptr};
    // ptrace-style stop (see RequestTraceStop). `host_calls` counts the host
    // calls this thread is inside (they nest through guest callbacks); the
    // flags and the condition variable are shared with the tracer.
    std::atomic<std::uint32_t> host_calls{0};
    std::atomic<bool> trace_stop{false};
    std::atomic<bool> trace_parked{false};
    std::mutex trace_mutex;
    std::condition_variable trace_cv;
    std::atomic<std::uint32_t> last_syscall{0};
    std::atomic<std::uint64_t> syscall_count{0};
    std::uint64_t tick_budget = 1ull << 60;
    std::uint32_t sp = 0;
    std::uint32_t tls_base = 0;
    std::uint32_t return_trap = 0;
    Fault fault;
    Trap trap;
    std::vector<A32Machine::SvcHandler> svc_handlers;
    std::vector<std::unique_ptr<Callbacks>> callback_set;
    std::vector<std::unique_ptr<Dynarmic::A32::Jit>> jits;
    std::vector<Dynarmic::A32::Jit*> stack;  // owner thread only; see PushJit
    std::atomic<Dynarmic::A32::Jit*> top_jit{nullptr};
    std::atomic<std::size_t> top_depth{0};
    HaltReason halt_reason{};
};

A32Machine::A32Machine(GuestArena& arena) : A32Machine(arena, Config{}) {}

A32Machine::A32Machine(GuestArena& arena, Config config)
    : impl_(std::make_unique<Impl>(arena, config)) {
    impl_->owner = this;
    for (auto& callbacks : impl_->callback_set) {
        callbacks->machine = this;
    }
    armbat::bench::StartBenchStats();
    const std::lock_guard lock(g_machines_mutex);
    g_machines.push_back(this);
    armbat::bench::g_machines_live.store(g_machines.size(), std::memory_order_relaxed);
}

A32Machine::~A32Machine() {
    {
        const std::lock_guard lock(g_machines_mutex);
        g_machines.erase(std::remove(g_machines.begin(), g_machines.end(), this),
                         g_machines.end());
        armbat::bench::g_machines_live.store(g_machines.size(), std::memory_order_relaxed);
    }
}

bool A32Machine::LoadCode(std::uint32_t addr, const void* data, std::size_t len) {
    if (!impl_->arena.IsMapped(addr, len)) {
        return false;
    }
    std::memcpy(impl_->arena.Ptr(addr), data, len);
    InvalidateCacheRange(addr, len);
    return true;
}

void A32Machine::SetSp(std::uint32_t sp) {
    impl_->sp = sp;
    impl_->base_jit->Regs()[13] = sp;
}

std::uint32_t A32Machine::Sp() const { return impl_->sp; }

std::uint32_t A32Machine::Call(std::uint32_t entry, std::initializer_list<std::uint32_t> args) {
    // base_jit, not stack.front(): the entry gate is only taken in Invoke, and
    // a proxy that still holds it may be growing `stack` for a handler.
    return impl_->Invoke(*impl_->base_jit, kSentinelLr, entry,
                         std::vector<std::uint32_t>(args), impl_->sp);
}

void A32Machine::SetReturnTrap(std::uint32_t addr) {
    impl_->return_trap = addr;
}

void A32Machine::Stop() {
    // top_jit, not Current(): the HLE pthread teardown stops other threads'
    // machines.
    impl_->top_jit.load(std::memory_order_acquire)->HaltExecution(HaltReason::UserDefined1);
}

void A32Machine::AddSvcHandler(SvcHandler handler) {
    impl_->svc_handlers.push_back(std::move(handler));
}

void A32Machine::CopySvcHandlersFrom(const A32Machine& other) {
    impl_->svc_handlers = other.impl_->svc_handlers;
}

std::uint32_t A32Machine::CallFunction(std::uint32_t entry,
                                      const std::vector<std::uint32_t>& args) {
    if (impl_->return_trap == 0) {
        impl_->callback_set.front()->NoteError("return trap is not configured");
        return 0;
    }
    return impl_->Invoke(*impl_->base_jit, impl_->return_trap, entry, args, impl_->sp);  // as in Call
}

std::uint32_t A32Machine::CallFunction(std::uint32_t entry,
                                      std::initializer_list<std::uint32_t> args) {
    return CallFunction(entry, std::vector<std::uint32_t>(args));
}

std::uint32_t A32Machine::CallNested(std::uint32_t entry,
                                     std::initializer_list<std::uint32_t> args) {
    if (impl_->return_trap == 0) {
        impl_->callback_set.front()->NoteError("return trap is not configured");
        return 0;
    }

    // The outer run is suspended on the host stack, so the nested call needs its
    // own Jit: dynarmic refuses to re-enter one.
    const std::size_t depth = impl_->stack.size();
    if (impl_->jits.size() <= depth) {
        impl_->AddJit(Impl::kNestedCodeCache);
    }
    Dynarmic::A32::Jit& outer = impl_->Current();
    Dynarmic::A32::Jit& nested = *impl_->jits[depth];
    nested.Regs() = outer.Regs();
    nested.SetCpsr(outer.Cpsr());
    nested.SetFpscr(outer.Fpscr());  // the rounding mode is the thread's

    // Start below the outer frame: the stack grows down, so reusing the base
    // pointer would overwrite the caller's locals.
    const std::uint32_t nested_sp = (nested.Regs()[13] - 64u) & ~7u;
    impl_->PushJit(&nested);
    const std::uint32_t result =
        impl_->Invoke(nested, impl_->return_trap, entry, std::vector<std::uint32_t>(args),
                      nested_sp);
    impl_->PopJit();

    nested.ClearHalt(HaltReason::UserDefined1);
    outer.Regs()[0] = result;
    outer.Regs()[1] = nested.Regs()[1];  // 64-bit results live in r0:r1
    outer.SetFpscr(nested.Fpscr());
    return result;
}

bool A32Machine::Executing() const {
    // Any run of this machine on this thread, not only one whose outermost Jit
    // is inside Run(): between slices, and in a signal handler RunGuestContext
    // started there, the outer levels are suspended with live registers and a
    // live stack, and a CallFunction would reuse both.
    return t_current_machine == this;
}

bool A32Machine::Busy() const {
    // base_jit, not stack.front(): another thread asks, and the vector may be
    // reallocating.
    return impl_->base_jit->IsExecuting();
}

std::uint32_t A32Machine::BusyThread() const {
    return impl_->running_tid.load();
}

std::uint32_t A32Machine::ProcessorId() const {
    return impl_->config.processor_id;
}

void A32Machine::SetHleCall(const char* name) { impl_->hle_call.store(name); }

const char* A32Machine::HleCallName() const { return impl_->hle_call.load(); }

void A32Machine::NoteMemoryFault(std::uint32_t address, std::uint32_t size, bool write, bool past_file) {
    if (impl_->fault.pending) {
        return;  // the first fault of a run is the one that explains it
    }
    impl_->fault.address = address;
    impl_->fault.size = size;
    impl_->fault.write = write;
    impl_->fault.past_file = past_file;
    impl_->fault.pending = true;
}

bool A32Machine::HasMemoryFault() const { return impl_->fault.pending; }

std::uint32_t A32Machine::MemoryFaultAddress() const { return impl_->fault.address; }

void A32Machine::ClearMemoryFault() { impl_->fault.pending = false; }

void A32Machine::NoteInstructionTrap(std::uint32_t pc, int signal, int code, std::string report) {
    impl_->trap.pc = pc;
    impl_->trap.signal = signal;
    impl_->trap.code = code;
    impl_->trap.report = std::move(report);
    impl_->trap.pending = true;
}

std::uint32_t A32Machine::Cpsr() const { return impl_->Current().Cpsr(); }

void A32Machine::SetCpsr(std::uint32_t value) { impl_->Current().SetCpsr(value); }

A32Machine* CurrentGuestMachine() { return t_current_machine; }

void SaveTranslations(const std::string& directory, const std::string& game) {
    if (game.empty() || game.find('/') != std::string::npos) {
        return;
    }
    ::mkdir(directory.c_str(), 0700);
    const std::lock_guard lock(g_stores_mutex);
    if (!g_saved_game.empty()) {
        return;
    }
    TrimSavedTranslations(directory, game);
    g_saved_directory = directory;
    g_saved_game = game;
    for (const auto& [settings, store] : g_stores) {
        AttachSavedCode(settings, *store);
    }
    if (CodeImages()) {
        std::thread(KeepImages).detach();
    }
}

void FinishTranslations() {
    const std::lock_guard lock(g_stores_mutex);
    for (const auto& [settings, store] : g_stores) {
        store->Finish();
    }
}

void ForgetCodeImage(std::uint32_t address, std::size_t length) {
    const std::lock_guard lock(g_stores_mutex);
    for (const auto& [settings, store] : g_stores) {
        store->ForgetImage(address, length);
    }
}

std::uint32_t A32Machine::CallNested(std::uint32_t entry,
                                     const std::vector<std::uint32_t>& args) {
    if (impl_->return_trap == 0) {
        impl_->callback_set.front()->NoteError("return trap is not configured");
        return 0;
    }
    const std::size_t depth = impl_->stack.size();
    if (impl_->jits.size() <= depth) {
        impl_->AddJit(Impl::kNestedCodeCache);
    }
    Dynarmic::A32::Jit& outer = impl_->Current();
    Dynarmic::A32::Jit& nested = *impl_->jits[depth];
    nested.Regs() = outer.Regs();
    nested.SetCpsr(outer.Cpsr());
    nested.SetFpscr(outer.Fpscr());  // the rounding mode is the thread's

    const std::uint32_t nested_sp = (nested.Regs()[13] - 64u) & ~7u;
    impl_->PushJit(&nested);
    const std::uint32_t result = impl_->Invoke(nested, impl_->return_trap, entry, args, nested_sp);
    impl_->PopJit();

    nested.ClearHalt(HaltReason::UserDefined1);
    outer.Regs()[0] = result;
    outer.Regs()[1] = nested.Regs()[1];  // 64-bit results live in r0:r1
    outer.SetFpscr(nested.Fpscr());
    return result;
}

bool A32Machine::Thumb() const {
    return (impl_->Current().Cpsr() & kThumbBit) != 0;
}

A32Machine::GuestContext A32Machine::SaveContext() const {
    Dynarmic::A32::Jit& jit = impl_->Current();
    GuestContext context;
    context.regs = jit.Regs();
    context.cpsr = jit.Cpsr();
    context.ext = jit.ExtRegs();
    context.fpscr = jit.Fpscr();
    return context;
}

void A32Machine::RestoreContext(const GuestContext& context) {
    Dynarmic::A32::Jit& jit = impl_->Current();
    jit.Regs() = context.regs;
    jit.SetCpsr(context.cpsr);
    jit.ExtRegs() = context.ext;
    jit.SetFpscr(context.fpscr);
}

A32Machine::ContextEnd A32Machine::RunGuestContext(GuestContext& context,
                                                   std::uint32_t stack_low,
                                                   std::uint32_t stack_high) {
    const std::size_t depth = impl_->stack.size();
    if (impl_->jits.size() <= depth) {
        impl_->AddJit(Impl::kNestedCodeCache);
    }
    Dynarmic::A32::Jit& nested = *impl_->jits[depth];
    nested.Regs() = context.regs;
    nested.SetCpsr(context.cpsr);
    nested.ExtRegs() = context.ext;
    nested.SetFpscr(context.fpscr);
    nested.ClearExclusiveState();
    // A halt left on this level by an earlier RequestSignal is harmless (RunJit
    // treats it as a safe point), but one from an earlier Stop() is not.
    nested.ClearHalt(HaltReason::UserDefined1);

    impl_->contexts.push_back(Impl::ContextRun{depth, stack_low, stack_high});
    impl_->PushJit(&nested);
    impl_->fault.pending = false;
    impl_->trap.pending = false;
    impl_->RunJit(nested);
    impl_->PopJit();
    const Impl::ContextRun run = impl_->contexts.back();
    impl_->contexts.pop_back();

    nested.ClearHalt(HaltReason::UserDefined1);
    nested.ClearHalt(HaltReason::UserDefined2);
    context.regs = nested.Regs();
    context.cpsr = nested.Cpsr();
    context.ext = nested.ExtRegs();
    context.fpscr = nested.Fpscr();
    if (run.abandoned) {
        return ContextEnd::kAbandoned;
    }
    return run.returned ? ContextEnd::kReturned : ContextEnd::kStopped;
}

bool A32Machine::EndGuestContext() {
    if (impl_->contexts.empty() || impl_->contexts.back().depth + 1 != impl_->stack.size()) {
        return false;
    }
    impl_->contexts.back().returned = true;
    impl_->Current().HaltExecution(HaltReason::UserDefined1);
    return true;
}

void A32Machine::Redispatch() {
    impl_->Current().HaltExecution(HaltReason::UserDefined2);
}

void A32Machine::ClearExclusiveState() {
    impl_->Current().ClearExclusiveState();
}

void A32Machine::RequestSignal(std::uint32_t signal, std::uint32_t origin) {
    if (signal == 0 || signal > 64) {
        return;
    }
    const std::uint64_t bit = 1ull << (signal - 1);
    {
        const std::lock_guard lock(impl_->signal_mutex);
        const bool waits = (impl_->pending_signals.load(std::memory_order_relaxed) & bit) != 0;
        if (waits && signal >= 32 && (origin & kSignalFromTimer) == 0) {
            impl_->realtime_again[signal - 32].push_back(origin);
        } else {
            impl_->signal_origins[signal - 1].store(origin, std::memory_order_relaxed);
            impl_->pending_signals.fetch_or(bit, std::memory_order_release);
        }
    }
    if ((impl_->blocked_signals.load(std::memory_order_acquire) & bit) == 0) {
        std::uint64_t expected = 0;
        impl_->pending_since.compare_exchange_strong(expected, SteadyNanos(),
                                                     std::memory_order_relaxed);
    }
    // A collector suspends a thread, and the thread may be sitting in
    // rt_sigsuspend waiting to be resumed. Bumping the ticket before the host
    // signal is sent is what makes that wait return: the hook below wakes the
    // futex it sleeps on, and the signal is delivered at its next safe point.
    impl_->signal_ticket.fetch_add(1, std::memory_order_release);
    ::syscall(SYS_futex, &impl_->signal_ticket, FUTEX_WAKE, INT_MAX, nullptr, nullptr, 0);
    // The halt flag is atomic inside dynarmic; it is read where a block hands
    // control back to the dispatcher, which is a safe point. Every level is
    // halted: a thread running guest code that a host call called back (a
    // nested Jit) would otherwise not notice the signal until it returned, and
    // a collector waits for every thread's acknowledgement. A level that is not
    // running keeps the flag until its next run, which then starts with a safe
    // point and nothing else.
    const std::lock_guard lock(g_machines_mutex);
    for (auto& jit : impl_->jits) {
        jit->HaltExecution(HaltReason::UserDefined2);
    }
}

std::uint32_t A32Machine::SignalOrigin(std::uint32_t signal) const {
    if (signal == 0 || signal > 64) {
        return 0;
    }
    return impl_->signal_origins[signal - 1].load(std::memory_order_relaxed);
}

std::uint32_t A32Machine::TakenSignalOrigin() const { return impl_->taken_origin; }

void A32Machine::RequestTraceStop() {
    {
        const std::lock_guard lock(impl_->trace_mutex);
        impl_->trace_stop.store(true, std::memory_order_release);
    }
    const std::lock_guard lock(g_machines_mutex);
    for (auto& jit : impl_->jits) {
        jit->HaltExecution(HaltReason::UserDefined2);
    }
}

void A32Machine::ReleaseTraceStop() {
    {
        const std::lock_guard lock(impl_->trace_mutex);
        impl_->trace_stop.store(false, std::memory_order_release);
    }
    impl_->trace_cv.notify_all();
}

bool A32Machine::WaitTraceStopped(std::chrono::milliseconds timeout) {
    std::unique_lock lock(impl_->trace_mutex);
    // A machine nobody runs (a platform thread's, between calls) is as still as
    // a parked one: its next run halts at the stop before any guest code.
    return impl_->trace_cv.wait_for(lock, timeout, [this] {
        return !impl_->trace_stop.load(std::memory_order_acquire) ||
               impl_->trace_parked.load(std::memory_order_acquire) ||
               impl_->host_calls.load(std::memory_order_acquire) != 0 ||
               impl_->running_tid.load(std::memory_order_acquire) == 0;
    });
}

void A32Machine::EnterHostCall(bool lendable) {
    impl_->host_calls.fetch_add(1, std::memory_order_acq_rel);
    if (lendable) {
        // The call is open from here: a proxy may take this thread's signals,
        // on the register file the call was made with.
        const Dynarmic::A32::Jit& jit = impl_->Current();
        Impl::LendFrame& frame = impl_->lend_frames.emplace_back(Impl::LendFrame{jit.Regs(), jit.Cpsr(), jit.Fpscr()});
        std::copy_n(jit.ExtRegs().begin() + 16, frame.saved.size(), frame.saved.begin());
        impl_->lend.store(Impl::kLendOpen, std::memory_order_release);
    }
    if (impl_->trace_stop.load(std::memory_order_acquire)) {
        // A tracer may be waiting for this thread to stop; inside a host call it
        // counts as stopped. Taking the lock orders this with its wait.
        {
            const std::lock_guard lock(impl_->trace_mutex);
        }
        impl_->trace_cv.notify_all();
    }
}

void A32Machine::LeaveHostCall(bool lendable) {
    if (lendable) {
        impl_->ReclaimLend();
        impl_->lend_frames.pop_back();
    }
    impl_->host_calls.fetch_sub(1, std::memory_order_acq_rel);
    ParkIfTraceStopRequested();
}

namespace {

// Moves every deliverable signal queued on `from` to `to`, with its origin.
void MoveDeliverableSignals(A32Machine& from, A32Machine& to) {
    for (std::uint32_t signal = from.TakePendingSignal(); signal != 0;
         signal = from.TakePendingSignal()) {
        to.RequestSignal(signal, from.TakenSignalOrigin());
    }
}

}  // namespace

bool A32Machine::HostCallLendable() const {
    return impl_->lend.load(std::memory_order_acquire) == Impl::kLendOpen;
}

bool A32Machine::TakeHostCall() {
    std::uint32_t expected = Impl::kLendOpen;
    if (!impl_->lend.compare_exchange_strong(expected, Impl::kLendTaken,
                                             std::memory_order_acq_rel)) {
        return false;
    }
    if (impl_->stand_in == nullptr) {
        // Same settings, exclusive monitor and processor id: the owner runs no
        // guest code while the stand-in does. Kept for the owner's life, so
        // its translations serve the next signal too.
        impl_->stand_in = std::make_unique<A32Machine>(impl_->arena, impl_->config);
        impl_->stand_in->CopySvcHandlersFrom(*this);
        impl_->stand_in->CopySafePointHandlerFrom(*this);
        impl_->stand_in->SetReturnTrap(impl_->return_trap);
        impl_->stand_in->SetTickBudget(impl_->tick_budget);
    }
    A32Machine& stand_in = *impl_->stand_in;
    const Impl::LendFrame& frame = impl_->lend_frames.back();
    Dynarmic::A32::Jit& jit = *stand_in.impl_->stack.front();
    jit.Regs() = frame.regs;
    jit.SetCpsr(frame.cpsr);
    jit.SetFpscr(frame.fpscr);
    std::copy(frame.saved.begin(), frame.saved.end(), jit.ExtRegs().begin() + 16);
    stand_in.impl_->sp = frame.regs[13];
    stand_in.SetTlsBase(impl_->tls_base);
    stand_in.SetBlockedSignals(BlockedSignals());
    stand_in.impl_->alt_stack = impl_->alt_stack;
    const std::lock_guard lock(impl_->lend_mutex);
    impl_->lent_to = &stand_in;
    MoveDeliverableSignals(*this, stand_in);
    return true;
}

A32Machine& A32Machine::HostCallStandIn() { return *impl_->stand_in; }

bool A32Machine::ReturnHostCall() {
    A32Machine& stand_in = *impl_->stand_in;
    {
        const std::lock_guard lock(impl_->lend_mutex);
        // A handler may have changed the mask in its frame: it is the thread's.
        SetBlockedSignals(stand_in.BlockedSignals());
        // What the stand-in still holds (blocked there, or sent while its
        // handler ran) is the owner's again.
        for (std::uint32_t signal = stand_in.TakePendingSignalIn(~0ull); signal != 0;
             signal = stand_in.TakePendingSignalIn(~0ull)) {
            RequestSignal(signal, stand_in.TakenSignalOrigin());
        }
        stand_in.impl_->pending_since.store(0, std::memory_order_relaxed);
        if (HasPendingSignal()) {
            // Another pass, from the call's register file and mask again.
            const Impl::LendFrame& frame = impl_->lend_frames.back();
            Dynarmic::A32::Jit& jit = *stand_in.impl_->stack.front();
            jit.Regs() = frame.regs;
            jit.SetCpsr(frame.cpsr);
            jit.SetFpscr(frame.fpscr);
            std::copy(frame.saved.begin(), frame.saved.end(), jit.ExtRegs().begin() + 16);
            stand_in.SetBlockedSignals(BlockedSignals());
            MoveDeliverableSignals(*this, stand_in);
            return false;
        }
        impl_->lent_to = nullptr;
    }
    // Once the call is open again the owner may finish it, exit and free this
    // machine: nothing of it is read after the store. A wake on a word that
    // is gone is a no-op for the kernel.
    std::atomic<std::uint32_t>& word = impl_->lend;
    word.store(Impl::kLendOpen, std::memory_order_release);
    WakeFutex(word);
    return true;
}

A32Machine* A32Machine::ForwardSignalToStandIn(std::uint32_t signal, std::uint32_t origin) {
    if (impl_->lend.load(std::memory_order_acquire) != Impl::kLendTaken) {
        return nullptr;
    }
    const std::lock_guard lock(impl_->lend_mutex);
    if (impl_->lent_to == nullptr) {
        return nullptr;
    }
    impl_->lent_to->RequestSignal(signal, origin);
    return impl_->lent_to;
}

void A32Machine::ParkIfTraceStopRequested() {
    if (!impl_->trace_stop.load(std::memory_order_acquire)) {
        return;
    }
    std::unique_lock lock(impl_->trace_mutex);
    impl_->trace_parked.store(true, std::memory_order_release);
    impl_->trace_cv.notify_all();
    impl_->trace_cv.wait(lock, [this] { return !impl_->trace_stop.load(std::memory_order_acquire); });
    impl_->trace_parked.store(false, std::memory_order_release);
}

bool A32Machine::HasPendingSignal() const {
    return (impl_->pending_signals.load(std::memory_order_acquire) &
            ~impl_->blocked_signals.load(std::memory_order_acquire)) != 0;
}

std::uint64_t A32Machine::PendingSignals() const {
    return impl_->pending_signals.load(std::memory_order_acquire);
}

std::uint64_t A32Machine::PendingSignalSince() const {
    return impl_->pending_since.load(std::memory_order_relaxed);
}

std::uint64_t A32Machine::BlockedSignals() const {
    return impl_->blocked_signals.load(std::memory_order_acquire);
}

void A32Machine::SetBlockedSignals(std::uint64_t mask) {
    // SIGKILL (9) and SIGSTOP (19) cannot be blocked.
    mask &= ~((1ull << (9 - 1)) | (1ull << (19 - 1)));
    impl_->blocked_signals.store(mask, std::memory_order_release);
    if ((impl_->pending_signals.load(std::memory_order_acquire) & ~mask) != 0) {
        std::uint64_t expected = 0;
        impl_->pending_since.compare_exchange_strong(expected, SteadyNanos(),
                                                     std::memory_order_relaxed);
    }
}

std::uint32_t A32Machine::SignalTicket() const {
    return impl_->signal_ticket.load(std::memory_order_acquire);
}

void A32Machine::WaitForSignal(std::uint32_t ticket) {
    // Spurious returns are expected -- the host signal that interrupts the wait
    // is not the guest's signal -- so the loop only ends when the ticket moved.
    for (;;) {
        const std::uint32_t current = impl_->signal_ticket.load(std::memory_order_acquire);
        if (current != ticket) {
            return;
        }
        ::syscall(SYS_futex, &impl_->signal_ticket, FUTEX_WAIT, current, nullptr, nullptr, 0);
    }
}

bool A32Machine::WaitForSignalFor(std::uint32_t ticket, std::chrono::nanoseconds timeout) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    for (;;) {
        const std::uint32_t current = impl_->signal_ticket.load(std::memory_order_acquire);
        if (current != ticket) {
            return true;
        }
        const auto left = deadline - std::chrono::steady_clock::now();
        if (left <= std::chrono::nanoseconds::zero()) {
            return false;
        }
        const auto nanos = std::chrono::duration_cast<std::chrono::nanoseconds>(left).count();
        timespec relative{};
        relative.tv_sec = static_cast<time_t>(nanos / 1'000'000'000);
        relative.tv_nsec = static_cast<long>(nanos % 1'000'000'000);
        ::syscall(SYS_futex, &impl_->signal_ticket, FUTEX_WAIT, current, &relative, nullptr, 0);
    }
}

std::uint32_t A32Machine::TakePendingSignal() {
    const std::lock_guard lock(impl_->signal_mutex);
    const std::uint64_t blocked = impl_->blocked_signals.load(std::memory_order_acquire);
    const std::uint64_t due = impl_->pending_signals.load(std::memory_order_acquire) & ~blocked;
    if (due == 0) {
        return 0;
    }
    const std::uint32_t signal = static_cast<std::uint32_t>(__builtin_ctzll(due)) + 1;
    impl_->Take(signal);
    impl_->pending_since.store(HasPendingSignal() ? SteadyNanos() : 0, std::memory_order_relaxed);
    return signal;
}

std::uint32_t A32Machine::TakePendingSignalIn(std::uint64_t set) {
    const std::lock_guard lock(impl_->signal_mutex);
    const std::uint64_t waits = impl_->pending_signals.load(std::memory_order_acquire) & set;
    if (waits == 0) {
        return 0;
    }
    const std::uint32_t signal = static_cast<std::uint32_t>(__builtin_ctzll(waits)) + 1;
    impl_->Take(signal);
    if (!HasPendingSignal()) {
        impl_->pending_since.store(0, std::memory_order_relaxed);
    }
    return signal;
}

bool A32Machine::TakeInterruptedSyscall(InterruptedSyscall* out) {
    if (!impl_->interrupted_valid) {
        return false;
    }
    impl_->interrupted_valid = false;
    *out = impl_->interrupted;
    return true;
}

void A32Machine::SetSafePointHandler(SafePointHandler handler) {
    impl_->safe_point_handler = std::move(handler);
}

void A32Machine::CopySafePointHandlerFrom(const A32Machine& other) {
    impl_->safe_point_handler = other.impl_->safe_point_handler;
}

bool A32Machine::SignalDeliverable() const {
    return impl_->safe_point_handler && HasPendingSignal();
}

void A32Machine::EnableEntryGate(SafePointHandler idle_signal_handler) {
    impl_->idle_signal_handler = std::move(idle_signal_handler);
    impl_->gated = true;
}

bool A32Machine::EntryGated() const { return impl_->gated; }

bool A32Machine::HoldEntryGate() {
    auto& gate = impl_->gate;
    std::uint32_t state = gate.load();
    for (;;) {
        if (state == Impl::kGateIdle) {
            if (gate.compare_exchange_weak(state, Impl::kGateHeld)) {
                return true;
            }
        } else if (state == Impl::kGateHeld) {
            if (gate.compare_exchange_weak(state, Impl::kGateHeldAgain)) {
                return false;
            }
        } else {
            return false;  // the owner runs (it takes the signal), or closed
        }
    }
}

bool A32Machine::ReleaseEntryGate() {
    // Once the gate is idle the owner may close it, exit and free this machine:
    // nothing of it is read after the exchange. A wake on a word that is gone is
    // a no-op for the kernel.
    std::atomic<std::uint32_t>& gate = impl_->gate;
    std::uint32_t state = Impl::kGateHeld;
    if (gate.compare_exchange_strong(state, Impl::kGateIdle)) {
        WakeFutex(gate);
        return true;
    }
    gate.store(Impl::kGateHeld);  // another pass was asked for
    return false;
}

void A32Machine::CloseEntryGate() {
    if (!impl_->gated) {
        return;
    }
    for (;;) {
        std::uint32_t state = Impl::kGateIdle;
        if (impl_->gate.compare_exchange_weak(state, Impl::kGateClosed)) {
            return;
        }
        if (state != Impl::kGateHeld && state != Impl::kGateHeldAgain) {
            if (state == Impl::kGateIdle) {
                continue;
            }
            return;
        }
        WaitFutex(impl_->gate, state);
    }
}

void A32Machine::SetEntryGateHolder(A32Machine* machine) { t_gate_holder = machine; }

void A32Machine::RunSafePoint() {
    // A tracer's stop comes first: the thread must not run a handler while a
    // dumper reads its registers.
    ParkIfTraceStopRequested();
    if (SignalDeliverable()) {
        impl_->safe_point_handler(*this);
    }
    // A record nobody consumed belongs to a syscall that is long finished.
    impl_->interrupted_valid = false;
}

A32Machine::AltStack A32Machine::SignalAltStack() const {
    return impl_->alt_stack;
}

void A32Machine::SetSignalAltStack(const AltStack& stack) {
    impl_->alt_stack = stack;
}

void A32Machine::LeaveHandlerAtReturnTrap() {
    if (impl_->contexts.empty()) {
        return;
    }
    Impl::ContextRun& run = impl_->contexts.back();
    if (run.depth + 1 != impl_->stack.size() || run.returned) {
        return;
    }
    // A handler returns through sigreturn, never here: a longjmp took the
    // thread back into the interrupted code, and that has now returned to the
    // host. The level below it adopts the registers and runs the trap itself,
    // so pc goes back onto it (an ARM svc).
    run.abandoned = true;
    impl_->Current().Regs()[15] -= 4;
}

bool A32Machine::SvcEntrySafePoint() {
    impl_->interrupted_valid = false;
    Dynarmic::A32::Jit& jit = impl_->Current();
    if (!impl_->contexts.empty()) {
        Impl::ContextRun& run = impl_->contexts.back();
        if (run.depth + 1 == impl_->stack.size()) {
            if (run.abandoned || run.returned) {
                return true;  // the run ends after this SVC
            }
            const std::uint32_t sp = jit.Regs()[13];
            if (sp < run.stack_low || sp >= run.stack_high) {
                // The handler's code is no longer on its stack: a longjmp took
                // the thread back into the code the signal interrupted. That
                // code now runs on the handler's Jit; the run ends here, the
                // delivery adopts the register file as the interrupted run's
                // own, and that run makes this SVC: it may be the sigreturn of
                // its own handler.
                run.abandoned = true;
                jit.Regs()[15] -= (jit.Cpsr() & kThumbBit) != 0 ? 2u : 4u;
                jit.HaltExecution(HaltReason::UserDefined1);
                return false;
            }
        }
    }
    if (!SignalDeliverable()) {
        return true;
    }
    // dynarmic advanced pc past the svc before calling back (2 bytes in Thumb,
    // 4 in ARM), so stepping back re-executes it.
    const bool thumb = (jit.Cpsr() & kThumbBit) != 0;
    jit.Regs()[15] -= thumb ? 2u : 4u;
    jit.HaltExecution(HaltReason::UserDefined2);
    return false;
}

void A32Machine::SvcExitSafePoint(std::uint32_t svc, std::uint32_t entry_r0) {
    if (!impl_->contexts.empty()) {
        const Impl::ContextRun& run = impl_->contexts.back();
        if (run.depth + 1 == impl_->stack.size() && (run.abandoned || run.returned)) {
            return;  // the delivery that owns the run takes what is pending
        }
    }
    if (!SignalDeliverable()) {
        return;
    }
    Dynarmic::A32::Jit& jit = impl_->Current();
    if (svc == 0) {
        const bool thumb = (jit.Cpsr() & kThumbBit) != 0;
        impl_->interrupted.svc_pc = jit.Regs()[15] - (thumb ? 2u : 4u);
        impl_->interrupted.entry_r0 = entry_r0;
        impl_->interrupted.number = jit.Regs()[7];
        impl_->interrupted_valid = true;
    }
    jit.HaltExecution(HaltReason::UserDefined2);
}

std::uint32_t A32Machine::EnterClonedThread(const std::array<std::uint32_t, 16>& regs,
                                            std::uint32_t entry, std::uint32_t sp,
                                            std::uint32_t tls, bool thumb) {
    Dynarmic::A32::Jit& target = impl_->Current();
    impl_->tls_base = tls;
    impl_->sp = sp;
    auto& registers = target.Regs();
    registers = regs;
    registers[13] = sp;
    registers[15] = entry & ~1u;
    target.SetCpsr(kUserModeCpsr | (thumb ? kThumbBit : 0u));
    return impl_->RunJit(target);
}

void A32Machine::SampleNow() {
    Dynarmic::A32::Jit* running = impl_->top_jit.load(std::memory_order_acquire);
    ARMBAT_LOG_INFO("Armbat", "sample: depth=%zu jit=%p pc=0x%08x sp=0x%08x",
                        impl_->top_depth.load(std::memory_order_relaxed),
                        static_cast<void*>(running), running->Regs()[15], running->Regs()[13]);
    running->ClearCache();
}

std::uint32_t A32Machine::Reg(std::size_t index) const {
    return impl_->top_jit.load(std::memory_order_acquire)->Regs().at(index);
}

// Through the kernel, which answers EFAULT where a load would fault: another
// guest thread may close the page after IsMapped said yes. The stack of a
// detached thread is gone when its exit reads it, and may be a new thread's.
bool A32Machine::ReadGuestBytes(std::uint32_t address, void* bytes, std::size_t size) const {
    if (!impl_->arena.IsMapped(address, size)) {
        return false;
    }
    const int before = errno;
    const iovec here{bytes, size};
    const iovec there{impl_->arena.Ptr(address), size};
    const bool read = ::process_vm_readv(::getpid(), &here, 1, &there, 1, 0) == static_cast<ssize_t>(size);
    errno = before;
    return read;
}

bool A32Machine::ReadGuestWord(std::uint32_t address, std::uint32_t* value) const {
    std::uint32_t word = 0;
    if (!ReadGuestBytes(address, &word, sizeof(word))) {
        return false;
    }
    *value = word;
    return true;
}

std::vector<std::uint32_t> A32Machine::GuestReturnAddresses(std::uint32_t sp,
                                                            std::uint32_t scan_bytes) const {
    std::vector<std::uint32_t> addresses;
    std::uint32_t words[256];
    sp &= ~3u;
    for (std::uint32_t offset = 0; offset < scan_bytes; offset += 4) {
        // A piece at a time, none across a page.
        const std::uint32_t slot = (sp + offset) % sizeof(words) / 4;
        if ((offset == 0 || slot == 0) &&
            !ReadGuestBytes(sp + offset, &words[slot], sizeof(words) - slot * 4)) {
            break;
        }
        const std::uint32_t word = words[slot];
        const std::uint32_t target = word & ~1u;
        if (!armbat::IsGuestModuleAddress(target)) {
            continue;
        }
        // A return address is only real when the bytes right before it are a
        // call: that filters out the pointers a frame happens to hold.
        std::uint32_t previous = 0;
        if (!ReadGuestWord(target - 4, &previous)) {
            continue;
        }
        const bool thumb_call = ((previous >> 16) & 0xD000u) == 0xD000u ||
                                ((previous >> 16) & 0xD000u) == 0xC000u;
        const bool thumb_blx_register = ((previous & 0xFF80u) == 0x4780u);
        const bool arm_call = ((previous >> 24) & 0x0Fu) == 0x0Bu;
        if (thumb_call || thumb_blx_register || arm_call) {
            addresses.push_back(word);
        }
    }
    return addresses;
}

void A32Machine::SetReg(std::size_t index, std::uint32_t value) {
    if (index < 16) {
        impl_->stack.back()->Regs()[index] = value;
    }
}

void A32Machine::SetTlsBase(std::uint32_t base) { impl_->tls_base = base; }

std::uint32_t A32Machine::TlsBase() const { return impl_->tls_base; }

std::uint64_t A32Machine::RetiredTicks() const {
    return impl_->callback_set.front()->RetiredTicks();
}

void A32Machine::ResetStats() {
    impl_->callback_set.front()->ResetTicks();
    impl_->callback_set.front()->ResetCounters();
}

std::uint64_t A32Machine::CallbackReads() const {
    return impl_->callback_set.front()->CallbackReads();
}

std::uint64_t A32Machine::CallbackWrites() const {
    return impl_->callback_set.front()->CallbackWrites();
}

const std::string& A32Machine::LastError() const {
    return impl_->callback_set.front()->Error();
}

void A32Machine::ClearError() {
    if (!impl_->callback_set.empty()) {
        impl_->callback_set.front()->ClearError();
    }
}

void A32Machine::NoteSyscall(std::uint32_t number) {
    impl_->last_syscall.store(number, std::memory_order_relaxed);
    impl_->syscall_count.fetch_add(1, std::memory_order_relaxed);
}

std::uint32_t A32Machine::LastSyscall() const {
    return impl_->last_syscall.load(std::memory_order_relaxed);
}

std::uint64_t A32Machine::SyscallCount() const {
    return impl_->syscall_count.load(std::memory_order_relaxed);
}

std::string A32Machine::LastHaltReasonName() const {
    if (impl_->halt_reason == HaltReason::UserDefined1) {
        return "svc";
    }
    if (impl_->halt_reason == HaltReason::CacheInvalidation) {
        return "cache-invalidation";
    }
    if (!impl_->halt_reason) {
        // The JIT returns without a reason set from exactly one place: the tick
        // budget ran out between blocks. Reporting "halt=0" here read like a
        // normal exit and hid every watchdog trip.
        return "budget-exhausted";
    }
    return "halt=" + std::to_string(static_cast<std::uint32_t>(impl_->halt_reason));
}

void A32Machine::InvalidateCacheRange(std::uint32_t addr, std::size_t len) {
    if (len == 0) {
        return;
    }
    armbat::bench::g_invalidate_calls.fetch_add(1, std::memory_order_relaxed);
    armbat::bench::g_invalidate_bytes.fetch_add(len, std::memory_order_relaxed);
    const std::lock_guard lock(g_machines_mutex);
    for (A32Machine* machine : g_machines) {
        for (auto& jit : machine->impl_->jits) {
            jit->InvalidateCacheRange(addr, len);
        }
    }
}

void A32Machine::SetTickBudget(std::uint64_t ticks) {
    impl_->tick_budget = ticks;
    for (auto& callbacks : impl_->callback_set) {
        callbacks->SetTickBudget(ticks);
    }
}

void A32Machine::ClearCache() {
    const std::lock_guard lock(g_machines_mutex);
    for (A32Machine* machine : g_machines) {
        for (auto& jit : machine->impl_->jits) {
            jit->ClearCache();
        }
    }
}

const A32Machine::Config& A32Machine::Settings() const {
    return impl_->config;
}

std::uint32_t A32Machine::ReturnTrap() const {
    return impl_->return_trap;
}

}  // namespace armbat

