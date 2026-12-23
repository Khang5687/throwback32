// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// See shadow_pages.h. Slots live in a fixed table so the fault handler never
// allocates; a page's state changes only under one spin lock, which the
// handler takes too, so "state" and "protection" always change together.
#include "shadow_pages.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <csignal>
#include <cstring>
#include <ctime>
#include <mutex>
#include <new>

#include <sched.h>
#include <sys/mman.h>
#include <unistd.h>

namespace armbat::shadow_pages {
namespace {

enum : std::uint8_t { kStale = 1, kClean = 2, kDirty = 3 };

constexpr int kSlots = 2048;
// Pages a streaming fault takes at once (see shadow_pages.h): writes are
// pushed unchanged when the guest does not get to them, refreshes read the
// driver's memory, which may be uncached.
constexpr std::size_t kWriteAhead = 32;
constexpr std::size_t kReadAhead = 8;
// A page one of the last kWarmPushes pushes copied out is warm, and a write
// fault takes up to kWarmAhead warm pages at once. A ring with a few frames
// in flight writes the same region every few submits (Unity: two submits a
// frame, three frames), which a stream never sees: its first fault comes
// after a page the last push made clean again.
constexpr std::uint8_t kWarmPushes = 16;
constexpr std::size_t kWarmAhead = 256;
// Expire compares at most kVerifyPages pages of a slot per wait (the
// driver's memory may be uncached, and the fault handler waits on the lock
// meanwhile), and a page at most kVerifyWaits waits in a row.
constexpr std::size_t kVerifyPages = 64;
constexpr std::uint8_t kVerifyWaits = 8;

struct Slot {
    std::atomic<std::uintptr_t> begin{0};  // 0: free; written last on Track
    std::atomic<std::uintptr_t> end{0};
    std::byte* other = nullptr;
    std::size_t length = 0;
    std::size_t pages = 0;
    // One byte per page each, in one block, under g_lock.
    std::uint8_t* state = nullptr;
    std::uint8_t* gpu = nullptr;     // 1 = the GPU may write it
    std::uint8_t* stamp = nullptr;   // the push generation that last copied it out; 0 = none
    std::uint8_t* checks = nullptr;  // waits in a row Expire found it unchanged
    // Under g_lock.
    std::uint8_t generation = 0;   // pushes that copied something, 1..255 then 1 again
    std::size_t gpu_pages = 0;     // pages marked GPU-writable
    std::size_t first_dirty = 0;   // no dirty page below this one
    std::atomic<std::size_t> dirty{0};
    std::atomic<std::size_t> clean{0};
};

Slot g_slots[kSlots];
std::atomic<int> g_high{0};  // slots below this may be in use
std::atomic<int> g_used{0};  // slots in use
std::atomic_flag g_lock = ATOMIC_FLAG_INIT;
struct sigaction g_previous {};
bool g_installed = false;

std::atomic<std::uint64_t> g_write_faults{0};
std::atomic<std::uint64_t> g_stale_reads{0};
std::atomic<std::uint64_t> g_pulled{0};
std::atomic<std::uint64_t> g_write_ahead{0};
std::atomic<std::uint64_t> g_read_ahead{0};
std::atomic<std::uint64_t> g_expired{0};
std::atomic<std::uint64_t> g_verified{0};
std::atomic<std::uint64_t> g_kept{0};
std::atomic<std::uint64_t> g_protects{0};
std::atomic<std::uint64_t> g_fault_ns{0};

class Lock {
public:
    Lock() {
        int spins = 0;
        while (g_lock.test_and_set(std::memory_order_acquire)) {
            if (++spins > 64) {
                ::sched_yield();
            }
        }
    }
    ~Lock() { g_lock.clear(std::memory_order_release); }
    Lock(const Lock&) = delete;
    Lock& operator=(const Lock&) = delete;
};

std::uint64_t NowNs() {
    timespec t{};
    ::clock_gettime(CLOCK_MONOTONIC, &t);
    return static_cast<std::uint64_t>(t.tv_sec) * 1000000000ull + static_cast<std::uint64_t>(t.tv_nsec);
}

std::byte* PageAt(const Slot& s, std::size_t page) {
    return reinterpret_cast<std::byte*>(s.begin.load(std::memory_order_relaxed) + page * PageSize());
}

int Protect(void* address, std::size_t length, int protection) {
    g_protects.fetch_add(1, std::memory_order_relaxed);
    return ::mprotect(address, length, protection);
}

// Under g_lock. Generations skip 0 (never pushed), so the distance is off by
// one across a wrap; it only steers write-ahead.
bool Warm(const Slot& s, std::size_t page) {
    const std::uint8_t stamp = s.stamp[page];
    return stamp != 0 && static_cast<std::uint8_t>(s.generation - stamp) < kWarmPushes;
}

// A fault inside a tracked range: moves the page one step and lets the access
// run again. False: not ours, or the page cannot be helped (unmapped under
// us), and the next handler decides.
bool Resolve(std::uintptr_t address) {
    const int high = g_high.load(std::memory_order_acquire);
    for (int i = 0; i < high; ++i) {
        Slot& s = g_slots[i];
        const std::uintptr_t begin = s.begin.load(std::memory_order_acquire);
        if (begin == 0 || address < begin || address >= s.end) {
            continue;
        }
        const std::uint64_t start = NowNs();
        const std::size_t size = PageSize();
        bool ok = true;
        {
            Lock lock;
            if (s.begin.load(std::memory_order_relaxed) != begin) {
                // Untracked (pages are plain memory again) or reused for
                // another range while we waited: the access retries.
                return true;
            }
            const std::size_t page = (address - begin) / size;
            std::byte* guest = PageAt(s, page);
            switch (s.state[page]) {
            case kStale: {
                // Right after a refreshed page: a short run of stale pages.
                std::size_t end = page + 1;
                if (page > 0 && s.state[page - 1] == kClean) {
                    while (end < s.pages && end - page < kReadAhead && s.state[end] == kStale) {
                        ++end;
                    }
                }
                const std::size_t run = end - page;
                if (Protect(guest, run * size, PROT_READ | PROT_WRITE) != 0) {
                    ok = false;
                    break;
                }
                const std::size_t offset = page * size;
                const std::size_t bytes = std::min(run * size, s.length - offset);
                std::memcpy(guest, s.other + offset, bytes);
                Protect(guest, run * size, PROT_READ);
                std::memset(s.state + page, kClean, run);
                // Only the page touched earns compares at the next waits;
                // the ones read ahead go stale again unless touched.
                s.checks[page] = 0;
                std::memset(s.checks + page + 1, kVerifyWaits, run - 1);
                s.clean.fetch_add(run, std::memory_order_relaxed);
                g_stale_reads.fetch_add(1, std::memory_order_relaxed);
                g_read_ahead.fetch_add(run - 1, std::memory_order_relaxed);
                g_pulled.fetch_add(bytes, std::memory_order_relaxed);
                break;
            }
            case kClean: {
                // A page the GPU never writes: the clean pages after it too,
                // following a page the guest is writing, or through warm
                // pages. Their bytes are the other copy's, so pushing them
                // unchanged is harmless, but it is a copy for nothing: warm
                // pages are taken only while they came out in the same push
                // as this one. A ring writes a region again as one piece, so
                // the pages one submit wrote last time are the ones it is
                // about to write now; the next region was another submit's.
                std::size_t end = page + 1;
                if (s.gpu[page] == 0) {
                    const bool streaming = page > 0 && s.state[page - 1] == kDirty;
                    const bool warm = Warm(s, page);
                    while (end < s.pages && s.state[end] == kClean && s.gpu[end] == 0 &&
                           ((streaming && end - page < kWriteAhead) ||
                            (warm && end - page < kWarmAhead && s.stamp[end] == s.stamp[page]))) {
                        ++end;
                    }
                }
                const std::size_t run = end - page;
                if (Protect(guest, run * size, PROT_READ | PROT_WRITE) != 0) {
                    ok = false;
                    break;
                }
                std::memset(s.state + page, kDirty, run);
                s.first_dirty = std::min(s.first_dirty, page);
                s.clean.fetch_sub(run, std::memory_order_relaxed);
                s.dirty.fetch_add(run, std::memory_order_relaxed);
                g_write_faults.fetch_add(1, std::memory_order_relaxed);
                g_write_ahead.fetch_add(run - 1, std::memory_order_relaxed);
                break;
            }
            default:
                // Dirty pages are read-write: another thread got here first.
                // Should the page still be protected, it was changed behind
                // the tracker's back; a failing mprotect hands the fault on
                // instead of retrying forever.
                ok = Protect(guest, size, PROT_READ | PROT_WRITE) == 0;
                break;
            }
        }
        g_fault_ns.fetch_add(NowNs() - start, std::memory_order_relaxed);
        return ok;
    }
    return false;
}

void Handler(int signal, siginfo_t* info, void* context) {
    const int saved_errno = errno;
    const bool handled =
        info != nullptr && Resolve(reinterpret_cast<std::uintptr_t>(info->si_addr));
    errno = saved_errno;
    if (handled) {
        return;
    }
    // As dynarmic chains to the handler it found.
    if ((g_previous.sa_flags & SA_SIGINFO) != 0) {
        g_previous.sa_sigaction(signal, info, context);
        return;
    }
    if (g_previous.sa_handler == SIG_DFL) {
        ::signal(signal, SIG_DFL);
        return;
    }
    if (g_previous.sa_handler == SIG_IGN) {
        return;
    }
    g_previous.sa_handler(signal);
}

// Installed on first use, which is after the JIT installed its handler: this
// one has to see a fault in JIT code before the JIT takes it for a fastmem
// miss and recompiles the access for the slow path.
bool Install() {
    static std::once_flag once;
    std::call_once(once, [] {
        struct sigaction action {};
        action.sa_sigaction = &Handler;
        sigemptyset(&action.sa_mask);
        action.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_RESTART;
        g_installed = ::sigaction(SIGSEGV, &action, &g_previous) == 0;
    });
    return g_installed;
}

}  // namespace

std::size_t PageSize() {
    static const std::size_t page = static_cast<std::size_t>(::sysconf(_SC_PAGESIZE));
    return page;
}

int Track(std::byte* guest, std::byte* other, std::size_t length, const std::uint8_t* gpu) {
    const std::size_t size = PageSize();
    const auto begin = reinterpret_cast<std::uintptr_t>(guest);
    if (guest == nullptr || other == nullptr || length == 0 || begin % size != 0 || !Install()) {
        return -1;
    }
    const std::size_t pages = (length + size - 1) / size;
    // state, gpu marks, stamps and checks in one block.
    auto* state = new (std::nothrow) std::uint8_t[pages * 4];
    if (state == nullptr) {
        return -1;
    }
    std::memset(state, kStale, pages);
    std::size_t gpu_pages = 0;
    if (gpu != nullptr) {
        for (std::size_t page = 0; page < pages; ++page) {
            state[pages + page] = gpu[page] != 0 ? 1 : 0;
            gpu_pages += state[pages + page];
        }
    } else {
        std::memset(state + pages, 1, pages);
        gpu_pages = pages;
    }
    std::memset(state + pages * 2, 0, pages * 2);
    Lock lock;
    for (int i = 0; i < kSlots; ++i) {
        Slot& s = g_slots[i];
        if (s.begin.load(std::memory_order_relaxed) != 0) {
            continue;
        }
        if (Protect(guest, pages * size, PROT_NONE) != 0) {
            delete[] state;
            return -1;
        }
        s.end = begin + pages * size;
        s.other = other;
        s.length = length;
        s.pages = pages;
        s.state = state;
        s.gpu = state + pages;
        s.stamp = state + pages * 2;
        s.checks = state + pages * 3;
        s.generation = 0;
        s.gpu_pages = gpu_pages;
        s.first_dirty = pages;
        s.dirty.store(0, std::memory_order_relaxed);
        s.clean.store(0, std::memory_order_relaxed);
        s.begin.store(begin, std::memory_order_release);
        g_used.fetch_add(1, std::memory_order_relaxed);
        if (g_high.load(std::memory_order_relaxed) <= i) {
            g_high.store(i + 1, std::memory_order_release);
        }
        return i;
    }
    delete[] state;
    return -1;
}

void Untrack(int slot) {
    if (slot < 0 || slot >= kSlots) {
        return;
    }
    Slot& s = g_slots[slot];
    std::uint8_t* state = nullptr;
    {
        Lock lock;
        const std::uintptr_t begin = s.begin.load(std::memory_order_relaxed);
        if (begin == 0) {
            return;
        }
        Protect(reinterpret_cast<void*>(begin), s.pages * PageSize(), PROT_READ | PROT_WRITE);
        s.begin.store(0, std::memory_order_release);
        g_used.fetch_sub(1, std::memory_order_relaxed);
        state = s.state;
        s.state = nullptr;
        s.gpu = nullptr;
        s.stamp = nullptr;
        s.checks = nullptr;
    }
    delete[] state;
}

std::size_t Push(int slot) {
    if (slot < 0 || slot >= kSlots) {
        return 0;
    }
    Slot& s = g_slots[slot];
    if (s.dirty.load(std::memory_order_relaxed) == 0) {
        return 0;
    }
    const std::size_t size = PageSize();
    std::size_t pushed = 0;
    std::size_t page = 0;
    std::uint8_t generation = 0;
    {
        Lock lock;
        if (s.begin.load(std::memory_order_relaxed) == 0) {
            return 0;
        }
        s.generation = s.generation == 255 ? 1 : static_cast<std::uint8_t>(s.generation + 1);
        generation = s.generation;
        // A page a fault makes dirty while this push runs lowers the hint
        // again; one behind the scan waits for the next push.
        page = s.first_dirty;
        s.first_dirty = s.pages;
    }
    while (s.dirty.load(std::memory_order_relaxed) != 0) {
        std::size_t first = 0;
        std::size_t run = 0;
        {
            // Protect first, copy after: a write that lands after the
            // mprotect faults and marks the page dirty again, and one that
            // landed before it is in the copy.
            Lock lock;
            if (s.begin.load(std::memory_order_relaxed) == 0) {
                return pushed;
            }
            while (page < s.pages && s.state[page] != kDirty) {
                ++page;
            }
            first = page;
            while (page < s.pages && s.state[page] == kDirty) {
                s.state[page] = kClean;
                s.stamp[page] = generation;
                s.checks[page] = 0;
                ++page;
            }
            run = page - first;
            if (run == 0) {
                break;
            }
            Protect(PageAt(s, first), run * size, PROT_READ);
            s.dirty.fetch_sub(run, std::memory_order_relaxed);
            s.clean.fetch_add(run, std::memory_order_relaxed);
        }
        const std::size_t offset = first * size;
        const std::size_t bytes = std::min(run * size, s.length - offset);
        std::memcpy(s.other + offset, PageAt(s, first), bytes);
        pushed += bytes;
    }
    return pushed;
}

void Expire(int slot) {
    if (slot < 0 || slot >= kSlots) {
        return;
    }
    Slot& s = g_slots[slot];
    if (s.clean.load(std::memory_order_relaxed) == 0) {
        return;
    }
    Lock lock;
    if (s.begin.load(std::memory_order_relaxed) == 0) {
        return;
    }
    if (s.gpu_pages == 0) {
        g_kept.fetch_add(s.clean.load(std::memory_order_relaxed), std::memory_order_relaxed);
        return;
    }
    const std::size_t size = PageSize();
    constexpr std::size_t kNone = ~std::size_t{0};
    std::size_t changed = 0;
    std::size_t kept = 0;
    std::size_t verified = 0;
    std::size_t budget = kVerifyPages;
    std::size_t stale_from = kNone;
    const auto close_run = [&](std::size_t end) {
        if (stale_from != kNone) {
            Protect(PageAt(s, stale_from), (end - stale_from) * size, PROT_NONE);
            changed += end - stale_from;
            stale_from = kNone;
        }
    };
    for (std::size_t page = 0; page < s.pages; ++page) {
        if (s.state[page] != kClean || s.gpu[page] == 0) {
            kept += s.state[page] == kClean ? 1 : 0;
            close_run(page);
            continue;
        }
        if (budget > 0 && s.checks[page] < kVerifyWaits) {
            --budget;
            const std::size_t offset = page * size;
            if (std::memcmp(PageAt(s, page), s.other + offset, std::min(size, s.length - offset)) == 0) {
                ++s.checks[page];
                ++verified;
                close_run(page);
                continue;
            }
        }
        s.checks[page] = 0;
        s.state[page] = kStale;
        if (stale_from == kNone) {
            stale_from = page;
        }
    }
    close_run(s.pages);
    s.clean.fetch_sub(changed, std::memory_order_relaxed);
    g_expired.fetch_add(changed, std::memory_order_relaxed);
    g_verified.fetch_add(verified, std::memory_order_relaxed);
    g_kept.fetch_add(kept, std::memory_order_relaxed);
}

void MarkGpuWritable(int slot, std::size_t offset, std::size_t length) {
    if (slot < 0 || slot >= kSlots || length == 0) {
        return;
    }
    Slot& s = g_slots[slot];
    const std::size_t size = PageSize();
    Lock lock;
    if (s.begin.load(std::memory_order_relaxed) == 0 || offset >= s.length) {
        return;
    }
    const std::size_t end = std::min(s.pages, (offset + std::min(length, s.length - offset) + size - 1) / size);
    for (std::size_t page = offset / size; page < end; ++page) {
        if (s.gpu[page] == 0) {
            s.gpu[page] = 1;
            ++s.gpu_pages;
        }
    }
}

bool FindTracked(const void* address, std::size_t length, std::size_t* offset, std::size_t* count) {
    if (g_used.load(std::memory_order_relaxed) == 0) {
        return false;
    }
    const auto from = reinterpret_cast<std::uintptr_t>(address);
    const std::uintptr_t to = from + length;
    std::uintptr_t first = to;
    std::uintptr_t last = to;
    const int high = g_high.load(std::memory_order_acquire);
    for (int i = 0; i < high; ++i) {
        const Slot& s = g_slots[i];
        if (const std::uintptr_t begin = s.begin.load(std::memory_order_acquire);
            begin == 0 || begin >= first || s.end.load(std::memory_order_relaxed) <= from) {
            continue;
        }
        // Without the lock a slot that changes hands could show the start of
        // one range and the end of another.
        const Lock lock;
        const std::uintptr_t begin = s.begin.load(std::memory_order_relaxed);
        const std::uintptr_t end = s.end.load(std::memory_order_relaxed);
        if (begin != 0 && begin < first && end > from) {
            first = std::max(begin, from);
            last = std::min(end, to);
        }
    }
    *offset = first - from;
    *count = last - first;
    return first != to;
}

Counters TakeCounters() {
    Counters c;
    c.write_faults = g_write_faults.exchange(0, std::memory_order_relaxed);
    c.write_ahead = g_write_ahead.exchange(0, std::memory_order_relaxed);
    c.stale_reads = g_stale_reads.exchange(0, std::memory_order_relaxed);
    c.read_ahead = g_read_ahead.exchange(0, std::memory_order_relaxed);
    c.pulled = g_pulled.exchange(0, std::memory_order_relaxed);
    c.expired = g_expired.exchange(0, std::memory_order_relaxed);
    c.verified = g_verified.exchange(0, std::memory_order_relaxed);
    c.kept = g_kept.exchange(0, std::memory_order_relaxed);
    c.protects = g_protects.exchange(0, std::memory_order_relaxed);
    c.fault_ns = g_fault_ns.exchange(0, std::memory_order_relaxed);
    return c;
}

}  // namespace armbat::shadow_pages
