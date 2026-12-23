// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// Counters for tools/phone/launchbench.sh: how long the JIT spends translating,
// how long the GL driver spends on shaders, and how the frames are spread. All
// process-wide, relaxed atomics, no switch: the cost is a clock read around a
// translated block or a shader call and one per frame. StartBenchStats() runs a
// thread that logs one "bench:" line every two seconds (only when a counter
// moved), so the numbers sit in the app log next to the "gfx:" lines.
#pragma once

#include <atomic>
#include <cstdint>

namespace armbat::bench {

// A timed call: how many, and the total time in nanoseconds.
struct Timer {
    std::atomic<std::uint64_t> count{0};
    std::atomic<std::uint64_t> ns{0};
    void Add(std::uint64_t elapsed_ns) {
        count.fetch_add(1, std::memory_order_relaxed);
        ns.fetch_add(elapsed_ns, std::memory_order_relaxed);
    }
};

// The GL driver's shader work, as seen at the HLE boundary.
inline Timer g_shader_compile;  // glCompileShader
inline Timer g_shader_link;     // glLinkProgram
inline Timer g_shader_binary;   // glProgramBinary, glProgramBinaryOES

// Time between two buffer swaps of the same thread: <=16.7 ms, <=33.4, <=100,
// above 100 ms, and the longest one seen.
inline std::atomic<std::uint64_t> g_frames[4];
inline std::atomic<std::uint64_t> g_frame_max_ns{0};

// Guest code-cache invalidations (cacheflush, an executable mremap, a probe):
// calls, bytes, and how many guest threads (A32Machines) each one reached.
inline std::atomic<std::uint64_t> g_invalidate_calls{0};
inline std::atomic<std::uint64_t> g_invalidate_bytes{0};
inline std::atomic<std::uint64_t> g_machines_live{0};

// Processor time of the thread that makes the code image for the next start
// (KeepImages in a32_machine.cpp).
inline std::atomic<std::uint64_t> g_image_make_ns{0};

// Called by the swap handler with the interval since this thread's last swap.
inline void NoteFrame(std::uint64_t interval_ns) {
    const int bucket = interval_ns <= 16'700'000 ? 0 : interval_ns <= 33'400'000 ? 1
                       : interval_ns <= 100'000'000 ? 2 : 3;
    g_frames[bucket].fetch_add(1, std::memory_order_relaxed);
    std::uint64_t seen = g_frame_max_ns.load(std::memory_order_relaxed);
    while (interval_ns > seen &&
           !g_frame_max_ns.compare_exchange_weak(seen, interval_ns, std::memory_order_relaxed)) {
    }
}

// Starts the logging thread once per process. Safe to call again.
void StartBenchStats();

}  // namespace armbat::bench
