/* Throwback32 file, GPL-3.0-or-later; see LICENSE.
 *
 * Shadows oaknut's code_block.hpp in jitload-bench (see mcl/macro/architecture.hpp
 * next to it): the same interface over plain memory, and instead of doing cache
 * maintenance it counts what the arm64 build would do with 64-byte lines. On an
 * arm64 machine it does the maintenance too: that is part of what a block costs.
 */

#pragma once

#include <cstddef>
#include <cstdint>
#include <new>

#include <sys/mman.h>

#if defined(__aarch64__)
#    define CodeBlock RealCodeBlock
#    include_next <oaknut/code_block.hpp>
#    undef CodeBlock
#else
namespace oaknut {

class RealCodeBlock {
public:
    explicit RealCodeBlock(std::size_t size) : m_size(size) {
        void* const mapped = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE | MAP_NORESERVE, -1, 0);
        if (mapped == MAP_FAILED) {
            throw std::bad_alloc{};
        }
        m_memory = static_cast<std::uint32_t*>(mapped);
    }
    ~RealCodeBlock() { munmap(m_memory, m_size); }
    RealCodeBlock(const RealCodeBlock&) = delete;
    RealCodeBlock& operator=(const RealCodeBlock&) = delete;

    std::uint32_t* ptr() const { return m_memory; }
    void protect() {}
    void unprotect() {}
    void invalidate(std::uint32_t*, std::size_t) {}

protected:
    std::uint32_t* m_memory = nullptr;
    std::size_t m_size = 0;
};

}  // namespace oaknut
#endif

namespace oaknut {

struct MaintenanceCounts {
    std::uint64_t calls = 0;   // each: two DSBs and an ISB
    std::uint64_t dlines = 0;  // DC CVAU
    std::uint64_t ilines = 0;  // IC IVAU
};
inline thread_local MaintenanceCounts maintenance_counts;

class CodeBlock : public RealCodeBlock {
public:
    using RealCodeBlock::RealCodeBlock;

    void invalidate(std::uint32_t* mem, std::size_t size) {
        const std::uintptr_t start = reinterpret_cast<std::uintptr_t>(mem);
        const std::uint64_t lines = (start + size + 63) / 64 - start / 64;
        ++maintenance_counts.calls;
        maintenance_counts.dlines += lines;
        maintenance_counts.ilines += lines;
        RealCodeBlock::invalidate(mem, size);
    }
    void invalidate_all() { invalidate(m_memory, m_size); }
};

}  // namespace oaknut
