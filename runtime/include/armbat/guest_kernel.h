// Modified for Throwback32: CloneStart carries the parent's signal mask; SetExitGroupHandler ends the guest process on exit_group; the path trace is locked so a fault report can read it from any thread; the guest has its own working directory; a clone() without CLONE_VM (a crash dumper's fork) carries its fake process, which PrepareThread adopts; SetGuestAuxv records the guest's auxiliary vector for /proc/self/auxv; CreateAshmemRegion gives ASharedMemory_create a guest ashmem descriptor. The boot thread's set_tid_address arms a one-time fix of bionic's cached pid (FixCachedPid): the guest's getpid() answers the process, not the boot thread. The call counter and last call number are relaxed atomics (ThreadSanitizer, host build).
// Also: SetGuestLibraryPlaces gives each library file a fixed guest address for the linker's reservation, so saved translations match the next run.
// Also: SetSocketDirectory gives the guest's filesystem-named AF_UNIX sockets a short private host directory.
// Also: SetFifoDirectory gives the guest's FIFOs a private host directory; MapPath sends their guest paths there.
// Also: SetGuestRefusedCreateHandler lets the root module act on a refused mkdir or O_CREAT open and try it again.
#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <map>
#include <string>
#include <unordered_set>
#include <vector>

#include <sys/socket.h>

#include "armbat/guest_memory.h"

namespace armbat {

class A32Machine;
class GuestArena;
namespace guest_ptrace {
struct Process;
}

// The auxiliary vector the guest was started with (key/value word pairs up to
// and including AT_NULL), which /proc/self/auxv answers with.
void SetGuestAuxv(const void* bytes, std::size_t size);

// While on, the guest has no network: a name is not found and an address
// outside this phone answers ENETUNREACH, as in flight mode. Loopback, local
// sockets and netlink keep working. Off unless the user picked it for the game.
void SetGuestNetworkOff(bool off);

// Looks at a mkdir or an open with O_CREAT that the host refused with EPERM or EACCES. `path` is the host path of
// what was to be made. `retry` makes the call again and returns true once it worked; the guest then gets that
// answer, else the last refusal. Runs on the guest's thread, in the middle of its call. Null (the start): nothing
// looks.
using GuestRefusedCreateHandler = void (*)(const std::string& path, const std::function<bool()>& retry);
void SetGuestRefusedCreateHandler(GuestRefusedCreateHandler handler);

// Gives each of `files` (host paths of 32-bit ELF files) a guest address range
// in [start, end), one after the other: a library then lands at the same
// address every run, whoever opens it and whatever was opened or mapped before,
// and translations saved by an earlier run (SharedCode::SaveTo) match the code.
// The guest linker maps a piece of every library of a dlopen, then reserves
// their ranges, in the same order, with a PROT_NONE anonymous mmap without an
// address: that mmap gets the range of the first file of its size the thread
// has read. A range already taken, or a file with no room left before
// `end`, falls back to the usual placement.
void SetGuestLibraryPlaces(const std::vector<std::string>& files, std::uint32_t start, std::uint32_t end);

// The guest address span a 32-bit ELF's PT_LOAD segments cover, read from
// its program headers with pread; 0 when the file is not one.
std::uint32_t ElfLoadSpan(int fd);

// Address ranges the kernel hands out. The defaults fit the 4 GiB runtime arena;
// the selftest uses a smaller arena and passes its own ranges.
struct KernelConfig {
    std::uint32_t mmap_start = 0x50000000;
    std::uint32_t mmap_limit = 0x70000000;
    std::uint32_t brk_base = 0x70000000;
    std::uint32_t brk_limit = 0x78000000;
};

// The Linux ARM EABI syscall surface Armbat implements.
//
// Guest code traps with `SVC #0`, the syscall number is in r7, arguments in
// r0-r5, and the result comes back in r0 with the kernel convention: a negative
// errno on failure. File descriptors are real host descriptors, which works
// because the guest runs inside our process.
class GuestKernel {
public:
    GuestKernel(A32Machine& machine, GuestArena& arena, KernelConfig config = {});

    bool Prepare(std::string* error);

    // Translates a guest path to the host file it names. The bionic runtime uses
    // it to serve /system from the container's own sysroot; without a mapper the
    // guest sees the host filesystem unchanged.
    using PathMapper = std::function<std::string(const std::string&)>;
    void SetPathMapper(PathMapper mapper) { path_mapper_ = std::move(mapper); }

    // The path the guest should see as its own executable. The linker reads
    // /proc/self/exe to build the main-executable soinfo, and without this it
    // would find the *host* process image (app_process64 on a device), whose
    // name shows up in every loader warning.
    void SetExecutablePath(std::string path) { executable_path_ = std::move(path); }

    // A short private host directory for the nodes of the guest's
    // filesystem-named AF_UNIX sockets. The guest's own folders live on shared
    // storage, where an app cannot create a socket node and whose paths pass
    // the 108-byte sun_path limit; bind, connect and sendto put a guest name's
    // node here instead, under a hash of the name. Unset, names pass through.
    void SetSocketDirectory(std::string directory);

    // A private host directory for the guest's FIFOs (mkfifo, mknod S_IFIFO).
    // Shared storage refuses them; the node is made here under a hash of the
    // guest path, and MapPath sends that guest path here from then on.
    void SetFifoDirectory(std::string directory);

    // What the kernel has to hand a new guest thread when the guest calls
    // clone(): the parent's register file exactly as the syscall left it, the
    // child's entry point, stack and TLS. `clear_tid` is CLONE_CHILD_CLEARTID,
    // `set_tids` are the words of CLONE_PARENT_SETTID and CLONE_CHILD_SETTID.
    // `process` is set for a clone() without CLONE_VM (see guest_ptrace.h).
    struct CloneStart {
        std::array<std::uint32_t, 16> regs{};
        std::uint32_t entry = 0;
        std::uint32_t sp = 0;
        std::uint32_t tls = 0;
        std::uint32_t clear_tid = 0;
        std::array<std::uint32_t, 2> set_tids{};
        bool thumb = false;
        std::uint64_t blocked_signals = 0;  // the child inherits the mask
        std::shared_ptr<guest_ptrace::Process> process;
    };

    // Starts the host thread for a clone(). Returns the child's tid, or 0 when
    // the thread cannot be created.
    using ThreadSpawner = std::function<std::uint32_t(const CloneStart&)>;
    void SetThreadSpawner(ThreadSpawner spawner) { thread_spawner_ = std::move(spawner); }

    // Called on a cloned thread's own host thread, before and after the guest
    // code runs. PrepareThread stores the tid in `set_tids`, so it runs before
    // clone() returns. FinishThread performs CLONE_CHILD_CLEARTID: it clears the word
    // and wakes its futex, which is exactly what pthread_join waits on; for a
    // fake process it also ends the process if the guest did not.
    void PrepareThread(const CloneStart& start);
    void FinishThread();

    // The calling thread goes on as the guest's main thread in place of the one
    // that booted it: bionic's record of the main thread gets its tid.
    void AdoptMainThread();

    // Reports every guest thread that has been parked in futex for a while.
    // Callers run this from a watchdog: a hang in a guest looks exactly like a
    // thread that never wakes, and the wait address says who owes the wakeup.
    void DumpParkedFutexes();

    // Called when the guest's boot program completes libc initialization
    // (r7 = 0x0f0100, r0 = address of the API table).
    void SetBootReadyHandler(std::function<void(std::uint32_t)> handler) {
        boot_ready_ = std::move(handler);
    }

    // exit_group ends the guest's process. The handler does that to the host
    // process (it does not return); without one, only the calling run stops,
    // which is what the selftest checks.
    void SetExitGroupHandler(std::function<void(int)> handler) {
        exit_group_ = std::move(handler);
    }

    // Last syscall number that returned -ENOSYS: naming the missing call is the
    // difference between "libc is stuck" and "implement this one next".
    std::uint32_t LastUnimplemented() const { return last_unimplemented_; }
	
    // Takes ownership of a host descriptor created by a platform HLE call and
    // makes it eligible for guest close(), just like a descriptor from open().
    void RegisterGuestFd(int fd);

    // A guest-owned ashmem region of `size` bytes, the same memfd a guest
    // /dev/ashmem open gets, already sized: what ASharedMemory_create answers.
    // Returns the descriptor or -errno (-EINVAL for size 0, as the platform).
    int CreateAshmemRegion(std::uint32_t size);
    // The size of the guest-owned ashmem region behind `fd`; false when `fd`
    // is not one (ASharedMemory_getSize then answers 0, as the platform).
    bool AshmemRegionSize(int fd, std::uint32_t* size) const;

    // A read-only descriptor of the file a guest path names, or -1. It is the
    // container's own: the guest's close() does not know it.
    int OpenForHost(const std::string& guest_path) const;

    // The system calls of all guest threads so far.
    std::uint64_t Calls() const {
        std::uint64_t sum = 0;
        for (const CallCount& count : calls_) {
            sum += count.value.load(std::memory_order_relaxed);
        }
        return sum;
    }

    // The guest's address-space manager. A subsystem outside the kernel that
    // has to hand the guest a buffer of its own -- a whole APK asset, which is
    // megabytes -- allocates it here, where the guest's mmap does, instead of
    // carving the small HLE data area.
    GuestMemory& Memory() { return memory_; }

    // The last few path translations, for diagnosing a library the loader could
    // not open: the mapped host path is the part the guest never sees.
    std::string RecentPaths() const;

private:
    bool Handle(std::uint32_t svc, A32Machine& machine);
    std::int32_t Dispatch(std::uint32_t number, const std::uint32_t* args);
    std::int32_t DispatchPrivate(std::uint32_t number, const std::uint32_t* args);
    // Drops the JIT's blocks of [address, address + length) when guest code was
    // there. Called before those pages are unmapped or replaced: once they are
    // free, another thread may map and run a library at the same address.
    void DropCode(std::uint32_t address, std::uint32_t length);
    void StoreTidWord(std::uint32_t address, std::uint32_t value);
    bool ReadString(std::uint32_t address, std::string& out) const;
    std::string MapPath(const std::string& guest_path) const;
    // Turns a name relative to the guest's working directory into the absolute
    // guest name of the same file; GuestPathAt does so only for AT_FDCWD.
    std::string ResolveGuestPath(std::string guest_path) const;
    std::string GuestPathAt(int directory, std::string guest_path) const;
    bool WriteGuest(std::uint32_t address, const void* data, std::size_t size);

    // Descriptors that stand in for /dev/socket/logdw. bionic's async-safe
    // logger (used by the linker and libc fatal paths) connects there and
    // writev()s a logd record; the container decodes the record and sends the
    // text to the runtime log instead of the guest's silence.
    bool IsLogSocket(int fd) const;
    void MarkLogSocket(int fd, bool is_log);
    void ForwardLogRecord(const void* data, std::size_t size);
    void TracePath(const std::string& guest_path, const std::string& host_path, int result);
    // The socket-name side of SetSocketDirectory: the guest's address becomes
    // the host node's (true when it did), and the host node's the guest's again.
    struct SocketName {
        std::string guest;  // as the guest spelled it
        std::string raw;    // the host path of that name
        std::string node;   // where the node lives
    };
    bool RedirectSocketName(sockaddr_storage& address, socklen_t& length, SocketName* bound = nullptr);
    void RestoreSocketName(sockaddr_storage& address, socklen_t& length) const;
    bool StaleSocketNode(const sockaddr_storage& address, socklen_t length) const;
    int MakeGuestFifo(const std::string& guest_path, mode_t mode);
    // The mapped path of a guest name, without the nodes that live elsewhere.
    std::string RawPath(const std::string& guest_path) const;
    void KeepNode(const std::string& raw, const std::string& node);
    void ForgetNode(const std::string& node);
    int RenameNode(const std::string& node, const std::string& guest_to);

    // Descriptor ownership. A guest descriptor is the host's descriptor number,
    // and the two spaces overlap: a guest that closes a number it was never
    // handed closes a socket the host still holds -- liblog's, a Java stream, a
    // surface's -- and the container either goes silent or dies in fdsan with
    // nothing of the guest left in the record. Only the numbers the guest opened
    // are closable by it, which is also what a real kernel says: EBADF.
    void TrackGuestFd(int fd);
    void ForgetGuestFd(int fd);
    bool IsGuestFd(int fd) const;
    // Closes a descriptor the guest owns for real: forgets it and closes the
    // host descriptor. A fake process's deferred closes end here too.
    void CloseGuestFd(int fd);

    A32Machine& machine_;
    GuestArena& arena_;
    GuestMemory memory_;
    PathMapper path_mapper_;
    std::string executable_path_;
    std::function<void(std::uint32_t)> boot_ready_;
    std::function<void(int)> exit_group_;
    mutable std::mutex fds_mutex_;  // the two sets below: any guest thread opens and closes
    std::unordered_set<int> log_sockets_;
    std::unordered_set<int> guest_fds_;
    mutable std::mutex paths_mutex_;
    std::vector<std::string> path_traces_;
    // The guest's working directory, a guest path: chdir/fchdir set it, getcwd
    // reads it, and every relative name with AT_FDCWD is resolved against it.
    mutable std::mutex cwd_mutex_;
    std::string cwd_ = "/";
    std::string socket_dir_;
    mutable std::mutex socket_names_mutex_;
    std::map<std::string, std::string> socket_names_;  // host node -> guest name
    std::string fifo_dir_;
    mutable std::mutex node_paths_mutex_;
    std::map<std::string, std::string> node_paths_;  // mapped path -> node of a FIFO or socket
    std::atomic<bool> has_node_paths_{false};
    ThreadSpawner thread_spawner_;
    // Startup visibility: the first time each syscall number is used, and the
    // first few clone() attempts. A launch that stalls is almost always a
    // syscall the guest expected a different answer from.
    //
    // One flag per number instead of a set: every guest thread dispatches
    // through this single kernel, and two concurrent inserts into one
    // unordered_set tear its buckets apart. Ordinary ARM numbers and armbat's
    // private range get separate halves of the array.
    static constexpr std::size_t kTraceNumbers = 512;
    static constexpr std::size_t kTracePrivate = 512;
    std::atomic<bool> traced_syscalls_[kTraceNumbers + kTracePrivate]{};
    int clone_logs_ = 0;
    // Every guest thread counts its syscalls and the watchdog reads the sum. A
    // cache line for each thread, by processor id: with one for all, a syscall
    // took four times as long when four threads made them. A plain load and
    // store: two threads on one line may drop a call between them.
    struct alignas(64) CallCount {
        std::atomic<std::uint64_t> value{0};
    };
    std::array<CallCount, 64> calls_;
    std::uint32_t last_unimplemented_ = 0;
    // bionic seeds its cached pid from the main thread's set_tid_address, whose
    // answer is the calling thread's tid. The guest boots on a container thread,
    // not the process's first one, so without a fix getpid() answers that
    // thread's tid. Firefox's child sends getpid() in its IPC hello and the
    // parent asserts it equals the pid Java reported (Process.myPid()).
    void FixCachedPid(std::uint32_t tid_address, std::int32_t tid);
    std::atomic<bool> pid_fix_armed_{false};
    std::atomic<bool> pid_fix_pending_{false};
    std::uint32_t pid_fix_address_ = 0;
    std::int32_t pid_fix_tid_ = 0;
};

}  // namespace armbat
