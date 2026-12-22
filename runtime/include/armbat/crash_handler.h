// Modified for Throwback32: SetCrashArena tells a guest's SIGBUS from a container crash; SetCrashRecord and WriteGuestCrash leave a record of a fatal end for the app's crash report.
#pragma once

#include <array>
#include <cstdint>

namespace armbat {

class A32Machine;

// Reports a host signal (SIGILL/SIGSEGV/SIGBUS) with the guest register file, so
// a crash inside generated code names the guest instruction instead of leaving
// one anonymous address. Installed once per process; `machine` must outlive it.
void InstallCrashHandler(A32Machine* machine);

// The machine the calling thread is running. Guest threads own their machine,
// so a signal there has to read that one, not the main thread's.
void SetCrashMachine(A32Machine* machine);

// The guest arena's host range. A SIGBUS inside it is the guest touching a
// shared file mapping past its file's end and is reported as the guest's
// death, not as a container crash.
void SetCrashArena(const void* base, std::uint64_t size);

// Where a fatal end leaves its record: a small text file the app's watcher
// turns into a crash report (CrashRecord.kt). Null or "" turns it off, which is
// how a process starts. The file appears only when the process dies of a crash;
// a signal the guest's own handler recovers from never writes it.
//
//   throwback32-crash 1
//   pid 10808
//   tid 10901
//   time 1794987575290              wall clock, epoch ms
//   thread UnityMain
//   kind guest                      or "host": the runtime's own code crashed
//   signal 11
//   fault 11 1 0x00000010           signal, si_code and address of the guest
//                                   instruction that faulted, when one did
//   stack-overflow                  only when that address is the thread's guard
//   host libarmbat_jni.so+0x1c0 0x7f00aa0010    kind host: pc and address
//   regs 00000000 ... 60000010      r0-r15, then cpsr when it is known
//   frame libgame.so+0x30e0         innermost first
//   log                             the newest log lines follow, then "end"
void SetCrashRecord(const char* path);

// A guest crash: the registers of the thread that died, and the instruction
// behind it when the signal came from one. `fault_signal` differs from `signal`
// when the game's handler for a fault gave up with abort().
struct GuestCrash {
    int signal = 0;
    std::array<std::uint32_t, 16> regs{};
    std::uint32_t cpsr = 0;
    int fault_signal = 0;  // 0: nothing faulted (abort, a signal sent to it)
    int fault_code = 0;
    std::uint32_t fault_address = 0;
};

// Writes the record of a guest crash; the caller then ends the process. Only
// the first crash of a process is recorded. Async-signal-safe.
void WriteGuestCrash(const A32Machine& machine, const GuestCrash& crash);

// Asks the next JIT block boundary to report the guest pc. A guest that spins
// in its own code never reaches an import, so the import trail cannot say where
// it is; this samples the machine without stopping it.
void RequestGuestSample();

// Prints a host stack for every thread of the process. A guest that spins
// inside the JIT or an import never reaches a guest pc that says anything, but
// the host stack still names the import or the JIT entry it is under.
void DumpThreadStacks();
bool TakeGuestSample();

}  // namespace armbat
