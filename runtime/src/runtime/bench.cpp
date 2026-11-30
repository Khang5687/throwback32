// Throwback32 file, GPL-3.0-or-later; see LICENSE.
#include "armbat/bench.h"

#include <dynarmic/interface/translation_stats.h>

#include <chrono>
#include <mutex>
#include <thread>

#include "armbat/log.h"

namespace armbat::bench {
namespace {

std::uint64_t Ms(std::uint64_t ns) { return ns / 1'000'000; }

void Loop() {
    const auto start = std::chrono::steady_clock::now();
    std::uint64_t last_sum = 0;
    for (;;) {
        std::this_thread::sleep_for(std::chrono::seconds(2));
        const Dynarmic::TranslationStats t = Dynarmic::GetTranslationStats();
        const std::uint64_t frames[4] = {
            g_frames[0].load(std::memory_order_relaxed), g_frames[1].load(std::memory_order_relaxed),
            g_frames[2].load(std::memory_order_relaxed), g_frames[3].load(std::memory_order_relaxed)};
        const std::uint64_t sum = t.blocks + t.cache_clears + g_shader_compile.count.load() +
                                  g_shader_link.count.load() + g_shader_binary.count.load() +
                                  frames[0] + frames[1] + frames[2] + frames[3];
        if (sum == last_sum) {
            continue;
        }
        last_sum = sum;
        const auto up_ms = static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - start)
                .count());
        // One line, key=value, cumulative since the process started (the thread
        // starts with the first CPU, a few ms after launch).
        ARMBAT_LOG_INFO(
            "Armbat",
            "bench: up_ms=%llu translate_blocks=%llu translate_ir_ms=%llu translate_emit_ms=%llu "
            "translate_code_kb=%llu cache_clears=%llu compile_n=%llu compile_ms=%llu link_n=%llu "
            "link_ms=%llu binary_n=%llu binary_ms=%llu frames_le16=%llu frames_le33=%llu "
            "frames_le100=%llu frames_gt100=%llu frame_max_ms=%llu",
            static_cast<unsigned long long>(up_ms), static_cast<unsigned long long>(t.blocks),
            static_cast<unsigned long long>(Ms(t.ir_ns)),
            static_cast<unsigned long long>(Ms(t.emit_ns)),
            static_cast<unsigned long long>(t.code_bytes / 1024),
            static_cast<unsigned long long>(t.cache_clears),
            static_cast<unsigned long long>(g_shader_compile.count.load()),
            static_cast<unsigned long long>(Ms(g_shader_compile.ns.load())),
            static_cast<unsigned long long>(g_shader_link.count.load()),
            static_cast<unsigned long long>(Ms(g_shader_link.ns.load())),
            static_cast<unsigned long long>(g_shader_binary.count.load()),
            static_cast<unsigned long long>(Ms(g_shader_binary.ns.load())),
            static_cast<unsigned long long>(frames[0]), static_cast<unsigned long long>(frames[1]),
            static_cast<unsigned long long>(frames[2]), static_cast<unsigned long long>(frames[3]),
            static_cast<unsigned long long>(Ms(g_frame_max_ns.load())));
    }
}

}  // namespace

void StartBenchStats() {
    static std::once_flag once;
    std::call_once(once, [] { std::thread(Loop).detach(); });
}

}  // namespace armbat::bench
