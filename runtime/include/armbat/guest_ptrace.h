// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// A guest crash reporter's dumper: Breakpad's in-process ExceptionHandler.
// On a device it clone()s a child *process* (no CLONE_VM). The child attaches
// with ptrace to every thread of the crashed process, reads their registers and
// memory, writes a minidump and exits, while the crashed thread waits for it in
// waitpid. A container runs in one process, so the child runs as one more guest
// thread with a pid of its own (its tid): a "fake process". It shares memory
// with the parent, which a dumper does not mind, since the parent is blocked
// the whole time. What a fork would give each side and the dumper relies on is
// kept per fake process: its pid and parent, its wait status, the threads it
// attached to, and the file descriptors (a close on one side does not close the
// other side's copy).
#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <set>
#include <vector>

namespace armbat {

class GuestArena;

namespace guest_ptrace {

struct Process;

// Closes a host descriptor the guest owns (and forgets it as the guest's).
using CloseHost = std::function<void(int fd)>;

// Parent side of a clone() without CLONE_VM: the record the child adopts.
// `inherited` is the guest's descriptor table at the moment of the clone.
std::shared_ptr<Process> NewProcess(std::set<int> inherited);
// Parent side, once the child's thread exists; `pid` is its tid.
void Started(const std::shared_ptr<Process>& process, std::int32_t pid);
// Parent side, when the child thread could not be created.
void Abandon(const std::shared_ptr<Process>& process);
// Child side, on the child's host thread before its guest code runs.
void Adopt(std::shared_ptr<Process> process);

// getpid() and getppid() in a fake process; 0 outside one.
std::int32_t CurrentPid();
std::int32_t CurrentParentPid();
bool IsFakeProcessThread(std::uint32_t tid);

// Ends the calling thread's fake process with a wait status (exit: code << 8;
// killed: the signal number). Lets go of every thread it attached, closes the
// descriptors it opened, and wakes the parent's wait4. A second call does
// nothing.
void Exit(int wait_status, const CloseHost& close_host);
// A fault the fake process cannot survive: the guest's own handlers must not
// run for it (they are the parent's, and would re-enter the crash reporter).
// Its thread then ends, and LeaveThread reports this signal.
void NoteFatalSignal(int signal);
// Called when the thread ends: Exit with the noted signal (else SIGKILL) unless
// the process exited already.
void LeaveThread(const CloseHost& close_host);

// close() of `fd`: true when it is answered here (`*result`), in which case
// the host descriptor may stay open. Inside a fake process an inherited
// descriptor is only closed for the child; a descriptor the parent closes
// while a child still holds it stays open until the child closes it too or
// exits. A descriptor the child opened is its own.
bool Close(int fd, const CloseHost& close_host, std::int32_t* result);
// A descriptor the calling thread has just opened.
void Opened(int fd);

// wait4(): a fake child of the caller, or (inside a fake process) a thread it
// attached to, which reports SIGSTOP once it has stopped.
std::int32_t Wait4(GuestArena& arena, std::int32_t pid, std::uint32_t status_address,
                   std::uint32_t options);
// ptrace() from a fake process: ATTACH, DETACH, CONT, GETREGS, GETREGSET
// (NT_PRSTATUS, NT_ARM_VFP), GETVFPREGS, GET_THREAD_AREA, PEEKTEXT/PEEKDATA.
// Outside a fake process the call is not supported, as before.
std::int32_t Ptrace(GuestArena& arena, std::uint32_t request, std::int32_t pid,
                    std::uint32_t address, std::uint32_t data);

// The guest's threads as /proc/<pid>/task lists them: live guest threads
// without fake process threads, ascending. Container and platform threads are
// not the guest's: a stop-the-world walk must never signal them.
std::vector<std::uint32_t> ProcessThreads();

}  // namespace guest_ptrace
}  // namespace armbat
