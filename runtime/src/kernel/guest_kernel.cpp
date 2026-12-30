// Modified for Throwback32: rt_sigqueueinfo (178) and rt_tgsigqueueinfo (363) deliver like tkill/tgkill, so bionic's crash handler can re-raise; a dropped kill/tkill/tgkill is logged; exit_group flushes the log, logs "guest exited code N at <frame>" and ends the process through the exit-group handler; full sigaction/rt_sigaction actions and old actions, per-thread sigprocmask/rt_sigprocmask, sigpending/rt_sigpending, rt_sigsuspend with its mask, sigreturn/rt_sigreturn and sigaltstack through guest_signal; clone() children inherit the mask; stat/lstat/fstat (106-108) write the kernel's 64-byte struct stat; ioctl RNDGETENTCNT on the random devices; the guest has a working directory (chdir 12, fchdir 133, getcwd 183) that every path call resolves a relative name against. pselect6 is 335 (was 400); select, pselect6 and ppoll copy fd sets through host words and write the time left back; select normalises microseconds of a second or more as Linux does and clamps a count past 65536; pselect6 and ppoll put their signal mask in place for the wait; /dev/ashmem (and /dev/ashmem<boot id>) is a close-on-exec memfd that fstat answers as the ashmem character device, and ASHMEM_SET_SIZE refuses a region that already has a size; CreateAshmemRegion makes the same region, sized, for ASharedMemory_create, and AshmemRegionSize answers ASharedMemory_getSize/setProt. mmap2 passes its protection, mprotect goes to GuestMemory::Protect (PROT_NONE faults), msync (144) to GuestMemory::Sync, personality keeps a persona that starts as PER_LINUX32, and /proc/self/maps (also by pid, thread-self and task/<tid>) is the guest's own view. A clone() without CLONE_VM and without an exit signal (a crash dumper's child) runs as a fake process through guest_ptrace: getpid/getppid, exit, close, wait4 (114) and ptrace (26) answer for it; /proc/self/auxv is the guest's auxiliary vector and /proc/self/task lists only guest threads. ftruncate (93) takes a 32-bit length and truncate64/ftruncate64 (193/194) read it from r2:r3 (was r1:r2, which gave EFBIG). setitimer (104) and getitimer (105) run through guest_itimer (alarm() is setitimer); every file mapping, small ones too, is registered as a guest module so exit and fault frames name it, and a mapping of a file's offset 0 arms the debug.armbat.probe code probes for that file. memfd_create (385) hands the guest a host memfd. The old getdents (141) repacks getdents64 entries into 32-bit linux_dirent records (Breakpad lists /proc/<pid>/task with it), and a crash dumper's child logs its first 64 failing calls. umask (60) is the host's process umask; getpriority/setpriority (96/97) go to the host; mincore (219) reports every page of a guest mapping resident; process_vm_readv (376) copies within this process. Debug switch debug.armbat.syscallerrors logs every failed call (not retries or waits) with the path it named, capped at 4000; set to 2 it also logs every successful open/openat with its path. The boot thread's set_tid_address arms a one-time fix of bionic's cached pid (the word after its main thread's tid), so the guest's getpid() is the process's pid, not the boot thread's tid (Firefox's IPC hello must match Java's Process.myPid()). recvmsg gives the host a control buffer sized from the guest's capacity instead of translating the guest's empty one, so SCM_RIGHTS descriptors arrive; received descriptors are tracked, ones the guest buffer cannot hold are closed. futex reads its fourth and fifth arguments per operation (a wake ignores them), so a three-argument wake from Rust no longer fails with EFAULT on stack junk. Private trap 0x102 answers a system property from the host's bionic for libthrowback32_props.so, with the ABI properties answered as the armeabi-v7a device the guest sees. The syscall counter and last call number are relaxed atomics (ThreadSanitizer, host build). pipe (42) is pipe2 without flags; flock (143) is the host's flock; mremap (163) goes to GuestMemory::Remap and moves the range's module name; getpgid/setpgid (132/57) keep process groups for the guest's own processes without changing the host's.
// Also: SetGuestLibraryPlaces: a PROT_NONE anonymous mmap without an address (the linker reserving a library) goes to the range of the library file of that size the thread has just read (ElfLoadSpan).
// Also: prctl PR_SET_NAME/PR_GET_NAME name the calling host thread; close_range (436) closes the guest's own descriptors (or marks them close-on-exec); copy_file_range (391) runs on the host with the guest's offsets; a logd record the guest's libc writes keeps its tag and priority; debug.armbat.netio logs each Internet socket's connect, SO_ERROR, sends, receives and close. inotify_init (316), inotify_init1 (360), inotify_add_watch (317) and inotify_rm_watch (318) run on the host.
// Also: epoll_wait/epoll_pwait serve a maxevents above 4096 as 4096 (the kernel may always return fewer) instead of refusing it, answer an unmapped event buffer with EFAULT, and log the first failures other than EINTR with what the descriptor is on the host.
// Also: the guest's epoll descriptors carry an fdsan owner tag while it holds them, their creation and the guest's close are logged with the guest frames, and a failed epoll_wait says whether the guest still holds the descriptor; dup2/dup3 answer the new descriptor, not 0.
// Also: rt_sigtimedwait (177) and the POSIX timer calls timer_create/settime/gettime/getoverrun/delete (257-261), served by guest_signal.cpp.
// Also: mknod/mknodat (14/324) cross the path mapping to the host's; Realm makes its notification FIFO with them.
// Also: a filesystem-named AF_UNIX socket the guest binds, connects or sends to lives in a short private host directory (SetSocketDirectory), named by a hash of the guest's name, and getsockname/getpeername/accept answer the guest's name again; a stale node there (nobody listening) is replaced on bind. The guest's own folders are on shared storage, whose paths pass the 108-byte sun_path limit and where an app cannot make socket nodes: Opera Mini's turboproxy bind failed and it tore its proxy down. getsockname/getpeername/accept copy at most the guest's buffer.
// Also: a FIFO the guest makes with mknod/mkfifo lives in a private host directory (SetFifoDirectory), named by a hash of the guest's path, and every later path call on that guest path reaches it (MapPath). Shared storage refuses FIFOs (EACCES): Netflix's Realm database could not make its notification pipe and the app never started.
// Also: utimensat (348) sets a file's times through the path mapping (bionic's utime, utimes, futimens and futimes all end in it).
// Also: a private file mapping goes through RedirectRefusedImports (refused_imports.h).
// Also: the timerfd calls answer under their ARM numbers (353/354; 351 is eventfd and 352 fallocate, which ran as timerfd calls) and their descriptors are the guest's to close; sched_getparam fills its answer; the rest of the 32-bit ARM table a program can reach (see "The rest of the 32-bit ARM table" in Dispatch), covered by tests/hard/syscalls.c; clock_gettime and clock_getres take the per-thread and per-process CPU clocks; clock_nanosleep writes the time left when it is interrupted, not when it is done; faccessat (334) has no flags argument, so a stray r3 is not one.
#include "armbat/guest_kernel.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <climits>
#include <csignal>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <mutex>
#include <map>
#include <set>
#include <unordered_map>
#include <vector>

#include <android/fdsan.h>
#include <android/log.h>

#include "armbat/log.h"
#include <arpa/inet.h>
#include <dirent.h>
#include <fcntl.h>
#include <linux/filter.h>
#include <linux/futex.h>
#include <net/if.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <sched.h>
#include <sys/epoll.h>
#include <sys/inotify.h>
#include <sys/eventfd.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/random.h>
#include <sys/resource.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <sys/sysmacros.h>
#include <sys/sysinfo.h>
#include <sys/sendfile.h>
#include <sys/times.h>
#include <sys/xattr.h>
#include <sys/time.h>
#include <sys/timerfd.h>
#include <sys/system_properties.h>
#include <sys/uio.h>
#include <sys/un.h>
#include <sys/utsname.h>
#include <unistd.h>
#include <utility>

#include "armbat/a32_machine.h"
#include "armbat/guest_abi.h"
#include "armbat/guest_arena.h"
#include "armbat/guest_modules.h"
#include "armbat/guest_pthread.h"
#include "armbat/guest_ptrace.h"
#include "armbat/guest_itimer.h"
#include "armbat/guest_signal.h"
#include "armbat/guest_stdio.h"
#include "armbat/linked_files.h"
#include "armbat/refused_imports.h"

#include "../hle/shadow_pages.h"

namespace armbat {
namespace {

constexpr std::uint32_t kSyscallSvc = 0;
constexpr std::uint32_t kMaxPath = 4096;
constexpr std::uint32_t kAtEmptyPath = 0x1000;

// clone() flags used by bionic's pthreads and by everything that wraps it.
constexpr std::uint32_t kCloneVm = 0x00000100;
constexpr std::uint32_t kCloneSetTls = 0x00080000;
constexpr std::uint32_t kCloneParentSettid = 0x00100000;
constexpr std::uint32_t kCloneChildCleartid = 0x00200000;
constexpr std::uint32_t kCloneChildSettid = 0x01000000;

// ARM private system calls share `svc #0` and live above the ordinary table.
constexpr std::uint32_t kArmNrBase = 0x0f0000;
constexpr std::uint32_t kArmNrCacheflush = kArmNrBase + 2;
constexpr std::uint32_t kArmNrSetTls = kArmNrBase + 5;
constexpr std::uint32_t kArmNrGetTls = kArmNrBase + 6;
// Armbat's own handshake with the bionic boot program.
constexpr std::uint32_t kArmbatBootReady = kArmNrBase + 0x100;
// A name lookup the guest cannot make itself: bionic asks netd, and a container
// has none. The guest's libarmbat_net.so carries the question out through this
// trap and receives the addresses packed by the host's resolver.
constexpr std::uint32_t kArmbatResolve = kArmNrBase + 0x101;
// A system property for the guest's libthrowback32_props.so (runtime/guest/
// props.c): r0 the name, r1/r2 the answer buffer (the serial, then the value and
// its NUL), r3 0 for the value __system_property_get gives, 1 for the whole value
// read_callback gives. Answers the value's length, or -ENOENT.
constexpr std::uint32_t kArmbatProperty = kArmNrBase + 0x102;

// The guest runs on a 32-bit ARM CPU, so its ABI properties name that CPU, as
// the Java side's Build fields do (GuestLauncher.presentGuestAbi): native code
// must not choose arm64 paths. Every other property is the host's own.
struct GuestAbiProperty {
    const char* name;
    const char* value;
};
constexpr GuestAbiProperty kGuestAbiProperties[] = {
    {"ro.product.cpu.abi", "armeabi-v7a"},
    {"ro.product.cpu.abilist", "armeabi-v7a,armeabi"},
    {"ro.product.cpu.abilist32", "armeabi-v7a,armeabi"},
    {"ro.product.cpu.abilist64", ""},
};

// The property as this process reads it; false when the host has none.
bool HostProperty(const std::string& name, bool full, std::string* value,
                  std::uint32_t* serial) {
    const prop_info* info = __system_property_find(name.c_str());
    *serial = info != nullptr ? __system_property_serial(info) : 0;
    for (const GuestAbiProperty& abi : kGuestAbiProperties) {
        if (name == abi.name) {
            static std::once_flag logged;
            std::call_once(logged, [] {
                ARMBAT_LOG_INFO("Armbat",
                                "properties: ro.product.cpu.abi, abilist, abilist32 and "
                                "abilist64 answer armeabi-v7a (the Build override), not the "
                                "host's");
            });
            *value = abi.value;
            return true;
        }
    }
    if (info == nullptr) {
        return false;
    }
    if (full) {
        struct Read {
            std::string* value;
            std::uint32_t* serial;
        } read{value, serial};
        __system_property_read_callback(
            info,
            [](void* cookie, const char*, const char* text, std::uint32_t text_serial) {
                auto* answer = static_cast<Read*>(cookie);
                *answer->value = text;
                *answer->serial = text_serial;
            },
            &read);
    } else {
        char buffer[PROP_VALUE_MAX] = {};
        __system_property_get(name.c_str(), buffer);
        *value = buffer;
    }
    return true;
}

// ARM uses the asm-generic syscall table, so these numbers are stable.
enum SyscallNumber : std::uint32_t {
    kSysExit = 1,
    kSysRead = 3,
    kSysWrite = 4,
    kSysOpen = 5,
    kSysClose = 6,
    kSysLseek = 19,
    kSysGetpid = 20,
    kSysGetuid = 24,
    kSysAccess = 33,
    kSysKill = 37,
    kSysDup = 41,
    kSysBrk = 45,
    kSysGetgid = 47,
    kSysGeteuid = 49,
    kSysGetegid = 50,
    kSysIoctl = 54,
    kSysFcntl = 55,
    kSysUmask = 60,
    kSysDup2 = 63,
    kSysGetppid = 64,
    kSysSigaction = 67,
    kSysSigsuspend = 72,
    kSysSigpending = 73,
    kSysSetrlimit = 75,
    // ARM kept the 32-bit `ugetrlimit` and bionic calls it directly, so a
    // guest that asks for a limit through `getrlimit` never reaches prlimit64.
    kSysUgetrlimit = 191,
    kSysGettimeofday = 78,
    kSysReadlink = 85,
    kSysMunmap = 91,
    kSysFtruncate = 93,
    kSysStat = 106,
    kSysLstat = 107,
    kSysFstat = 108,
    kSysUname = 122,
    kSysMprotect = 125,
    kSysSigprocmask = 126,
    kSysClone = 120,
    kSysSigreturn = 119,
    kSysReadv = 145,
    kSysWritev = 146,
    kSysPersonality = 136,
    kSysLlseek = 140,
    kSysSchedYield = 158,
    kSysNanosleep = 162,
    kSysPrctl = 172,
    kSysRtSigreturn = 173,
    kSysRtSigaction = 174,
    kSysRtSigprocmask = 175,
    kSysRtSigpending = 176,
    kSysRtSigtimedwait = 177,
    kSysRtSigsuspend = 179,
    kSysPread64 = 180,
    kSysPwrite64 = 181,
    kSysGetcwd = 183,
    kSysChdir = 12,
    kSysFchdir = 133,
    kSysSigaltstack = 186,
    kSysTkill = 238,
    kSysMmap2 = 192,
    kSysStat64 = 195,
    kSysLstat64 = 196,
    kSysFstat64 = 197,
    kSysFcntl64 = 221,
    kSysGettid = 224,
    kSysFutex = 240,
    kSysSchedGetaffinity = 242,
    kSysExitGroup = 248,
    kSysEpollCreate = 250,
    kSysEpollCtl = 251,
    kSysEpollWait = 252,
    kSysSetTidAddress = 256,
    kSysTimerCreate = 257,
    kSysTimerSettime = 258,
    kSysTimerGettime = 259,
    kSysTimerGetoverrun = 260,
    kSysTimerDelete = 261,
    kSysClockGettime = 263,
    kSysClockGetres = 264,
    kSysTgkill = 268,
    // Throwback32: bionic's crash handler re-raises a fatal signal with these
    // once it has written its report; ENOSYS left the crashed thread running.
    kSysRtSigqueueinfo = 178,
    kSysRtTgsigqueueinfo = 363,
    kSysSocket = 281,
    kSysConnect = 283,
    kSysOpenat = 322,
    kSysFstatat64 = 327,
    kSysReadlinkat = 332,
    kSysFaccessat = 334,
    kSysSetRobustList = 338,
    kSysEventfd2 = 356,
    kSysMemfdCreate = 385,
    kSysEpollCreate1 = 357,
    // Dropbox's file observer (InotifyError 38 without them). The events a
    // guest reads are the host's: struct inotify_event has the same layout on
    // both ABIs. inotify_init is only in the 32-bit table, as init1(0).
    kSysInotifyInit = 316,
    kSysInotifyAddWatch = 317,
    kSysInotifyRmWatch = 318,
    kSysInotifyInit1 = 360,
    kSysDup3 = 358,
    kSysPipe2 = 359,
    kSysPrlimit64 = 369,
    kSysGetrandom = 384,
    kSysCopyFileRange = 391,
    kSysCloseRange = 436,
    // A crash dumper's child waits for its tracees and the crashed thread waits
    // for the child (see guest_ptrace.h).
    kSysWait4 = 114,
    kSysSetitimer = 104,
    kSysGetitimer = 105,
    kSysPtrace = 26,

    // The rest of the file tree a game builds for itself -- its own directories,
    // saved worlds, options -- plus the 32-bit uid calls an old bionic asks for
    // and two scheduler queries whose answers are known. ARM borrows the unified
    // numbers for the *at family.
    kSysUnlink = 10,
    kSysChmod = 15,
    kSysRename = 38,
    kSysMkdir = 39,
    kSysMknod = 14,
    kSysRmdir = 40,
    kSysTruncate = 92,
    kSysFchmod = 94,
    kSysTruncate64 = 193,
    kSysFtruncate64 = 194,
    // leveldb makes a database durable by flushing the file it wrote and the
    // directory that holds it; a world cannot be created or saved without them.
    kSysSync = 36,
    kSysFsync = 118,
    kSysFdatasync = 148,
    kSysSchedPolicy = 157,
    kSysGetuid32 = 199,
    kSysGetgid32 = 200,
    kSysGeteuid32 = 201,
    kSysGetegid32 = 202,
    kSysSchedSetaffinity = 241,
    kSysMkdirat = 323,
    kSysMknodat = 324,
    kSysFchownat = 325,
    kSysUnlinkat = 328,
    kSysRenameat = 329,
    kSysLinkat = 330,
    kSysSymlinkat = 331,
    kSysFchmodat = 333,
    kSysUtimensat = 348,

    // The socket calls beside socket and connect: a game opens one even in
    // single player, to look for a LAN server while the menu loads.
    kSysBind = 282,
    kSysListen = 284,
    kSysAccept = 285,
    kSysGetsockname = 286,
    kSysGetpeername = 287,
    kSysSocketpair = 288,
    kSysSend = 289,
    kSysSendto = 290,
    kSysRecv = 291,
    kSysRecvfrom = 292,
    // An engine's network layer builds an iovec for everything it writes, and
    // bionic's own interface enumeration reads netlink replies through msghdr.
    // Without them the guest never learns its own address, which is the first
    // thing a LAN game asks for.
    kSysSendmsg = 296,
    kSysRecvmsg = 297,
    kSysShutdown = 293,
    kSysSetsockopt = 294,
    kSysGetsockopt = 295,
    kSysAccept4 = 366,

    // The calls a game's runtime reaches for next: the ones an engine needs to
    // sleep, wait on a descriptor, grow the allocator's arena, or query the
    // host's clock and memory.
    kSysGetrusage = 77,
    kSysSysinfo = 116,
    kSysSelect = 142,
    kSysPoll = 168,
    kSysGetdents64 = 217,
    kSysGetdents = 141,
    kSysMadvise = 220,
    kSysMsync = 144,
    // Throwback32: engines set their threads' priority, Gecko asks mincore
    // whether a page is mapped, and Unity's crash reporter reads its own memory.
    kSysGetpriority = 96,
    kSysSetpriority = 97,
    kSysMincore = 219,
    kSysProcessVmReadv = 376,
    kSysClockNanosleep = 265,
    kSysStatfs64 = 266,
    kSysFstatfs64 = 267,
    kSysSchedSetparam = 154,
    kSysSchedGetparam = 155,
    kSysSchedSetscheduler = 156,
    kSysSchedGetPriorityMax = 159,
    kSysSchedGetPriorityMin = 160,
    kSysPpoll = 336,
    // bionic has no epoll_wait syscall: its wrapper recomputes the sigset and
    // forwards to epoll_pwait. Anything built on bionic's epoll_wait -- Mono's
    // network thread, for one -- lands here instead of on 252.
    kSysEpollPwait = 346,
    kSysTimerfdCreate = 350,
    kSysEventfd = 351,
    kSysFallocate = 352,
    kSysTimerfdSettime = 353,
    kSysTimerfdGettime = 354,
    kSysPselect6 = 335,
    // Throwback32: UC Browser's analytics locks its files with flock, its
    // WebView's sqlite grows a mapped database with mremap, and its helper
    // process makes itself a daemon (pipe, setpgid). ENOSYS was no answer a
    // device gives for any of them.
    kSysPipe = 42,
    kSysSetpgid = 57,
    kSysGetpgid = 132,
    kSysFlock = 143,
    kSysMremap = 163,
    // Throwback32: the rest of the 32-bit ARM table a program can reach, by
    // bionic's own wrappers or by syscall().
    kSysCreat = 8,
    kSysLink = 9,
    kSysExecve = 11,
    kSysLchown = 16,
    kSysMount = 21,
    kSysSetuid = 23,
    kSysTimes = 43,
    kSysSetgid = 46,
    kSysAcct = 51,
    kSysUmount2 = 52,
    kSysChroot = 61,
    kSysGetpgrp = 65,
    kSysSetsid = 66,
    kSysSetreuid = 70,
    kSysSetregid = 71,
    kSysSethostname = 74,
    kSysSettimeofday = 79,
    kSysGetgroups = 80,
    kSysSetgroups = 81,
    kSysSymlink = 83,
    kSysSwapon = 87,
    kSysReboot = 88,
    kSysFchown = 95,
    kSysSyslog = 103,
    kSysSwapoff = 115,
    kSysSetdomainname = 121,
    kSysAdjtimex = 124,
    kSysInitModule = 128,
    kSysDeleteModule = 129,
    kSysQuotactl = 131,
    kSysGetsid = 147,
    kSysMlock = 150,
    kSysMunlock = 151,
    kSysMlockall = 152,
    kSysMunlockall = 153,
    kSysSchedRrGetInterval = 161,
    kSysSetresuid = 164,
    kSysGetresuid = 165,
    kSysSetresgid = 170,
    kSysGetresgid = 171,
    kSysChown = 182,
    kSysCapget = 184,
    kSysCapset = 185,
    kSysSendfile = 187,
    kSysLchown32 = 198,
    kSysSetreuid32 = 203,
    kSysSetregid32 = 204,
    kSysGetgroups32 = 205,
    kSysSetgroups32 = 206,
    kSysFchown32 = 207,
    kSysSetresuid32 = 208,
    kSysGetresuid32 = 209,
    kSysSetresgid32 = 210,
    kSysGetresgid32 = 211,
    kSysChown32 = 212,
    kSysSetuid32 = 213,
    kSysSetgid32 = 214,
    kSysSetfsuid32 = 215,
    kSysSetfsgid32 = 216,
    kSysPivotRoot = 218,
    kSysReadahead = 225,
    kSysSetxattr = 226,
    kSysLsetxattr = 227,
    kSysFsetxattr = 228,
    kSysGetxattr = 229,
    kSysLgetxattr = 230,
    kSysFgetxattr = 231,
    kSysListxattr = 232,
    kSysLlistxattr = 233,
    kSysFlistxattr = 234,
    kSysRemovexattr = 235,
    kSysLremovexattr = 236,
    kSysFremovexattr = 237,
    kSysSendfile64 = 239,
    kSysClockSettime = 262,
    kSysArmFadvise6464 = 270,
    kSysWaitid = 280,
    kSysIoprioSet = 314,
    kSysIoprioGet = 315,
    kSysUnshare = 337,
    kSysSplice = 340,
    kSysArmSyncFileRange = 341,
    kSysTee = 342,
    kSysVmsplice = 343,
    kSysGetcpu = 345,
    kSysPreadv = 361,
    kSysPwritev = 362,
    kSysPerfEventOpen = 364,
    kSysRecvmmsg = 365,
    kSysClockAdjtime = 372,
    kSysSyncfs = 373,
    kSysSendmmsg = 374,
    kSysSetns = 375,
    kSysFinitModule = 379,
    kSysRenameat2 = 382,
};

// The user and group every guest process runs as.
constexpr std::uint32_t kGuestId = 10000;

// An owner the guest names, for the host's chown: its own id is this process's.
uid_t HostOwner(std::uint32_t id) {
    return id == kGuestId ? ::getuid() : static_cast<uid_t>(id);
}

// The 16-bit id calls name "leave it" with 0xFFFF.
std::uint32_t WideId(std::uint32_t id) {
    return (id & 0xFFFFu) == 0xFFFFu ? 0xFFFFFFFFu : id & 0xFFFFu;
}

// Process groups as a device has them, without touching the host's: an app
// process leads its own group, and a child its clone() makes (a fake process,
// see guest_ptrace.h) stays in its parent's group until it calls setpgid, the
// first thing a daemon does. Only the groups a guest process set are kept.
std::mutex g_process_groups_mutex;
std::map<std::int32_t, std::int32_t> g_process_groups;

std::int32_t GuestSelfPid() {
    const std::int32_t fake = guest_ptrace::CurrentPid();
    return fake != 0 ? fake : static_cast<std::int32_t>(::getpid());
}

// The group of `pid` (one of the guest's processes), or 0 for a pid that is
// not the caller's own process nor the container.
std::int32_t GuestProcessGroup(std::int32_t pid) {
    const std::int32_t self = GuestSelfPid();
    const std::int32_t container = static_cast<std::int32_t>(::getpid());
    if (pid != self && pid != container) {
        return 0;
    }
    const std::lock_guard<std::mutex> lock(g_process_groups_mutex);
    if (const auto it = g_process_groups.find(pid); it != g_process_groups.end()) {
        return it->second;
    }
    if (pid == container) {
        return container;
    }
    // A child that never called setpgid is in its parent's group.
    const std::int32_t parent = guest_ptrace::CurrentParentPid();
    if (const auto it = g_process_groups.find(parent); it != g_process_groups.end()) {
        return it->second;
    }
    return container;
}

// select and pselect6 on guest fd sets. A guest set is an array of 32-bit
// words and the host's of 64-bit ones: the bits line up (both little-endian),
// but the host kernel reads and writes whole 64-bit words, so the sets are
// copied through host words and only the guest's (count + 31) / 32 words are
// read or written back -- a guest bitmap sized for its count ends there.
// The host kernel writes the time left into `timeout`, as the guest's does.
// Linux clamps a count past the descriptor table to its size instead of
// failing; 65536 is past any guest's table here.
int GuestSelect(GuestArena& arena, int count, const std::uint32_t (&sets)[3],
                struct timespec* timeout) {
    if (count < 0) {
        return -EINVAL;
    }
    count = std::min(count, 65536);
    const std::size_t guest_bytes = (static_cast<std::size_t>(count) + 31) / 32 * 4;
    const std::size_t host_words = (static_cast<std::size_t>(count) + 63) / 64;
    std::vector<std::uint64_t> host[3];
    for (int i = 0; i < 3; ++i) {
        if (sets[i] == 0) {
            continue;
        }
        if (guest_bytes != 0 && !arena.IsMapped(sets[i], guest_bytes)) {
            return -EFAULT;
        }
        host[i].assign(host_words + 1, 0);
        std::memcpy(host[i].data(), arena.Ptr(sets[i]), guest_bytes);
    }
    const long result = ::syscall(__NR_pselect6, count, host[0].empty() ? nullptr : host[0].data(),
                                  host[1].empty() ? nullptr : host[1].data(),
                                  host[2].empty() ? nullptr : host[2].data(), timeout, nullptr);
    if (result < 0) {
        return -errno;
    }
    for (int i = 0; i < 3; ++i) {
        if (!host[i].empty() && guest_bytes != 0) {
            std::memcpy(arena.Ptr(sets[i]), host[i].data(), guest_bytes);
        }
    }
    return static_cast<int>(result);
}

// The sigset of ppoll (pointer, size) and of pselect6 (the pair its sixth
// argument points at): 8 bytes, as for rt_sigprocmask. A null pointer leaves
// `mask` alone and means "no mask".
int ReadWaitMask(GuestArena& arena, std::uint32_t pointer, std::uint32_t size, std::uint64_t* mask) {
    if (pointer == 0) {
        return 0;
    }
    if (size != 8) {
        return -EINVAL;
    }
    if (!arena.IsMapped(pointer, 8)) {
        return -EFAULT;
    }
    std::memcpy(mask, arena.Ptr(pointer), 8);
    return 0;
}

// /dev/ashmem for the guest (see kSysOpen): a memfd, named so every copy of
// the descriptor (dup, fork-less passing) is still recognised through /proc.
constexpr const char* kAshmemDevice = "/dev/ashmem";
constexpr const char* kAshmemMemfdName = "armbat-ashmem";
constexpr std::uint32_t kAshmemIoctlType = 0x77;

// The device's own name, or the per-boot name newer libcutils opens
// (/dev/ashmem<boot id>).
bool IsAshmemDevicePath(const std::string& path) {
    const std::string_view device = kAshmemDevice;
    return path.compare(0, device.size(), device) == 0 &&
           path.find('/', device.size()) == std::string::npos;
}

// What a /proc path of this process names below its directory ("maps",
// "auxv", "task", ...): /proc/self, /proc/<pid>, /proc/thread-self, and
// /proc/<self or pid>/task/<tid> for the per-thread files. Empty when the path
// is not this process's. `per_thread` tells whether it went through a thread.
std::string ProcSelfEntry(const std::string& path, bool* per_thread = nullptr) {
    std::string_view rest(path);
    if (!rest.starts_with("/proc/")) {
        return {};
    }
    rest.remove_prefix(6);
    const auto take = [&rest] {
        const std::size_t slash = rest.find('/');
        const std::string_view part = rest.substr(0, slash);
        rest = slash == std::string_view::npos ? std::string_view{} : rest.substr(slash + 1);
        return part;
    };
    const std::string_view who = take();
    const std::string self = std::to_string(::getpid());
    if (who != "self" && who != "thread-self" && who != self) {
        return {};
    }
    bool thread = who == "thread-self";
    if (!thread && rest.starts_with("task/")) {
        rest.remove_prefix(5);
        take();
        thread = true;
    }
    while (rest.ends_with('/')) {
        rest.remove_suffix(1);
    }
    if (per_thread != nullptr) {
        *per_thread = thread;
    }
    return std::string(rest);
}

// A memfd holding `size` bytes, read from the start: how a generated /proc
// file is handed to the guest.
int MemfdWith(const char* name, const void* bytes, std::size_t size) {
    const int fd = static_cast<int>(::syscall(__NR_memfd_create, name, MFD_CLOEXEC));
    if (fd < 0) {
        return -errno;
    }
    const char* data = static_cast<const char*>(bytes);
    std::size_t written = 0;
    while (written < size) {
        const ssize_t count = ::write(fd, data + written, size - written);
        if (count <= 0) {
            break;
        }
        written += static_cast<std::size_t>(count);
    }
    ::lseek(fd, 0, SEEK_SET);
    return fd;
}

std::mutex g_auxv_mutex;
std::vector<std::uint8_t> g_auxv;

// /proc/<pid>/task opened by the guest: a host directory descriptor whose
// listing is the guest's threads as they were at open (see ProcessThreads).
struct TaskDirectory {
    std::vector<std::uint32_t> tids;
    std::size_t next = 0;
};
std::mutex g_task_dirs_mutex;
std::map<int, TaskDirectory> g_task_dirs;

// A linux_dirent64 record at `out`; its length, or 0 when it is longer than `room`.
std::size_t PutDirent(std::uint8_t* out, std::size_t room, std::uint64_t inode, std::int64_t offset,
                      std::uint8_t type, const std::string& name) {
    const std::size_t length = (19 + name.size() + 1 + 7) & ~std::size_t{7};
    if (length > room) {
        return 0;
    }
    std::memset(out, 0, length);
    const std::uint16_t reclen = static_cast<std::uint16_t>(length);
    std::memcpy(out, &inode, 8);
    std::memcpy(out + 8, &offset, 8);
    std::memcpy(out + 16, &reclen, 2);
    out[18] = type;
    std::memcpy(out + 19, name.c_str(), name.size() + 1);
    return length;
}

// linux_dirent64 records for a TaskDirectory: ".", "..", then one per thread.
std::int32_t ListTaskDirectory(TaskDirectory& directory, std::uint8_t* out, std::size_t room) {
    std::size_t used = 0;
    const std::size_t count = directory.tids.size() + 2;
    while (directory.next < count) {
        const std::size_t index = directory.next;
        const std::string name = index == 0   ? std::string(".")
                                 : index == 1 ? std::string("..")
                                              : std::to_string(directory.tids[index - 2]);
        const std::size_t length = PutDirent(out + used, room - used, index < 2 ? 1 : directory.tids[index - 2],
                                             static_cast<std::int64_t>(index + 1), DT_DIR, name);
        if (length == 0) {
            break;
        }
        used += length;
        ++directory.next;
    }
    if (used == 0 && directory.next < count) {
        return -EINVAL;  // the buffer cannot hold one entry
    }
    return static_cast<std::int32_t>(used);
}

// An expansion folder opened by the guest with files in it that are still
// elsewhere (linked_files.h). The host lists its own files, then these follow.
struct LinkedDirectory {
    std::vector<std::string> names;
    std::size_t next = 0;
};
std::mutex g_linked_dirs_mutex;
std::map<int, LinkedDirectory> g_linked_dirs;
std::atomic<bool> g_has_linked_dirs{false};

void ForgetLinkedDirectory(int fd) {
    if (g_has_linked_dirs.load(std::memory_order_acquire)) {
        const std::lock_guard lock(g_linked_dirs_mutex);
        g_linked_dirs.erase(fd);
        g_has_linked_dirs.store(!g_linked_dirs.empty(), std::memory_order_release);
    }
}

void KeepLinkedDirectory(int fd, const std::string& folder) {
    if (std::vector<std::string> names = linked_files::Unlisted(folder.c_str()); !names.empty()) {
        const std::lock_guard lock(g_linked_dirs_mutex);
        g_linked_dirs[fd] = LinkedDirectory{std::move(names), 0};
        g_has_linked_dirs.store(true, std::memory_order_release);
    } else {
        // Of the descriptor that had this number, when dup2() ended it.
        ForgetLinkedDirectory(fd);
    }
}

// rewinddir()
void RewindLinkedDirectory(int fd) {
    if (g_has_linked_dirs.load(std::memory_order_acquire)) {
        const std::lock_guard lock(g_linked_dirs_mutex);
        if (const auto found = g_linked_dirs.find(fd); found != g_linked_dirs.end()) {
            found->second.next = 0;
        }
    }
}

// getdents64 of the host descriptor `fd`, with the linked files at its end; -1 and errno.
long ListHostDirectory(int fd, void* out, std::size_t room) {
    const long result = ::syscall(SYS_getdents64, fd, out, room);
    if (result != 0 || !g_has_linked_dirs.load(std::memory_order_acquire)) {
        return result;
    }
    const std::lock_guard lock(g_linked_dirs_mutex);
    const auto found = g_linked_dirs.find(fd);
    if (found == g_linked_dirs.end()) {
        return 0;
    }
    LinkedDirectory& directory = found->second;
    std::size_t used = 0;
    while (directory.next < directory.names.size()) {
        const std::size_t length = PutDirent(static_cast<std::uint8_t*>(out) + used, room - used, 1,
                                             INT32_MAX, DT_REG, directory.names[directory.next]);
        if (length == 0) {
            break;
        }
        used += length;
        ++directory.next;
    }
    if (used == 0 && directory.next < directory.names.size()) {
        errno = EINVAL;
        return -1;
    }
    return static_cast<long>(used);
}

bool IsAbsolute(const std::string& path) { return !path.empty() && path[0] == '/'; }

// The persona of a 32-bit process on an arm64 kernel.
constexpr std::uint32_t kPerLinux32 = 0x0008;
std::atomic<std::uint32_t> g_persona{kPerLinux32};

bool IsAshmemFd(int fd) {
    char link[64];
    std::snprintf(link, sizeof(link), "/proc/self/fd/%d", fd);
    char target[64] = {};
    const ssize_t length = ::readlink(link, target, sizeof(target) - 1);
    static constexpr char kPrefix[] = "/memfd:armbat-ashmem";
    return length >= static_cast<ssize_t>(sizeof(kPrefix) - 1) &&
           std::memcmp(target, kPrefix, sizeof(kPrefix) - 1) == 0;
}

// The device of the guest's memfds, known once one exists; 0 before. fstat
// checks it first so an ordinary file costs no readlink.
std::atomic<dev_t> g_ashmem_dev{0};

bool IsAshmemStat(int fd, const struct stat& host) {
    const dev_t device = g_ashmem_dev.load(std::memory_order_relaxed);
    return device != 0 && S_ISREG(host.st_mode) && host.st_dev == device && IsAshmemFd(fd);
}

// A new ashmem region: the memfd every /dev/ashmem open and every
// ASharedMemory_create hands out. Close-on-exec always: the guest never execs,
// and a host-side exec must not inherit it. Returns the descriptor or -errno.
int OpenAshmemMemfd() {
    const int fd = static_cast<int>(::syscall(__NR_memfd_create, kAshmemMemfdName, MFD_CLOEXEC));
    if (fd < 0) {
        return -errno;
    }
    struct stat memfd {};
    if (::fstat(fd, &memfd) == 0) {
        g_ashmem_dev.store(memfd.st_dev, std::memory_order_relaxed);
    }
    return fd;
}

// fstat on an ashmem descriptor answers what the driver's does: a character
// device, size 0, with /dev/ashmem's device number. libcutils'
// __ashmem_is_ashmem compares exactly that with the descriptor it opened
// itself, which is also one of these; without it every ashmem call fails with
// ENOTTY. The host's own node gives the number when the app may see it.
void AsAshmemDevice(struct stat* host) {
    static const dev_t rdev = []() -> dev_t {
        struct stat device {};
        if (::stat(kAshmemDevice, &device) == 0 && S_ISCHR(device.st_mode) && device.st_rdev != 0) {
            return device.st_rdev;
        }
        return makedev(10, 58);  // a misc device, as ashmem is
    }();
    host->st_mode = S_IFCHR | 0666;
    host->st_rdev = rdev;
    host->st_size = 0;
    host->st_blocks = 0;
}

// The ashmem driver's ioctls (linux/ashmem.h) as the 32-bit guest encodes
// them, matched on their number; the size argument is the guest's 32-bit
// size_t. A memfd has no pinning or purging, so every range stays pinned and
// nothing is ever purged, which is what an ashmem region without memory
// pressure answers. The name only shows in /proc of a real device, so it is
// accepted and GET_NAME answers the driver's default.
std::int32_t AshmemIoctl(GuestArena& arena, int fd, std::uint32_t request, std::uint32_t argument) {
    constexpr std::int32_t kNotPurged = 0;
    constexpr std::int32_t kIsPinned = 1;
    switch (request & 0xffu) {
    case 1:  // ASHMEM_SET_NAME
        return 0;
    case 2: {  // ASHMEM_GET_NAME
        static constexpr char kDefault[] = "dev/ashmem";
        if (!arena.IsMapped(argument, sizeof(kDefault))) {
            return -EFAULT;
        }
        std::memcpy(arena.Ptr(argument), kDefault, sizeof(kDefault));
        return 0;
    }
    case 3:  // ASHMEM_SET_SIZE
        // The driver refuses a new size once the region is in use; here a
        // shrink would leave the guest's shared mapping past the end of the
        // memfd, and its next touch would be a host SIGBUS. A region whose
        // size is set is treated as in use.
        {
            struct stat file {};
            if (::fstat(fd, &file) != 0) {
                return -errno;
            }
            if (file.st_size != 0) {
                return -EINVAL;
            }
        }
        return ::ftruncate(fd, static_cast<off_t>(argument)) == 0 ? 0 : -errno;
    case 4: {  // ASHMEM_GET_SIZE
        struct stat file {};
        if (::fstat(fd, &file) != 0) {
            return -errno;
        }
        return static_cast<std::int32_t>(std::min<off_t>(file.st_size, INT32_MAX));
    }
    case 5:  // ASHMEM_SET_PROT_MASK
        return 0;
    case 6:  // ASHMEM_GET_PROT_MASK
        return PROT_READ | PROT_WRITE | PROT_EXEC;
    case 7:  // ASHMEM_PIN
        return kNotPurged;
    case 8:  // ASHMEM_UNPIN
        return 0;
    case 9:  // ASHMEM_GET_PIN_STATUS
        return kIsPinned;
    case 10:  // ASHMEM_PURGE_ALL_CACHES
        return 0;
    default:
        return -ENOTTY;
    }
}

std::int32_t ClampSize(ssize_t value) {
    return static_cast<std::int32_t>(std::min<ssize_t>(value, INT32_MAX));
}

GuestStat64 ToGuestStat64(const struct stat& host) {
    GuestStat64 guest{};
    guest.st_dev = static_cast<std::uint64_t>(host.st_dev);
    guest.st_ino_old = static_cast<std::uint32_t>(host.st_ino);
    guest.st_mode = static_cast<std::uint32_t>(host.st_mode);
    guest.st_nlink = static_cast<std::uint32_t>(host.st_nlink);
    guest.st_uid = static_cast<std::uint32_t>(host.st_uid);
    guest.st_gid = static_cast<std::uint32_t>(host.st_gid);
    guest.st_rdev = static_cast<std::uint64_t>(host.st_rdev);
    guest.st_size = static_cast<std::int64_t>(host.st_size);
    guest.st_blksize = static_cast<std::uint32_t>(host.st_blksize);
    guest.st_blocks = static_cast<std::uint64_t>(host.st_blocks);
    guest.atime = static_cast<std::int32_t>(host.st_atim.tv_sec);
    guest.atime_nsec = static_cast<std::uint32_t>(host.st_atim.tv_nsec);
    guest.mtime = static_cast<std::int32_t>(host.st_mtim.tv_sec);
    guest.mtime_nsec = static_cast<std::uint32_t>(host.st_mtim.tv_nsec);
    guest.ctime = static_cast<std::int32_t>(host.st_ctim.tv_sec);
    guest.ctime_nsec = static_cast<std::uint32_t>(host.st_ctim.tv_nsec);
    guest.st_ino = static_cast<std::uint64_t>(host.st_ino);
    return guest;
}

// The ARM kernel's original `struct stat` (arch/arm/include/uapi/asm/stat.h):
// 64 bytes, 16-bit ids, 32-bit inode and size. Only the raw stat (106),
// lstat (107) and fstat (108) calls use it; bionic itself calls the 64-bit
// ones. Writing the 104-byte layout here overruns a caller's 64-byte buffer.
struct GuestStatOld {
    std::uint32_t st_dev;
    std::uint32_t st_ino;
    std::uint16_t st_mode;
    std::uint16_t st_nlink;
    std::uint16_t st_uid;
    std::uint16_t st_gid;
    std::uint32_t st_rdev;
    std::uint32_t st_size;
    std::uint32_t st_blksize;
    std::uint32_t st_blocks;
    std::uint32_t atime;
    std::uint32_t atime_nsec;
    std::uint32_t mtime;
    std::uint32_t mtime_nsec;
    std::uint32_t ctime;
    std::uint32_t ctime_nsec;
    std::uint32_t unused4;
    std::uint32_t unused5;
};
static_assert(sizeof(GuestStatOld) == 64, "ARM kernel struct stat must be 64 bytes");
static_assert(offsetof(GuestStatOld, st_size) == 20, "ARM kernel stat st_size offset");

// The kernel's new_encode_dev(), which cp_new_stat() stores.
std::uint32_t EncodeGuestDev(dev_t device) {
    const std::uint32_t high = static_cast<std::uint32_t>(major(device));
    const std::uint32_t low = static_cast<std::uint32_t>(minor(device));
    return (low & 0xffu) | (high << 8) | ((low & ~0xffu) << 12);
}

// cp_new_stat(): what does not fit the old layout fails with EOVERFLOW, and
// ids above 16 bits read as the overflow id, 65534.
std::int32_t ToGuestStatOld(const struct stat& host, GuestStatOld* guest) {
    if (host.st_size > 0x7fffffff || host.st_ino > 0xffffffffu || host.st_nlink > 0xffffu) {
        return -EOVERFLOW;
    }
    const auto low_id = [](std::uint32_t id) -> std::uint16_t {
        return id > 0xffffu ? 65534 : static_cast<std::uint16_t>(id);
    };
    *guest = GuestStatOld{};
    guest->st_dev = EncodeGuestDev(host.st_dev);
    guest->st_ino = static_cast<std::uint32_t>(host.st_ino);
    guest->st_mode = static_cast<std::uint16_t>(host.st_mode);
    guest->st_nlink = static_cast<std::uint16_t>(host.st_nlink);
    guest->st_uid = low_id(static_cast<std::uint32_t>(host.st_uid));
    guest->st_gid = low_id(static_cast<std::uint32_t>(host.st_gid));
    guest->st_rdev = EncodeGuestDev(host.st_rdev);
    guest->st_size = static_cast<std::uint32_t>(host.st_size);
    guest->st_blksize = static_cast<std::uint32_t>(host.st_blksize);
    guest->st_blocks = static_cast<std::uint32_t>(host.st_blocks);
    guest->atime = static_cast<std::uint32_t>(host.st_atim.tv_sec);
    guest->atime_nsec = static_cast<std::uint32_t>(host.st_atim.tv_nsec);
    guest->mtime = static_cast<std::uint32_t>(host.st_mtim.tv_sec);
    guest->mtime_nsec = static_cast<std::uint32_t>(host.st_mtim.tv_nsec);
    guest->ctime = static_cast<std::uint32_t>(host.st_ctim.tv_sec);
    guest->ctime_nsec = static_cast<std::uint32_t>(host.st_ctim.tv_nsec);
    return 0;
}

// Stores `host` in the layout syscall `number` writes.
std::int32_t StoreGuestStat(GuestArena& arena, std::uint32_t number, std::uint32_t buffer,
                            const struct stat& host) {
    if (number == kSysStat || number == kSysLstat || number == kSysFstat) {
        if (!arena.IsMapped(buffer, sizeof(GuestStatOld))) {
            return -EFAULT;
        }
        GuestStatOld guest{};
        const std::int32_t result = ToGuestStatOld(host, &guest);
        if (result == 0) {
            std::memcpy(arena.Ptr(buffer), &guest, sizeof(guest));
        }
        return result;
    }
    if (!arena.IsMapped(buffer, sizeof(GuestStat64))) {
        return -EFAULT;
    }
    const GuestStat64 guest = ToGuestStat64(host);
    std::memcpy(arena.Ptr(buffer), &guest, sizeof(guest));
    return 0;
}

// The open flags whose numbers differ between processors. On an ARM host the two
// columns are the same.
struct OpenFlag {
    int guest;
    int host;
};
constexpr OpenFlag kOpenFlags[] = {
    {0x4000, O_DIRECTORY},
    {0x8000, O_NOFOLLOW},
    {0x10000, O_DIRECT},
#if defined(__x86_64__)
    {0x20000, 0x8000},  // O_LARGEFILE, which the 64-bit headers call 0
#else
    {0x20000, 0x20000},
#endif
};

int HostOpenFlags(std::uint32_t guest) {
    int host = static_cast<int>(guest) & ~0x3C000;
    for (const OpenFlag& flag : kOpenFlags) {
        host |= (static_cast<int>(guest) & flag.guest) != 0 ? flag.host : 0;
    }
    return host;
}

int GuestOpenFlags(int host) {
    int guest = host & ~0x3C000;
    for (const OpenFlag& flag : kOpenFlags) {
        guest |= (host & flag.host) != 0 ? flag.guest : 0;
    }
    return guest;
}

std::uint64_t Split64(std::uint32_t low, std::uint32_t high) {
    return static_cast<std::uint64_t>(low) | (static_cast<std::uint64_t>(high) << 32);
}

bool IsRegularFile(int fd) {
    struct stat host {};
    return ::fstat(fd, &host) == 0 && S_ISREG(host.st_mode);
}

// `read` on a regular file answers the whole request unless it reaches the end of
// the file. A guest is entitled to that: an application's files sit on ext4, but
// the archive it reads its own data from sits on shared storage, where the
// platform's FUSE layer caps every call at its max_read. Passing the short answer
// through hands the guest a buffer whose tail still holds whatever the heap had
// there. Unity 3.5 reads its APK that way -- one read per object -- and kept
// parsing the stale tail as mesh data until a heap pointer reached a string
// length and killed the loading thread. Answer regular files in full; pipes,
// sockets and ttys keep their own semantics, where a short answer is the answer.
ssize_t ReadFully(int fd, iovec* piece, int left, const off_t* offset) {
    const bool whole = IsRegularFile(fd);
    std::size_t done = 0;
    for (;;) {
        const ssize_t got = offset != nullptr
                                ? ::preadv(fd, piece, left, *offset + static_cast<off_t>(done))
                                : ::readv(fd, piece, left);
        if (!whole) {
            return got;
        }
        if (got < 0) {
            if (errno == EINTR) {
                continue;
            }
            return done == 0 ? -1 : static_cast<ssize_t>(done);
        }
        done += static_cast<std::size_t>(got);
        std::size_t moved = static_cast<std::size_t>(got);
        while (left != 0 && moved >= piece->iov_len) {
            moved -= piece->iov_len;
            ++piece;
            --left;
        }
        if (got == 0 || left == 0) {
            return static_cast<ssize_t>(done);
        }
        piece->iov_base = static_cast<char*>(piece->iov_base) + moved;
        piece->iov_len -= moved;
    }
}

// How much of `count` at `address` the guest actually mapped. A kernel copies a
// read into the caller's pages as it goes: a request that reaches the end of the
// file before it reaches an unmapped page succeeds with a short count, and only a
// copy that really has to step past the mapping fails with EFAULT. Rejecting the
// whole range up front -- what the container did -- turns every such call into an
// error the guest reads as "the file ended here", and a loader that trusts its
// own size stops at that point without a fault, a log line or a crash.
std::uint32_t MappedPrefix(const GuestArena& arena, std::uint32_t address,
                           std::uint32_t count) {
    if (count == 0) {
        return 0;
    }
    if (!arena.IsMapped(address, 1)) {
        return 0;
    }
    const std::uint64_t room = arena.MappedEnd(address) - address;
    return static_cast<std::uint32_t>(
        std::min<std::uint64_t>(room, static_cast<std::uint64_t>(count)));
}

// `length` bytes at guest `address` for a host call. Where the guest has no
// memory the host has none either (GuestArena), so the kernel itself stops
// there: with the bytes moved so far, or with EFAULT when there are none.
iovec HostPiece(GuestArena& arena, std::uint32_t address, std::uint32_t length) {
    return {arena.Ptr(address), static_cast<std::size_t>(std::min<std::uint64_t>(length, arena.Size() - address))};
}

// The pieces as the host kernel may touch them. Mapped Vulkan memory can be
// page tracked (shadow_pages.h): its pages are protected, and the kernel
// answers EFAULT where the guest's own access would fault and go on. Such parts
// go through a buffer here, and this thread copies them, with those faults.
// Opening the pages for the call instead would not hold: another thread's
// submit protects them again, also while the call waits for data, and a
// datagram or an eventfd's count that hits EFAULT is gone, so asking again is
// no way out either. Pieces without tracked bytes stay as they are.
class KernelPieces {
public:
    // `fills`: the call writes to the pieces, and Done() hands it to the guest.
    KernelPieces(GuestArena& arena, iovec* pieces, std::size_t count, bool fills)
        : arena_(arena), pieces_(pieces), count_(count), fills_(fills) {
        std::size_t at = 0;  // of the whole transfer
        for (std::size_t i = 0; i < count; ++i) {
            auto* data = static_cast<std::byte*>(pieces[i].iov_base);
            std::size_t left = pieces[i].iov_len;
            std::size_t before = 0;
            std::size_t tracked = 0;
            while (shadow_pages::FindTracked(data, left, &before, &tracked)) {
                if (pieces_ == pieces) {
                    split_.reserve(count + 2);
                    split_.assign(pieces, pieces + i);
                    pieces_ = nullptr;
                }
                Add(data, before);
                Lend(data + before, tracked, at + before);
                data += before + tracked;
                at += before + tracked;
                left -= before + tracked;
            }
            if (pieces_ != pieces) {
                Add(data, left);
            }
            at += left;
        }
        if (pieces_ != pieces) {
            pieces_ = split_.data();
            count_ = split_.size();
        }
    }
    ~KernelPieces() {
        for (const Lent& lent : lent_) {
            ::munmap(lent.map, lent.map_length);
        }
    }
    KernelPieces(const KernelPieces&) = delete;
    KernelPieces& operator=(const KernelPieces&) = delete;

    iovec* Data() { return pieces_; }
    int Count() const { return static_cast<int>(count_); }

    // After the call moved `result` bytes (or failed, errno set): the guest gets
    // what the kernel wrote. Returns `result`.
    ssize_t Done(ssize_t result) {
        for (const Lent& lent : lent_) {
            if (!fills_ || result <= static_cast<ssize_t>(lent.at)) {
                break;
            }
            const std::size_t length = std::min(lent.length, static_cast<std::size_t>(result) - lent.at);
            // The guest may have freed it while the call waited.
            if (!arena_.IsMapped(static_cast<std::uint32_t>(lent.guest - arena_.Ptr(0)), length)) {
                errno = EFAULT;
                return -1;
            }
            std::memcpy(lent.guest, lent.host, length);
        }
        return result;
    }

private:
    struct Lent {
        std::byte* guest;
        std::byte* host;
        std::size_t length;
        std::size_t at;
        void* map;
        std::size_t map_length;
    };

    void Add(std::byte* data, std::size_t length) {
        if (length != 0) {
            split_.push_back({data, length});
        }
    }

    // A mapping of its own: only the pages the call reaches cost memory, a pipe
    // may keep them after vmsplice, and the buffer sits in its page as the
    // guest's does, which O_DIRECT files ask for.
    void Lend(std::byte* guest, std::size_t length, std::size_t at) {
        const std::size_t skew = reinterpret_cast<std::uintptr_t>(guest) % shadow_pages::PageSize();
        void* const map = ::mmap(nullptr, skew + length, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        std::byte* host = guest;  // without memory the kernel's EFAULT stands
        if (map != MAP_FAILED) {
            host = static_cast<std::byte*>(map) + skew;
            if (!fills_) {
                std::memcpy(host, guest, length);
            }
            lent_.push_back({guest, host, length, at, map, skew + length});
        }
        Add(host, length);
    }

    GuestArena& arena_;
    iovec* pieces_;
    std::size_t count_;
    const bool fills_;
    std::vector<Lent> lent_;
    std::vector<iovec> split_;
};

std::int32_t ReadInto(int fd, GuestArena& arena, iovec* pieces, std::size_t count, const off_t* offset) {
    KernelPieces host(arena, pieces, count, true);
    const ssize_t result = host.Done(ReadFully(fd, host.Data(), host.Count(), offset));
    return result < 0 ? -errno : ClampSize(result);
}

// The guest's 32-bit `struct epoll_event`: 4 bytes of events and an 8-byte
// union aligned to 8, so 16 bytes with padding.
struct GuestEpollEvent {
    std::uint32_t events;
    std::uint32_t pad;
    std::uint64_t data;
};

static_assert(sizeof(GuestEpollEvent) == 16, "32-bit epoll_event must be 16 bytes");

// The guest's epoll descriptors, each with the code that created it. The
// descriptor table is the host process's as well, so an epoll descriptor
// closed under the guest (by host code, or by a stale close in the guest) has
// its number taken by the next open anywhere in the process, and the loop's
// next epoll_wait meets a stranger: libev then aborts. While the guest holds
// one it carries an fdsan owner tag, so a close that does not come through the
// guest's own close() is stopped by fdsan with the closer's stack; creation and
// the guest's own close are logged with the guest frames.
std::mutex g_epoll_mutex;
std::map<int, std::string> g_epoll_fds;  // descriptor -> who created it
std::atomic<unsigned> g_epoll_traces{0};

std::uint64_t EpollOwnerTag() {
    return android_fdsan_create_owner_tag(ANDROID_FDSAN_OWNER_TYPE_GENERIC_00,
                                          0x45504f4cull);  // "EPOL"
}

// The syscall stub is a leaf: its caller is in lr. The words above sp that
// look like return addresses follow (some may be stale).
std::string GuestCaller(A32Machine& machine) {
    std::string text = "tid " + std::to_string(::gettid()) + " at " +
                       DescribeGuestAddress(machine.Reg(14) & ~1u) + ", stack:";
    for (std::uint32_t address : machine.GuestReturnAddresses(machine.Reg(13), 0x800)) {
        text += " " + DescribeGuestAddress(address);
        if (text.size() > 400) {
            break;
        }
    }
    return text;
}

void AdoptGuestEpoll(int fd, A32Machine& caller) {
    std::string creator = GuestCaller(caller);
    android_fdsan_exchange_owner_tag(fd, 0, EpollOwnerTag());
    if (g_epoll_traces.fetch_add(1) < 48) {
        ARMBAT_LOG_INFO("Armbat", "epoll: fd=%d created by %s", fd, creator.c_str());
    }
    const std::lock_guard lock(g_epoll_mutex);
    g_epoll_fds[fd] = std::move(creator);
}

// The guest gives up `fd` (close, or a dup2 onto it): an epoll descriptor
// loses its tag, and the release is logged with who does it.
void ReleaseGuestEpoll(int fd, A32Machine& caller, const char* how) {
    std::string creator;
    {
        const std::lock_guard lock(g_epoll_mutex);
        const auto found = g_epoll_fds.find(fd);
        if (found == g_epoll_fds.end()) {
            return;
        }
        creator = std::move(found->second);
        g_epoll_fds.erase(found);
    }
    // A descriptor someone else closed under the guest no longer has the tag;
    // only this one's own tag is handed back.
    if (android_fdsan_get_owner_tag(fd) == EpollOwnerTag()) {
        android_fdsan_exchange_owner_tag(fd, EpollOwnerTag(), 0);
    }
    if (g_epoll_traces.fetch_add(1) < 48) {
        ARMBAT_LOG_INFO("Armbat", "epoll: fd=%d %s by %s (created by %s)", fd, how,
                        GuestCaller(caller).c_str(), creator.c_str());
    }
}

// A failed epoll_wait is fatal to most event loops (libev aborts on anything
// but EINTR), and the guest's own report of it rarely says why. The first few
// failures name the descriptor, what it is on the host now, whether the guest
// still holds it as an epoll descriptor, and the answer.
void LogEpollWaitFailure(int fd, int max_events, std::uint32_t events, int timeout, int error) {
    static std::atomic<unsigned> logged{0};
    if (logged.fetch_add(1) >= 8) {
        return;
    }
    char link[64];
    std::snprintf(link, sizeof(link), "/proc/self/fd/%d", fd);
    char target[128] = {};
    if (::readlink(link, target, sizeof(target) - 1) < 0) {
        std::snprintf(target, sizeof(target), "not open");
    }
    std::string held = "not an epoll descriptor the guest holds";
    {
        const std::lock_guard lock(g_epoll_mutex);
        const auto found = g_epoll_fds.find(fd);
        if (found != g_epoll_fds.end()) {
            held = "the guest's epoll descriptor, created by " + found->second;
        }
    }
    ARMBAT_LOG_WARN("Armbat",
                    "epoll_wait: fd=%d (%s) events=0x%08x max=%d timeout=%d -> %s; %s", fd,
                    target, events, max_events, timeout, std::strerror(error), held.c_str());
}

// The guest's 32-bit struct msghdr: every pointer is 32 bits and every length is
// a 32-bit size_t, so the structure cannot be handed to the host as it stands.
struct GuestMsghdr {
    std::uint32_t name;
    std::uint32_t name_length;
    std::uint32_t iov;
    std::uint32_t iov_length;
    std::uint32_t control;
    std::uint32_t control_length;
    std::uint32_t flags;
};

static_assert(sizeof(GuestMsghdr) == 28, "32-bit msghdr must be 28 bytes");

// Ancillary data framing differs between the two ABIs: the guest's cmsghdr is
// three words with a 4-byte aligned payload, the host's is a 64-bit length, two
// ints and an 8-byte aligned payload. The payload itself (SO_TIMESTAMP,
// IP_PKTINFO) is byte-identical, so only the framing is rebuilt.
constexpr std::size_t kGuestCmsgHeader = 12;
constexpr std::size_t kHostCmsgHeader = 16;
// A message with more segments than this is not a game's write path but a broken
// length; refusing keeps the allocation bounded.
constexpr std::uint32_t kMaxIoVecs = 1024;
// A receive's host control buffer: every descriptor one message can carry (253)
// and the few small records beside them. The guest's own room cuts it.
constexpr std::size_t kHostControl = 8 * 1024;

std::size_t AlignUp(std::size_t value, std::size_t alignment) {
    return (value + alignment - 1) & ~(alignment - 1);
}

// The guest's pieces for a host call (HostPiece): 0 or the call's error.
std::int32_t HostPieces(GuestArena& arena, std::uint32_t iov, std::uint32_t count, std::vector<iovec>& host) {
    if (count > kMaxIoVecs) {
        return -EINVAL;
    }
    if (count != 0 && !arena.IsMapped(iov, count * sizeof(GuestIoVec))) {
        return -EFAULT;
    }
    host.resize(count);
    for (std::uint32_t index = 0; index < count; ++index) {
        GuestIoVec guest{};
        std::memcpy(&guest, arena.Ptr(iov + index * sizeof(GuestIoVec)), sizeof(guest));
        if (guest.length > INT32_MAX) {
            return -EINVAL;
        }
        host[index] = HostPiece(arena, guest.base, guest.length);
    }
    return 0;
}

// A send's control data in the host's framing: 0 or the call's error.
std::int32_t BuildHostControl(GuestArena& arena, std::uint32_t control, std::uint32_t length,
                              std::vector<char>& host) {
    host.clear();
    if (length == 0) {
        return 0;
    }
    if (!arena.IsMapped(control, length)) {
        return -EFAULT;
    }
    const char* guest = reinterpret_cast<const char*>(arena.Ptr(control));
    std::size_t offset = 0;
    while (offset < length) {
        // Bytes left over are a message too, and a broken one.
        if (length - offset < kGuestCmsgHeader) {
            return -EINVAL;
        }
        std::uint32_t guest_length = 0;
        std::int32_t level = 0;
        std::int32_t type = 0;
        std::memcpy(&guest_length, guest + offset, sizeof(guest_length));
        if (guest_length < kGuestCmsgHeader || guest_length > length - offset) {
            return -EINVAL;
        }
        std::memcpy(&level, guest + offset + 4, sizeof(level));
        std::memcpy(&type, guest + offset + 8, sizeof(type));
        const std::size_t data_length = guest_length - kGuestCmsgHeader;
        const std::size_t start = AlignUp(host.size(), 8);
        host.resize(start + kHostCmsgHeader + data_length);
        auto* header = reinterpret_cast<cmsghdr*>(host.data() + start);
        header->cmsg_len = kHostCmsgHeader + data_length;
        header->cmsg_level = level;
        header->cmsg_type = type;
        std::memcpy(host.data() + start + kHostCmsgHeader, guest + offset + kGuestCmsgHeader,
                    data_length);
        offset += AlignUp(guest_length, 4);
    }
    return 0;
}

// Turns the host's ancillary data back into the guest's framing, as the kernel
// writes it for a 32-bit program: what does not fit is cut and *truncated set,
// and of the passed descriptors the guest gets as many as fit. `passed` hears
// of each descriptor and whether the guest got it. Returns the bytes used.
std::uint32_t BuildGuestControl(GuestArena& arena, const void* control, std::size_t length,
                                std::uint32_t destination, std::uint32_t capacity, bool* truncated,
                                const std::function<void(int fd, bool delivered)>& passed) {
    *truncated = false;
    const char* host = static_cast<const char*>(control);
    char* guest = reinterpret_cast<char*>(arena.Ptr(destination));
    std::size_t written = 0;
    for (std::size_t offset = 0; offset + kHostCmsgHeader <= length;) {
        const auto* header = reinterpret_cast<const cmsghdr*>(host + offset);
        if (header->cmsg_len < kHostCmsgHeader || offset + header->cmsg_len > length) {
            break;
        }
        const char* data = host + offset + kHostCmsgHeader;
        std::size_t data_length = header->cmsg_len - kHostCmsgHeader;
        offset += AlignUp(static_cast<std::size_t>(header->cmsg_len), 8);
        const bool socket_level = header->cmsg_level == SOL_SOCKET;
        const std::size_t left = capacity - written;
        std::size_t room = left < kGuestCmsgHeader ? 0 : left - kGuestCmsgHeader;
        if (socket_level && header->cmsg_type == SCM_RIGHTS) {
            room &= ~(sizeof(int) - 1);
            for (std::size_t at = 0; at + sizeof(int) <= data_length; at += sizeof(int)) {
                int fd = -1;
                std::memcpy(&fd, data + at, sizeof(fd));
                passed(fd, at + sizeof(int) <= room);
            }
            if (room == 0) {
                *truncated = true;
                continue;
            }
        } else if (left < kGuestCmsgHeader) {
            *truncated = true;
            continue;
        }
        // The times of SO_TIMESTAMP, SO_TIMESTAMPNS and SO_TIMESTAMPING are
        // pairs of longs.
        std::int32_t times[6];
        if (socket_level && (header->cmsg_type == SO_TIMESTAMP || header->cmsg_type == SO_TIMESTAMPNS ||
                             header->cmsg_type == SO_TIMESTAMPING)) {
            std::int64_t wide[6] = {};
            data_length = std::min(data_length, sizeof(wide));
            std::memcpy(wide, data, data_length);
            std::copy(std::begin(wide), std::end(wide), times);
            data = reinterpret_cast<const char*>(times);
            data_length /= 2;
        }
        const std::size_t copied = std::min(data_length, room);
        *truncated = *truncated || copied != data_length;
        const auto guest_length = static_cast<std::uint32_t>(kGuestCmsgHeader + copied);
        const std::int32_t level = header->cmsg_level;
        const std::int32_t type = header->cmsg_type;
        std::memcpy(guest + written, &guest_length, sizeof(guest_length));
        std::memcpy(guest + written + 4, &level, sizeof(level));
        std::memcpy(guest + written + 8, &type, sizeof(type));
        std::memcpy(guest + written + kGuestCmsgHeader, data, copied);
        written += std::min(left, AlignUp(guest_length, 4));
    }
    return static_cast<std::uint32_t>(written);
}

// An address the guest gives a call: 0 or the call's error.
std::int32_t LoadSockaddr(const GuestArena& arena, std::uint32_t address, std::uint32_t length,
                          sockaddr_storage* host) {
    if (length > sizeof(*host)) {
        return -EINVAL;
    }
    if (length != 0 && !arena.IsMapped(address, length)) {
        return -EFAULT;
    }
    std::memcpy(host, arena.Ptr(address), length);
    return 0;
}

// An address a call gives the guest: as much as fits its buffer, then the
// address's own length, which tells the guest what was cut.
std::int32_t StoreSockaddr(GuestArena& arena, const sockaddr_storage& host, socklen_t length,
                           std::uint32_t address, std::uint32_t length_address) {
    std::int32_t room = 0;
    if (!arena.IsMapped(length_address, sizeof(room))) {
        return -EFAULT;
    }
    std::memcpy(&room, arena.Ptr(length_address), sizeof(room));
    if (room < 0) {
        return -EINVAL;
    }
    const std::uint32_t copied = std::min<std::uint32_t>(static_cast<std::uint32_t>(room), length);
    if (copied != 0 && !arena.IsMapped(address, copied)) {
        return -EFAULT;
    }
    std::memcpy(arena.Ptr(address), &host, copied);
    std::memcpy(arena.Ptr(length_address), &length, sizeof(length));
    return 0;
}


// The machine whose thread is inside a syscall right now. Handlers that act on
// thread state (clone, TLS, cache flush) must use this one, not the machine the
// guest was started with.
thread_local A32Machine* t_calling_machine = nullptr;

// The syscall running on this host thread has asked its machine to stop. It has
// to be per thread: all guest threads share one kernel object, so a shared flag
// is cleared by the next thread that enters a syscall. When that happens to an
// exit(), the guest walks on past its own exit into bionic's stack-teardown
// code and unmaps a thread struct another thread is joining -- the world-load
// hang. bionic's _exit has no code after it that is meant to run.
thread_local bool t_halt_requested = false;

// The word Linux clears and wakes when this host thread's guest thread exits
// (CLONE_CHILD_CLEARTID); bionic's pthread_join waits for exactly that. The
// guest can move it or take it back with set_tid_address.
thread_local std::uint32_t t_thread_clear_tid = 0;

// The word clone() named: a join may wait on it whatever happened since.
thread_local std::uint32_t t_thread_join_tid = 0;

// SetGuestLibraryPlaces: each file's range, and those of the files the calling
// host thread has mapped a piece of and not reserved yet. A table is never
// freed or changed: other threads may be reading it.
struct LibraryPlace {
    std::uint32_t address;
    std::uint32_t size;
};
using LibraryPlaces = std::unordered_map<std::string, LibraryPlace>;
std::atomic<const LibraryPlaces*> g_library_places{nullptr};
thread_local std::vector<LibraryPlace> t_places_read;

A32Machine& CallingMachine(A32Machine& fallback) {
    return t_calling_machine != nullptr ? *t_calling_machine : fallback;
}

// Threads parked in futex right now. A wait that outlives a few seconds is
// either a deadlock or a wakeup the container lost, and the table says who else
// is parked and on what.
//
// The table is a fixed array of slots that a waiting thread claims for itself,
// not a locked list: a condition variable wait is not rare in a game (every
// queued task on a worker pool is one), and the previous push_back/erase under a
// process-wide mutex made every one of them serialise against every other
// thread's wait and wakeup. A slot carries only what the dump prints; the stack
// of the parked thread is looked up by tid when the dump is taken, so nothing
// here points at a machine that could go away.
constexpr std::size_t kFutexSlots = 256;

struct FutexSlot {
    std::atomic<std::uint32_t> tid{0};  // 0 while the slot is free
    std::atomic<std::uint32_t> address{0};
    std::atomic<std::uint32_t> expected{0};
    std::atomic<std::uint32_t> operation{0};
    std::atomic<std::uint32_t> sp{0};
    std::atomic<std::uint64_t> since{0};  // steady-clock nanoseconds, 0 while unfilled
    // A park is reported once. The log quota is per process, and the guest's own
    // output shares it: repeating the same idle-pool line every few seconds
    // pushes the engine's log out of the buffer, which is worse than silence.
    std::atomic<bool> reported{false};
};

FutexSlot g_futex_slots[kFutexSlots];
thread_local int t_futex_slot = -1;

std::uint64_t SteadyNanos() {
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                          std::chrono::steady_clock::now().time_since_epoch())
                                          .count());
}

void FutexWaitBegin(std::uint32_t address, std::int32_t expected, int operation, A32Machine& machine) {
    if (t_futex_slot >= 0) {
        return;  // the outer wait is the one worth reporting
    }
    const std::uint32_t tid = static_cast<std::uint32_t>(::gettid());
    const std::size_t start = tid % kFutexSlots;
    for (std::size_t probe = 0; probe < kFutexSlots; ++probe) {
        const std::size_t index = (start + probe) % kFutexSlots;
        FutexSlot& slot = g_futex_slots[index];
        std::uint32_t empty = 0;
        if (!slot.tid.compare_exchange_strong(empty, tid, std::memory_order_acquire,
                                              std::memory_order_relaxed)) {
            continue;
        }
        slot.address.store(address, std::memory_order_relaxed);
        slot.expected.store(static_cast<std::uint32_t>(expected), std::memory_order_relaxed);
        slot.operation.store(static_cast<std::uint32_t>(operation), std::memory_order_relaxed);
        slot.sp.store(machine.Reg(13), std::memory_order_relaxed);
        slot.reported.store(false, std::memory_order_relaxed);
        // Last: a slot without a start time is skipped by the dump, so a reader
        // never sees a half-filled record.
        slot.since.store(SteadyNanos(), std::memory_order_release);
        t_futex_slot = static_cast<int>(index);
        return;
    }
    // A full table costs the dump one thread, never the wait.
}

void FutexWaitEnd() {
    if (t_futex_slot < 0) {
        return;
    }
    FutexSlot& slot = g_futex_slots[static_cast<std::size_t>(t_futex_slot)];
    t_futex_slot = -1;
    slot.since.store(0, std::memory_order_relaxed);
    slot.address.store(0, std::memory_order_relaxed);
    slot.expected.store(0, std::memory_order_relaxed);
    slot.operation.store(0, std::memory_order_relaxed);
    slot.sp.store(0, std::memory_order_relaxed);
    slot.reported.store(false, std::memory_order_relaxed);
    // Release the slot only after everything else is cleared, so the next thread
    // to claim it cannot race with the clears.
    slot.tid.store(0, std::memory_order_release);
}

// Debug switch debug.armbat.netio: the life of every Internet socket -- the
// address it connects to, the connect result (SO_ERROR), each send and
// receive with its size and first bytes, shutdown and close. A guest that
// retries one HTTPS request forever (Critical Ops pings its server every 15 s
// and never leaves the boot screen) says nothing of why; the first bytes tell
// a TLS handshake (0x16), an alert (0x15) and application data (0x17) apart,
// and the sizes show whether an answer came at all. Capped.
void TraceNet(GuestArena& arena, std::uint32_t number, const std::uint32_t* args,
              std::int32_t result) {
    static const bool enabled = [] {
        const std::string value = LogSwitch("debug.armbat.netio");
        return !value.empty() && value[0] != '0';
    }();
    if (!enabled) {
        return;
    }
    static std::mutex mutex;
    static std::set<int> sockets;
    static std::atomic<unsigned> logged{0};
    const int fd = static_cast<int>(args[0]);
    {
        const std::lock_guard lock(mutex);
        if (number == kSysSocket) {
            if (result >= 0 && (args[0] == AF_INET || args[0] == AF_INET6)) {
                sockets.insert(result);
            } else {
                return;
            }
        } else if (sockets.count(fd) == 0) {
            return;
        } else if (number == kSysClose && result == 0) {
            sockets.erase(fd);
        }
    }
    if (logged.fetch_add(1, std::memory_order_relaxed) >= 6000) {
        return;
    }
    // The first bytes a send or a receive moved.
    const auto head = [&arena](std::uint32_t buffer, std::int32_t moved) {
        std::string text;
        const std::uint32_t count = moved > 0 ? std::min<std::uint32_t>(moved, 8) : 0;
        if (count == 0 || !arena.IsMapped(buffer, count)) {
            return text;
        }
        const auto* bytes = reinterpret_cast<const std::uint8_t*>(arena.Ptr(buffer));
        text = " head=";
        for (std::uint32_t index = 0; index < count; ++index) {
            char hex[4];
            std::snprintf(hex, sizeof(hex), "%02x", bytes[index]);
            text += hex;
        }
        return text;
    };
    switch (number) {
        case kSysSocket:
            ARMBAT_LOG_INFO("Armbat", "net: socket fd=%d family=%u type=0x%x", result, args[0],
                            args[1]);
            break;
        case kSysConnect: {
            char text[INET6_ADDRSTRLEN] = "?";
            unsigned port = 0;
            if (arena.IsMapped(args[1], sizeof(sockaddr_in6)) || arena.IsMapped(args[1], sizeof(sockaddr_in))) {
                const auto* address = reinterpret_cast<const sockaddr*>(arena.Ptr(args[1]));
                if (address->sa_family == AF_INET && args[2] >= sizeof(sockaddr_in)) {
                    const auto* in = reinterpret_cast<const sockaddr_in*>(address);
                    ::inet_ntop(AF_INET, &in->sin_addr, text, sizeof(text));
                    port = ntohs(in->sin_port);
                } else if (address->sa_family == AF_INET6 && args[2] >= sizeof(sockaddr_in6)) {
                    const auto* in6 = reinterpret_cast<const sockaddr_in6*>(address);
                    ::inet_ntop(AF_INET6, &in6->sin6_addr, text, sizeof(text));
                    port = ntohs(in6->sin6_port);
                }
            }
            ARMBAT_LOG_INFO("Armbat", "net: connect fd=%d %s port %u -> %d", fd, text, port, result);
            break;
        }
        case kSysGetsockopt:
            if (args[1] == SOL_SOCKET && args[2] == SO_ERROR && result == 0 &&
                arena.IsMapped(args[3], sizeof(std::int32_t))) {
                std::int32_t error = 0;
                std::memcpy(&error, arena.Ptr(args[3]), sizeof(error));
                ARMBAT_LOG_INFO("Armbat", "net: SO_ERROR fd=%d = %d", fd, error);
            }
            break;
        case kSysSend:
        case kSysSendto:
        case kSysWrite:
            ARMBAT_LOG_INFO("Armbat", "net: send fd=%d len=%u -> %d%s", fd, args[2], result,
                            head(args[1], result).c_str());
            break;
        case kSysRecv:
        case kSysRecvfrom:
        case kSysRead:
            ARMBAT_LOG_INFO("Armbat", "net: recv fd=%d len=%u -> %d%s", fd, args[2], result,
                            head(args[1], result).c_str());
            break;
        case kSysSendmsg:
        case kSysRecvmsg:
        case kSysReadv:
        case kSysWritev:
            ARMBAT_LOG_INFO("Armbat", "net: %s fd=%d -> %d",
                            number == kSysSendmsg || number == kSysWritev ? "sendmsg" : "recvmsg",
                            fd, result);
            break;
        case kSysShutdown:
            ARMBAT_LOG_INFO("Armbat", "net: shutdown fd=%d how=%u -> %d", fd, args[1], result);
            break;
        case kSysClose:
            ARMBAT_LOG_INFO("Armbat", "net: close fd=%d -> %d", fd, result);
            break;
        default:
            break;
    }
}

}  // namespace

void SetGuestAuxv(const void* bytes, std::size_t size) {
    const auto* begin = static_cast<const std::uint8_t*>(bytes);
    const std::lock_guard lock(g_auxv_mutex);
    g_auxv.assign(begin, begin + size);
}

void SetGuestLibraryPlaces(const std::vector<std::string>& files, std::uint32_t start, std::uint32_t end) {
    auto* places = new LibraryPlaces;
    std::uint64_t next = start;
    for (const std::string& file : files) {
        const int fd = ::open(file.c_str(), O_RDONLY | O_CLOEXEC);
        if (fd < 0) {
            continue;
        }
        const std::uint32_t size = (ElfLoadSpan(fd) + 0xFFFu) & ~0xFFFu;
        // The name a mapping's descriptor will have.
        char path[PATH_MAX];
        const ssize_t length =
            ::readlink(("/proc/self/fd/" + std::to_string(fd)).c_str(), path, sizeof(path));
        ::close(fd);
        if (size == 0 || length <= 0 || next + size > end ||
            !places->emplace(std::string(path, static_cast<std::size_t>(length)),
                             LibraryPlace{static_cast<std::uint32_t>(next), size}).second) {
            continue;
        }
        // Not wall to wall: a run past a library's end still faults.
        next = (next + size + 0x1FFFFu) & ~std::uint64_t{0xFFFFu};
    }
    g_library_places.store(places, std::memory_order_release);
}

std::uint32_t ElfLoadSpan(int fd) {
    std::uint64_t low = UINT64_MAX;
    std::uint64_t high = 0;
    unsigned char header[52];
    if (::pread(fd, header, sizeof(header), 0) == static_cast<ssize_t>(sizeof(header)) &&
        std::memcmp(header, "\x7f" "ELF", 4) == 0 && header[4] == 1 /*ELFCLASS32*/) {
        std::uint32_t phoff;
        std::uint16_t phentsize;
        std::uint16_t phnum;
        std::memcpy(&phoff, header + 28, 4);
        std::memcpy(&phentsize, header + 42, 2);
        std::memcpy(&phnum, header + 44, 2);
        for (std::uint32_t i = 0; i < phnum && phentsize >= 32; ++i) {
            unsigned char ph[32];
            if (::pread(fd, ph, sizeof(ph), static_cast<off_t>(phoff) + off_t(i) * phentsize) !=
                static_cast<ssize_t>(sizeof(ph))) {
                break;
            }
            std::uint32_t type, vaddr, memsz;
            std::memcpy(&type, ph, 4);
            std::memcpy(&vaddr, ph + 8, 4);
            std::memcpy(&memsz, ph + 20, 4);
            if (type == 1 /*PT_LOAD*/ && memsz != 0) {
                low = std::min<std::uint64_t>(low, vaddr & ~0xFFFu);
                high = std::max<std::uint64_t>(high, std::uint64_t(vaddr) + memsz);
            }
        }
    }
    return high > low && high - low < 0x40000000 ? static_cast<std::uint32_t>(high - low) : 0;
}

GuestKernel::GuestKernel(A32Machine& machine, GuestArena& arena, KernelConfig config)
    : machine_(machine),
      arena_(arena),
      memory_(arena, config.mmap_start, config.mmap_limit, config.brk_base, config.brk_limit) {}

bool GuestKernel::Prepare(std::string* error) {
    (void)error;
    machine_.AddSvcHandler([this](std::uint32_t svc, A32Machine& machine) {
        return Handle(svc, machine);
    });
    return true;
}

bool GuestKernel::Handle(std::uint32_t svc, A32Machine& machine) {
    if (svc != kSyscallSvc) {
        return false;
    }

    // Every syscall has to act on the machine of the thread that made it: a
    // clone, a cache flush or a TLS update issued by a guest thread belongs to
    // that thread, not to the one that started the guest.
    A32Machine* const previous_caller = t_calling_machine;
    t_calling_machine = &machine;
    struct CallerRestore {
        A32Machine* previous;
        ~CallerRestore() { t_calling_machine = previous; }
    } restore{previous_caller};

    const std::uint32_t args[6] = {machine.Reg(0), machine.Reg(1), machine.Reg(2),
                                   machine.Reg(3), machine.Reg(4), machine.Reg(5)};
    const std::uint32_t number = machine.Reg(7);

    std::atomic<std::uint64_t>& calls = calls_[machine.ProcessorId() % calls_.size()].value;
    calls.store(calls.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
    machine.NoteSyscall(number);

    // bionic copied set_tid_address's answer into its cached pid before this,
    // the boot thread's next call; see FixCachedPid.
    if (pid_fix_pending_.load(std::memory_order_acquire) && number != kSysSetTidAddress &&
        static_cast<std::int32_t>(::gettid()) == pid_fix_tid_ &&
        pid_fix_pending_.exchange(false, std::memory_order_acq_rel)) {
        FixCachedPid(pid_fix_address_, pid_fix_tid_);
    }

    t_halt_requested = false;
    const std::int32_t result = number >= kArmNrBase ? DispatchPrivate(number, args)
                                                     : Dispatch(number, args);
    machine.SetReg(0, static_cast<std::uint32_t>(result));

    // The first use of each syscall, once: a startup that stops making progress
    // is nearly always a call that got an answer the guest did not expect, and
    // the set of calls it made is what tells one apart from the other.
    const std::size_t trace_slot =
        number < kArmNrBase
            ? (number < kTraceNumbers ? number : kTraceNumbers + kTracePrivate)
            : (number - kArmNrBase < kTracePrivate ? kTraceNumbers + (number - kArmNrBase)
                                                   : kTraceNumbers + kTracePrivate);
    // Looked at before it is set: all threads share these flags.
    if (trace_slot < kTraceNumbers + kTracePrivate &&
        !traced_syscalls_[trace_slot].load(std::memory_order_relaxed) &&
        !traced_syscalls_[trace_slot].exchange(true, std::memory_order_relaxed)) {
        ARMBAT_LOG_INFO("Armbat",
                            "syscall %u first: r0=0x%08x r1=0x%08x r2=0x%08x r3=0x%08x -> %d",
                            number, args[0], args[1], args[2], args[3], result);
    }
    // A crash dumper's child says nothing of why its dump failed: Breakpad's
    // child only exits 1. Its failing calls are the record of which step it
    // was (the /proc reads, an attach, a wait, the register reads, the file).
    if (result < 0 && result > -4096 && guest_ptrace::CurrentPid() != 0) {
        static std::atomic<unsigned> logged{0};
        if (logged.fetch_add(1, std::memory_order_relaxed) < 64) {
            ARMBAT_LOG_WARN("Armbat",
                            "clone: child pid %d syscall %u (r0=0x%08x r1=0x%08x r2=0x%08x) -> %d",
                            guest_ptrace::CurrentPid(), number, args[0], args[1], args[2],
                            result);
        }
    }
    // Debug switch debug.armbat.syscallerrors: every failed call, with the path
    // it named, for a guest that gives up without saying which step failed
    // (Gecko's preferences start-up keeps its reason in a variable). Retries
    // and waits (EAGAIN, EINTR, ETIMEDOUT, futex) are left out; capped.
    // The value 2 adds every successful open/openat with its path and
    // descriptor: a loader that stalls with no failed call at all (an engine
    // waiting on a file it never opened) shows its last file that way.
    static const int trace_level = [] {
        const std::string value = LogSwitch("debug.armbat.syscallerrors");
        return value.empty() || value[0] == '0' ? 0 : value[0] == '2' ? 2 : 1;
    }();
    static const bool trace_errors = trace_level != 0;
    if (trace_level == 2 && result >= 0 && (number == 5 || number == 322)) {
        static std::atomic<unsigned> opened{0};
        std::string path;
        if (opened.fetch_add(1, std::memory_order_relaxed) < 4000 &&
            ReadString(args[number == 5 ? 0 : 1], path)) {
            ARMBAT_LOG_INFO("Armbat", "syscall open: %s -> %d", path.c_str(), result);
        }
    }
    TraceNet(arena_, number, args, result);
    if (trace_errors && result < 0 && result > -4096 && result != -11 && result != -4 &&
        result != -110 && number != 240) {
        static std::atomic<unsigned> logged{0};
        if (logged.fetch_add(1, std::memory_order_relaxed) < 4000) {
            int path_arg = -1;
            switch (number) {
                case 5: case 8: case 9: case 10: case 11: case 12: case 14: case 15:
                case 33: case 38: case 39: case 40: case 85: case 92: case 99:
                case 182: case 195: case 196:
                    path_arg = 0;
                    break;
                case 317: case 322: case 323: case 327: case 328: case 329: case 330:
                case 332: case 333: case 334: case 348: case 397: case 439:
                    path_arg = 1;
                    break;
                case 331:
                    path_arg = 2;
                    break;
                default:
                    break;
            }
            std::string path;
            if (path_arg >= 0 && !ReadString(args[path_arg], path)) {
                path = "?";
            }
            ARMBAT_LOG_INFO("Armbat",
                            "syscall error: %u (r0=0x%08x r1=0x%08x r2=0x%08x r3=0x%08x) -> %d%s%s",
                            number, args[0], args[1], args[2], args[3], result,
                            path_arg >= 0 ? " path " : "", path.c_str());
        }
    }

    if (t_halt_requested) {
        t_halt_requested = false;
        machine.Stop();
    }
    return true;
}

bool GuestKernel::ReadString(std::uint32_t address, std::string& out) const {
    out.clear();
    for (std::uint32_t offset = 0; offset < kMaxPath; ++offset) {
        if (!arena_.IsMapped(address + offset, 1)) {
            return false;
        }
        const char ch = static_cast<char>(
            *reinterpret_cast<const std::uint8_t*>(arena_.Ptr(address + offset)));
        if (ch == '\0') {
            return true;
        }
        out.push_back(ch);
    }
    return false;
}

bool GuestKernel::WriteGuest(std::uint32_t address, const void* data, std::size_t size) {
    if (size != 0 && !arena_.IsMapped(address, size)) {
        return false;
    }
    std::memcpy(arena_.Ptr(address), data, size);
    return true;
}

void GuestKernel::RegisterGuestFd(int fd) {
    TrackGuestFd(fd);
}

int GuestKernel::OpenForHost(const std::string& guest_path) const {
    return ::open(MapPath(ResolveGuestPath(guest_path)).c_str(), O_RDONLY | O_CLOEXEC);
}

int GuestKernel::CreateAshmemRegion(std::uint32_t size) {
    if (size == 0) {
        return -EINVAL;
    }
    const int fd = OpenAshmemMemfd();
    if (fd < 0) {
        return fd;
    }
    if (::ftruncate(fd, static_cast<off_t>(size)) != 0) {
        const int error = errno;
        ::close(fd);
        return -error;
    }
    TrackGuestFd(fd);
    return fd;
}

bool GuestKernel::AshmemRegionSize(int fd, std::uint32_t* size) const {
    if (!IsGuestFd(fd) || !IsAshmemFd(fd)) {
        return false;
    }
    struct stat file {};
    if (::fstat(fd, &file) != 0) {
        return false;
    }
    *size = static_cast<std::uint32_t>(std::min<off_t>(file.st_size, UINT32_MAX));
    return true;
}

namespace {

// `name` (relative) seen from the directory `base` (absolute), with "." and
// ".." taken out the way the kernel walks them. Lexical: a ".." after a
// symbolic link goes back up the name, not the link's target.
std::string JoinGuestPath(const std::string& base, const std::string& name) {
    std::vector<std::string> parts;
    auto walk = [&parts](const std::string& path) {
        std::size_t start = 0;
        while (start <= path.size()) {
            std::size_t end = path.find('/', start);
            if (end == std::string::npos) {
                end = path.size();
            }
            const std::string part = path.substr(start, end - start);
            if (part == "..") {
                if (!parts.empty()) {
                    parts.pop_back();
                }
            } else if (!part.empty() && part != ".") {
                parts.push_back(part);
            }
            start = end + 1;
        }
    };
    walk(base);
    walk(name);
    std::string joined;
    for (const std::string& part : parts) {
        joined += '/';
        joined += part;
    }
    return joined.empty() ? std::string("/") : joined;
}

}  // namespace

std::string GuestKernel::RawPath(const std::string& guest_path) const {
    return path_mapper_ ? path_mapper_(guest_path) : guest_path;
}

std::string GuestKernel::MapPath(const std::string& guest_path) const {
    std::string host = RawPath(guest_path);
    if (has_node_paths_.load(std::memory_order_acquire) && !host.empty() && host[0] == '/') {
        const std::lock_guard lock(node_paths_mutex_);
        const auto found = node_paths_.find(JoinGuestPath(host, ""));
        if (found != node_paths_.end()) {
            return found->second;
        }
    }
    return host;
}

// From now on the guest's name `raw` (a mapped path) is the node `node`.
void GuestKernel::KeepNode(const std::string& raw, const std::string& node) {
    const std::lock_guard lock(node_paths_mutex_);
    node_paths_.insert_or_assign(JoinGuestPath(raw, ""), node);
    has_node_paths_.store(true, std::memory_order_release);
}

// The node is gone: its name is an ordinary one again.
void GuestKernel::ForgetNode(const std::string& node) {
    if (has_node_paths_.load(std::memory_order_acquire)) {
        const std::lock_guard lock(node_paths_mutex_);
        std::erase_if(node_paths_, [&](const auto& entry) { return entry.second == node; });
    }
}

std::string GuestKernel::ResolveGuestPath(std::string guest_path) const {
    // A relative name is relative to the guest's working directory, never to
    // the host's, which is not part of the contract. The directory starts as
    // "/", as an application process's does, so a library such as Mortar that
    // strips the leading slash of a Java-provided path still opens its save;
    // Irrlicht (SuperTuxKart) chdir()s into each data folder and lists ".".
    if (guest_path.empty() || guest_path[0] == '/') {
        return guest_path;
    }
    const std::lock_guard lock(cwd_mutex_);
    return JoinGuestPath(cwd_, guest_path);
}

std::string GuestKernel::GuestPathAt(int directory, std::string guest_path) const {
    // An explicit descriptor is resolved by the host against that descriptor,
    // as on a real kernel; only AT_FDCWD means the working directory.
    if (directory != AT_FDCWD) {
        return guest_path;
    }
    return ResolveGuestPath(std::move(guest_path));
}

namespace {

std::atomic<bool> g_network_off{false};

// Whether `address` is one the guest cannot reach now (SetGuestNetworkOff).
bool OutOfReach(const sockaddr_storage& address) {
    if (!g_network_off.load(std::memory_order_relaxed)) {
        return false;
    }
    const auto outside = [](std::uint32_t ipv4) {
        return ipv4 != INADDR_ANY && (ipv4 >> 24) != IN_LOOPBACKNET;
    };
    if (address.ss_family == AF_INET) {
        return outside(ntohl(reinterpret_cast<const sockaddr_in&>(address).sin_addr.s_addr));
    }
    if (address.ss_family == AF_INET6) {
        const in6_addr& ipv6 = reinterpret_cast<const sockaddr_in6&>(address).sin6_addr;
        if (IN6_IS_ADDR_V4MAPPED(&ipv6)) {
            std::uint32_t ipv4 = 0;
            std::memcpy(&ipv4, ipv6.s6_addr + 12, sizeof(ipv4));
            return outside(ntohl(ipv4));
        }
        return !IN6_IS_ADDR_LOOPBACK(&ipv6) && !IN6_IS_ADDR_UNSPECIFIED(&ipv6);
    }
    return false;
}

std::atomic<GuestRefusedCreateHandler> g_refused_create{nullptr};

// The answer of a call that makes a file or folder (`result`: -1 and errno when the host refused), after the handler
// of SetGuestRefusedCreateHandler had its look. `create` makes the call again. Returns with errno as the last try
// left it.
template <typename Create>
int Creating(int directory, const std::string& host_path, int result, Create create) {
    int error = errno;
    const GuestRefusedCreateHandler handler = g_refused_create.load(std::memory_order_acquire);
    if (result < 0 && handler != nullptr && (error == EPERM || error == EACCES)) {
        std::string path = host_path;
        if (directory != AT_FDCWD && !host_path.empty() && host_path[0] != '/') {
            char folder[PATH_MAX];
            const std::string link = "/proc/self/fd/" + std::to_string(directory);
            const ssize_t length = ::readlink(link.c_str(), folder, sizeof(folder));
            if (length > 0) {
                path = std::string(folder, static_cast<std::size_t>(length)) + "/" + host_path;
            }
        }
        handler(path, [&] {
            if (result < 0) {
                result = create();
                error = result < 0 ? errno : 0;
            }
            return result >= 0;
        });
    }
    errno = error;
    return result;
}

std::string NodeNameHash(const std::string& name) {
    std::uint64_t hash = 0xcbf29ce484222325ull;  // FNV-1a
    for (const unsigned char c : name) {
        hash = (hash ^ c) * 0x100000001b3ull;
    }
    char text[17];
    std::snprintf(text, sizeof(text), "%016llx", static_cast<unsigned long long>(hash));
    return text;
}

// Why no node can be made for the mapped path `raw`: a file is there already,
// or its folder is not. 0 when one can.
int NameTaken(const std::string& raw) {
    struct stat status {};
    if (::lstat(raw.c_str(), &status) == 0) {
        return -EEXIST;
    }
    const std::string folder = raw.substr(0, raw.rfind('/') + 1);
    return ::stat(folder.c_str(), &status) == 0 ? 0 : -errno;
}

}  // namespace

void SetGuestNetworkOff(bool off) {
    g_network_off.store(off, std::memory_order_relaxed);
}

void SetGuestRefusedCreateHandler(GuestRefusedCreateHandler handler) {
    g_refused_create.store(handler, std::memory_order_release);
}

void GuestKernel::SetFifoDirectory(std::string directory) {
    std::error_code error;
    std::filesystem::create_directories(directory, error);
    fifo_dir_ = std::move(directory);
}

// mkfifo of an absolute guest path outside /dev and /proc: the node goes to
// the FIFO directory and the guest path maps there from now on. A FIFO an
// earlier process made is found again by the guest's next mkfifo (EEXIST),
// which is how Realm and other users of named pipes start.
int GuestKernel::MakeGuestFifo(const std::string& guest_path, mode_t mode) {
    // One name however it is spelled, and whichever of its folder's names it uses.
    const std::string raw = JoinGuestPath(RawPath(guest_path), "");
    const std::string host = fifo_dir_ + "/" + NodeNameHash(raw);
    const int taken = NameTaken(raw);
    const int result = taken != 0 ? taken : ::mknod(host.c_str(), mode, 0) == 0 ? 0 : -errno;
    if (taken == 0 && (result == 0 || result == -EEXIST)) {
        KeepNode(raw, host);
        ARMBAT_LOG_INFO("Armbat", "fifo: guest path %s lives at %s", guest_path.c_str(), host.c_str());
    }
    TracePath(guest_path, host, result);
    return result;
}

// rename() of a FIFO or socket: the node keeps to its folder, under the hash of
// the new name.
int GuestKernel::RenameNode(const std::string& node, const std::string& guest_to) {
    const std::string raw = JoinGuestPath(RawPath(guest_to), "");
    const std::string target = node.substr(0, node.rfind('/') + 1) + NodeNameHash(raw);
    const std::string replaced = MapPath(guest_to);
    if (replaced == node) {
        return 0;
    }
    struct stat status {};
    struct stat moved {};
    if (::lstat(replaced.c_str(), &status) == 0) {
        if (S_ISDIR(status.st_mode)) {
            return -EISDIR;
        }
        // Two names of one file: the kernel leaves both.
        if (::lstat(node.c_str(), &moved) == 0 && moved.st_ino == status.st_ino && moved.st_dev == status.st_dev) {
            return 0;
        }
    }
    if (const int taken = NameTaken(raw); taken != 0 && taken != -EEXIST) {
        return taken;
    }
    if (::rename(node.c_str(), target.c_str()) != 0) {
        return -errno;
    }
    if (replaced != target) {
        ::unlink(replaced.c_str());
    }
    ForgetNode(replaced);
    ForgetNode(node);
    KeepNode(raw, target);
    return 0;
}

void GuestKernel::SetSocketDirectory(std::string directory) {
    // The node names are 16 hex digits; the whole path has to fit sun_path.
    if (directory.size() + 1 + 16 >= sizeof(sockaddr_un{}.sun_path)) {
        ARMBAT_LOG_ERROR("Armbat", "socket: directory %s is too long for sun_path; guest names pass through",
                         directory.c_str());
        return;
    }
    std::error_code error;
    std::filesystem::create_directories(directory, error);
    socket_dir_ = std::move(directory);
}

bool GuestKernel::RedirectSocketName(sockaddr_storage& address, socklen_t& length, SocketName* bound) {
    constexpr socklen_t kPathOffset = offsetof(sockaddr_un, sun_path);
    if (socket_dir_.empty() || address.ss_family != AF_UNIX || length <= kPathOffset) {
        return false;
    }
    auto& unix_address = reinterpret_cast<sockaddr_un&>(address);
    const std::size_t room =
        std::min<std::size_t>(length - kPathOffset, sizeof(unix_address.sun_path));
    const std::string name(unix_address.sun_path, strnlen(unix_address.sun_path, room));
    // Abstract names have no node; /dev/socket/* are the platform's daemons.
    if (name.empty() || unix_address.sun_path[0] == '\0' || name.compare(0, 5, "/dev/") == 0) {
        return false;
    }
    const std::string raw = JoinGuestPath(RawPath(GuestPathAt(AT_FDCWD, name)), "");
    const std::string host = socket_dir_ + "/" + NodeNameHash(raw);
    if (bound != nullptr) {
        *bound = {name, raw, host};
    } else {
        const std::lock_guard lock(socket_names_mutex_);
        socket_names_.emplace(host, name);
    }
    std::memset(unix_address.sun_path, 0, sizeof(unix_address.sun_path));
    std::memcpy(unix_address.sun_path, host.data(), host.size());
    length = static_cast<socklen_t>(kPathOffset + host.size() + 1);
    return true;
}

void GuestKernel::RestoreSocketName(sockaddr_storage& address, socklen_t& length) const {
    constexpr socklen_t kPathOffset = offsetof(sockaddr_un, sun_path);
    if (socket_dir_.empty() || address.ss_family != AF_UNIX || length <= kPathOffset) {
        return;
    }
    auto& unix_address = reinterpret_cast<sockaddr_un&>(address);
    const std::size_t room =
        std::min<std::size_t>(length - kPathOffset, sizeof(unix_address.sun_path));
    const std::string host(unix_address.sun_path, strnlen(unix_address.sun_path, room));
    std::string name;
    {
        const std::lock_guard lock(socket_names_mutex_);
        const auto found = socket_names_.find(host);
        if (found == socket_names_.end()) {
            return;
        }
        name = found->second;
    }
    std::memset(unix_address.sun_path, 0, sizeof(unix_address.sun_path));
    std::memcpy(unix_address.sun_path, name.data(),
                std::min(name.size(), sizeof(unix_address.sun_path)));
    length = static_cast<socklen_t>(
        kPathOffset + std::min(name.size() + 1, sizeof(unix_address.sun_path)));
}

// A node in the socket directory that nothing listens on is left over from an
// earlier run (or a guest that closed its listener): the guest unlinks its own
// name before it binds again, which never reaches this node. A datagram socket
// asks: at a stream socket it gets EPROTOTYPE, where a stream one would leave
// the listener a caller to accept, or take a socket that is bound and not
// listening yet for a dead one.
bool GuestKernel::StaleSocketNode(const sockaddr_storage& address, socklen_t length) const {
    const int probe = ::socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (probe < 0) {
        return false;
    }
    const bool refused =
        ::connect(probe, reinterpret_cast<const sockaddr*>(&address), length) != 0 &&
        errno == ECONNREFUSED;
    ::close(probe);
    return refused;
}

void GuestKernel::TrackGuestFd(int fd) {
    if (fd < 0) {
        return;
    }
    {
        const std::lock_guard lock(fds_mutex_);
        guest_fds_.insert(fd);
    }
    guest_ptrace::Opened(fd);
}

void GuestKernel::CloseGuestFd(int fd) {
    ForgetGuestFd(fd);
    MarkLogSocket(fd, false);
    {
        const std::lock_guard lock(g_task_dirs_mutex);
        g_task_dirs.erase(fd);
    }
    ForgetLinkedDirectory(fd);
    ReleaseGuestEpoll(fd, CallingMachine(machine_), "closed by a crash dumper's child");
    ::close(fd);
}

void GuestKernel::ForgetGuestFd(int fd) {
    const std::lock_guard lock(fds_mutex_);
    guest_fds_.erase(fd);
}

bool GuestKernel::IsLogSocket(int fd) const {
    const std::lock_guard lock(fds_mutex_);
    return log_sockets_.count(fd) != 0;
}

void GuestKernel::MarkLogSocket(int fd, bool is_log) {
    const std::lock_guard lock(fds_mutex_);
    if (is_log) {
        log_sockets_.insert(fd);
    } else {
        log_sockets_.erase(fd);
    }
}

// bionic's main thread (pthread_internal_t: next, prev, tid, then the cached pid
// in the low 31 bits of the next word) takes both its tid and its cached pid
// from set_tid_address. On a device the main thread's tid is the pid; here the
// guest boots on a container thread, so the cached pid would be that thread's
// tid and every getpid() in the guest would name a thread instead of the
// process. Only a layout that holds the answer in both words is rewritten.
void GuestKernel::FixCachedPid(std::uint32_t tid_address, std::int32_t tid) {
    const auto pid = static_cast<std::int32_t>(::getpid());
    if (tid == pid) {
        return;
    }
    std::uint32_t words[2] = {0, 0};
    if (!arena_.IsMapped(tid_address, sizeof(words))) {
        ARMBAT_LOG_WARN("Armbat", "pid: main thread tid at 0x%08x is not mapped; getpid() stays %d",
                        tid_address, tid);
        return;
    }
    std::memcpy(words, arena_.Ptr(tid_address), sizeof(words));
    if (static_cast<std::int32_t>(words[0]) != tid ||
        (words[1] & 0x7fffffffu) != static_cast<std::uint32_t>(tid)) {
        ARMBAT_LOG_WARN("Armbat",
                        "pid: main thread at 0x%08x holds tid=%d cached=%u, not %d; getpid() stays "
                        "the boot thread's",
                        tid_address, static_cast<std::int32_t>(words[0]),
                        words[1] & 0x7fffffffu, tid);
        return;
    }
    const std::uint32_t cached =
        (words[1] & 0x80000000u) | (static_cast<std::uint32_t>(pid) & 0x7fffffffu);
    std::memcpy(arena_.Ptr(tid_address + 4), &cached, sizeof(cached));
    ARMBAT_LOG_INFO("Armbat", "pid: guest getpid() answers %d (the process), not boot thread %d",
                    pid, tid);
}

void GuestKernel::AdoptMainThread() {
    const auto tid = static_cast<std::int32_t>(::gettid());
    if (!pid_fix_armed_.load(std::memory_order_acquire) || tid == pid_fix_tid_) {
        return;
    }
    t_thread_clear_tid = pid_fix_address_;
    std::int32_t recorded = 0;
    if (arena_.IsMapped(pid_fix_address_, sizeof(recorded))) {
        std::memcpy(&recorded, arena_.Ptr(pid_fix_address_), sizeof(recorded));
    }
    // Only a layout that holds the boot thread's tid there is rewritten.
    if (recorded == pid_fix_tid_) {
        std::memcpy(arena_.Ptr(pid_fix_address_), &tid, sizeof(tid));
    } else {
        ARMBAT_LOG_WARN("Armbat", "pid: main thread at 0x%08x holds tid=%d, not %d; it stays",
                        pid_fix_address_, recorded, pid_fix_tid_);
    }
    pid_fix_tid_ = tid;
}

bool GuestKernel::IsGuestFd(int fd) const {
    const std::lock_guard lock(fds_mutex_);
    return guest_fds_.count(fd) != 0;
}

std::string GuestKernel::RecentPaths() const {
    const std::lock_guard lock(paths_mutex_);
    std::string text;
    for (const std::string& trace : path_traces_) {
        text += "\n  path: ";
        text += trace;
    }
    return text;
}

void GuestKernel::TracePath(const std::string& guest_path, const std::string& host_path,
                            int result) {
    {
        // Every guest thread opens files, and a fault report reads the list
        // from whichever thread faulted.
        const std::lock_guard lock(paths_mutex_);
        if (path_traces_.size() >= 32) {
            path_traces_.erase(path_traces_.begin());
        }
        path_traces_.push_back(guest_path + " -> " + host_path + " = " + std::to_string(result));
    }
    // TEMP: follows the Bricknet save path that ends in a null resource.
    if (guest_path.find("bricknet") != std::string::npos ||
        guest_path.find("saveDir") != std::string::npos) {
        ARMBAT_LOG_INFO("Armbat", "path: %s -> %s = %d",
                            guest_path.c_str(), host_path.c_str(), result);
    }
}

void GuestKernel::ForwardLogRecord(const void* data, std::size_t size) {
    if (size < 8) {
        return;
    }
    const auto* bytes = static_cast<const std::uint8_t*>(data);
    // The writer's record (bionic's libc_logging and liblog's logd writer):
    // android_log_header_t {u8 log id; u16 tid; u32 sec; u32 nsec}, packed,
    // then the priority byte, the tag and the message, both NUL-terminated.
    // The linker's warnings and libc's abort and fdsan messages come this way,
    // so the line keeps its tag and priority. Events, stats and security
    // records are binary and are dropped.
    constexpr std::size_t kWriterHeader = 11;
    constexpr std::uint8_t kLogIdEvents = 2;
    constexpr std::uint8_t kLogIdStats = 5;
    constexpr std::uint8_t kLogIdSecurity = 6;
    constexpr std::uint8_t kLogIdMax = 7;
    if (size > kWriterHeader + 2 && bytes[0] <= kLogIdMax) {
        if (bytes[0] == kLogIdEvents || bytes[0] == kLogIdStats || bytes[0] == kLogIdSecurity) {
            return;
        }
        const std::uint8_t priority = bytes[kWriterHeader];
        const char* tag = reinterpret_cast<const char*>(bytes + kWriterHeader + 1);
        const std::size_t room = size - kWriterHeader - 1;
        const std::size_t tag_length = ::strnlen(tag, room);
        if (priority >= ANDROID_LOG_VERBOSE && priority <= ANDROID_LOG_FATAL &&
            tag_length < room) {
            const char* message = tag + tag_length + 1;
            const std::size_t message_length = ::strnlen(message, room - tag_length - 1);
            LogWriteAndroid(priority, tag_length != 0 ? tag : "guest", "%.*s",
                            static_cast<int>(message_length), message);
            return;
        }
    }
    // Anything else is guessed. A reader-side record starts with u16 len and
    // u16 hdr_size, followed by a logger_entry (28 bytes on this platform). The
    // text is everything after the header; the exact convention differs between
    // liblog versions, so the header size only narrows the guess and a
    // non-printable guess is discarded.
    std::uint16_t header = 0;
    std::memcpy(&header, bytes + 2, sizeof(header));
    std::size_t offset = 0;
    if (header >= 20 && header <= 28) {
        offset = 28;
    } else if (header > 28 && static_cast<std::size_t>(header) + 4 <= size) {
        offset = static_cast<std::size_t>(header) + 4;
    }
    auto collect = [&](std::size_t from) {
        std::string text;
        for (std::size_t index = from; index < size; ++index) {
            const std::uint8_t byte = bytes[index];
            if (byte == '\n' || byte == '\t' || (byte >= 0x20 && byte < 0x7f)) {
                text.push_back(static_cast<char>(byte));
            }
        }
        return text;
    };
    std::string text = collect(offset);
    if (text.size() < 4 && offset != 0) {
        text = collect(0);
    }
    if (!text.empty()) {
        ForwardStdio(2, text);
    }
}

void GuestKernel::DropCode(std::uint32_t address, std::uint32_t length) {
    // Whole pages, as the call that follows takes them.
    const std::uint64_t pages = (std::uint64_t{length} + 0xFFFu) & ~std::uint64_t{0xFFFu};
    const auto bytes = static_cast<std::uint32_t>(
        std::min<std::uint64_t>(pages, (std::uint64_t{1} << 32) - 1 - address));
    if (memory_.HeldCode(address, bytes)) {
        CallingMachine(machine_).InvalidateCacheRange(address, bytes);
    } else {
        ForgetCodeImage(address, bytes);
    }
}

std::int32_t GuestKernel::DispatchPrivate(std::uint32_t number, const std::uint32_t* args) {
    switch (number) {
    case kArmNrSetTls: {
        A32Machine& caller = CallingMachine(machine_);
        caller.SetTlsBase(args[0]);
        return 0;
    }
    case kArmNrGetTls:
        return static_cast<std::int32_t>(CallingMachine(machine_).TlsBase());
    case kArmNrCacheflush: {
        // dynarmic keeps its own code cache; guest writes to code are already
        // visible to it through the arena, so only an invalidation is needed.
        const std::uint32_t begin = args[0];
        const std::uint32_t end = args[1];
        if (end > begin) {
            CallingMachine(machine_).InvalidateCacheRange(begin, end - begin);
        }
        return 0;
    }
    case kArmbatBootReady:
        if (boot_ready_) {
            boot_ready_(args[0]);
        }
        t_halt_requested = true;
        return 0;
    case kArmbatResolve: {
        // The answer is packed as a count followed by one entry per address:
        // family, length, and the raw address. The guest shim turns it into
        // addrinfo with the guest's own allocator.
        constexpr std::size_t kEntries = 8;
        constexpr std::size_t kEntryMax = 8 + 16;
        std::string name;
        if (!ReadString(args[0], name) || name.empty()) {
            return -EINVAL;
        }
        if (args[2] < 4 || !arena_.IsMapped(args[1], args[2])) {
            return -EFAULT;
        }
        // Numeric addresses never get here: the shim answers them itself.
        if (g_network_off.load(std::memory_order_relaxed) && name != "localhost") {
            return -EHOSTUNREACH;
        }
        addrinfo hints{};
        hints.ai_family = AF_UNSPEC;
        hints.ai_socktype = SOCK_STREAM;
        addrinfo* found = nullptr;
        if (::getaddrinfo(name.c_str(), nullptr, &hints, &found) != 0 || found == nullptr) {
            return -EHOSTUNREACH;
        }
        std::vector<std::uint8_t> packed(4, 0);
        std::uint32_t count = 0;
        for (const addrinfo* node = found;
             node != nullptr && count < kEntries;
             node = node->ai_next) {
            if (node->ai_addr == nullptr) {
                continue;
            }
            const bool ipv4 = node->ai_family == AF_INET;
            if (!ipv4 && node->ai_family != AF_INET6) {
                continue;
            }
            std::uint8_t bytes[16] = {};
            if (ipv4) {
                std::memcpy(bytes, &reinterpret_cast<const sockaddr_in*>(node->ai_addr)->sin_addr,
                            sizeof(in_addr));
            } else {
                std::memcpy(bytes,
                            &reinterpret_cast<const sockaddr_in6*>(node->ai_addr)->sin6_addr,
                            sizeof(in6_addr));
            }
            const std::uint32_t length = ipv4 ? sizeof(in_addr) : sizeof(in6_addr);
            const std::size_t start = packed.size();
            packed.resize(start + kEntryMax, 0);
            const std::uint32_t family = static_cast<std::uint32_t>(node->ai_family);
            std::memcpy(packed.data() + start, &family, sizeof(family));
            std::memcpy(packed.data() + start + 4, &length, sizeof(length));
            std::memcpy(packed.data() + start + 8, bytes, length);
            ++count;
        }
        ::freeaddrinfo(found);
        if (count == 0) {
            return -EHOSTUNREACH;
        }
        std::memcpy(packed.data(), &count, sizeof(count));
        if (packed.size() > args[2]) {
            return -ENOSPC;
        }
        std::memcpy(arena_.Ptr(args[1]), packed.data(), packed.size());
        return static_cast<std::int32_t>(packed.size());
    }
    case kArmbatProperty: {
        std::string name;
        if (!ReadString(args[0], name) || name.empty()) {
            return -EINVAL;
        }
        constexpr std::uint32_t kHeader = sizeof(std::uint32_t) + 1;  // serial and the NUL
        if (args[2] < kHeader || !arena_.IsMapped(args[1], args[2])) {
            return -EFAULT;
        }
        std::string value;
        std::uint32_t serial = 0;
        if (!HostProperty(name, args[3] == 1, &value, &serial)) {
            return -ENOENT;
        }
        if (value.size() > args[2] - kHeader) {
            value.resize(args[2] - kHeader);
        }
        std::memcpy(arena_.Ptr(args[1]), &serial, sizeof(serial));
        std::memcpy(arena_.Ptr(args[1] + sizeof(serial)), value.c_str(), value.size() + 1);
        return static_cast<std::int32_t>(value.size());
    }
    default:
        last_unimplemented_ = number;
        return -ENOSYS;
    }
}

std::int32_t GuestKernel::Dispatch(std::uint32_t number, const std::uint32_t* args) {
    switch (number) {
    case kSysRead: {
        const int fd = static_cast<int>(args[0]);
        const std::uint32_t buffer = args[1];
        const std::uint32_t count = std::min<std::uint32_t>(args[2], INT32_MAX);
        iovec piece = HostPiece(arena_, buffer, count);
        return ReadInto(fd, arena_, &piece, 1, nullptr);
    }

    case kSysWrite: {
        const int fd = static_cast<int>(args[0]);
        const std::uint32_t buffer = args[1];
        const std::uint32_t count = std::min<std::uint32_t>(args[2], INT32_MAX);
        const bool readable = count != 0 && arena_.IsMapped(buffer, count);
        if (readable && IsLogSocket(fd)) {
            ForwardLogRecord(arena_.Ptr(buffer), count);
            return ClampSize(count);
        }
        if (readable && (fd == 1 || fd == 2)) {
            ForwardStdio(fd,
                         std::string_view(reinterpret_cast<const char*>(arena_.Ptr(buffer)), count));
        }
        iovec piece = HostPiece(arena_, buffer, count);
        KernelPieces host(arena_, &piece, 1, false);
        const ssize_t result = ::writev(fd, host.Data(), host.Count());
        return result < 0 ? -errno : ClampSize(result);
    }

    case kSysWritev:
    case kSysReadv: {
        const int fd = static_cast<int>(args[0]);
        std::vector<iovec> pieces;
        if (const std::int32_t error = HostPieces(arena_, args[1], args[2], pieces); error != 0) {
            return error;
        }
        if (number == kSysReadv) {
            return ReadInto(fd, arena_, pieces.data(), pieces.size(), nullptr);
        }
        const bool log = IsLogSocket(fd);
        if (log || fd == 1 || fd == 2) {
            std::string text;
            for (const iovec& piece : pieces) {
                const auto address = static_cast<std::uint32_t>(static_cast<std::byte*>(piece.iov_base) - arena_.Ptr(0));
                if (piece.iov_len != 0 && !arena_.IsMapped(address, piece.iov_len)) {
                    return -EFAULT;
                }
                text.append(static_cast<const char*>(piece.iov_base), piece.iov_len);
            }
            if (log) {
                ForwardLogRecord(text.data(), text.size());
                return ClampSize(static_cast<ssize_t>(text.size()));
            }
            if (!text.empty()) {
                ForwardStdio(fd, text);
            }
        }
        KernelPieces host(arena_, pieces.data(), pieces.size(), false);
        const ssize_t result = ::writev(fd, host.Data(), host.Count());
        return result < 0 ? -errno : ClampSize(result);
    }

    case kSysPread64:
    case kSysPwrite64: {
        const int fd = static_cast<int>(args[0]);
        const std::uint32_t buffer = args[1];
        const std::uint32_t count = std::min<std::uint32_t>(args[2], INT32_MAX);
        // ARM EABI keeps 64-bit arguments in an even register pair, so after
        // (fd, buf, count) the padding lands in r3 and the offset occupies r4:r5.
        // bionic's pread64 stub loads exactly those two registers from the
        // caller's stack; reading r3:r4 instead asks the kernel for an offset of
        // (garbage << 0), which happily returns zero bytes at end of file.
        const auto offset = static_cast<off_t>(Split64(args[4], args[5]));
        if (number == kSysPread64) {
            iovec piece = HostPiece(arena_, buffer, count);
            return ReadInto(fd, arena_, &piece, 1, &offset);
        }
        iovec piece = HostPiece(arena_, buffer, count);
        KernelPieces host(arena_, &piece, 1, false);
        const ssize_t result = ::pwritev(fd, host.Data(), host.Count(), offset);
        return result < 0 ? -errno : ClampSize(result);
    }

    case kSysOpen:
    case kSysOpenat: {
        const bool with_directory = number == kSysOpenat;
        const std::uint32_t path_address = args[with_directory ? 1 : 0];
        std::string path;
        if (!ReadString(path_address, path)) {
            return -EFAULT;
        }

        const int flags = HostOpenFlags(args[with_directory ? 2 : 1]);
        const int mode = static_cast<int>(args[with_directory ? 3 : 2]);
        const int directory = with_directory ? static_cast<int>(args[0]) : AT_FDCWD;
        path = GuestPathAt(directory, std::move(path));
        const std::string host_path = linked_files::Whole(directory, MapPath(path));

        if (IsAshmemDevicePath(path)) {
            // An application targeting a current SDK is denied /dev/ashmem
            // (EACCES), and the container is one. A memfd is the same thing --
            // anonymous shared memory behind a descriptor -- and the ashmem
            // ioctls are answered for it below.
            const int fd = OpenAshmemMemfd();
            const int code = fd < 0 ? fd : 0;
            TracePath(path, "memfd:" + std::string(kAshmemMemfdName), code);
            if (fd < 0) {
                return code;
            }
            TrackGuestFd(fd);
            return fd;
        }

        bool per_thread = false;
        const std::string entry = ProcSelfEntry(path, &per_thread);
        if (entry == "maps") {
            const std::string text = memory_.MapsText();
            const int fd = MemfdWith("maps", text.data(), text.size());
            TracePath(path, "memfd:maps", fd < 0 ? fd : 0);
            if (fd >= 0) {
                TrackGuestFd(fd);
            }
            return fd;
        }
        if (entry == "auxv") {
            std::vector<std::uint8_t> auxv;
            {
                const std::lock_guard lock(g_auxv_mutex);
                auxv = g_auxv;
            }
            if (!auxv.empty()) {
                const int fd = MemfdWith("auxv", auxv.data(), auxv.size());
                TracePath(path, "memfd:auxv", fd < 0 ? fd : 0);
                if (fd >= 0) {
                    TrackGuestFd(fd);
                }
                return fd;
            }
        }
        if (entry == "task" && !per_thread) {
            const int fd = ::open("/proc/self/task", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
            TracePath(path, "guest threads", fd < 0 ? -errno : 0);
            if (fd < 0) {
                return -errno;
            }
            {
                const std::lock_guard lock(g_task_dirs_mutex);
                g_task_dirs[fd] = TaskDirectory{guest_ptrace::ProcessThreads(), 0};
            }
            TrackGuestFd(fd);
            return fd;
        }

        const auto open = [&] {
            return IsAbsolute(host_path)
                       ? linked_files::Open(host_path.c_str(), flags, static_cast<mode_t>(mode))
                       : ::openat(directory, host_path.c_str(), flags, mode);
        };
        int fd = open();
        if ((flags & O_CREAT) != 0) {
            fd = Creating(directory, host_path, fd, open);
        }
        const int error = errno;
        TracePath(path, host_path, fd < 0 ? -error : 0);
        if (fd < 0) {
            return -error;
        }
        TrackGuestFd(fd);
        KeepLinkedDirectory(fd, host_path);
        return fd;
    }

    case kSysClose: {
        const int fd = static_cast<int>(args[0]);
        // A guest descriptor number is a host descriptor number, and the two
        // spaces overlap: a guest that closes a number it was never handed --
        // liblog's socket, a Java stream, a surface -- either takes the
        // container's logging away for the rest of the run or dies in fdsan with
        // nothing of the guest left in the record. Only the numbers the guest
        // opened belong to it, plus the three standard ones the platform hands a
        // program; anything else is EBADF, as a real kernel answers.
        if (fd < 0) {
            return -EBADF;
        }
        // A crash dumper's child shares this table with its parent, and each
        // side closes its own copy of the pipe between them.
        std::int32_t answered = 0;
        if (guest_ptrace::Close(fd, [this](int number) { CloseGuestFd(number); }, &answered)) {
            return answered;
        }
        if (fd > 2) {
            // The guest's own epoll descriptor drops its fdsan tag here, so the
            // tag check below refuses only what the host owns.
            if (IsGuestFd(fd)) {
                ReleaseGuestEpoll(fd, CallingMachine(machine_), "closed");
            }
            if (!IsGuestFd(fd) || android_fdsan_get_owner_tag(fd) != 0) {
                static std::atomic<unsigned> refusals{0};
                if (refusals.fetch_add(1) < 8) {
                    ARMBAT_LOG_WARN("Armbat",
                                        "close: fd=%d is not the guest's (owner tag %lld)", fd,
                                        static_cast<long long>(android_fdsan_get_owner_tag(fd)));
                }
                return -EBADF;
            }
            ForgetGuestFd(fd);
        }
        MarkLogSocket(fd, false);
        {
            const std::lock_guard lock(g_task_dirs_mutex);
            g_task_dirs.erase(fd);
        }
        ForgetLinkedDirectory(fd);
        const int result = ::close(fd);
        return result < 0 ? -errno : 0;
    }

    // `_llseek` is the 32-bit ARM way to move a file descriptor to a 64-bit
    // offset: the offset is split into two registers and the result comes back
    // through a pointer, not through r0.
    case kSysLlseek: {
        const int fd = static_cast<int>(args[0]);
        const std::uint64_t offset = Split64(args[2], args[1]);
        const std::uint32_t result_pointer = args[3];
        const int whence = static_cast<int>(args[4]);
        if (!arena_.IsMapped(result_pointer, 8)) {
            return -EFAULT;
        }
        const off_t result = ::lseek(fd, static_cast<off_t>(offset), whence);
        if (result < 0) {
            return -errno;
        }
        if (result == 0) {
            RewindLinkedDirectory(fd);
        }
        const std::uint64_t guest = static_cast<std::uint64_t>(result);
        std::memcpy(arena_.Ptr(result_pointer), &guest, sizeof(guest));
        return 0;
    }

    case kSysLseek: {
        const off_t result = ::lseek(static_cast<int>(args[0]),
                                     static_cast<off_t>(static_cast<std::int32_t>(args[1])),
                                     static_cast<int>(args[2]));
        if (result == 0) {
            RewindLinkedDirectory(static_cast<int>(args[0]));
        }
        return result < 0 ? -errno : static_cast<std::int32_t>(result);
    }

    // Since Lollipop bionic's `struct stat` is the 64-bit-inode structure and
    // its fstat/stat/lstat call the 64-bit syscalls. The original calls (106,
    // 107, 108) still exist for raw callers and write the kernel's 64-byte
    // layout; StoreGuestStat picks the one the call number asks for.
    case kSysFstat:
    case kSysFstat64: {
        const int fd = static_cast<int>(args[0]);
        struct stat host {};
        if (::fstat(fd, &host) != 0) {
            return -errno;
        }
        if (IsAshmemStat(fd, host)) {
            AsAshmemDevice(&host);
        }
        return StoreGuestStat(arena_, number, args[1], host);
    }

    case kSysStat:
    case kSysLstat:
    case kSysStat64:
    case kSysLstat64: {
        std::string path;
        if (!ReadString(args[0], path)) {
            return -EFAULT;
        }
        const std::uint32_t buffer = args[1];
        const std::string host_path = MapPath(ResolveGuestPath(path));
        struct stat host {};
        const bool follow = number == kSysStat || number == kSysStat64;
        const int result = follow ? linked_files::Stat(host_path.c_str(), &host)
                                  : linked_files::Lstat(host_path.c_str(), &host);
        if (result != 0) {
            TracePath(path, host_path, -errno);
            return -errno;
        }
        return StoreGuestStat(arena_, number, buffer, host);
    }

    case kSysFstatat64: {
        const int directory = static_cast<int>(args[0]);
        std::string path;
        if (!ReadString(args[1], path)) {
            return -EFAULT;
        }
        const std::uint32_t buffer = args[2];
        const int flags = static_cast<int>(args[3]);
        if (!arena_.IsMapped(buffer, sizeof(GuestStat64))) {
            return -EFAULT;
        }
        const std::string host_path =
            (path.empty() && (flags & kAtEmptyPath) != 0)
                ? std::string()
                : linked_files::Whole(directory, MapPath(GuestPathAt(directory, path)));
        struct stat host {};
        const int result = !IsAbsolute(host_path) || (flags & ~AT_SYMLINK_NOFOLLOW) != 0
                               ? ::fstatat(directory, host_path.c_str(), &host, flags)
                           : flags == 0 ? linked_files::Stat(host_path.c_str(), &host)
                                        : linked_files::Lstat(host_path.c_str(), &host);
        if (result != 0) {
            return -errno;
        }
        if (host_path.empty() && IsAshmemStat(directory, host)) {
            AsAshmemDevice(&host);
        }
        const GuestStat64 guest = ToGuestStat64(host);
        std::memcpy(arena_.Ptr(buffer), &guest, sizeof(guest));
        return 0;
    }

    case kSysAccess:
    case kSysFaccessat: {
        const bool at = number == kSysFaccessat;
        const int directory = at ? static_cast<int>(args[0]) : AT_FDCWD;
        std::string path;
        if (!ReadString(args[at ? 1 : 0], path)) {
            return -EFAULT;
        }
        // The kernel's call has no flags; r3 is whatever the caller left there.
        const int mode = static_cast<int>(args[at ? 2 : 1]);
        const std::string host_path = linked_files::Whole(directory, MapPath(GuestPathAt(directory, path)));
        const int result = IsAbsolute(host_path) ? linked_files::Access(host_path.c_str(), mode)
                                                 : ::faccessat(directory, host_path.c_str(), mode, 0);
        return result == 0 ? 0 : -errno;
    }

    // A game builds its own data tree -- directories, world saves, options --
    // under its files directory. These calls cross the same path mapping as the
    // reads, so whatever the guest names is the host path of the same name, and
    // the answer is the host's. Guest descriptors are host descriptors, so the
    // *at forms take the directory descriptor straight through.
    case kSysMkdir:
    case kSysMkdirat: {
        const bool at = number == kSysMkdirat;
        const int directory = at ? static_cast<int>(args[0]) : AT_FDCWD;
        std::string path;
        if (!ReadString(args[at ? 1 : 0], path)) {
            return -EFAULT;
        }
        const int mode = static_cast<int>(args[at ? 2 : 1]) & 07777;
        const std::string host_path = MapPath(GuestPathAt(directory, path));
        const auto make = [&] {
            return at ? ::mkdirat(directory, host_path.c_str(), mode) : ::mkdir(host_path.c_str(), mode);
        };
        const int result = Creating(directory, host_path, make(), make);
        const int error = errno;
        TracePath(path, host_path, result == 0 ? 0 : -error);
        return result == 0 ? 0 : -error;
    }

    // mkfifo, and Realm's notification pipe next to its database. Device nodes
    // need privileges an app does not have, here as on the device. A FIFO goes
    // to the FIFO directory (MakeGuestFifo): shared storage refuses them.
    case kSysMknod:
    case kSysMknodat: {
        const bool at = number == kSysMknodat;
        const int directory = at ? static_cast<int>(args[0]) : AT_FDCWD;
        std::string path;
        if (!ReadString(args[at ? 1 : 0], path)) {
            return -EFAULT;
        }
        const auto mode = static_cast<mode_t>(args[at ? 2 : 1]);
        const auto device = static_cast<dev_t>(args[at ? 3 : 2]);
        const std::string guest_path = GuestPathAt(directory, path);
        if (S_ISFIFO(mode) && !fifo_dir_.empty() && !guest_path.empty() && guest_path[0] == '/' &&
            guest_path.compare(0, 5, "/dev/") != 0 && guest_path.compare(0, 6, "/proc/") != 0) {
            return MakeGuestFifo(guest_path, mode);
        }
        const std::string host_path = MapPath(guest_path);
        const int result = ::mknodat(directory, host_path.c_str(), mode, device);
        TracePath(path, host_path, result == 0 ? 0 : -errno);
        return result == 0 ? 0 : -errno;
    }

    case kSysRmdir: {
        std::string path;
        if (!ReadString(args[0], path)) {
            return -EFAULT;
        }
        const std::string host_path = MapPath(ResolveGuestPath(path));
        return ::rmdir(host_path.c_str()) == 0 ? 0 : -errno;
    }

    case kSysUnlink:
    case kSysUnlinkat: {
        const bool at = number == kSysUnlinkat;
        const int directory = at ? static_cast<int>(args[0]) : AT_FDCWD;
        std::string path;
        if (!ReadString(args[at ? 1 : 0], path)) {
            return -EFAULT;
        }
        const int flags = at ? static_cast<int>(args[2]) : 0;
        const std::string host_path = linked_files::Whole(directory, MapPath(GuestPathAt(directory, path)));
        const int result = flags == 0 && IsAbsolute(host_path)
                               ? linked_files::Unlink(host_path.c_str())
                               : ::unlinkat(directory, host_path.c_str(), flags);
        const int error = errno;
        TracePath(path, host_path, result == 0 ? 0 : -error);
        if (result != 0) {
            return -error;
        }
        ForgetNode(host_path);
        return 0;
    }

    case kSysRename:
    case kSysRenameat: {
        const bool at = number == kSysRenameat;
        const int from_directory = at ? static_cast<int>(args[0]) : AT_FDCWD;
        const int to_directory = at ? static_cast<int>(args[2]) : AT_FDCWD;
        std::string from;
        std::string to;
        if (!ReadString(args[at ? 1 : 0], from) || !ReadString(args[at ? 3 : 1], to)) {
            return -EFAULT;
        }
        const std::string host_from = MapPath(GuestPathAt(from_directory, from));
        const std::string guest_to = GuestPathAt(to_directory, to);
        if (host_from != RawPath(GuestPathAt(from_directory, from))) {
            return RenameNode(host_from, guest_to);
        }
        const std::string node_to = MapPath(guest_to);
        // A name whose node lives elsewhere (a FIFO, a socket) gives way to the
        // file, which goes to the name itself.
        const bool replaces = node_to != host_from && node_to != RawPath(guest_to);
        const std::string host_to = replaces ? RawPath(guest_to) : node_to;
        struct stat source {};
        struct stat replaced {};
        if (replaces && ::fstatat(from_directory, host_from.c_str(), &source, AT_SYMLINK_NOFOLLOW) == 0) {
            if (S_ISDIR(source.st_mode)) {
                return -ENOTDIR;
            }
            // Two names of one file: the kernel leaves both.
            if (::lstat(node_to.c_str(), &replaced) == 0 && replaced.st_ino == source.st_ino &&
                replaced.st_dev == source.st_dev) {
                return 0;
            }
        }
        const std::string whole_from = linked_files::Whole(from_directory, host_from);
        const std::string whole_to = linked_files::Whole(to_directory, host_to);
        const int result = IsAbsolute(whole_from) && IsAbsolute(whole_to)
                               ? linked_files::Rename(whole_from.c_str(), whole_to.c_str())
                               : ::renameat(from_directory, whole_from.c_str(), to_directory, whole_to.c_str());
        const int error = errno;
        TracePath(from, host_from, result == 0 ? 0 : -error);
        if (result != 0) {
            return -error;
        }
        if (replaces) {
            ::unlink(node_to.c_str());
            ForgetNode(node_to);
        }
        return 0;
    }

    case kSysChmod:
    case kSysFchmodat: {
        const bool at = number == kSysFchmodat;
        const int directory = at ? static_cast<int>(args[0]) : AT_FDCWD;
        std::string path;
        if (!ReadString(args[at ? 1 : 0], path)) {
            return -EFAULT;
        }
        const int mode = static_cast<int>(args[at ? 2 : 1]) & 07777;
        const std::string host_path = MapPath(GuestPathAt(directory, path));
        const int result = at ? ::fchmodat(directory, host_path.c_str(), mode, 0)
                              : ::chmod(host_path.c_str(), mode);
        return result == 0 ? 0 : -errno;
    }

    case kSysFchmod: {
        return ::fchmod(static_cast<int>(args[0]), static_cast<int>(args[1]) & 07777) == 0
                   ? 0
                   : -errno;
    }

    // A download cache stamps each file with the server's time (utime); bionic
    // turns utime, utimes, futimes and futimens into this one call. A null
    // path is the descriptor itself. UTIME_NOW and UTIME_OMIT are the same
    // numbers in the guest's 32-bit timespec as in the host's.
    case kSysUtimensat: {
        const int directory = static_cast<int>(args[0]);
        const std::uint32_t times_address = args[2];
        const int flags = static_cast<int>(args[3]);
        timespec times[2]{};
        const timespec* host_times = nullptr;
        if (times_address != 0) {
            GuestTimespec guest[2]{};
            if (!arena_.IsMapped(times_address, sizeof(guest))) {
                return -EFAULT;
            }
            std::memcpy(guest, arena_.Ptr(times_address), sizeof(guest));
            for (int i = 0; i < 2; ++i) {
                times[i].tv_sec = guest[i].seconds;
                times[i].tv_nsec = guest[i].nanoseconds;
            }
            host_times = times;
        }
        if (args[1] == 0) {
            return ::futimens(directory, host_times) == 0 ? 0 : -errno;
        }
        std::string path;
        if (!ReadString(args[1], path)) {
            return -EFAULT;
        }
        const std::string host_path = MapPath(GuestPathAt(directory, path));
        const int result = ::utimensat(directory, host_path.c_str(), host_times, flags);
        TracePath(path, host_path, result == 0 ? 0 : -errno);
        return result == 0 ? 0 : -errno;
    }

    case kSysFchownat: {
        std::string path;
        if (!ReadString(args[1], path)) {
            return -EFAULT;
        }
        const std::string host_path = MapPath(GuestPathAt(static_cast<int>(args[0]), path));
        return ::fchownat(static_cast<int>(args[0]), host_path.c_str(),
                          HostOwner(args[2]), HostOwner(args[3]),
                          static_cast<int>(args[4])) == 0
                   ? 0
                   : -errno;
    }

    // ARM's `truncate` and `ftruncate` take a 32-bit length. Their 64-bit forms
    // follow the EABI rule for a 64-bit argument: it starts at an even register,
    // so r1 is padding and the length is r2 (low) and r3 (high). Reading r1:r2
    // gave a huge length from whatever r1 held, and ftruncate failed with EFBIG.
    case kSysTruncate: {
        std::string path;
        if (!ReadString(args[0], path)) {
            return -EFAULT;
        }
        const std::string host_path = MapPath(ResolveGuestPath(path));
        return ::truncate(host_path.c_str(), static_cast<std::int32_t>(args[1])) == 0 ? 0 : -errno;
    }

    case kSysTruncate64: {
        std::string path;
        if (!ReadString(args[0], path)) {
            return -EFAULT;
        }
        const std::string host_path = MapPath(ResolveGuestPath(path));
        const std::uint64_t length = Split64(args[2], args[3]);
        return ::truncate(host_path.c_str(), static_cast<off_t>(length)) == 0 ? 0 : -errno;
    }

    case kSysFtruncate64: {
        const std::uint64_t length = Split64(args[2], args[3]);
        return ::ftruncate(static_cast<int>(args[0]), static_cast<off_t>(length)) == 0 ? 0
                                                                                        : -errno;
    }

    case kSysSync:
        ::sync();
        return 0;

    case kSysFsync:
    case kSysFdatasync: {
        const int fd = static_cast<int>(args[0]);
        const int result = number == kSysFsync ? ::fsync(fd) : ::fdatasync(fd);
        return result < 0 ? -errno : 0;
    }

    // LOCK_SH/LOCK_EX/LOCK_NB/LOCK_UN are the same numbers on both ABIs and
    // guest descriptors are host descriptors, so the lock is the host's own:
    // another process that locks the file sees it, as on a device.
    case kSysFlock:
        return ::flock(static_cast<int>(args[0]), static_cast<int>(args[1])) == 0 ? 0 : -errno;

    case kSysLinkat: {
        std::string target;
        std::string link;
        if (!ReadString(args[1], target) || !ReadString(args[3], link)) {
            return -EFAULT;
        }
        const std::string host_target = MapPath(GuestPathAt(static_cast<int>(args[0]), target));
        const std::string host_link = MapPath(GuestPathAt(static_cast<int>(args[2]), link));
        return ::linkat(static_cast<int>(args[0]), host_target.c_str(),
                        static_cast<int>(args[2]), host_link.c_str(),
                        static_cast<int>(args[4])) == 0
                   ? 0
                   : -errno;
    }

    case kSysSymlinkat: {
        std::string target;
        std::string link;
        if (!ReadString(args[0], target) || !ReadString(args[2], link)) {
            return -EFAULT;
        }
        // The target stays a guest path -- whatever follows the link maps it
        // again -- while the link itself has to exist on the host.
        const std::string host_link = MapPath(GuestPathAt(static_cast<int>(args[1]), link));
        return ::symlinkat(target.c_str(), static_cast<int>(args[1]), host_link.c_str()) == 0
                   ? 0
                   : -errno;
    }

    case kSysSchedPolicy:
        return 0;  // SCHED_OTHER, the only policy the container has
    case kSysSchedSetaffinity:
        return 0;

    case kSysReadlink:
    case kSysReadlinkat: {
        const bool at = number == kSysReadlinkat;
        const int directory = at ? static_cast<int>(args[0]) : AT_FDCWD;
        std::string path;
        if (!ReadString(args[at ? 1 : 0], path)) {
            return -EFAULT;
        }
        const std::uint32_t buffer = args[at ? 2 : 1];
        const std::uint32_t size = args[at ? 3 : 2];
        if (size != 0 && !arena_.IsMapped(buffer, size)) {
            return -EFAULT;
        }
        // The guest's own executable is not the host process image. bionic's
        // linker takes the name (and the stat) of /proc/self/exe as the main
        // executable, so answer with the guest path the boot program was
        // started as.
        if (!executable_path_.empty() && path == "/proc/self/exe") {
            const std::uint32_t length =
                std::min<std::uint32_t>(static_cast<std::uint32_t>(executable_path_.size()), size);
            std::memcpy(arena_.Ptr(buffer), executable_path_.data(), length);
            return static_cast<std::int32_t>(length);
        }
        const std::string host_path = MapPath(GuestPathAt(directory, path));
        const ssize_t result = at ? ::readlinkat(directory, host_path.c_str(),
                                                 reinterpret_cast<char*>(arena_.Ptr(buffer)), size)
                                  : ::readlink(host_path.c_str(),
                                               reinterpret_cast<char*>(arena_.Ptr(buffer)), size);
        TracePath(path, host_path, result < 0 ? -errno : static_cast<int>(result));
        return result < 0 ? -errno : ClampSize(result);
    }

    case kSysGetcwd: {
        const std::uint32_t buffer = args[0];
        const std::uint32_t size = args[1];
        std::string cwd;
        {
            const std::lock_guard lock(cwd_mutex_);
            cwd = cwd_;
        }
        const std::uint32_t length = static_cast<std::uint32_t>(cwd.size()) + 1;
        if (size < length) {
            return -ERANGE;
        }
        if (!arena_.IsMapped(buffer, length)) {
            return -EFAULT;
        }
        std::memcpy(arena_.Ptr(buffer), cwd.c_str(), length);
        return static_cast<std::int32_t>(length);
    }

    // The working directory is the guest's own, a guest path; the host's is
    // left alone, since the container's Java side shares the process.
    case kSysChdir: {
        std::string path;
        if (!ReadString(args[0], path)) {
            return -EFAULT;
        }
        if (path.empty()) {
            return -ENOENT;
        }
        path = ResolveGuestPath(std::move(path));
        const std::string host_path = MapPath(path);
        struct stat host {};
        const int result = ::stat(host_path.c_str(), &host) == 0 ? 0 : -errno;
        TracePath(path, host_path, result);
        if (result != 0) {
            return result;
        }
        if (!S_ISDIR(host.st_mode)) {
            return -ENOTDIR;
        }
        const std::lock_guard lock(cwd_mutex_);
        cwd_ = JoinGuestPath("/", path);
        return 0;
    }

    // A descriptor carries no guest name, only the host's. The container maps
    // its own folders onto themselves (a Java-provided directory is already a
    // host path), so the host name is the guest name for every directory the
    // guest can open there.
    case kSysFchdir: {
        const int fd = static_cast<int>(args[0]);
        struct stat host {};
        if (::fstat(fd, &host) != 0) {
            return -errno;
        }
        if (!S_ISDIR(host.st_mode)) {
            return -ENOTDIR;
        }
        char target[PATH_MAX];
        const std::string link = "/proc/self/fd/" + std::to_string(fd);
        const ssize_t length = ::readlink(link.c_str(), target, sizeof(target) - 1);
        if (length <= 0) {
            return length < 0 ? -errno : -ENOENT;
        }
        const std::lock_guard lock(cwd_mutex_);
        cwd_ = JoinGuestPath("/", std::string(target, static_cast<std::size_t>(length)));
        return 0;
    }

    case kSysGetpid:
        if (const std::int32_t fake = guest_ptrace::CurrentPid(); fake != 0) {
            return fake;
        }
        return static_cast<std::int32_t>(::getpid());

    case kSysUmask:
        // The file-creation mask is per process, and the guest shares the
        // host's. bionic's umask() checks the old mask it gets back with
        // FORTIFY, and Gecko restores whatever umask(0) answered, so an error
        // value here aborts it.
        return static_cast<std::int32_t>(::umask(static_cast<mode_t>(args[0] & 0777)));

    case kSysGettid:
        return static_cast<std::int32_t>(::gettid());

    case kSysGetuid:
    case kSysGetuid32:
        return 10000;
    case kSysGeteuid:
    case kSysGeteuid32:
        return 10000;
    case kSysGetgid:
    case kSysGetgid32:
        return 10000;
    case kSysGetegid:
    case kSysGetegid32:
        return 10000;
    case kSysGetppid:
        if (const std::int32_t parent = guest_ptrace::CurrentParentPid(); parent != 0) {
            return parent;
        }
        return 1;

    case kSysGetpgid: {
        const std::int32_t pid = args[0] == 0 ? GuestSelfPid() : static_cast<std::int32_t>(args[0]);
        if (const std::int32_t group = GuestProcessGroup(pid); group != 0) {
            return group;
        }
        // Another process of the device: the host knows it, or answers ESRCH.
        const pid_t group = ::getpgid(pid);
        return group < 0 ? -errno : static_cast<std::int32_t>(group);
    }

    case kSysSetpgid: {
        const std::int32_t self = GuestSelfPid();
        const std::int32_t pid = args[0] == 0 ? self : static_cast<std::int32_t>(args[0]);
        const std::int32_t group = args[1] == 0 ? pid : static_cast<std::int32_t>(args[1]);
        if (pid < 0 || group < 0) {
            return -EINVAL;
        }
        // Only a process's own group is the guest's to change here; a device
        // answers ESRCH for a pid that is neither the caller nor its child.
        if (pid != self) {
            return -ESRCH;
        }
        // A process may lead a new group of its own or join one that exists;
        // the only groups the guest can name are its own processes'.
        if (group != pid && group != GuestProcessGroup(static_cast<std::int32_t>(::getpid())) &&
            group != static_cast<std::int32_t>(::getpid())) {
            return -EPERM;
        }
        const std::lock_guard<std::mutex> lock(g_process_groups_mutex);
        g_process_groups[pid] = group;
        return 0;
    }

    case kSysMmap2: {
        std::int32_t error = 0;
        // SetGuestLibraryPlaces: a PROT_NONE anonymous reservation without an
        // address (the guest linker's, for a whole library) asks for the range
        // of the file of its size; GuestMemory honours it as a hint when it is
        // free.
        constexpr std::uint32_t kFixedFlags = 0x10u /*MAP_FIXED*/ | 0x100000u /*MAP_FIXED_NOREPLACE*/;
        std::uint32_t place = 0;
        if (!t_places_read.empty() && args[0] == 0 && args[2] == 0 /*PROT_NONE*/ &&
            (args[3] & 0x20u /*MAP_ANONYMOUS*/) != 0 && (args[3] & kFixedFlags) == 0) {
            const std::uint64_t size = (std::uint64_t(args[1]) + 0xFFFu) & ~std::uint64_t{0xFFFu};
            const auto read = std::find_if(t_places_read.begin(), t_places_read.end(),
                                           [size](const LibraryPlace& each) { return each.size == size; });
            if (read != t_places_read.end()) {
                place = read->address;
                t_places_read.erase(read);
            }
        }
        if ((args[3] & 0x10u /*MAP_FIXED*/) != 0) {
            DropCode(args[0], args[1]);
        }
        const std::uint32_t mapped = memory_.Map(place != 0 ? place : args[0], args[1],
                                                 static_cast<int>(args[3]), static_cast<int>(args[4]),
                                                 args[5], &error, static_cast<int>(args[2]));
        if (mapped != place && place != 0) {
            static std::atomic<bool> told{false};
            if (!told.exchange(true)) {
                ARMBAT_LOG_WARN("Armbat", "mmap: library place 0x%08x taken, got 0x%08x", place, mapped);
            }
        }
        // Every file mapping is registered, small ones too: a 100 KB library is
        // still a module, and an exit or a fault inside it needs its name and
        // offset (the frame list of an exit only shows module addresses).
        char origin[256] = "-";
        if ((args[3] & 0x20u /*MAP_ANONYMOUS*/) == 0 && static_cast<std::int32_t>(args[4]) >= 0) {
            char link[64];
            std::snprintf(link, sizeof(link), "/proc/self/fd/%d", static_cast<int>(args[4]));
            const ssize_t read = ::readlink(link, origin, sizeof(origin) - 1);
            if (read > 0) {
                origin[read] = '\0';
            }
        }
        const LibraryPlaces* const places = g_library_places.load(std::memory_order_acquire);
        if (places != nullptr && mapped != 0 && (args[3] & kFixedFlags) == 0 && std::strcmp(origin, "-") != 0) {
            const auto file = places->find(origin);
            if (file != places->end() &&
                std::none_of(t_places_read.begin(), t_places_read.end(), [&](const LibraryPlace& each) {
                    return each.address == file->second.address;
                })) {
                t_places_read.push_back(file->second);
            }
        }
        if (args[1] >= 0x40000) {
            static std::atomic<unsigned> reported{0};
            if (reported.fetch_add(1, std::memory_order_relaxed) < 24) {
                ARMBAT_LOG_INFO("Armbat",
                                    "mmap: length=0x%08x at=0x%08x offset=0x%08x file=%s", args[1],
                                    mapped != 0 ? mapped : static_cast<std::uint32_t>(error), args[5],
                                    origin);
            }
        }
        if (mapped != 0 && std::strcmp(origin, "-") != 0) {
            RegisterGuestModuleMapping(mapped, args[1], origin);
            armbat::NoteGuestFileMapping(mapped, args[1], args[5], origin);
            // Not without any access: writing to those pages faults.
            if ((args[3] & 0x02u /*MAP_PRIVATE*/) != 0 && (args[2] & 7u) != 0) {
                armbat::RedirectRefusedImports(static_cast<int>(args[4]), origin,
                                               std::uint64_t(args[5]) << 12, arena_.Ptr(mapped),
                                               args[1]);
            }
        }
        return mapped != 0 ? static_cast<std::int32_t>(mapped) : error;
    }

    case kSysMunmap:
        DropCode(args[0], args[1]);
        if (memory_.Unmap(args[0], args[1])) {
            armbat::UnregisterGuestMappings(args[0], args[1]);
            return 0;
        }        return -EINVAL;

    case kSysMremap: {
        DropCode(args[0], args[1]);
        if ((args[3] & 2u /*MREMAP_FIXED*/) != 0) {
            DropCode(args[4], args[2]);
        }
        const GuestMemory::RemapResult remapped =
            memory_.Remap(args[0], args[1], args[2], static_cast<int>(args[3]), args[4]);
        if (remapped.address == 0) {
            return remapped.error;
        }
        // The names of file ranges follow the mapping, as /proc/self/maps does.
        armbat::UnregisterGuestMappings(args[0], args[1]);
        if (!remapped.file.empty()) {
            RegisterGuestModuleMapping(remapped.address, args[2], remapped.file);
            armbat::NoteGuestFileMapping(remapped.address, args[2],
                                         static_cast<std::uint32_t>(remapped.offset), remapped.file);
        }
        // Code that moved is new code at its new address; blocks the JIT built
        // there for an earlier mapping are stale.
        if (remapped.executable && remapped.address != args[0]) {
            CallingMachine(machine_).InvalidateCacheRange(remapped.address, args[2]);
        }
        return static_cast<std::int32_t>(remapped.address);
    }

    case kSysMprotect: {
        if (args[1] == 0) {
            return 0;
        }
        const std::uint32_t address = args[0] & ~0xfffu;
        const std::uint32_t length = (args[1] + (args[0] & 0xfff) + 0xfff) & ~0xfffu;
        // PROT_NONE pages fault (guard pages, fix-and-resume handlers); the
        // other bits are recorded for /proc/self/maps, while the arena stays
        // readable and writable and the JIT fetches code through callbacks.
        return memory_.Protect(address, length, static_cast<int>(args[2]));
    }

    case kSysBrk:
        return static_cast<std::int32_t>(memory_.Break(args[0]));

    case kSysClockGettime: {
        const std::uint32_t buffer = args[1];
        if (!arena_.IsMapped(buffer, sizeof(GuestTimespec))) {
            return -EFAULT;
        }
        timespec host{};
        // A negative id is a process's or thread's CPU clock, with the pid or
        // tid inside it; both are the host's own numbers.
        if (::clock_gettime(static_cast<clockid_t>(args[0]), &host) != 0) {
            return -errno;
        }
        const GuestTimespec guest{static_cast<std::int32_t>(host.tv_sec),
                                  static_cast<std::int32_t>(host.tv_nsec)};
        std::memcpy(arena_.Ptr(buffer), &guest, sizeof(guest));
        return 0;
    }

    case kSysClockGetres: {
        const std::uint32_t buffer = args[1];
        if (buffer != 0 && !arena_.IsMapped(buffer, sizeof(GuestTimespec))) {
            return -EFAULT;
        }
        timespec host{};
        if (::clock_getres(static_cast<clockid_t>(args[0]), &host) != 0) {
            return -errno;
        }
        if (buffer == 0) {
            return 0;
        }
        const GuestTimespec guest{static_cast<std::int32_t>(host.tv_sec),
                                  static_cast<std::int32_t>(host.tv_nsec)};
        std::memcpy(arena_.Ptr(buffer), &guest, sizeof(guest));
        return 0;
    }

    case kSysGettimeofday: {
        const std::uint32_t buffer = args[0];
        const std::uint32_t zone = args[1];
        struct timezone host_zone {};
        if ((buffer != 0 && !arena_.IsMapped(buffer, sizeof(GuestTimeval))) ||
            (zone != 0 && !arena_.IsMapped(zone, sizeof(host_zone)))) {
            return -EFAULT;
        }
        timeval host{};
        if (::gettimeofday(&host, &host_zone) != 0) {
            return -errno;
        }
        if (zone != 0) {
            std::memcpy(arena_.Ptr(zone), &host_zone, sizeof(host_zone));
        }
        if (buffer != 0) {
            const GuestTimeval guest{static_cast<std::int32_t>(host.tv_sec),
                                     static_cast<std::int32_t>(host.tv_usec)};
            std::memcpy(arena_.Ptr(buffer), &guest, sizeof(guest));
        }
        return 0;
    }

    case kSysNanosleep: {
        const std::uint32_t request = args[0];
        const std::uint32_t remaining = args[1];
        if (!arena_.IsMapped(request, sizeof(GuestTimespec))) {
            return -EFAULT;
        }
        GuestTimespec guest{};
        std::memcpy(&guest, arena_.Ptr(request), sizeof(guest));
        timespec host{guest.seconds, guest.nanoseconds};
        if (::nanosleep(&host, &host) != 0) {
            if (errno == EINTR && arena_.IsMapped(remaining, sizeof(GuestTimespec))) {
                const GuestTimespec left{static_cast<std::int32_t>(host.tv_sec),
                                         static_cast<std::int32_t>(host.tv_nsec)};
                std::memcpy(arena_.Ptr(remaining), &left, sizeof(left));
            }
            return -errno;
        }
        return 0;
    }

    // futex: the guest's own lock words live in the arena, so the host kernel can
    // wait on them directly. Guest threads then sleep in the host instead of
    // spinning under the JIT.
    //
    // What the fourth and fifth arguments are depends on the operation, as in
    // the kernel: a timeout pointer for the waits, a count and a second word for
    // the requeues and FUTEX_WAKE_OP, nothing at all for a wake. Rust's
    // futex_wake passes only three arguments, so the rest are whatever bionic's
    // syscall() stub found on the stack; checking them as pointers failed such
    // a wake with EFAULT whenever the junk was not mapped. The waiter then slept
    // on a word that already said "notified" (a Glean thread holding a lock the
    // UI thread needed, until an ANR dump's signal woke it).
    case kSysFutex: {
        const std::uint32_t address = args[0];
        const int operation = static_cast<int>(args[1]);
        const std::uint32_t value = args[2];
        const int command = operation & FUTEX_CMD_MASK;
        const bool takes_timeout = command == FUTEX_WAIT || command == FUTEX_WAIT_BITSET ||
                                   command == FUTEX_LOCK_PI || command == FUTEX_LOCK_PI2 ||
                                   command == FUTEX_WAIT_REQUEUE_PI;
        const bool takes_count = command == FUTEX_REQUEUE || command == FUTEX_CMP_REQUEUE ||
                                 command == FUTEX_WAKE_OP || command == FUTEX_CMP_REQUEUE_PI;
        const bool takes_address2 = takes_count || command == FUTEX_WAIT_REQUEUE_PI;

        if (!arena_.IsMapped(address, sizeof(std::uint32_t))) {
            return -EFAULT;
        }
        int* target = reinterpret_cast<int*>(arena_.Ptr(address));
        int* target2 = nullptr;
        if (takes_address2) {
            if (!arena_.IsMapped(args[4], sizeof(std::uint32_t))) {
                return -EFAULT;
            }
            target2 = reinterpret_cast<int*>(arena_.Ptr(args[4]));
        }

        timespec timeout{};
        const timespec* timeout_pointer = nullptr;
        if (takes_timeout && args[3] != 0) {
            if (!arena_.IsMapped(args[3], sizeof(GuestTimespec))) {
                return -EFAULT;
            }
            GuestTimespec guest{};
            std::memcpy(&guest, arena_.Ptr(args[3]), sizeof(guest));
            timeout.tv_sec = guest.seconds;
            timeout.tv_nsec = guest.nanoseconds;
            timeout_pointer = &timeout;
        }
        // The kernel reads the fourth argument as a count for these; a pointer
        // there would requeue an address's worth of waiters.
        const void* fourth = takes_count
                                 ? reinterpret_cast<const void*>(static_cast<std::uintptr_t>(args[3]))
                                 : timeout_pointer;

        // A parked thread is the usual shape of a guest hang. Record it so the
        // watchdog can report who is parked on what, and otherwise behave
        // exactly like a futex: a wait without a timeout waits forever.
        const bool waiting = command == FUTEX_WAIT || command == FUTEX_WAIT_BITSET;
        if (waiting && timeout_pointer == nullptr) {
            FutexWaitBegin(address, static_cast<std::int32_t>(value), operation, CallingMachine(machine_));
        }
        const long result = ::syscall(SYS_futex, target, operation, value, fourth, target2, args[5]);
        const int error = errno;
        if (waiting && timeout_pointer == nullptr) {
            FutexWaitEnd();
        }
        return result < 0 ? -error : static_cast<std::int32_t>(result);
    }

    case kSysSetTidAddress: {
        // The first call is bionic's main thread, which also caches the answer
        // as its pid: FixCachedPid corrects that on the thread's next call.
        const auto tid = static_cast<std::int32_t>(::gettid());
        if (!pid_fix_armed_.exchange(true, std::memory_order_acq_rel)) {
            pid_fix_address_ = args[0];
            pid_fix_tid_ = tid;
            pid_fix_pending_.store(true, std::memory_order_release);
        }
        t_thread_clear_tid = args[0];
        return tid;
    }

    case kSysSetRobustList:
        return 0;

    case kSysSchedGetaffinity: {
        const std::uint32_t size = args[1];
        const std::uint32_t mask = args[2];
        if (size != 0 && !arena_.IsMapped(mask, size)) {
            return -EFAULT;
        }
        std::vector<unsigned char> buffer(std::max<std::uint32_t>(size, sizeof(cpu_set_t)), 0);
        if (::sched_getaffinity(0, buffer.size(), reinterpret_cast<cpu_set_t*>(buffer.data())) !=
            0) {
            return -errno;
        }
        if (size != 0) {
            std::memcpy(arena_.Ptr(mask), buffer.data(), size);
        }
        return 0;
    }

    case kSysSchedYield:
        ::sched_yield();
        return 0;

    case kSysPrctl:
        // A guest thread runs on its own host thread, so its name is that
        // thread's name, as on a device (pthread_setname_np/getname_np use
        // these two on the calling thread). Other options keep their old answer.
        if (args[0] == PR_SET_NAME) {
            char name[16] = {};
            for (std::uint32_t i = 0; i + 1 < sizeof(name); ++i) {
                if (!arena_.IsMapped(args[1] + i, 1)) {
                    return -EFAULT;
                }
                name[i] = static_cast<char>(*arena_.Ptr(args[1] + i));
                if (name[i] == '\0') {
                    break;
                }
            }
            return ::prctl(PR_SET_NAME, name) < 0 ? -errno : 0;
        }
        if (args[0] == PR_GET_NAME) {
            char name[16] = {};
            if (!arena_.IsMapped(args[1], sizeof(name))) {
                return -EFAULT;
            }
            if (::prctl(PR_GET_NAME, name) < 0) {
                return -errno;
            }
            std::memcpy(arena_.Ptr(args[1]), name, sizeof(name));
            return 0;
        }
        return 0;

    case kSysUname: {
        const std::uint32_t buffer = args[0];
        if (!arena_.IsMapped(buffer, sizeof(GuestUtsname))) {
            return -EFAULT;
        }
        GuestUtsname guest{};
        std::snprintf(guest.sysname, sizeof(guest.sysname), "Linux");
        std::snprintf(guest.nodename, sizeof(guest.nodename), "localhost");
        std::snprintf(guest.release, sizeof(guest.release), "3.18.0-armbat");
        std::snprintf(guest.version, sizeof(guest.version), "#1 SMP PREEMPT");
        std::snprintf(guest.machine, sizeof(guest.machine), "armv7l");
        std::snprintf(guest.domainname, sizeof(guest.domainname), "(none)");
        std::memcpy(arena_.Ptr(buffer), &guest, sizeof(guest));
        return 0;
    }

    case kSysPrlimit64: {
        const std::uint32_t resource = args[1];
        const std::uint32_t new_limit = args[2];
        const std::uint32_t old_limit = args[3];
        if (new_limit != 0 && !arena_.IsMapped(new_limit, sizeof(GuestRlimit64))) {
            return -EFAULT;
        }
        if (old_limit != 0 && !arena_.IsMapped(old_limit, sizeof(GuestRlimit64))) {
            return -EFAULT;
        }
        struct rlimit host {};
        if (::getrlimit(static_cast<int>(resource), &host) != 0) {
            return -errno;
        }
        if (new_limit != 0) {
            // Limits are advisory inside a container: refusing the change keeps
            // the guest running instead of failing its libc initialization.
        }
        if (old_limit != 0) {
            GuestRlimit64 guest{};
            guest.current = host.rlim_cur == RLIM_INFINITY
                                ? ~std::uint64_t{0}
                                : static_cast<std::uint64_t>(host.rlim_cur);
            guest.maximum = host.rlim_max == RLIM_INFINITY
                                ? ~std::uint64_t{0}
                                : static_cast<std::uint64_t>(host.rlim_max);
            std::memcpy(arena_.Ptr(old_limit), &guest, sizeof(guest));
        }
        return 0;
    }

    case kSysSetrlimit:
        return 0;

    case kSysUgetrlimit: {
        // The kernel's 32-bit layout: two rlim_t words, not two 64-bit ones.
        // A guest that asks for RLIMIT_NOFILE sizes its descriptor table from
        // this answer, and ENOSYS here leaves that size to whatever the caller
        // had on its stack: Mono read its file table through a pointer that
        // came from an unfilled rlimit.
        const std::uint32_t resource = args[0];
        const std::uint32_t limit = args[1];
        if (!arena_.IsMapped(limit, sizeof(GuestRlimit32))) {
            return -EFAULT;
        }
        struct rlimit host {};
        if (::getrlimit(static_cast<int>(resource), &host) != 0) {
            return -errno;
        }
        GuestRlimit32 guest{};
        guest.current = host.rlim_cur == RLIM_INFINITY
                            ? ~std::uint32_t{0}
                            : static_cast<std::uint32_t>(host.rlim_cur);
        guest.maximum = host.rlim_max == RLIM_INFINITY
                            ? ~std::uint32_t{0}
                            : static_cast<std::uint32_t>(host.rlim_max);
        std::memcpy(arena_.Ptr(limit), &guest, sizeof(guest));
        return 0;
    }

    case kSysPersonality: {
        // bionic's early init queries the persona and then sets a flag on it.
        // There is one persona in a container, and refusing the change makes
        // the linker call __libc_fatal, so both directions succeed. A 32-bit
        // process on an arm64 kernel starts as PER_LINUX32.
        if (args[0] == 0xffffffffu) {
            return static_cast<std::int32_t>(g_persona.load(std::memory_order_relaxed));
        }
        return static_cast<std::int32_t>(g_persona.exchange(args[0], std::memory_order_relaxed));
    }

    case kSysSigaction:
    case kSysRtSigaction: {
        // Dispositions are recorded here; delivery happens at a safe point on
        // the target thread (see guest_signal.cpp). Both structs follow the ARM
        // kernel exactly, which is also what the guest's bionic passes through:
        //   sigaction (old_sigaction): handler, mask (32), flags, restorer
        //   rt_sigaction (sigaction): handler, flags, restorer, mask (64)
        // The old action is written at the same size and no more: signal() keeps
        // its stack canary right after its local copy, and a longer write is a
        // "stack corruption detected" abort before the first frame.
        const int signal = static_cast<int>(args[0]);
        const bool rt = number == kSysRtSigaction;
        if (signal < 1 || signal > 64 || (rt && args[3] != 8)) {
            return -EINVAL;
        }
        const std::uint32_t size = rt ? 20u : 16u;
        const std::uint32_t new_action = args[1];
        const std::uint32_t old_action = args[2];
        if ((new_action != 0 && !arena_.IsMapped(new_action, size)) ||
            (old_action != 0 && !arena_.IsMapped(old_action, size))) {
            return -EFAULT;
        }
        const GuestSigaction previous = GetGuestSignalAction(signal);
        if (new_action != 0) {
            const std::uint32_t* words =
                reinterpret_cast<const std::uint32_t*>(arena_.Ptr(new_action));
            GuestSigaction action;
            action.handler = words[0];
            if (rt) {
                action.flags = words[1];
                action.restorer = words[2];
                action.mask = words[3] | (static_cast<std::uint64_t>(words[4]) << 32);
            } else {
                action.mask = words[1];
                action.flags = words[2];
                action.restorer = words[3];
            }
            const int result = SetGuestSignalAction(signal, action);
            if (result != 0) {
                return result;
            }
        }
        if (old_action != 0) {
            std::uint32_t* words = reinterpret_cast<std::uint32_t*>(arena_.Ptr(old_action));
            words[0] = previous.handler;
            if (rt) {
                words[1] = previous.flags;
                words[2] = previous.restorer;
                words[3] = static_cast<std::uint32_t>(previous.mask);
                words[4] = static_cast<std::uint32_t>(previous.mask >> 32);
            } else {
                words[1] = static_cast<std::uint32_t>(previous.mask);
                words[2] = previous.flags;
                words[3] = previous.restorer;
            }
        }
        return 0;
    }

    case kSysSigprocmask:
    case kSysRtSigprocmask: {
        // The pre-RT variant carries 32-bit sets and no size; SIG_SETMASK there
        // leaves the real-time half of the mask alone, as the kernel does.
        const bool rt = number == kSysRtSigprocmask;
        if (rt && args[3] != 8) {
            return -EINVAL;
        }
        const std::uint32_t size = rt ? 8u : 4u;
        const std::uint32_t set_address = args[1];
        const std::uint32_t old_address = args[2];
        if ((set_address != 0 && !arena_.IsMapped(set_address, size)) ||
            (old_address != 0 && !arena_.IsMapped(old_address, size))) {
            return -EFAULT;
        }
        A32Machine& caller = CallingMachine(machine_);
        std::uint64_t set = 0;
        if (set_address != 0) {
            std::memcpy(&set, arena_.Ptr(set_address), size);
            if (!rt && args[0] == SIG_SETMASK) {
                set |= caller.BlockedSignals() & 0xffffffff00000000ull;
            }
        }
        std::uint64_t old_set = 0;
        const int result =
            GuestSigprocmask(caller, args[0], set_address != 0 ? &set : nullptr, &old_set);
        if (result != 0) {
            return result;
        }
        if (old_address != 0) {
            std::memcpy(arena_.Ptr(old_address), &old_set, size);
        }
        return 0;
    }

    case kSysSigpending:
    case kSysRtSigpending: {
        const bool rt = number == kSysRtSigpending;
        if (rt && args[1] != 8) {
            return -EINVAL;
        }
        const std::uint32_t size = rt ? 8u : 4u;
        if (!arena_.IsMapped(args[0], size)) {
            return -EFAULT;
        }
        A32Machine& caller = CallingMachine(machine_);
        const std::uint64_t pending = caller.PendingSignals() & caller.BlockedSignals();
        std::memcpy(arena_.Ptr(args[0]), &pending, size);
        return 0;
    }

    case kSysSigsuspend:
        // The old call: the mask itself, 32 bits, in the third argument.
        return GuestSigsuspend(CallingMachine(machine_), args[2]);

    case kSysRtSigsuspend: {
        // A thread suspends here until a signal its temporary mask lets through
        // arrives; libmono's Boehm collector parks every stopped thread this
        // way and resumes it with a signal. The handler runs on the way out,
        // with the temporary mask; its frame saves the caller's.
        if (args[1] != 8) {
            return -EINVAL;
        }
        if (!arena_.IsMapped(args[0], 8)) {
            return -EFAULT;
        }
        std::uint64_t mask = 0;
        std::memcpy(&mask, arena_.Ptr(args[0]), sizeof(mask));
        return GuestSigsuspend(CallingMachine(machine_), mask);
    }

    case kSysRtSigtimedwait: {
        // sigwait and its kin, and the thread behind each of bionic's
        // SIGEV_THREAD timers, which waits here for the timer's SI_TIMER signal.
        if (args[3] != 8) {
            return -EINVAL;
        }
        if (!arena_.IsMapped(args[0], 8) || (args[1] != 0 && !arena_.IsMapped(args[1], 128))) {
            return -EFAULT;
        }
        std::optional<std::chrono::nanoseconds> timeout;
        if (args[2] != 0) {
            if (!arena_.IsMapped(args[2], sizeof(GuestTimespec))) {
                return -EFAULT;
            }
            GuestTimespec guest{};
            std::memcpy(&guest, arena_.Ptr(args[2]), sizeof(guest));
            if (guest.seconds < 0 || guest.nanoseconds < 0 || guest.nanoseconds >= 1'000'000'000) {
                return -EINVAL;
            }
            timeout = std::chrono::seconds(guest.seconds) + std::chrono::nanoseconds(guest.nanoseconds);
        }
        std::uint64_t set = 0;
        std::memcpy(&set, arena_.Ptr(args[0]), sizeof(set));
        std::array<std::uint32_t, 6> info{};
        const int result = GuestSigtimedwait(CallingMachine(machine_), set, &info, timeout);
        if (result > 0 && args[1] != 0) {
            std::memset(arena_.Ptr(args[1]), 0, 128);
            std::memcpy(arena_.Ptr(args[1]), info.data(), sizeof(info));
        }
        return result;
    }

    case kSysTimerCreate: {
        // struct sigevent on ARM: value, signo, notify, then the thread id.
        const std::uint32_t event_address = args[1];
        const std::uint32_t id_address = args[2];
        if ((event_address != 0 && !arena_.IsMapped(event_address, 16)) ||
            !arena_.IsMapped(id_address, 4)) {
            return -EFAULT;
        }
        GuestSigevent event;
        if (event_address != 0) {
            std::memcpy(&event, arena_.Ptr(event_address), sizeof(event));
        }
        std::int32_t id = 0;
        const int result = GuestTimerCreate(static_cast<std::int32_t>(args[0]),
                                            event_address != 0 ? &event : nullptr, &id);
        if (result == 0) {
            std::memcpy(arena_.Ptr(id_address), &id, sizeof(id));
        }
        return result;
    }

    case kSysTimerSettime: {
        const std::uint32_t new_value = args[2];
        const std::uint32_t old_value = args[3];
        if (!arena_.IsMapped(new_value, sizeof(GuestItimerspec)) ||
            (old_value != 0 && !arena_.IsMapped(old_value, sizeof(GuestItimerspec)))) {
            return -EFAULT;
        }
        GuestItimerspec guest{};
        std::memcpy(&guest, arena_.Ptr(new_value), sizeof(guest));
        struct itimerspec host{};
        host.it_interval = ToHostTimespec(guest.interval);
        host.it_value = ToHostTimespec(guest.value);
        struct itimerspec previous{};
        const int result = GuestTimerSettime(static_cast<std::int32_t>(args[0]),
                                             static_cast<int>(args[1]), host, &previous);
        if (result == 0 && old_value != 0) {
            const GuestItimerspec out{FromHostTimespec(previous.it_interval),
                                      FromHostTimespec(previous.it_value)};
            std::memcpy(arena_.Ptr(old_value), &out, sizeof(out));
        }
        return result;
    }

    case kSysTimerGettime: {
        if (!arena_.IsMapped(args[1], sizeof(GuestItimerspec))) {
            return -EFAULT;
        }
        struct itimerspec host{};
        const int result = GuestTimerGettime(static_cast<std::int32_t>(args[0]), &host);
        if (result == 0) {
            const GuestItimerspec guest{FromHostTimespec(host.it_interval),
                                        FromHostTimespec(host.it_value)};
            std::memcpy(arena_.Ptr(args[1]), &guest, sizeof(guest));
        }
        return result;
    }

    case kSysTimerGetoverrun:
        return GuestTimerGetoverrun(static_cast<std::int32_t>(args[0]));

    case kSysTimerDelete:
        return GuestTimerDelete(static_cast<std::int32_t>(args[0]));

    case kSysSigreturn:
    case kSysRtSigreturn:
        return GuestSigreturn(CallingMachine(machine_), number == kSysRtSigreturn);

    case kSysSigaltstack:
        return GuestSigaltstack(CallingMachine(machine_), args[0], args[1]);

    case kSysSocket: {
        const int fd = ::socket(static_cast<int>(args[0]), static_cast<int>(args[1]),
                                static_cast<int>(args[2]));
        if (fd >= 0) {
            TrackGuestFd(fd);
        }
        return fd < 0 ? -errno : fd;
    }

    case kSysConnect: {
        const int fd = static_cast<int>(args[0]);
        const std::uint32_t address = args[1];
        const std::uint32_t length = args[2];
        sockaddr_storage storage{};
        if (const std::int32_t error = LoadSockaddr(arena_, address, length, &storage); error != 0) {
            return error;
        }
        const auto& guest = reinterpret_cast<const sockaddr_un&>(storage);
        // bionic's async-safe logger (the linker, libc fatal paths) connects a
        // datagram socket to logd and writev()s a binary record. The container
        // accepts that connection and decodes the records itself, because a
        // guest that cannot log is a guest that fails silently.
        if (guest.sun_family == AF_UNIX) {
            const bool filesystem_name =
                std::strncmp(guest.sun_path, "/dev/socket/logdw", sizeof(guest.sun_path)) == 0;
            const bool abstract_name =
                guest.sun_path[0] == '\0' &&
                std::strncmp(guest.sun_path + 1, "logdw", sizeof(guest.sun_path) - 1) == 0;
            if (filesystem_name || abstract_name) {
                MarkLogSocket(fd, true);
                return 0;
            }
        }
        if (OutOfReach(storage)) {
            return -ENETUNREACH;
        }
        socklen_t host_length = length;
        RedirectSocketName(storage, host_length);
        return ::connect(fd, reinterpret_cast<const sockaddr*>(&storage), host_length) == 0
                   ? 0
                   : -errno;
    }

    // The rest of the descriptor's socket life. A game's multi-player and LAN
    // code paths open sockets even in single player -- the server locator pings
    // the local network while the menu loads -- and a layer that answers ENOSYS
    // leaves the engine holding a half-built object it then dereferences. Host
    // descriptors and guest descriptors are the same numbers, and a socket
    // address is the same bytes on both sides, so these pass through.
    case kSysBind: {
        const int fd = static_cast<int>(args[0]);
        const std::uint32_t address = args[1];
        const std::uint32_t length = args[2];
        sockaddr_storage guest{};
        if (const std::int32_t error = LoadSockaddr(arena_, address, length, &guest); error != 0) {
            return error;
        }
        socklen_t host_length = length;
        SocketName name;
        const bool redirected = RedirectSocketName(guest, host_length, &name);
        const sockaddr* const host = reinterpret_cast<const sockaddr*>(&guest);
        if (!redirected) {
            return ::bind(fd, host, host_length) == 0 ? 0 : -errno;
        }
        if (const int taken = NameTaken(name.raw); taken != 0) {
            return taken == -EEXIST ? -EADDRINUSE : taken;
        }
        int error = ::bind(fd, host, host_length) == 0 ? 0 : errno;
        if (error == EADDRINUSE && StaleSocketNode(guest, host_length)) {
            ::unlink(name.node.c_str());
            error = ::bind(fd, host, host_length) == 0 ? 0 : errno;
        }
        if (error == 0) {
            KeepNode(name.raw, name.node);
            const std::lock_guard lock(socket_names_mutex_);
            socket_names_.insert_or_assign(name.node, name.guest);
            ARMBAT_LOG_INFO("Armbat", "socket: guest name %s lives at %s", name.guest.c_str(), name.node.c_str());
        }
        return -error;
    }

    case kSysListen: {
        return ::listen(static_cast<int>(args[0]), static_cast<int>(args[1])) == 0 ? 0 : -errno;
    }

    case kSysAccept:
    case kSysAccept4: {
        const std::uint32_t address = args[1];
        sockaddr_storage peer{};
        socklen_t peer_length = sizeof(peer);
        const int accepted = ::accept4(static_cast<int>(args[0]), reinterpret_cast<sockaddr*>(&peer),
                                       &peer_length, number == kSysAccept4 ? static_cast<int>(args[3]) : 0);
        if (accepted < 0) {
            return -errno;
        }
        if (address != 0) {
            RestoreSocketName(peer, peer_length);
            if (const std::int32_t error = StoreSockaddr(arena_, peer, peer_length, address, args[2]); error != 0) {
                ::close(accepted);
                return error;
            }
        }
        TrackGuestFd(accepted);
        return accepted;
    }

    case kSysGetsockname:
    case kSysGetpeername: {
        const int fd = static_cast<int>(args[0]);
        sockaddr_storage local{};
        socklen_t local_length = sizeof(local);
        const int result =
            number == kSysGetsockname
                ? ::getsockname(fd, reinterpret_cast<sockaddr*>(&local), &local_length)
                : ::getpeername(fd, reinterpret_cast<sockaddr*>(&local), &local_length);
        if (result != 0) {
            return -errno;
        }
        RestoreSocketName(local, local_length);
        return StoreSockaddr(arena_, local, local_length, args[1], args[2]);
    }

    case kSysSetsockopt: {
        const int fd = static_cast<int>(args[0]);
        const int level = static_cast<int>(args[1]);
        const int option = static_cast<int>(args[2]);
        const std::uint32_t value = args[3];
        const std::uint32_t length = args[4];
        // The options whose structure holds a long, a pointer or an address
        // that a 64-bit host aligns to 8 bytes.
        const bool timeout = level == SOL_SOCKET && (option == SO_RCVTIMEO || option == SO_SNDTIMEO);
        const bool filter = level == SOL_SOCKET && option == SO_ATTACH_FILTER;
        const bool group = (level == IPPROTO_IP || level == IPPROTO_IPV6) &&
                           option >= MCAST_JOIN_GROUP && option <= MCAST_LEAVE_SOURCE_GROUP;
        if (timeout || filter || group) {
            const bool two = group && option != MCAST_JOIN_GROUP && option != MCAST_LEAVE_GROUP;
            const std::uint32_t size = !group ? 8 : two ? 260 : 132;
            if (length < size || (filter && length != size)) {
                // The wrong length for the host's structure too: its error to give.
                return ::setsockopt(fd, level, option, arena_.Ptr(value), std::min(length, size - 1)) == 0
                           ? 0
                           : -errno;
            }
            if (!arena_.IsMapped(value, size)) {
                return -EFAULT;
            }
            std::uint32_t words[2];
            std::memcpy(words, arena_.Ptr(value), sizeof(words));
            alignas(8) char host[264] = {};
            socklen_t host_length = 16;
            if (timeout) {
                const timeval time{static_cast<std::int32_t>(words[0]), static_cast<std::int32_t>(words[1])};
                std::memcpy(host, &time, sizeof(time));
            } else if (filter) {
                sock_fprog program{};
                program.len = static_cast<unsigned short>(words[0]);
                program.filter = reinterpret_cast<sock_filter*>(arena_.Ptr(words[1]));
                std::memcpy(host, &program, sizeof(program));
            } else {
                std::memcpy(host, words, 4);
                std::memcpy(host + 8, arena_.Ptr(value + 4), size - 4);
                host_length = size + 4;
            }
            return ::setsockopt(fd, level, option, host, host_length) == 0 ? 0 : -errno;
        }
        return ::setsockopt(fd, level, option, arena_.Ptr(value), static_cast<socklen_t>(length)) == 0
                   ? 0
                   : -errno;
    }

    case kSysGetsockopt: {
        const int fd = static_cast<int>(args[0]);
        const int level = static_cast<int>(args[1]);
        const int option = static_cast<int>(args[2]);
        const std::uint32_t value = args[3];
        const std::uint32_t length_address = args[4];
        if (!arena_.IsMapped(length_address, sizeof(socklen_t))) {
            return -EFAULT;
        }
        socklen_t length = 0;
        std::memcpy(&length, arena_.Ptr(length_address), sizeof(length));
        if (level == SOL_SOCKET && (option == SO_RCVTIMEO || option == SO_SNDTIMEO)) {
            timeval time{};
            socklen_t time_length = sizeof(time);
            if (static_cast<std::int32_t>(length) < 0) {
                return -EINVAL;
            }
            if (::getsockopt(fd, level, option, &time, &time_length) != 0) {
                return -errno;
            }
            const std::int32_t guest[2] = {static_cast<std::int32_t>(time.tv_sec),
                                           static_cast<std::int32_t>(time.tv_usec)};
            length = std::min<socklen_t>(length, sizeof(guest));
            if (length != 0 && !arena_.IsMapped(value, length)) {
                return -EFAULT;
            }
            std::memcpy(arena_.Ptr(value), guest, length);
        } else if (::getsockopt(fd, level, option, arena_.Ptr(value), &length) != 0) {
            return -errno;
        }
        std::memcpy(arena_.Ptr(length_address), &length, sizeof(length));
        return 0;
    }

    case kSysSend:
    case kSysRecv: {
        iovec piece = HostPiece(arena_, args[1], args[2]);
        const int flags = static_cast<int>(args[3]);
        KernelPieces pieces(arena_, &piece, 1, number == kSysRecv);
        msghdr host{};
        host.msg_iov = pieces.Data();
        host.msg_iovlen = pieces.Count();
        const ssize_t result = pieces.Done(number == kSysSend ? ::sendmsg(static_cast<int>(args[0]), &host, flags)
                                                              : ::recvmsg(static_cast<int>(args[0]), &host, flags));
        return result < 0 ? -errno : ClampSize(result);
    }

    case kSysSendto:
    case kSysRecvfrom: {
        const int fd = static_cast<int>(args[0]);
        iovec piece = HostPiece(arena_, args[1], args[2]);
        const int flags = static_cast<int>(args[3]);
        const std::uint32_t address = args[4];
        sockaddr_storage peer{};
        msghdr host{};
        if (number == kSysSendto) {
            // A netlink request goes out unaddressed: the family is already in
            // the header, and the kernel routes it to itself. Treating the empty
            // address as a fault left getifaddrs() with no answer at all.
            socklen_t peer_length = address == 0 ? 0 : args[5];
            if (const std::int32_t error = LoadSockaddr(arena_, address, peer_length, &peer); error != 0) {
                return error;
            }
            if (address != 0 && OutOfReach(peer)) {
                return -ENETUNREACH;
            }
            RedirectSocketName(peer, peer_length);
            KernelPieces pieces(arena_, &piece, 1, false);
            host.msg_name = address == 0 ? nullptr : &peer;
            host.msg_namelen = peer_length;
            host.msg_iov = pieces.Data();
            host.msg_iovlen = pieces.Count();
            const ssize_t result = ::sendmsg(fd, &host, flags);
            return result < 0 ? -errno : ClampSize(result);
        }
        KernelPieces pieces(arena_, &piece, 1, true);
        host.msg_name = &peer;
        host.msg_namelen = sizeof(peer);
        host.msg_iov = pieces.Data();
        host.msg_iovlen = pieces.Count();
        const ssize_t result = pieces.Done(::recvmsg(fd, &host, flags));
        if (result < 0) {
            return -errno;
        }
        if (address != 0) {
            RestoreSocketName(peer, host.msg_namelen);
            if (const std::int32_t error = StoreSockaddr(arena_, peer, host.msg_namelen, address, args[5]); error != 0) {
                return error;
            }
        }
        return ClampSize(result);
    }


    case kSysSendmsg:
    case kSysRecvmsg: {
        const bool sending = number == kSysSendmsg;
        const int fd = static_cast<int>(args[0]);
        const std::uint32_t message_address = args[1];
        const int flags = static_cast<int>(args[2]);
        if (!arena_.IsMapped(message_address, sizeof(GuestMsghdr))) {
            return -EFAULT;
        }
        GuestMsghdr guest{};
        std::memcpy(&guest, arena_.Ptr(message_address), sizeof(guest));

        std::vector<iovec> iov;
        if (guest.iov_length > kMaxIoVecs) {
            return -EMSGSIZE;
        }
        if (const std::int32_t error = HostPieces(arena_, guest.iov, guest.iov_length, iov); error != 0) {
            return error;
        }
        // On a send the address is the peer; on a receive it is the buffer the
        // peer is copied into. The guest's copy is read only when sending, and
        // only its capacity matters when receiving.
        sockaddr_storage address{};
        socklen_t address_length = 0;
        if (guest.name != 0) {
            if (static_cast<std::int32_t>(guest.name_length) < 0) {
                return -EINVAL;
            }
            address_length =
                static_cast<socklen_t>(std::min<std::uint32_t>(guest.name_length, sizeof(address)));
            if (sending) {
                if (const std::int32_t error = LoadSockaddr(arena_, guest.name, address_length, &address); error != 0) {
                    return error;
                }
                if (OutOfReach(address)) {
                    return -ENETUNREACH;
                }
                RedirectSocketName(address, address_length);
            }
        }
        // A receive's buffer holds nothing yet: only its capacity matters, and
        // the host needs room for the same messages in its wider framing (a
        // 16-byte header, 8-byte alignment). Translating the guest's empty
        // buffer handed the host none, so the kernel dropped every SCM_RIGHTS
        // descriptor and set MSG_CTRUNC; Gecko's IPC passes handles that way.
        std::vector<char> control;
        if (sending) {
            if (const std::int32_t error = BuildHostControl(arena_, guest.control, guest.control_length, control);
                error != 0) {
                return error;
            }
        } else if (guest.control != 0 && guest.control_length != 0) {
            if (!arena_.IsMapped(guest.control, guest.control_length)) {
                return -EFAULT;
            }
            control.assign(kHostControl, 0);
        }

        msghdr host{};
        host.msg_name = guest.name != 0 ? &address : nullptr;
        host.msg_namelen = sending || guest.name == 0 ? address_length : sizeof(address);
        KernelPieces pieces(arena_, iov.data(), iov.size(), !sending);
        host.msg_iov = iov.empty() ? nullptr : pieces.Data();
        host.msg_iovlen = pieces.Count();
        host.msg_control = control.empty() ? nullptr : control.data();
        host.msg_controllen = control.size();
        host.msg_flags = 0;

        const ssize_t result = pieces.Done(sending ? ::sendmsg(fd, &host, flags) : ::recvmsg(fd, &host, flags));
        if (result < 0) {
            return -errno;
        }
        if (sending) {
            return static_cast<std::int32_t>(result);
        }

        std::uint32_t guest_flags = static_cast<std::uint32_t>(host.msg_flags);
        std::uint32_t written = 0;
        if (!control.empty()) {
            bool truncated = false;
            written = BuildGuestControl(arena_, host.msg_control, host.msg_controllen, guest.control,
                                        guest.control_length, &truncated, [this](int passed, bool delivered) {
                                            // One the guest's buffer cannot hold would stay open in
                                            // this process forever.
                                            if (delivered) {
                                                TrackGuestFd(passed);
                                            } else {
                                                ::close(passed);
                                            }
                                        });
            if (truncated) {
                guest_flags |= MSG_CTRUNC;
            }
        }
        std::memcpy(arena_.Ptr(message_address + offsetof(GuestMsghdr, control_length)), &written,
                    sizeof(written));
        if (guest.name != 0) {
            RestoreSocketName(address, host.msg_namelen);
            if (const std::int32_t error = StoreSockaddr(arena_, address, host.msg_namelen, guest.name,
                                                         message_address + offsetof(GuestMsghdr, name_length));
                error != 0) {
                return error;
            }
        }
        std::memcpy(arena_.Ptr(message_address + offsetof(GuestMsghdr, flags)), &guest_flags,
                    sizeof(guest_flags));
        return static_cast<std::int32_t>(result);
    }

    case kSysShutdown: {
        return ::shutdown(static_cast<int>(args[0]), static_cast<int>(args[1])) == 0 ? 0 : -errno;
    }

    case kSysSocketpair: {
        int pair[2] = {-1, -1};
        if (::socketpair(static_cast<int>(args[0]), static_cast<int>(args[1]),
                         static_cast<int>(args[2]), pair) != 0) {
            return -errno;
        }
        const std::uint32_t destination = args[3];
        if (!arena_.IsMapped(destination, sizeof(pair))) {
            ::close(pair[0]);
            ::close(pair[1]);
            return -EFAULT;
        }
        std::memcpy(arena_.Ptr(destination), pair, sizeof(pair));
        TrackGuestFd(pair[0]);
        TrackGuestFd(pair[1]);
        return 0;
    }

    case kSysTgkill:
    case kSysTkill:
    case kSysKill:
    case kSysRtSigqueueinfo:
    case kSysRtTgsigqueueinfo: {
        // The guest's tids are host tids -- clone() returns ::gettid() -- so a
        // thread-directed signal names a host thread directly, and a dead one
        // answers ESRCH. kill() of this process picks a thread the way the
        // kernel does (see guest_signal.cpp); kill() of another process is the
        // host's to answer. The queueinfo forms carry a siginfo the guest
        // built; the delivery builds its own (SI_TKILL / SI_USER).
        if (number == kSysTgkill || number == kSysRtTgsigqueueinfo) {
            return SendGuestThreadSignal(args[1], static_cast<int>(args[2]));
        }
        if (number == kSysTkill) {
            return SendGuestThreadSignal(args[0], static_cast<int>(args[1]));
        }
        const std::int32_t pid = static_cast<std::int32_t>(args[0]);
        const int signal = static_cast<int>(args[1]);
        if (pid > 0 && pid != ::getpid()) {
            return ::kill(pid, signal) == 0 ? 0 : -errno;
        }
        return SendGuestProcessSignal(signal);
    }

    case kSysEpollCreate:
    case kSysEpollCreate1: {
        const int fd = number == kSysEpollCreate1 ? ::epoll_create1(static_cast<int>(args[0]))
                                                  : ::epoll_create(static_cast<int>(args[0]));
        if (fd >= 0) {
            TrackGuestFd(fd);
            AdoptGuestEpoll(fd, CallingMachine(machine_));
        }
        return fd < 0 ? -errno : fd;
    }

    // 32-bit bionic's struct epoll_event is 16 bytes (events, then the 8-byte
    // data at offset 8); the 64-bit host packs it into 12. Both directions need
    // an explicit conversion or every event lands in the wrong field.
    case kSysEpollCtl: {
        const std::uint32_t address = args[3];
        GuestEpollEvent guest{};
        // A delete has no event: the kernel does not look at the pointer.
        if (static_cast<int>(args[1]) != EPOLL_CTL_DEL) {
            if (!arena_.IsMapped(address, sizeof(guest))) {
                return -EFAULT;
            }
            std::memcpy(&guest, arena_.Ptr(address), sizeof(guest));
        }
        epoll_event host{};
        host.events = guest.events;
        host.data.u64 = guest.data;
        return ::epoll_ctl(static_cast<int>(args[0]), static_cast<int>(args[1]),
                           static_cast<int>(args[2]), &host) == 0
                   ? 0
                   : -errno;
    }

    case kSysEpollWait:
    case kSysEpollPwait: {
        // The kernel takes any maxevents up to INT_MAX / sizeof(epoll_event)
        // and may always return fewer than asked, so a larger request is
        // served 4096 at a time instead of refused.
        const int asked = static_cast<int>(args[2]);
        const int max_events = std::min(asked, 4096);
        const std::uint32_t events = args[1];
        const int epoll_fd = static_cast<int>(args[0]);
        const int timeout = static_cast<int>(args[3]);
        if (max_events <= 0) {
            LogEpollWaitFailure(epoll_fd, asked, events, timeout, EINVAL);
            return -EINVAL;
        }
        if (!arena_.IsMapped(events, sizeof(GuestEpollEvent) * max_events)) {
            LogEpollWaitFailure(epoll_fd, asked, events, timeout, EFAULT);
            return -EFAULT;
        }
        std::vector<epoll_event> host_events(static_cast<std::size_t>(max_events));
        // epoll_pwait's mask is this thread's mask for the wait, as in ppoll.
        const bool masked = number == kSysEpollPwait && args[4] != 0;
        A32Machine& caller = CallingMachine(machine_);
        if (masked) {
            std::uint64_t mask = 0;
            const int mask_result = ReadWaitMask(arena_, args[4], args[5], &mask);
            if (mask_result < 0) {
                return mask_result;
            }
            if (!GuestBeginMaskedWait(caller, mask)) {
                return -EINTR;
            }
        }
        const int result = ::epoll_wait(epoll_fd, host_events.data(), max_events, timeout);
        const int error = errno;
        if (masked) {
            GuestEndMaskedWait(caller, result < 0 && error == EINTR);
        }
        if (result < 0) {
            if (error != EINTR) {
                LogEpollWaitFailure(epoll_fd, asked, events, timeout, error);
            }
            return -error;
        }
        for (int index = 0; index < result; ++index) {
            GuestEpollEvent guest{};
            guest.events = host_events[index].events;
            guest.data = host_events[index].data.u64;
            std::memcpy(arena_.Ptr(events + static_cast<std::uint32_t>(index) *
                                                sizeof(GuestEpollEvent)),
                        &guest, sizeof(guest));
        }
        return result;
    }

    case kSysEventfd2: {
        const int fd = ::eventfd(static_cast<unsigned int>(args[0]), static_cast<int>(args[1]));
        if (fd >= 0) {
            TrackGuestFd(fd);
        }
        return fd < 0 ? -errno : fd;
    }

    case kSysInotifyInit:
    case kSysInotifyInit1: {
        // IN_NONBLOCK and IN_CLOEXEC are O_NONBLOCK and O_CLOEXEC, which have
        // the same values on ARM and arm64.
        const int flags = number == kSysInotifyInit1 ? static_cast<int>(args[0]) : 0;
        const int fd = ::inotify_init1(flags);
        if (fd >= 0) {
            TrackGuestFd(fd);
        }
        return fd < 0 ? -errno : fd;
    }

    case kSysInotifyAddWatch: {
        std::string path;
        if (!ReadString(args[1], path)) {
            return -EFAULT;
        }
        const std::string host_path = MapPath(ResolveGuestPath(path));
        const int wd = ::inotify_add_watch(static_cast<int>(args[0]), host_path.c_str(), args[2]);
        return wd < 0 ? -errno : wd;
    }

    case kSysInotifyRmWatch:
        return ::inotify_rm_watch(static_cast<int>(args[0]), static_cast<int>(args[1])) == 0
                   ? 0
                   : -errno;

    // A JIT's dual mapping (one RW view, one RX view of the same pages) and
    // shared-memory IPC start here. The host memfd is the guest's descriptor;
    // MAP_SHARED of it maps the host pages (GuestMemory::MapSharedFile), so
    // both views see every write.
    case kSysMemfdCreate: {
        constexpr std::uint32_t kMfdCloexec = 0x1;
        constexpr std::uint32_t kMfdAllowSealing = 0x2;
        std::string name;
        if (!ReadString(args[0], name)) {
            return -EFAULT;
        }
        if (name.size() > 249 || (args[1] & ~(kMfdCloexec | kMfdAllowSealing)) != 0) {
            return -EINVAL;
        }
        const int fd = static_cast<int>(::syscall(__NR_memfd_create, name.c_str(),
                                                  static_cast<unsigned int>(args[1])));
        if (fd >= 0) {
            TrackGuestFd(fd);
        }
        return fd < 0 ? -errno : fd;
    }

    case kSysDup: {
        const int result = ::dup(static_cast<int>(args[0]));
        if (result >= 0) {
            TrackGuestFd(result);
        }
        return result < 0 ? -errno : result;
    }

    // Redirection into a descriptor the guest does not own would take a host
    // object's place: the platform answers EBADF for a bad target, and so does
    // the container, except for the standard streams every program may redirect.
    case kSysDup2:
    case kSysDup3: {
        const int source = static_cast<int>(args[0]);
        const int target = static_cast<int>(args[1]);
        const int flags = number == kSysDup3 ? static_cast<int>(args[2]) : 0;
        if ((flags & ~O_CLOEXEC) != 0 || (number == kSysDup3 && source == target)) {
            return -EINVAL;
        }
        if (target < 0) {
            return -EBADF;
        }
        if (source == target) {
            const bool own = target <= 2 || IsGuestFd(target);
            return own && ::fcntl(target, F_GETFD) >= 0 ? target : -EBADF;
        }
        if (target > 2 && !IsGuestFd(target)) {
            // A free number is the guest's to take. F_DUPFD never replaces, so
            // one the host holds, or opens this very moment, is left alone.
            const int taken = ::fcntl(source, flags != 0 ? F_DUPFD_CLOEXEC : F_DUPFD, target);
            if (taken == target) {
                TrackGuestFd(target);
                return target;
            }
            if (taken >= 0) {
                ::close(taken);
            }
            return taken < 0 && errno == EMFILE ? -EMFILE : -EBADF;
        }
        if (::dup3(source, target, flags) < 0) {
            // The target is still open, and still the guest's.
            return -errno;
        }
        MarkLogSocket(target, false);
        ReleaseGuestEpoll(target, CallingMachine(machine_), "replaced by dup2/dup3");
        TrackGuestFd(target);
        // Both calls answer the new descriptor, as the kernel does.
        return target;
    }

    case kSysPipe:
    case kSysPipe2: {
        int fds[2] = {-1, -1};
        if (::pipe2(fds, number == kSysPipe2 ? HostOpenFlags(args[1]) : 0) != 0) {
            return -errno;
        }
        if (!arena_.IsMapped(args[0], sizeof(fds))) {
            ::close(fds[0]);
            ::close(fds[1]);
            return -EFAULT;
        }
        TrackGuestFd(fds[0]);
        TrackGuestFd(fds[1]);
        std::memcpy(arena_.Ptr(args[0]), fds, sizeof(fds));
        return 0;
    }

    // File locks arrive as a pointer to the guest's `struct flock`, and the guest
    // layout is not the host's: 32-bit offsets (or a 64-bit struct at the 32-bit
    // ABI's alignment) against a 64-bit `off_t`, and the address means nothing in
    // the host address space. Handing that pointer to the host fcntl() locks
    // nothing and answers EFAULT, which is fatal for leveldb: DB::Open() locks
    // LOCK before it reads a single key, so a refused lock leaves every world's
    // database closed and the load waiting on it forever.
    case kSysFcntl:
    case kSysFcntl64: {
        const int fd = static_cast<int>(args[0]);
        const int command = static_cast<int>(args[1]);
        const std::uint32_t pointer = args[2];
        // The guest kernel's numbers: F_GETLK/F_SETLK/F_SETLKW are 5/6/7 with
        // 32-bit offsets, and the arm `*64` variants are 12/13/14 with 64-bit
        // offsets. bionic on a 32-bit ABI upgrades leveldb's F_SETLK to F_SETLK64,
        // so both shapes have to be understood.
        // A lock of the open file (F_OFD_GETLK/SETLK/SETLKW, 36/37/38) always
        // comes in the 64-bit shape.
        const bool open_file = command >= 36 && command <= 38;
        const bool wide = (command >= 12 && command <= 14) || open_file;
        const bool locking = (command >= 5 && command <= 7) || wide;
        if (locking) {
            const std::uint32_t size = wide ? 32 : 16;
            if (pointer == 0 || !arena_.IsMapped(pointer, size)) {
                return -EFAULT;
            }
            auto* bytes = reinterpret_cast<std::uint8_t*>(arena_.Ptr(pointer));
            struct flock lock {};
            std::int16_t type = 0;
            std::int16_t whence = 0;
            std::memcpy(&type, bytes + 0, sizeof(type));
            std::memcpy(&whence, bytes + 2, sizeof(whence));
            lock.l_type = type;
            lock.l_whence = whence;
            std::int32_t pid = 0;
            if (wide) {
                std::int64_t start = 0;
                std::int64_t length = 0;
                std::memcpy(&start, bytes + 8, sizeof(start));
                std::memcpy(&length, bytes + 16, sizeof(length));
                std::memcpy(&pid, bytes + 24, sizeof(pid));
                lock.l_start = start;
                lock.l_len = length;
            } else {
                std::int32_t start = 0;
                std::int32_t length = 0;
                std::memcpy(&start, bytes + 4, sizeof(start));
                std::memcpy(&length, bytes + 8, sizeof(length));
                std::memcpy(&pid, bytes + 12, sizeof(pid));
                lock.l_start = start;
                lock.l_len = length;
            }
            lock.l_pid = pid;
            const int request = open_file ? command
                                : command == 5 || command == 12
                                    ? F_GETLK
                                    : (command == 7 || command == 14 ? F_SETLKW : F_SETLK);
            if (::fcntl(fd, request, &lock) < 0) {
                return -errno;
            }
            if (request == F_GETLK || request == F_OFD_GETLK) {
                if (!wide && (lock.l_start > INT32_MAX || lock.l_len > INT32_MAX)) {
                    return -EOVERFLOW;
                }
                // The kernel answers with the lock that blocks the request, or
                // F_UNLCK; the guest reads it back through the same structure.
                const std::int16_t answer_type = lock.l_type;
                const std::int16_t answer_whence = lock.l_whence;
                std::memcpy(bytes + 0, &answer_type, sizeof(answer_type));
                std::memcpy(bytes + 2, &answer_whence, sizeof(answer_whence));
                if (wide) {
                    const std::int64_t start = lock.l_start;
                    const std::int64_t length = lock.l_len;
                    const std::int32_t owner = lock.l_pid;
                    std::memcpy(bytes + 8, &start, sizeof(start));
                    std::memcpy(bytes + 16, &length, sizeof(length));
                    std::memcpy(bytes + 24, &owner, sizeof(owner));
                } else {
                    const std::int32_t start = static_cast<std::int32_t>(lock.l_start);
                    const std::int32_t length = static_cast<std::int32_t>(lock.l_len);
                    const std::int32_t owner = lock.l_pid;
                    std::memcpy(bytes + 4, &start, sizeof(start));
                    std::memcpy(bytes + 8, &length, sizeof(length));
                    std::memcpy(bytes + 12, &owner, sizeof(owner));
                }
            }
            return 0;
        }
        const int result = ::fcntl(
            fd, command, command == F_SETFL ? HostOpenFlags(pointer) : static_cast<int>(pointer));
        if (result < 0) {
            return -errno;
        }
        if (command == F_GETFL) {
            return GuestOpenFlags(result);
        }
        // A duplicated descriptor is a new guest descriptor, and one the guest
        // never learns about cannot be closed.
        if (command == F_DUPFD || command == F_DUPFD_CLOEXEC) {
            TrackGuestFd(result);
        }
        return result;
    }

    case kSysIoctl: {
        const int fd = static_cast<int>(args[0]);
        const std::uint32_t request = args[1];
        const std::uint32_t argument = args[2];
        // What a socket asks its driver: how many bytes are waiting, whether it
        // is non-blocking, and the addresses of the interfaces it can broadcast
        // on. A LAN game asks all three before it opens its world to other
        // players, and the guest's struct ifreq is 32 bytes where the host's is
        // 40 -- the name comes first and the union starts at 16 on both.
        constexpr std::uint32_t kFionread = 0x541B;
        constexpr std::uint32_t kFionbio = 0x5421;
        constexpr std::uint32_t kFionclex = 0x5450;
        constexpr std::uint32_t kFioclex = 0x5451;
        constexpr std::uint32_t kSiocgifaddr = 0x8915;
        constexpr std::uint32_t kSiocgifbrdaddr = 0x8919;
        constexpr std::uint32_t kSiocgifnetmask = 0x891B;
        constexpr std::uint32_t kSiocgifmtu = 0x8921;
        constexpr std::uint32_t kSiocgifhwaddr = 0x8927;
        constexpr std::uint32_t kSiocgifindex = 0x8933;
        constexpr std::uint32_t kSiocgiflags = 0x8913;
        constexpr std::uint32_t kGuestIfreqSize = 32;
        // bionic's arc4random falls back to /dev/urandom and trusts it only if
        // RNDGETENTCNT answers; when it does not, arc4random raises SIGKILL.
        constexpr std::uint32_t kRndgetentcnt = 0x80045200;
        if (((request >> 8) & 0xffu) == kAshmemIoctlType && IsAshmemFd(fd)) {
            return AshmemIoctl(arena_, fd, request, argument);
        }
        switch (request) {
        case kFionread:
        case kFionbio: {
            if (!arena_.IsMapped(argument, sizeof(int))) {
                return -EFAULT;
            }
            int value = 0;
            std::memcpy(&value, arena_.Ptr(argument), sizeof(value));
            if (::ioctl(fd, static_cast<unsigned long>(request), &value) != 0) {
                return -errno;
            }
            std::memcpy(arena_.Ptr(argument), &value, sizeof(value));
            return 0;
        }
        case kRndgetentcnt: {
            if (!arena_.IsMapped(argument, sizeof(int))) {
                return -EFAULT;
            }
            int value = 0;
            if (::ioctl(fd, static_cast<unsigned long>(request), &value) != 0) {
                // The app sandbox may refuse the ioctl. On the random devices
                // (1:8, 1:9) a kernel since 5.18 answers 256 once the pool is
                // initialised, which it is long before an app starts.
                const int code = errno;
                struct stat device {};
                if (::fstat(fd, &device) != 0 || !S_ISCHR(device.st_mode) ||
                    major(device.st_rdev) != 1 ||
                    (minor(device.st_rdev) != 8 && minor(device.st_rdev) != 9)) {
                    return -code;
                }
                value = 256;
            }
            std::memcpy(arena_.Ptr(argument), &value, sizeof(value));
            return 0;
        }
        case kSiocgifaddr:
        case kSiocgifbrdaddr:
        case kSiocgifnetmask:
        case kSiocgifmtu:
        case kSiocgifhwaddr:
        case kSiocgifindex:
        case kSiocgiflags: {
            if (!arena_.IsMapped(argument, kGuestIfreqSize)) {
                return -EFAULT;
            }
            ifreq host{};
            std::memcpy(&host, arena_.Ptr(argument), kGuestIfreqSize);
            host.ifr_name[IFNAMSIZ - 1] = '\0';
            if (::ioctl(fd, static_cast<unsigned long>(request), &host) != 0) {
                return -errno;
            }
            std::memcpy(arena_.Ptr(argument + IFNAMSIZ),
                        reinterpret_cast<const char*>(&host) + IFNAMSIZ, 16);
            return 0;
        }
        case kFioclex:
        case kFionclex:
            return ::ioctl(fd, static_cast<unsigned long>(request)) == 0 ? 0 : -errno;
        default:
            return ::fcntl(fd, F_GETFD) < 0 ? -EBADF : -ENOTTY;
        }
    }

    case kSysFtruncate: {
        return ::ftruncate(static_cast<int>(args[0]), static_cast<std::int32_t>(args[1])) == 0
                   ? 0
                   : -errno;
    }

    case kSysGetrandom: {
        const std::uint32_t buffer = args[0];
        const std::uint32_t length = std::min<std::uint32_t>(args[1], INT32_MAX);
        if (length != 0 && !arena_.IsMapped(buffer, length)) {
            return -EFAULT;
        }
        std::size_t start = 0;
        std::size_t tracked = 0;
        std::vector<std::byte> bytes;
        void* target = arena_.Ptr(buffer);
        if (shadow_pages::FindTracked(target, length, &start, &tracked)) {
            bytes.resize(length);
            target = bytes.data();
        }
        const ssize_t result = ::getrandom(target, length, args[2]);
        if (result > 0 && !bytes.empty()) {
            std::memcpy(arena_.Ptr(buffer), bytes.data(), static_cast<std::size_t>(result));
        }
        return result < 0 ? -errno : ClampSize(result);
    }

    // close_range closes the guest's own descriptors in the range, each the way
    // close() does. CLOSE_RANGE_UNSHARE needs a descriptor table of the
    // caller's own, which threads of one container do not have: refused, and
    // callers then close one by one.
    case kSysCloseRange: {
        constexpr std::uint32_t kCloexec = 4;  // CLOSE_RANGE_CLOEXEC
        const std::uint32_t first = args[0];
        const std::uint32_t last = args[1];
        const std::uint32_t flags = args[2];
        if (first > last || (flags & ~kCloexec) != 0) {
            return -EINVAL;  // includes CLOSE_RANGE_UNSHARE (2)
        }
        std::vector<int> owned;
        {
            const std::lock_guard lock(fds_mutex_);
            for (int fd : guest_fds_) {
                if (static_cast<std::uint32_t>(fd) >= first &&
                    static_cast<std::uint32_t>(fd) <= last) {
                    owned.push_back(fd);
                }
            }
        }
        for (int fd : owned) {
            if ((flags & kCloexec) != 0) {
                ::fcntl(fd, F_SETFD, ::fcntl(fd, F_GETFD) | FD_CLOEXEC);
            } else {
                const std::uint32_t close_args[6] = {static_cast<std::uint32_t>(fd), 0, 0, 0, 0, 0};
                Dispatch(kSysClose, close_args);
            }
        }
        return 0;
    }

    // copy_file_range on the guest's descriptors (one host descriptor space);
    // the optional 64-bit offsets are read from and written back to the guest.
    case kSysCopyFileRange: {
        loff_t offsets[2] = {0, 0};
        loff_t* pointers[2] = {nullptr, nullptr};
        const std::uint32_t guest_offsets[2] = {args[1], args[3]};
        for (int i = 0; i < 2; ++i) {
            if (guest_offsets[i] == 0) {
                continue;
            }
            if (!arena_.IsMapped(guest_offsets[i], sizeof(loff_t))) {
                return -EFAULT;
            }
            std::memcpy(&offsets[i], arena_.Ptr(guest_offsets[i]), sizeof(loff_t));
            pointers[i] = &offsets[i];
        }
        const long result =
            ::syscall(__NR_copy_file_range, static_cast<int>(args[0]), pointers[0],
                      static_cast<int>(args[2]), pointers[1], static_cast<size_t>(args[4]),
                      static_cast<unsigned>(args[5]));
        if (result < 0) {
            return -errno;
        }
        for (int i = 0; i < 2; ++i) {
            if (pointers[i] != nullptr) {
                std::memcpy(arena_.Ptr(guest_offsets[i]), &offsets[i], sizeof(loff_t));
            }
        }
        return ClampSize(result);
    }

    case kSysMadvise:
        // MADV_DONTNEED is not advice here: an allocator that is told the pages
        // now read as zero stops clearing them itself, and jemalloc's calloc()
        // then hands out whatever the pages held. The purge has to actually
        // purge; every other advice is only advice.
        return memory_.Advise(args[0], args[1], static_cast<int>(args[2]));

    case kSysMsync:
        // SQLite's WAL index and MMKV write through a shared file mapping and
        // msync it; the pages are the host file's own, so the host's msync is
        // the write-back. Without this case every msync failed with ENOSYS.
        return memory_.Sync(args[0], args[1], static_cast<int>(args[2]));

    case kSysGetpriority: {
        // The raw call: 20 - nice, which bionic's wrapper turns back into nice.
        const long result = ::syscall(__NR_getpriority, static_cast<int>(args[0]),
                                      static_cast<int>(args[1]));
        return result < 0 ? -errno : static_cast<std::int32_t>(result);
    }
    case kSysSetpriority:
        // Guest threads are host threads, so a tid names the same thread; a
        // priority the app may not take is refused here as on a device.
        return ::setpriority(static_cast<int>(args[0]), static_cast<id_t>(args[1]),
                             static_cast<int>(args[2])) != 0
                   ? -errno
                   : 0;

    case kSysMincore: {
        // Gecko asks this to learn whether a page is mapped at all. Every page
        // of a guest mapping counts as resident; a hole in the range is ENOMEM,
        // as on Linux.
        constexpr std::uint32_t kPage = 4096;
        const std::uint32_t address = args[0];
        const std::uint32_t length = args[1];
        if ((address & (kPage - 1)) != 0) {
            return -EINVAL;
        }
        const std::uint64_t pages = (static_cast<std::uint64_t>(length) + kPage - 1) / kPage;
        if (pages != 0 && !arena_.IsMapped(args[2], static_cast<std::uint32_t>(pages))) {
            return -EFAULT;
        }
        for (std::uint64_t page = 0; page < pages; ++page) {
            if (!arena_.IsMapped(static_cast<std::uint32_t>(address + page * kPage), 1)) {
                return -ENOMEM;
            }
        }
        if (pages != 0) {
            std::memset(arena_.Ptr(args[2]), 1, static_cast<std::size_t>(pages));
        }
        return 0;
    }

    case kSysProcessVmReadv: {
        // Only this process: Unity's crash reporter reads its own stack and
        // heap through it, and with ENOSYS it falls back to a memcpy from
        // address zero. The host's own call copies, so a range that is not
        // mapped, on either side, ends the copy where the kernel ends it.
        // Another process's addresses are not this arena's: no such process.
        const std::int32_t pid = static_cast<std::int32_t>(args[0]);
        const std::int32_t fake = guest_ptrace::CurrentPid();
        const bool self = pid == static_cast<std::int32_t>(::getpid()) || (fake != 0 && pid == fake);
        std::vector<iovec> local;
        std::vector<iovec> remote;
        std::int32_t error = args[5] != 0 ? -EINVAL : HostPieces(arena_, args[1], args[2], local);
        if (error == 0) {
            error = HostPieces(arena_, args[3], args[4], remote);
        }
        if (error != 0) {
            return error;
        }
        KernelPieces to(arena_, local.data(), local.size(), true);
        KernelPieces from(arena_, remote.data(), remote.size(), false);
        const long result = to.Done(::syscall(__NR_process_vm_readv, self ? ::getpid() : INT_MAX, to.Data(),
                                              to.Count(), from.Data(), from.Count(), 0ul));
        return result < 0 ? -errno : ClampSize(result);
    }

    case kSysClockNanosleep: {
        const int clock = static_cast<int>(args[0]);
        const int flags = static_cast<int>(args[1]);
        const std::uint32_t request = args[2];
        const std::uint32_t remain = args[3];
        if (!arena_.IsMapped(request, sizeof(GuestTimespec))) {
            return -EFAULT;
        }
        GuestTimespec guest{};
        std::memcpy(&guest, arena_.Ptr(request), sizeof(guest));
        const struct timespec host = ToHostTimespec(guest);
        struct timespec left{};
        const int result = ::clock_nanosleep(static_cast<clockid_t>(clock), flags, &host, &left);
        // The time left is written only for a relative sleep a signal cut short.
        if (result == EINTR && (flags & TIMER_ABSTIME) == 0 && remain != 0 &&
            arena_.IsMapped(remain, sizeof(GuestTimespec))) {
            const GuestTimespec out = FromHostTimespec(left);
            std::memcpy(arena_.Ptr(remain), &out, sizeof(out));
        }
        // clock_nanosleep answers with the error itself, not -1/errno.
        return -result;
    }

    case kSysPoll: {
        const std::uint32_t fds = args[0];
        const std::uint32_t count = args[1];
        const int timeout = static_cast<int>(args[2]);
        if (count != 0 && !arena_.IsMapped(fds, count * sizeof(struct pollfd))) {
            return -EFAULT;
        }
        const int result = ::poll(reinterpret_cast<struct pollfd*>(arena_.Ptr(fds)), count, timeout);
        return result < 0 ? -errno : result;
    }

    case kSysPpoll: {
        const std::uint32_t fds = args[0];
        const std::uint32_t count = args[1];
        const std::uint32_t timeout = args[2];
        if (count != 0 && !arena_.IsMapped(fds, count * sizeof(struct pollfd))) {
            return -EFAULT;
        }
        struct timespec host_timeout{};
        struct timespec* host_timeout_pointer = nullptr;
        if (timeout != 0) {
            if (!arena_.IsMapped(timeout, sizeof(GuestTimespec))) {
                return -EFAULT;
            }
            GuestTimespec guest{};
            std::memcpy(&guest, arena_.Ptr(timeout), sizeof(guest));
            host_timeout = ToHostTimespec(guest);
            host_timeout_pointer = &host_timeout;
        }
        // The guest's mask is this thread's mask for the wait (see
        // GuestBeginMaskedWait); the host wait itself runs with the host's, and
        // a guest signal it lets through wakes it with EINTR. The host kernel
        // writes the time left into the timeout, which the guest's kernel does
        // as well.
        std::uint64_t mask = 0;
        const int mask_result = ReadWaitMask(arena_, args[3], args[4], &mask);
        if (mask_result < 0) {
            return mask_result;
        }
        A32Machine& caller = CallingMachine(machine_);
        if (args[3] != 0 && !GuestBeginMaskedWait(caller, mask)) {
            return -EINTR;
        }
        const long result = ::syscall(__NR_ppoll, arena_.Ptr(fds), count, host_timeout_pointer,
                                      nullptr, 0);
        const int error = errno;
        if (args[3] != 0) {
            GuestEndMaskedWait(caller, result < 0 && error == EINTR);
        }
        if (host_timeout_pointer != nullptr && (result >= 0 || error == EINTR)) {
            const GuestTimespec left = FromHostTimespec(host_timeout);
            std::memcpy(arena_.Ptr(timeout), &left, sizeof(left));
        }
        return result < 0 ? -error : static_cast<std::int32_t>(result);
    }

    case kSysSelect: {
        // _newselect: the timeout is a 32-bit timeval, and Linux writes the
        // time left into it. Linux normalises microseconds of a second or more
        // into seconds; only a negative field is invalid.
        const std::uint32_t sets[3] = {args[1], args[2], args[3]};
        const std::uint32_t timeout = args[4];
        struct timespec host_timeout{};
        struct timespec* host_timeout_pointer = nullptr;
        if (timeout != 0) {
            if (!arena_.IsMapped(timeout, sizeof(GuestTimeval))) {
                return -EFAULT;
            }
            GuestTimeval guest{};
            std::memcpy(&guest, arena_.Ptr(timeout), sizeof(guest));
            if (guest.seconds < 0 || guest.microseconds < 0) {
                return -EINVAL;
            }
            host_timeout.tv_sec = static_cast<time_t>(guest.seconds) + guest.microseconds / 1000000;
            host_timeout.tv_nsec = static_cast<long>(guest.microseconds % 1000000) * 1000;
            host_timeout_pointer = &host_timeout;
        }
        const int result =
            GuestSelect(arena_, static_cast<int>(args[0]), sets, host_timeout_pointer);
        if (host_timeout_pointer != nullptr && (result >= 0 || result == -EINTR)) {
            const GuestTimeval left{static_cast<std::int32_t>(host_timeout.tv_sec),
                                    static_cast<std::int32_t>(host_timeout.tv_nsec / 1000)};
            std::memcpy(arena_.Ptr(timeout), &left, sizeof(left));
        }
        return result;
    }

    case kSysPselect6: {
        // The sixth argument points at {sigset pointer, sigset size}; the mask
        // is applied for the wait as in ppoll.
        const std::uint32_t sets[3] = {args[1], args[2], args[3]};
        const std::uint32_t timeout = args[4];
        struct timespec host_timeout{};
        struct timespec* host_timeout_pointer = nullptr;
        if (timeout != 0) {
            if (!arena_.IsMapped(timeout, sizeof(GuestTimespec))) {
                return -EFAULT;
            }
            GuestTimespec guest{};
            std::memcpy(&guest, arena_.Ptr(timeout), sizeof(guest));
            host_timeout = ToHostTimespec(guest);
            host_timeout_pointer = &host_timeout;
        }
        std::uint32_t mask_pointer = 0;
        std::uint32_t mask_size = 0;
        if (args[5] != 0) {
            if (!arena_.IsMapped(args[5], 8)) {
                return -EFAULT;
            }
            std::memcpy(&mask_pointer, arena_.Ptr(args[5]), 4);
            std::memcpy(&mask_size, arena_.Ptr(args[5] + 4), 4);
        }
        std::uint64_t mask = 0;
        const int mask_result = ReadWaitMask(arena_, mask_pointer, mask_size, &mask);
        if (mask_result < 0) {
            return mask_result;
        }
        A32Machine& caller = CallingMachine(machine_);
        if (mask_pointer != 0 && !GuestBeginMaskedWait(caller, mask)) {
            return -EINTR;
        }
        const int result =
            GuestSelect(arena_, static_cast<int>(args[0]), sets, host_timeout_pointer);
        if (mask_pointer != 0) {
            GuestEndMaskedWait(caller, result == -EINTR);
        }
        if (host_timeout_pointer != nullptr && (result >= 0 || result == -EINTR)) {
            const GuestTimespec left = FromHostTimespec(host_timeout);
            std::memcpy(arena_.Ptr(timeout), &left, sizeof(left));
        }
        return result;
    }

    case kSysGetrusage: {
        const int who = static_cast<int>(args[0]);
        const std::uint32_t buffer = args[1];
        if (!arena_.IsMapped(buffer, sizeof(GuestRusage))) {
            return -EFAULT;
        }
        struct rusage host{};
        if (::getrusage(who, &host) != 0) {
            return -errno;
        }
        auto narrow = [](long value) {
            return static_cast<std::int32_t>(std::clamp<long>(value, INT32_MIN, INT32_MAX));
        };
        GuestRusage guest{};
        guest.utime = {static_cast<std::int32_t>(host.ru_utime.tv_sec),
                       static_cast<std::int32_t>(host.ru_utime.tv_usec)};
        guest.stime = {static_cast<std::int32_t>(host.ru_stime.tv_sec),
                       static_cast<std::int32_t>(host.ru_stime.tv_usec)};
        guest.maxrss = narrow(host.ru_maxrss);
        guest.ixrss = narrow(host.ru_ixrss);
        guest.idrss = narrow(host.ru_idrss);
        guest.isrss = narrow(host.ru_isrss);
        guest.minflt = narrow(host.ru_minflt);
        guest.majflt = narrow(host.ru_majflt);
        guest.nswap = narrow(host.ru_nswap);
        guest.inblock = narrow(host.ru_inblock);
        guest.oublock = narrow(host.ru_oublock);
        guest.msgsnd = narrow(host.ru_msgsnd);
        guest.msgrcv = narrow(host.ru_msgrcv);
        guest.nsignals = narrow(host.ru_nsignals);
        guest.nvcsw = narrow(host.ru_nvcsw);
        guest.nivcsw = narrow(host.ru_nivcsw);
        std::memcpy(arena_.Ptr(buffer), &guest, sizeof(guest));
        return 0;
    }

    case kSysSysinfo: {
        const std::uint32_t buffer = args[0];
        if (!arena_.IsMapped(buffer, sizeof(GuestSysinfo))) {
            return -EFAULT;
        }
        struct sysinfo host{};
        if (::sysinfo(&host) != 0) {
            return -errno;
        }
        auto narrow = [](unsigned long value) {
            return static_cast<std::uint32_t>(std::min<unsigned long>(value, UINT32_MAX));
        };
        GuestSysinfo guest{};
        guest.uptime = static_cast<std::int32_t>(
            std::clamp<long>(static_cast<long>(host.uptime), INT32_MIN, INT32_MAX));
        for (int index = 0; index < 3; ++index) {
            guest.loads[index] = narrow(host.loads[index]);
        }
        guest.totalram = narrow(host.totalram);
        guest.freeram = narrow(host.freeram);
        guest.sharedram = narrow(host.sharedram);
        guest.bufferram = narrow(host.bufferram);
        guest.totalswap = narrow(host.totalswap);
        guest.freeswap = narrow(host.freeswap);
        guest.procs = static_cast<std::uint16_t>(std::min<unsigned long>(host.procs, 0xffffu));
        guest.totalhigh = narrow(host.totalhigh);
        guest.freehigh = narrow(host.freehigh);
        guest.mem_unit = host.mem_unit;
        std::memcpy(arena_.Ptr(buffer), &guest, sizeof(guest));
        return 0;
    }

    case kSysSchedGetparam: {
        // bionic's pthread_getschedparam hands this answer on unchecked: left
        // unwritten, the thread's priority was whatever its stack held.
        const std::int32_t priority = 0;
        if (!arena_.IsMapped(args[1], sizeof(priority))) {
            return args[1] == 0 ? -EINVAL : -EFAULT;
        }
        std::memcpy(arena_.Ptr(args[1]), &priority, sizeof(priority));
        return 0;
    }
    case kSysSchedSetparam:
    case kSysSchedSetscheduler:
    case kSysSchedGetPriorityMax:
    case kSysSchedGetPriorityMin:
        // The container does not let guest code change its own scheduling: it
        // shares the host's threads. Answering SCHED_OTHER with a zero-priority
        // range tells audio and render threads the truth instead of a number
        // they would try to raise to.
        return 0;

    case kSysGetdents64: {
        const int fd = static_cast<int>(args[0]);
        const std::uint32_t buffer = args[1];
        const std::uint32_t requested = std::min<std::uint32_t>(args[2], 1u << 20);
        // Entries are packed until the buffer is full, so a listing that ends
        // before the unmapped tail is a complete answer -- unlike write(), where
        // the whole range is read from the guest.
        const std::uint32_t length = MappedPrefix(arena_, buffer, requested);
        if (length == 0) {
            return requested == 0 ? 0 : -EFAULT;
        }
        {
            const std::lock_guard lock(g_task_dirs_mutex);
            const auto directory = g_task_dirs.find(fd);
            if (directory != g_task_dirs.end()) {
                return ListTaskDirectory(directory->second,
                                         reinterpret_cast<std::uint8_t*>(arena_.Ptr(buffer)),
                                         length);
            }
        }
        // linux_dirent64 is ABI-identical on 32-bit and 64-bit Linux, and the
        // descriptor is the host's own, so the call passes straight through.
        const long result = ListHostDirectory(fd, arena_.Ptr(buffer), length);
        if (result < 0) {
            return -errno;
        }
        if (length != requested && static_cast<std::uint32_t>(result) == length) {
            return -EFAULT;
        }
        return ClampSize(result);
    }

    // The old getdents: struct linux_dirent with 32-bit d_ino and d_off, the
    // name at offset 10 and d_type in the record's last byte. Breakpad's
    // DirectoryReader (LSS sys_getdents) lists /proc/<pid>/task with it; when
    // it was missing the dumper found no threads and wrote no dump. The
    // entries come from getdents64 (the task listing or the host directory)
    // and are repacked; a repacked record is never longer than its source, so
    // what the host returned for `length` bytes always fits. The cookies are
    // cut to 32 bits: the descriptor's own position is what the next call
    // continues from.
    case kSysGetdents: {
        const int fd = static_cast<int>(args[0]);
        const std::uint32_t buffer = args[1];
        const std::uint32_t requested = std::min<std::uint32_t>(args[2], 1u << 20);
        const std::uint32_t length = MappedPrefix(arena_, buffer, requested);
        if (length == 0) {
            return requested == 0 ? 0 : -EFAULT;
        }
        std::vector<std::uint8_t> wide(length);
        long filled = -1;
        {
            const std::lock_guard lock(g_task_dirs_mutex);
            const auto directory = g_task_dirs.find(fd);
            if (directory != g_task_dirs.end()) {
                filled = ListTaskDirectory(directory->second, wide.data(), length);
                if (filled < 0) {
                    return static_cast<std::int32_t>(filled);
                }
            }
        }
        if (filled < 0) {
            filled = ListHostDirectory(fd, wide.data(), length);
            if (filled < 0) {
                return -errno;
            }
        }
        auto* out = reinterpret_cast<std::uint8_t*>(arena_.Ptr(buffer));
        std::size_t used = 0;
        for (std::size_t at = 0; at + 19 < static_cast<std::size_t>(filled);) {
            std::uint64_t inode = 0;
            std::int64_t offset = 0;
            std::uint16_t wide_length = 0;
            std::memcpy(&inode, &wide[at], 8);
            std::memcpy(&offset, &wide[at + 8], 8);
            std::memcpy(&wide_length, &wide[at + 16], 2);
            if (wide_length == 0 || at + wide_length > static_cast<std::size_t>(filled)) {
                break;
            }
            const std::uint8_t type = wide[at + 18];
            const char* name = reinterpret_cast<const char*>(&wide[at + 19]);
            const std::size_t name_length = ::strnlen(name, wide_length - 19u);
            const std::size_t record = (10 + name_length + 2 + 3) & ~std::size_t{3};
            std::uint8_t* entry = out + used;
            std::memset(entry, 0, record);
            const std::uint32_t inode32 = static_cast<std::uint32_t>(inode);
            const std::uint32_t offset32 = static_cast<std::uint32_t>(offset);
            const std::uint16_t record16 = static_cast<std::uint16_t>(record);
            std::memcpy(entry, &inode32, 4);
            std::memcpy(entry + 4, &offset32, 4);
            std::memcpy(entry + 8, &record16, 2);
            std::memcpy(entry + 10, name, name_length);
            entry[record - 1] = type;
            used += record;
            at += wide_length;
        }
        return static_cast<std::int32_t>(used);
    }

    case kSysStatfs64:
    case kSysFstatfs64: {
        const bool from_fd = number == kSysFstatfs64;
        // The size of the caller's structure comes before its address: bionic's
        // 88 bytes, or the 84 without the padding at the end.
        const std::uint32_t size = args[1];
        const std::uint32_t buffer = args[2];
        if (size != 84 && size != sizeof(GuestStatfs)) {
            return -EINVAL;
        }
        if (!arena_.IsMapped(buffer, size)) {
            return -EFAULT;
        }
        struct statvfs host{};
        if (from_fd) {
            if (::fstatvfs(static_cast<int>(args[0]), &host) != 0) {
                return -errno;
            }
        } else {
            std::string path;
            if (!ReadString(args[0], path)) {
                return -EFAULT;
            }
            if (::statvfs(MapPath(ResolveGuestPath(path)).c_str(), &host) != 0) {
                return -errno;
            }
        }
        GuestStatfs guest{};
        // TMPFS_MAGIC: what the container actually presents to the guest.
        guest.type = 0x01021994u;
        guest.block_size = static_cast<std::uint32_t>(host.f_bsize);
        guest.blocks = host.f_blocks;
        guest.blocks_free = host.f_bfree;
        guest.blocks_available = host.f_bavail;
        guest.files = host.f_files;
        guest.files_free = host.f_ffree;
        guest.name_length = static_cast<std::uint32_t>(host.f_namemax);
        guest.fragment_size = static_cast<std::uint32_t>(host.f_frsize);
        std::memcpy(arena_.Ptr(buffer), &guest, size);
        return 0;
    }

    case kSysSetitimer:
    case kSysGetitimer: {
        const int which = static_cast<int>(args[0]);
        GuestItimerval value{};
        GuestItimerval old{};
        int result = 0;
        if (number == kSysGetitimer) {
            if (!arena_.IsMapped(args[1], sizeof(value))) {
                return -EFAULT;
            }
            result = GuestGetitimer(which, &value);
            if (result == 0) {
                std::memcpy(arena_.Ptr(args[1]), &value, sizeof(value));
            }
            return result;
        }
        if (args[1] != 0) {
            if (!arena_.IsMapped(args[1], sizeof(value))) {
                return -EFAULT;
            }
            std::memcpy(&value, arena_.Ptr(args[1]), sizeof(value));
        }
        result = GuestSetitimer(which, args[1] != 0 ? &value : nullptr, &old);
        if (result == 0 && args[2] != 0) {
            // The timer is set by now, as with the kernel's own EFAULT.
            if (!arena_.IsMapped(args[2], sizeof(old))) {
                return -EFAULT;
            }
            std::memcpy(arena_.Ptr(args[2]), &old, sizeof(old));
        }
        return result;
    }

    case kSysTimerfdCreate: {
        const int fd = ::timerfd_create(static_cast<int>(args[0]), static_cast<int>(args[1]));
        if (fd < 0) {
            return -errno;
        }
        TrackGuestFd(fd);
        return fd;
    }

    case kSysTimerfdSettime: {
        const int fd = static_cast<int>(args[0]);
        const int flags = static_cast<int>(args[1]);
        const std::uint32_t new_value = args[2];
        const std::uint32_t old_value = args[3];
        if (!arena_.IsMapped(new_value, sizeof(GuestItimerspec))) {
            return -EFAULT;
        }
        GuestItimerspec guest{};
        std::memcpy(&guest, arena_.Ptr(new_value), sizeof(guest));
        struct itimerspec host{};
        host.it_interval = ToHostTimespec(guest.interval);
        host.it_value = ToHostTimespec(guest.value);
        struct itimerspec previous{};
        if (::timerfd_settime(fd, flags, &host, &previous) != 0) {
            return -errno;
        }
        if (old_value != 0) {
            if (!arena_.IsMapped(old_value, sizeof(GuestItimerspec))) {
                return -EFAULT;
            }
            const GuestItimerspec out{FromHostTimespec(previous.it_interval),
                                      FromHostTimespec(previous.it_value)};
            std::memcpy(arena_.Ptr(old_value), &out, sizeof(out));
        }
        return 0;
    }

    case kSysTimerfdGettime: {
        const int fd = static_cast<int>(args[0]);
        const std::uint32_t buffer = args[1];
        if (!arena_.IsMapped(buffer, sizeof(GuestItimerspec))) {
            return -EFAULT;
        }
        struct itimerspec host{};
        if (::timerfd_gettime(fd, &host) != 0) {
            return -errno;
        }
        const GuestItimerspec guest{FromHostTimespec(host.it_interval),
                                    FromHostTimespec(host.it_value)};
        std::memcpy(arena_.Ptr(buffer), &guest, sizeof(guest));
        return 0;
    }

    case kSysWait4:
        return guest_ptrace::Wait4(arena_, static_cast<std::int32_t>(args[0]), args[1], args[2]);

    case kSysPtrace:
        return guest_ptrace::Ptrace(arena_, args[0], static_cast<std::int32_t>(args[1]), args[2],
                                    args[3]);

    case kSysClone: {
        // clone(flags, child_stack, parent_tid, tls, child_tid): what bionic's
        // pthread_create turns into. Only CLONE_VM is supported - a forked
        // process would need a second address space, which a container that
        // runs in one process cannot honestly provide.
        const std::uint32_t flags = args[0];
        const std::uint32_t child_stack = args[1];
        const std::uint32_t parent_tid = args[2];
        const std::uint32_t tls = args[3];
        const std::uint32_t child_tid = args[4];
        if (clone_logs_ < 4) {
            ++clone_logs_;
            ARMBAT_LOG_INFO("Armbat",
                                "clone: flags=0x%08x stack=0x%08x tls=0x%08x ptid=0x%08x "
                                "ctid=0x%08x",
                                flags, child_stack, tls, parent_tid, child_tid);
        }
        // Without CLONE_VM and with no exit signal this is a crash dumper's
        // child (Breakpad's sys_clone(CLONE_FS | CLONE_UNTRACED)): it runs as a
        // guest thread with a pid of its own, see guest_ptrace.h. A real fork
        // (SIGCHLD in the low byte) stays refused.
        const bool fake_process =
            (flags & kCloneVm) == 0 && (flags & 0xffu) == 0 && child_stack != 0;
        if (((flags & kCloneVm) == 0 && !fake_process) || !thread_spawner_) {
            ARMBAT_LOG_WARN("Armbat",
                                "clone: refused, no CLONE_VM (flags=0x%08x) or no thread support",
                                flags);
            return -ENOSYS;
        }
        if (child_stack == 0 || !arena_.IsMapped(child_stack - 4, 4)) {
            ARMBAT_LOG_WARN("Armbat",
                                "clone: refused, child stack 0x%08x is not mapped", child_stack);
            return -EFAULT;
        }
        CloneStart start;
        for (std::size_t index = 0; index < 16; ++index) {
            start.regs[index] = CallingMachine(machine_).Reg(index);
        }
        // The supervisor callback runs after the PC has already been advanced
        // past the svc, so PC is where the child has to resume.
        start.entry = CallingMachine(machine_).Reg(15);
        start.sp = child_stack;
        start.tls = (flags & kCloneSetTls) != 0 ? tls : CallingMachine(machine_).TlsBase();
        start.regs[0] = 0;  // the child of clone() sees a return value of zero
        start.regs[13] = child_stack;
        start.clear_tid = (flags & kCloneChildCleartid) != 0 ? child_tid : 0;
        start.set_tids = {(flags & kCloneParentSettid) != 0 ? parent_tid : 0,
                          (flags & kCloneChildSettid) != 0 ? child_tid : 0};
        start.thumb = CallingMachine(machine_).Thumb();
        start.blocked_signals = CallingMachine(machine_).BlockedSignals();
        if (fake_process) {
            std::set<int> inherited;
            {
                const std::lock_guard lock(fds_mutex_);
                inherited.insert(guest_fds_.begin(), guest_fds_.end());
            }
            start.process = guest_ptrace::NewProcess(std::move(inherited));
            start.clear_tid = 0;
        }
        const std::uint32_t tid = thread_spawner_(start);
        if (tid == 0) {
            if (start.process != nullptr) {
                guest_ptrace::Abandon(start.process);
            }
            return -EAGAIN;
        }
        if (start.process != nullptr) {
            guest_ptrace::Started(start.process, static_cast<std::int32_t>(tid));
        }
        return static_cast<std::int32_t>(tid);
    }

    case kSysExit:
    case kSysExitGroup: {
        // A crash dumper's child ends only itself, whichever call it uses.
        if (guest_ptrace::CurrentPid() != 0) {
            guest_ptrace::Exit(static_cast<int>(args[0] & 0xffu) << 8,
                               [this](int fd) { CloseGuestFd(fd); });
            t_halt_requested = true;
            return 0;
        }
        // The last thing a guest does is the only record of why it stopped, and
        // the frames above the exit call name the code that decided to.
        A32Machine& caller = CallingMachine(machine_);
        std::string frames;
        for (std::uint32_t address : caller.GuestReturnAddresses(caller.Reg(13), 0x1000)) {
            frames += " " + armbat::DescribeGuestAddress(address);
            if (frames.size() > 400) {
                break;
            }
        }
        ARMBAT_LOG_INFO("Armbat", "exit: tid=%u code=%u frames:%s",
                            static_cast<unsigned>(::gettid()), args[0], frames.c_str());
        if (number == kSysExitGroup) {
            // exit_group is how a guest ends its process; whatever happens
            // next, its reason has to be on disk first. The frame is the
            // caller of the syscall stub (bionic's exit, abort, a game's quit).
            const int code = static_cast<int>(args[0] & 0xffu);
            ARMBAT_LOG_WARN("Armbat", "guest exited code %d at %s", code,
                            armbat::DescribeGuestAddress(caller.Reg(14) & ~1u).c_str());
            armbat::LogFlush();
            if (exit_group_) {
                exit_group_(code);
            }
        }
        // SYS_exit (what pthread_exit ends in) ends only the calling thread, on
        // a device as well; so does exit_group when no handler ends the process.
        t_halt_requested = true;
        return 0;
    }

    // --- The rest of the 32-bit ARM table -----------------------------------
    // What is still missing answers ENOSYS on purpose: calls newer than the
    // kernel uname() names (3.18: statx, the *_time64 calls, clone3, ...), whose
    // callers fall back on every kernel of that age; calls Android's own 32-bit
    // filter refuses (System V IPC, message queues, aio); signalfd, because the
    // guest's signals are not the host's; and fork, vfork (a second address
    // space, see kSysClone).

    case kSysEventfd: {
        const std::uint32_t forward[6] = {args[0], 0, 0, 0, 0, 0};
        return Dispatch(kSysEventfd2, forward);
    }

    // creat, link and symlink have no 64-bit call: the *at forms are theirs.
    case kSysCreat: {
        const std::uint32_t forward[6] = {args[0], O_CREAT | O_WRONLY | O_TRUNC, args[1], 0, 0, 0};
        return Dispatch(kSysOpen, forward);
    }
    case kSysLink: {
        const auto here = static_cast<std::uint32_t>(AT_FDCWD);
        const std::uint32_t forward[6] = {here, args[0], here, args[1], 0, 0};
        return Dispatch(kSysLinkat, forward);
    }
    case kSysSymlink: {
        const std::uint32_t forward[6] = {args[0], static_cast<std::uint32_t>(AT_FDCWD), args[1],
                                          0, 0, 0};
        return Dispatch(kSysSymlinkat, forward);
    }
    case kSysRenameat2: {
        if (args[4] == 0) {
            return Dispatch(kSysRenameat, args);
        }
        std::string from;
        std::string to;
        if (!ReadString(args[1], from) || !ReadString(args[3], to)) {
            return -EFAULT;
        }
        const int from_directory = static_cast<int>(args[0]);
        const int to_directory = static_cast<int>(args[2]);
        const std::string host_from = MapPath(GuestPathAt(from_directory, from));
        const std::string host_to = MapPath(GuestPathAt(to_directory, to));
        const long result = ::syscall(__NR_renameat2, from_directory, host_from.c_str(),
                                      to_directory, host_to.c_str(), args[4]);
        return result == 0 ? 0 : -errno;
    }

    case kSysChown:
    case kSysLchown:
    case kSysChown32:
    case kSysLchown32: {
        const bool narrow = number == kSysChown || number == kSysLchown;
        const bool follow = number == kSysChown || number == kSysChown32;
        const std::uint32_t forward[6] = {
            static_cast<std::uint32_t>(AT_FDCWD), args[0], narrow ? WideId(args[1]) : args[1],
            narrow ? WideId(args[2]) : args[2],
            follow ? 0u : static_cast<std::uint32_t>(AT_SYMLINK_NOFOLLOW), 0};
        return Dispatch(kSysFchownat, forward);
    }
    case kSysFchown:
    case kSysFchown32: {
        const bool narrow = number == kSysFchown;
        return ::fchown(static_cast<int>(args[0]),
                        HostOwner(narrow ? WideId(args[1]) : args[1]),
                        HostOwner(narrow ? WideId(args[2]) : args[2])) == 0
                   ? 0
                   : -errno;
    }

    // Extended attributes: the names and values are plain bytes on both ABIs;
    // a size of 0 asks how large the answer is.
    case kSysSetxattr:
    case kSysLsetxattr:
    case kSysFsetxattr:
    case kSysGetxattr:
    case kSysLgetxattr:
    case kSysFgetxattr:
    case kSysListxattr:
    case kSysLlistxattr:
    case kSysFlistxattr:
    case kSysRemovexattr:
    case kSysLremovexattr:
    case kSysFremovexattr: {
        const std::uint32_t form = (number - kSysSetxattr) % 3;  // path, link, descriptor
        const std::uint32_t action = (number - kSysSetxattr) / 3;  // set, get, list, remove
        const int fd = static_cast<int>(args[0]);
        std::string path;
        if (form != 2) {
            if (!ReadString(args[0], path)) {
                return -EFAULT;
            }
            path = MapPath(ResolveGuestPath(path));
        }
        const bool list = action == 2;
        std::string name;
        if (!list && !ReadString(args[1], name)) {
            return -EFAULT;
        }
        const std::uint32_t buffer = args[list ? 1 : 2];
        const std::uint32_t size = action == 3 ? 0 : args[list ? 2 : 3];
        if (size != 0 && !arena_.IsMapped(buffer, size)) {
            return -EFAULT;
        }
        void* bytes = size != 0 ? arena_.Ptr(buffer) : nullptr;
        ssize_t result = 0;
        if (action == 0) {
            const int flags = static_cast<int>(args[4]);
            result = form == 0   ? ::setxattr(path.c_str(), name.c_str(), bytes, size, flags)
                     : form == 1 ? ::lsetxattr(path.c_str(), name.c_str(), bytes, size, flags)
                                 : ::fsetxattr(fd, name.c_str(), bytes, size, flags);
        } else if (action == 1) {
            result = form == 0   ? ::getxattr(path.c_str(), name.c_str(), bytes, size)
                     : form == 1 ? ::lgetxattr(path.c_str(), name.c_str(), bytes, size)
                                 : ::fgetxattr(fd, name.c_str(), bytes, size);
        } else if (list) {
            char* names = static_cast<char*>(bytes);
            result = form == 0   ? ::listxattr(path.c_str(), names, size)
                     : form == 1 ? ::llistxattr(path.c_str(), names, size)
                                 : ::flistxattr(fd, names, size);
        } else {
            result = form == 0   ? ::removexattr(path.c_str(), name.c_str())
                     : form == 1 ? ::lremovexattr(path.c_str(), name.c_str())
                                 : ::fremovexattr(fd, name.c_str());
        }
        return result < 0 ? -errno : ClampSize(result);
    }

    // 64-bit offsets and lengths come in register pairs that start at an even
    // register; ARM's own forms of these two calls put the int before them.
    case kSysFallocate:
        return ::fallocate(static_cast<int>(args[0]), static_cast<int>(args[1]),
                           static_cast<off_t>(Split64(args[2], args[3])),
                           static_cast<off_t>(Split64(args[4], args[5]))) == 0
                   ? 0
                   : -errno;
    case kSysArmFadvise6464:
        // posix_fadvise answers with the error itself.
        return -::posix_fadvise(static_cast<int>(args[0]),
                                static_cast<off_t>(Split64(args[2], args[3])),
                                static_cast<off_t>(Split64(args[4], args[5])),
                                static_cast<int>(args[1]));
    case kSysArmSyncFileRange:
        return ::sync_file_range(static_cast<int>(args[0]),
                                 static_cast<off_t>(Split64(args[2], args[3])),
                                 static_cast<off_t>(Split64(args[4], args[5])), args[1]) == 0
                   ? 0
                   : -errno;
    case kSysReadahead:
        return ::readahead(static_cast<int>(args[0]), static_cast<off_t>(Split64(args[2], args[3])),
                           args[4]) == 0
                   ? 0
                   : -errno;
    case kSysSyncfs:
        return ::syncfs(static_cast<int>(args[0])) == 0 ? 0 : -errno;

    case kSysSendfile:
    case kSysSendfile64: {
        const std::uint32_t width = number == kSysSendfile ? 4 : 8;
        off_t offset = 0;
        if (args[2] != 0) {
            if (!arena_.IsMapped(args[2], width)) {
                return -EFAULT;
            }
            std::memcpy(&offset, arena_.Ptr(args[2]), width);
            if (width == 4) {
                offset = static_cast<std::int32_t>(offset);
            }
        }
        const ssize_t result =
            ::sendfile(static_cast<int>(args[0]), static_cast<int>(args[1]),
                       args[2] != 0 ? &offset : nullptr, std::min<std::uint32_t>(args[3], INT32_MAX));
        if (result < 0) {
            return -errno;
        }
        if (args[2] != 0) {
            std::memcpy(arena_.Ptr(args[2]), &offset, width);
        }
        return ClampSize(result);
    }

    case kSysSplice: {
        loff_t offsets[2] = {0, 0};
        const std::uint32_t guest_offsets[2] = {args[1], args[3]};
        for (int i = 0; i < 2; ++i) {
            if (guest_offsets[i] == 0) {
                continue;
            }
            if (!arena_.IsMapped(guest_offsets[i], sizeof(loff_t))) {
                return -EFAULT;
            }
            std::memcpy(&offsets[i], arena_.Ptr(guest_offsets[i]), sizeof(loff_t));
        }
        const ssize_t result =
            ::splice(static_cast<int>(args[0]), args[1] != 0 ? &offsets[0] : nullptr,
                     static_cast<int>(args[2]), args[3] != 0 ? &offsets[1] : nullptr, args[4],
                     args[5]);
        if (result < 0) {
            return -errno;
        }
        for (int i = 0; i < 2; ++i) {
            if (guest_offsets[i] != 0) {
                std::memcpy(arena_.Ptr(guest_offsets[i]), &offsets[i], sizeof(loff_t));
            }
        }
        return ClampSize(result);
    }
    case kSysTee: {
        const ssize_t result =
            ::tee(static_cast<int>(args[0]), static_cast<int>(args[1]), args[2], args[3]);
        return result < 0 ? -errno : ClampSize(result);
    }

    case kSysVmsplice:
    case kSysPreadv:
    case kSysPwritev: {
        const int fd = static_cast<int>(args[0]);
        std::vector<iovec> iov;
        if (const std::int32_t error = HostPieces(arena_, args[1], args[2], iov); error != 0) {
            return error;
        }
        // The one 64-bit offset that is not a register pair: low word, then high.
        const auto offset = static_cast<off_t>(Split64(args[3], args[4]));
        if (number == kSysPreadv) {
            return ReadInto(fd, arena_, iov.data(), iov.size(), &offset);
        }
        // vmsplice on a pipe's read end empties the pipe into the pieces.
        const bool fills = number == kSysVmsplice && (::fcntl(fd, F_GETFL) & O_ACCMODE) == O_RDONLY;
        KernelPieces host(arena_, iov.data(), iov.size(), fills);
        const ssize_t result = host.Done(number == kSysVmsplice
                                             ? ::vmsplice(fd, host.Data(), host.Count(), args[3])
                                             : ::pwritev(fd, host.Data(), host.Count(), offset));
        return result < 0 ? -errno : ClampSize(result);
    }

    // Several messages in one call: each is a sendmsg or recvmsg, and an error
    // after the first is the next call's to report. The entries are a msghdr
    // and the length of what moved.
    case kSysSendmmsg:
    case kSysRecvmmsg: {
        constexpr std::uint32_t kWaitForOne = 0x10000;  // MSG_WAITFORONE
        constexpr std::uint32_t kEntry = sizeof(GuestMsghdr) + 4;
        const bool sending = number == kSysSendmmsg;
        const std::uint32_t count = std::min<std::uint32_t>(args[2], kMaxIoVecs);
        if (count != 0 && !arena_.IsMapped(args[1], count * kEntry)) {
            return -EFAULT;
        }
        // The kernel looks at the timeout only between messages.
        std::uint64_t deadline = 0;
        if (!sending && args[4] != 0) {
            if (!arena_.IsMapped(args[4], sizeof(GuestTimespec))) {
                return -EFAULT;
            }
            GuestTimespec timeout{};
            std::memcpy(&timeout, arena_.Ptr(args[4]), sizeof(timeout));
            if (timeout.seconds < 0 || timeout.nanoseconds < 0 ||
                timeout.nanoseconds >= 1'000'000'000) {
                return -EINVAL;
            }
            deadline = SteadyNanos() + std::uint64_t(timeout.seconds) * 1'000'000'000ull +
                       static_cast<std::uint64_t>(timeout.nanoseconds);
        }
        std::uint32_t flags = args[3] & ~kWaitForOne;
        std::uint32_t done = 0;
        for (; done < count; ++done) {
            const std::uint32_t entry = args[1] + done * kEntry;
            const std::uint32_t forward[6] = {args[0], entry, flags, 0, 0, 0};
            const std::int32_t moved = Dispatch(sending ? kSysSendmsg : kSysRecvmsg, forward);
            if (moved < 0) {
                if (done == 0) {
                    return moved;
                }
                break;
            }
            std::memcpy(arena_.Ptr(entry + sizeof(GuestMsghdr)), &moved, sizeof(moved));
            if (!sending && (args[3] & kWaitForOne) != 0) {
                flags |= MSG_DONTWAIT;
            }
            if (deadline != 0 && SteadyNanos() >= deadline) {
                ++done;
                break;
            }
        }
        return static_cast<std::int32_t>(done);
    }

    // Memory locks: the host's limit for an app applies, as on a device. All of
    // the guest's memory is past any such limit.
    case kSysMlock:
    case kSysMunlock: {
        if (args[1] == 0) {
            return 0;
        }
        if (!arena_.IsMapped(args[0], args[1])) {
            return -ENOMEM;
        }
        const int result = number == kSysMlock ? ::mlock(arena_.Ptr(args[0]), args[1])
                                               : ::munlock(arena_.Ptr(args[0]), args[1]);
        return result == 0 ? 0 : -errno;
    }
    case kSysMlockall:
        return -ENOMEM;
    case kSysMunlockall:
        return 0;

    case kSysTimes: {
        struct tms host{};
        const clock_t ticks = ::times(&host);
        if (args[0] != 0) {
            const std::int32_t guest[4] = {static_cast<std::int32_t>(host.tms_utime),
                                           static_cast<std::int32_t>(host.tms_stime),
                                           static_cast<std::int32_t>(host.tms_cutime),
                                           static_cast<std::int32_t>(host.tms_cstime)};
            if (!arena_.IsMapped(args[0], sizeof(guest))) {
                return -EFAULT;
            }
            std::memcpy(arena_.Ptr(args[0]), guest, sizeof(guest));
        }
        return static_cast<std::int32_t>(ticks);
    }

    case kSysGetcpu: {
        const std::uint32_t answers[2] = {static_cast<std::uint32_t>(::sched_getcpu()), 0};
        for (int i = 0; i < 2; ++i) {
            if (args[i] == 0) {
                continue;
            }
            if (!arena_.IsMapped(args[i], sizeof(answers[i]))) {
                return -EFAULT;
            }
            std::memcpy(arena_.Ptr(args[i]), &answers[i], sizeof(answers[i]));
        }
        return 0;
    }

    case kSysSchedRrGetInterval: {
        if (!arena_.IsMapped(args[1], sizeof(GuestTimespec))) {
            return -EFAULT;
        }
        timespec host{};
        if (::sched_rr_get_interval(static_cast<pid_t>(args[0]), &host) != 0) {
            return -errno;
        }
        const GuestTimespec guest = FromHostTimespec(host);
        std::memcpy(arena_.Ptr(args[1]), &guest, sizeof(guest));
        return 0;
    }

    // An I/O class is only advice; the guest's stays the host's default (0).
    case kSysIoprioSet:
    case kSysIoprioGet:
        return 0;

    case kSysGetpgrp: {
        const std::uint32_t forward[6] = {};
        return Dispatch(kSysGetpgid, forward);
    }
    case kSysGetsid: {
        const auto pid = static_cast<std::int32_t>(args[0]);
        const pid_t session = ::getsid(pid == GuestSelfPid() ? 0 : pid);
        return session < 0 ? -errno : static_cast<std::int32_t>(session);
    }
    case kSysSetsid: {
        const std::int32_t self = GuestSelfPid();
        if (GuestProcessGroup(self) == self) {
            return -EPERM;  // a group leader, which an app's process is
        }
        const std::lock_guard<std::mutex> lock(g_process_groups_mutex);
        g_process_groups[self] = self;
        return self;
    }

    // The guest's children are only a crash dumper's, which wait4 collects.
    case kSysWaitid:
        return -ECHILD;

    case kSysGetgroups:
    case kSysGetgroups32: {
        const int size = static_cast<int>(args[0]);
        std::vector<gid_t> groups(static_cast<std::size_t>(std::clamp(size, 0, 65536)));
        const int count = size < 0 ? -1 : ::getgroups(static_cast<int>(groups.size()), groups.data());
        if (count < 0) {
            return size < 0 ? -EINVAL : -errno;
        }
        if (size == 0 || count == 0) {
            return count;
        }
        const std::uint32_t width = number == kSysGetgroups ? 2 : 4;
        if (!arena_.IsMapped(args[1], static_cast<std::uint32_t>(count) * width)) {
            return -EFAULT;
        }
        for (int i = 0; i < count; ++i) {
            // An id that does not fit the 16-bit call is the overflow id.
            const std::uint32_t id = width == 2 && groups[i] > 0xFFFFu ? 65534u : groups[i];
            std::memcpy(arena_.Ptr(args[1] + static_cast<std::uint32_t>(i) * width), &id, width);
        }
        return count;
    }

    case kSysGetresuid:
    case kSysGetresgid:
    case kSysGetresuid32:
    case kSysGetresgid32: {
        const std::uint32_t width = number == kSysGetresuid || number == kSysGetresgid ? 2 : 4;
        for (int i = 0; i < 3; ++i) {
            if (!arena_.IsMapped(args[i], width)) {
                return -EFAULT;
            }
            std::memcpy(arena_.Ptr(args[i]), &kGuestId, width);
        }
        return 0;
    }

    // An app has one user and one group: naming them changes nothing, any other
    // id is refused.
    case kSysSetuid:
    case kSysSetgid:
    case kSysSetuid32:
    case kSysSetgid32:
    case kSysSetreuid:
    case kSysSetregid:
    case kSysSetreuid32:
    case kSysSetregid32:
    case kSysSetresuid:
    case kSysSetresgid:
    case kSysSetresuid32:
    case kSysSetresgid32: {
        const bool one = number == kSysSetuid || number == kSysSetgid || number == kSysSetuid32 ||
                         number == kSysSetgid32;
        const bool three = number == kSysSetresuid || number == kSysSetresgid ||
                           number == kSysSetresuid32 || number == kSysSetresgid32;
        const bool narrow = number < kSysChown;
        for (int i = 0; i < (one ? 1 : three ? 3 : 2); ++i) {
            const std::uint32_t id = narrow ? WideId(args[i]) : args[i];
            if (id != kGuestId && (one || id != 0xFFFFFFFFu)) {
                return -EPERM;
            }
        }
        return 0;
    }
    case kSysSetfsuid32:
    case kSysSetfsgid32:
        return static_cast<std::int32_t>(kGuestId);  // the id before the call, never an error

    // Both structures are plain 32-bit words on either ABI.
    case kSysCapget:
    case kSysCapset: {
        constexpr std::uint32_t kCapabilityVersion1 = 0x19980330;
        if (!arena_.IsMapped(args[0], 8)) {
            return -EFAULT;
        }
        std::uint32_t version = 0;
        std::memcpy(&version, arena_.Ptr(args[0]), sizeof(version));
        if (args[1] != 0 &&
            !arena_.IsMapped(args[1], version == kCapabilityVersion1 ? 12u : 24u)) {
            return -EFAULT;
        }
        void* data = args[1] != 0 ? arena_.Ptr(args[1]) : nullptr;
        const long result = ::syscall(number == kSysCapget ? __NR_capget : __NR_capset,
                                      arena_.Ptr(args[0]), data);
        return result == 0 ? 0 : -errno;
    }

    // What only the system may do: an app's kernel answers EPERM. Asked of the
    // host, its filter for apps would end the process instead.
    case kSysMount:
    case kSysAcct:
    case kSysUmount2:
    case kSysChroot:
    case kSysSethostname:
    case kSysSettimeofday:
    case kSysSetgroups:
    case kSysSetgroups32:
    case kSysSwapon:
    case kSysReboot:
    case kSysSyslog:
    case kSysSwapoff:
    case kSysSetdomainname:
    case kSysAdjtimex:
    case kSysInitModule:
    case kSysDeleteModule:
    case kSysQuotactl:
    case kSysPivotRoot:
    case kSysClockSettime:
    case kSysUnshare:
    case kSysClockAdjtime:
    case kSysSetns:
    case kSysFinitModule:
        return -EPERM;
    // Refused by the security policy, not for want of a capability.
    case kSysExecve:
    case kSysPerfEventOpen:
        return -EACCES;

    default:
        last_unimplemented_ = number;
        return -ENOSYS;
    }
}

// A tid word is read by guest threads and by futex, so it is stored in one
// piece. One that is not mapped is left out, as on Linux.
void GuestKernel::StoreTidWord(std::uint32_t address, std::uint32_t value) {
    if (address == 0 || !arena_.IsMapped(address, sizeof(value))) {
        return;
    }
    if (address % sizeof(value) != 0) {
        std::memcpy(arena_.Ptr(address), &value, sizeof(value));
    } else {
        __atomic_store_n(reinterpret_cast<std::uint32_t*>(arena_.Ptr(address)), value,
                         __ATOMIC_RELEASE);
    }
}

void GuestKernel::PrepareThread(const CloneStart& start) {
    t_thread_clear_tid = start.clear_tid;
    t_thread_join_tid = start.clear_tid;
    // Before any guest code of this thread and before clone() returns, as Linux
    // does: written by the parent afterwards, the tid could land on top of the
    // zero of a thread that was already gone, and its join never returned.
    for (const std::uint32_t address : start.set_tids) {
        StoreTidWord(address, static_cast<std::uint32_t>(::gettid()));
    }
    if (start.process != nullptr) {
        guest_ptrace::Adopt(start.process);
    }
}

void GuestKernel::FinishThread() {
    guest_ptrace::LeaveThread([this](int fd) { CloseGuestFd(fd); });
    const std::uint32_t address = std::exchange(t_thread_clear_tid, 0);
    const std::uint32_t join = std::exchange(t_thread_join_tid, 0);
    const auto wake = [this](std::uint32_t word) {
        ::syscall(SYS_futex, arena_.Ptr(word), FUTEX_WAKE, INT_MAX, nullptr, nullptr, 0);
    };
    if (address != 0) {
        StoreTidWord(address, 0);
        wake(address);
    }
    // bionic's detached exit unmaps the thread stack, TCB included, before it
    // calls exit, and takes its tid word back first (set_tid_address(NULL)):
    // the address may be another thread's TCB by now, and a zero there made a
    // running thread look gone. The wake alone is harmless, every futex waiter
    // looks at its word again, and it is the only thing that can release a
    // pthread_join that raced with the detach. Skipping it parks the joiner for
    // good: a frozen render thread in WorkerPool::~WorkerPool ->
    // BackgroundWorker::stop was exactly that, a join parked on a worker whose
    // stack had been torn down.
    if (join != 0 && join != address) {
        wake(join);
    }
}

void GuestKernel::DumpParkedFutexes() {
    const std::uint64_t now = SteadyNanos();
    for (std::size_t index = 0; index < kFutexSlots; ++index) {
        FutexSlot& slot = g_futex_slots[index];
        const std::uint32_t tid = slot.tid.load(std::memory_order_relaxed);
        const std::uint64_t since = slot.since.load(std::memory_order_acquire);
        if (tid == 0 || since == 0 || now <= since) {
            continue;
        }
        const std::uint64_t seconds = (now - since) / 1'000'000'000ull;
        if (seconds < 4) {
            continue;
        }
        const std::uint32_t address = slot.address.load(std::memory_order_relaxed);
        if (slot.reported.exchange(true, std::memory_order_relaxed)) {
            continue;  // already reported in this park
        }
        // The expected value says whether the waker ever ran: a word that still
        // holds it was never signalled, a word that changed means the wakeup
        // was lost between the guest and the container.
        std::uint32_t current = 0;
        if (arena_.IsMapped(address, sizeof(current))) {
            std::memcpy(&current, arena_.Ptr(address), sizeof(current));
        } else {
            current = 0xFFFFFFFFu;
        }
        std::string frames =
            armbat::GuestStackFramesForTid(tid, slot.sp.load(std::memory_order_relaxed), 0x800);
        ARMBAT_LOG_WARN("Armbat",
                            "futex: tid=%u parked %lld s on 0x%08x op=0x%x expected=0x%08x now=0x%08x%s",
                            tid, static_cast<long long>(seconds), address,
                            slot.operation.load(std::memory_order_relaxed),
                            slot.expected.load(std::memory_order_relaxed), current,
                            frames.empty() ? "" : (" frames:" + frames).c_str());
    }
}

}  // namespace armbat