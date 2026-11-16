// Throwback32 file, GPL-3; see COPYING.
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

struct Slot {
    std::atomic<std::uintptr_t> begin{0};  // 0: free; written last on Track
    std::uintptr_t end = 0;
    std::byte* other = nullptr;
    std::size_t length = 0;
    std::size_t pages = 0;
    std::uint8_t* state = nullptr;  // one per page, under g_lock
    std::atomic<std::size_t> dirty{0};
    std::atomic<std::size_t> clean{0};
};

Slot g_slots[kSlots];
std::atomic<int> g_high{0};  // slots below this may be in use
std::atomic_flag g_lock = ATOMIC_FLAG_INIT;
struct sigaction g_previous {};
bool g_installed = false;

std::atomic<std::uint64_t> g_write_faults{0};
std::atomic<std::uint64_t> g_stale_reads{0};
std::atomic<std::uint64_t> g_pulled{0};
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

std::size_t BytesAt(const Slot& s, std::size_t page) {
    const std::size_t offset = page * PageSize();
    return std::min(PageSize(), s.length - offset);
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
            case kStale:
                if (::mprotect(guest, size, PROT_READ | PROT_WRITE) != 0) {
                    ok = false;
                    break;
                }
                std::memcpy(guest, s.other + page * size, BytesAt(s, page));
                ::mprotect(guest, size, PROT_READ);
                s.state[page] = kClean;
                s.clean.fetch_add(1, std::memory_order_relaxed);
                g_stale_reads.fetch_add(1, std::memory_order_relaxed);
                g_pulled.fetch_add(BytesAt(s, page), std::memory_order_relaxed);
                break;
            case kClean:
                if (::mprotect(guest, size, PROT_READ | PROT_WRITE) != 0) {
                    ok = false;
                    break;
                }
                s.state[page] = kDirty;
                s.clean.fetch_sub(1, std::memory_order_relaxed);
                s.dirty.fetch_add(1, std::memory_order_relaxed);
                g_write_faults.fetch_add(1, std::memory_order_relaxed);
                break;
            default:
                // Dirty pages are read-write: another thread got here first.
                // Should the page still be protected, it was changed behind
                // the tracker's back; a failing mprotect hands the fault on
                // instead of retrying forever.
                ok = ::mprotect(guest, size, PROT_READ | PROT_WRITE) == 0;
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

// Under g_lock: sets every page in `from` state to `to` and gives each run of
// them `protection`. Returns the pages changed.
std::size_t Convert(Slot& s, std::uint8_t from, std::uint8_t to, int protection) {
    const std::size_t size = PageSize();
    std::size_t changed = 0;
    std::size_t page = 0;
    while (page < s.pages) {
        if (s.state[page] != from) {
            ++page;
            continue;
        }
        std::size_t run = page;
        while (run < s.pages && s.state[run] == from) {
            s.state[run] = to;
            ++run;
        }
        ::mprotect(PageAt(s, page), (run - page) * size, protection);
        changed += run - page;
        page = run;
    }
    return changed;
}

}  // namespace

std::size_t PageSize() {
    static const std::size_t page = static_cast<std::size_t>(::sysconf(_SC_PAGESIZE));
    return page;
}

int Track(std::byte* guest, std::byte* other, std::size_t length) {
    const std::size_t size = PageSize();
    const auto begin = reinterpret_cast<std::uintptr_t>(guest);
    if (guest == nullptr || other == nullptr || length == 0 || begin % size != 0 || !Install()) {
        return -1;
    }
    const std::size_t pages = (length + size - 1) / size;
    auto* state = new (std::nothrow) std::uint8_t[pages];
    if (state == nullptr) {
        return -1;
    }
    std::memset(state, kStale, pages);
    Lock lock;
    for (int i = 0; i < kSlots; ++i) {
        Slot& s = g_slots[i];
        if (s.begin.load(std::memory_order_relaxed) != 0) {
            continue;
        }
        if (::mprotect(guest, pages * size, PROT_NONE) != 0) {
            delete[] state;
            return -1;
        }
        s.end = begin + pages * size;
        s.other = other;
        s.length = length;
        s.pages = pages;
        s.state = state;
        s.dirty.store(0, std::memory_order_relaxed);
        s.clean.store(0, std::memory_order_relaxed);
        s.begin.store(begin, std::memory_order_release);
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
        ::mprotect(reinterpret_cast<void*>(begin), s.pages * PageSize(), PROT_READ | PROT_WRITE);
        s.begin.store(0, std::memory_order_release);
        state = s.state;
        s.state = nullptr;
    }
    delete[] state;
}

std::size_t Push(int slot) {
    if (slot < 0 || slot >= kSlots) {
        return 0;
    }
    Slot& s = g_slots[slot];
    const std::size_t size = PageSize();
    std::size_t pushed = 0;
    std::size_t page = 0;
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
                ++page;
            }
            run = page - first;
            if (run == 0) {
                break;
            }
            ::mprotect(PageAt(s, first), run * size, PROT_READ);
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
    const std::size_t changed = Convert(s, kClean, kStale, PROT_NONE);
    s.clean.fetch_sub(changed, std::memory_order_relaxed);
}

Counters TakeCounters() {
    Counters c;
    c.write_faults = g_write_faults.exchange(0, std::memory_order_relaxed);
    c.stale_reads = g_stale_reads.exchange(0, std::memory_order_relaxed);
    c.pulled = g_pulled.exchange(0, std::memory_order_relaxed);
    c.fault_ns = g_fault_ns.exchange(0, std::memory_order_relaxed);
    return c;
}

}  // namespace armbat::shadow_pages
