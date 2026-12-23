/* Throwback32 file, GPL-3.0-or-later; see LICENSE.
 *
 * jitload-bench's modes for code images (Dynarmic's backend/arm64/code_image.h);
 * part of jitload_bench.cpp, which includes it once.
 */

using Backend::Arm64::A32JitState;
using Backend::Arm64::CodeImage;
using Backend::Arm64::LinkTarget;

// What a32_interface.cpp registers; that file is not in this program.
constexpr A32::SharedCode::Impl::ImageMaker kImageMaker{
    .open = [](const std::string& path, u64 key) -> std::unique_ptr<A32::CodeImageBase> { return CodeImage::Open(path, key); },
    .write = [](const std::string& path, u64 key, A32::ImageConfig config, const A32::SavedReader& journal,
                const A32::SharedCode::GuestCode& guest_code) { return CodeImage::Write(path, key, config, journal, guest_code); },
};

Callbacks g_guest;
constexpr auto LiveGuestCode = [](u32 start, size_t size) -> const u8* { return g_guest.GuestCode(start, size); };

std::string ImageFile(const std::string& file) {
    const size_t dot = file.rfind('.');
    return file.substr(0, dot) + "-image" + file.substr(dot);
}

std::shared_ptr<A32::SharedCode> OpenStore(const std::string& file, bool image) {
    auto store = std::make_shared<A32::SharedCode>();
    store->SaveTo(file, 1, 256u << 20, false, image);
    return store;
}

CodeImage* ImageOf(const std::shared_ptr<A32::SharedCode>& store) {
    return static_cast<CodeImage*>(store->impl->image.load());
}

// A first launch that translates and saves `trace` and makes the image.
void FirstLaunch(const std::string& file, const std::vector<u64>& trace) {
    ::unlink(file.c_str());
    ::unlink(ImageFile(file).c_str());
    const auto store = OpenStore(file, true);
    Thread first{store};
    GetAll(first, trace);
    const auto t0 = Clock::now();
    const double cpu = CpuNs(CLOCK_THREAD_CPUTIME_ID);
    if (store->UpdateImage(LiveGuestCode) != A32::SharedCode::ImageUpdate::Written) {
        std::printf("WRONG: no image was made\n");
        std::exit(1);
    }
    if (!CodeImage::Open(ImageFile(file), 1)->Trusted()) {
        Wrong("a new image is not trusted", 0);
    }
    std::printf("made the image in %.0f ms (%.0f ms of processor time)\n", SinceMs(t0), (CpuNs(CLOCK_THREAD_CPUTIME_ID) - cpu) / 1e6);
}

// ---- image ----

// Resident memory: of this process alone, and of files.
struct Memory {
    double own = 0;
    double files = 0;
};
Memory MemoryNow() {
    long pages = 0, shared = 0;
    if (FILE* const f = std::fopen("/proc/self/statm", "r")) {
        (void)std::fscanf(f, "%*s %ld %ld", &pages, &shared);
        std::fclose(f);
    }
    return {static_cast<double>(pages - shared) * 4096, static_cast<double>(shared) * 4096};
}

void DropFromPageCache(const std::string& path) {
    const int fd = ::open(path.c_str(), O_RDONLY);
    if (fd >= 0) {
        ::fsync(fd);
        ::posix_fadvise(fd, 0, 0, POSIX_FADV_DONTNEED);
        ::close(fd);
    }
}

// Times one launch as a guest thread sees it: the file is opened, each block
// asked for once, and every cache line of each block's code read once, which is
// the least that running it does.
struct Launch {
    double open_ns = 0;
    double get_ns = 0;
    double read_ns = 0;
    double Total() const { return open_ns + get_ns + read_ns; }
};

// Where a block is, without asking as a thread does (no check, no lookup).
CodePtr EntryIn(const CodeImage& image, u64 descriptor) {
    static std::unordered_map<u64, u32> numbers;
    if (numbers.empty()) {
        for (u32 i = 0; i < image.Blocks(); ++i) {
            numbers[image.At(i).descriptor] = i;
        }
    }
    return image.At(numbers.at(descriptor)).entry;
}

int ImageBench(const std::string& file, const std::vector<u64>& all, int rounds) {
    FirstLaunch(file, all);
    // Blocks that are neither saved nor shared are translated either way.
    std::vector<u64> trace;
    std::vector<u32> sizes;
    // Linked code asks only for blocks that no block before them links to. Here it
    // also asks for the first block of every function, as if no function was ever
    // called by its name but all through pointers. Without an image a thread asks
    // for each block, as it has none of them yet.
    std::vector<size_t> asked;
    {
        std::unordered_set<u64> linked;
        const std::unordered_set<u64> functions(g_seeds.begin(), g_seeds.end());
        const auto store = OpenStore(file, false);
        for (const u64 value : all) {
            A32::SavedCode::Found found;
            if (const auto* block = store->impl->saved.load()->Take(value, [](const auto& b) { return std::optional<u64>{b.guest_hash}; }, found)) {
                if (!linked.contains(value) || functions.contains(value)) {
                    asked.push_back(trace.size());
                }
                for (u32 i = 0; i < block->links; ++i) {
                    linked.insert(block->Links()[i].target);
                }
                trace.push_back(value);
                sizes.push_back(block->code_words * 4);
            }
        }
    }
    const double n = static_cast<double>(trace.size());
    struct stat about {};
    ::stat(file.c_str(), &about);
    const double journal_bytes = static_cast<double>(about.st_size);
    ::stat(ImageFile(file).c_str(), &about);
    std::printf("%zu blocks saved; saved file %.1f, image %.1f bytes/block\n", trace.size(), journal_bytes / n, static_cast<double>(about.st_size) / n);

    std::printf("%.1f%% of them start a function or have no earlier block that links to them\n", 100 * static_cast<double>(asked.size()) / n);
    u64 sum = 0;
    // As `run`, asking only where linked code leaves the image.
    const auto run_linked = [&](Thread& thread, Launch& launch, const std::vector<CodePtr>& entries) {
        const auto t0 = Clock::now();
        for (const size_t i : asked) {
            sum += static_cast<u64>(*thread.space->GetOrEmit(IR::LocationDescriptor{trace[i]}));
        }
        const auto t1 = Clock::now();
        for (size_t i = 0; i < trace.size(); ++i) {
            for (u32 at = 0; at < sizes[i]; at += 64) {
                sum += static_cast<u64>(entries[i][at]);
            }
        }
        launch.get_ns = Ns(t1 - t0) / n;
        launch.read_ns = Ns(Clock::now() - t1) / n;
    };
    const auto run = [&](Thread& thread, Launch& launch) {
        std::vector<CodePtr> entries(trace.size());
        const auto t0 = Clock::now();
        for (size_t i = 0; i < trace.size(); ++i) {
            entries[i] = thread.space->GetOrEmit(IR::LocationDescriptor{trace[i]});
        }
        const auto t1 = Clock::now();
        for (size_t i = 0; i < trace.size(); ++i) {
            for (u32 at = 0; at < sizes[i]; at += 64) {
                sum += static_cast<u64>(entries[i][at]);
            }
        }
        launch.get_ns = Ns(t1 - t0) / n;
        launch.read_ns = Ns(Clock::now() - t1) / n;
        return entries;
    };
    struct Side {
        const char* name;
        bool image;
        std::vector<Launch> first, second, eight, cold, first_linked, second_linked;
        double first_own = 0, first_files = 0, second_own = 0, flush_ns = 0, first_flush_ns = 0, check_ns = 0;
    };
    Side sides[]{{"today's loader", false}, {"code image", true}};
    const auto launch_linked = [&](Side& side) {
        const auto t = Clock::now();
        const auto again = OpenStore(file, true);
        Launch linked;
        linked.open_ns = Ns(Clock::now() - t) / n;
        std::vector<CodePtr> entries;
        for (const u64 value : trace) {
            entries.push_back(EntryIn(*ImageOf(again), value));
        }
        Thread a{again}, b{again};
        run_linked(a, linked, entries);
        side.first_linked.push_back(linked);
        linked = {};
        run_linked(b, linked, entries);
        side.second_linked.push_back(linked);
    };
    const auto launch_once = [&](Side& side, int round) {
        if (side.image) {
            launch_linked(side);
        }
        ::malloc_trim(0);
        const Memory empty = MemoryNow();
        Launch launch;
        const u64 checked = GetTranslationStats().image_check_ns;
        const auto t0 = Clock::now();
        const auto store = OpenStore(file, side.image);
        launch.open_ns = Ns(Clock::now() - t0) / n;
        Thread first{store};
        const u64 blocks = GetTranslationStats().blocks;
        run(first, launch);
        if (GetTranslationStats().blocks != blocks || (ImageOf(store) != nullptr) != side.image) {
            std::printf("WRONG: a block was translated\n");
            std::exit(1);
        }
        side.first.push_back(launch);
        side.check_ns = static_cast<double>(GetTranslationStats().image_check_ns - checked) / n;
        if (!side.image) {
            side.first_linked = side.first;
        }
        const Memory one = MemoryNow();
        side.first_own = (one.own - empty.own) / n;
        side.first_files = (one.files - empty.files) / n;
        Thread second{store};
        launch = {};
        run(second, launch);
        side.second.push_back(launch);
        if (!side.image) {
            side.second_linked = side.second;
        }
        side.second_own = (MemoryNow().own - one.own) / n;
        if (round % 4 == 0) {
            std::vector<std::unique_ptr<Thread>> threads;
            for (int i = 0; i < 8; ++i) {
                threads.push_back(std::make_unique<Thread>(store));
            }
            std::vector<Launch> launches(threads.size());
            std::vector<std::thread> running;
            for (size_t i = 0; i < threads.size(); ++i) {
                running.emplace_back([&, i] {
                    std::vector<CodePtr> entries(trace.size());
                    const auto start = Clock::now();
                    for (size_t b = 0; b < trace.size(); ++b) {
                        entries[b] = threads[i]->space->GetOrEmit(IR::LocationDescriptor{trace[b]});
                    }
                    launches[i].get_ns = Ns(Clock::now() - start) / n;
                });
            }
            Launch mean;
            for (size_t i = 0; i < threads.size(); ++i) {
                running[i].join();
                mean.get_ns += launches[i].get_ns / static_cast<double>(threads.size());
            }
            side.eight.push_back(mean);
        }
        std::mt19937 random{1};
        const auto flush = [&] {
            const u32 at = static_cast<u32>(trace[random() % trace.size()]) & ~3u;
            store->impl->Invalidate(at, 8);
            Ranges range;
            range.add(boost::icl::discrete_interval<u32>::closed(at, at + 7));
            second.space->InvalidateCacheRanges(range);
        };
        const auto t1 = Clock::now();
        flush();
        side.first_flush_ns = Ns(Clock::now() - t1);
        const auto t2 = Clock::now();
        for (int i = 0; i < 1000; ++i) {
            flush();
        }
        side.flush_ns = Ns(Clock::now() - t2) / 1000;
    };
    for (int round = 0; round < rounds; ++round) {
        launch_once(sides[round % 2], round);
        launch_once(sides[1 - round % 2], round);
    }
    // With nothing of the files in memory, as after a restart of the phone.
    for (int round = 0; round < 3; ++round) {
        for (Side& side : sides) {
            DropFromPageCache(file);
            DropFromPageCache(ImageFile(file));
            Launch launch;
            const auto t0 = Clock::now();
            const auto store = OpenStore(file, side.image);
            launch.open_ns = Ns(Clock::now() - t0) / n;
            Thread first{store};
            run(first, launch);
            side.cold.push_back(launch);
        }
    }

    const auto best = [](const std::vector<Launch>& launches) {
        return *std::min_element(launches.begin(), launches.end(), [](const Launch& a, const Launch& b) { return a.Total() < b.Total(); });
    };
    const auto middle = [](std::vector<Launch> launches) {
        std::sort(launches.begin(), launches.end(), [](const Launch& a, const Launch& b) { return a.Total() < b.Total(); });
        return launches[launches.size() / 2].Total();
    };
    std::printf("\nns per block, %d rounds taking turns, the fastest (the middle one)\n", rounds);
    std::printf("%-44s %18s %18s\n", "", sides[0].name, sides[1].name);
    const auto row = [&](const char* name, auto&& of) { std::printf("%-44s %18.2f %18.2f\n", name, of(sides[0]), of(sides[1])); };
    row("1st thread: open the file", [&](Side& s) { return best(s.first).open_ns; });
    row("1st thread: ask for every block", [&](Side& s) { return best(s.first).get_ns; });
    row("    of it checking the guest code, last round", [&](Side& s) { return s.check_ns; });
    row("1st thread: read its code once", [&](Side& s) { return best(s.first).read_ns; });
    row("1st thread: all of it", [&](Side& s) { return best(s.first).Total(); });
    row("    the middle round", [&](Side& s) { return middle(s.first); });
    row("another thread: ask for every block", [&](Side& s) { return best(s.second).get_ns; });
    row("another thread: read its code once", [&](Side& s) { return best(s.second).read_ns; });
    row("another thread: all of it", [&](Side& s) { return best(s.second).Total(); });
    row("    the middle round", [&](Side& s) { return middle(s.second); });
    row("1st thread, only functions: all of it", [&](Side& s) { return best(s.first_linked).Total(); });
    row("    of it asking", [&](Side& s) { return best(s.first_linked).get_ns; });
    row("    the middle round", [&](Side& s) { return middle(s.first_linked); });
    row("another thread, only functions: all of it", [&](Side& s) { return best(s.second_linked).Total(); });
    row("    of it asking", [&](Side& s) { return best(s.second_linked).get_ns; });
    row("    the middle round", [&](Side& s) { return middle(s.second_linked); });
    row("8 threads at once: ask, mean of the threads", [&](Side& s) { return best(s.eight).get_ns; });
    row("1st thread, files not in memory: all of it", [&](Side& s) { return best(s.cold).Total(); });
    std::printf("times faster: 1st thread %.0f, another %.0f; only functions asked for: %.0f and %.0f\n\n", best(sides[0].first).Total() / best(sides[1].first).Total(),
                best(sides[0].second).Total() / best(sides[1].second).Total(), best(sides[0].first).Total() / best(sides[1].first_linked).Total(),
                best(sides[0].second).Total() / best(sides[1].second_linked).Total());
    row("memory of its own, 1st thread, bytes/block", [&](Side& s) { return s.first_own; });
    row("file pages in use, bytes/block", [&](Side& s) { return s.first_files; });
    row("memory of its own, one more thread", [&](Side& s) { return s.second_own; });
    row("a guest flush of 8 bytes, ns", [&](Side& s) { return s.flush_ns; });
    row("the first one, ns", [&](Side& s) { return s.first_flush_ns; });
    if (sum == 1) {
        std::printf("\n");
    }
    return 0;
}

// ---- image-check ----

const u32* TargetOf(const u32* site) { return site + (static_cast<s32>(*site << 6) >> 6); }

// Follows the image's code from `at` the way a core would and returns where it
// leaves the image: for a stub, into the prelude `state` names.
const void* Follow(const A32JitState& state, const u32* at) {
    // LDR Xt, [X28, offset]; BR Xt
    const u32 load = at[0] >> 22 == 0x3e5 ? at[0] : at[1];
    const u32 jump = at[0] >> 22 == 0x3e5 && (at[0] & 0x3e0) == 0x380 ? at[1] : at[2];
    if (load >> 22 != 0x3e5 || (load >> 5 & 31) != 28 || (jump & ~0x3e0u) != 0xd61f0000 || (jump >> 5 & 31) != (load & 31)) {
        Wrong("a stub is not a jump through the state", *reinterpret_cast<const u64*>(at));
    }
    const void* target;
    std::memcpy(&target, reinterpret_cast<const u8*>(&state) + (load >> 10 & 0xfff) * 8, sizeof(target));
    return target;
}

// The descriptor a way out asks the dispatcher for, or nothing when the words
// are not one.
std::optional<u64> WayOutTo(const u32* at) {
    u64 value = 0;
    const auto half = [&](const u32 word, unsigned n) { value |= u64{word >> 5 & 0xffff} << (16 * n); };
    if ((at[0] & 0xffe0001f) != 0xd2800010 || (at[1] & 0xffe0001f) != 0xf2a00010 || (at[3] & 0xffe0001f) != 0xf2c00010
        || (at[4] & 0xffe0001f) != 0xf2e00010 || at[5] >> 26 != 5
        || at[2] != (0xb9000000 | (offsetof(A32JitState, regs) + 60) / 4 << 10 | 28 << 5 | 16)) {
        return std::nullopt;
    }
    half(at[0], 0);
    half(at[1], 1);
    half(at[3], 2);
    half(at[4], 3);
    return value;
}

// Compares every block the image gives with a fresh translation. Returns how many.
size_t CheckImage(Checker& checker, CodeImage& image, Thread& thread, const std::vector<u64>& trace) {
    using Backend::Arm64::BlockRelocationType;
    A32JitState state;
    thread.space->FillState(state);
    std::unordered_map<u64, CodePtr> held;
    for (u32 i = 0; i < image.Blocks(); ++i) {
        held[image.At(i).descriptor] = image.At(i).entry;
    }
    size_t given = 0;
    for (const u64 value : trace) {
        const CodePtr entry = image.Enter(value, LiveGuestCode);
        if (entry == nullptr) {
            continue;
        }
        ++given;
        const Reference& want = checker.Of(value);
        const u32* const words = reinterpret_cast<const u32*>(entry);
        if (words[0] != 0xd503201f) {
            Wrong("a block in the image does not start with a NOP", value);
        }
        const u32* const code = words + 1;
        std::vector<bool> done(want.words.size(), false);
        for (const auto& r : want.info.relocations) {
            const size_t word = static_cast<size_t>(r.code_offset) / 4;
            done[word] = true;
            if (code[word] >> 26 != want.words[word] >> 26 || reinterpret_cast<const std::byte*>(TargetOf(code + word)) != image.Stub(r.target)) {
                Wrong("a branch to a stub goes elsewhere", value);
            }
        }
        for (const auto& [target, list] : want.info.block_relocations) {
            CodePtr goal = image.Enter(target.Value(), LiveGuestCode);
            if (const auto dead = held.find(target.Value()); goal == nullptr && dead != held.end() && dead->second != nullptr) {
                // Linked to as before; its first word leads out.
                goal = dead->second;
                const u32* const first = reinterpret_cast<const u32*>(goal);
                if (*first >> 26 != 5 || WayOutTo(TargetOf(first)) != target.Value()) {
                    Wrong("a linked block that is dead does not lead out", target.Value());
                }
            } else if (goal == nullptr) {
                goal = image.WayOut(target.Value());
                if (goal == nullptr || WayOutTo(reinterpret_cast<const u32*>(goal)) != target.Value()) {
                    Wrong("no way out to a block that is not in the image", value);
                }
            }
            for (const auto& r : list) {
                const size_t word = static_cast<size_t>(r.code_offset) / 4;
                u32 expected[2];
                oaknut::CodeGenerator c{expected, const_cast<u32*>(code + word)};
                const bool branch = r.type == BlockRelocationType::Branch;
                if (branch) {
                    c.B(reinterpret_cast<const void*>(goal));
                } else {
                    c.ADRL(oaknut::XReg{17}, reinterpret_cast<const void*>(goal));
                }
                for (size_t i = 0; i < (branch ? 1u : 2u); ++i) {
                    done[word + i] = true;
                    if (code[word + i] != expected[i]) {
                        Wrong("a link in the image does not go to the block", value);
                    }
                }
            }
        }
        for (size_t i = 0; i < want.words.size(); ++i) {
            if (!done[i] && code[i] != want.words[i]) {
                Wrong("a code word in the image differs", value);
            }
        }
        if (image.EndPc(value) != A32Core::Look(*checker.ReferenceSpace(), want.info.entry_point).end_pc) {
            Wrong("the image has another end of the guest code", value);
        }
    }
    return given;
}

void CheckStubs(CodeImage& image, Thread& thread) {
    A32JitState state;
    thread.space->FillState(state);
    for (size_t i = 0; i <= static_cast<size_t>(LinkTarget::ReturnFromRunCodeSynced); ++i) {
        const LinkTarget target = static_cast<LinkTarget>(i);
        const void* const wanted = A32Core::Prelude(*thread.space, target);
        const u32* const stub = reinterpret_cast<const u32*>(image.Stub(target));
        if (wanted == nullptr || (target == LinkTarget::FastDispatcher && image.Config().fast_dispatch)) {
            continue;  // not used in A32 code; or code of its own, which the arm64 test runs
        }
        const void* at = Follow(state, stub);
        if ((target >= LinkTarget::WrappedWriteMemory8 && target <= LinkTarget::WrappedWriteMemory64)
            || (target >= LinkTarget::WrappedExclusiveWriteMemory8 && target <= LinkTarget::WrappedExclusiveWriteMemory64)) {
            // LDR X0, [SP], 16; B
            const u32* const entry = static_cast<const u32*>(at);
            if (stub[0] != 0xf81f0fe0 || entry[0] != 0xf84107e0 || entry[1] >> 26 != 5) {
                Wrong("a stub for a write does not keep X0", i);
            }
            at = TargetOf(entry + 1);
        }
        if (at != wanted) {
            Wrong("a stub goes elsewhere", i);
        }
    }
}

std::vector<u8> ReadFile(const std::string& path) {
    std::vector<u8> bytes;
    if (FILE* const f = std::fopen(path.c_str(), "rb")) {
        std::fseek(f, 0, SEEK_END);
        bytes.resize(static_cast<size_t>(std::ftell(f)));
        std::rewind(f);
        (void)std::fread(bytes.data(), 1, bytes.size(), f);
        std::fclose(f);
    }
    return bytes;
}

void WriteFile(const std::string& path, const std::vector<u8>& bytes) {
    ::unlink(path.c_str());
    if (FILE* const f = std::fopen(path.c_str(), "wb")) {
        std::fwrite(bytes.data(), 1, bytes.size(), f);
        std::fclose(f);
    }
}

int ImageCheck(const std::string& file, const std::vector<u64>& trace) {
    const auto say = [](const char* what, size_t n) { std::printf("ok: %-66s %zu\n", what, n); };
    FirstLaunch(file, trace);
    const std::string image_file = ImageFile(file);
    Checker checker;
    std::mt19937 random{11};
    const auto open = [&] {
        auto image = CodeImage::Open(image_file, 1);
        if (image == nullptr) {
            Wrong("the image does not open", 0);
        }
        return image;
    };
    {
        const auto store = OpenStore(file, true);
        Thread thread{store};
        CodeImage& image = *ImageOf(store);
        CheckStubs(image, thread);
        const size_t given = CheckImage(checker, image, thread, trace);
        if (given != image.Blocks()) {
            Wrong("the image has blocks nobody asked for", given);
        }
        say("blocks in the image equal to a fresh translation", given);
        say("    in this many units", image.Units());
        // What is not in there is what no file ever gets.
        const TranslationStats a = GetTranslationStats();
        GetAll(thread, trace);
        const TranslationStats b = GetTranslationStats();
        if (b.saved_written != a.saved_written || b.shared_copied != a.shared_copied) {
            Wrong("a block of the image was copied or saved again", 0);
        }
        say("    not in it, translated", b.blocks - a.blocks);
        checker.Check(thread, trace, "beside an image");
        say("    doors from those into the image", checker.CheckDoors(thread, image, trace));
    }
    {
        // Every access that can fault, in an image of its own.
        const auto image = open();
        size_t faults = 0;
        for (const u64 value : trace) {
            const CodePtr entry = image->Enter(value, LiveGuestCode);
            if (entry == nullptr) {
                continue;
            }
            std::vector<unsigned> markers;
            for (const auto& [offset, patch] : checker.Of(value).info.fastmem_patch_info) {
                const Backend::FakeCall call = image->OnFault(reinterpret_cast<u64>(entry) + 4 + offset);
                if (call.call_pc - reinterpret_cast<u64>(entry) - 4 != patch.fc.call_pc - reinterpret_cast<u64>(checker.Of(value).info.entry_point)) {
                    Wrong("a fault in the image goes on at the wrong place", value);
                }
                if (patch.recompile) {
                    markers.push_back(std::get<1>(patch.marker));
                }
                ++faults;
            }
            std::vector<unsigned> noted = image->FaultedIn(value);
            std::sort(noted.begin(), noted.end());
            std::sort(markers.begin(), markers.end());
            if (noted != markers || (image->Enter(value, LiveGuestCode) == nullptr) != !markers.empty()) {
                Wrong("a fault in the image was not noted", value);
            }
        }
        say("faults in every access of every block", faults);
    }
    {
        // Threads that meet a fault, through the whole of GetOrEmit.
        const auto store = OpenStore(file, true);
        Thread one{store}, two{store};
        CodeImage& image = *ImageOf(store);
        size_t faults = 0;
        for (size_t i = 0; i < trace.size() && faults < 200; i += 7) {
            const IR::LocationDescriptor d{trace[i]};
            const auto& patches = checker.Of(trace[i]).info.fastmem_patch_info;
            const CodePtr entry = one.space->GetOrEmit(d);
            if (!image.Holds(entry) || patches.empty()) {
                continue;
            }
            image.OnFault(reinterpret_cast<u64>(entry) + 4 + static_cast<u64>(patches.begin()->first));
            for (Thread* thread : {&one, &two}) {
                const CodePtr again = thread->space->GetOrEmit(d);
                if (image.Holds(again) || A32Core::Look(*thread->space, again).patches.size() >= patches.size()) {
                    Wrong("a block that faulted in the image was not made without fastmem", trace[i]);
                }
            }
            ++faults;
        }
        checker.Check(one, trace, "after faults in the image");
        checker.CheckDoors(one, image, trace);
        say("faults, block made again by two threads", faults);
    }
    {
        // Invalidations, against a plain search over all blocks.
        const auto store = OpenStore(file, true);
        CodeImage& image = *ImageOf(store);
        Thread thread{store};
        GetAll(thread, trace);
        std::unordered_set<u64> dead;
        size_t dropped = 0;
        for (int round = 0; round < 60; ++round) {
            Ranges ranges;
            for (u32 n = 1 + random() % 3; n != 0; --n) {
                const u32 start = static_cast<u32>(trace[random() % trace.size()]) + random() % 64 - 32;
                const u32 size = round % 10 == 9 ? 1 + random() % 2'000'000 : 1 + random() % (round % 3 == 0 ? 8 : 6000);
                ranges.add(boost::icl::discrete_interval<u32>::closed(start, start + size - 1));
                for (const u64 value : trace) {
                    if (image.Names(value) && image.Enter(value, LiveGuestCode) != nullptr && static_cast<u32>(value) < u64{start} + size && image.EndPc(value) > start) {
                        dead.insert(value);
                        ++dropped;
                    }
                }
                store->impl->Invalidate(start, size);
            }
            thread.space->InvalidateCacheRanges(ranges);
            for (const u64 value : trace) {
                if (image.Names(value) && (image.Enter(value, LiveGuestCode) == nullptr) != dead.contains(value)) {
                    Wrong(dead.contains(value) ? "the image gives a block after its code changed" : "a block of the image was dropped for nothing", value);
                }
            }
            if (round % 4 == 0) {
                GetAll(thread, trace);
                checker.Check(thread, trace, "in place of blocks of the image");
                checker.CheckDoors(thread, image, trace);
            }
        }
        // A dead block's first word goes to its way out; the rest of its code,
        // that some thread may be in the middle of, is as it was.
        const auto fresh = open();
        for (u32 i = 0; i < image.Blocks(); ++i) {
            const auto block = image.At(i);
            const u32* const code = reinterpret_cast<const u32*>(block.entry);
            const u32* const good = reinterpret_cast<const u32*>(fresh->At(i).entry);
            if (dead.contains(block.descriptor)) {
                if (code[0] >> 26 != 5 || WayOutTo(TargetOf(code)) != block.descriptor) {
                    Wrong("a dead block does not lead out of the image", block.descriptor);
                }
            } else if (code[0] != good[0]) {
                Wrong("a living block was changed", block.descriptor);
            }
            const u32* const end = i + 1 < image.Blocks() ? reinterpret_cast<const u32*>(image.At(i + 1).entry) : code + 1;
            if (!std::equal(code + 1, end, good + 1)) {
                Wrong("an invalidation changed code in the middle of a block", block.descriptor);
            }
        }
        say("blocks killed by 60 rounds of invalidations", dropped);
    }
    const std::vector<u8> good_image = ReadFile(image_file);
    const std::vector<u8> good_journal = ReadFile(file);
    const auto compare_with_good = [&](CodeImage& image, const std::unordered_set<u32>& changed) {
        // Whatever the image still gives is, byte for byte, the good image's
        // and made of guest code that is still there.
        size_t given = 0;
        for (u32 i = 0; i < image.Blocks(); ++i) {
            const auto block = image.At(i);
            if (image.Enter(block.descriptor, LiveGuestCode) == nullptr) {
                continue;
            }
            ++given;
            for (u32 at = static_cast<u32>(block.descriptor) & ~3u; at < block.end_pc; at += 4) {
                if (changed.contains(at)) {
                    Wrong("the image gives a block whose guest code is another", block.descriptor);
                }
            }
        }
        return given;
    };
    {
        // Damage: bits changed anywhere, or the end cut off. Then either there
        // is no image, or every block it gives is right.
        size_t refused = 0, lost = 0;
        const int kDamages = 400;
        for (int round = 0; round < kDamages; ++round) {
            std::vector<u8> bad = good_image;
            if (round % 4 == 0) {
                bad.resize(random() % bad.size());
            } else {
                const size_t zone = round % 4 == 1 ? 512 : round % 4 == 2 ? bad.size() / 3 : bad.size();
                bad[random() % zone] ^= static_cast<u8>(1 << (random() % 8));
            }
            WriteFile(image_file, bad);
            const auto image = CodeImage::Open(image_file, 1);
            if (image == nullptr) {
                ++refused;
                continue;
            }
            if (round % 4 == 0) {
                Wrong("an image with its end cut off was opened", bad.size());
            }
            const size_t given = compare_with_good(*image, {});
            lost += image->Blocks() - given;
            for (u32 i = 0; i < image->Blocks(); ++i) {
                const auto block = image->At(i);
                if (image->Enter(block.descriptor, LiveGuestCode) == nullptr) {
                    continue;
                }
                const size_t at = static_cast<size_t>(block.entry - image->Base());
                const size_t size = i + 1 < image->Blocks() ? static_cast<size_t>(image->At(i + 1).entry - block.entry) : 4;
                if (std::memcmp(block.entry, good_image.data() + at, size) != 0) {
                    Wrong("a damaged block was given", block.descriptor);
                }
            }
        }
        // An image nobody touched is not summed again; one that was is, and
        // damage no write did is found by the look at the whole file.
        WriteFile(image_file, good_image);
        if (open()->Trusted() || !open()->Trusted() || !open()->Sound()) {
            Wrong("an image is trusted at the wrong time", 0);
        }
        struct stat about {};
        ::stat(image_file.c_str(), &about);
        {
            const int fd = ::open(image_file.c_str(), O_RDWR);
            u8 byte;
            (void)!::pread(fd, &byte, 1, static_cast<off_t>(good_image.size() / 2));
            byte ^= 4;
            (void)!::pwrite(fd, &byte, 1, static_cast<off_t>(good_image.size() / 2));
            const timespec times[2]{about.st_mtim, about.st_mtim};
            ::futimens(fd, times);
            ::close(fd);
            const auto store = OpenStore(file, true);
            Thread thread{store};
            if (!ImageOf(store)->Trusted() || ImageOf(store)->Sound() || store->UpdateImage(LiveGuestCode) != A32::SharedCode::ImageUpdate::Failed
                || ::access(image_file.c_str(), F_OK) == 0) {
                Wrong("damage behind the clock's back was not found", 0);
            }
        }
        say("damage that no write did, found and the image dropped", 1);
        say("damaged images", kDamages);
        say("    refused whole", refused);
        say("    blocks of the others not given", lost);
        WriteFile(image_file, good_image);
        if (CodeImage::Open(image_file, 2) != nullptr) {
            Wrong("an image of another build was opened", 0);
        }
        say("an image of another build is refused", 1);
        // A game goes on without: with a damaged image, and with a good one
        // whose saved file is gone.
        std::vector<u8> bad = good_image;
        bad[100] ^= 1;
        WriteFile(image_file, bad);
        {
            const auto store = OpenStore(file, true);
            Thread thread{store};
            const u64 before = GetTranslationStats().blocks;
            GetAll(thread, trace);
            checker.Check(thread, trace, "with a damaged image");
            if (ImageOf(store) != nullptr || GetTranslationStats().blocks - before > trace.size() / 10) {
                Wrong("a damaged image kept the saved file from being used", 0);
            }
        }
        WriteFile(image_file, good_image);
        ::unlink(file.c_str());
        {
            const auto store = OpenStore(file, true);
            Thread thread{store};
            store->impl->Invalidate(static_cast<u32>(trace[0]), 0x10000);
            GetAll(thread, trace);
            checker.Check(thread, trace, "with an image and no saved file");
        }
        WriteFile(file, good_journal);
        say("goes on without the one file or the other", 2);
    }
    {
        // An update of the game: 300 words are different at the next launch.
        const std::vector<std::pair<u32, u32>> before = ChangeWords(trace, random, 300, checker.changed);
        checker.Forget();
        std::unordered_set<u32> changed;
        for (const auto& [at, word] : before) {
            changed.insert(at);
        }
        {
            const auto store = OpenStore(file, true);
            Thread one{store}, two{store};
            GetAll(one, trace);
            GetAll(two, trace);
            const size_t given = compare_with_good(*ImageOf(store), changed);
            checker.Check(one, trace, "beside an image, after the guest code changed");
            checker.Check(two, trace, "beside an image, after the guest code changed, copied");
            checker.CheckDoors(one, *ImageOf(store), trace);
            say("300 guest words changed: blocks the image still gives", given);
        }
        {
            const auto store = OpenStore(file, true);
            Thread one{store};
            const TranslationStats a = GetTranslationStats();
            GetAll(one, trace);
            const TranslationStats b = GetTranslationStats();
            if (b.saved_written != a.saved_written) {
                Wrong("changed blocks were saved more than once", b.saved_written - a.saved_written);
            }
            checker.Check(one, trace, "the launch after that");
        }
        for (const auto& [at, word] : before) {
            std::memcpy(g_arena + at, &word, 4);
        }
        checker.changed.clear();
        checker.Forget();
    }
    {
        // Another version: all of the code is somewhere else.
        constexpr size_t kLibraries = 0xa0000000, kLibrariesSize = 0x08000000;
        std::vector<u8> old(g_arena + kLibraries, g_arena + kLibraries + kLibrariesSize);
        std::memmove(g_arena + kLibraries, g_arena + kLibraries + 0x40, kLibrariesSize - 0x40);
        checker.Forget();
        const std::vector<u64> part(trace.begin(), trace.begin() + static_cast<std::ptrdiff_t>(std::min<size_t>(trace.size(), 5000)));
        {
            const auto store = OpenStore(file, true);
            Thread one{store};
            size_t given = 0;
            for (const u64 value : part) {
                if (ImageOf(store)->Enter(value, LiveGuestCode) != nullptr) {
                    ++given;
                    for (u32 at = static_cast<u32>(value) & ~3u; at < ImageOf(store)->EndPc(value); at += 4) {
                        if (std::memcmp(g_arena + at, old.data() + (at - kLibraries), 4) != 0) {
                            Wrong("the image gives a block of the old version", value);
                        }
                    }
                }
            }
            GetAll(one, part);
            checker.Check(one, part, "with the image of another version");
            say("another version of the libraries: blocks given that are the same", given);
            // The image of the new version, once there are enough blocks of it.
            if (store->UpdateImage(LiveGuestCode) != A32::SharedCode::ImageUpdate::Written) {
                Wrong("no new image for the new version", 0);
            }
        }
        {
            const auto store = OpenStore(file, true);
            Thread one{store};
            const size_t given = CheckImage(checker, *ImageOf(store), one, part);
            if (given * 10 < part.size() * 8) {
                Wrong("the new image has too few blocks of the new version", given);
            }
            say("    in the image made after it", given);
        }
        std::memcpy(g_arena + kLibraries, old.data(), old.size());
        checker.Forget();
    }
    {
        // Libraries that are not there when their neighbour's code first runs.
        WriteFile(file, good_journal);
        WriteFile(image_file, good_image);
        const auto image = open();
        const u32 page = static_cast<u32>(trace[0]) >> 12;
        g_pages[page] = 0;
        for (const u64 value : trace) {
            const CodePtr entry = image->Enter(value, LiveGuestCode);
            if (entry != nullptr && static_cast<u32>(value) >> 12 == page) {
                Wrong("the image gives a block from a page that is not mapped", value);
            }
        }
        g_pages[page] = 1;
        say("a page that is not mapped", 1);
    }
    std::printf("image check passed\n");
    return 0;
}

// ---- image-races ----

// Races() with an image: threads ask for blocks while others change the guest
// code under them and invalidate it. A dead block's first word sends a thread
// back to the dispatcher, so that is what the reader here does too.
int ImageRaces(const std::string& file, double seconds) {
    const std::vector<u64> all = MakeRaceCode();
    FirstLaunch(file, all);
    constexpr int kReaders = 4;
    struct Runner {
        std::unique_ptr<Thread> thread;
        std::mutex mutex;
        Ranges ranges;
        std::vector<std::pair<u32, u32>> news;
        std::vector<u32> seen = std::vector<u32>(kFunctions, 0);
        u64 looked = 0;
        u64 from_image = 0;
        u64 sent_back = 0;
    };
    u64 rounds = 0, writes = 0, looked = 0, from_image = 0, sent_back = 0;
    const u64 killed = GetTranslationStats().image_killed;
    const auto t0 = Clock::now();
    while (Ns(Clock::now() - t0) < seconds * 1e9) {
        ++rounds;
        std::vector<std::atomic<u32>> written(kFunctions);
        for (u32 f = 0; f < kFunctions; ++f) {
            WriteVersion(f, 0);
        }
        std::atomic<bool> stop{false};
        const auto store = OpenStore(file, true);
        std::vector<std::unique_ptr<Runner>> runners;
        for (int i = 0; i < kReaders; ++i) {
            runners.push_back(std::make_unique<Runner>());
            runners.back()->thread = std::make_unique<Thread>(store);
        }
        CodeImage& image = *ImageOf(store);
        std::vector<std::thread> threads;
        for (int i = 0; i < kReaders; ++i) {
            threads.emplace_back([&, i] {
                Runner& me = *runners[i];
                A32AddressSpace& space = *me.thread->space;
                std::mt19937 random(static_cast<u32>(i + rounds * 100));
                while (!stop.load(std::memory_order_relaxed)) {
                    {
                        const std::lock_guard lock{me.mutex};
                        if (!me.ranges.empty()) {
                            space.InvalidateCacheRanges(me.ranges);
                            me.ranges.clear();
                            for (const auto& [function, version] : me.news) {
                                me.seen[function] = version;
                            }
                            me.news.clear();
                        }
                    }
                    const u32 from = random() % kFunctions;
                    for (u32 f = from; f < std::min(from + 24, kFunctions); ++f) {
                        const u64 descriptor = DescriptorOf(f);
                        const CodePtr entry = space.GetOrEmit(IR::LocationDescriptor{descriptor});
                        const u32* const code = reinterpret_cast<const u32*>(entry);
                        if (image.Holds(entry)) {
                            ++me.from_image;
                            const u32 first = __atomic_load_n(code, __ATOMIC_ACQUIRE);
                            if (first != 0xd503201f) {
                                if (first >> 26 != 5 || WayOutTo(TargetOf(&code[0])) != descriptor) {
                                    Wrong("a dead block does not lead out", descriptor);
                                }
                                ++me.sent_back;
                                continue;
                            }
                        }
                        const u32 now = written[f].load();
                        u32 value = 0;
                        for (u32 word = 0; word < 64 && value == 0; ++word) {
                            const u32 now_there = __atomic_load_n(code + word, __ATOMIC_RELAXED);
                            const u32 bits = (now_there >> 5) & 0xffff;
                            value = (now_there & 0xffe0'0000) == 0x5280'0000 && (bits & 0x8000) != 0 ? bits : 0;
                        }
                        bool fresh = false;
                        for (u32 version = me.seen[f]; version <= now && !fresh; ++version) {
                            fresh = ValueOf(version) == value;
                        }
                        if (!fresh) {
                            std::printf("WRONG: function %u holds value %04x, seen version %u, written %u, image %d\n", f, value, me.seen[f], now, image.Holds(entry));
                            std::_Exit(1);
                        }
                        ++me.looked;
                    }
                }
            });
        }
        std::atomic<u64> count{0};
        for (u32 w = 0; w < 2; ++w) {
            threads.emplace_back([&, w] {
                std::mt19937 random(static_cast<u32>(1000 + w + rounds * 100));
                // Half of the launches start before the first write.
                if (rounds % 2 == 0) {
                    std::this_thread::sleep_for(std::chrono::milliseconds{2});
                }
                while (!stop.load(std::memory_order_relaxed)) {
                    const u32 f = (random() % 40 + (random() % 4 == 0 ? random() % (kFunctions - 80) : 0)) / 2 * 2 + w;
                    const u32 version = written[f].load() + 1;
                    if (version > 0x7000) {
                        continue;
                    }
                    written[f].store(version);
                    WriteVersion(f, version);
                    for (auto& runner : runners) {
                        store->impl->Invalidate(PcOf(f), 4);
                        const std::lock_guard lock{runner->mutex};
                        runner->ranges.add(boost::icl::discrete_interval<u32>::closed(PcOf(f), PcOf(f) + 3));
                        runner->news.push_back({f, version});
                    }
                    count.fetch_add(1, std::memory_order_relaxed);
                    if (random() % 8 == 0) {
                        std::this_thread::sleep_for(std::chrono::microseconds{50});
                    }
                }
            });
        }
        // A new image is made while all that goes on.
        if (rounds % 8 == 0) {
            const A32::SavedReader journal{file, 1};
            CodeImage::Write(file + ".race", 1, {true, true}, journal, LiveGuestCode);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds{50});
        stop = true;
        for (auto& thread : threads) {
            thread.join();
        }
        writes += count;
        Checker checker;
        for (auto& runner : runners) {
            runner->thread->space->InvalidateCacheRanges(runner->ranges);
            GetAll(*runner->thread, all);
            checker.Check(*runner->thread, all, "after the races");
            checker.CheckDoors(*runner->thread, image, all);
            looked += runner->looked;
            from_image += runner->from_image;
            sent_back += runner->sent_back;
        }
        CheckImage(checker, image, *runners[0]->thread, all);
        // The image made meanwhile holds only blocks of code that is there now,
        // or finds that they are not.
        if (rounds % 8 == 0) {
            if (const auto made = CodeImage::Open(file + ".race", 1)) {
                CheckImage(checker, *made, *runners[0]->thread, all);
            }
        }
    }
    ::unlink((file + ".race").c_str());
    std::printf("image races passed: %llu launches, %llu writes, %llu blocks looked at, %llu from the image, %llu sent back, %llu killed\n",
                static_cast<unsigned long long>(rounds), static_cast<unsigned long long>(writes), static_cast<unsigned long long>(looked),
                static_cast<unsigned long long>(from_image), static_cast<unsigned long long>(sent_back),
                static_cast<unsigned long long>(GetTranslationStats().image_killed - killed));
    return 0;
}
