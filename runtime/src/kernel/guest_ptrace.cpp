// Throwback32 file, GPL-3.0-or-later; see LICENSE.
#include "armbat/guest_ptrace.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <csignal>
#include <cstring>
#include <mutex>
#include <thread>

#include <unistd.h>

#include "armbat/a32_machine.h"
#include "armbat/guest_arena.h"
#include "armbat/guest_pthread.h"
#include "armbat/log.h"

namespace armbat::guest_ptrace {

struct Process {
    std::atomic<std::int32_t> pid{0};
    std::int32_t parent_pid = 0;
    std::set<int> inherited;      // the descriptor table at the clone
    std::set<int> child_closed;   // inherited ones the child has closed
    std::set<int> parent_closed;  // inherited ones the parent closed meanwhile
    std::set<int> own;            // opened by the child
    std::set<std::uint32_t> attached;
    int fatal_signal = 0;
    bool exited = false;
    int status = 0;
};

namespace {

constexpr std::uint32_t kPtracePeekText = 1;
constexpr std::uint32_t kPtracePeekData = 2;
constexpr std::uint32_t kPtraceCont = 7;
constexpr std::uint32_t kPtraceGetRegs = 12;
constexpr std::uint32_t kPtraceAttach = 16;
constexpr std::uint32_t kPtraceDetach = 17;
constexpr std::uint32_t kPtraceGetThreadArea = 22;
constexpr std::uint32_t kPtraceGetVfpRegs = 27;
constexpr std::uint32_t kPtraceGetRegSet = 0x4204;
constexpr std::uint32_t kNtPrstatus = 1;
constexpr std::uint32_t kNtArmVfp = 0x400;

constexpr std::uint32_t kWnohang = 1;
// A stopped tracee, as wait4 reports it: WIFSTOPPED with SIGSTOP.
constexpr int kStoppedBySigstop = (SIGSTOP << 8) | 0x7f;
// struct pt_regs: r0-r15, cpsr, orig_r0.
constexpr std::size_t kPtRegsWords = 18;
// struct user_vfp: d0-d31, then fpscr.
constexpr std::size_t kUserVfpBytes = 32 * 8 + 4;
// How long a dumper waits for a thread that neither parks nor sits in a host
// call (it runs host code outside any call). Breakpad then drops the thread:
// one missing thread is better than a crash handler that never ends.
constexpr auto kStopTimeout = std::chrono::milliseconds(2000);

std::mutex g_mutex;
std::condition_variable g_exited;
std::vector<std::shared_ptr<Process>> g_processes;
std::atomic<std::size_t> g_live{0};  // fake processes not yet exited
thread_local std::shared_ptr<Process> t_process;

// Runs `visit` on the live guest thread `tid`, under the thread table's lock.
template <typename Visit>
bool WithThread(std::uint32_t tid, Visit&& visit) {
    return VisitLiveGuestThreads([&](A32Machine& machine, std::uint32_t registered) {
        if (registered != tid && machine.BusyThread() != tid) {
            return false;
        }
        visit(machine);
        return true;
    });
}

bool WriteGuest(GuestArena& arena, std::uint32_t address, const void* bytes, std::size_t size) {
    if (address == 0 || !arena.IsMapped(address, size)) {
        return false;
    }
    std::memcpy(arena.Ptr(address), bytes, size);
    return true;
}

void ReleaseAttached(Process& process) {
    for (const std::uint32_t tid : process.attached) {
        WithThread(tid, [](A32Machine& machine) { machine.ReleaseTraceStop(); });
    }
    process.attached.clear();
}

bool Attached(std::uint32_t tid) {
    const std::lock_guard lock(g_mutex);
    return t_process != nullptr && t_process->attached.count(tid) != 0;
}

}  // namespace

std::shared_ptr<Process> NewProcess(std::set<int> inherited) {
    auto process = std::make_shared<Process>();
    process->parent_pid = t_process != nullptr ? t_process->pid.load() : ::getpid();
    process->inherited = std::move(inherited);
    const std::lock_guard lock(g_mutex);
    g_processes.push_back(process);
    g_live.fetch_add(1, std::memory_order_acq_rel);
    return process;
}

void Started(const std::shared_ptr<Process>& process, std::int32_t pid) {
    process->pid.store(pid, std::memory_order_release);
    // One loud line per dumper: any other user of this clone shape that
    // expects memory of its own shows up here.
    ARMBAT_LOG_WARN("Armbat",
                    "clone: no CLONE_VM, child pid %d runs as a guest thread sharing memory "
                    "(a crash dumper's fork)",
                    pid);
}

void Abandon(const std::shared_ptr<Process>& process) {
    const std::lock_guard lock(g_mutex);
    g_processes.erase(std::remove(g_processes.begin(), g_processes.end(), process),
                      g_processes.end());
    if (!process->exited) {
        process->exited = true;
        g_live.fetch_sub(1, std::memory_order_acq_rel);
    }
}

void Adopt(std::shared_ptr<Process> process) {
    process->pid.store(static_cast<std::int32_t>(::gettid()), std::memory_order_release);
    t_process = std::move(process);
}

std::int32_t CurrentPid() { return t_process != nullptr ? t_process->pid.load() : 0; }

std::int32_t CurrentParentPid() { return t_process != nullptr ? t_process->parent_pid : 0; }

bool IsFakeProcessThread(std::uint32_t tid) {
    if (g_live.load(std::memory_order_acquire) == 0) {
        return false;
    }
    const std::lock_guard lock(g_mutex);
    for (const auto& process : g_processes) {
        if (!process->exited && static_cast<std::uint32_t>(process->pid.load()) == tid) {
            return true;
        }
    }
    return false;
}

void Exit(int wait_status, const CloseHost& close_host) {
    const std::shared_ptr<Process> process = t_process;
    if (process == nullptr) {
        return;
    }
    std::vector<int> to_close;
    {
        const std::lock_guard lock(g_mutex);
        if (process->exited) {
            return;
        }
        ReleaseAttached(*process);
        to_close.assign(process->own.begin(), process->own.end());
        for (const int fd : process->parent_closed) {
            if (process->child_closed.count(fd) == 0) {
                to_close.push_back(fd);
            }
        }
        process->own.clear();
        process->parent_closed.clear();
        process->status = wait_status;
        process->exited = true;
        g_live.fetch_sub(1, std::memory_order_acq_rel);
    }
    for (const int fd : to_close) {
        close_host(fd);
    }
    ARMBAT_LOG_INFO("Armbat", "clone: child pid %d ended, wait status 0x%x", process->pid.load(),
                    wait_status);
    g_exited.notify_all();
}

void NoteFatalSignal(int signal) {
    if (t_process == nullptr) {
        return;
    }
    const std::lock_guard lock(g_mutex);
    t_process->fatal_signal = signal;
}

void LeaveThread(const CloseHost& close_host) {
    if (t_process == nullptr) {
        return;
    }
    int signal = 0;
    {
        const std::lock_guard lock(g_mutex);
        signal = t_process->fatal_signal != 0 ? t_process->fatal_signal : SIGKILL;
    }
    Exit(signal, close_host);
    t_process.reset();
}

bool Close(int fd, const CloseHost& close_host, std::int32_t* result) {
    if (t_process == nullptr && g_live.load(std::memory_order_acquire) == 0) {
        return false;
    }
    bool close_now = false;
    {
        const std::lock_guard lock(g_mutex);
        if (t_process != nullptr) {
            Process& self = *t_process;
            if (self.own.erase(fd) != 0) {
                close_now = true;
            } else if (self.inherited.count(fd) != 0 && self.child_closed.count(fd) == 0) {
                self.child_closed.insert(fd);
                close_now = self.parent_closed.erase(fd) != 0;
            } else {
                return false;
            }
        } else {
            bool held = false;
            for (const auto& process : g_processes) {
                if (!process->exited && process->inherited.count(fd) != 0 &&
                    process->child_closed.count(fd) == 0 && process->parent_closed.count(fd) == 0) {
                    process->parent_closed.insert(fd);
                    held = true;
                }
            }
            if (!held) {
                return false;
            }
        }
    }
    if (close_now) {
        close_host(fd);
    }
    *result = 0;
    return true;
}

void Opened(int fd) {
    if (t_process == nullptr || fd < 0) {
        return;
    }
    const std::lock_guard lock(g_mutex);
    t_process->own.insert(fd);
}

std::int32_t Wait4(GuestArena& arena, std::int32_t pid, std::uint32_t status_address,
                   std::uint32_t options) {
    // A tracee of this fake process: report it once it has stopped.
    if (pid > 0 && Attached(static_cast<std::uint32_t>(pid))) {
        const auto deadline = std::chrono::steady_clock::now() + kStopTimeout;
        for (;;) {
            bool alive = false;
            bool stopped = false;
            WithThread(static_cast<std::uint32_t>(pid), [&](A32Machine& machine) {
                alive = true;
                stopped = machine.WaitTraceStopped(std::chrono::milliseconds(0));
            });
            if (!alive) {
                return -ECHILD;
            }
            if (stopped) {
                const int status = kStoppedBySigstop;
                if (status_address != 0 && !WriteGuest(arena, status_address, &status, 4)) {
                    return -EFAULT;
                }
                return pid;
            }
            if (std::chrono::steady_clock::now() >= deadline) {
                ARMBAT_LOG_WARN("Armbat",
                                "ptrace: thread %d did not stop within 2 s; the dumper drops it",
                                pid);
                return -ECHILD;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    }

    // A fake child of the caller.
    const std::int32_t self = t_process != nullptr ? t_process->pid.load() : ::getpid();
    std::unique_lock lock(g_mutex);
    const auto find = [&]() -> std::shared_ptr<Process> {
        for (const auto& process : g_processes) {
            if (process->parent_pid == self && (pid == -1 || process->pid.load() == pid)) {
                return process;
            }
        }
        return nullptr;
    };
    std::shared_ptr<Process> child = find();
    if (child == nullptr) {
        return -ECHILD;
    }
    if ((options & kWnohang) != 0 && !child->exited) {
        return 0;
    }
    g_exited.wait(lock, [&] { return child->exited; });
    g_processes.erase(std::remove(g_processes.begin(), g_processes.end(), child),
                      g_processes.end());
    lock.unlock();
    const int status = child->status;
    if (status_address != 0 && !WriteGuest(arena, status_address, &status, 4)) {
        return -EFAULT;
    }
    return child->pid.load();
}

std::int32_t Ptrace(GuestArena& arena, std::uint32_t request, std::int32_t pid,
                    std::uint32_t address, std::uint32_t data) {
    if (t_process == nullptr) {
        return -ENOSYS;
    }
    const std::uint32_t tid = static_cast<std::uint32_t>(pid);

    switch (request) {
    case kPtracePeekText:
    case kPtracePeekData: {
        // Memory is shared, so the word is the same whichever thread is named.
        if (!arena.IsMapped(address, 4)) {
            return -EIO;
        }
        std::uint32_t word = 0;
        std::memcpy(&word, arena.Ptr(address), 4);
        return WriteGuest(arena, data, &word, 4) ? 0 : -EFAULT;
    }

    case kPtraceAttach: {
        if (pid <= 0 || pid == t_process->pid.load() || IsFakeProcessThread(tid)) {
            return -ESRCH;  // a dumper never stops itself or another dumper
        }
        {
            const std::lock_guard lock(g_mutex);
            if (t_process->attached.count(tid) != 0) {
                return -EPERM;
            }
        }
        const bool found =
            WithThread(tid, [](A32Machine& machine) { machine.RequestTraceStop(); });
        if (!found) {
            return -ESRCH;
        }
        const std::lock_guard lock(g_mutex);
        t_process->attached.insert(tid);
        return 0;
    }

    case kPtraceDetach:
    case kPtraceCont: {
        {
            const std::lock_guard lock(g_mutex);
            if (t_process->attached.count(tid) == 0) {
                return -ESRCH;
            }
            if (request == kPtraceDetach) {
                t_process->attached.erase(tid);
            }
        }
        WithThread(tid, [](A32Machine& machine) { machine.ReleaseTraceStop(); });
        return 0;
    }

    default:
        break;
    }

    if (!Attached(tid)) {
        return -ESRCH;
    }
    A32Machine::GuestContext context;
    std::uint32_t tls = 0;
    if (!WithThread(tid, [&](A32Machine& machine) {
            context = machine.SaveContext();
            tls = machine.TlsBase();
        })) {
        return -ESRCH;
    }
    std::uint32_t pt_regs[kPtRegsWords] = {};
    std::copy(context.regs.begin(), context.regs.end(), pt_regs);
    pt_regs[15] &= ~1u;  // the instruction set is in CPSR.T, never in pc
    pt_regs[16] = context.cpsr;
    pt_regs[17] = context.regs[0];
    std::uint8_t vfp[kUserVfpBytes] = {};
    std::memcpy(vfp, context.ext.data(), 32 * 8);
    std::memcpy(vfp + 32 * 8, &context.fpscr, 4);

    switch (request) {
    case kPtraceGetRegs:
        return WriteGuest(arena, data, pt_regs, sizeof(pt_regs)) ? 0 : -EFAULT;
    case kPtraceGetVfpRegs:
        return WriteGuest(arena, data, vfp, sizeof(vfp)) ? 0 : -EFAULT;
    case kPtraceGetThreadArea:
        return WriteGuest(arena, data, &tls, 4) ? 0 : -EFAULT;
    case kPtraceGetRegSet: {
        std::uint32_t iov[2] = {};
        if (data == 0 || !arena.IsMapped(data, sizeof(iov))) {
            return -EFAULT;
        }
        std::memcpy(iov, arena.Ptr(data), sizeof(iov));
        const void* source = nullptr;
        std::size_t size = 0;
        if (address == kNtPrstatus) {
            source = pt_regs;
            size = sizeof(pt_regs);
        } else if (address == kNtArmVfp) {
            source = vfp;
            size = sizeof(vfp);
        } else {
            return -EINVAL;  // no such register set on a 32-bit ARM task
        }
        size = std::min<std::size_t>(size, iov[1]);
        if (!WriteGuest(arena, iov[0], source, size)) {
            return -EFAULT;
        }
        iov[1] = static_cast<std::uint32_t>(size);
        std::memcpy(arena.Ptr(data + 4), &iov[1], 4);
        return 0;
    }
    default: {
        static std::atomic<unsigned> logged{0};
        if (logged.fetch_add(1) < 8) {
            ARMBAT_LOG_WARN("Armbat", "ptrace: request %u is not supported (EIO)", request);
        }
        return -EIO;
    }
    }
}

std::vector<std::uint32_t> ProcessThreads() {
    std::vector<std::uint32_t> tids;
    VisitLiveGuestThreads([&](A32Machine&, std::uint32_t registered) {
        tids.push_back(registered);
        return false;
    });
    std::sort(tids.begin(), tids.end());
    tids.erase(std::unique(tids.begin(), tids.end()), tids.end());
    tids.erase(std::remove_if(tids.begin(), tids.end(),
                              [](std::uint32_t tid) { return IsFakeProcessThread(tid); }),
               tids.end());
    return tids;
}

}  // namespace armbat::guest_ptrace
