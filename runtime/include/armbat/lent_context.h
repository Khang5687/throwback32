// Throwback32 file, GPL-3; see COPYING.
#pragma once

#include <cstdint>

namespace armbat {

class GuestArena;

// A lent context (runtime/guest/attach.c) is a parked guest thread whose stack
// and bionic thread block a platform thread borrows. When that platform thread
// exits, the next one gets the same block, so the thread data the first one
// left there is cleared first, to what a new thread starts with: its pthread
// key values (emutls __thread data among them), its C++ thread_local destructor
// list and cleanup stack, errno, and the GL, dlerror, ART and TSan slots. The
// thread's identity stays: the self, thread and stack-guard slots and its tid.
// The allocator's thread cache lives in a key too and is dropped with the rest,
// not flushed back to the allocator.
//
// `tls` is the thread pointer the lender published. Returns false and writes
// nothing when the block there is not an Android 7 bionic thread block.
bool ClearLentThreadData(GuestArena& arena, std::uint32_t tls);

}  // namespace armbat
