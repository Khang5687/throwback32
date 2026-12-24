// Modified for Throwback32: PageSize() and MappedRanges() for the guest's /proc/self/maps and PROT_NONE pages; guest pages are tracked at 4 KiB whatever the host's page is, so a 16 KiB kernel works; PastFile() knows where a shared view of a file goes past the file's end.
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <atomic>
#include <mutex>
#include <shared_mutex>
#include <utility>
#include <vector>

namespace armbat {

// Flat guest address space: guest address is a 32-bit offset into the arena, so
// host_pointer = Base() + guest_address and no pointer translation is needed.
//
// The full 4 GiB is reserved PROT_NONE up front; guest pages are committed
// lazily with Map(). A guest access to an uncommitted page faults, which is
// exactly the signal dynarmic's fastmem needs in order to fall back to the
// MemoryRead*/MemoryWrite* callbacks.
//
// The guest's page is always 4 KiB (its libraries are linked for that), the
// host's is 4 or 16 KiB. What is mapped is known per guest page; mprotect works
// on host pages, so a host page stays open while any guest page in it is
// mapped. On a 16 KiB kernel a guest page unmapped beside a mapped one is
// refused by IsMapped but does not fault.
class GuestArena {
public:
    static constexpr std::uint64_t kDefaultSize = 4ull << 30;
    static constexpr std::uint64_t kGuestPageSize = 4096;

    // `host_page_size` is 0 for the kernel's own; a test passes 16384 to run
    // the 16 KiB rules on a 4 KiB kernel (a multiple of the real page).
    explicit GuestArena(std::uint64_t size = kDefaultSize, std::uint64_t host_page_size = 0);
    ~GuestArena();

    GuestArena(const GuestArena&) = delete;
    GuestArena& operator=(const GuestArena&) = delete;

    bool Ok() const { return base_ != nullptr; }
    const char* Error() const { return error_; }

    std::byte* Base() const { return base_; }
    std::uint64_t Size() const { return size_; }
    // The host page: the granularity of protections and of host mmaps.
    std::uint64_t PageSize() const { return page_size_; }
    // Committed ranges as (start, length) of guest pages, in address order.
    std::vector<std::pair<std::uint64_t, std::uint64_t>> MappedRanges() const;

    // Commits the guest pages of [addr, addr+len) as readable and writable.
    // They hold whatever they held before: UsedPages() asked first says which
    // of them may not read as zero.
    bool Map(std::uint32_t addr, std::uint64_t len);

    // The part of [start, end) that may hold old bytes, as the smallest range
    // around every page mapped since the kernel last gave it; empty (0, 0) when
    // all of it reads as zero once mapped.
    std::pair<std::uint64_t, std::uint64_t> UsedPages(std::uint64_t start, std::uint64_t end) const;

    // Returns the memory of [start, end), whole host pages without a mapped
    // guest page, to the kernel, so they read as zero again. `replaced` says
    // the caller already put a fresh anonymous mapping there. False when the
    // kernel refused; the pages then count as used, as before.
    bool GiveBack(std::uint64_t start, std::uint64_t end, bool replaced);

    // Forgets the guest pages of [addr, addr+len), so a later Map() at the same
    // address is a fresh allocation. Every host page left without a mapped
    // guest page returns to PROT_NONE.
    bool Unmap(std::uint32_t addr, std::uint64_t len);

    // The hot path of the whole emulator: asked in front of every guest memory
    // access that did not go through fastmem, in front of every pointer argument
    // of an HLE call, and for every instruction the JIT fetches. Defined here so
    // that it inlines into its callers.
    bool IsMapped(std::uint32_t addr, std::uint64_t len = 1) const {
        const std::uint64_t start = addr;
        const std::uint64_t end = static_cast<std::uint64_t>(addr) + len;
        if (len == 0 || end > size_ || pages_ == nullptr) {
            return false;
        }
        const std::uint64_t first = start / kGuestPageSize;
        const std::uint64_t last = (end - 1) / kGuestPageSize;
        for (std::uint64_t index = first; index <= last; ++index) {
            if ((pages_[index].load(std::memory_order_acquire) & kMapped) == 0) {
                return false;
            }
        }
        return true;
    }

    // Marks the host pages of [start, end) as a shared view of a file, or not
    // one. Such a page is mapped and can still be SIGBUS: the file may be
    // shorter than the view, now or later (GuestMemory::MapSharedFile).
    void ShowFile(std::uint64_t start, std::uint64_t end, bool file);

    // Whether mapped memory at [addr, addr+len) is past the end of the file it
    // shows, where a touch is SIGBUS. `at` gets the first such address. Asks
    // the kernel, for a view of a file only; everything else is one more load.
    bool PastFile(std::uint32_t addr, std::uint32_t len, std::uint32_t* at = nullptr) const {
        const std::uint64_t first = addr / kGuestPageSize;
        const std::uint64_t last = (static_cast<std::uint64_t>(addr) + len - 1) / kGuestPageSize;
        for (std::uint64_t index = first; index <= last; ++index) {
            if ((pages_[index].load(std::memory_order_relaxed) & kFile) != 0) [[unlikely]] {
                return FindPastFile(addr, len, at);
            }
        }
        return false;
    }

    // Mapped, and not past the end of a file: what the container may read.
    bool CanRead(std::uint32_t addr, std::uint32_t len) const {
        return IsMapped(addr, len) && !PastFile(addr, len);
    }

    // End of the contiguous mapped range that contains `addr`, or 0 when the
    // address is not mapped. String scans use this to validate a whole run of
    // pages at once instead of asking about every byte.
    std::uint64_t MappedEnd(std::uint32_t addr) const;

    std::byte* Ptr(std::uint32_t addr) { return base_ + addr; }
    const std::byte* Ptr(std::uint32_t addr) const { return base_ + addr; }

private:
    // pages_: whether the guest page is mapped, whether it could have been
    // written since the kernel last gave it zeroed, and whether its host page
    // shows a file (whatever is mapped there of the guest's).
    static constexpr std::uint8_t kMapped = 1;
    static constexpr std::uint8_t kUsed = 2;
    static constexpr std::uint8_t kFile = 4;

    bool FindPastFile(std::uint32_t addr, std::uint32_t len, std::uint32_t* at) const;
    void Normalize();
    bool AnyPageMapped(std::uint64_t start, std::uint64_t end) const;

    std::byte* base_{nullptr};
    std::uint64_t size_{0};
    std::uint64_t page_size_{4096};
    const char* error_{"not initialised"};
    // One byte per guest page: the answer every guest load and store needs.
    // The JIT asks whether an address is mapped in front of each memory access,
    // so the answer cannot be a lock and a binary search -- that put a shared
    // mutex on the hottest path in the emulator. Mapping still goes through the
    // range list below, which is what MappedEnd answers from.
    std::unique_ptr<std::atomic<std::uint8_t>[]> pages_;
    // Held across the page marks and the mprotect when a host page holds more
    // than one guest page: two threads may map and unmap neighbours in it.
    std::mutex host_page_mutex_;
    // Guest threads map and query ranges concurrently: mmap from one thread while
    // another faults into the callbacks. Readers are the common case.
    mutable std::shared_mutex ranges_mutex_;
    std::vector<std::pair<std::uint64_t, std::uint64_t>> mapped_;
};

}  // namespace armbat
