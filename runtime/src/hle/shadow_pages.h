// Throwback32 file, GPL-3; see COPYING.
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
// EFAULT instead of a fault, so a caller that lets the kernel touch tracked
// memory has to switch tracking off for it.
#pragma once

#include <cstddef>
#include <cstdint>

namespace armbat::shadow_pages {

struct Counters {
    std::uint64_t write_faults = 0;  // clean pages the guest started to write
    std::uint64_t stale_reads = 0;   // stale pages refreshed on first touch
    std::uint64_t pulled = 0;        // bytes those refreshes copied in
    std::uint64_t fault_ns = 0;      // time spent answering faults
};

// The host page: the tracking granularity.
std::size_t PageSize();

// Starts tracking `length` bytes at `guest` (page aligned), mirrored by
// `other` (length bytes). Every page starts stale. Returns a slot, or -1
// when tracking is not possible (unaligned, no free slot, no handler); the
// caller keeps its own way of syncing then. Track, Untrack, Push and Expire
// for one slot must not run at the same time (the Vulkan bridge holds its
// device lock); the fault handler may run at any time.
int Track(std::byte* guest, std::byte* other, std::size_t length);

// Stops tracking; the guest pages are readable and writable again and keep
// what they hold (a stale page keeps old bytes).
void Untrack(int slot);

// Copies the pages the guest wrote since the last Push to the other copy and
// write-protects them again. Returns the bytes copied.
std::size_t Push(int slot);

// The other copy may have changed: every clean page becomes stale. Dirty
// pages keep the guest's bytes until the next Push.
void Expire(int slot);

// Reads and resets the counters (all slots).
Counters TakeCounters();

}  // namespace armbat::shadow_pages
