/* Throwback32 file, GPL-3.0-or-later; see LICENSE.
 *
 * jitload-bench's modes for translating ahead (Jit::TranslateAhead).
 *
 * ahead: a first launch with 0, 1 and 2 threads that translate ahead, in one
 * run. The guest thread asks for the blocks of the trace in order and spins
 * between two of them for as long as a guest runs one on average. The trace is
 * a walk over the library, so it asks for both ways of nearly every branch: the
 * threads are right more often than in a game, and it leaves them less time.
 * ahead-check: the blocks that were made ahead are right, code that changes
 * before its first run without a word to anybody is seen, only what was asked
 * for is saved, and nothing that memory can hold stops the threads.
 */

#pragma once

// Threads that translate ahead for `store`, as StartAhead has them (a32_machine.cpp).
class AheadThreads {
public:
    AheadThreads(std::shared_ptr<A32::SharedCode> store, int count) : store_(std::move(store)) {
        for (int i = 0; i < count; ++i) {
            threads_.emplace_back([this] {
                Thread own{store_, 4 * 1024 * 1024};
                while (!stop_.load(std::memory_order_relaxed)) {
                    own.space->TranslateAhead();
                }
                ++stopped_;
            });
        }
        while (count != 0 && !store_->impl->ahead.load()) {
            std::this_thread::yield();
        }
    }
    ~AheadThreads() {
        stop_ = true;
        store_->impl->new_blocks = A32::SharedCode::Impl::kNewBeforeAhead;  // or LookAhead() wakes nobody
        // They wait for work; a block where nothing is mapped wakes them, a
        // new one each time.
        A32::PackedBlock::Link nowhere{0xfffff000, 0, 0};
        while (stopped_ != static_cast<int>(threads_.size())) {
            nowhere.target += u64{1} << 32;
            store_->impl->LookAhead({&nowhere, 1}, 0);
            std::this_thread::yield();
        }
        for (std::thread& thread : threads_) {
            thread.join();
        }
    }

private:
    std::shared_ptr<A32::SharedCode> store_;
    std::atomic<bool> stop_{false};
    std::atomic<int> stopped_{0};
    std::vector<std::thread> threads_;
};

// What no Jit has taken. Looks into the blocks, so not while a thread is ahead
// that could drop one.
std::vector<u64> LeftAhead(A32::SharedCode& store) {
    std::vector<u64> left;
    for (std::atomic<A32::PackedBlock*>& place : store.impl->ahead.load()->blocks) {
        if (const A32::PackedBlock* const block = place.load()) {
            left.push_back(block->descriptor);
        }
    }
    return left;
}

// How long the guest thread stands still for blocks, in ms.
double FirstLaunch(const std::vector<u64>& trace, int helpers, double run_us) {
    auto store = std::make_shared<A32::SharedCode>();
    Thread guest{store};
    AheadThreads ahead{store, helpers};
    const TranslationStats a = GetTranslationStats();
    double waited = 0;
    for (const u64 value : trace) {
        const auto t0 = Clock::now();
        guest.space->GetOrEmit(IR::LocationDescriptor{value});
        const auto t1 = Clock::now();
        waited += Ns(t1 - t0) / 1e6;
        while (Ns(Clock::now() - t1) < run_us * 1000) {
        }
    }
    const TranslationStats b = GetTranslationStats();
    const u64 made = b.ahead_made - a.ahead_made;
    std::printf("%d threads ahead: %8.1f ms waiting for blocks, %7llu made by the guest thread; ahead %7llu made in %.0f ms, %llu of them taken\n",
                helpers, waited, static_cast<unsigned long long>(b.blocks - a.blocks), static_cast<unsigned long long>(made),
                static_cast<double>(b.ahead_ns - a.ahead_ns) / 1e6, static_cast<unsigned long long>(b.ahead_taken - a.ahead_taken));
    return waited;
}

int AheadBench(const std::vector<u64>& trace, double run_us) {
    std::printf("%zu blocks, the guest runs %.0f us between two\n", trace.size(), run_us);
    for (int round = 0; round < 3; ++round) {
        for (const int helpers : {0, 1, 2}) {
            FirstLaunch(trace, helpers, run_us);
        }
    }
    return 0;
}

// Two launches of the trace: the first with threads ahead, the second from what it saved.
void CheckAheadIsRight(const std::string& file, const std::vector<u64>& trace) {
    // What the file gets without them. A block or two can't be saved at all.
    const auto written = [&] {
        ::unlink(file.c_str());
        const u64 before = GetTranslationStats().saved_written;
        auto store = std::make_shared<A32::SharedCode>();
        store->SaveTo(file, 1, 256u << 20, false, false);
        Thread guest{store};
        GetAll(guest, trace);
        return GetTranslationStats().saved_written - before;
    };
    const u64 alone = written();
    ::unlink(file.c_str());
    Checker checker;
    std::vector<u64> unused;
    const TranslationStats a = GetTranslationStats();
    {
        auto store = std::make_shared<A32::SharedCode>();
        store->SaveTo(file, 1, 256u << 20, false, false);
        Thread guest{store};
        Thread other{store};
        {
            AheadThreads ahead{store, 2};
            GetAll(guest, trace);
            GetAll(other, trace);
        }
        checker.Check(guest, trace, "a first launch with threads ahead");
        checker.Check(other, trace, "its second thread");
        // A block that a guest thread made at the same moment is left too.
        const std::unordered_set<u64> asked{trace.begin(), trace.end()};
        for (const u64 value : LeftAhead(*store)) {
            if (!asked.contains(value)) {
                unused.push_back(value);
            }
        }
    }
    const TranslationStats b = GetTranslationStats();
    const u64 taken = b.ahead_taken - a.ahead_taken;
    if (taken == 0 || b.ahead_stale != a.ahead_stale) {
        Wrong("no block was made ahead, or one of code that never changed was refused", 0);
    }
    auto store = std::make_shared<A32::SharedCode>();
    store->SaveTo(file, 1, 256u << 20, false, false);
    Thread guest{store};
    for (const u64 value : unused) {
        if (store->impl->saved.load()->Has(value)) {
            Wrong("a block that nobody asked for was saved", value);
        }
    }
    GetAll(guest, trace);
    checker.Check(guest, trace, "the second launch");
    const TranslationStats c = GetTranslationStats();
    if (b.saved_written - a.saved_written != alone || c.blocks - b.blocks != trace.size() - alone) {
        Wrong("the file has other blocks than without the threads", 0);
    }
    std::printf("  %llu blocks made ahead, %llu taken, all right, now and from the file; %zu left unused\n",
                static_cast<unsigned long long>(b.ahead_made - a.ahead_made), static_cast<unsigned long long>(taken), unused.size());
}

// In image_modes.h.
void CheckAheadBesideAnImage(const std::string& file, const std::vector<u64>& trace);

// A program writes code that never ran and tells nobody (the runtime then has
// no invalidation either), and runs it. Threads ahead are at that code at the
// same moment. Then it changes code that ran, and says so.
void CheckQuietChanges(const std::string& file, double seconds) {
    const std::vector<u64> all = MakeRaceCode();
    auto random = [generator = std::mt19937{92}]() mutable { return static_cast<u32>(generator()); };
    const TranslationStats a = GetTranslationStats();
    u64 changed = 0;
    const auto holds = [](Thread& thread, u32 f, u32 version) {
        const u32* const code = reinterpret_cast<const u32*>(thread.space->GetOrEmit(IR::LocationDescriptor{DescriptorOf(f)}));
        for (u32 word = 0; word < 64; ++word) {
            const u32 bits = (code[word] >> 5) & 0xffff;
            if ((code[word] & 0xffe0'0000) == 0x5280'0000 && (bits & 0x8000) != 0) {
                if (bits != ValueOf(version)) {
                    std::printf("function %u: %04x instead of %04x\n", f, bits, ValueOf(version));
                    Wrong("a block made ahead of a change was used", DescriptorOf(f));
                }
                return;
            }
        }
    };
    const auto t0 = Clock::now();
    u32 rounds = 0;
    while (Ns(Clock::now() - t0) < seconds * 1e9) {
        ++rounds;
        ::unlink(file.c_str());
        for (u32 f = 0; f < kFunctions; ++f) {
            WriteVersion(f, 0);
        }
        std::vector<u32> versions(kFunctions, 0);
        auto store = std::make_shared<A32::SharedCode>();
        store->SaveTo(file, 1, 256u << 20, false, false);
        {
            Thread one{store};
            Thread two{store};
            AheadThreads ahead{store, 2};
            for (u32 f = 0; f < kFunctions; ++f) {
                if (random() % 3 == 0) {
                    WriteVersion(f, versions[f] = 1 + random() % 1000 * 4 + random() % 3);
                    ++changed;
                }
                holds(one, f, versions[f]);
                holds(two, f, versions[f]);
                if (random() % 16 == 0) {
                    const u32 again = random() % (f + 1);
                    WriteVersion(again, ++versions[again]);
                    const Ranges range{boost::icl::discrete_interval<u32>::closed(PcOf(again), PcOf(again) + 3)};
                    store->impl->Invalidate(PcOf(again), 4);
                    one.space->InvalidateCacheRanges(range);
                    two.space->InvalidateCacheRanges(range);
                    holds(one, again, versions[again]);
                    holds(two, again, versions[again]);
                }
            }
        }
        auto next = std::make_shared<A32::SharedCode>();
        next->SaveTo(file, 1, 256u << 20, false, false);
        Thread launch{next};
        for (u32 f = 0; f < kFunctions; ++f) {
            holds(launch, f, versions[f]);
        }
    }
    const TranslationStats b = GetTranslationStats();
    if (b.ahead_stale == a.ahead_stale) {
        Wrong("no change overtook a block made ahead: this check checked nothing", 0);
    }
    std::printf("  %u launches, %llu quiet changes: %llu blocks made ahead, %llu taken, %llu refused\n", rounds,
                static_cast<unsigned long long>(changed), static_cast<unsigned long long>(b.ahead_made - a.ahead_made),
                static_cast<unsigned long long>(b.ahead_taken - a.ahead_taken), static_cast<unsigned long long>(b.ahead_stale - a.ahead_stale));
}

// Threads ahead come upon data, zeros and the end of a mapping, with any state
// in the descriptor. They must live through it, and what they publish must be
// what a guest thread would have made.
void CheckGarbage(double seconds) {
    constexpr u32 kBase = 0x50000000;
    constexpr u32 kWords = 1 << 18;
    auto random = [generator = std::mt19937{93}]() mutable { return static_cast<u32>(generator()); };
    u32* const words = reinterpret_cast<u32*>(g_arena + kBase);
    u64 looked = 0;
    const TranslationStats a = GetTranslationStats();
    const auto t0 = Clock::now();
    while (Ns(Clock::now() - t0) < seconds * 1e9) {
        for (u32 i = 0; i < kWords;) {
            const u32 kind = random() % 512 == 0 ? 0 : 1 + random() % 7;
            const u32 end = std::min(kWords, i + 1 + random() % (kind == 0 ? 4096 : 64));
            for (; i < end; ++i) {
                switch (kind) {
                case 0:
                    words[i] = 0;
                    break;
                case 1:
                    words[i] = 0xe000'0000 | (random() & 0x0fff'ffff);  // ARM, always
                    break;
                case 2:
                    words[i] = 0xf000'0000 | random();  // ARM without a condition, Thumb with 32 bits
                    break;
                case 3:
                    words[i] = 0xe800'f000 | (random() & 0x07ff'0fff);
                    break;
                case 5:
                    words[i] = 0xec3f'0000 | (random() & 0xffff);  // LDC from beside the pc: an ASSERT of the translator fails
                    break;
                case 4:
                    words[i] = 0xbf00'0000 | (random() & 0x00ff'ffff);  // IT
                    break;
                default:
                    words[i] = random();
                    break;
                }
            }
        }
        for (u32 page = kBase >> 12; page < (kBase + kWords * 4) >> 12; ++page) {
            g_pages[page] = random() % 16 != 0;
        }
        auto store = std::make_shared<A32::SharedCode>();
        std::vector<u64> made;
        {
            AheadThreads ahead{store, 2};
            for (int i = 0; i < 40000; ++i) {
                const u32 thumb = random() % 2;
                const u32 at = kBase + random() % (kWords * 4) / (thumb != 0 ? 2 : 4) * (thumb != 0 ? 2 : 4);
                A32::PSR psr{thumb != 0 ? 0x30u : 0x10u};
                if (thumb != 0 && random() % 4 == 0) {
                    psr.IT(A32::ITState{static_cast<u8>(random() % 0xe0)});
                }
                const A32::FPSCR fpscr{random() % 4 == 0 ? random() : 0};
                const A32::PackedBlock::Link link{A32::LocationDescriptor{at, psr, fpscr}.UniqueHash(), 0, 0};
                store->impl->LookAhead({&link, 1}, 0);
                if (i % 64 == 0) {
                    std::this_thread::sleep_for(std::chrono::microseconds{500});
                }
            }
        }
        made = LeftAhead(*store);
        Checker checker;
        Thread guest{store};
        GetAll(guest, made);
        looked += checker.Check(guest, made, "garbage");
    }
    const TranslationStats b = GetTranslationStats();
    if (looked == 0 || b.blocks != a.blocks) {
        Wrong("nothing was made ahead, or a block of it was not taken", 0);
    }
    std::printf("  %llu blocks of garbage made ahead, all as a guest thread makes them\n", static_cast<unsigned long long>(looked));
}

int AheadCheck(const std::string& file, const std::vector<u64>& trace, double seconds) {
    CheckAheadIsRight(file, trace);
    CheckAheadBesideAnImage(file, trace);
    CheckQuietChanges(file, seconds);
    CheckGarbage(seconds);
    ::unlink(file.c_str());
    std::printf("ahead-check passed\n");
    return 0;
}
