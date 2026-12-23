/* Throwback32 file, GPL-3.0-or-later; see LICENSE.
 *
 * Shadows backend/arm64/code_sync.h in jitload-bench: counts what the arm64
 * build would do with 64-byte lines, and does it on an arm64 machine
 * (shim/oaknut/code_block.hpp).
 */

#pragma once

#include <cstddef>
#include <cstdint>

#include <mcl/stdint.hpp>
#include <oaknut/code_block.hpp>

#if defined(__aarch64__)
#    define CodeSync RealCodeSync
#    include_next "dynarmic/backend/arm64/code_sync.h"
#    undef CodeSync
#endif

namespace Dynarmic::Backend::Arm64 {

class CodeSync final {
public:
    CodeSync() = default;
    explicit CodeSync(oaknut::CodeBlock&) {}
    void Add(u32* start, std::size_t size) {
        const std::uintptr_t from = reinterpret_cast<std::uintptr_t>(start);
        const std::uint64_t lines = (from + size + 63) / 64 - from / 64;
        if (count++ == 16) {
            CountFinish();
            count = 1;
        }
        oaknut::maintenance_counts.dlines += lines;
        oaknut::maintenance_counts.ilines += lines;
#if defined(__aarch64__)
        real.Add(start, size);
#endif
    }
    void Finish() {
        CountFinish();
#if defined(__aarch64__)
        real.Finish();
#endif
    }

private:
    void CountFinish() {
        oaknut::maintenance_counts.calls += count != 0 ? 1 : 0;
        count = 0;
    }

#if defined(__aarch64__)
    RealCodeSync real;
#endif
    std::size_t count = 0;
};

}  // namespace Dynarmic::Backend::Arm64
