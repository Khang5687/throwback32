// Throwback32 file, GPL-3.0-or-later; see LICENSE.
#include "armbat/bench.h"

#include <dynarmic/interface/translation_stats.h>

#include <sys/resource.h>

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
        const std::uint64_t sum = t.blocks + t.shared_copied + t.cache_clears + g_shader_compile.count.load() +
                                  g_shader_link.count.load() + g_shader_binary.count.load() +
                                  frames[0] + frames[1] + frames[2] + frames[3] + g_image_make_ns.load() + t.image_asked;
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
            "frames_le100=%llu frames_gt100=%llu frame_max_ms=%llu translate_unique=%llu "
            "translate_unique_pcs=%llu translate_other_cache=%llu translate_again=%llu "
            "invalidated_blocks=%llu code_caches=%llu machines=%llu invalidate_calls=%llu "
            "invalidate_kb=%llu shared_copied=%llu shared_copy_ms=%llu shared_published=%llu "
            "shared_stale=%llu shared_private=%llu verify_checked=%llu verify_mismatch=%llu "
            "verify_last_pc=0x%llx verify_last_offset=%llu shared_waits=%llu shared_wait_ms=%llu "
            "verify_guest_changed=%llu verify_ir_differs=%llu verify_host_differs=%llu",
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
            static_cast<unsigned long long>(Ms(g_frame_max_ns.load())),
            static_cast<unsigned long long>(t.unique_blocks),
            static_cast<unsigned long long>(t.unique_pcs),
            static_cast<unsigned long long>(t.other_cache),
            static_cast<unsigned long long>(t.again_same_cache),
            static_cast<unsigned long long>(t.invalidated_blocks),
            static_cast<unsigned long long>(t.code_caches),
            static_cast<unsigned long long>(g_machines_live.load()),
            static_cast<unsigned long long>(g_invalidate_calls.load()),
            static_cast<unsigned long long>(g_invalidate_bytes.load() / 1024),
            static_cast<unsigned long long>(t.shared_copied),
            static_cast<unsigned long long>(Ms(t.shared_copy_ns)),
            static_cast<unsigned long long>(t.shared_published),
            static_cast<unsigned long long>(t.shared_stale),
            static_cast<unsigned long long>(t.shared_private),
            static_cast<unsigned long long>(t.verify_checked),
            static_cast<unsigned long long>(t.verify_mismatch),
            static_cast<unsigned long long>(t.verify_last_pc),
            static_cast<unsigned long long>(t.verify_last_offset),
            static_cast<unsigned long long>(t.shared_waits),
            static_cast<unsigned long long>(Ms(t.shared_wait_ns)),
            static_cast<unsigned long long>(t.verify_guest_changed),
            static_cast<unsigned long long>(t.verify_ir_differs),
            static_cast<unsigned long long>(t.verify_host_differs));
        // What getting code ready costs beside the timers on the other two
        // lines: the time of the threads that only do that, the blocks taken from the
        // code image (no clock runs there), and the page faults of the process,
        // Android's own code in it included.
        rusage used{};
        ::getrusage(RUSAGE_SELF, &used);
        ARMBAT_LOG_INFO(
            "Armbat",
            "bench: up_ms=%llu saved_unpack_ms=%llu image_asked=%llu image_read_kb=%llu image_read_ms=%llu "
            "image_make_ms=%llu faults_minor=%llu faults_major=%llu",
            static_cast<unsigned long long>(up_ms),
            static_cast<unsigned long long>(Ms(t.saved_unpack_ns)),
            static_cast<unsigned long long>(t.image_asked),
            static_cast<unsigned long long>(t.image_read_bytes / 1024),
            static_cast<unsigned long long>(Ms(t.image_read_ns)),
            static_cast<unsigned long long>(Ms(g_image_make_ns.load())),
            static_cast<unsigned long long>(used.ru_minflt),
            static_cast<unsigned long long>(used.ru_majflt));
        // The saved-translation fields on a line of their own with the same up_ms
        // (the log cuts a line at about 1 KB); the report merges the two.
        ARMBAT_LOG_INFO(
            "Armbat",
            "bench: up_ms=%llu saved_indexed=%llu saved_open_ms=%llu saved_loaded=%llu "
            "saved_load_ms=%llu saved_stale=%llu saved_bad=%llu saved_written=%llu "
            "saved_dropped=%llu saved_verify_checked=%llu saved_verify_mismatch=%llu "
            "image_blocks=%llu image_check_ms=%llu image_killed=%llu "
            "ahead_made=%llu ahead_ms=%llu ahead_taken=%llu ahead_stale=%llu",
            static_cast<unsigned long long>(up_ms),
            static_cast<unsigned long long>(t.saved_indexed),
            static_cast<unsigned long long>(Ms(t.saved_open_ns)),
            static_cast<unsigned long long>(t.saved_loaded),
            static_cast<unsigned long long>(Ms(t.saved_load_ns)),
            static_cast<unsigned long long>(t.saved_stale),
            static_cast<unsigned long long>(t.saved_bad),
            static_cast<unsigned long long>(t.saved_written),
            static_cast<unsigned long long>(t.saved_dropped),
            static_cast<unsigned long long>(t.saved_verify_checked),
            static_cast<unsigned long long>(t.saved_verify_mismatch),
            static_cast<unsigned long long>(t.image_blocks),
            static_cast<unsigned long long>(Ms(t.image_check_ns)),
            static_cast<unsigned long long>(t.image_killed),
            static_cast<unsigned long long>(t.ahead_made),
            static_cast<unsigned long long>(Ms(t.ahead_ns)),
            static_cast<unsigned long long>(t.ahead_taken),
            static_cast<unsigned long long>(t.ahead_stale));
    }
}

}  // namespace

void StartBenchStats() {
    static std::once_flag once;
    std::call_once(once, [] { std::thread(Loop).detach(); });
}

}  // namespace armbat::bench
