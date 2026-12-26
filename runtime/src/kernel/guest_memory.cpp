// Modified for Throwback32: MAP_SHARED file mappings map the host file into the arena (falling back to a copy, logged for a writable descriptor), so every view of one file sees the same pages; unmapping puts the arena's anonymous reservation back first and ends the guest if that fails; ranges keep their protection, file and offset (split exactly), PROT_NONE pages fault, mprotect lives here, and MapsText() is the guest's /proc/self/maps; nothing is mapped at or above 0xfffff000; MAP_FIXED_NOREPLACE without MAP_FIXED is a fixed map too (EEXIST or ENOMEM, never moved); msync (Sync) writes shared file pieces back through the host's msync; mremap (Remap) moves, grows and shrinks the guest's own ranges; KeepOnUnmap leaves chosen pages mapped through one munmap; a shared view longer than its file is the file too, and sees it grow.
#include "armbat/guest_memory.h"

#include <algorithm>
#include <cerrno>
#include <cstddef>
#include <cstring>
#include <iterator>

#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <string>
#include <utility>

#include <fcntl.h>
#include <sys/sysmacros.h>

#include "armbat/guest_arena.h"
#include "armbat/log.h"

namespace armbat {
namespace {

constexpr std::uint64_t kPageSize = 4096;
constexpr std::uint64_t kAddressSpace = 1ull << 32;
// TASK_SIZE_32 on arm64: a 32-bit process never owns the last page, so a
// mapping there is ENOMEM and nothing is handed out there. Code run from it
// faults on Tango (row H2), which hands that page out.
constexpr std::uint64_t kTaskSize = kAddressSpace - 4096;
// Linux's /proc/<pid>/maps column for the name: 25 + 6 * sizeof(void*) - 1 on
// an arm64 kernel, then a space.
constexpr int kMapsNameColumn = 72;
constexpr std::uint32_t kKuserPage = 0xffff0000;

constexpr std::uint32_t kMapShared = 0x01;
constexpr std::uint32_t kMapPrivate = 0x02;
constexpr std::uint32_t kMapFixed = 0x10;
constexpr std::uint32_t kMapAnonymous = 0x20;
constexpr std::uint32_t kMapFixedNoReplace = 0x100000;

// madvise advice values (asm-generic, the same on ARM32 and arm64).
constexpr int kMadvDontNeed = 4;
constexpr int kMadvRemove = 9;

// Purging relies on the arena being anonymous private memory, where
// MADV_DONTNEED leaves pages that read as zero. If the arena is ever backed by
// a file or a memfd, set this to false and every purge becomes a memset.
constexpr bool kArenaIsAnonymous = true;

std::uint64_t PageDown(std::uint64_t value) { return value & ~(kPageSize - 1); }
std::uint64_t PageUp(std::uint64_t value) { return (value + kPageSize - 1) & ~(kPageSize - 1); }

}  // namespace

GuestMemory::GuestMemory(GuestArena& arena, std::uint32_t map_start, std::uint32_t map_limit,
                         std::uint32_t brk_base, std::uint32_t brk_limit)
    : arena_(arena),
      host_page_(arena.PageSize()),
      window_start_(PageUp(map_start)),
      window_limit_(PageDown(map_limit)),
      brk_base_(static_cast<std::uint32_t>(PageUp(brk_base))),
      brk_limit_(static_cast<std::uint32_t>(PageDown(brk_limit))),
      brk_current_(brk_base_),
      brk_mapped_end_(brk_base_) {}

// ---- helpers (all expect mutex_ to be held) --------------------------------

// An empty range overlaps nothing, also where it touches or sits in a mapping:
// the rest of the last host page is empty whenever a range ends on one.
bool GuestMemory::Overlaps(std::uint64_t start, std::uint64_t end) const {
    if (start >= end) {
        return false;
    }
    auto it = live_.upper_bound(start);
    if (it != live_.begin() && std::prev(it)->second.end > start) {
        return true;
    }
    return it != live_.end() && it->first < end;
}

bool GuestMemory::AnyMapped(std::uint64_t start, std::uint64_t end) const {
    for (std::uint64_t page = start; page < end; page += kPageSize) {
        if (arena_.IsMapped(static_cast<std::uint32_t>(page), kPageSize) ||
            foreign_none_.count(page) != 0) {
            return true;
        }
    }
    return false;
}

// True when part of [start, end) is committed in the arena by someone other
// than this class: the heap, a loaded image, a thread stack, an HLE page.
bool GuestMemory::HasForeignMapping(std::uint64_t start, std::uint64_t end) const {
    std::uint64_t cursor = start;
    auto it = live_.upper_bound(start);
    if (it != live_.begin()) {
        cursor = std::max(cursor, std::prev(it)->second.end);
    }
    while (cursor < end) {
        const std::uint64_t gap_end = it != live_.end() ? std::min(it->first, end) : end;
        if (cursor < gap_end && AnyMapped(cursor, gap_end)) {
            return true;
        }
        if (it == live_.end()) {
            break;
        }
        cursor = std::max(cursor, it->second.end);
        ++it;
    }
    return false;
}

// Removes [start, end) from the table, keeping what sticks out on either side.
void GuestMemory::Carve(std::uint64_t start, std::uint64_t end, std::vector<Range>* removed) {
    auto it = live_.upper_bound(start);
    if (it != live_.begin()) {
        --it;
    }
    while (it != live_.end() && it->first < end) {
        const std::uint64_t segment_start = it->first;
        const Segment segment = it->second;
        if (segment.end <= start) {
            ++it;
            continue;
        }
        it = live_.erase(it);
        if (segment_start < start) {
            Segment left = segment;
            left.end = start;
            live_.emplace(segment_start, left);
        }
        if (segment.end > end) {
            Segment right = segment;
            right.offset += end - segment_start;
            live_.emplace(end, right);
        }
        if (removed != nullptr) {
            removed->push_back({std::max(segment_start, start), std::min(segment.end, end),
                                segment.shared});
        }
    }
}

bool GuestMemory::SharedLive(std::uint64_t start, std::uint64_t end) const {
    if (start >= end) {
        return false;
    }
    auto it = live_.upper_bound(start);
    if (it != live_.begin() && std::prev(it)->second.end > start) {
        --it;
    }
    for (; it != live_.end() && it->first < end; ++it) {
        if (it->second.shared) {
            return true;
        }
    }
    return false;
}

void GuestMemory::Release(const std::vector<Range>& removed) {
    for (const Range& piece : removed) {
        // Whole host pages; one that still shows a live piece of the mapping
        // goes with that piece.
        std::uint64_t host_start = HostDown(piece.start);
        std::uint64_t host_end = HostUp(piece.end);
        if (piece.shared && host_start < piece.start && SharedLive(host_start, piece.start)) {
            host_start += host_page_;
        }
        if (piece.shared && piece.end < host_end && SharedLive(piece.end, host_end)) {
            host_end -= host_page_;
        }
        if (piece.shared && host_start < host_end) {
            // The file's pages are replaced by the arena's private anonymous
            // reservation in one step, before the arena marks the range free.
            // If that fails the file is still mapped under pages the arena
            // would hand out again, and every later write there would land in
            // the file (a save game, a database): the guest ends instead.
            void* const at = arena_.Base() + host_start;
            const std::size_t length = static_cast<std::size_t>(host_end - host_start);
            if (::mmap(at, length, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED,
                       -1, 0) != at) {
                ARMBAT_LOG_ERROR("Armbat",
                                 "memory: cannot unmap shared file pages 0x%08llx-0x%08llx (%s): "
                                 "guest exited code 134 so no later write reaches the file",
                                 static_cast<unsigned long long>(piece.start),
                                 static_cast<unsigned long long>(piece.end), std::strerror(errno));
                LogFlush();
                std::fflush(nullptr);
                ::_exit(134);
            }
            arena_.ShowFile(host_start, host_end, false);
        }
        arena_.Unmap(static_cast<std::uint32_t>(piece.start), piece.end - piece.start);
        if (!piece.shared) {
            if (!kArenaIsAnonymous) {
                continue;
            }
            // A host page at either end goes too when nothing else lives in it.
            // A PROT_NONE page of the guest's does, though it is not open.
            if (host_start < piece.start &&
                (Overlaps(host_start, piece.start) || AnyMapped(host_start, piece.start))) {
                host_start += host_page_;
            }
            if (piece.end < host_end && (Overlaps(piece.end, host_end) || AnyMapped(piece.end, host_end))) {
                host_end -= host_page_;
            }
        }
        if (host_start < host_end && arena_.GiveBack(host_start, host_end, piece.shared) && !piece.shared) {
            given_back_ += host_end - host_start;
        }
    }
    std::uint64_t freed = 0;
    for (const Range& piece : removed) {
        freed += piece.end - piece.start;
    }
    Report(freed);
}

void GuestMemory::Report(std::uint64_t bytes) {
    constexpr std::uint64_t kStep = 32ull << 20;
    constexpr std::int64_t kSeconds = 60;
    moved_ += bytes;
    if (moved_ < kStep) {
        return;
    }
    const std::int64_t now = std::chrono::duration_cast<std::chrono::seconds>(
                                 std::chrono::steady_clock::now().time_since_epoch())
                                 .count();
    if (now < next_look_) {
        return;
    }
    moved_ = 0;
    next_look_ = now + kSeconds;
    unsigned long long pages = 0;
    std::FILE* const statm = std::fopen("/proc/self/statm", "re");
    if (statm == nullptr) {
        return;
    }
    const bool read = std::fscanf(statm, "%*u %llu", &pages) == 1;
    std::fclose(statm);
    const std::uint64_t resident = pages * static_cast<std::uint64_t>(::sysconf(_SC_PAGESIZE));
    const std::uint64_t change =
        resident > told_resident_ ? resident - told_resident_ : told_resident_ - resident;
    if (!read || (change < kStep && given_back_ - told_given_back_ < kStep)) {
        return;
    }
    told_resident_ = resident;
    told_given_back_ = given_back_;
    ARMBAT_LOG_INFO("Armbat", "memory: process resident %llu MB, freed guest ranges given back %llu MB in total",
                    static_cast<unsigned long long>(resident >> 20),
                    static_cast<unsigned long long>(given_back_ >> 20));
}

void GuestMemory::UnshareEdges(std::uint64_t start, std::uint64_t end) {
    const std::uint64_t edges[2] = {HostDown(start), HostDown(end - 1)};
    for (const std::uint64_t page : edges) {
        const std::uint64_t page_end = page + host_page_;
        if ((page >= start && page_end <= end) || !SharedLive(page, page_end)) {
            continue;  // on a 4 KiB kernel always
        }
        void* const at = arena_.Base() + page;
        const std::size_t length = static_cast<std::size_t>(host_page_);
        void* const copy = ::mmap(nullptr, length, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        bool done = copy != MAP_FAILED && ::mprotect(at, length, PROT_READ | PROT_WRITE) == 0;
        if (done) {
            // Zeroes where the file has ended: reading there is SIGBUS.
            for (std::uint64_t part = 0; part < host_page_; part += kPageSize) {
                const auto from = static_cast<std::uint32_t>(page + part);
                if (!arena_.PastFile(from, kPageSize)) {
                    std::memcpy(static_cast<std::byte*>(copy) + part, arena_.Ptr(from), kPageSize);
                }
            }
            // In one step: another thread using the mapping's other guest pages
            // never finds the page missing.
            done = ::mremap(copy, length, length, MREMAP_MAYMOVE | MREMAP_FIXED, at) == at;
        }
        if (!done) {
            ARMBAT_LOG_ERROR("Armbat",
                             "memory: cannot unshare host page 0x%08llx (%s): guest exited code 134 so no "
                             "later write reaches the file",
                             static_cast<unsigned long long>(page), std::strerror(errno));
            LogFlush();
            std::fflush(nullptr);
            ::_exit(134);
        }
        SplitAt(page);
        SplitAt(page_end);
        for (auto it = live_.lower_bound(page); it != live_.end() && it->first < page_end; ++it) {
            it->second.shared = false;
        }
        arena_.ShowFile(page, page_end, false);
        static std::atomic<int> logged{0};
        if (logged.fetch_add(1, std::memory_order_relaxed) < 8) {
            ARMBAT_LOG_WARN("Armbat",
                            "memory: the guest mapped over part of a %llu KiB host page of a shared file at "
                            "0x%08llx: the rest of that page is a copy now",
                            static_cast<unsigned long long>(host_page_ / 1024),
                            static_cast<unsigned long long>(page));
        }
    }
}

// A shared mapping is the file's own pages, as on Linux: a second mapping of
// the same file, or a write through the descriptor, is seen in every view.
// PPSSPP maps one ashmem region several times (RAM and its mirrors) and a JIT
// maps one twice (RW to write code, RX to run it); copies would drift apart.
// Only possible when the start and offset fall on host pages and nothing else
// is in the last host page (a 16 KiB kernel maps a 4 KiB file view as a whole
// page, of which the guest owns the first quarter). Otherwise the caller
// copies, as for a private mapping. A copy never writes back, so the fallback
// is logged when the guest could have written through the mapping (a descriptor
// open for reading and writing).
//
// A file may end before the view does, and grow under it: LMDB maps 32 MB over
// a new database of 8 KiB, writes it with pwrite and reads it back through the
// view (The Blockheads lost every saved world while that was a copy). The tail
// of the file's last page reads as zero; a host page wholly past the end is
// SIGBUS until the file reaches it. The JIT redoes that access in a callback,
// which asks GuestArena::PastFile and gives the guest the signal. A device
// other than a file has no such pages, so a view longer than it is copied.
bool GuestMemory::MapSharedFile(std::uint64_t start, std::uint64_t size, int fd,
                                std::uint64_t offset) {
    struct stat file {};
    if (::fstat(fd, &file) != 0 || (file.st_size <= 0 && !S_ISREG(file.st_mode))) {
        return false;  // devices, sockets, pipes: always copied
    }
    const char* reason = nullptr;
    const std::uint64_t end = start + size;
    const std::uint64_t host_end = HostUp(end);
    if (HostDown(start) != start || HostDown(offset) != offset) {
        reason = "not on host pages";
    } else if (host_end > arena_.Size() || Overlaps(end, host_end) || AnyMapped(end, host_end)) {
        reason = "its last host page holds other memory";
    } else if (!S_ISREG(file.st_mode) && HostUp(static_cast<std::uint64_t>(file.st_size)) < offset + size) {
        reason = "past the end of the device";
    } else {
        void* const at = arena_.Base() + start;
        void* const mapped = ::mmap(at, static_cast<std::size_t>(host_end - start), PROT_READ | PROT_WRITE,
                                    MAP_SHARED | MAP_FIXED, fd, static_cast<off_t>(offset));
        if (mapped != MAP_FAILED) {
            arena_.ShowFile(start, host_end, true);
            return true;
        }
        // A descriptor opened read-only refuses a writable shared mapping; the
        // arena is always writable, so such a file is copied instead. A /proc
        // file refuses any.
        reason = std::strerror(errno);
    }
    const int access = ::fcntl(fd, F_GETFL);
    if (access >= 0 && (access & O_ACCMODE) == O_RDWR) {
        static std::atomic<int> logged{0};
        if (logged.fetch_add(1, std::memory_order_relaxed) < 32) {
            ARMBAT_LOG_WARN("Armbat",
                            "memory: MAP_SHARED of writable fd %d (size %lld) at 0x%08llx+0x%llx "
                            "offset 0x%llx is a copy (%s): guest writes to it are not shared",
                            fd, static_cast<long long>(file.st_size),
                            static_cast<unsigned long long>(start),
                            static_cast<unsigned long long>(size),
                            static_cast<unsigned long long>(offset), reason);
        }
    }
    return false;
}

std::uint64_t GuestMemory::FindGap(std::uint64_t length) const {
    length = HostUp(length);
    std::uint64_t cursor = HostUp(window_start_);
    for (const auto& [start, segment] : live_) {
        if (segment.end <= cursor) {
            continue;
        }
        if (start >= window_limit_) {
            break;
        }
        if (start > cursor && HostDown(start) - cursor >= length) {
            return cursor;
        }
        cursor = HostUp(std::max(cursor, segment.end));
    }
    if (window_limit_ > cursor && window_limit_ - cursor >= length) {
        return cursor;
    }
    return 0;
}

// Makes the pages read as zero. Whole host pages go through MADV_DONTNEED,
// which also returns the memory to the system; slivers at the edges (the host
// page can be 16 KiB on recent devices while the guest's is 4 KiB) are cleared
// by hand, never purging a host page that reaches outside the range.
void GuestMemory::PurgeToZero(std::uint64_t start, std::uint64_t length) {
    if (length == 0) {
        return;
    }
    const std::uint64_t end = start + length;
    const std::uint64_t first = HostUp(start);
    const std::uint64_t last = HostDown(end);
    if (kArenaIsAnonymous && first < last &&
        ::madvise(arena_.Base() + first, static_cast<std::size_t>(last - first), MADV_DONTNEED) == 0) {
        ClearPages(start, first);
        ClearPages(last, end);
        return;
    }
    ClearPages(start, end);
}

// Pages that are PROT_NONE are opened for the clearing.
void GuestMemory::ClearPages(std::uint64_t start, std::uint64_t end) {
    for (std::uint64_t page = start; page < end; page += kPageSize) {
        const std::uint32_t address = static_cast<std::uint32_t>(page);
        const bool closed = !arena_.IsMapped(address, kPageSize);
        if (closed && !arena_.Map(address, kPageSize)) {
            continue;
        }
        std::memset(arena_.Ptr(address), 0, kPageSize);
        if (closed) {
            arena_.Unmap(address, kPageSize);
        }
    }
}

// ---- mmap ------------------------------------------------------------------

std::uint32_t GuestMemory::Map(std::uint32_t address, std::uint32_t length, int flags, int fd,
                               std::uint32_t page_offset, std::int32_t* error, int prot) {
    const auto fail = [error](int code) -> std::uint32_t {
        if (error != nullptr) {
            *error = -code;
        }
        return 0;
    };
    if (length == 0) {
        return fail(EINVAL);
    }
    // MAP_FIXED_NOREPLACE is a flag of its own, not a MAP_FIXED modifier:
    // callers pass it alone and expect the address or a failure, never a move.
    const bool fixed = (flags & (kMapFixed | kMapFixedNoReplace)) != 0;
    const bool anonymous = (flags & kMapAnonymous) != 0;
    if (!anonymous && fd < 0) {
        return fail(EBADF);
    }
    if ((flags & (kMapShared | kMapPrivate)) == 0) {
        return fail(EINVAL);
    }
    const std::uint64_t size = PageUp(length);
    if (size >= kAddressSpace) {
        return fail(ENOMEM);
    }
    prot &= 7;
    // What /proc/self/maps names the range with: the host file, as fstat and
    // readlink of the descriptor already answer.
    std::shared_ptr<const FileName> file;
    if (!anonymous) {
        FileName name;
        char link[64];
        char target[512];
        std::snprintf(link, sizeof(link), "/proc/self/fd/%d", fd);
        const ssize_t got = ::readlink(link, target, sizeof(target) - 1);
        if (got > 0) {
            name.path.assign(target, static_cast<std::size_t>(got));
        }
        struct stat about {};
        const bool known = ::fstat(fd, &about) == 0;
        if (known) {
            name.device = about.st_dev;
            name.inode = about.st_ino;
        }
        file = std::make_shared<const FileName>(std::move(name));
        // Asked before anything is taken away: a descriptor that cannot be read
        // (closed, write-only, a directory) must leave a MAP_FIXED range as it is.
        // Not a sized device shared with it (MapSharedFile): a graphics buffer
        // refuses a read and maps all the same.
        const bool device = known && (flags & kMapShared) != 0 && about.st_size > 0 &&
                            !S_ISREG(about.st_mode) && !S_ISDIR(about.st_mode);
        char first = 0;
        if (!device && ::pread(fd, &first, 1, static_cast<off_t>(page_offset) * static_cast<off_t>(kPageSize)) < 0) {
            return fail(errno);
        }
    }

    std::lock_guard<std::mutex> lock(mutex_);

    std::uint64_t start = 0;
    if (fixed) {
        if ((address & (kPageSize - 1)) != 0) {
            return fail(EINVAL);
        }
        start = address;
        const std::uint64_t end = start + size;
        if (end > kTaskSize || end > arena_.Size()) {
            return fail(ENOMEM);
        }
        const bool foreign = HasForeignMapping(start, end);
        if ((flags & kMapFixedNoReplace) != 0 && (foreign || Overlaps(start, end))) {
            return fail(EEXIST);
        }
        if (foreign) {
            // Replacing the heap, an image or a stack would be the guest
            // corrupting the container that runs it; refuse instead of obeying.
            return fail(ENOMEM);
        }
        // The bionic linker reserves a range with PROT_NONE and maps every
        // segment over it with MAP_FIXED, so replacing our own ranges is normal.
        std::vector<Range> removed;
        Carve(start, end, &removed);
        Release(removed);
        UnshareEdges(start, end);
    } else {
        // A hint is honoured when the range is free, like Linux does: jemalloc
        // checks whether it got the address it asked for and backs off if not.
        // On a 16 KiB kernel it may share a host page with private memory, not
        // with a shared file, and a shared file itself starts on a host page and
        // has its last one for itself (MapSharedFile), or it would be a copy.
        const std::uint64_t hint = address;
        const bool shared_file = !anonymous && (flags & kMapShared) != 0;
        const bool in_window = hint >= window_start_ && hint + size <= window_limit_;
        const bool low = hint >= kLowestHint && hint + size <= kLowHintEnd;
        if (hint != 0 && (hint & (kPageSize - 1)) == 0 && (in_window || low) &&
            !Overlaps(hint, hint + size) && !SharedLive(HostDown(hint), HostUp(hint + size)) &&
            (!shared_file || (HostDown(hint) == hint && !Overlaps(hint + size, HostUp(hint + size)) &&
                              !AnyMapped(hint + size, HostUp(hint + size)))) &&
            !HasForeignMapping(hint, hint + size)) {
            start = address;
        } else {
            start = FindGap(size);
            // Only this class's own ranges are in live_, so a gap it found can
            // still be inside the heap, an image or a thread stack. Mapping there
            // would hand the guest memory that already belongs to something else.
            if (start == 0 || HasForeignMapping(start, start + size)) {
                return fail(ENOMEM);
            }
        }
    }

    // Fresh pages must read as zero even when the arena recycled them; pages
    // untouched since the kernel gave them already do.
    const auto used = arena_.UsedPages(start, start + size);
    if (!arena_.Map(static_cast<std::uint32_t>(start), size)) {
        return fail(ENOMEM);
    }
    PurgeToZero(used.first, used.second - used.first);

    bool shared = false;
    if (!anonymous) {
        const off_t offset = static_cast<off_t>(page_offset) * static_cast<off_t>(kPageSize);
        shared = (flags & kMapShared) != 0 &&
                 MapSharedFile(start, size, fd, static_cast<std::uint64_t>(offset));
        std::size_t filled = shared ? size : 0;
        while (filled < size) {
            const ssize_t count = ::pread(fd, arena_.Ptr(static_cast<std::uint32_t>(start + filled)),
                                          static_cast<std::size_t>(size - filled),
                                          offset + static_cast<off_t>(filled));
            if (count < 0) {
                if (errno == EINTR) {
                    continue;
                }
                const int code = errno;
                arena_.Unmap(static_cast<std::uint32_t>(start), size);
                return fail(code);
            }
            if (count == 0) {
                break;  // short file: the rest stays zero, like Linux
            }
            filled += static_cast<std::size_t>(count);
        }
    }

    live_.emplace(start, Segment{start + size, anonymous, shared, prot,
                                 anonymous ? 0 : static_cast<std::uint64_t>(page_offset) * kPageSize,
                                 std::move(file), (prot & 4) != 0});
    if (prot == 0) {
        SyncAccess(start, start + size);
    }
    Report(size);
    return static_cast<std::uint32_t>(start);
}

// ---- mprotect --------------------------------------------------------------

void GuestMemory::SplitAt(std::uint64_t at) {
    auto it = live_.upper_bound(at);
    if (it == live_.begin()) {
        return;
    }
    --it;
    if (it->first < at && it->second.end > at) {
        Segment right = it->second;
        right.offset += at - it->first;
        it->second.end = at;
        live_.emplace(at, right);
    }
}

// The arena protects whole host pages, so a host page faults only when no
// guest page in it may be touched; on a 16 KiB host a lone 4 KiB guard page
// next to live data stays reachable for guest code, and only the container's
// own accesses are refused.
void GuestMemory::SyncAccess(std::uint64_t start, std::uint64_t end) {
    const std::uint64_t last = std::min(end, arena_.Size());
    enum Kind { kKeep, kOpen, kClose };
    Kind run = kKeep;
    std::uint64_t run_start = start;
    const auto flush = [&](std::uint64_t at) {
        if (run == kOpen) {
            arena_.Map(static_cast<std::uint32_t>(run_start), at - run_start);
        } else if (run == kClose) {
            arena_.Unmap(static_cast<std::uint32_t>(run_start), at - run_start);
            if (HostDown(run_start) != run_start || HostDown(at) != at) {
                static std::atomic<int> logged{0};
                if (logged.fetch_add(1, std::memory_order_relaxed) < 4) {
                    ARMBAT_LOG_WARN("Armbat",
                                    "memory: PROT_NONE 0x%08llx-0x%08llx is not on %llu KiB host pages: "
                                    "guest code faults there only where no other page in them is in use",
                                    static_cast<unsigned long long>(run_start),
                                    static_cast<unsigned long long>(at),
                                    static_cast<unsigned long long>(host_page_ / 1024));
                }
            }
        }
    };
    for (std::uint64_t page = start; page < last; page += kPageSize) {
        const bool open = arena_.IsMapped(static_cast<std::uint32_t>(page), kPageSize);
        bool committed = open;
        bool reachable = open;
        auto it = live_.upper_bound(page);
        if (it != live_.begin() && std::prev(it)->second.end > page) {
            committed = true;
            reachable = std::prev(it)->second.prot != 0;
        } else if (foreign_none_.count(page) != 0) {
            committed = true;
            reachable = false;
        }
        Kind kind = kKeep;
        if (committed && reachable && !open) {
            kind = kOpen;
        } else if (committed && !reachable && open) {
            kind = kClose;
        }
        if (kind != run) {
            flush(page);
            run = kind;
            run_start = page;
        }
    }
    flush(last);
}

std::int32_t GuestMemory::Protect(std::uint32_t address, std::uint32_t length, int prot) {
    if ((address & (kPageSize - 1)) != 0) {
        return -EINVAL;
    }
    if (length == 0) {
        return 0;
    }
    const std::uint64_t start = address;
    const std::uint64_t end = PageUp(start + length);
    if (end > kAddressSpace) {
        return -ENOMEM;
    }
    prot &= 7;

    std::lock_guard<std::mutex> lock(mutex_);
    // Calls `visit` for every guest page of [start, end) outside live_; false
    // from it stops the walk.
    const auto container_pages = [&](const auto& visit) {
        std::uint64_t cursor = start;
        auto it = live_.upper_bound(start);
        if (it != live_.begin() && std::prev(it)->second.end > start) {
            --it;
        }
        while (cursor < end) {
            if (it != live_.end() && it->first <= cursor) {
                cursor = std::max(cursor, it->second.end);
                ++it;
                continue;
            }
            const std::uint64_t gap_end = it != live_.end() ? std::min(it->first, end) : end;
            for (std::uint64_t page = cursor; page < gap_end; page += kPageSize) {
                if (!visit(page)) {
                    return false;
                }
            }
            cursor = gap_end;
        }
        return true;
    };
    // Every page has to be mapped, as on Linux.
    if (!container_pages([&](std::uint64_t page) {
            return arena_.IsMapped(static_cast<std::uint32_t>(page), kPageSize) ||
                   foreign_none_.count(page) != 0;
        })) {
        return -ENOMEM;
    }
    SplitAt(start);
    SplitAt(end);
    for (auto it = live_.lower_bound(start); it != live_.end() && it->first < end; ++it) {
        it->second.prot = prot;
        it->second.code |= (prot & 4) != 0;
    }
    container_pages([&](std::uint64_t page) {
        if (prot == 0) {
            foreign_none_.insert(page);
        } else if (foreign_none_.erase(page) != 0) {
            // Opened here: with its entry gone, SyncAccess no longer knows that
            // the closed page belongs to someone.
            arena_.Map(static_cast<std::uint32_t>(page), kPageSize);
        }
        return true;
    });
    SyncAccess(start, end);
    return 0;
}

// ---- /proc/self/maps -------------------------------------------------------

std::string GuestMemory::MapsText() const {
    struct Line {
        std::uint64_t start;
        std::uint64_t end;
        int prot;
        bool shared;
        std::uint64_t offset;
        const FileName* file;
        const char* special;
    };
    std::vector<Line> lines;
    const std::vector<std::pair<std::uint64_t, std::uint64_t>> committed = arena_.MappedRanges();
    std::lock_guard<std::mutex> lock(mutex_);
    lines.reserve(live_.size() + committed.size());
    for (const auto& [start, segment] : live_) {
        lines.push_back({start, segment.end, segment.prot, segment.shared, segment.offset,
                         segment.file.get(), nullptr});
    }
    // The container's own ranges (heap, images, stacks, the helper page): what
    // the arena has committed outside live_, plus the pages the guest protected.
    const auto add_container = [&](std::uint64_t from, std::uint64_t to, int prot) {
        if (from >= to) {
            return;
        }
        if (from <= kKuserPage && kKuserPage + kPageSize <= to) {
            if (from < kKuserPage) {
                lines.push_back({from, kKuserPage, prot, false, 0, nullptr, nullptr});
            }
            lines.push_back({kKuserPage, kKuserPage + kPageSize, 5, false, 0, nullptr, "[vectors]"});
            from = kKuserPage + kPageSize;
            if (from >= to) {
                return;
            }
        }
        lines.push_back({from, to, prot, false, 0, nullptr, nullptr});
    };
    for (const auto& [range_start, range_length] : committed) {
        std::uint64_t cursor = range_start;
        const std::uint64_t range_end = range_start + range_length;
        auto it = live_.upper_bound(cursor);
        if (it != live_.begin() && std::prev(it)->second.end > cursor) {
            --it;
        }
        for (; it != live_.end() && it->first < range_end; ++it) {
            add_container(cursor, std::min(it->first, range_end), 3);
            cursor = std::max(cursor, it->second.end);
        }
        add_container(cursor, range_end, 3);
    }
    for (const std::uint64_t page : foreign_none_) {
        lines.push_back({page, page + kPageSize, 0, false, 0, nullptr, nullptr});
    }
    std::sort(lines.begin(), lines.end(),
              [](const Line& a, const Line& b) { return a.start < b.start; });

    std::string text;
    text.reserve(lines.size() * 96);
    for (std::size_t index = 0; index < lines.size(); ++index) {
        Line line = lines[index];
        // Neighbouring anonymous container pieces with one protection are one
        // line, as the kernel merges adjacent VMAs.
        while (line.file == nullptr && line.special == nullptr && index + 1 < lines.size() &&
               lines[index + 1].start == line.end && lines[index + 1].file == nullptr &&
               lines[index + 1].special == nullptr && lines[index + 1].prot == line.prot &&
               lines[index + 1].shared == line.shared) {
            line.end = lines[++index].end;
        }
        const unsigned long long device = line.file != nullptr ? line.file->device : 0;
        char head[128];
        const int length = std::snprintf(
            head, sizeof(head), "%08llx-%08llx %c%c%c%c %08llx %02x:%02x %llu",
            static_cast<unsigned long long>(line.start), static_cast<unsigned long long>(line.end),
            (line.prot & 1) != 0 ? 'r' : '-', (line.prot & 2) != 0 ? 'w' : '-',
            (line.prot & 4) != 0 ? 'x' : '-', line.shared ? 's' : 'p',
            static_cast<unsigned long long>(line.offset), major(device), minor(device),
            static_cast<unsigned long long>(line.file != nullptr ? line.file->inode : 0));
        text.append(head, static_cast<std::size_t>(std::max(length, 0)));
        const char* name = line.special;
        if (line.file != nullptr && !line.file->path.empty()) {
            name = line.file->path.c_str();
        }
        if (name != nullptr) {
            text.append(static_cast<std::size_t>(std::max(kMapsNameColumn - length, 0)), ' ');
            text += ' ';
            text += name;
        }
        text += '\n';
    }
    return text;
}

std::uint32_t GuestMemory::Anonymous(std::uint32_t length) {
    std::int32_t error = 0;
    return Map(0, length, kMapPrivate | kMapAnonymous, -1, 0, &error);
}

void GuestMemory::ReleaseAnonymous(std::uint32_t address, std::uint32_t length) {
    if (address != 0) {
        Unmap(address, length);
    }
}

// ---- munmap ----------------------------------------------------------------

bool GuestMemory::Unmap(std::uint32_t address, std::uint32_t length) {
    if (length == 0) {
        return true;
    }
    if ((address & (kPageSize - 1)) != 0) {
        return false;
    }
    const std::uint64_t start = address;
    const std::uint64_t end = std::min<std::uint64_t>(PageUp(start + length), kAddressSpace);

    std::lock_guard<std::mutex> lock(mutex_);
    // Pages someone asked to keep split the range; each request is used once.
    std::vector<Range> pieces{Range{start, end}};
    for (auto kept = kept_.begin(); kept != kept_.end();) {
        if (kept->end <= start || kept->start >= end) {
            ++kept;
            continue;
        }
        std::vector<Range> rest;
        for (const Range& piece : pieces) {
            if (piece.end <= kept->start || piece.start >= kept->end) {
                rest.push_back(piece);
                continue;
            }
            if (piece.start < kept->start) {
                rest.push_back(Range{piece.start, kept->start});
            }
            if (piece.end > kept->end) {
                rest.push_back(Range{kept->end, piece.end});
            }
        }
        pieces.swap(rest);
        kept = kept_.erase(kept);
    }
    std::vector<Range> removed;
    for (const Range& piece : pieces) {
        Carve(piece.start, piece.end, &removed);
    }
    // Only what this class handed out is released: a munmap that reaches the
    // heap or an image by mistake removes nothing of theirs.
    Release(removed);
    return true;
}

bool GuestMemory::HeldCode(std::uint32_t address, std::uint32_t length) const {
    const std::uint64_t end = PageUp(std::uint64_t{address} + length);
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = live_.upper_bound(address);
    if (it != live_.begin() && std::prev(it)->second.end > address) {
        --it;
    }
    for (; it != live_.end() && it->first < end; ++it) {
        if (it->second.code) {
            return true;
        }
    }
    return false;
}

void GuestMemory::KeepOnUnmap(std::uint32_t address, std::uint32_t length) {
    const std::uint64_t start = address & ~static_cast<std::uint64_t>(kPageSize - 1);
    const std::uint64_t end = std::min<std::uint64_t>(
        PageUp(static_cast<std::uint64_t>(address) + length), kAddressSpace);
    if (start >= end) {
        return;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    kept_.push_back(Range{start, end});
}

// ---- madvise ---------------------------------------------------------------

std::int32_t GuestMemory::Advise(std::uint32_t address, std::uint32_t length, int advice) {
    // Same order as the kernel: validate the advice, then the arguments.
    switch (advice) {
        case 0:
        case 1:
        case 2:
        case 3:  // NORMAL RANDOM SEQUENTIAL WILLNEED
        case kMadvDontNeed:
        case kMadvRemove:
        case 10:
        case 11:
        case 12:
        case 13:  // DONTFORK DOFORK MERGEABLE UNMERGEABLE
        case 14:
        case 15:
        case 16:
        case 17:  // HUGEPAGE NOHUGEPAGE DONTDUMP DODUMP
            break;
        default:
            // Includes MADV_FREE (8): the 3.18 kernel the container reports has
            // no such advice, so callers take the MADV_DONTNEED path instead.
            return -EINVAL;
    }
    if ((address & (kPageSize - 1)) != 0) {
        return -EINVAL;
    }
    if (length == 0) {
        return 0;
    }
    if (advice == kMadvRemove) {
        return -EINVAL;  // only for shared/tmpfs mappings
    }

    const std::uint64_t start = address;
    const std::uint64_t end = std::min<std::uint64_t>(PageUp(start + length), kAddressSpace);

    std::lock_guard<std::mutex> lock(mutex_);
    bool gap = false;
    std::uint64_t cursor = start;
    auto it = live_.upper_bound(start);
    if (it != live_.begin() && std::prev(it)->second.end > start) {
        it = std::prev(it);
    }
    for (; it != live_.end() && it->first < end; ++it) {
        const std::uint64_t piece_start = std::max(it->first, start);
        const std::uint64_t piece_end = std::min(it->second.end, end);
        if (piece_start > cursor) {
            gap = true;
        }
        // DONTNEED on anonymous memory means "zero-fill on the next touch", and
        // an allocator that is told so stops clearing the pages itself: the
        // zeroing is not optional. File-backed private pages would be re-read
        // from the file, which the container does not track, so they are left
        // alone -- and their segment says so.
        if (advice == kMadvDontNeed && it->second.anonymous) {
            PurgeToZero(piece_start, piece_end - piece_start);
        }
        cursor = std::max(cursor, piece_end);
    }
    if (cursor < end) {
        gap = true;
    }
    return gap ? -ENOMEM : 0;
}

std::int32_t GuestMemory::Sync(std::uint32_t address, std::uint32_t length, int flags) {
    constexpr int kMsAsync = 1;
    constexpr int kMsInvalidate = 2;
    constexpr int kMsSync = 4;
    if ((flags & ~(kMsAsync | kMsInvalidate | kMsSync)) != 0 ||
        ((flags & kMsAsync) != 0 && (flags & kMsSync) != 0) ||
        (address & (kPageSize - 1)) != 0) {
        return -EINVAL;
    }
    if (length == 0) {
        return 0;
    }
    const std::uint64_t start = address;
    const std::uint64_t end = std::min<std::uint64_t>(PageUp(start + length), kAddressSpace);

    std::lock_guard<std::mutex> lock(mutex_);
    bool gap = false;
    std::uint64_t cursor = start;
    auto it = live_.upper_bound(start);
    if (it != live_.begin() && std::prev(it)->second.end > start) {
        it = std::prev(it);
    }
    for (; it != live_.end() && it->first < end; ++it) {
        const std::uint64_t piece_start = std::max(it->first, start);
        const std::uint64_t piece_end = std::min(it->second.end, end);
        if (piece_start > cursor) {
            gap = true;
        }
        // Only a piece that is the host file's own pages has anything to write
        // back; private and anonymous pages have no file to reach. The host
        // call wants host-page alignment (16 KiB on some devices), and syncing
        // a little more of the same file mapping is harmless.
        if (it->second.shared) {
            const std::uint64_t aligned = HostDown(piece_start);
            if (::msync(arena_.Base() + aligned, static_cast<std::size_t>(piece_end - aligned), flags) != 0) {
                return -errno;
            }
        }
        cursor = std::max(cursor, piece_end);
    }
    if (cursor < end) {
        gap = true;
    }
    return gap ? -ENOMEM : 0;
}

// ---- mremap ----------------------------------------------------------------

// The kernel's mremap on the guest's own ranges. The old range has to be one
// mapping as a device sees it: segments of live_, back to back, with one
// protection and one backing (anonymous, or one file at running offsets).
// Anything else -- a gap, the heap, an image, a stack -- is EFAULT.
//
// Anonymous memory and private file copies move by copying: the arena holds
// them as plain pages. A shared file mapping moves as the host file's own
// pages: the host's mremap(old, 0, new, MAYMOVE | FIXED, target) maps the same
// file pages a second time over the arena's reservation at the target, so the
// file stays shared and the arena never has a hole another host mapping could
// land in; the old range is then released as munmap releases it. Two things
// that needs are missing, and both answer ENOMEM, what a device answers when
// a mapping has no room to grow: a shared mapping cannot gain file pages in
// place (it grows only by moving, which sqlite and the other callers allow
// with MREMAP_MAYMOVE), and a private file copy cannot grow at all (the file
// is no longer at hand).
GuestMemory::RemapResult GuestMemory::Remap(std::uint32_t old_address, std::uint32_t old_length,
                                            std::uint32_t new_length, int flags,
                                            std::uint32_t new_address) {
    constexpr int kMayMove = 1;
    constexpr int kFixed = 2;
    RemapResult result;
    const auto fail = [&result](int code) {
        result.address = 0;
        result.error = -code;
        return result;
    };
    // MREMAP_DONTUNMAP (4) is newer than the kernel the container reports.
    if ((flags & ~(kMayMove | kFixed)) != 0 || ((flags & kFixed) != 0 && (flags & kMayMove) == 0) ||
        (old_address & (kPageSize - 1)) != 0) {
        return fail(EINVAL);
    }
    const bool fixed = (flags & kFixed) != 0;
    const std::uint64_t old_start = old_address;
    std::uint64_t old_size = PageUp(old_length);
    const std::uint64_t new_size = PageUp(new_length);
    if (new_size == 0) {
        return fail(EINVAL);
    }
    if (fixed) {
        if ((new_address & (kPageSize - 1)) != 0 || new_size > kTaskSize ||
            new_address > kTaskSize - new_size) {
            return fail(EINVAL);
        }
        if (old_start + old_size > new_address && new_address + new_size > old_start) {
            return fail(EINVAL);
        }
    }

    std::lock_guard<std::mutex> lock(mutex_);

    auto first = live_.upper_bound(old_start);
    if (first == live_.begin() || std::prev(first)->second.end <= old_start) {
        return fail(EFAULT);
    }
    --first;
    const std::uint64_t first_start = first->first;
    const Segment model = first->second;
    // An old length of 0 asks for a second mapping of the same pages, which
    // only a shared mapping has.
    if (old_size == 0 && !model.shared) {
        return fail(EINVAL);
    }
    std::uint64_t cursor = model.end;
    for (auto it = std::next(first); cursor < old_start + old_size; ++it) {
        if (it == live_.end() || it->first != cursor || it->second.anonymous != model.anonymous ||
            it->second.shared != model.shared || it->second.prot != model.prot ||
            it->second.file != model.file ||
            (!model.anonymous && it->second.offset != model.offset + (it->first - first_start))) {
            return fail(EFAULT);
        }
        cursor = it->second.end;
    }
    const std::uint64_t offset = model.anonymous ? 0 : model.offset + (old_start - first_start);
    result.executable = (model.prot & 4) != 0;
    result.file = model.file != nullptr ? model.file->path : std::string();
    result.offset = offset;

    // Shrinking in place: the tail goes, as by munmap. With MREMAP_FIXED the
    // kernel also drops the tail first and then moves what is left.
    if (new_size < old_size || (!fixed && new_size == old_size)) {
        std::vector<Range> removed;
        Carve(old_start + new_size, old_start + old_size, &removed);
        Release(removed);
        old_size = new_size;
        if (!fixed) {
            result.address = old_address;
            return result;
        }
    }
    if (new_size > old_size && !model.anonymous && !model.shared) {
        return fail(ENOMEM);
    }

    // Growing in place, when the pages after the range are free.
    const std::uint64_t old_end = old_start + old_size;
    const std::uint64_t grown_end = old_start + new_size;
    std::pair<std::uint64_t, std::uint64_t> used;
    // A low range (a wished address) never grows into the container's pages.
    if (!fixed && model.anonymous && grown_end <= kTaskSize && grown_end <= arena_.Size() &&
        (old_end > kLowHintEnd || grown_end <= kLowHintEnd) &&
        !Overlaps(old_end, grown_end) && !HasForeignMapping(old_end, grown_end) &&
        !SharedLive(old_end, HostUp(grown_end)) &&
        (used = arena_.UsedPages(old_end, grown_end),
         arena_.Map(static_cast<std::uint32_t>(old_end), grown_end - old_end))) {
        PurgeToZero(used.first, used.second - used.first);
        live_.emplace(old_end, Segment{grown_end, true, false, model.prot, 0, nullptr, model.code});
        if (model.prot == 0) {
            SyncAccess(old_end, grown_end);
        }
        result.address = old_address;
        return result;
    }
    if ((flags & kMayMove) == 0) {
        return fail(ENOMEM);
    }

    // Moving. A shared range moves as host pages, so both ends of the move sit
    // on host pages and nothing else is in the last one.
    if (model.shared && HostDown(old_start) != old_start) {
        return fail(ENOMEM);
    }
    std::uint64_t target = 0;
    if (fixed) {
        target = new_address;
        const std::uint64_t target_end = target + new_size;
        if (target_end > arena_.Size() || HasForeignMapping(target, target_end) ||
            (model.shared && (HostDown(target) != target || HostUp(target_end) > arena_.Size() ||
                              Overlaps(target_end, HostUp(target_end)) ||
                              AnyMapped(target_end, HostUp(target_end))))) {
            return fail(ENOMEM);
        }
        std::vector<Range> removed;
        Carve(target, target_end, &removed);
        Release(removed);
        UnshareEdges(target, target_end);
    } else {
        target = FindGap(new_size);
        if (target == 0 || HasForeignMapping(target, target + new_size)) {
            return fail(ENOMEM);
        }
    }
    used = arena_.UsedPages(target, target + new_size);
    if (!arena_.Map(static_cast<std::uint32_t>(target), new_size)) {
        return fail(ENOMEM);
    }
    if (model.shared) {
        void* const from = arena_.Base() + old_start;
        void* const to = arena_.Base() + target;
        if (::mremap(from, 0, static_cast<std::size_t>(new_size), MREMAP_MAYMOVE | MREMAP_FIXED, to) != to) {
            ARMBAT_LOG_WARN("Armbat", "memory: mremap of shared file pages 0x%08llx to 0x%08llx: %s",
                            static_cast<unsigned long long>(old_start),
                            static_cast<unsigned long long>(target), std::strerror(errno));
            arena_.Unmap(static_cast<std::uint32_t>(target), new_size);
            return fail(ENOMEM);
        }
        arena_.ShowFile(target, HostUp(target + new_size), true);
    } else {
        PurgeToZero(used.first, used.second - used.first);
        if (model.prot == 0) {
            // PROT_NONE pages are closed in the arena; they are released below.
            arena_.Map(static_cast<std::uint32_t>(old_start), old_size);
        }
        std::memcpy(arena_.Ptr(static_cast<std::uint32_t>(target)),
                    arena_.Ptr(static_cast<std::uint32_t>(old_start)), static_cast<std::size_t>(old_size));
    }
    live_.emplace(target, Segment{target + new_size, model.anonymous, model.shared, model.prot, offset, model.file,
                                  model.code});
    if (old_size != 0) {
        std::vector<Range> removed;
        Carve(old_start, old_end, &removed);
        Release(removed);
    }
    if (model.prot == 0) {
        SyncAccess(target, target + new_size);
    }
    result.address = static_cast<std::uint32_t>(target);
    return result;
}

// ---- brk -------------------------------------------------------------------

std::uint32_t GuestMemory::Break(std::uint32_t requested) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (requested == 0 || requested < brk_base_ || requested > brk_limit_) {
        return brk_current_;  // like Linux: failure answers with the current break
    }
    const std::uint32_t wanted = static_cast<std::uint32_t>(PageUp(requested));
    if (wanted > brk_mapped_end_) {
        // Like Linux: the heap never grows over another mapping.
        if (Overlaps(brk_mapped_end_, wanted) || AnyMapped(brk_mapped_end_, wanted)) {
            return brk_current_;
        }
        const auto used = arena_.UsedPages(brk_mapped_end_, wanted);
        if (!arena_.Map(brk_mapped_end_, wanted - brk_mapped_end_)) {
            return brk_current_;
        }
        PurgeToZero(used.first, used.second - used.first);
        Report(wanted - brk_mapped_end_);
        brk_mapped_end_ = wanted;
    } else if (requested < brk_current_) {
        // Unmapped, whatever mprotect made of the pages: they fault, go back to
        // the kernel, and are open and zero when the break grows again.
        if (wanted < brk_mapped_end_) {
            foreign_none_.erase(foreign_none_.lower_bound(wanted), foreign_none_.lower_bound(brk_mapped_end_));
            Release({Range{wanted, brk_mapped_end_, false}});
            brk_mapped_end_ = wanted;
        }
    }
    brk_current_ = requested;
    return requested;
}

}  // namespace armbat
