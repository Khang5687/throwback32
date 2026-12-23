// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// Page-granular change tracking for guest memory that mirrors another copy
// of the same bytes (a Vulkan shadow map: the guest window copy and the
// driver's own mapping). Instead of comparing every page at every sync, the
// guest copy is protected and the guest's first touch of a page says what
// happened to it:
//
//   stale  PROT_NONE. The other copy may have changed (the GPU wrote it).
//          The first access copies the page in from the other copy -> clean.
//   clean  PROT_READ. Both copies hold the same bytes. The first write
//          unprotects the page -> dirty.
//   dirty  read-write. The guest changed it; Push() copies it out -> clean.
//
// A SIGSEGV handler installed on top of the JIT's own (which chains to the
// crash handler) answers these faults and passes every other fault down.
// The handler only runs for faults inside a tracked range; nothing else in
// the process changes. A host system call handed a stale or clean page gets
// EFAULT instead of a fault, and a submit on another thread can protect a page
// again at any moment, also while the call waits. So the host kernel is never
// handed tracked memory: FindTracked finds it, and the guest kernel gives the
// call a buffer of its own (KernelPieces in guest_kernel.cpp).
//
// Only pages marked GPU-writable (MarkGpuWritable) can go stale on Expire:
// the other copy of the rest changes only through Push. A write fault on a
// page the GPU never writes takes a run of the clean pages after it as well,
// so a guest filling a buffer pays one fault per run, not per page; the
// extra pages are pushed unchanged when the guest does not get to them. The
// run follows a page the guest is writing (a stream), or pages a recent Push
// copied out together with the faulting page (warm: the same region of a
// per-frame ring, written again a few frames later; the region after it was
// another submit's and is left to its own fault). A stale-page fault right
// after a refreshed page refreshes a short run.
//
// Expire compares a clean GPU-writable page with the other copy first: a
// clean page was touched since the last Expire, and the guest is likely to
// touch it again, so when the GPU did not change it (a page that only shares
// a buffer's usage, or the GPU wrote nothing this frame) it stays clean and
// the next touch costs no fault. The compare never makes the guest page
// writable, so a guest write cannot slip in unseen. A page found unchanged
// at several waits in a row goes stale anyway, so a page the guest stopped
// touching is not read from the driver at every wait.
#pragma once

#include <cstddef>
#include <cstdint>

namespace armbat::shadow_pages {

struct Counters {
    std::uint64_t write_faults = 0;  // write faults on clean pages
    std::uint64_t write_ahead = 0;   // clean pages made writable without their own fault
    std::uint64_t stale_reads = 0;   // stale pages refreshed on first touch
    std::uint64_t read_ahead = 0;    // stale pages refreshed without their own fault
    std::uint64_t pulled = 0;        // bytes those refreshes copied in
    std::uint64_t expired = 0;       // clean pages made stale by Expire
    std::uint64_t verified = 0;      // clean GPU-writable pages Expire found unchanged and kept
    std::uint64_t kept = 0;          // clean pages Expire left alone (not GPU-writable)
    std::uint64_t protects = 0;      // mprotect calls (faults, pushes and expires)
    std::uint64_t fault_ns = 0;      // time spent answering faults
};

// The host page: the tracking granularity.
std::size_t PageSize();

// Starts tracking `length` bytes at `guest` (page aligned), mirrored by
// `other` (length bytes). Every page starts stale. `gpu` holds one byte per
// page, nonzero where the GPU may write the other copy (MarkGpuWritable);
// nullptr marks every page. Returns a slot, or -1 when tracking is not
// possible (unaligned, no free slot, no handler); the caller keeps its own
// way of syncing then. Track, Untrack, Push, Expire and MarkGpuWritable for
// one slot must not run at the same time (the Vulkan bridge holds its device
// lock); the fault handler may run at any time.
int Track(std::byte* guest, std::byte* other, std::size_t length, const std::uint8_t* gpu);

// Stops tracking; the guest pages are readable and writable again and keep
// what they hold (a stale page keeps old bytes).
void Untrack(int slot);

// Copies the pages the guest wrote since the last Push to the other copy and
// write-protects them again. Returns the bytes copied.
std::size_t Push(int slot);

// The other copy may have changed: every clean GPU-writable page becomes
// stale, but for the ones a compare finds unchanged (see above). Dirty pages
// keep the guest's bytes until the next Push.
void Expire(int slot);

// From now on the GPU may write [offset, offset + length) of the other copy:
// those pages go stale on Expire. A page never loses the mark.
void MarkGpuWritable(int slot, std::size_t offset, std::size_t length);

// The first tracked bytes in [address, address + length): where they start,
// from `address`, and how many there are. False: none. Costs one relaxed load
// while nothing is tracked. Any thread may ask, for memory whose tracking does
// not start or end meanwhile.
bool FindTracked(const void* address, std::size_t length, std::size_t* offset, std::size_t* count);

// Reads and resets the counters (all slots).
Counters TakeCounters();

}  // namespace armbat::shadow_pages
