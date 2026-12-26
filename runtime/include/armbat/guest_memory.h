// Modified for Throwback32: MAP_SHARED file mappings are the host file mapped into the arena, so two views of one file alias (ashmem/memfd mirrors, JIT RW+RX views); each range keeps its protection, file and offset; PROT_NONE is enforced (the pages fault); the guest's /proc/self/maps is written from this table; nothing is mapped at or above 0xfffff000, the 32-bit task size of an arm64 kernel; Sync is msync; Remap is mremap; KeepOnUnmap leaves chosen pages mapped through one munmap; the guest keeps 4 KiB pages on a 16 KiB kernel; an address that is only a wish is taken below the mmap window too (kLowestHint to kLowHintEnd), and one the container holds moves instead of failing.
#pragma once

#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <vector>

namespace armbat {

class GuestArena;

// Guest address-space manager behind mmap2 / munmap / madvise / brk.
//
// There is no demand paging: a mapping is committed immediately, anonymous
// pages read as zero, and file-backed pages are filled from the file at map
// time. What is tracked is *which ranges belong to the guest's allocator*, and
// the invariant that matters to a guest is the one a real kernel keeps:
//
//   every range handed out by Map() is a node of live_, ranges never overlap,
//   and nothing outside live_ (the heap, loaded images, thread stacks, the HLE
//   pages) can be unmapped, replaced or purged by the guest.
//
// bionic's allocator is the demanding caller. jemalloc purges pages with
// MADV_DONTNEED and remembers which pages it may hand out again without
// clearing them: an madvise that answers 0 without zeroing turns its calloc()
// into a source of uninitialized memory, which in this container showed up as a
// garbage thread-local resolver state and then as free(0xffffffff). Purge
// therefore has to mean purge, and the range table has to be exact, because a
// range that is both free and live is memory handed out twice.
//
// The guest's page is 4 KiB on every host. On a 16 KiB kernel four guest pages
// share a host page, which the arena opens while any of them is mapped; two
// rules keep files safe there. Memory placed by FindGap starts on a host page
// and shares none with another range, as an mmap on such a kernel does. And a
// host page that shows a file (MAP_SHARED) holds nothing but that mapping:
// before anything else is put in it, it becomes a private copy (UnshareEdges).
//
// All entry points take mutex_: guest threads are real host threads and call
// these concurrently.
class GuestMemory {
public:
    // Below the mmap window a wished address (mmap without MAP_FIXED) is taken
    // from kLowestHint, Android's vm.mmap_min_addr, up to kLowHintEnd: an engine
    // with its own loader asks for the address it was linked at (七夜HD:
    // 0x12000). From kLowHintEnd up to the window the container maps pages only
    // when it needs them (guest_container.cpp: contexts, signal stubs, HLE
    // stubs and data, heap, images), so a free page there is not the guest's.
    static constexpr std::uint32_t kLowestHint = 0x00008000;
    static constexpr std::uint32_t kLowHintEnd = 0x00d00000;

    GuestMemory(GuestArena& arena, std::uint32_t map_start, std::uint32_t map_limit,
                std::uint32_t brk_base, std::uint32_t brk_limit);
    GuestMemory(const GuestMemory&) = delete;
    GuestMemory& operator=(const GuestMemory&) = delete;

    // Returns the mapped address, or 0 with *error = -errno. `prot` is the
    // guest's PROT_* bits: PROT_NONE pages fault, the rest is recorded for
    // /proc/self/maps (the arena stays readable and writable underneath).
    std::uint32_t Map(std::uint32_t address, std::uint32_t length, int flags, int fd,
                      std::uint32_t page_offset, std::int32_t* error, int prot = 3);

    // mprotect: 0 or -errno (ENOMEM for a range that is partly unmapped).
    // Works on the guest's own ranges and on the container's (heap, images,
    // stacks): a guard page bionic puts under a stack has to fault either way.
    std::int32_t Protect(std::uint32_t address, std::uint32_t length, int prot);

    // The guest's /proc/self/maps: guest addresses, the guest's protections,
    // the file and offset each range was mapped from.
    std::string MapsText() const;

    // Anonymous guest memory for a buffer the container itself has to hand the
    // guest and keep alive: an APK asset a game reads through AAsset_getBuffer,
    // not a mapping the guest asked for. It lives in the mmap window, which is
    // the only region sized for whole packs, and never overlaps a mapping the
    // guest owns. ReleaseAnonymous is the matching free.
    std::uint32_t Anonymous(std::uint32_t length);
    void ReleaseAnonymous(std::uint32_t address, std::uint32_t length);

    // false only for EINVAL (unaligned address). Unmapping nothing succeeds,
    // like Linux.
    bool Unmap(std::uint32_t address, std::uint32_t length);

    // Whether [address, address + length) holds pages the guest could run code
    // from at any time since they were mapped. Blocks the JIT made of them have
    // to be dropped before the pages go: the next code there is other code, and
    // a guest flushes only what it writes itself.
    bool HeldCode(std::uint32_t address, std::uint32_t length) const;

    // The next munmap that covers [address, address + length) leaves those
    // pages mapped; it unmaps the rest of its range. For memory the guest
    // frees that an app still points into (see the context lender's dlerror
    // buffer in guest_container.cpp). Page-aligned outward.
    void KeepOnUnmap(std::uint32_t address, std::uint32_t length);

    // 0 or -errno, following the kernel: an unknown advice is EINVAL and a
    // range that is partly unmapped is ENOMEM.
    std::int32_t Advise(std::uint32_t address, std::uint32_t length, int advice);

    // msync: 0 or -errno, following the kernel: bad flags or an unaligned
    // address are EINVAL, a range that is partly unmapped is ENOMEM. Shared
    // file pieces go through the host's msync; other pages have nothing to write.
    std::int32_t Sync(std::uint32_t address, std::uint32_t length, int flags);

    // mremap. On success `address` is where the range now starts; `file` and
    // `offset` name the file a file mapping comes from, and `executable` says
    // whether the range may hold code (a moved range needs its JIT blocks
    // dropped). On failure `address` is 0 and `error` is -errno, following the
    // kernel: EINVAL for bad flags or lengths, EFAULT for a range that is not
    // one of the guest's own mappings, ENOMEM when it cannot grow.
    struct RemapResult {
        std::uint32_t address = 0;
        std::int32_t error = 0;
        bool executable = false;
        std::string file;
        std::uint64_t offset = 0;
    };
    RemapResult Remap(std::uint32_t old_address, std::uint32_t old_length,
                      std::uint32_t new_length, int flags, std::uint32_t new_address);

    // Returns the program break after the call, following Linux brk semantics.
    std::uint32_t Break(std::uint32_t requested);

private:
    struct FileName {
        std::string path;
        std::uint64_t device = 0;
        std::uint64_t inode = 0;
    };
    struct Segment {
        std::uint64_t end;
        bool anonymous;
        // The host file itself is mapped over these arena pages (MAP_SHARED).
        bool shared = false;
        int prot = 3;
        // File offset of the segment's first byte; a split keeps it exact.
        std::uint64_t offset = 0;
        std::shared_ptr<const FileName> file;
        // PROT_EXEC now or earlier (HeldCode).
        bool code = false;
    };
    struct Range {
        std::uint64_t start;
        std::uint64_t end;
        bool shared = false;
    };

    bool Overlaps(std::uint64_t start, std::uint64_t end) const;
    bool HasForeignMapping(std::uint64_t start, std::uint64_t end) const;
    bool AnyMapped(std::uint64_t start, std::uint64_t end) const;
    void Carve(std::uint64_t start, std::uint64_t end, std::vector<Range>* removed);
    std::uint64_t HostDown(std::uint64_t value) const { return value & ~(host_page_ - 1); }
    std::uint64_t HostUp(std::uint64_t value) const { return HostDown(value + host_page_ - 1); }
    // Hands removed ranges back to the arena and their memory to the kernel; a
    // shared piece first gets the arena's own anonymous reservation back in
    // place of the file. There is no smallest size: the next map of pages given
    // back needs no purge, so freeing now costs the same one madvise.
    void Release(const std::vector<Range>& removed);
    bool MapSharedFile(std::uint64_t start, std::uint64_t size, int fd, std::uint64_t offset);
    // Whether a shared mapping of live_ reaches into [start, end).
    bool SharedLive(std::uint64_t start, std::uint64_t end) const;
    // Turns the shared host pages that [start, end) only partly covers into
    // private copies, so what is put in the range never reaches the file.
    void UnshareEdges(std::uint64_t start, std::uint64_t end);
    // Lowest gap for `length` bytes inside the mmap window, starting on a host
    // page and reaching into no host page of another range.
    std::uint64_t FindGap(std::uint64_t length) const;
    void PurgeToZero(std::uint64_t start, std::uint64_t length);
    // Counts bytes mapped or freed; now and then says in the log how much
    // memory the process holds and how much was given back.
    void Report(std::uint64_t bytes);
    // PurgeToZero for guest pages that are only part of a host page.
    void ClearPages(std::uint64_t start, std::uint64_t end);
    // Splits the live_ node that straddles `at`, if any.
    void SplitAt(std::uint64_t at);
    // Closes the arena's pages of [start, end) that may not be touched and
    // opens the others: PROT_NONE ranges of the guest's own and container pages
    // the guest protected.
    void SyncAccess(std::uint64_t start, std::uint64_t end);

    GuestArena& arena_;
    const std::uint64_t host_page_;
    mutable std::mutex mutex_;
    std::map<std::uint64_t, Segment> live_;
    // Container pages (outside live_) the guest made PROT_NONE, by guest page.
    std::set<std::uint64_t> foreign_none_;
    // Ranges the next munmap over them leaves in place (KeepOnUnmap).
    std::vector<Range> kept_;
    std::uint64_t window_start_;
    std::uint64_t window_limit_;
    std::uint32_t brk_base_;
    std::uint32_t brk_limit_;
    std::uint32_t brk_current_;
    std::uint32_t brk_mapped_end_;
    // Address ranges whose memory went back to the kernel, in bytes; pages the
    // guest never touched count too.
    std::uint64_t given_back_ = 0;
    // Report: bytes since the last look, the time of the next one (steady
    // clock, seconds), and what the last line said.
    std::uint64_t moved_ = 0;
    std::int64_t next_look_ = 0;
    std::uint64_t told_resident_ = 0;
    std::uint64_t told_given_back_ = 0;
};

}  // namespace armbat
