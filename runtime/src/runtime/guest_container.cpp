// Also: SetGuestStorage tells the GLES layer where the game's .obb files lie.
// Modified for Throwback32: adds FindExport; a native-stubs/<package> directory itself maps to the guest library directory; THROWBACK32_NEON_GUEST_FPCR and
// THROWBACK32_FASTCALLS switches; the AAudio callback runner; the Vulkan
// loader and vendor libraries are absent to guests; a clone()d thread starts
// with its parent's signal mask; a guest exit_group ends the host process;
// fault reports carry the guest's recent paths; a relative cache directory is
// made absolute before the path mapper sees it; the crash handler knows the
// arena, so a guest's SIGBUS is reported as the guest's; teardown waits for
// the host threads of exited guest threads and stops the watchdog before it
// frees anything they use, and takes every machine out of the live-thread
// table first; a cloned thread's PrepareThread gets the whole
// clone request, so a crash dumper's child can take its fake process; an
// archive library with no Java, JNI_OnLoad or native-activity entry that no
// sibling needs is opened only when asked for (THROWBACK32_PRELOAD=all opens
// all at launch); LoadApk takes the split APKs of a split install; an APK
// whose native code is for another ABI only (arm64-v8a) says so in its report;
// Apk() hands the archive to the JNI bridge, which reads its dex for natives;
// a platform thread's machine on a lent context has an entry gate, and a
// signal for the lender is redirected to that machine; WriteTextFile replaces
// the file by rename, so a second process of the same container (a guest
// service slot) never truncates a file the first one is reading; 96 lent
// contexts instead of 24 (Firefox's JNA calls come from dozens of threads);
// libthrowback32_props.so goes into the global group before the application,
// so its property calls get the host's values; a context given back retires
// its lender, whose thread exit runs the borrower's key and thread_local
// destructors, and a detached successor takes the slot;
// libthrowback32_compat.so (the libc calls newer than the guest's Android 7
// libc) goes into the global group the same way; libarmbat_net.so's
// android_getaddrinfofornetwork is handed to the HLE libandroid entry; the
// native activity's window reference is given back after
// onNativeWindowDestroyed, as NativeActivity does; OpenGuestFile loads an
// ARMv7 library file by path at run time (SoLoader's unpacked superpack), on
// the calling thread through CallHere; the watchdog logs a "mem:" line once a
// minute (resident memory by mapping, host malloc, guest heap, direct-buffer
// mirrors); an archive library that would not open at launch is remembered
// (LateLibraryPath) so the Java side can open it when it loads it; the
// main guest stack is 8 MiB at 0xD8000000, not 256 KiB below 0x00800000.
// A retiring context lender whose dlerror buffer holds a message keeps that
// page mapped when pthread_exit unmaps its stack and TLS.
// Also: the guest's filesystem-named AF_UNIX sockets get <app dir>/sockets on the host (SetSocketDirectory).
// Also: the guest's FIFOs get <app dir>/fifos on the host (SetFifoDirectory).
// Also: the guest's $TMPDIR is its data tree's cache directory, the folder its getCacheDir() answers, as the platform sets $TMPDIR for an application.
// Also: SetNativeLibraryDir names an installed app's own library folder; a guest dlopen of a file there by full path gets the copy the container already loaded, not a second instance (the root module, module/).
// Also: StartNativeActivity takes the entry point's name (the manifest's android.app.func_name); NativeWindow answers the window's guest handle (the root module's NativeActivity shim).
// Also: startup names the game for saved translations (SaveTranslations, code_cache/translations) and opens each of the archive's libraries in a fixed slot of a zone at the top of the mmap window (SetGuestLibraryZone, ElfLoadSpan), so it loads at the same address every run.
// Also: SaveTranslations is called before bionic boots, so the boot's own blocks come from an earlier run too; symbol names are read from a mapped library (MappedFile) instead of a copy of the whole file; the contexts line says how long making them took and how much of it was building machines.
// Also: a guest path on shared storage reaches its file however its capital letters are written (SharedStorageName).
// Also: LoadApk leaves the libraries of an Apportable game (libv.so) closed until its Java side loads them; IsArchiveCopy.
// Also: NotifyContentRect.
#include "armbat/guest_container.h"

#include <strings.h>

#include <chrono>
#include <algorithm>
#include <atomic>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <functional>
#include <future>
#include <initializer_list>
#include <condition_variable>
#include <mutex>
#include <span>
#include <unordered_map>

#include <android/log.h>

#include "armbat/log.h"
#include <dynarmic/interface/exclusive_monitor.h>
#include <dynarmic/interface/translation_stats.h>
#include <fcntl.h>
#include <malloc.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "armbat/a32_machine.h"
#include "armbat/bionic_boot.h"
#include "armbat/dynamic_loader.h"
#include "armbat/elf32_loader.h"
#include "armbat/guest_apk.h"
#include "armbat/guest_arena.h"
#include "armbat/guest_cpu.h"
#include "armbat/guest_heap.h"
#include "armbat/guest_sysroot.h"
#include "armbat/handles.h"
#include "armbat/guest_kernel.h"
#include "armbat/guest_libc.h"
#include "armbat/guest_modules.h"
#include "armbat/guest_pthread.h"
#include "armbat/guest_signal.h"
#include "armbat/guest_stdio.h"
#include "armbat/crash_handler.h"
#include "armbat/hle.h"
#include "armbat/mapped_file.h"
#include "guest_unwind.h"
#include "guest_attach.h"
#include "armbat/jni_bridge.h"
#include "../hle/gles_ext.h"
#include <linux/futex.h>
#include <sys/syscall.h>

namespace armbat {
namespace {

// The container's address space inside the guest arena. It is laid out once and
// never changes: a library loaded for one APK must not collide with the heap,
// the kernel's mmap region or a thread stack.
constexpr std::uint32_t kTrapAddr = 0x00f00000;
constexpr std::uint32_t kStubAddr = 0x00e00000;
constexpr std::uint32_t kDataAddr = 0x00500000;
// The main thread's stack: 8 MiB, Android's main-thread stack (RLIMIT_STACK),
// above the thread stacks (0xD0000000 + 64 MiB) with unmapped space on both
// sides. Library constructors and JNI_OnLoad run on it, and a 256 KiB one
// left no room: FIFA Mobile's libFIFAMobileNeon.so constructor allocates a
// 256 KiB frame and faulted 0x3f0 bytes below the 256 KiB stack this was.
// Only touched pages cost memory.
constexpr std::uint32_t kMainStackAddr = 0xD8000000;
constexpr std::uint32_t kMainStackSize = 0x00800000;
constexpr std::uint32_t kHeapBase = 0x02000000;
constexpr std::uint32_t kHeapSize = 0x04000000;      // 64 MiB
constexpr std::uint32_t kDlopenBase = 0x06000000;    // images grow upward
// A 32-bit guest is meant to have the whole 4 GiB to spend, and a modern game
// spends it: the linker maps each library's whole reservation, jemalloc keeps
// arenas of hundreds of megabytes, and every thread stack is two. A 256 MiB
// window ran out while the menu was still loading -- pthread_create began
// answering "Out of memory" -- so the window is most of the address space.
constexpr std::uint32_t kMmapBase = 0x20000000;
constexpr std::uint32_t kMmapEnd = 0xC0000000;
constexpr std::uint32_t kBrkBase = 0xC0000000;       // 256 MiB of brk
constexpr std::uint32_t kBrkEnd = 0xD0000000;
// The libraries the container opens at startup get fixed slots here, at the
// top of the mmap window (SetGuestLibraryZone): each its load span rounded to
// a megabyte plus room for what its dlopen maps after it.
constexpr std::uint32_t kLibraryZoneStart = kMmapEnd - 0x20000000;
constexpr std::uint32_t kLibrarySlotRoom = 8u << 20;

// ElfLoadSpan of a file by path; 0 when it can't be opened.
std::uint32_t ElfFileLoadSpan(const std::string& path) {
    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        return 0;
    }
    const std::uint32_t span = ElfLoadSpan(fd);
    ::close(fd);
    return span;
}

constexpr std::uint32_t kThreadStackBase = 0xD0000000;
constexpr std::uint32_t kThreadStackSize = 1u << 20;  // bionic's default
constexpr std::uint32_t kThreadStackCount = 64;

constexpr std::uint32_t kHaltInstruction = 0xEFFFFFFFu;
constexpr std::uint64_t kUnlimitedTicks = 1ull << 60;
// Initializers run with a budget: a library that spins in its constructor must
// return control instead of freezing the caller.
constexpr std::uint64_t kInitializerTicks = 4'000'000'000ull;

// The ARM kernel's helper page, at the fixed address every 32-bit process on a
// 32-bit kernel could reach. It is not a library: the kernel mapped one page at
// 0xffff0000 and put a handful of routines at its top -- a memory barrier is a
// `blx 0xffff0fa0`, a compare-and-swap is `blx 0xffff0fc0`. Code compiled for an
// old ARM ABI calls them, and the archive does: creating a world runs MC's
// leveldb environment setup, which barriers through that page and then fetches
// from an address this process never maps.
//
// The kernel here is 64-bit and maps no such page, so the container provides it,
// at the same addresses and with the same contract, as ARM code the JIT runs
// like any other guest code.
constexpr std::uint32_t kKuserPageAddr = 0xffff0000;

// The contexts the guest lends to platform threads. They live in guest memory
// because the lenders write them, and the container reads them through the same
// mapping; the page is between the main stack and the stub region, which nothing
// else claims.
constexpr std::uint32_t kWorkerJobsAddr = 0x00d00000;
// The lowest page mapped after the guest runs: below it the guest may take
// memory by asking for the address, so nothing may be added there late.
static_assert(kWorkerJobsAddr >= GuestMemory::kLowHintEnd);
// One context per platform thread that is inside a guest call. Unity reaches
// native code from a dozen Java threads (network, audio, the engine's own), so
// the pool covers the peak of a busy engine rather than the container's
// historical few; a thread that exits hands its slot back. A thread keeps its
// context while it lives, and Firefox's Kotlin pools (the IO dispatcher alone
// grows to 64 threads) call its Rust components through JNA: 24 ran out, the
// next Native.malloc answered 0 and JNA threw OutOfMemoryError. Each lender is
// a parked guest thread whose stack costs address space, not memory, until a
// borrowed call touches it.
constexpr std::uint32_t kWorkerSlots = 96;

// Mirror of `struct armbat_context` in runtime/guest/attach.c: the two sides
// talk through one page, so the layout is a contract, not an implementation
// detail. A context carries its own pthread_t output: those used to start at a
// fixed 0x100, inside the array, and pthread_create wrote its answer into the
// ready/tls/sp/park words of the last contexts, so those lenders parked on a
// pointer instead of a zero and never slept -- five threads spun at a full core
// each -- and a borrowed context handed the engine a pthread_t as its TLS base.
struct WorkerContext {
    std::uint32_t ready;   // 1 when tls and sp are valid, 2 when a successor failed
    std::uint32_t tls;
    std::uint32_t sp;
    std::uint32_t park;    // set to 1 to retire the lender
    std::uint32_t create;  // bionic's pthread_create
    std::uint32_t attr;    // kWorkerAttr: a detached pthread_attr_t
    std::uint32_t thread;  // the lender's pthread_t
    std::uint32_t unused;
};

static_assert(sizeof(WorkerContext) == 32, "the guest lender stub expects this layout");
// The detached thread attributes every lender is created with, in the same
// page, after the contexts. Detached, because a retired lender is never joined:
// a joinable one would keep its stack and thread block after it exits.
constexpr std::uint32_t kWorkerAttr = kWorkerSlots * sizeof(WorkerContext);
constexpr std::uint32_t kWorkerAttrSize = 64;  // bionic's pthread_attr_t is 24 bytes
static_assert(kWorkerAttr + kWorkerAttrSize <= 0x1000, "the contexts must fit one page");

// A library whose JNI_OnLoad has not run yet. The file name is what
// System.loadLibrary asks for; the soname is what the image calls itself and
// the two differ (the archive's libunity.so names itself libunity_proxy.so).
struct PendingOnLoad {
    std::string file;
    std::string soname;
    std::uint32_t entry = 0;
};

bool InstallKernelHelpers(GuestArena& arena) {
    if (!arena.Map(kKuserPageAddr, 0x1000)) {
        return false;
    }
    std::vector<std::uint32_t> page(0x1000 / 4, 0);
    const auto put = [&page](std::uint32_t address, std::initializer_list<std::uint32_t> words) {
        std::uint32_t offset = (address - kKuserPageAddr) / 4;
        for (const std::uint32_t word : words) {
            if (offset < page.size()) {
                page[offset++] = word;
            }
        }
    };
    // __kuser_memory_barrier: the barrier, then the return.
    put(0xffff0fa0, {0xF57FF05F /* dmb sy */, 0xE12FFF1E /* bx lr */});
    // __kuser_cmpxchg(oldval = r0, newval = r1, ptr = r2), 0 on success and 1
    // when the value had changed. The arguments are the kernel's, not an
    // invented order: libgcc and old bionic call this page as
    // `__kernel_cmpxchg(oldval, newval, ptr)`, so a helper that reads through r0
    // dereferences the old value as a pointer -- address zero for every
    // compare-against-null, which is exactly how a 2012 game touches this page.
    // The carry flag is part of the contract: it is set on success, and callers
    // branch on it (`bcc` back to the reload) without looking at r0. A store
    // that lost its reservation is retried here, never reported.
    put(0xffff0fc0, {
        0xF57FF05B,  // dmb   ish
        0xE1923F9F,  // ldrex r3, [r2]
        0xE0533000,  // subs  r3, r3, r0
        0x01823F91,  // strexeq r3, r1, [r2]
        0x03330001,  // teqeq r3, #1
        0x0AFFFFFA,  // beq   0xffff0fc4
        0xE2730000,  // rsbs  r0, r3, #0
        0xEAFFFFEF,  // b     0xffff0fa0 (the barrier, then the return)
    });
    // __kuser_cmpxchg64(const int64_t* oldval, const int64_t* newval, ptr).
    put(0xffff0f60, {
        0xE92D00F0,  // push  {r4-r7}
        0xE1C040D0,  // ldrd  r4, r5, [r0]
        0xE1C160D0,  // ldrd  r6, r7, [r1]
        0xF57FF05B,  // dmb   ish
        0xE1B20F9F,  // ldrexd r0, r1, [r2]
        0xE0303004,  // eors  r3, r0, r4
        0x00313005,  // eorseq r3, r1, r5
        0x01A23F96,  // strexdeq r3, r6, r7, [r2]
        0x03330001,  // teqeq r3, #1
        0x0AFFFFF9,  // beq   0xffff0f70
        0xF57FF05B,  // dmb   ish
        0xE2730000,  // rsbs  r0, r3, #0
        0xE8BD00F0,  // pop   {r4-r7}
        0xE12FFF1E,  // bx    lr
    });
    // __kuser_get_tls: the thread pointer, the register bionic's own __get_tls
    // reads.
    put(0xffff0fe0, {0xEE1D0F70 /* mrc p15, 0, r0, c13, c0, 3 */, 0xE12FFF1E /* bx lr */});
    // __kuser_helper_version: the highest helper this page implements.
    put(0xffff0ffc, {5});
    std::memcpy(arena.Ptr(kKuserPageAddr), page.data(), page.size() * sizeof(std::uint32_t));
    ARMBAT_LOG_INFO("Armbat",
                        "kernel helpers: barrier, cmpxchg and tls at 0x%08x",
                        kKuserPageAddr);
    return true;
}

// Resident memory of this process by mapping name, largest first, as
// "total=KiB name=KiB ..." from /proc/self/smaps. The guest arena is one
// mapping per protection run and is summed under one name. A soak whose memory
// climbs reads from this line which kind of memory it is: the host's malloc
// (scudo), the Java heap (dalvik-*), the GPU driver's, or the guest's own.
std::string ResidentByMapping(std::uintptr_t arena_begin, std::uintptr_t arena_end,
                              std::size_t top) {
    std::FILE* smaps = std::fopen("/proc/self/smaps", "re");
    if (smaps == nullptr) {
        return {};
    }
    std::unordered_map<std::string, unsigned long long> kib;
    unsigned long long total = 0;
    std::string current = "[anon]";
    char line[512];
    while (std::fgets(line, sizeof(line), smaps) != nullptr) {
        unsigned long long begin = 0;
        unsigned long long end = 0;
        int name_at = 0;
        if (std::sscanf(line, "%llx-%llx %*s %*s %*s %*s %n", &begin, &end, &name_at) == 2 &&
            name_at > 0) {
            if (begin >= arena_begin && end <= arena_end) {
                current = "[guest arena]";
                continue;
            }
            std::string name = line + name_at;
            while (!name.empty() && (name.back() == '\n' || name.back() == ' ')) {
                name.pop_back();
            }
            // A file's folder says nothing here; its name does.
            if (!name.empty() && name.front() == '/') {
                name = name.substr(name.find_last_of('/') + 1);
            }
            current = name.empty() ? "[anon]" : name;
            continue;
        }
        unsigned long long value = 0;
        if (std::strncmp(line, "Rss:", 4) == 0 && std::sscanf(line + 4, "%llu", &value) == 1) {
            kib[current] += value;
            total += value;
        }
    }
    std::fclose(smaps);
    std::vector<std::pair<std::string, unsigned long long>> sorted(kib.begin(), kib.end());
    std::sort(sorted.begin(), sorted.end(),
              [](const auto& a, const auto& b) { return a.second > b.second; });
    std::string text = "total=" + std::to_string(total);
    for (std::size_t i = 0; i < sorted.size() && i < top; ++i) {
        text += " " + sorted[i].first + "=" + std::to_string(sorted[i].second);
    }
    return text;
}

// Reads a whole file into memory. Used to inspect a library the guest brought
// along itself, which it may rewrite at any time: a mapping of such a file
// could lose its pages, a copy can not. The archive's own libraries are only
// ever replaced by rename and are mapped (MappedFile).
std::vector<unsigned char> ReadWholeFile(const std::string& path) {
    std::vector<unsigned char> bytes;
    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        return bytes;
    }
    struct stat info {};
    if (::fstat(fd, &info) != 0 || info.st_size <= 0) {
        ::close(fd);
        return bytes;
    }
    bytes.resize(static_cast<std::size_t>(info.st_size));
    std::size_t filled = 0;
    while (filled < bytes.size()) {
        const ssize_t count = ::read(fd, bytes.data() + filled, bytes.size() - filled);
        if (count < 0) {
            if (errno == EINTR) {
                continue;
            }
            break;
        }
        if (count == 0) {
            break;
        }
        filled += static_cast<std::size_t>(count);
    }
    ::close(fd);
    bytes.resize(filled);
    return bytes;
}

// `path` with the capital letters the container knows its folder by. Shared
// storage takes "android/obb" for "Android/obb" on every device, and Exient's
// engine (Angry Birds Go) writes each path in small letters before it opens
// it. The rules below compare letters, so its data file's path, given to it by
// its Java half, was taken for a new name on /sdcard and put inside the
// guest's folder a second time: the file was missing, and the game went on
// without it into a null pointer.
//
// Only the folders these rules know are written anew: the guest's own shared
// folder, Android/data, Android/obb, Android/media and the package below them.
// The rest of a name is the file system's to compare.
std::string SharedStorageName(const std::string& path, const std::string& shared_root,
                              const std::string& package) {
    // Whether `path` goes on at `at` with the whole folder name(s) `names`.
    const auto goes_on = [&path](std::size_t at, std::string_view names) {
        return path.size() - at >= names.size() &&
               ::strncasecmp(path.c_str() + at, names.data(), names.size()) == 0 &&
               (path.size() - at == names.size() || path[at + names.size()] == '/');
    };
    for (const std::string_view root : {std::string_view(shared_root), std::string_view("/sdcard"),
                                        std::string_view("/storage/emulated/0"),
                                        std::string_view("/storage/self/primary")}) {
        if (root.empty() || !goes_on(0, root)) {
            continue;
        }
        std::string name = path;
        name.replace(0, root.size(), root);
        std::size_t at = root.size() + 1;
        if (at >= path.size() || !goes_on(at, "Android")) {
            return name;
        }
        name.replace(at, 7, "Android");
        at += 8;
        for (const std::string_view kind : {"data", "obb", "media"}) {
            if (at < path.size() && goes_on(at, kind)) {
                name.replace(at, kind.size(), kind);
                at += kind.size() + 1;
                if (!package.empty() && at < path.size() && goes_on(at, package)) {
                    name.replace(at, package.size(), package);
                }
                break;
            }
        }
        return name;
    }
    return path;
}

// Replaces a small text file in the container's own directory. The files that
// describe the emulated device to the guest are written this way: they are
// regenerated on every boot, so a stale one from an older container never lies
// about the core the JIT currently implements. The new text goes to a file of
// its own and is renamed over the old one: a slot process booting a second
// world writes these while the main process's guest may be reading them.
bool WriteTextFile(const std::string& path, const std::string& text) {
    const std::string temporary = path + ".tmp-" + std::to_string(::getpid());
    const int fd = ::open(temporary.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) {
        return false;
    }
    std::size_t written = 0;
    while (written < text.size()) {
        const ssize_t count = ::write(fd, text.data() + written, text.size() - written);
        if (count < 0) {
            if (errno == EINTR) {
                continue;
            }
            ::close(fd);
            ::unlink(temporary.c_str());
            return false;
        }
        written += static_cast<std::size_t>(count);
    }
    if (::close(fd) != 0 || ::rename(temporary.c_str(), path.c_str()) != 0) {
        ::unlink(temporary.c_str());
        return false;
    }
    return true;
}

}  // namespace

// The container whose contexts platform threads borrow. A thread-local context
// can outlive it only while the process tears down, and giving a slot back to a
// destroyed container would be a use-after-free. The pointer is opaque here
// because the implementation type is private to GuestContainer.
std::atomic<void*> g_context_owner{nullptr};

struct GuestContainer::Impl {
    ~Impl() {
        // Members go after this body, the arena last. Two kinds of host thread
        // still use them: the watchdog, and the host thread of a guest thread
        // that has exited -- the guest's pthread_join returns at the futex wake
        // in FinishThread, while its host thread still hands back its monitor
        // slot and releases its machine and JIT. A runner that tears the
        // container down right after the join freed both under them (the
        // signals test's SIGSEGV after its last PASS).
        {
            const std::lock_guard lock(watchdog_mutex);
            stopping = true;
        }
        watchdog_cv.notify_all();
        if (watchdog.joinable()) {
            watchdog.join();
        }
        {
            std::unique_lock lock(host_threads_mutex);
            const bool drained = host_threads_cv.wait_for(
                lock, std::chrono::seconds(5), [this] { return exiting_threads == 0; });
            if (!drained || host_threads != 0) {
                // A thread still in guest code is ended only by the process,
                // and its machine runs on the arena: this teardown is unsafe.
                ARMBAT_LOG_ERROR("Armbat",
                                 "teardown: %u guest threads still running, %u still exiting",
                                 host_threads - exiting_threads, exiting_threads);
            }
        }
        // The live-thread table holds plain pointers, and the signal resend
        // loop, kill() and the ptrace code walk it from their own threads. The
        // main machine and the platform threads' machines stay registered for
        // the process's life, so they leave the table here, before the members
        // that own them go: a walk that ran after that read a freed machine
        // (host SIGSEGV at 0x38, HasPendingSignal on a null impl, in 2 of 5
        // THROWBACK32_RUN_TEARDOWN runs). The table's lock makes the removal
        // wait out a walk in progress.
        // The signal redirect reads `attached` under its lock from inside a
        // walk of that table, so it goes first, and the table is left with the
        // context lock released.
        SetGuestSignalRedirect(nullptr);
        if (machine != nullptr) {
            UnregisterLiveGuestThread(*machine);
        }
        {
            std::vector<std::shared_ptr<A32Machine>> attached_machines;
            {
                const std::lock_guard lock(context_mutex);
                attached_machines = attached;
            }
            for (const auto& attached_machine : attached_machines) {
                UnregisterLiveGuestThread(*attached_machine);
            }
        }
        {
            const std::lock_guard lock(spawned_mutex);
            for (const auto& child : spawned) {
                UnregisterLiveGuestThread(*child);
            }
        }
        g_context_owner.store(nullptr, std::memory_order_release);
        SetGuestPathTrace(nullptr);
    }

    bool Start(std::string* error) {
        if (ready) {
            return true;
        }
        g_context_owner.store(this, std::memory_order_release);
        main_tid = ::gettid();
        if (!arena.Ok()) {
            *error = arena.Error() != nullptr ? arena.Error() : "cannot reserve the arena";
            return false;
        }
        if (!arena.Map(kTrapAddr, 0x1000) || !arena.Map(kMainStackAddr, kMainStackSize) ||
            !arena.Map(kDataAddr, 0x1000)) {
            *error = "cannot map the trap page, the stack or the data page";
            return false;
        }
        std::memcpy(arena.Ptr(kTrapAddr), &kHaltInstruction, sizeof(kHaltInstruction));
        if (!InstallKernelHelpers(arena)) {
            *error = "cannot map the kernel helper page";
            return false;
        }

        // The crash handler is installed before the first Jit exists. dynarmic
        // puts its own SIGSEGV handler on top when a Jit is built -- fastmem
        // needs it to catch an access to a page the container never committed
        // and recompile that site for the callback path -- and it chains to
        // whatever was installed before it. Ours therefore stays the last word
        // on a real host crash while a fastmem miss is handled where it is
        // understood.
        InstallCrashHandler(nullptr);
        SetCrashArena(arena.Base(), arena.Size());
        A32Machine::Config machine_config;
        // THROWBACK32_NEON_GUEST_FPCR=0 turns off A32Machine::Config::neon_guest_fpcr
        // (on by default; it trades exact ARMv7 NEON denormal and NaN results
        // for speed), =1 turns it on.
        if (const char* env = std::getenv("THROWBACK32_NEON_GUEST_FPCR"); env != nullptr) {
            if (std::strcmp(env, "0") == 0) {
                machine_config.neon_guest_fpcr = false;
            } else if (std::strcmp(env, "1") == 0) {
                machine_config.neon_guest_fpcr = true;
            }
        }
        machine = std::make_unique<A32Machine>(arena, std::move(machine_config));
        SetCrashMachine(machine.get());
        machine->SetSp(kMainStackAddr + kMainStackSize - 64);
        machine->SetReturnTrap(kTrapAddr);

        heap = std::make_unique<GuestHeap>(arena, kHeapBase, kHeapSize);
        std::string heap_error;
        if (!heap->Init(&heap_error)) {
            *error = "heap: " + heap_error;
            return false;
        }

        hle = std::make_unique<HleRegistry>(*machine, arena, kStubAddr);
        RegisterStandardFunctions(*hle);
        heap->RegisterFunctions(*hle);

        stdio = std::make_unique<GuestStdio>(*hle);
        std::string stdio_error;
        if (!stdio->Install(&stdio_error)) {
            *error = "stdio: " + stdio_error;
            return false;
        }

        threads = std::make_unique<GuestPthread>(*hle);
        std::uint32_t thread_pointer = 0;
        std::string pthread_error;
        GuestThreadConfig thread_config;
        thread_config.stack_base = kThreadStackBase;
        thread_config.stack_size = kThreadStackSize;
        thread_config.stack_count = kThreadStackCount;
        thread_config.main_machine = machine.get();
        if (!threads->Install(thread_config, &thread_pointer, &pthread_error)) {
            *error = "pthread: " + pthread_error;
            return false;
        }
        machine->SetTlsBase(thread_pointer);

        // Signal delivery has to exist before the first guest thread does: the
        // guest's collectors and runtimes stop threads with pthread_kill from
        // the moment they initialize, and the main thread is one of the threads
        // they stop.
        InitGuestSignals(arena);
        machine->SetSafePointHandler(&DeliverGuestSignals);
        RegisterLiveGuestThread(*machine);

        libc = std::make_unique<GuestLibc>(*hle, *heap);
        std::string libc_error;
        if (!libc->Install(&libc_error)) {
            *error = "libc: " + libc_error;
            return false;
        }

        loader = std::make_unique<Elf32Loader>(arena);
        AddSystemLibraries(*loader);
        dynamic = std::make_unique<DynamicLoader>(*machine, arena, *loader, kDlopenBase);
        dynamic->RegisterFunctions(*hle);

        loader->SetImportResolver([this](std::string_view name) {
            if (const std::uint32_t address = dynamic->Resolve(name); address != 0) {
                return address;
            }
            return hle->Resolve(name);
        });

        // Before the archive: its C++ runtime resolves `_Unwind_*` when the image
        // is mapped, and the only implementation available is this one.
        std::string unwind_error;
        if (dynamic->OpenEmbedded(guest_unwind::kUnwindImage,
                                  sizeof(guest_unwind::kUnwindImage), "libarmbat_unwind.so",
                                  &unwind_error) == 0) {
            *error = "unwind: " + unwind_error;
            return false;
        }

        std::string hle_error;
        if (!hle->Prepare(&hle_error)) {
            *error = "hle: " + hle_error;
            return false;
        }

        kernel = std::make_unique<GuestKernel>(
            *machine, arena, KernelConfig{kMmapBase, kMmapEnd, kBrkBase, kBrkEnd});
        std::string kernel_error;
        if (!kernel->Prepare(&kernel_error)) {
            *error = "kernel: " + kernel_error;
            return false;
        }
        // A fault report names the files the guest opened last: a game that
        // reads a file it failed to open faults far from the open.
        SetGuestPathTrace([owned = kernel.get()] { return owned->RecentPaths(); });
        // bionic's pthread_create is a clone() syscall. Each guest thread gets a
        // host thread of its own, running its own machine over the same arena;
        // the kernel hands over the parent's register file and the child's own
        // stack and TLS.
        kernel->SetThreadSpawner([this](const GuestKernel::CloneStart& start) -> std::uint32_t {
            A32Machine::Config config = machine->Settings();
            config.processor_id = TakeProcessor();
            if (config.processor_id == 0) {
                ARMBAT_LOG_ERROR("Armbat", "clone: refused, all %zu guest threads exist",
                                 A32Machine::Config::kProcessorLimit - 1);
                return 0;
            }
            const auto building = std::chrono::steady_clock::now();
            auto child = std::make_shared<A32Machine>(arena, config);
            const std::int64_t built_us = std::chrono::duration_cast<std::chrono::microseconds>(
                std::chrono::steady_clock::now() - building).count();
            machine_build_us.fetch_add(built_us, std::memory_order_relaxed);
            child->SetTickBudget(kUnlimitedTicks);
            child->CopySvcHandlersFrom(*machine);
            child->CopySafePointHandlerFrom(*machine);
            child->SetReturnTrap(machine->ReturnTrap());
            {
                const std::lock_guard lock(spawned_mutex);
                spawned.push_back(child);
            }
            // clone() has to return the child's tid, so the parent waits for the
            // new thread to exist rather than for it to start working.
            auto tid_ready = std::make_shared<std::promise<std::uint32_t>>();
            std::future<std::uint32_t> tid = tid_ready->get_future();
            {
                const std::lock_guard lock(host_threads_mutex);
                ++host_threads;
            }
            std::thread([this, child, start, tid_ready, built_us]() mutable {
                const std::uint32_t self = static_cast<std::uint32_t>(::gettid());
                // Registered before clone() returns its tid: a signal the parent
                // sends at once (a collector's first stop) must find the thread.
                child->SetBlockedSignals(start.blocked_signals);
                armbat::RegisterLiveGuestThread(*child);
                kernel->PrepareThread(start);
                tid_ready->set_value(self);
                // A game that starts its threads one after another waits for
                // each. Two of these lines tell what the wait was: the machine,
                // the blocks copied in between, or neither.
                const Dynarmic::TranslationStats translated = Dynarmic::GetTranslationStats();
                ARMBAT_LOG_INFO("Armbat",
                                    "clone: tid=%u entry=0x%08x sp=0x%08x tls=0x%08x thumb=%d "
                                    "machine_us=%lld process_copied=%llu process_copy_us=%llu",
                                    self, start.entry, start.sp, start.tls, start.thumb ? 1 : 0,
                                    static_cast<long long>(built_us),
                                    static_cast<unsigned long long>(translated.shared_copied),
                                    static_cast<unsigned long long>(translated.shared_copy_ns / 1000));
                child->EnterClonedThread(start.regs, start.entry, start.sp, start.tls,
                                         start.thumb);
                armbat::UnregisterLiveGuestThread(*child);
                if (!child->LastError().empty()) {
                    ARMBAT_LOG_ERROR("Armbat", "thread %u: %s", self,
                                        child->LastError().c_str());
                } else {
                    ARMBAT_LOG_INFO("Armbat", "thread %u: exited", self);
                }
                {
                    const std::lock_guard lock(host_threads_mutex);
                    ++exiting_threads;
                }
                kernel->FinishThread();
                // The thread is gone: hand its exclusive-monitor slot back and
                // drop the container's reference, which is what releases the
                // machine with its JIT code cache. Without this a game that
                // replaces worker threads keeps every dead thread's translated
                // code resident and eventually runs out of monitor slots.
                {
                    const std::uint32_t processor = child->ProcessorId();
                    if (const auto monitor = child->Settings().exclusive_monitor) {
                        monitor->ClearProcessor(processor);
                    }
                    {
                        const std::lock_guard lock(spawned_mutex);
                        for (auto it = spawned.begin(); it != spawned.end(); ++it) {
                            if (it->get() == child.get()) {
                                spawned.erase(it);
                                break;
                            }
                        }
                    }
                    ReturnProcessor(processor);
                }
                // The thread may have called into the framework, which attaches
                // it to the Java runtime on first use.
                DetachHostThread();
                // The last use of the container: the machine and its JIT go
                // first, then teardown may proceed.
                child.reset();
                {
                    const std::lock_guard lock(host_threads_mutex);
                    --exiting_threads;
                    --host_threads;
                    host_threads_cv.notify_all();
                }
            }).detach();
            return tid.get();
        });

        jni = std::make_unique<JniBridge>(*owner);
        std::string jni_error;
        if (!jni->Prepare(&jni_error)) {
            *error = "jni: " + jni_error;
            return false;
        }

        ARMBAT_LOG_INFO("Armbat", "arena: base=%p size=0x%llx heap=0x%08x",
                            static_cast<void*>(arena.Base()),
                            static_cast<unsigned long long>(arena.Size()), kHeapBase);
        // A fault report names the platform calls that led to it; the registry
        // that records them is the one the guest world dispatches through.
        SetDiagnosticRegistry(hle.get());
        ready = true;

        // A guest call that never returns looks exactly like a healthy process
        // until the platform kills it, so say where it is every few seconds.
        watchdog = std::thread([this] {
            int ticks = 0;
            unsigned long long last_dispatches = 0;
            for (;;) {
                {
                    std::unique_lock lock(watchdog_mutex);
                    if (watchdog_cv.wait_for(lock, std::chrono::seconds(5),
                                             [this] { return stopping; })) {
                        return;
                    }
                }
                ++ticks;
                if (kernel != nullptr) {
                    kernel->DumpParkedFutexes();
                }
                std::string trail;
                const std::vector<std::string> calls = hle->RecentFunctions();
                const std::size_t begin = calls.size() > 40 ? calls.size() - 40 : 0;
                for (std::size_t i = begin; i < calls.size(); ++i) {
                    trail += calls[i];
                    trail += ' ';
                }
                // A process that is idle looks the same from here every five
                // seconds; only say so once a minute unless something happened.
                // The guest's own calls are what counts as something happening:
                // a guest that went quiet after init has stopped calling in,
                // while one still working keeps entering the kernel even when it
                // has nothing to say to the platform.
                const unsigned long long dispatches = kernel->Calls();
                const bool progressed = dispatches != last_dispatches;
                last_dispatches = dispatches;
                // Once a minute, where the process's memory is: a soak that
                // sees PSS climb needs to know whose memory climbs.
                if (ticks % 12 == 0) {
                    const auto arena_begin = reinterpret_cast<std::uintptr_t>(arena.Base());
                    const struct mallinfo host = ::mallinfo();
                    ARMBAT_LOG_INFO(
                        "Armbat", "mem: rss_kib %s; host_malloc_kib=%zu guest_heap_kib=%u %s",
                        ResidentByMapping(arena_begin, arena_begin + arena.Size(), 10).c_str(),
                        static_cast<std::size_t>(host.uordblks) / 1024, heap->InUse() / 1024,
                        jni != nullptr ? jni->MemoryNote().c_str() : "");
                }
                if (!progressed && ticks % 12 != 0) {
                    continue;
                }
                ARMBAT_LOG_INFO("Armbat", "guest: calls=%llu imports: %s", dispatches,
                                    trail.c_str());
                // The first quiet tick carries the paths the guest asked for
                // last: an init that stopped usually stopped on a file.
                if (!progressed) {
                    const std::string paths = kernel->RecentPaths();
                    if (!paths.empty()) {
                        ARMBAT_LOG_INFO("Armbat", "guest paths:%s",
                                            paths.c_str());
                    }
                }
                const std::string graphics = GraphicsCallSummary();
                if (!graphics.empty()) {
                    ARMBAT_LOG_INFO("Armbat", "gfx counts: %s",
                                        graphics.c_str());
                }
                for (const std::string& tail : hle->ThreadTails(6)) {
                    ARMBAT_LOG_INFO("Armbat", "thread %s", tail.c_str());
                }
                const char* main_hle = machine->HleCallName();
                ARMBAT_LOG_INFO("Armbat",
                                    "guest pc=0x%08x hle=%s busy=%d halt=%s syscall=%u calls=%llu",
                                    machine->Reg(15), main_hle != nullptr ? main_hle : "-",
                                    machine->Busy() ? 1 : 0,
                                    machine->LastHaltReasonName().c_str(), machine->LastSyscall(),
                                    static_cast<unsigned long long>(machine->SyscallCount()));
                if (machine->Busy()) {
                    // Same rule as a fault report: only words that sit behind a
                    // call are frames, so the line names the chain instead of
                    // every pointer the stack happens to hold.
                    const std::uint32_t sp = machine->Reg(13);
                    std::string frames;
                    int named = 0;
                    for (std::uint32_t address : machine->GuestReturnAddresses(sp, 0x1000)) {
                        frames += " " + armbat::DescribeGuestAddress(address);
                        if (++named == 16) {
                            break;
                        }
                    }
                    ARMBAT_LOG_INFO("Armbat", "main frames:%s",
                                        frames.c_str());
                }
                for (const std::string& location : GuestThreadLocations()) {
                    ARMBAT_LOG_INFO("Armbat", "guest %s", location.c_str());
                }
                RequestGuestSample();
                machine->SampleNow();
            }
        });
        return true;
    }

    // With the bionic runtime the guest owns its own stack frames from the boot
    // program onward, so a host-initiated call must never reset them: CallNested
    // runs on a nested JIT and leaves the boot frame intact.
    std::uint32_t Invoke(std::uint32_t function, std::initializer_list<std::uint32_t> args) {
        if (bionic) {
            return machine->CallNested(function, args);
        }
        return machine->CallFunction(function, args);
    }

    // A distinct exclusive-monitor slot per guest thread. Threads that exit hand
    // theirs back, so a game that re-creates workers does not exhaust them. The
    // slot comes back at the end of a thread's exit: when short threads start
    // faster than old ones finish exiting, the new one waits for a slot. 0 (the
    // main machine's) when none comes; the monitor does not check its bounds.
    std::uint32_t TakeProcessor() {
        std::unique_lock lock(processor_mutex);
        if (free_processors.empty()) {
            if (next_processor_id < A32Machine::Config::kProcessorLimit) {
                return next_processor_id++;
            }
            if (!processor_cv.wait_for(lock, std::chrono::seconds(2),
                                       [this] { return !free_processors.empty(); })) {
                return 0;
            }
        }
        const std::uint32_t processor = free_processors.back();
        free_processors.pop_back();
        return processor;
    }

    void ReturnProcessor(std::uint32_t processor) {
        // Notified under the lock: teardown may follow the last exit at once.
        const std::lock_guard lock(processor_mutex);
        free_processors.push_back(processor);
        processor_cv.notify_one();
    }

    // Makes the Thumb function at `from`, which no guest code has run yet, a jump
    // to `to`: `ldr pc, [pc]` and the address, on a word boundary.
    void SendToShim(std::uint32_t from, std::uint32_t to) {
        if ((from & 1) == 0 || to == 0) {
            return;
        }
        std::uint32_t code = from & ~1u;
        const std::uint32_t page = code & ~static_cast<std::uint32_t>(arena.PageSize() - 1);
        // The next page is only ours to touch when the jump reaches into it.
        const std::uint32_t end = ((code + 3) & ~3u) + 8;
        const std::size_t size = (end - page > arena.PageSize() ? 2 : 1) * arena.PageSize();
        if (::mprotect(arena.Ptr(page), size, PROT_READ | PROT_WRITE) != 0) {
            return;
        }
        if ((code & 2) != 0) {
            const std::uint16_t nop = 0xBF00;
            std::memcpy(arena.Ptr(code), &nop, sizeof(nop));
            code += 2;
        }
        const std::uint32_t jump[2] = {0xF000F8DFu, to};
        std::memcpy(arena.Ptr(code), jump, sizeof(jump));
        ::mprotect(arena.Ptr(page), size, PROT_READ);
    }

    // Real guest threads whose only job is to lend their stack and their TLS
    // block to platform threads: an ART thread has both, but they are the
    // host's, and ARM code cannot use them. Created through bionic's own
    // pthread_create -- not through an import the loader might answer with the
    // platform table -- so what they own is what the guest's libc made.
    void StartGuestContexts() {
        if (context_count != 0) {
            return;
        }
        std::string error;
        const std::uint32_t base = dynamic->OpenEmbedded(
            guest_attach::kAttachImage, sizeof(guest_attach::kAttachImage), "libarmbat_attach.so",
            &error);
        if (base == 0) {
            ARMBAT_LOG_ERROR("Armbat", "contexts: %s", error.c_str());
            return;
        }
        const std::uint32_t lender = dynamic->Resolve("armbat_lender");
        const std::uint32_t libc = bionic->Dlopen("libc.so", 2 /*RTLD_NOW*/);
        const std::uint32_t create =
            libc != 0 ? bionic->Dlsym(libc, "pthread_create") : 0;
        const std::uint32_t attr_init =
            libc != 0 ? bionic->Dlsym(libc, "pthread_attr_init") : 0;
        const std::uint32_t attr_detach =
            libc != 0 ? bionic->Dlsym(libc, "pthread_attr_setdetachstate") : 0;
        if (lender == 0 || create == 0 || attr_init == 0 || attr_detach == 0) {
            ARMBAT_LOG_ERROR("Armbat",
                             "contexts: lender=0x%08x pthread_create=0x%08x "
                             "pthread_attr_init=0x%08x pthread_attr_setdetachstate=0x%08x",
                             lender, create, attr_init, attr_detach);
            return;
        }
        if (!arena.Map(kWorkerJobsAddr, 0x1000)) {
            ARMBAT_LOG_ERROR("Armbat", "contexts: cannot map the slots");
            return;
        }
        auto* contexts = reinterpret_cast<WorkerContext*>(arena.Ptr(kWorkerJobsAddr));
        std::memset(contexts, 0, 0x1000);
        const std::uint32_t attr = kWorkerJobsAddr + kWorkerAttr;
        std::uint32_t attr_answer = Invoke(attr_init, {attr});
        if (attr_answer == 0) {
            attr_answer = Invoke(attr_detach, {attr, 1 /*PTHREAD_CREATE_DETACHED*/});
        }
        if (attr_answer != 0) {
            ARMBAT_LOG_ERROR("Armbat", "contexts: detached attributes failed, %d",
                             static_cast<int>(attr_answer));
            return;
        }
        const auto making = std::chrono::steady_clock::now();
        const std::int64_t built_before = machine_build_us.load(std::memory_order_relaxed);
        int started = 0;
        for (std::uint32_t i = 0; i < kWorkerSlots; ++i) {
            const std::uint32_t context = kWorkerJobsAddr + i * sizeof(WorkerContext);
            contexts[i].create = create;
            contexts[i].attr = attr;
            const std::uint32_t answer = Invoke(
                create, {context + static_cast<std::uint32_t>(offsetof(WorkerContext, thread)),
                         attr, lender, context});
            if (static_cast<std::int32_t>(answer) != 0) {
                ARMBAT_LOG_ERROR("Armbat",
                                    "contexts: pthread_create failed, %d", static_cast<int>(answer));
                break;
            }
            ++started;
        }
        contexts_addr = kWorkerJobsAddr;
        // The lender publishes its pointers from its own thread, so a context is
        // only usable once it says so.
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        int ready = 0;
        while (ready < started && std::chrono::steady_clock::now() < deadline) {
            ready = 0;
            for (int i = 0; i < started; ++i) {
                if (__atomic_load_n(&contexts[i].ready, __ATOMIC_ACQUIRE) != 0) {
                    ++ready;
                }
            }
            if (ready < started) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        }
        context_count = ready;
        {
            const std::lock_guard lock(context_mutex);
            free_contexts.clear();
            for (int i = 0; i < context_count; ++i) {
                free_contexts.push_back(i);
            }
        }
        // A collector stops a thread through its pthread, which for a platform
        // thread running guest code is the lender's: the signal is meant for
        // the machine borrowing that context.
        SetGuestSignalRedirect([this](A32Machine& target) -> A32Machine* {
            if (target.EntryGated()) {
                return nullptr;  // a borrower itself
            }
            const std::uint32_t tls = target.TlsBase();
            const std::lock_guard lock(context_mutex);
            for (const auto& borrower : attached) {
                if (borrower->TlsBase() == tls) {
                    return borrower.get();
                }
            }
            return nullptr;
        });
        ARMBAT_LOG_INFO("Armbat",
                            "contexts: %d guest threads at 0x%08x in %lld ms, %lld ms of it building machines",
                            context_count, contexts_addr,
                            static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                std::chrono::steady_clock::now() - making).count()),
                            static_cast<long long>(
                                (machine_build_us.load(std::memory_order_relaxed) - built_before) / 1000));
    }

    // A machine for a platform thread, built on a lent context. Its own machine
    // is what keeps two platform threads from re-entering one, and the lent
    // stack and TLS are what make its ARM frames legal. Null when every
    // exclusive-monitor slot is taken.
    A32Machine* AttachMachine(std::uint32_t tls, std::uint32_t sp) {
        A32Machine::Config config = machine->Settings();
        config.processor_id = TakeProcessor();
        if (config.processor_id == 0) {
            return nullptr;
        }
        auto attached_machine = std::make_shared<A32Machine>(arena, config);
        attached_machine->SetTickBudget(kUnlimitedTicks);
        attached_machine->CopySvcHandlersFrom(*machine);
        attached_machine->CopySafePointHandlerFrom(*machine);
        // Between its calls the platform thread is in Java, where nothing
        // takes a signal; a proxy does, behind this gate.
        attached_machine->EnableEntryGate(&StartGuestSignalProxy);
        attached_machine->SetReturnTrap(machine->ReturnTrap());
        attached_machine->SetTlsBase(tls);
        attached_machine->SetSp(sp);
        A32Machine* result = attached_machine.get();
        // The watchdog reports what a parked guest thread was doing; a machine
        // that a platform thread runs is one of those threads for as long as the
        // process lives, so it is registered and never handed back.
        RegisterLiveGuestThread(*result);
        {
            const std::lock_guard lock(context_mutex);
            attached.push_back(std::move(attached_machine));
        }
        return result;
    }

    // The machine this platform thread runs guest code on: a context of its own,
    // built on the stack and TLS of a parked guest thread. Null when every
    // context is taken, which the caller reports instead of running the call on
    // a machine another thread is using.
    A32Machine* AttachHere(int* slot) {
        *slot = -1;
        if (context_count == 0) {
            return nullptr;
        }
        auto* contexts = reinterpret_cast<WorkerContext*>(arena.Ptr(contexts_addr));
        int index = -1;
        {
            const std::lock_guard lock(context_mutex);
            if (!free_contexts.empty()) {
                index = free_contexts.back();
                free_contexts.pop_back();
            }
        }
        if (index < 0 || index >= context_count) {
            ARMBAT_LOG_ERROR("Armbat",
                                "contexts: tid=%d needs one and all %d are taken", ::gettid(),
                                context_count);
            return nullptr;
        }
        const WorkerContext& context = contexts[index];
        A32Machine* attached_machine = AttachMachine(context.tls, context.sp);
        if (attached_machine == nullptr) {
            ARMBAT_LOG_ERROR("Armbat", "contexts: tid=%d refused, all %zu guest threads exist",
                             ::gettid(), A32Machine::Config::kProcessorLimit - 1);
            const std::lock_guard lock(context_mutex);
            free_contexts.push_back(index);
            return nullptr;
        }
        *slot = index;
        ARMBAT_LOG_INFO("Armbat",
                            "contexts: tid=%d took slot %d tls=0x%08x sp=0x%08x", ::gettid(),
                            index, context.tls, context.sp);
        return attached_machine;
    }

    // A platform thread that exits gives its context back. The machine is that
    // thread's alone -- nothing else ever ran on it -- so it is dropped with the
    // JIT code it translated. The thread data the borrower left in the lender's
    // bionic block (key values with the allocator's thread cache and emutls
    // blocks, thread_local destructors, errno) is given back the way a real
    // thread gives it back: the lender retires, its pthread_exit runs the
    // destructors and unmaps its stack, and the successor it started takes the
    // slot. Clearing the block instead dropped all of it without freeing any:
    // every Java thread that ever called a native leaked its thread cache.
    void ReleaseContext(int index, A32Machine* attached_machine) {
        armbat::UnregisterLiveGuestThread(*attached_machine);
        // A proxy may still be taking a signal on it; it is done with the
        // machine once the gate closes.
        attached_machine->CloseEntryGate();
        const std::uint32_t processor = attached_machine->ProcessorId();
        if (const auto monitor = attached_machine->Settings().exclusive_monitor) {
            monitor->ClearProcessor(processor);
        }
        {
            // From here a signal for the lender is the lender's again: its
            // destructors run on its own thread.
            const std::lock_guard lock(context_mutex);
            for (auto it = attached.begin(); it != attached.end(); ++it) {
                if (it->get() == attached_machine) {
                    attached.erase(it);
                    break;
                }
            }
        }
        ReturnProcessor(processor);
        if (index >= 0 && index < context_count && RetireLender(index)) {
            const std::lock_guard lock(context_mutex);
            free_contexts.push_back(index);
        }
    }

    // Asks the lender of `index` to exit and waits for the successor it starts
    // to publish its own block and stack. False, and the slot stays out of the
    // pool, when there is no successor.
    bool RetireLender(int index) {
        auto* contexts = reinterpret_cast<WorkerContext*>(arena.Ptr(contexts_addr));
        WorkerContext& context = contexts[index];
        const std::uint32_t old_tls = context.tls;
        // The lender's bionic block (TLS slot 1, pthread_internal_t) holds its
        // dlerror buffer, 0x4dc bytes in and 512 long. A borrower's failed
        // dlopen or dlsym writes its message there, and an app may keep
        // dlerror()'s pointer and read it from another thread later:
        // Facebook's dalvik-internal keeps the libart.so failure and logs it
        // from SigquitBasedANR seconds after the thread that failed has
        // exited. pthread_exit unmaps the whole block, so the page with a
        // message in it stays behind. A lender whose borrowers never failed a
        // dlopen (the buffer is still zero, as mmap made it) keeps nothing.
        constexpr std::uint32_t kDlerrorBuffer = 0x4dc;
        constexpr std::uint32_t kDlerrorBufferSize = 512;
        if (arena.IsMapped(old_tls + 4, 4)) {
            std::uint32_t thread = 0;
            std::memcpy(&thread, arena.Ptr(old_tls + 4), sizeof(thread));
            const std::uint32_t buffer = thread + kDlerrorBuffer;
            if (thread != 0 && arena.IsMapped(buffer, kDlerrorBufferSize) &&
                *reinterpret_cast<const char*>(arena.Ptr(buffer)) != '\0') {
                kernel->Memory().KeepOnUnmap(buffer, kDlerrorBufferSize);
                static std::atomic<int> kept{0};
                if (kept.fetch_add(1, std::memory_order_relaxed) < 20) {
                    char message[61] = {};
                    std::memcpy(message, arena.Ptr(buffer), sizeof(message) - 1);
                    ARMBAT_LOG_INFO("Armbat",
                                    "contexts: slot %d keeps its dlerror buffer at 0x%08x "
                                    "(\"%s\")",
                                    index, buffer, message);
                }
            }
        }
        __atomic_store_n(&context.ready, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&context.park, 1u, __ATOMIC_RELEASE);
        ::syscall(SYS_futex, &context.park, FUTEX_WAKE, 1, nullptr, nullptr, 0);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        std::uint32_t ready = 0;
        while ((ready = __atomic_load_n(&context.ready, __ATOMIC_ACQUIRE)) == 0 &&
               std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(std::chrono::microseconds(200));
        }
        if (ready != 1) {
            ARMBAT_LOG_ERROR("Armbat", "contexts: slot %d lost: its lender %s", index,
                             ready == 0 ? "did not retire in 5 s" : "could not start a successor");
            return false;
        }
        ARMBAT_LOG_INFO("Armbat", "contexts: tid=%d gave slot %d back, lender tls=0x%08x -> 0x%08x",
                        ::gettid(), index, old_tls, context.tls);
        return true;
    }

    // The thread that started the container is the guest's main thread; when
    // another one goes on with it (GuestContainer::Boot), that one is.
    void AdoptMainThread() {
        if (main_tid == ::gettid()) {
            return;
        }
        ARMBAT_LOG_INFO("Armbat", "startup: tid=%d takes the guest over from boot thread %d",
                        ::gettid(), main_tid);
        AdoptLiveGuestThread(*machine);
        kernel->AdoptMainThread();
        main_tid = ::gettid();
    }

    bool StartBionic(const std::string& cache_dir, std::string* error) {
        if (bionic) {
            // A previous attempt may have built the sysroot and mapped the linker
            // without reaching the handshake. Retrying the whole world from a
            // half-initialized arena cannot work, so report the stale failure.
            if (!bionic->Booted()) {
                *error = "bionic boot did not complete";
                return false;
            }
            return true;
        }
        sysroot = std::make_unique<GuestSysroot>(GuestSysroot::DefaultDirectory(cache_dir));
        if (!sysroot->Materialize(error)) {
            return false;
        }

        armbat_root = cache_dir + "/armbat";
        app_lib_dir = armbat_root + "/app-libs";
        std::error_code library_error;
        std::filesystem::create_directories(app_lib_dir, library_error);
        // The guest asks the kernel what CPU it runs on, and the host's answers
        // describe an AArch64 core: a different architecture, the ARMv8 crypto
        // extensions and 32 advanced SIMD registers. An ARMv7 library that reads
        // them either refuses to start (Unity's loader requires the "neon" token
        // and HWCAP bit) or picks a vector path from a feature list the JIT does
        // not implement. The two files below describe the emulated core instead,
        // and are mapped over the kernel's own paths by the path mapper below.
        const int cores =
            std::clamp(static_cast<int>(std::thread::hardware_concurrency()), 1, 8);
        const std::string cpu_info_path = cache_dir + "/cpuinfo";
        const std::string cpu_topology_path = cache_dir + "/cpu-topology";
        if (!WriteTextFile(cpu_info_path, GuestCpuInfo(cores)) ||
            !WriteTextFile(cpu_topology_path, "0-" + std::to_string(cores - 1) + "\n")) {
            *error = "cannot write the guest cpu description";
            return false;
        }
        // The application's data directory. A guest that keeps its settings or
        // its saves writes to /data/data/<package>; the container answers that
        // path from the tree the shell chose instead of the real one, which it
        // cannot write. The shell points it at the guest's folder on the shared
        // storage; a caller that sets nothing (the headless selftest) gets the
        // container's private directory.
        if (data_root.empty()) {
            data_root = std::filesystem::path(cache_dir).parent_path().string() + "/files/guest";
        }
        std::error_code directory_error;
        std::filesystem::create_directories(data_root, directory_error);
        // The standard subdirectories exist on a device before an application
        // starts, and code that writes straight into one of them does not create
        // it first.
        for (const char* name : {"files", "cache", "obb", "shared_prefs", "databases"}) {
            std::filesystem::create_directories(data_root + "/" + name, directory_error);
        }
        // The real data directory the platform gave this process. An application's
        // Java code and its native code meet in the middle of a guest: Java reads
        // the paths the framework answers and hands them to native code, so those
        // absolute host paths arrive here as guest paths. They are already where
        // the file belongs; mapping them again would nest the guest tree inside
        // itself and put every save one directory deeper than its reader.
        const std::string app_dir = std::filesystem::path(cache_dir).parent_path().string();
        const std::string host_data_dir = app_dir + "/";
        // The platform has two spellings for this directory -- /data/user/0/<name>
        // and /data/data/<name> -- and a guest library may rewrite one into the
        // other before it opens a file the framework handed it; Unity does that
        // with its own archive path. The second spelling has to reach the
        // container's real files too, or the archive is invisible to the guest.
        // Only paths that exist there are answered that way: a guest's own
        // saves and settings keep landing in its tree under data_root.
        const std::string data_alias =
            "/data/data/" + std::filesystem::path(app_dir).filename().string() + "/";
        const std::string guest_package = package_name;
        const std::string guest_obb_root = obb_root;
        // The folder the guest's own /sdcard names, and the same path with the
        // separator the prefix tests need.
        const std::string guest_shared_root = shared_root;
        const std::string host_shared_dir =
            guest_shared_root.empty() ? std::string() : guest_shared_root + "/";
        kernel->SetPathMapper([this, host_data_dir, data_alias, cache_dir, cpu_info_path,
                               cpu_topology_path, guest_package, guest_obb_root,
                               guest_shared_root,
                               host_shared_dir](const std::string& given) -> std::string {
            const std::string path = SharedStorageName(given, guest_shared_root, guest_package);
            // A library name resolved through the guest's class loader lands in
            // the container's stand-in directory, whose files are 64-bit: a
            // guest that resolves a name itself and hands the path to its own
            // loader must get the armv7 library it actually is.
            // The per-package directory itself is the library directory too:
            // Gecko stats MOZ_ANDROID_LIBDIR, and an ENOENT there is a device
            // that has no libraries.
            const std::string stub_root = cache_dir + "/native-stubs/";
            if (path.compare(0, stub_root.size(), stub_root) == 0) {
                const std::string rest = path.substr(stub_root.size());
                const std::size_t slash = rest.find('/');
                return slash == std::string::npos ? app_lib_dir
                                                  : app_lib_dir + "/" + rest.substr(slash + 1);
            }
            // An installed app's own library folder: the copies the container loaded, so a full-path
            // dlopen finds the instance that is already there. Only files the container has.
            if (!native_library_dir.empty() &&
                path.compare(0, native_library_dir.size(), native_library_dir) == 0) {
                if (path.size() == native_library_dir.size()) {
                    return app_lib_dir;
                }
                if (path[native_library_dir.size()] == '/') {
                    std::string mapped = app_lib_dir + path.substr(native_library_dir.size());
                    std::error_code missing;
                    if (std::filesystem::exists(mapped, missing)) {
                        return mapped;
                    }
                }
            }
            if (path.compare(0, host_data_dir.size(), host_data_dir) == 0) {
                return ArchiveFile(path);
            }
            if (path.compare(0, data_alias.size(), data_alias) == 0) {
                std::string real = host_data_dir + path.substr(data_alias.size());
                std::error_code missing;
                if (std::filesystem::exists(real, missing)) {
                    return ArchiveFile(real);
                }
            }
            // The CPU the JIT emulates, not the one under the phone's heatsink.
            if (path == "/proc/cpuinfo") {
                return cpu_info_path;
            }
            for (const std::string_view topology : {"/sys/devices/system/cpu/present",
                                                    "/sys/devices/system/cpu/possible",
                                                    "/sys/devices/system/cpu/online"}) {
                if (path == topology) {
                    return cpu_topology_path;
                }
            }
            if (const auto host = sysroot->HostPath(path)) {
                return *host;
            }
            // A GPU driver the sysroot does not carry must be missing, not the
            // device's own file: a phone that still ships 32-bit libraries
            // would hand the guest its real Vulkan loader or a vendor driver,
            // which bypasses the HLE boundary. Engines probe libvulkan.so by
            // dlopen and fall back to GLES when the load fails, so Vulkan has
            // to be cleanly absent. Plain /system userland libraries still
            // reach the device as before.
            if (path.size() > 3 && path.compare(path.size() - 3, 3, ".so") == 0) {
                const std::size_t slash = path.rfind('/');
                const std::string_view base = std::string_view(path).substr(
                    slash == std::string::npos ? 0 : slash + 1);
                bool driver = false;
                for (const std::string_view partition :
                     {"/system/", "/vendor/", "/odm/", "/product/", "/system_ext/", "/apex/"}) {
                    if (path.compare(0, partition.size(), partition) != 0) {
                        continue;
                    }
                    // Everything on the driver partitions; on the others only
                    // the Vulkan loader.
                    driver = partition == "/vendor/" || partition == "/odm/" ||
                             base == "libvulkan.so";
                    break;
                }
                if (driver) {
                    return cache_dir + "/absent-platform-library";
                }
            }
            // The guest's /armbat tree, one host directory: the class loader
            // library path and LD_LIBRARY_PATH both name it, and the linker
            // resolves those through realpath(), which needs every component of
            // the path -- including the parent directory -- to exist.
            if (path == "/armbat") {
                return armbat_root;
            }
            constexpr std::string_view prefix = "/armbat/";
            if (path.compare(0, prefix.size(), prefix) == 0) {
                return armbat_root + "/" + path.substr(prefix.size());
            }
            for (const std::string_view data_prefix : {"/data/data/", "/data/user/0/"}) {
                if (path.compare(0, data_prefix.size(), data_prefix) == 0) {
                    const std::string rest = path.substr(data_prefix.size());
                    const std::size_t slash = rest.find('/');
                    return data_root +
                           (slash == std::string::npos ? std::string() : rest.substr(slash));
                }
            }
            // A guest's shared storage is the container's own folder inside the
            // device's: that is the root its Java half is told it has (see
            // GuestEnvironment), and its native half names the same files
            // through /sdcard, so both spellings have to end up in one tree. The
            // two Android/<kind>/<package> trees belong to the one application
            // that is running, so they land in its own folders there.
            //
            // A path that already points inside the tree is left alone: the
            // framework hands its Java half absolute host paths, and mapping
            // those again would nest the guest's tree inside itself.
            if (!guest_shared_root.empty()) {
                if (path == guest_shared_root ||
                    path.compare(0, host_shared_dir.size(), host_shared_dir) == 0) {
                    return path;
                }
                // The guest's Java half asked for its archive's canonical path.
                if (std::any_of(linked_archives.begin(), linked_archives.end(),
                                [&path](const auto& archive) { return archive.second == path; })) {
                    return path;
                }
                if (path == "/sdcard") {
                    return guest_shared_root;
                }
                for (const std::string_view shared :
                     {"/sdcard/", "/storage/emulated/0/", "/storage/self/primary/"}) {
                    if (path.compare(0, shared.size(), shared) != 0) {
                        continue;
                    }
                    const std::string rest = path.substr(shared.size());
                    if (!guest_package.empty()) {
                        for (const auto& [prefix, root] :
                             {std::pair{"Android/data/" + guest_package, data_root},
                              std::pair{"Android/obb/" + guest_package, guest_obb_root}}) {
                            if (root.empty() || rest.compare(0, prefix.size(), prefix) != 0) {
                                continue;
                            }
                            if (rest.size() == prefix.size() || rest[prefix.size()] == '/') {
                                return root + rest.substr(prefix.size());
                            }
                        }
                    }
                    return guest_shared_root + "/" + rest;
                }
            }
            return path;
        });
        // The guest's data tree is on shared storage: no socket nodes or FIFOs
        // there, and its paths are too long for sun_path. They live here.
        kernel->SetSocketDirectory(app_dir + "/sockets");
        kernel->SetFifoDirectory(app_dir + "/fifos");
        bionic = std::make_unique<BionicBoot>(*machine, arena);
        // The platform sets $TMPDIR to the application's cache directory; a
        // newer libc's tmpfile() writes there (runtime/guest/compat.c).
        bionic->SetTempDirectory(data_root + "/cache");
        kernel->SetExecutablePath("/system/bin/armbat_boot");
        kernel->SetBootReadyHandler([this](std::uint32_t api) { bionic->OnReady(api); });
        // A guest that quits ends its process, as on a device: the activity
        // goes with it instead of staying on a frozen frame. The log is
        // already flushed; host stdio may still hold the runner's own lines.
        kernel->SetExitGroupHandler([](int code) {
            FinishTranslations();
            std::fflush(nullptr);
            ::_exit(code);
        });
        const auto started = std::chrono::steady_clock::now();
        auto stamp = [&started](const char* what) {
            const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - started);
            ARMBAT_LOG_INFO("Armbat", "startup: %s at %lld ms", what,
                                static_cast<long long>(elapsed.count()));
        };
        // 32-bit bionic keeps 16 bits of a mutex owner's thread id and compares all 32 when it unlocks: with a
        // larger id its first recursive lock is never released, and the boot below would wait for itself.
        if (::gettid() > 0xffff) {
            *error = "thread id " + std::to_string(::gettid()) +
                     " is above 65535, the most 32-bit Android code can use (/proc/sys/kernel/pid_max is raised here)";
            return false;
        }
        if (!bionic->Boot(error)) {
            return false;
        }
        stamp("boot");
        // The platform libraries are not the device's: they are trampolines into
        // this table. Register the API implementations before the linker starts
        // resolving the application's imports through them.
        RegisterExtraFunctions(*hle);
        RegisterFastCalls(*hle);
        stamp("extra");
        SetGuestHeap(heap.get());
        SetGuestMemory(&kernel->Memory());
		SetGuestKernel(kernel.get());
        RegisterAndroidFunctions(*hle);
        stamp("android");
        RegisterGlesFunctions(*hle);
        stamp("gles");
        // The table was empty when the registry prepared before the boot, so the
        // stubs eglGetProcAddress hands out have to be written now that it is not.
        if (!hle->Prepare(error)) {
            return false;
        }
        stamp("stubs");
        // A native reached from a platform thread has nowhere to run until these
        // exist, and the archive reaches one as soon as it initializes.
        StartGuestContexts();
        stamp("contexts");
        return true;
    }

    GuestArena arena{GuestArena::kDefaultSize};
    std::unique_ptr<A32Machine> machine;
    std::unique_ptr<GuestHeap> heap;
    std::unique_ptr<HleRegistry> hle;
    std::unique_ptr<GuestStdio> stdio;
    std::unique_ptr<GuestPthread> threads;
    std::unique_ptr<GuestLibc> libc;
    std::unique_ptr<Elf32Loader> loader;
    std::unique_ptr<DynamicLoader> dynamic;
    std::unique_ptr<GuestApk> apk;
    GuestContainer* owner = nullptr;
    std::unique_ptr<GuestKernel> kernel;
    std::unique_ptr<JniBridge> jni;
    std::unique_ptr<GuestSysroot> sysroot;
    std::unique_ptr<BionicBoot> bionic;
    // The host directory behind the guest's /armbat: its libraries and nothing
    // else, so the guest tree is the only thing the link path reveals.
    std::string armbat_root;
    std::string app_lib_dir;
    // The archive's APKs whose paths are links, and what they led to at the
    // start: a game added by reference starts from a file elsewhere on the
    // shared storage (GameLinks.kt).
    std::vector<std::pair<std::string, std::string>> linked_archives;

    // `path`, or the file it leads to now when it is a linked archive. The
    // guest sees a plain file under the path it was given: its realpath()
    // would otherwise walk to the file through folders that name the guest's
    // own ones.
    std::string ArchiveFile(const std::string& path) const {
        for (const auto& [link, target] : linked_archives) {
            if (path == link) {
                std::error_code error;
                const std::filesystem::path now = std::filesystem::read_symlink(link, error);
                return error ? path : now.string();
            }
        }
        return path;
    }
    // The installer's library folder (SetNativeLibraryDir); empty in the container.
    std::string native_library_dir;
    // Libraries exporting JNI_OnLoad, in load order, waiting for the guest's
    // Java side to load them. The file name is what System.loadLibrary asks
    // for; the soname is what the image calls itself and the two differ (the
    // archive's libunity.so names itself libunity_proxy.so).
    std::vector<PendingOnLoad> on_load;
    // Archive libraries left unloaded at launch (see LoadApk): no Java entry
    // point, no native-activity entry, and nothing in the archive links against
    // them. The guest's Java side loads one by name (CallOnLoad), its native
    // side through its own dlopen, or nobody does: some are programs the
    // archive runs as a process, whose constructor is their whole main().
    // `path` is the file's path as a lasting guest string.
    struct DeferredLibrary {
        std::string file;
        std::string soname;
        std::uint32_t path = 0;
    };
    std::vector<DeferredLibrary> deferred;
    // Archive libraries that launch could not open or left closed, by file and
    // soname (LateLibraryPath).
    struct LateLibrary {
        std::string file;
        std::string soname;
    };
    std::vector<LateLibrary> late;
    bool draws_itself = false;  // DrawsItself
    bool libraries_loaded = false;  // LibrariesLoaded
    // Java_* entry points of the libraries the bionic path loaded, for the JNI
    // bridge to register with the host runtime.
    std::vector<GuestExport> bionic_exports;
    // Guest threads created by clone(). Each owns its machine; the machines stay
    // alive for as long as their thread runs, and the entry is dropped when the
    // thread exits so that the JIT code cache of a dead thread is released with
    // it.
    std::mutex spawned_mutex;
    std::vector<std::shared_ptr<A32Machine>> spawned;
    // Exclusive-monitor slots of threads that have exited. Every guest thread
    // needs a slot of its own, and a game that re-creates worker threads would
    // run out of them in a long session; they are handed back here instead.
    std::mutex processor_mutex;
    std::condition_variable processor_cv;
    std::uint32_t next_processor_id = 1;
    std::vector<std::uint32_t> free_processors;
    // Time spent building guest threads' machines, for the contexts line.
    std::atomic<std::int64_t> machine_build_us{0};
    // Host threads of clone()d guest threads that have not finished, and how
    // many of them are past the guest's exit (see ~Impl).
    std::mutex host_threads_mutex;
    std::condition_variable host_threads_cv;
    std::uint32_t host_threads = 0;
    std::uint32_t exiting_threads = 0;
    // The every-five-seconds status line; stopped and joined by ~Impl.
    std::thread watchdog;
    std::mutex watchdog_mutex;
    std::condition_variable watchdog_cv;
    bool stopping = false;

    // Guest contexts lent to platform threads: the stacks and TLS blocks of
    // guest threads that do nothing but park, plus the machines the container
    // builds on top of them. A platform thread takes one on its first native
    // call and keeps it while it lives, because the guest keeps state in it --
    // errno, the allocator's thread cache -- and a thread that swapped contexts
    // would lose it between two calls.
    std::uint32_t contexts_addr = 0;
    int context_count = 0;
    std::mutex context_mutex;
    // Slots that are free to lend. A platform thread takes one on its first
    // native call and hands it back when it exits: ART keeps a pool of Java
    // threads and drops them as the pool shrinks, and a context that a dead
    // thread still holds is one the next native call cannot have.
    std::vector<int> free_contexts;
    std::vector<std::shared_ptr<A32Machine>> attached;

    // The guest's main thread (AdoptMainThread).
    pid_t main_tid = 0;

    // Runs one ANativeActivity callback on the machine of the calling thread
    // and answers its r0.
    std::uint32_t CallActivity(int index, std::uint32_t callback,
                               const std::vector<std::uint32_t>& args, std::string* note);
    // The callback the archive put at `index` of its table, or 0.
    std::uint32_t ActivityCallback(int index);

    std::uint32_t native_activity = 0;
    // The guest's reference to the activity object, once the stand-in activity
    // has named itself: ANativeActivity.clazz.
    std::uint32_t activity_object = 0;
    std::uint32_t native_window = 0;
    std::uint32_t native_callbacks = 0;
    // The AInputQueue the archive was handed; the container's own object, only
    // ever passed back to it.
    std::uint32_t native_input_queue = 0;
    bool native_input_sent = false;
    // Handles the guest's own linker returned for the archive's libraries. The
    // HLE loader is empty on this path, so anything that has to look a symbol up
    // afterwards - ANativeActivity_onCreate above all - asks the guest.
    std::vector<std::uint32_t> bionic_handles;
    // Where /data/data/<package> lands on the host. Created once, before the
    // guest can write anything. Set from the shell when the guest's tree lives
    // on the shared storage, otherwise derived from the cache directory.
    std::string data_root;
    // Where /sdcard/Android/obb/<package> lands, and the package the archive
    // was built as: the two halves of the path mapping for expansion files.
    std::string obb_root;
    std::string package_name;
    // The folder the guest sees as the root of its shared storage, i.e. what
    // /sdcard names: the container's tree under the device's shared storage.
    std::string shared_root;
    bool ready = false;
};

GuestContainer::GuestContainer() : impl_(std::make_unique<Impl>()) {
    impl_->owner = this;
    // The audio engine calls back into the guest from a thread of its own, so
    // the container hands OpenSL ES a way to reach a guest context there.
    SetGuestCallRunner([this](std::uint32_t entry, const std::vector<std::uint32_t>& args) {
        std::uint32_t result = 0;
        std::uint32_t high = 0;
        return RunOnGuestThread(entry, args, &result, &high);
    });
    SetGuestCallResultRunner([this](std::uint32_t entry, const std::vector<std::uint32_t>& args,
                                    std::uint32_t* result) {
        std::uint32_t high = 0;
        return RunOnGuestThread(entry, args, result, &high);
    });
}

GuestContainer::~GuestContainer() {
    // That thread runs on the arena, so it has to be gone before the arena is.
    StopGuestCallThread();
    StopAaudioStreams();
    SetGuestCallRunner(nullptr);
    SetGuestCallResultRunner(nullptr);
	SetGuestKernel(nullptr);
}

bool GuestContainer::Start(std::string* error) {
    return impl_->Start(error);
}

bool GuestContainer::Started() const {
    return impl_->ready;
}

namespace {

// The path mapper tells host paths from guest ones by their absolute prefix
// and takes the app's data directory from the cache's parent. A relative cache
// ("cache" from throwback32-run) has an empty parent, so every guest path,
// /system/bin/armbat_boot included, went to the host unmapped and the linker
// could not stat its own executable.
std::string CacheDirectory(const std::string& cache_argument) {
    std::error_code absolute_error;
    std::filesystem::path cache_path =
        std::filesystem::absolute(cache_argument, absolute_error).lexically_normal();
    if (absolute_error) {
        cache_path = cache_argument;
    }
    if (cache_path.filename().empty() && cache_path.has_parent_path()) {
        cache_path = cache_path.parent_path();
    }
    return cache_path.string();
}

}  // namespace

bool GuestContainer::Boot(const std::string& cache_argument, std::string* error) {
    if (!impl_->Start(error)) {
        return false;
    }
    const std::string cache_dir = CacheDirectory(cache_argument);
    // Blocks an earlier run of this game translated, before the first guest
    // code: bionic's boot and the lent contexts run a few thousand of them.
    SaveTranslations(cache_dir + "/translations", impl_->package_name);
    return impl_->StartBionic(cache_dir, error);
}

void GuestContainer::SetGuestStorage(const std::string& data_root, const std::string& obb_root,
                                     const std::string& package_name,
                                     const std::string& shared_root) {
    impl_->data_root = data_root;
    impl_->obb_root = obb_root;
    impl_->package_name = package_name;
    impl_->shared_root = shared_root;
    // An app that runs as itself (the module) has the phone's own folder.
    SetGameDataFolder(!obb_root.empty() ? obb_root
                                        : "/storage/emulated/" + std::to_string(getuid() / 100000) +
                                              "/Android/obb/" + package_name);
}

void GuestContainer::SetNativeLibraryDir(const std::string& dir) {
    impl_->native_library_dir = dir;
}

A32Machine& GuestContainer::Machine() { return *impl_->machine; }
GuestArena& GuestContainer::Arena() { return impl_->arena; }
GuestHeap& GuestContainer::Heap() { return *impl_->heap; }
HleRegistry& GuestContainer::Imports() { return *impl_->hle; }
DynamicLoader& GuestContainer::Modules() { return *impl_->dynamic; }
Elf32Loader& GuestContainer::Loader() { return *impl_->loader; }
const GuestApk* GuestContainer::Apk() const { return impl_->apk.get(); }
JniBridge& GuestContainer::Jni() { return *impl_->jni; }

bool GuestContainer::RunOnGuestThread(std::uint32_t entry, const std::vector<std::uint32_t>& args,
                                      std::uint32_t* result, std::uint32_t* result_high) {
    Impl& impl = *impl_;
    // One guest context per platform thread, taken on its first native call and
    // kept while the thread lives: the guest keeps errno and the allocator's
    // thread cache in the TLS block, so a thread that swapped contexts would
    // lose them between calls. It is handed back on the thread's way out.
    struct ThreadContext {
        Impl* owner = nullptr;
        A32Machine* machine = nullptr;
        int slot = -1;
        ~ThreadContext() {
            if (machine != nullptr && owner != nullptr &&
                g_context_owner.load(std::memory_order_acquire) ==
                    static_cast<void*>(owner)) {
                owner->ReleaseContext(slot, machine);
            }
            machine = nullptr;
        }
    };
    thread_local ThreadContext mine;
    if (mine.owner != &impl) {
        // The container was rebuilt under this thread (a second archive opened
        // in the same process): the old context belongs to the old one.
        mine.owner = &impl;
        mine.machine = nullptr;
        mine.slot = -1;
    }
    if (mine.machine == nullptr) {
        int slot = -1;
        mine.machine = impl.AttachHere(&slot);
        if (mine.machine == nullptr) {
            return false;
        }
        mine.slot = slot;
    }
    A32Machine& target = *mine.machine;
    if (target.Executing()) {
        target.CallNested(entry, args);
    } else {
        target.CallFunction(entry, args);
    }
    *result = target.Reg(0);
    *result_high = target.Reg(1);
    return true;
}
const std::vector<GuestContainer::GuestExport>& GuestContainer::BionicExports() const {
    return impl_->bionic_exports;
}

std::uint32_t GuestContainer::FindExport(const std::string& name) {
    if (impl_->bionic == nullptr) {
        return 0;
    }
    for (const std::uint32_t handle : impl_->bionic_handles) {
        if (const std::uint32_t address = impl_->bionic->Dlsym(handle, name); address != 0) {
            return address;
        }
    }
    // Only a deferred library whose own table exports the name is opened:
    // opening the others would run constructors nobody asked for (the reason
    // they were deferred), and a libc name such as fflush is found through any
    // opened library's dependencies.
    for (auto library = impl_->deferred.begin(); library != impl_->deferred.end(); ++library) {
        const std::string path = impl_->app_lib_dir + "/" + library->file;
        const MappedFile image(path);
        const std::vector<std::string> names = ReadDynamicFunctionNames(image.data(), image.size());
        if (std::find(names.begin(), names.end(), name) == names.end()) {
            continue;
        }
        const std::string file = library->file;
        impl_->deferred.erase(library);
        const std::uint32_t handle = impl_->bionic->Dlopen(path, 2 /*RTLD_NOW*/);
        if (handle == 0) {
            ARMBAT_LOG_WARN("Armbat", "startup: %s: %s", file.c_str(),
                            impl_->bionic->LastError().c_str());
            return 0;
        }
        ARMBAT_LOG_INFO("Armbat", "startup: %s linked to find %s", file.c_str(), name.c_str());
        impl_->bionic_handles.push_back(handle);
        return impl_->bionic->Dlsym(handle, name);
    }
    return 0;
}

std::uint32_t GuestContainer::Impl::ActivityCallback(int index) {
    std::uint32_t callback = 0;
    if (native_callbacks != 0) {
        std::memcpy(&callback, arena.Ptr(native_callbacks + index * 4), sizeof(callback));
    }
    return callback;
}

std::uint32_t GuestContainer::Impl::CallActivity(int index, std::uint32_t callback,
                                                 const std::vector<std::uint32_t>& args,
                                                 std::string* note) {
    ARMBAT_LOG_INFO("Armbat", "native activity: callback %d enter 0x%08x",
                        index, callback);
    // The platform may deliver a callback while guest code is still on this
    // thread (a Java method the guest called reaches the host activity
    // lifecycle again), and a running Jit cannot be re-entered. The callback
    // belongs to the machine of the calling thread.
    A32Machine& target = CurrentGuestMachine() != nullptr ? *CurrentGuestMachine() : *machine;
    const bool nested = target.Executing();
    ARMBAT_LOG_INFO("Armbat",
                        "native activity: callback %d %s tid=%d current=%p machine=%p busy=%d owner=%d",
                        index, nested ? "nested" : "top level", ::gettid(),
                        static_cast<const void*>(CurrentGuestMachine()), static_cast<void*>(&target),
                        machine->Busy() ? 1 : 0, static_cast<int>(machine->BusyThread()));
    const std::uint32_t answer =
        nested ? target.CallNested(callback, args) : target.CallFunction(callback, args);
    char line[160];
    std::snprintf(line, sizeof(line), "native activity: callback %d at 0x%08x%s\n", index,
                  callback, target.LastError().c_str());
    *note = line;
    return answer;
}

std::string GuestContainer::NotifyNative(int index, std::uint32_t argument, bool has_argument) {
    const std::uint32_t callback = impl_->ActivityCallback(index);
    if (callback == 0) {
        return std::string();
    }
    std::vector<std::uint32_t> args{impl_->native_activity};
    if (has_argument) {
        args.push_back(argument);
    }
    std::string note;
    impl_->CallActivity(index, callback, args, &note);
    return note;
}

std::string GuestContainer::NotifyContentRect(const std::array<std::int32_t, 4>& rect) {
    constexpr int kOnContentRectChanged = 13;
    // const ARect*, which the platform keeps for the length of the call only.
    const std::uint32_t at = impl_->ActivityCallback(kOnContentRectChanged) != 0
                                 ? impl_->heap->Allocate(sizeof(rect))
                                 : 0;
    if (at == 0) {
        return std::string();
    }
    std::memcpy(impl_->arena.Ptr(at), rect.data(), sizeof(rect));
    std::string note = NotifyNative(kOnContentRectChanged, at, true);
    impl_->heap->Release(at);
    return note;
}

std::vector<std::uint8_t> GuestContainer::SaveNativeState() {
    constexpr int kOnSaveInstanceState = 2;
    // A state goes to the system in one Binder message, which cannot carry more.
    constexpr std::uint32_t kStateLimit = 1024 * 1024;
    std::vector<std::uint8_t> state;
    const std::uint32_t callback = impl_->ActivityCallback(kOnSaveInstanceState);
    const std::uint32_t size_at = callback != 0 ? impl_->heap->Allocate(sizeof(std::uint32_t)) : 0;
    if (size_at == 0) {
        return state;
    }
    std::uint32_t size = 0;
    std::memcpy(impl_->arena.Ptr(size_at), &size, sizeof(size));
    std::string note;
    // void* onSaveInstanceState(ANativeActivity*, size_t* outSize): a buffer
    // from the guest's malloc, which the platform frees once it is copied.
    const std::uint32_t buffer = impl_->CallActivity(
        kOnSaveInstanceState, callback, {impl_->native_activity, size_at}, &note);
    std::memcpy(&size, impl_->arena.Ptr(size_at), sizeof(size));
    impl_->heap->Release(size_at);
    if (buffer == 0) {
        return state;
    }
    if (size != 0 && size <= kStateLimit && impl_->arena.IsMapped(buffer, size)) {
        const auto* bytes = reinterpret_cast<const std::uint8_t*>(impl_->arena.Ptr(buffer));
        state.assign(bytes, bytes + size);
    }
    ARMBAT_LOG_INFO("Armbat", "native activity: %u bytes of state, %zu kept", size, state.size());
    A32Machine& target =
        CurrentGuestMachine() != nullptr ? *CurrentGuestMachine() : *impl_->machine;
    if (impl_->bionic != nullptr) {
        const std::uint32_t release = impl_->bionic->FreeEntry();
        target.Executing() ? target.CallNested(release, {buffer})
                           : target.CallFunction(release, {buffer});
    }
    return state;
}

std::string GuestContainer::SetNativeWindow(void* window) {
    if (window == nullptr) {
        if (impl_->native_window != 0) {
            const std::uint32_t previous = impl_->native_window;
            impl_->native_window = 0;
            std::string report = NotifyNative(10, previous, true);  // onNativeWindowDestroyed
            // windowCreated took this reference with ANativeWindow_fromSurface;
            // the platform's NativeActivity drops its own once the callback has
            // returned, and the guest never releases a window it was handed.
            ReleaseHostWindow(LookupHostHandle(previous));
            return report;
        }
        return std::string();
    }

    impl_->native_window = RegisterHostHandle(window);
    std::string report = NotifyNative(7, impl_->native_window, true);   // created
    report += NotifyNative(8, impl_->native_window, true);              // resized
    report += NotifyNative(9, impl_->native_window, true);              // redraw needed
    // The latest moment for the input queue. The platform hands it over before
    // the window, and both callers do so themselves (SetNativeInputQueue); a
    // queue that was already sent is not sent again.
    report += SetNativeInputQueue();
    return report;
}

std::string GuestContainer::SetNativeInputQueue() {
    if (impl_->native_input_queue == 0 || impl_->native_input_sent) {
        return std::string();
    }
    impl_->native_input_sent = true;
    return NotifyNative(11, impl_->native_input_queue, true);   // input queue created
}

void GuestContainer::SetActivityObject(std::uint32_t handle) { impl_->activity_object = handle; }

std::uint32_t GuestContainer::NativeWindow() const { return impl_->native_window; }

std::string GuestContainer::StartNativeActivity(const std::string& data_path, const std::string& entry_name,
                                                const std::vector<std::uint8_t>& saved_state) {
    std::string report;

    std::uint32_t entry = 0;
    // The archive's own libraries are loaded by the guest's linker on the
    // bionic path, where the HLE loader never saw them, so the entry point comes
    // from the guest's dlsym first.
    for (const std::uint32_t handle : impl_->bionic_handles) {
        entry = impl_->bionic != nullptr ? impl_->bionic->Dlsym(handle, entry_name) : 0;
        if (entry != 0) {
            break;
        }
    }
    for (const LoadedLibrary& library : impl_->dynamic->Libraries()) {
        if (entry != 0) {
            break;
        }
        const std::uint32_t symbol = impl_->dynamic->Symbol(library.base, entry_name);
        if (symbol != 0) {
            entry = symbol;
        }
    }
    if (entry == 0) {
        return "native activity: the archive exports no " + entry_name + "\n";
    }

    const auto allocate = [this](std::uint32_t size) { return impl_->heap->Allocate(size); };
    const auto write_word = [this](std::uint32_t at, std::uint32_t value) {
        std::memcpy(impl_->arena.Ptr(at), &value, sizeof(value));
    };
    const auto write_string = [&](const std::string& text) -> std::uint32_t {
        const std::uint32_t address = allocate(static_cast<std::uint32_t>(text.size() + 1));
        if (address != 0) {
            std::memcpy(impl_->arena.Ptr(address), text.c_str(), text.size() + 1);
        }
        return address;
    };

    // struct ANativeActivity, ten 32-bit fields, and its sixteen callbacks. The
    // callbacks are filled in by the archive itself during on_create; the
    // container only has to hand it writable memory.
    constexpr std::uint32_t kActivitySize = 40;
    constexpr std::uint32_t kCallbackCount = 16;
    const std::uint32_t activity = allocate(kActivitySize);
    const std::uint32_t callbacks = allocate(kCallbackCount * 4);
    if (activity == 0 || callbacks == 0) {
        return "native activity: out of guest memory\n";
    }
    std::memset(impl_->arena.Ptr(activity), 0, kActivitySize);
    std::memset(impl_->arena.Ptr(callbacks), 0, kCallbackCount * 4);

    // The platform hands a native activity its internal data directory, and that
    // is the only place its files can live. The shell points it at the guest's
    // tree on the shared storage, which is also what the guest's own context
    // answers for getFilesDir and getObbDir: a library that compares these paths
    // with the framework's must see the same strings.
    const std::string root =
        !data_path.empty() ? data_path
        : !impl_->data_root.empty()
            ? impl_->data_root
            : std::string("/data/data/") +
                  (impl_->package_name.empty() ? "dev.armbat" : impl_->package_name);
    const std::uint32_t internal_path = write_string(root + "/files");
    const std::uint32_t external_path = write_string(root + "/files");
    // The platform never leaves obbPath null: it points at the app's expansion
    // directory, empty or not. A guest that wraps every one of these fields in a
    // std::string throws on a null.
    const std::string obb = !impl_->obb_root.empty() ? impl_->obb_root : root + "/obb";
    const std::uint32_t obb_path = write_string(obb);

    write_word(activity + 0, callbacks);
    write_word(activity + 4, impl_->jni->GuestVm());
    write_word(activity + 8, impl_->jni->GuestEnv());
    write_word(activity + 12, impl_->activity_object);  // clazz
    write_word(activity + 16, internal_path);
    write_word(activity + 20, external_path);
    write_word(activity + 24, 24);  // sdkVersion
    write_word(activity + 28, 0);   // instance
    write_word(activity + 32, 1);   // asset manager: the HLE ignores the handle
    write_word(activity + 36, obb_path);

    ARMBAT_LOG_INFO("Armbat",
                        "native activity struct: callbacks=0x%08x vm=0x%08x env=0x%08x clazz=0x%08x "
                        "sdk=%d instance=0x%08x assets=0x%08x",
                        callbacks, impl_->jni->GuestVm(), impl_->jni->GuestEnv(),
                        impl_->activity_object, 24, 0, 1);

    impl_->native_activity = activity;
    impl_->native_callbacks = callbacks;

    // The archive copies a state it wants; the buffer lives for this call only.
    const auto saved_size = static_cast<std::uint32_t>(saved_state.size());
    const std::uint32_t saved = saved_size != 0 ? allocate(saved_size) : 0;
    if (saved != 0) {
        std::memcpy(impl_->arena.Ptr(saved), saved_state.data(), saved_size);
    }
    const std::uint32_t result = impl_->Invoke(entry, {activity, saved, saved != 0 ? saved_size : 0});
    if (saved != 0) {
        impl_->heap->Release(saved);
    }

    {
        std::uint32_t vm = 0;
        std::uint32_t env = 0;
        std::uint32_t instance = 0;
        std::memcpy(&vm, impl_->arena.Ptr(activity + 4), sizeof(vm));
        std::memcpy(&env, impl_->arena.Ptr(activity + 8), sizeof(env));
        std::memcpy(&instance, impl_->arena.Ptr(activity + 28), sizeof(instance));
        ARMBAT_LOG_INFO("Armbat",
                            "native activity after on_create: vm=0x%08x env=0x%08x instance=0x%08x",
                            vm, env, instance);

    }

    std::string table = "native activity: callbacks";
    for (int index = 0; index < 16; ++index) {
        std::uint32_t value = 0;
        std::memcpy(&value, impl_->arena.Ptr(callbacks + index * 4), sizeof(value));
        char cell[16];
        std::snprintf(cell, sizeof(cell), " %08x", value);
        table += cell;
    }
    ARMBAT_LOG_INFO("Armbat", "%s", table.c_str());

    // The platform hands a native activity its input queue: the glue keeps the
    // pointer and drives it from its own loop. The glue answers the callback by
    // waiting for its own thread to accept the queue, and during onCreate that
    // thread may still be starting the engine, so the pointer is only prepared
    // here. SetNativeInputQueue hands it over once the activity is resumed.
    impl_->native_input_queue = impl_->hle->AllocateData(8);
    // Each activity gets its own: a game closed with Back and opened again in
    // the same process otherwise never heard of its queue, and took no touch.
    impl_->native_input_sent = false;

    char line[192];
    std::snprintf(line, sizeof(line), "native activity: on_create 0x%08x returned 0x%08x (%s)\n",
                  entry, result, impl_->machine->LastError().c_str());
    report += line;
    return report;
}

std::string GuestContainer::DescribeAddress(std::uint32_t address) const {
    for (const LoadedLibrary& library : impl_->dynamic->Libraries()) {
        if (address < library.base || address >= library.base + library.image_size) {
            continue;
        }
        std::uint32_t nearest = 0;
        std::string name = "?";
        for (const auto& [symbol, value] : impl_->loader->Exports(library)) {
            if (value <= address && value >= nearest) {
                nearest = value;
                name = symbol;
            }
        }
        char line[512];
        std::snprintf(line, sizeof(line), "%s+0x%x in %s", library.soname.c_str(),
                      address - library.base, name.c_str());
        return line;
    }
    return "outside the loaded images";
}

namespace {

// System.loadLibrary takes the name without prefix and suffix; the mapped
// images are known by their file name. A native caller may hand over either
// form, and the soname is a third.
std::string LibraryFileName(const std::string& library) {
    std::string file = library;
    const std::size_t slash = file.find_last_of('/');
    if (slash != std::string::npos) {
        file = file.substr(slash + 1);
    }
    if (file.compare(0, 3, "lib") != 0) {
        file = "lib" + file;
    }
    if (file.size() < 3 || file.compare(file.size() - 3, 3, ".so") != 0) {
        file += ".so";
    }
    return file;
}

// A 32-bit little-endian ARM ELF file. Anything else -- an arm64 copy, the
// container's own stand-in, a truncated download -- is not the guest's.
bool IsArmElf(std::span<const std::uint8_t> image) {
    return image.size() >= 20 && image[0] == 0x7f && image[1] == 'E' && image[2] == 'L' &&
           image[3] == 'F' && image[4] == 1 /*ELFCLASS32*/ && image[5] == 1 /*ELFDATA2LSB*/ &&
           (image[18] | (image[19] << 8)) == 40 /*EM_ARM*/;
}

}  // namespace

bool GuestContainer::LibrariesLoaded() const {
    return impl_->libraries_loaded;
}

bool GuestContainer::DrawsItself() const {
    return impl_->draws_itself;
}

bool GuestContainer::IsArchiveCopy(const std::string& path) const {
    const MappedFile given(path);
    if (given.size() == 0) {
        return false;
    }
    const MappedFile own(impl_->app_lib_dir + "/" + path.substr(path.rfind('/') + 1));
    return own.size() == given.size() && std::memcmp(own.data(), given.data(), own.size()) == 0;
}

std::string GuestContainer::LateLibraryPath(const std::string& library) const {
    const std::string file = LibraryFileName(library);
    const auto named = [&](const auto& entry) {
        return entry.file == file || entry.soname == file || entry.soname == library;
    };
    const auto late = std::find_if(impl_->late.begin(), impl_->late.end(), named);
    const bool closed = late != impl_->late.end() ||
                        std::any_of(impl_->deferred.begin(), impl_->deferred.end(), named);
    if (closed && library.find('/') != std::string::npos && !IsArchiveCopy(library)) {
        if (const MappedFile given(library);
            IsArmElf({static_cast<const std::uint8_t*>(given.data()), given.size()})) {
            return library;
        }
    }
    return late != impl_->late.end() ? impl_->app_lib_dir + "/" + late->file : std::string();
}

bool GuestContainer::CallOnLoad(const std::string& library, std::uint32_t* version) {
    const std::string file = LibraryFileName(library);
    // Guest code runs on the thread that is loading the library (CallHere).
    auto run_here = [this](std::uint32_t function, std::uint32_t first, std::uint32_t second,
                           std::uint32_t* value) {
        return CallHere(function, first, second, value);
    };
    // A library left unloaded at launch is loaded now, as the platform does on
    // System.loadLibrary; its constructors run on this thread.
    for (auto lazy = impl_->deferred.begin(); lazy != impl_->deferred.end(); ++lazy) {
        if (lazy->file != file && lazy->soname != file && lazy->soname != library) {
            continue;
        }
        const Impl::DeferredLibrary wanted = *lazy;
        impl_->deferred.erase(lazy);
        std::uint32_t handle = 0;
        if (wanted.path == 0 || impl_->bionic == nullptr ||
            !run_here(impl_->bionic->DlopenEntry(), wanted.path, 2 /*RTLD_NOW*/, &handle) ||
            handle == 0) {
            ARMBAT_LOG_WARN("Armbat", "startup: %s requested, guest dlopen failed",
                            wanted.file.c_str());
        } else {
            ARMBAT_LOG_INFO("Armbat", "startup: %s linked on request, handle=0x%08x",
                            wanted.file.c_str(), handle);
        }
        break;
    }
    for (auto entry = impl_->on_load.begin(); entry != impl_->on_load.end(); ++entry) {
        if (entry->file != file && entry->soname != file && entry->soname != library) {
            continue;
        }
        const std::uint32_t vm = impl_->jni->GuestVm();
        std::uint32_t value = 0;
        if (!run_here(entry->entry, vm, 0, &value)) {
            return false;
        }
        // A refusing entry leaves the library unloaded on the platform, and the
        // next load tries it again: a caller that has set up the state the entry
        // reads by then gets a different answer. A successful one never runs a
        // second time.
        if (value != 0) {
            impl_->on_load.erase(entry);
        }
        if (version != nullptr) {
            *version = value;
        }
        return true;
    }
    return false;
}

bool GuestContainer::CallHere(std::uint32_t function, std::uint32_t first, std::uint32_t second,
                              std::uint32_t* value) {
    // Guest code runs on the thread that asked for it, the way an imported
    // native does: JNI_OnLoad (and a constructor) is guest code reached from
    // Java, and a platform thread has no ARM stack or TLS of its own. The boot
    // machine cannot stand in for it -- that thread may still be parked in the
    // boot program, and its registers and TLS belong to it alone.
    if (A32Machine* current = CurrentGuestMachine(); current != nullptr) {
        // A load issued by guest code that this call already runs: it nests
        // on that thread's machine, where the Java frame above it lives.
        if (current->Executing()) {
            current->CallNested(function, {first, second});
        } else {
            current->CallFunction(function, {first, second});
        }
        *value = current->Reg(0);
        return true;
    }
    std::uint32_t high = 0;
    return RunOnGuestThread(function, {first, second}, value, &high);
}

namespace {

// How deep OpenGuestFile follows DT_NEEDED names into the file's folder. Two
// files that need each other would otherwise open each other forever.
constexpr int kGuestFileDepth = 16;
thread_local int g_guest_file_depth = 0;

}  // namespace

bool GuestContainer::OpenGuestFile(const std::string& requested, GuestFile* out, std::string* error) {
    Impl& impl = *impl_;
    *out = GuestFile{};
    if (impl.bionic == nullptr || !impl.bionic->Booted()) {
        *error = "no guest linker";
        return false;
    }
    // The host reads the file against the process's working directory; the
    // guest's linker resolves a relative name against the guest's own, which
    // starts at "/". Both have to open the same file, so the guest gets the
    // absolute name. (Java's System.load already insists on one.)
    std::error_code absolute_error;
    const std::filesystem::path absolute = std::filesystem::absolute(requested, absolute_error);
    const std::string path =
        absolute_error ? requested : absolute.lexically_normal().string();
    const std::vector<unsigned char> image = ReadWholeFile(path);
    if (!IsArmElf(image)) {
        *error = path + " is not an ARMv7 ELF file";
        return false;
    }
    if (g_guest_file_depth >= kGuestFileDepth) {
        *error = path + ": dependencies nest deeper than " + std::to_string(kGuestFileDepth);
        return false;
    }
    // Strings for the guest's linker live in the guest's heap for the length of
    // the call: the boot machine's scratch page is not this thread's to use.
    auto guest_string = [&](const std::string& text) -> std::uint32_t {
        const auto size = static_cast<std::uint32_t>(text.size() + 1);
        std::uint32_t address = 0;
        if (!CallHere(impl.bionic->MallocEntry(), size, 0, &address) || address == 0 ||
            !impl.arena.IsMapped(address, size)) {
            return 0;
        }
        std::memcpy(impl.arena.Ptr(address), text.c_str(), size);
        return address;
    };
    auto release = [&](std::uint32_t address) {
        std::uint32_t ignored = 0;
        if (address != 0) {
            CallHere(impl.bionic->FreeEntry(), address, 0, &ignored);
        }
    };
    auto linker_error = [&]() -> std::string {
        std::uint32_t message = 0;
        if (!CallHere(impl.bionic->DlerrorEntry(), 0, 0, &message) || message == 0) {
            return "the linker gave no reason";
        }
        std::string text;
        for (std::uint32_t offset = 0; offset < 512 && impl.arena.IsMapped(message + offset, 1);
             ++offset) {
            const char ch = static_cast<char>(*impl.arena.Ptr(message + offset));
            if (ch == '\0') {
                break;
            }
            text.push_back(ch);
        }
        return text;
    };

    const std::uint32_t guest_path = guest_string(path);
    if (guest_path == 0) {
        *error = path + ": no guest context or guest memory on this thread";
        return false;
    }
    const std::size_t slash = path.find_last_of('/');
    const std::string folder = slash == std::string::npos ? std::string() : path.substr(0, slash);
    // The linker resolves a DT_NEEDED name against the libraries it already
    // has (the archive's, opened at launch) and its own search path. A name it
    // cannot find there is a sibling in the file's folder: SoLoader unpacks a
    // library and its dependencies side by side. Opening the sibling first,
    // by path, and trying again resolves the name the way that folder does on
    // a device. Only a name the linker reports missing is opened, so a library
    // the archive already loaded is never mapped a second time.
    std::uint32_t handle = 0;
    std::string reason;
    std::vector<std::string> opened_siblings;
    ++g_guest_file_depth;
    for (;;) {
        if (!CallHere(impl.bionic->DlopenEntry(), guest_path, 2 /*RTLD_NOW*/, &handle)) {
            reason = "no guest context on this thread";
            break;
        }
        if (handle != 0) {
            break;
        }
        reason = linker_error();
        // bionic: dlopen failed: library "libfoo.so" not found
        static constexpr std::string_view kMarker = "library \"";
        const std::size_t start = reason.find(kMarker);
        const std::size_t end =
            start == std::string::npos ? std::string::npos : reason.find('"', start + kMarker.size());
        if (end == std::string::npos || reason.find("not found", end) == std::string::npos) {
            break;
        }
        const std::string needed = reason.substr(start + kMarker.size(), end - start - kMarker.size());
        if (folder.empty() || needed.empty() || needed.find('/') != std::string::npos ||
            std::find(opened_siblings.begin(), opened_siblings.end(), needed) !=
                opened_siblings.end()) {
            break;
        }
        const std::string sibling = folder + "/" + needed;
        if (::access(sibling.c_str(), R_OK) != 0) {
            break;
        }
        GuestFile dependency;
        std::string dependency_error;
        if (!OpenGuestFile(sibling, &dependency, &dependency_error)) {
            reason = dependency_error;
            break;
        }
        opened_siblings.push_back(needed);
        ARMBAT_LOG_INFO("Armbat", "guest file: %s needs %s, opened from its folder", path.c_str(),
                        needed.c_str());
    }
    --g_guest_file_depth;
    release(guest_path);
    if (handle == 0) {
        *error = path + ": " + reason;
        return false;
    }
    out->handle = handle;

    // The entry points are looked up the way the platform does it: by name,
    // through the guest's dlsym on this handle. The names come from the file.
    auto lookup = [&](const std::string& name) -> std::uint32_t {
        const std::uint32_t guest_name = guest_string(name);
        std::uint32_t address = 0;
        if (guest_name != 0 &&
            !CallHere(impl.bionic->DlsymEntry(), handle, guest_name, &address)) {
            address = 0;
        }
        release(guest_name);
        return address;
    };
    out->on_load = lookup("JNI_OnLoad");
    for (const std::string& name : ReadDynamicFunctionNames(image.data(), image.size())) {
        if (name.rfind("Java_", 0) != 0) {
            continue;
        }
        if (const std::uint32_t address = lookup(name); address != 0) {
            out->exports.push_back(GuestExport{name, address});
        }
    }
    ARMBAT_LOG_INFO("Armbat", "guest file: %s handle=0x%08x %s natives=%zu", path.c_str(), handle,
                    out->on_load != 0 ? "JNI_OnLoad" : "-", out->exports.size());
    return true;
}

std::string GuestContainer::LoadApk(const std::string& apk_path, const std::string& cache_argument,
                                    std::uint32_t target_sdk, std::string* error,
                                    const std::vector<std::string>& split_paths) {
    const std::string cache_dir = CacheDirectory(cache_argument);
    std::string report = "apk: " + apk_path + "\n";

    auto apk_holder = std::make_unique<GuestApk>();
    GuestApk& apk = *apk_holder;
    std::string apk_error;
    if (!apk.Open(apk_path, &apk_error)) {
        *error = apk_error;
        return report + "open failed: " + apk_error + "\n";
    }
    // A split install: the libraries are in the ABI config split and an asset
    // pack may hold any folder of assets/. A split that cannot be read fails
    // the launch, as a broken install would: a game missing part of its data
    // dies later in a far less readable place.
    for (const std::string& split : split_paths) {
        if (!apk.AddSplit(split, &apk_error)) {
            *error = split + ": " + apk_error;
            return report + "split open failed: " + *error + "\n";
        }
    }
    if (!split_paths.empty()) {
        report += "splits: " + std::to_string(split_paths.size()) + "\n";
    }
    std::vector<std::string> archive_paths = split_paths;
    archive_paths.push_back(apk_path);
    impl_->linked_archives.clear();
    for (const std::string& path : archive_paths) {
        char resolved[PATH_MAX];
        if (::realpath(path.c_str(), resolved) != nullptr && path != resolved) {
            impl_->linked_archives.emplace_back(path, resolved);
        }
    }
    const std::vector<std::string> libraries = apk.NativeLibraries();
    report += "entries: " + std::to_string(apk.Entries().size()) + "\n";
    if (const GuestApk::Entry* dex = apk.Find("classes.dex")) {
        report += "classes.dex: " + std::to_string(dex->size / 1024) + " KB\n";
    }
    report += "arm32 libraries: " + std::to_string(libraries.size()) + "\n";
    if (libraries.empty()) {
        // Not a failure: plenty of applications are pure Java. The shell says so
        // instead of pretending the native side did anything. A build whose
        // native code is for another ABI only is a different case: it will fail
        // the moment it loads a library, so the report names what it carries.
        report += "no lib/armeabi-v7a or lib/armeabi entries\n";
        std::vector<std::string> other_abis;
        for (const GuestApk::Entry& entry : apk.Entries()) {
            if (entry.name.rfind("lib/", 0) != 0) {
                continue;
            }
            const std::size_t slash = entry.name.find('/', 4);
            if (slash == std::string::npos) {
                continue;
            }
            const std::string abi = entry.name.substr(4, slash - 4);
            if (std::find(other_abis.begin(), other_abis.end(), abi) == other_abis.end()) {
                other_abis.push_back(abi);
            }
        }
        if (!other_abis.empty()) {
            std::string list;
            for (const std::string& abi : other_abis) {
                list += (list.empty() ? "" : ", ") + abi;
            }
            report += "wrong build: native code only for " + list +
                      "; a 32-bit guest needs the armeabi-v7a build of this app\n";
            ARMBAT_LOG_WARN("Armbat", "apk: native code only for %s, none for armeabi-v7a: "
                                      "this is not a 32-bit build", list.c_str());
        }
        return report;
    }
    report += "abi: " + apk.AbiDirectory() + "\n";

    impl_->apk = std::move(apk_holder);
    SetGuestApk(impl_->apk.get());

#if ARMBAT_GUEST_RUNTIME_BIONIC
    if (!Boot(cache_dir, error)) {
        char line[192];
        std::snprintf(line, sizeof(line), "bionic: syscalls=%llu last=0x%x unimplemented=0x%x\n",
                      static_cast<unsigned long long>(impl_->kernel->Calls()),
                      impl_->machine->LastSyscall(),
                      impl_->kernel->LastUnimplemented());
        return report + line + "bionic: failed: " + *error + impl_->kernel->RecentPaths() + "\n";
    }
    impl_->AdoptMainThread();
    // A real device tells the process's linker which SDK the application
    // targets (the framework calls this on startup). Without it the linker
    // assumes its own API level and switches off every legacy behaviour: it
    // rejects ARMv5-era libraries with text relocations, and it stops repairing
    // DT_NEEDED entries that name an absolute path instead of a soname. Both
    // are the difference between "the archive's own library loads" and "has
    // text relocations".
    impl_->bionic->SetTargetSdk(target_sdk);
    report += impl_->bionic->Describe() + "\n";

    // Startup cost is the container's own problem: a phone kills an activity
    // whose main thread is busy for five seconds, and one number per step says
    // which step to attack.
    const auto launch_started = std::chrono::steady_clock::now();
    auto launch_stamp = [&launch_started](const char* what) {
        const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - launch_started);
        ARMBAT_LOG_INFO("Armbat", "startup: %s at %lld ms", what,
                            static_cast<long long>(elapsed.count()));
    };
    launch_stamp("booted");

    // The guest's own resolver asks netd, which a container does not have, so
    // the shim goes into the global symbol group before any application library
    // is mapped: the application's getaddrinfo() then finds it first, and a
    // server address a player typed resolves like it does on a phone. A missing
    // shim is not fatal -- it costs name lookups only.
    const std::uint32_t net_handle =
        impl_->bionic->Dlopen("/system/lib/libarmbat_net.so", 2 /*RTLD_NOW*/);
    if (net_handle == 0) {
        ARMBAT_LOG_WARN("Armbat", "resolve shim not loaded: %s",
                        impl_->bionic->LastError().c_str());
    } else if (impl_->bionic->Dlsym(net_handle, "getaddrinfo") == 0) {
        ARMBAT_LOG_WARN("Armbat", "network: resolver loaded but getaddrinfo is not exported");
    } else {
        ARMBAT_LOG_INFO("Armbat", "network: guest DNS resolver loaded and exported");
        SetGuestNetworkLookup(impl_->bionic->Dlsym(net_handle, "android_getaddrinfofornetwork"));
        // An import binds to the shim; code that asks dlsym for the name (Mono's
        // P/Invoke into "libc") gets libc's own function, which asks netd. That
        // one jumps to the shim.
        const std::uint32_t libc = impl_->bionic->Dlopen("libc.so", 2 /*RTLD_NOW*/);
        for (const char* name : {"getaddrinfo", "gethostbyname", "gethostbyname2",
                                 "gethostbyname_r", "gethostbyname2_r"}) {
            impl_->SendToShim(libc != 0 ? impl_->bionic->Dlsym(libc, name) : 0,
                              impl_->bionic->Dlsym(net_handle, name));
        }
    }

    // The guest libc's property calls answer "" when /property_contexts is
    // missing (Android 8+ keeps it elsewhere), and it lacks
    // __system_property_read_callback (Swappy imports it). This global library
    // answers them from the host's bionic, before any application library binds.
    if (impl_->bionic->Dlopen("/system/lib/libthrowback32_props.so", 2 /*RTLD_NOW*/) == 0) {
        ARMBAT_LOG_WARN("Armbat", "properties: libthrowback32_props.so not loaded: %s",
                        impl_->bionic->LastError().c_str());
    } else {
        ARMBAT_LOG_INFO("Armbat", "properties: host property library loaded");
    }

    // The guest libc is Android 7's. Libraries built for newer releases import
    // libc calls it lacks (getentropy, nl_langinfo, fdsan...); a strong one
    // stops the library loading. This global library has them, as bionic does.
    if (impl_->bionic->Dlopen("/system/lib/libthrowback32_compat.so", 2 /*RTLD_NOW*/) == 0) {
        ARMBAT_LOG_WARN("Armbat", "libc: libthrowback32_compat.so not loaded: %s",
                        impl_->bionic->LastError().c_str());
    } else {
        ARMBAT_LOG_INFO("Armbat", "libc: newer-libc library loaded");
    }

    // Throwback32 fast calls: global shims for memcpy & co. ("mem": long calls
    // done by the host) and sqrt/sqrtf ("math": one VSQRT instead of the
    // guest libm's software loop). THROWBACK32_FASTCALLS is a comma list of
    // "mem" and "math", or "none"; unset means both, which are exact (see
    // tests/speed/fastcalls.c). Loaded before any application library so the
    // application's imports bind here.
    {
        const char* env = std::getenv("THROWBACK32_FASTCALLS");
        const std::string wanted = "," + std::string(env != nullptr ? env : "mem,math") + ",";
        for (const char* group : {"mem", "math"}) {
            if (wanted.find("," + std::string(group) + ",") == std::string::npos) {
                continue;
            }
            const std::string path = std::string("/system/lib/libthrowback32_") + group + ".so";
            if (impl_->bionic->Dlopen(path, 2 /*RTLD_NOW*/) == 0) {
                ARMBAT_LOG_WARN("Armbat", "fast calls: %s not loaded: %s", group,
                                impl_->bionic->LastError().c_str());
            } else {
                ARMBAT_LOG_INFO("Armbat", "fast calls: %s on", group);
            }
        }
    }

    std::vector<GuestApk::ExtractedNative> extracted;
    std::string extract_error;
    // Where an import may have unpacked them already (GuestNatives.prepareLibrary).
    const std::string prepared =
        impl_->package_name.empty() || impl_->package_name.find('/') != std::string::npos
            ? std::string()
            : impl_->app_lib_dir + "-ahead/" + impl_->package_name;
    if (!apk.ExtractNativeLibraries(impl_->app_lib_dir, &extracted, &extract_error, prepared)) {
        *error = extract_error;
        return report + "bionic: extract failed: " + extract_error + "\n";
    }
    launch_stamp("libraries extracted");
    report += "bionic: app libraries " + std::to_string(extracted.size()) + "\n";
    impl_->on_load.clear();
    impl_->deferred.clear();
    impl_->late.clear();
    impl_->bionic_exports.clear();
    impl_->bionic_handles.clear();

    // Maps every name an archive library answers to: the name of its file and
    // the soname other images put in DT_NEEDED.
    std::unordered_map<std::string, std::size_t> by_name;
    for (std::size_t index = 0; index < extracted.size(); ++index) {
        by_name.emplace(extracted[index].file, index);
        by_name.emplace(extracted[index].soname, index);
    }
    // The archive-local dependencies of one library, by index.
    std::vector<std::vector<std::size_t>> dependencies(extracted.size());
    for (std::size_t index = 0; index < extracted.size(); ++index) {
        for (std::string needed : extracted[index].needed) {
            // Slug it Out names each library by the path it had on its maker's
            // computer; the guest's linker, too, looks only at the last part.
            needed.erase(0, needed.rfind('/') + 1);
            if (needed.rfind("libGLESv", 0) == 0 || needed == "libvulkan.so") {
                impl_->draws_itself = true;
            }
            const auto found = by_name.find(needed);
            if (found != by_name.end() && found->second != index) {
                dependencies[index].push_back(found->second);
            }
        }
    }
    // The dynamic function names of every library, read once.
    std::vector<std::vector<std::string>> functions(extracted.size());
    for (std::size_t index = 0; index < extracted.size(); ++index) {
        const MappedFile image(impl_->app_lib_dir + "/" + extracted[index].file);
        functions[index] = ReadDynamicFunctionNames(image.data(), image.size());
    }

    // An Apportable game (Objective-C brought to Android: The Blockheads, Slug
    // it Out) loads libv.so, then its Java side sets PACKAGE_CODE_PATH, HOME
    // and the like in the guest's environment (LibraryManager.initializeLibv),
    // then it loads the rest. libFoundation.so's constructor asks libv.so for
    // the first of these and copies the answer: opened at launch it copied a
    // null and the game died in strlen. So whatever needs that libv.so, itself
    // or through a sibling, stays closed until the Java side loads it.
    std::vector<char> after_java(extracted.size(), 0);
    std::vector<std::size_t> spread;
    for (std::size_t index = 0; index < extracted.size(); ++index) {
        const auto has = [&](const char* name) {
            return std::find(functions[index].begin(), functions[index].end(), name) != functions[index].end();
        };
        if (extracted[index].file == "libv.so" && has("JNI_OnLoad") && has("__wrap_strdup")) {
            spread.push_back(index);
        }
    }
    while (!spread.empty()) {
        const std::size_t base = spread.back();
        spread.pop_back();
        for (std::size_t index = 0; index < extracted.size(); ++index) {
            const std::vector<std::size_t>& needs = dependencies[index];
            if (extracted[index].file == "libv.so" || after_java[index] ||
                std::find(needs.begin(), needs.end(), base) == needs.end()) {
                continue;
            }
            after_java[index] = 1;
            spread.push_back(index);
            impl_->late.push_back(Impl::LateLibrary{extracted[index].file, extracted[index].soname});
            report += "  " + extracted[index].file + "  waits for the Java side (libv.so)\n";
            ARMBAT_LOG_INFO("Armbat", "startup: %s waits for the Java side (libv.so)",
                            extracted[index].file.c_str());
        }
    }

    // Opening every library at launch exists to hand the JNI bridge each
    // library's Java_* entry points and JNI_OnLoad up front, and to give
    // DT_NEEDED siblings a known path. A library with none of that waits until
    // something asks for it, as on a device, because opening runs its
    // constructors: libapminsightb.so (APM Insight, Subway Surfers, Shadow
    // Fight 3) is a program the archive starts as a process, and its
    // constructor reads stdin and calls exit(1), which ended the whole game.
    // THROWBACK32_PRELOAD=all opens everything at launch, as before.
    const char* preload_env = std::getenv("THROWBACK32_PRELOAD");
    const bool preload_all = preload_env != nullptr && std::strcmp(preload_env, "all") == 0;
    std::vector<char> deferred(extracted.size(), 0);
    if (!preload_all) {
        std::vector<char> needed_by_sibling(extracted.size(), 0);
        for (const std::vector<std::size_t>& list : dependencies) {
            for (std::size_t dependency : list) {
                needed_by_sibling[dependency] = 1;
            }
        }
        for (std::size_t index = 0; index < extracted.size(); ++index) {
            if (needed_by_sibling[index] || after_java[index]) {
                continue;
            }
            bool entry_point = false;
            for (const std::string& name : functions[index]) {
                if (name == "JNI_OnLoad" || name.rfind("Java_", 0) == 0 ||
                    name == "ANativeActivity_onCreate" || name == "GameActivity_onCreate") {
                    entry_point = true;
                    break;
                }
            }
            if (entry_point) {
                continue;
            }
            const std::string path = impl_->app_lib_dir + "/" + extracted[index].file;
            const std::uint32_t guest_path = impl_->bionic->CopyString(path);
            if (guest_path == 0) {
                continue;  // no lasting copy of the path: open it now instead
            }
            deferred[index] = 1;
            impl_->deferred.push_back(
                Impl::DeferredLibrary{extracted[index].file, extracted[index].soname, guest_path});
            report += "  " + extracted[index].file + "  deferred until loaded\n";
            ARMBAT_LOG_INFO("Armbat", "startup: %s deferred until loaded",
                            extracted[index].file.c_str());
        }
    }

    // Each library opened here gets the next slot of the library zone, in the
    // order they are opened, so it lands at the same address every run.
    std::uint64_t zone_next = kLibraryZoneStart;
    // Opens one library: the guest linker maps it, the container collects the
    // Java_* entry points the JNI bridge has to register.
    auto open_library = [&](std::size_t index) {
        const GuestApk::ExtractedNative& library = extracted[index];
        // The file is what the linker can open; the soname is what the image
        // calls itself and is only useful in reports. Archives ship both forms
        // and the two routinely differ.
        const std::string path = impl_->app_lib_dir + "/" + library.file;
        const auto library_started = std::chrono::steady_clock::now();
        const std::uint32_t span = ElfFileLoadSpan(path);
        const std::uint64_t slot_end =
            zone_next + ((std::uint64_t(span) + 0xFFFFFu) & ~std::uint64_t{0xFFFFFu}) + kLibrarySlotRoom;
        if (span != 0 && slot_end <= kMmapEnd) {
            SetGuestLibraryZone(static_cast<std::uint32_t>(zone_next), static_cast<std::uint32_t>(slot_end));
            zone_next = slot_end;
        }
        const std::uint32_t handle = impl_->bionic->Dlopen(path, 2 /*RTLD_NOW*/);
        SetGuestLibraryZone(0, 0);
        if (handle == 0) {
            const std::string reason = impl_->bionic->LastError();
            char line[320];
            std::snprintf(line, sizeof(line), "  %-28s dlopen failed: %s\n", library.file.c_str(),
                          reason.c_str());
            report += line;
            *error = library.file + ": " + reason;
            return false;
        }
        const std::uint32_t on_load = impl_->bionic->Dlsym(handle, "JNI_OnLoad");
        if (on_load != 0) {
            impl_->on_load.push_back(PendingOnLoad{library.file, library.soname, on_load});
        }
        impl_->bionic_handles.push_back(handle);
        // Java entry points exported by name: the JNI bridge registers them with
        // the host runtime so the archive's Java side can call its own native
        // methods. Their names come from the file, their addresses from the
        // guest's linker.
        std::size_t java_symbols = 0;
        for (const std::string& name : functions[index]) {
            if (name.rfind("Java_", 0) != 0) {
                continue;
            }
            const std::uint32_t address = impl_->bionic->Dlsym(handle, name);
            if (address != 0) {
                impl_->bionic_exports.push_back(GuestExport{name, address});
                ++java_symbols;
            }
        }
        char line[192];
        const std::string label = library.soname == library.file
                                      ? library.file
                                      : library.file + " (" + library.soname + ")";
        std::snprintf(line, sizeof(line), "  %-28s handle=0x%08x  %s  natives=%u\n",
                      label.c_str(), handle, on_load != 0 ? "JNI_OnLoad" : "-",
                      static_cast<unsigned>(java_symbols));
        report += line;
        const auto library_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - library_started);
        ARMBAT_LOG_INFO("Armbat", "startup: %s linked in %lld ms",
                            label.c_str(), static_cast<long long>(library_ms.count()));
        return true;
    };

    // A library that names a sibling in DT_NEEDED leaves the lookup of that
    // name to the guest linker, and the archive order is not a dependency
    // order: the entries come out of the package alphabetically, so libFarm2.so
    // is opened long before the libstlp.so it needs. When the lookup does not
    // resolve -- it did not on the first launch of that archive, then resolved
    // on the next one -- the library is skipped, its Java_* entry points never
    // reach the JNI bridge and the guest dies with UnsatisfiedLinkError the
    // moment it calls one. Opening the dependencies first, by the path the
    // container knows, takes the name lookup out of the picture entirely.
    std::vector<std::size_t> order;
    std::vector<char> visited(extracted.size(), 0);
    std::function<void(std::size_t)> visit = [&](std::size_t index) {
        if (visited[index]) {
            return;
        }
        visited[index] = 1;
        for (std::size_t dependency : dependencies[index]) {
            visit(dependency);
        }
        order.push_back(index);
    };
    for (std::size_t index = 0; index < extracted.size(); ++index) {
        if (!deferred[index] && !after_java[index]) {
            visit(index);
        }
    }

    std::vector<char> opened(extracted.size(), 0);
    std::vector<char> reported(extracted.size(), 0);
    // Two passes: the first honours the dependency order, the second retries
    // whatever is left so a dependency cycle or a name the linker refused the
    // first time still gets a second chance.
    for (int pass = 0; pass < 2; ++pass) {
        bool changed = false;
        for (std::size_t index : order) {
            if (opened[index] || reported[index]) {
                continue;
            }
            bool ready = true;
            for (std::size_t dependency : dependencies[index]) {
                if (!opened[dependency] && !reported[dependency]) {
                    ready = false;
                    break;
                }
            }
            if (!ready && pass == 0) {
                continue;
            }
            if (open_library(index)) {
                opened[index] = 1;
            } else {
                // Its DT_NEEDED may only appear later (a library the archive
                // unpacks itself); the Java side opens it when it loads it.
                reported[index] = 1;
                impl_->late.push_back(Impl::LateLibrary{extracted[index].file, extracted[index].soname});
            }
            changed = true;
        }
        if (!changed) {
            break;
        }
    }
    impl_->libraries_loaded = true;
    launch_stamp("libraries linked");
    return report;
#endif

    impl_->machine->SetTickBudget(kInitializerTicks);
    std::vector<GuestApk::LoadedNative> loaded;
    std::string load_error;
    const bool complete =
        apk.LoadNativeLibraries(*impl_->dynamic, *impl_->loader, cache_dir, &loaded, &load_error);
    impl_->machine->SetTickBudget(kUnlimitedTicks);

    report += "mapped: " + std::to_string(loaded.size()) + " of " +
              std::to_string(libraries.size()) + "\n";
    impl_->on_load.clear();
    for (const GuestApk::LoadedNative& item : loaded) {
        const std::uint32_t on_load = impl_->dynamic->Symbol(item.base, "JNI_OnLoad");
        // The platform runs JNI_OnLoad as part of System.loadLibrary, not at
        // map time, and libraries use it to read the Java state their caller
        // has set up by then. FindClass goes through the archive's class
        // loader, which only exists once the Java side has handed it over, so
        // the call waits for the guest to load the library (CallOnLoad).
        if (on_load != 0) {
            impl_->on_load.push_back(PendingOnLoad{item.soname, item.soname, on_load});
        }
        char line[192];
        std::snprintf(line, sizeof(line), "  %-28s 0x%08x  %s\n", item.soname.c_str(), item.base,
                      on_load != 0 ? "JNI_OnLoad" : "-");
        report += line;
    }
    if (!complete) {
        report += "error: " + load_error + "\n";
        char import_line[160];
        const std::array<std::uint32_t, 4>& args = impl_->hle->LastFunctionArgs();
        std::snprintf(import_line, sizeof(import_line),
                      "import: %s(0x%08x, 0x%08x, 0x%08x, 0x%08x)\n",
                      impl_->hle->LastFunctionName().c_str(), args[0], args[1], args[2], args[3]);
        report += import_line;
        char init_line[192];
        std::snprintf(init_line, sizeof(init_line), "initializer: 0x%08x %s (%u of %u)\n",
                      impl_->loader->LastInitializer(),
                      DescribeAddress(impl_->loader->LastInitializer()).c_str(),
                      impl_->loader->LastInitializerIndex(),
                      impl_->loader->LastInitializerCount());
        report += init_line;
        std::string trail;
        for (const std::string& name : impl_->hle->RecentFunctions()) {
            trail += name;
            trail += ' ';
        }
        report += "trail: " + trail + "\n";
        if (const std::uint32_t abort_at = LastGuestAbort(); abort_at != 0) {
            report += "abort: " + DescribeAddress(abort_at) + "\n";
        }
        report += "halt: " + impl_->machine->LastHaltReasonName() + "\n";
        *error = load_error;
    }
    return report;
}

}  // namespace armbat
