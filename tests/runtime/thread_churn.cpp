// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// `tb32-thread-churn <tb32-threadchurn.apk> <cache-directory> [threads]`
//
// Platform threads that call a guest native once and exit, the way ART's short
// Java threads do, must not leave anything behind. Each thread here takes a
// lent context through GuestContainer::RunOnGuestThread, runs churn_work
// (tests/hard/threadchurn.c: a __thread block, a pthread key with a
// destructor, the allocator's thread cache) and exits, eight at a time. Every
// 1000 threads it prints the process RSS, the guest allocator's bytes in use
// and how many key buffers no destructor has freed yet.
//
// One "CHURN <name> PASS|FAIL detail" line per check, then "CHURN DONE
// fails=N"; the exit status is 0 only when nothing failed. Defaults to 10000
// threads.

#include <unistd.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

#include "armbat/a32_machine.h"
#include "armbat/guest_container.h"
#include "armbat/log.h"

namespace {

constexpr int kBatch = 8;
constexpr int kBaselineThreads = 1000;
// Growth allowed between the baseline and the end. A leak of the three things
// churn_work leaves per thread is over 24 KiB a thread: 9000 threads leak more
// than 200 MiB of RSS and of guest heap.
constexpr long kRssSlackKib = 16 * 1024;
constexpr long kHeapSlackKib = 1024;

long RssKib() {
    std::ifstream statm("/proc/self/statm");
    long size = 0;
    long resident = 0;
    statm >> size >> resident;
    return resident * (::sysconf(_SC_PAGESIZE) / 1024);
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 3) {
        std::fprintf(stderr, "usage: tb32-thread-churn <tb32-threadchurn.apk> <cache-directory> [threads]\n");
        return 2;
    }
    const int threads = argc > 3 ? std::atoi(argv[3]) : 10000;
    if (threads <= kBaselineThreads) {
        std::fprintf(stderr, "threads must be more than %d\n", kBaselineThreads);
        return 2;
    }

    armbat::GuestContainer container;
    std::string error;
    if (!container.Start(&error)) {
        std::fprintf(stderr, "container: %s\n", error.c_str());
        return 125;
    }
    const std::string report = container.LoadApk(argv[1], argv[2], 0, &error);
    if (!error.empty()) {
        std::fputs(report.c_str(), stderr);
        std::fprintf(stderr, "error: %s\n", error.c_str());
        return 125;
    }
    const std::uint32_t work = container.FindExport("churn_work");
    const std::uint32_t live = container.FindExport("churn_live");
    const std::uint32_t heap = container.FindExport("churn_heap_kb");
    if (work == 0 || live == 0 || heap == 0) {
        std::fprintf(stderr, "error: churn_work=0x%08x churn_live=0x%08x churn_heap_kb=0x%08x\n",
                     work, live, heap);
        return 125;
    }
    armbat::A32Machine& machine = container.Machine();
    const auto ask = [&machine](std::uint32_t entry) {
        return static_cast<std::int32_t>(machine.CallFunction(entry, {}));
    };

    int fails = 0;
    const auto check = [&fails](const char* name, bool ok, const std::string& detail) {
        std::printf("CHURN %s %s %s\n", name, ok ? "PASS" : "FAIL", detail.c_str());
        std::fflush(stdout);
        fails += ok ? 0 : 1;
    };

    int refused = 0;
    int wrong = 0;
    long base_rss = 0;
    int base_heap = 0;
    const auto start = std::chrono::steady_clock::now();
    for (int done = 0; done < threads;) {
        const int batch = std::min(kBatch, threads - done);
        std::vector<std::thread> group;
        std::vector<int> answers(batch, 0);
        std::vector<char> ran(batch, 0);
        for (int i = 0; i < batch; ++i) {
            const int seed = done + i;
            group.emplace_back([&, i, seed] {
                std::uint32_t low = 0;
                std::uint32_t high = 0;
                ran[i] = container.RunOnGuestThread(work, {static_cast<std::uint32_t>(seed)}, &low,
                                                    &high)
                             ? 1
                             : 0;
                answers[i] = static_cast<std::int32_t>(low);
            });
        }
        for (std::thread& thread : group) {
            thread.join();
        }
        for (int i = 0; i < batch; ++i) {
            const int seed = done + i;
            refused += ran[i] == 0 ? 1 : 0;
            wrong += ran[i] != 0 && answers[i] != (seed & 0xff) ? 1 : 0;
        }
        const int before = done;
        done += batch;
        if (done / 1000 != before / 1000 || done == threads) {
            const long rss = RssKib();
            const int heap_kb = ask(heap);
            const double seconds =
                std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
            std::printf("CHURN at threads=%d rss_kib=%ld heap_kib=%d live=%d seconds=%.1f\n", done,
                        rss, heap_kb, ask(live), seconds);
            std::fflush(stdout);
            if (base_rss == 0 && done >= kBaselineThreads) {
                base_rss = rss;
                base_heap = heap_kb;
            }
        }
    }

    // The last lenders run their destructors on their own threads after they
    // hand their slot on; give them a moment.
    int left = ask(live);
    for (int wait = 0; wait < 300 && left != 0; ++wait) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        left = ask(live);
    }
    const long end_rss = RssKib();
    const int end_heap = ask(heap);

    check("calls", refused == 0 && wrong == 0,
          "refused=" + std::to_string(refused) + " wrong_answers=" + std::to_string(wrong));
    check("key_destructors", left == 0,
          "key buffers never freed: " + std::to_string(left) + " of " + std::to_string(threads));
    check("guest_heap_flat", end_heap - base_heap <= kHeapSlackKib,
          "heap_kib " + std::to_string(base_heap) + " -> " + std::to_string(end_heap));
    // The RSS holds the sanitizer's own memory. TSan drops and refills its shadow
    // when it likes: the same build read 306 -> 310 MiB and 259 -> 304 MiB. ASan
    // on aarch64 read 839 -> 872 MiB where the plain build stays at 49 MiB.
#if defined(__SANITIZE_THREAD__) || (defined(__SANITIZE_ADDRESS__) && defined(__aarch64__))
    constexpr bool kRssIsOurs = false;
#else
    constexpr bool kRssIsOurs = true;
#endif
    check("rss_flat", !kRssIsOurs || end_rss - base_rss <= kRssSlackKib,
          "rss_kib " + std::to_string(base_rss) + " -> " + std::to_string(end_rss) + " over " +
              std::to_string(threads - kBaselineThreads) + " threads");
    std::printf("CHURN DONE fails=%d\n", fails);
    std::fflush(stdout);
    armbat::LogFlush();
    // _Exit, not return: destroying the container would free its kernel and
    // HLE table under the platform threads still parked in guest code (see
    // tests/run_tool.cpp).
    std::_Exit(fails == 0 ? 0 : 1);
}
