/* Throwback32 file, GPL-3.0-or-later; see LICENSE.
 *
 * jitload-bench: what loading saved blocks and copying shared blocks costs, per
 * block, and whether the copies are right. Dynarmic's arm64 backend runs here on
 * the x86-64 build machine: it translates real guest libraries into arm64 code,
 * saves it, loads it and copies it, but never runs it. Cache maintenance is
 * counted, and done on an arm64 machine only (shim/oaknut/code_block.hpp).
 *
 *   jitload-bench bench  <file.tb32code> <blocks> <lib.so> [lib.so ...]
 *   jitload-bench check  <file.tb32code> <blocks> <lib.so> [lib.so ...]
 *   jitload-bench races  <file.tb32code> <seconds>
 *   jitload-bench image  <file.tb32code> <blocks> <lib.so> [lib.so ...]
 *   jitload-bench image-check  <file.tb32code> <blocks> <lib.so> [lib.so ...]
 *   jitload-bench image-races  <file.tb32code> <seconds>
 *   jitload-bench ahead  <us> <blocks> <lib.so> [lib.so ...]
 *   jitload-bench ahead-check  <file.tb32code> <blocks> <seconds> <lib.so> [lib.so ...]
 *   jitload-bench hole   <threads> <arm|thumb>
 *
 * bench: times a first launch (translate, publish, save), a second launch
 * (load), and more threads (copy). check: every block of a loaded and of a
 * copied cache is compared word by word with a cache that translated it itself,
 * also after random invalidations. races: threads copy blocks while guest code
 * changes under them; a block made from code older than the last invalidation
 * its thread has seen fails the run (build it with -DJITLOAD_SANITIZE=thread).
 *
 * image, image-check, image-races: the same for the code image of the saved file
 * (image_modes.h); image times it beside the loader without one, in one run, and
 * beside the one of commit 4ffb9d8 when it is built in (JITLOAD_START_DIR).
 * (image_modes.h); image times it beside the loader without one, in one run.
 * ahead, ahead-check: threads that translate what a new block leads to
 * (ahead_modes.h); <us> is how long the guest runs between two new blocks.
 * hole: threads that all translate their first block at once, one that reads
 * the thread pointer, and what translate_ir_ms makes of it.
 */

#include <algorithm>
#include <atomic>
#include <barrier>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <random>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <elf.h>
#include <fcntl.h>
#include <malloc.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <boost/icl/interval_set.hpp>
#include <boost/variant.hpp>
#include <oaknut/oaknut.hpp>

#include "dynarmic/backend/arm64/a32_address_space.h"
#include "dynarmic/backend/arm64/a32_jitstate.h"
#ifndef JITLOAD_BASE
#    include "dynarmic/backend/arm64/code_image.h"
#endif
#include "dynarmic/backend/exception_handler.h"
#include "dynarmic/common/saved_code.h"
#include "dynarmic/common/shared_code.h"
#include "dynarmic/frontend/A32/a32_location_descriptor.h"
#include "dynarmic/interface/A32/a32.h"
#include "dynarmic/interface/A32/coprocessor.h"
#include "dynarmic/interface/A32/coprocessor_util.h"
#include "dynarmic/interface/exclusive_monitor.h"
#include "dynarmic/interface/translation_stats.h"
#include "dynarmic/ir/basic_block.h"
#include "dynarmic/ir/opcodes.h"
#include "dynarmic/ir/terminal.h"
#ifdef JITLOAD_START
#    include "start_loader.h"
#endif

using namespace Dynarmic;
using Backend::Arm64::A32AddressSpace;
using Backend::Arm64::CodePtr;

namespace Dynarmic::Backend {
// No code runs here, so no fault handler; blocks are made with fastmem as on the phone.
struct ExceptionHandler::Impl final {};
ExceptionHandler::ExceptionHandler() = default;
ExceptionHandler::~ExceptionHandler() = default;
void ExceptionHandler::Register(oaknut::CodeBlock&, std::size_t) {}
#ifndef JITLOAD_BASE
void ExceptionHandler::Register(void*, std::size_t) {}
#endif
bool ExceptionHandler::SupportsFastmem() const noexcept { return true; }
void ExceptionHandler::SetFastmemCallback(std::function<FakeCall(u64)>) {}
}  // namespace Dynarmic::Backend

namespace Dynarmic::Backend::Arm64 {
// A32AddressSpace names A32Core its friend. The real one (a32_core.h) runs code
// and is not in this program; this one lets the check look inside.
class A32Core {
public:
#ifndef JITLOAD_BASE
    static EmittedBlockInfo Emit(A32AddressSpace& space, IR::LocationDescriptor d) {
        return space.Emit(space.GenerateIR(d));
    }
    static u32* Base(A32AddressSpace& space) { return space.mem.ptr(); }
    static std::ptrdiff_t PreludeEnd(A32AddressSpace& space) { return space.prelude_info.end_of_prelude; }
    static void* Dispatcher(A32AddressSpace& space) { return space.prelude_info.return_to_dispatcher; }
    static FakeCall Fault(A32AddressSpace& space, CodePtr at) { return space.FastmemCallback(reinterpret_cast<u64>(at)); }
    static void* Prelude(A32AddressSpace& space, LinkTarget target) { return space.PreludeTarget(target); }
    static bool IsDoor(CodePtr entry) { return A32AddressSpace::IsDoor(entry); }
    static bool Marked(A32AddressSpace& space, IR::LocationDescriptor d) { return space.fastmem_manager.HasMarkerIn(d); }
    static std::optional<u64> Hash(const A32AddressSpace& space, u64 start, u64 end) {
        return space.GuestCodeHash(IR::LocationDescriptor{start}, IR::LocationDescriptor{end});
    }
    static void LinkPrelude(A32AddressSpace& space, u32* site, const A32::PackedBlock& block) {
        for (u32 i = 0; i < block.relocations; ++i) {
            space.LinkPrelude(site + block.Relocations()[i].Word(), static_cast<LinkTarget>(block.Relocations()[i].Target()));
        }
    }
    struct Found {
        std::vector<A32::PackedBlock::Patch> patches;
        u32 end_pc;
    };
    // What the space knows about the block whose code is at `entry`.
    static Found Look(A32AddressSpace& space, CodePtr entry) {
        const auto* block = space.ReverseGet(entry);
        const size_t end = block == &space.placed.back() ? space.patches.size() : block[1].first_patch;
        return {{space.patches.begin() + block->first_patch, space.patches.begin() + end}, block->end_pc};
    }
#endif
};
}  // namespace Dynarmic::Backend::Arm64
using Backend::Arm64::A32Core;

namespace {

u8* g_arena;  // 4 GiB, guest address = offset
constexpr u64 kArena = u64{1} << 32;
std::vector<std::atomic<u8>> g_pages(kArena >> 12);

using Clock = std::chrono::steady_clock;
double Ns(Clock::duration d) { return std::chrono::duration<double, std::nano>(d).count(); }

// The reads cost what the runtime's do (a32_machine.cpp Read, GuestArena::IsMapped).
struct Callbacks final : A32::UserCallbacks {
    u64 reads = 0;
    std::function<void(u32)> after_code_read;  // another thread, at that moment
    template<typename T>
    T Read(u32 addr) {
        ++reads;
        const u64 last = (u64{addr} + sizeof(T) - 1) >> 12;
        for (u64 page = addr >> 12; page <= last; ++page) {
            if (page >= g_pages.size() || g_pages[page].load(std::memory_order_acquire) == 0) {
                return 0;
            }
        }
        T value;
        std::memcpy(&value, g_arena + addr, sizeof(T));
        return value;
    }
    std::optional<u32> MemoryReadCode(u32 a) override {
        if (g_pages[a >> 12].load(std::memory_order_acquire) == 0) {
            return std::nullopt;
        }
        const u32 word = __atomic_load_n(reinterpret_cast<u32*>(g_arena + (a & ~3u)), __ATOMIC_RELAXED);
        if (after_code_read) {
            after_code_read(a);
        }
        return word;
    }
#ifndef JITLOAD_BASE
    const u8* GuestCode(u32 start, size_t size) override {
        for (u64 page = start >> 12; page <= (u64{start} + size - 1) >> 12; ++page) {
            if (page >= g_pages.size() || g_pages[page].load(std::memory_order_acquire) == 0) {
                return nullptr;
            }
        }
        return g_arena + start;
    }
#endif
    u8 MemoryRead8(u32 a) override { return Read<u8>(a); }
    u16 MemoryRead16(u32 a) override { return Read<u16>(a); }
    u32 MemoryRead32(u32 a) override { return Read<u32>(a); }
    u64 MemoryRead64(u32 a) override { return Read<u64>(a); }
    void MemoryWrite8(u32, u8) override {}
    void MemoryWrite16(u32, u16) override {}
    void MemoryWrite32(u32, u32) override {}
    void MemoryWrite64(u32, u64) override {}
    void InterpreterFallback(u32, size_t) override {}
    void CallSVC(u32) override {}
    void ExceptionRaised(u32, A32::Exception) override {}
    void AddTicks(u64) override {}
    u64 GetTicksRemaining() override { return 1; }
};

struct Cp15 final : A32::Coprocessor {
    using CoprocReg = A32::CoprocReg;
    u32 word = 0;
    static u64 Nothing(void*, u32, u32) { return 0; }
    std::optional<Callback> CompileInternalOperation(bool, unsigned, CoprocReg, CoprocReg, CoprocReg, unsigned) override { return Callback{&Nothing, nullptr}; }
    CallbackOrAccessOneWord CompileSendOneWord(bool, unsigned, CoprocReg, CoprocReg, unsigned) override { return &word; }
    CallbackOrAccessTwoWords CompileSendTwoWords(bool, unsigned, CoprocReg) override { return Callback{&Nothing, nullptr}; }
    CallbackOrAccessOneWord CompileGetOneWord(bool, unsigned, CoprocReg, CoprocReg, unsigned) override { return &word; }
    CallbackOrAccessTwoWords CompileGetTwoWords(bool, unsigned, CoprocReg) override { return Callback{&Nothing, nullptr}; }
    std::optional<Callback> CompileLoadWords(bool, bool, CoprocReg, std::optional<u8>) override { return Callback{&Nothing, nullptr}; }
    std::optional<Callback> CompileStoreWords(bool, bool, CoprocReg, std::optional<u8>) override { return Callback{&Nothing, nullptr}; }
};

// One guest thread's translator, set up as A32Machine::Impl::AddJit does.
struct Thread {
    Callbacks callbacks;
    std::unique_ptr<A32AddressSpace> space;

    explicit Thread(std::shared_ptr<A32::SharedCode> store, size_t code_cache_size = 128 * 1024 * 1024) {
        static ExclusiveMonitor monitor{512};
        A32::UserConfig conf{};
        conf.callbacks = &callbacks;
        conf.global_monitor = &monitor;
        conf.arch_version = A32::ArchVersion::v7;
        conf.enable_cycle_counting = true;
        conf.always_little_endian = true;
        conf.code_cache_size = code_cache_size;
        conf.check_halt_on_memory_access = true;
        conf.fastmem_pointer = reinterpret_cast<std::uintptr_t>(g_arena);
        const auto cp15 = std::make_shared<Cp15>();
        conf.coprocessors[15] = cp15;
#ifndef JITLOAD_BASE
        conf.coprocessor_words[0] = &cp15->word;
#endif
        conf.shared_code = std::move(store);
        space = std::make_unique<A32AddressSpace>(conf);
    }
};

std::vector<u64> g_seeds;

// Maps a library at `base` and adds its functions (unwind table) to g_seeds.
u32 LoadLibrary(const char* path, u32 base) {
    FILE* const file = std::fopen(path, "rb");
    if (file == nullptr) {
        std::perror(path);
        std::exit(2);
    }
    std::vector<u8> bytes;
    std::fseek(file, 0, SEEK_END);
    bytes.resize(static_cast<size_t>(std::ftell(file)));
    std::rewind(file);
    if (std::fread(bytes.data(), 1, bytes.size(), file) != bytes.size()) {
        std::exit(2);
    }
    std::fclose(file);
    Elf32_Ehdr eh;
    std::memcpy(&eh, bytes.data(), sizeof(eh));
    u32 top = base, text_end = 0, thumb_votes = 0, votes = 0;
    std::vector<Elf32_Phdr> phdrs(eh.e_phnum);
    std::memcpy(phdrs.data(), bytes.data() + eh.e_phoff, eh.e_phnum * sizeof(Elf32_Phdr));
    for (const auto& ph : phdrs) {
        if (ph.p_type != PT_LOAD) {
            continue;
        }
        std::memcpy(g_arena + base + ph.p_vaddr, bytes.data() + ph.p_offset, ph.p_filesz);
        for (u64 at = (base + ph.p_vaddr) >> 12; at <= (base + ph.p_vaddr + ph.p_memsz) >> 12; ++at) {
            g_pages[at] = 1;
        }
        top = std::max(top, base + ph.p_vaddr + ph.p_memsz);
        if ((ph.p_flags & PF_X) != 0) {
            text_end = base + ph.p_vaddr + ph.p_filesz;
        }
    }
    std::vector<Elf32_Shdr> shdrs(eh.e_shnum);
    std::memcpy(shdrs.data(), bytes.data() + eh.e_shoff, eh.e_shnum * sizeof(Elf32_Shdr));
    for (const auto& sh : shdrs) {
        if (sh.sh_type != SHT_DYNSYM) {
            continue;
        }
        for (u32 at = 0; at + sizeof(Elf32_Sym) <= sh.sh_size; at += sizeof(Elf32_Sym)) {
            Elf32_Sym sym;
            std::memcpy(&sym, bytes.data() + sh.sh_offset + at, sizeof(sym));
            if (ELF32_ST_TYPE(sym.st_info) == STT_FUNC && sym.st_value != 0) {
                ++votes;
                thumb_votes += sym.st_value & 1;
            }
        }
    }
    const bool thumb = thumb_votes * 2 > votes;
    size_t functions = 0;
    for (const auto& ph : phdrs) {
        if (ph.p_type != PT_ARM_EXIDX) {
            continue;
        }
        for (u32 at = 0; at < ph.p_filesz; at += 8) {
            u32 word;
            std::memcpy(&word, bytes.data() + ph.p_offset + at, 4);
            const u32 pc = base + ph.p_vaddr + at + static_cast<u32>(static_cast<s32>(word << 1) >> 1);
            if (pc < text_end) {
                g_seeds.push_back(A32::LocationDescriptor{pc, A32::PSR{thumb ? 0x30u : 0x10u}, A32::FPSCR{}}.UniqueHash());
                ++functions;
            }
        }
    }
    std::printf("%s at %08x: %zu functions, %s\n", path, base, functions, thumb ? "Thumb" : "ARM");
    return (top + 0xffffu) & ~0xffffu;
}

// The blocks a block's end names.
struct Successors : boost::static_visitor<void> {
    std::vector<u64>& out;
    explicit Successors(std::vector<u64>& out) : out(out) {}
    void operator()(const IR::Term::LinkBlock& t) const { out.push_back(t.next.Value()); }
    void operator()(const IR::Term::LinkBlockFast& t) const { out.push_back(t.next.Value()); }
    void operator()(const IR::Term::If& t) const {
        boost::apply_visitor(*this, t.then_);
        boost::apply_visitor(*this, t.else_);
    }
    void operator()(const IR::Term::CheckBit& t) const {
        boost::apply_visitor(*this, t.then_);
        boost::apply_visitor(*this, t.else_);
    }
    void operator()(const IR::Term::CheckHalt& t) const { boost::apply_visitor(*this, t.else_); }
    template<typename T>
    void operator()(const T&) const {}
};

// A list of blocks to ask for, in the order a run might: functions picked at
// random, each followed along its branches and up to four calls deep.
std::vector<u64> MakeTrace(size_t want) {
    Thread walker{nullptr};
    std::mt19937_64 random{32};
    std::shuffle(g_seeds.begin(), g_seeds.end(), random);
    std::vector<u64> trace;
    std::unordered_set<u64> seen;
    for (const u64 seed : g_seeds) {
        std::vector<std::pair<u64, int>> stack{{seed, 0}};
        while (!stack.empty() && trace.size() < want) {
            const auto [value, depth] = stack.back();
            stack.pop_back();
            const u32 pc = static_cast<u32>(value);
            if (pc >> 12 >= g_pages.size() || g_pages[pc >> 12] == 0 || !seen.insert(value).second) {
                continue;
            }
            const IR::Block block = walker.space->GenerateIR(IR::LocationDescriptor{value});
            trace.push_back(value);
            std::vector<u64> next;
            boost::apply_visitor(Successors{next}, block.GetTerminal());
            if (block.HasConditionFailedLocation()) {
                next.push_back(block.ConditionFailedLocation().Value());
            }
            for (const auto& inst : block) {
                if (inst.GetOpcode() == IR::Opcode::PushRSB) {
                    next.push_back(inst.GetArg(0).GetU64());
                }
            }
            for (auto it = next.rbegin(); it != next.rend(); ++it) {
                const s64 away = static_cast<s64>(static_cast<u32>(*it)) - pc;
                const int step = away > 0x4000 || away < -0x4000 ? 1 : 0;
                if (depth + step <= 4) {
                    stack.push_back({*it, depth + step});
                }
            }
        }
        if (trace.size() >= want) {
            break;
        }
    }
    return trace;
}

struct Result {
    double ns = 0;
    oaknut::MaintenanceCounts flush;
};

Result GetAll(Thread& thread, const std::vector<u64>& trace) {
    const oaknut::MaintenanceCounts before = oaknut::maintenance_counts;
    const auto t0 = Clock::now();
    for (const u64 value : trace) {
        if (thread.space->GetOrEmit(IR::LocationDescriptor{value}) == nullptr) {
            std::abort();
        }
    }
    Result result{Ns(Clock::now() - t0), oaknut::maintenance_counts};
    result.flush.calls -= before.calls;
    result.flush.dlines -= before.dlines;
    result.flush.ilines -= before.ilines;
    return result;
}

void Print(const char* name, const Result& r, size_t blocks) {
    const double n = static_cast<double>(blocks);
    std::printf("%-34s %8.0f ns/block   flush: %.2f calls, %.2f lines per block\n", name, r.ns / n,
                static_cast<double>(r.flush.calls) / n, static_cast<double>(r.flush.dlines) / n);
}

double SinceMs(Clock::time_point t0) { return Ns(Clock::now() - t0) / 1e6; }

double CpuNs(clockid_t clock) {
    timespec now{};
    ::clock_gettime(clock, &now);
    return static_cast<double>(now.tv_sec) * 1e9 + static_cast<double>(now.tv_nsec);
}

double ResidentMb() {
    long pages = 0;
    if (FILE* const f = std::fopen("/proc/self/statm", "r")) {
        (void)std::fscanf(f, "%*s %ld", &pages);
        std::fclose(f);
    }
    return static_cast<double>(pages) * 4096 / 1e6;
}

#ifndef JITLOAD_BASE
// What a copy is made of: each piece on its own, over all published blocks.
void Split(const std::shared_ptr<A32::SharedCode>& store, const std::vector<u64>& trace) {
    Thread first{store};
    std::vector<const A32::PackedBlock*> blocks;
    A32::SavedCode* const saved = store->impl->saved.load();
    for (const u64 value : trace) {
        A32::SavedCode::Found found;
        if (const auto* block = saved->Take(value, [](const auto& b) { return std::optional<u64>{b.guest_hash}; }, found)) {
            blocks.push_back(block);
        }
    }
    const double n = static_cast<double>(blocks.size());
    const auto time = [&](const char* name, auto&& piece) {
        double best = 1e18;
        for (int round = 0; round < 5; ++round) {
            const auto t0 = Clock::now();
            piece();
            best = std::min(best, Ns(Clock::now() - t0) / n);
        }
        std::printf("    %-44s %6.0f ns/block\n", name, best);
    };
    u64 sum = 0;
    time("two clock reads", [&] {
        for (size_t i = 0; i < blocks.size(); ++i) {
            const auto t0 = Clock::now();
            sum += static_cast<u64>((Clock::now() - t0).count());
        }
    });
    time("hashing the guest code", [&] {
        for (const auto* b : blocks) {
            sum += *A32Core::Hash(*first.space, b->descriptor, b->end_descriptor);
        }
    });
    time("finding the saved block", [&] {
        for (const auto* b : blocks) {
            A32::SavedCode::Found found;
            sum += saved->Take(b->descriptor, [](const auto& c) { return std::optional<u64>{c.guest_hash}; }, found) != nullptr;
        }
    });
    constexpr size_t kSize = 64u << 20;
    u8* to = nullptr;
    const auto map = [&] {
        if (to != nullptr) {
            ::munmap(to, kSize);
        }
        to = static_cast<u8*>(::mmap(nullptr, kSize, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE | MAP_NORESERVE, -1, 0));
    };
    const auto copy = [&] {
        size_t at = 0;
        for (const auto* b : blocks) {
            std::memcpy(to + at, b->Code(), b->code_words * 4);
            at += b->code_words * 4;
        }
    };
    time("copying the code, into new pages", [&] {
        map();
        copy();
    });
    time("copying the code, into used pages", copy);
    ::munmap(to, kSize);
    to = reinterpret_cast<u8*>(A32Core::Base(*first.space)) + A32Core::PreludeEnd(*first.space);
    copy();
    time("branches to the prelude", [&] {
        size_t at = 0;
        for (const auto* b : blocks) {
            A32Core::LinkPrelude(*first.space, reinterpret_cast<u32*>(to + at), *b);
            at += b->code_words * 4;
        }
    });
    if (sum == 1) {
        std::printf("\n");
    }
}
#endif

int Bench(const std::string& file, const std::vector<u64>& trace) {
    ::unlink(file.c_str());
    TranslationStats before = GetTranslationStats();
    {
        auto store = std::make_shared<A32::SharedCode>();
        store->SaveTo(file, 1, 256u << 20, false);
        Thread first{store};
        const Result r = GetAll(first, trace);
        const TranslationStats now = GetTranslationStats();
        Print("1st launch: translate and save", r, trace.size());
        std::printf("    of it translating %.0f ns/block, code %.0f bytes/block, saved %llu, private %llu\n",
                    static_cast<double>(now.ir_ns + now.emit_ns - before.ir_ns - before.emit_ns) / trace.size(),
                    static_cast<double>(now.code_bytes - before.code_bytes) / trace.size(),
                    static_cast<unsigned long long>(now.saved_written - before.saved_written),
                    static_cast<unsigned long long>(now.shared_private - before.shared_private));
    }
    if (FILE* const f = std::fopen(file.c_str(), "rb")) {
        std::fseek(f, 0, SEEK_END);
        std::printf("    file %.1f bytes/block\n", static_cast<double>(std::ftell(f)) / trace.size());
        std::fclose(f);
    }
    std::vector<double> load, copy, open;
    double thread_bytes = 0;
    double elsewhere_ns = 0;
    double first_flush_ns = 0;
    double flush_ns = 0;
    Result load_result, copy_result;
    std::shared_ptr<A32::SharedCode> store;
    std::vector<u64> shared;
    for (int round = 0; round < 5; ++round) {
        store = nullptr;
        ::malloc_trim(0);
        const double empty = ResidentMb();
        store = std::make_shared<A32::SharedCode>();
        const double cpu = CpuNs(CLOCK_PROCESS_CPUTIME_ID) - CpuNs(CLOCK_THREAD_CPUTIME_ID);
        const auto t0 = Clock::now();
        store->SaveTo(file, 1, 256u << 20, false);
        open.push_back(SinceMs(t0));
        Thread second{store};
        if (shared.empty()) {
            // Without the blocks that use a coprocessor: those are translated in
            // every cache, before and after.
            for (const u64 value : trace) {
                const TranslationStats a = GetTranslationStats();
                second.space->GetOrEmit(IR::LocationDescriptor{value});
                if (GetTranslationStats().blocks == a.blocks) {
                    shared.push_back(value);
                }
            }
            std::printf("    memory for a loaded game's store and one thread's copies: %.0f bytes/block\n",
                        (ResidentMb() - empty) * 1e6 / static_cast<double>(trace.size()));
            round = -1;
            open.clear();
            continue;
        }
        before = GetTranslationStats();
        load_result = GetAll(second, shared);
        const TranslationStats now = GetTranslationStats();
        // Counts reach the totals 16 copies at a time.
        if (now.blocks != before.blocks || now.saved_loaded - before.saved_loaded + 16 < shared.size()) {
            std::printf("not all loaded: %llu translated\n", static_cast<unsigned long long>(now.blocks - before.blocks));
            return 1;
        }
        load.push_back(load_result.ns);
        elsewhere_ns = CpuNs(CLOCK_PROCESS_CPUTIME_ID) - CpuNs(CLOCK_THREAD_CPUTIME_ID) - cpu;
        const double resident = ResidentMb();
        Thread third{store};
        copy_result = GetAll(third, shared);
        copy.push_back(copy_result.ns);
        thread_bytes = (ResidentMb() - resident) * 1e6;
        // Small flushes, as a guest JIT does; the first one alone, because it
        // may have lists to make.
        std::mt19937 random{1};
        const auto flush = [&] {
            const u32 at = static_cast<u32>(shared[random() % shared.size()]) & ~3u;
            store->impl->Invalidate(at, 8);
            boost::icl::interval_set<u32> range;
            range.add(boost::icl::discrete_interval<u32>::closed(at, at + 7));
            third.space->InvalidateCacheRanges(range);
        };
        const auto t1 = Clock::now();
        flush();
        first_flush_ns = Ns(Clock::now() - t1);
        const auto t2 = Clock::now();
        for (int i = 0; i < 1000; ++i) {
            flush();
        }
        flush_ns = Ns(Clock::now() - t2) / 1000;
    }
    std::sort(open.begin(), open.end());
    std::sort(load.begin(), load.end());
    std::sort(copy.begin(), copy.end());
    std::printf("%zu blocks loaded, %zu translated in every cache (coprocessor)\n", shared.size(), trace.size() - shared.size());
    std::printf("%-34s %8.2f ms\n", "2nd launch: open the file", open[2]);
    load_result.ns = load[2];
    copy_result.ns = copy[2];
    Print("2nd launch: load", load_result, shared.size());
    std::printf("    and on the thread that unpacks ahead %.0f ns/block\n", elsewhere_ns / static_cast<double>(shared.size()));
    Print("another thread: copy", copy_result, shared.size());
    std::printf("    memory for one more thread's copies: %.0f bytes/block\n", thread_bytes / static_cast<double>(shared.size()));
    std::printf("guest flushes 8 bytes: %.0f ns, the first time %.0f ns\n", flush_ns, first_flush_ns);
#ifndef JITLOAD_BASE
    Split(store, shared);
#endif
    for (const unsigned threads : {4u, 8u}) {
        std::vector<std::unique_ptr<Thread>> all;
        for (unsigned i = 0; i < threads; ++i) {
            all.push_back(std::make_unique<Thread>(store));
        }
        std::vector<double> ns(threads);
        std::vector<std::thread> run;
        for (unsigned i = 0; i < threads; ++i) {
            run.emplace_back([&, i] { ns[i] = GetAll(*all[i], shared).ns; });
        }
        double sum = 0;
        for (unsigned i = 0; i < threads; ++i) {
            run[i].join();
            sum += ns[i];
        }
        std::printf("%u threads copy at once            %8.0f ns/block and thread\n", threads,
                    sum / threads / static_cast<double>(shared.size()));
    }
    return 0;
}

#ifndef JITLOAD_BASE

// ---- check ----

[[noreturn]] void Wrong(const char* what, u64 descriptor) {
    std::printf("WRONG: %s, block %016llx\n", what, static_cast<unsigned long long>(descriptor));
    std::exit(1);
}

// A block as this program's own translator made it, for comparing.
struct Reference {
    std::vector<u32> words;
    Backend::Arm64::EmittedBlockInfo info;
};

class Checker {
public:
    // Compares every block of `trace` that `thread` holds: each code word, where
    // the words that linking writes point, and the fastmem patches. Returns how
    // many it holds.
    size_t Check(Thread& thread, const std::vector<u64>& trace, const char* what) {
        A32AddressSpace& space = *thread.space;
        u32* const base = A32Core::Base(space);
        u32* const reference_base = A32Core::Base(*reference_->space);
        if (A32Core::PreludeEnd(space) != A32Core::PreludeEnd(*reference_->space)) {
            Wrong("preludes differ in size", 0);
        }
        size_t held = 0;
        for (const u64 value : trace) {
            const CodePtr entry = space.Get(IR::LocationDescriptor{value});
            if (entry == nullptr || A32Core::IsDoor(entry) || A32Core::Marked(space, IR::LocationDescriptor{value})) {
                continue;
            }
            ++held;
            const Reference& want = Of(value);
            // A block of conditional instructions ends before one with another
            // condition, and goes on to the block there. When only that next
            // instruction has changed, a fresh translation can be longer; the
            // older one still does the same.
            const u32 end = A32Core::Look(space, entry).end_pc;
            if (end < A32Core::Look(*reference_->space, want.info.entry_point).end_pc && changed.contains(end & ~3u)) {
                continue;
            }
            const u32* const code = reinterpret_cast<const u32*>(entry);
            std::vector<bool> done(want.words.size(), false);
            for (const auto& r : want.info.relocations) {
                const size_t word = static_cast<size_t>(r.code_offset) / 4;
                done[word] = true;
                // The same branch to the same place in the other prelude.
                const u32* const reference_site = reinterpret_cast<const u32*>(want.info.entry_point) + word;
                if ((code[word] ^ *reference_site) >> 26 != 0
                    || Target(code + word, code[word]) - base != Target(reference_site, *reference_site) - reference_base) {
                    std::printf("%s: ", what);
                    Wrong("a branch to the prelude goes elsewhere", value);
                }
            }
            for (const auto& [target, list] : want.info.block_relocations) {
                for (const auto& r : list) {
                    CheckLink(space, code, static_cast<size_t>(r.code_offset) / 4, r.type, target, done, what, value);
                }
            }
            for (size_t i = 0; i < want.words.size(); ++i) {
                if (!done[i] && code[i] != want.words[i]) {
                    std::printf("%s: ", what);
                    Wrong("a code word differs", value);
                }
            }
            const A32Core::Found found = A32Core::Look(space, entry);
            if (found.patches.size() != want.info.fastmem_patch_info.size()) {
                Wrong("fastmem patches missing", value);
            }
            for (const auto& patch : found.patches) {
                const auto it = want.info.fastmem_patch_info.find(patch.offset);
                if (it == want.info.fastmem_patch_info.end()
                    || it->second.fc.call_pc - reinterpret_cast<u64>(want.info.entry_point) != patch.call_offset
                    || it->second.recompile != patch.Recompile()
                    || std::get<0>(it->second.marker).Value() != value || std::get<1>(it->second.marker) != patch.MarkerIndex()) {
                    Wrong("a fastmem patch differs", value);
                }
            }
        }
        return held;
    }

    // Doors go to the block they stand for. Returns how many there are.
    size_t CheckDoors(Thread& thread, const Backend::Arm64::CodeImage& image, const std::vector<u64>& trace) {
        std::unordered_map<u64, CodePtr> entries;
        for (u32 i = 0; i < image.Blocks(); ++i) {
            entries[image.At(i).descriptor] = image.At(i).entry;
        }
        size_t doors = 0;
        for (const u64 value : trace) {
            const CodePtr entry = thread.space->Get(IR::LocationDescriptor{value});
            if (entry == nullptr || !A32Core::IsDoor(entry)) {
                continue;
            }
            CodePtr target;
            std::memcpy(&target, entry + 8, sizeof(target));
            if (target != entries[value]) {
                Wrong("a door does not go to the block in the image", value);
            }
            ++doors;
        }
        return doors;
    }

    A32AddressSpace* ReferenceSpace() { return reference_->space.get(); }

    const Reference& Of(u64 value) {
        auto [it, fresh] = blocks_.try_emplace(value);
        if (fresh) {
            it->second.info = A32Core::Emit(*reference_->space, IR::LocationDescriptor{value});
            const u32* const words = reinterpret_cast<const u32*>(it->second.info.entry_point);
            it->second.words.assign(words, words + it->second.info.size / 4);
        }
        return it->second;
    }

    std::unordered_set<u32> changed;  // guest words written after the code was translated

    void Forget() {
        blocks_.clear();
        reference_ = std::make_unique<Thread>(nullptr);
    }

private:
    static const u32* Target(const u32* site, u32 branch) {
        return site + (static_cast<s32>(branch << 6) >> 6);
    }

    static void CheckLink(A32AddressSpace& space, const u32* code, size_t word, Backend::Arm64::BlockRelocationType type,
                          IR::LocationDescriptor target, std::vector<bool>& done, const char* what, u64 value) {
        using Backend::Arm64::BlockRelocationType;
        const CodePtr goal = space.Get(target);
        u32 want[2];
        oaknut::CodeGenerator c{want, const_cast<u32*>(code + word)};
        size_t words = 1;
        if (type == BlockRelocationType::Branch) {
            if (goal != nullptr) {
                c.B(reinterpret_cast<const void*>(goal));
            } else {
                c.NOP();
            }
        } else if (type == BlockRelocationType::MoveToScratch1) {
            c.ADRL(oaknut::XReg{17}, goal != nullptr ? reinterpret_cast<const void*>(goal) : A32Core::Dispatcher(space));
            words = 2;
        } else {
            Wrong("a kind of link this check does not know", value);
        }
        for (size_t i = 0; i < words; ++i) {
            done[word + i] = true;
            if (code[word + i] != want[i]) {
                std::printf("%s: ", what);
                Wrong(goal != nullptr ? "a link does not go to the block" : "a link goes to a block that is gone", value);
            }
        }
    }

    std::unique_ptr<Thread> reference_ = std::make_unique<Thread>(nullptr);
    std::unordered_map<u64, Reference> blocks_;
};

using Ranges = boost::icl::interval_set<u32>;

// Changes a bit or two in `count` guest words of the trace's blocks. Returns
// where, and what was there.
std::vector<std::pair<u32, u32>> ChangeWords(const std::vector<u64>& trace, std::mt19937& random, int count, std::unordered_set<u32>& changed) {
    std::vector<std::pair<u32, u32>> before;
    for (int i = 0; i < count; ++i) {
        const u32 at = static_cast<u32>(trace[random() % trace.size()]) & ~3u;
        if (!changed.insert(at).second) {
            continue;
        }
        u32 word;
        std::memcpy(&word, g_arena + at, 4);
        before.push_back({at, word});
        word ^= 0x00010001u << (random() % 8);
        std::memcpy(g_arena + at, &word, 4);
    }
    return before;
}

int Check(const std::string& file, const std::vector<u64>& trace) {
    ::unlink(file.c_str());
    Checker checker;
    std::mt19937 random{7};
    const auto say = [](const char* what, size_t n) { std::printf("ok: %-58s %zu\n", what, n); };
    {
        auto store = std::make_shared<A32::SharedCode>();
        store->SaveTo(file, 1, 256u << 20, false);
        Thread first{store};
        GetAll(first, trace);
        say("translated blocks", checker.Check(first, trace, "translated"));
    }
    auto store = std::make_shared<A32::SharedCode>();
    store->SaveTo(file, 1, 256u << 20, false);
    {
        const TranslationStats a = GetTranslationStats();
        Thread second{store};
        GetAll(second, trace);
        const TranslationStats b = GetTranslationStats();
        if (b.blocks - a.blocks > 100 || b.saved_bad != a.saved_bad || b.saved_stale != a.saved_stale) {
            Wrong("a second launch did not load what the first saved", b.blocks - a.blocks);
        }
        say("loaded blocks", checker.Check(second, trace, "loaded"));
        Thread third{store};
        GetAll(third, trace);
        say("copied blocks", checker.Check(third, trace, "copied"));

        // Invalidations at random, in the thread and in the store, against a
        // plain search over all blocks.
        size_t dropped = 0;
        for (int round = 0; round < 60; ++round) {
            Ranges ranges;
            std::vector<std::pair<u64, u64>> plain;
            for (u32 n = 1 + random() % 3; n != 0; --n) {
                const u32 start = static_cast<u32>(trace[random() % trace.size()]) + random() % 64 - 32;
                const u32 size = round % 10 == 9 ? 1 + random() % 2'000'000 : 1 + random() % (round % 3 == 0 ? 8 : 6000);
                ranges.add(boost::icl::discrete_interval<u32>::closed(start, start + size - 1));
                plain.push_back({start, u64{start} + size});
                store->impl->Invalidate(start, size);
            }
            std::unordered_set<u64> before;
            for (const u64 value : trace) {
                if (third.space->Get(IR::LocationDescriptor{value}) != nullptr) {
                    before.insert(value);
                }
            }
            std::unordered_map<u64, u32> ends;
            for (const u64 value : before) {
                ends[value] = A32Core::Look(*third.space, third.space->Get(IR::LocationDescriptor{value})).end_pc;
            }
            third.space->InvalidateCacheRanges(ranges);
            for (const u64 value : before) {
                const u32 pc = static_cast<u32>(value);
                bool hit = false;
                for (const auto& [from, to] : plain) {
                    hit = hit || (pc < to && ends[value] > from);
                }
                if (hit != (third.space->Get(IR::LocationDescriptor{value}) == nullptr)) {
                    Wrong(hit ? "an invalidated block is still there" : "a block was dropped for nothing", value);
                }
                dropped += hit;
            }
            if (round % 4 == 0) {
                checker.Check(third, trace, "after an invalidation");
            }
            for (size_t i = 0; i < trace.size() / 4; ++i) {
                third.space->GetOrEmit(IR::LocationDescriptor{trace[random() % trace.size()]});
            }
            if (round % 4 == 1) {
                checker.Check(third, trace, "copied again");
            }
            if (round == 30) {
                third.space->ClearCache();
            }
        }
        GetAll(third, trace);
        checker.Check(third, trace, "at the end");
        say("blocks dropped by 60 rounds of invalidations", dropped);
        checker.Check(second, trace, "loaded, later");

        // Faults: the access is translated without fastmem, and other threads
        // take that version from the store.
        size_t faults = 0;
        for (size_t i = 0; i < trace.size() && faults < 200; i += 7) {
            const IR::LocationDescriptor d{trace[i]};
            const CodePtr entry = second.space->Get(d);
            const auto& patches = checker.Of(trace[i]).info.fastmem_patch_info;
            if (entry == nullptr || patches.empty()) {
                continue;
            }
            const auto& [offset, patch] = *patches.begin();
            const Backend::FakeCall call = A32Core::Fault(*second.space, entry + offset);
            if (call.call_pc - reinterpret_cast<u64>(entry) != patch.fc.call_pc - reinterpret_cast<u64>(checker.Of(trace[i]).info.entry_point)) {
                Wrong("a fault goes on at the wrong place", trace[i]);
            }
            if (second.space->Get(d) != nullptr) {
                Wrong("a block that faulted is still there", trace[i]);
            }
            const CodePtr again = second.space->GetOrEmit(d);
            Thread* const other = &third;
            Ranges range;
            range.add(boost::icl::discrete_interval<u32>::closed(static_cast<u32>(trace[i]), static_cast<u32>(trace[i])));
            other->space->InvalidateCacheRanges(range);
            const CodePtr theirs = other->space->GetOrEmit(d);
            const size_t patches_left = A32Core::Look(*second.space, again).patches.size();
            if (patches_left >= patches.size() || A32Core::Look(*other->space, theirs).patches.size() != patches_left) {
                Wrong("the version without fastmem did not reach the other thread", trace[i]);
            }
            ++faults;
        }
        checker.Check(second, trace, "after faults");
        say("faults", faults);
    }
    store.reset();
    {
        const TranslationStats a = GetTranslationStats();
        auto verify = std::make_shared<A32::SharedCode>(true, [](const std::string& text) { std::printf("%s\n", text.c_str()); });
        verify->SaveTo(file, 1, 256u << 20, true);
        Thread one{verify}, two{verify};
        GetAll(one, trace);
        GetAll(two, trace);
        const TranslationStats b = GetTranslationStats();
        if (b.saved_verify_mismatch != a.saved_verify_mismatch || b.verify_mismatch != a.verify_mismatch
            || b.saved_verify_checked - a.saved_verify_checked < trace.size() || b.verify_checked - a.verify_checked + 100 < trace.size()) {
            Wrong("verify mode", b.saved_verify_mismatch - a.saved_verify_mismatch);
        }
        say("compared by verify mode, saved", b.saved_verify_checked - a.saved_verify_checked);
        say("compared by verify mode, shared", b.verify_checked - a.verify_checked);
    }
    {
        // An update of the game: some code is different at the next launch.
        ChangeWords(trace, random, 300, checker.changed);
        checker.Forget();
        const TranslationStats a = GetTranslationStats();
        auto changed = std::make_shared<A32::SharedCode>();
        changed->SaveTo(file, 1, 256u << 20, false);
        Thread one{changed}, two{changed};
        GetAll(one, trace);
        GetAll(two, trace);
        const TranslationStats b = GetTranslationStats();
        if (b.saved_stale == a.saved_stale) {
            Wrong("no block was found to be stale", 0);
        }
        checker.Check(one, trace, "after the guest code changed");
        checker.Check(two, trace, "after the guest code changed, copied");
        say("stale blocks translated again", b.saved_stale - a.saved_stale);
    }
    {
        auto again = std::make_shared<A32::SharedCode>();
        again->SaveTo(file, 1, 256u << 20, false);
        Thread one{again};
        size_t never_saved = 0;
        for (const u64 value : trace) {
            const TranslationStats a = GetTranslationStats();
            one.space->GetOrEmit(IR::LocationDescriptor{value});
            const TranslationStats b = GetTranslationStats();
            if (b.saved_stale == a.saved_stale) {
                continue;
            }
            // The change can make a block one that is never saved: it holds an
            // address of this process, or ends where it starts and so has no
            // guest code to hash. Its old entry is then refused each time.
            bool empty = false;
            again->impl->WithBlock(value, [&](const A32::PackedBlock& block) {
                empty = static_cast<u32>(block.end_descriptor) == static_cast<u32>(value);
            });
            if (b.saved_dropped == a.saved_dropped && !empty) {
                Wrong("a stale block was not saved again", value);
            }
            ++never_saved;
        }
        checker.Check(one, trace, "after saving the changed blocks");
        say("changed into blocks that are never saved", never_saved);
    }
    // A damaged file: bytes changed or the end cut off, at random.
    std::vector<u8> good;
    if (FILE* const f = std::fopen(file.c_str(), "rb")) {
        std::fseek(f, 0, SEEK_END);
        good.resize(static_cast<size_t>(std::ftell(f)));
        std::rewind(f);
        (void)std::fread(good.data(), 1, good.size(), f);
        std::fclose(f);
    }
    const TranslationStats a = GetTranslationStats();
    const std::vector<u64> part(trace.begin(), trace.begin() + static_cast<std::ptrdiff_t>(std::min<size_t>(trace.size(), 4000)));
    for (int round = 0; round < 12; ++round) {
        std::vector<u8> bad = good;
        for (u32 n = random() % 5; n != 0; --n) {
            bad[random() % (round % 2 == 0 ? std::min<size_t>(bad.size(), 200'000) : bad.size())] ^= 1 << (random() % 8);
        }
        if (round % 3 == 0) {
            bad.resize(random() % bad.size());
        }
        if (FILE* const f = std::fopen(file.c_str(), "wb")) {
            std::fwrite(bad.data(), 1, bad.size(), f);
            std::fclose(f);
        }
        for (int launch = 0; launch < 2; ++launch) {
            auto damaged = std::make_shared<A32::SharedCode>();
            damaged->SaveTo(file, 1, 256u << 20, false);
            Thread one{damaged};
            GetAll(one, part);
            checker.Check(one, part, "with a damaged file");
        }
    }
    say("bad blocks found in 12 damaged files", GetTranslationStats().saved_bad - a.saved_bad);
    std::printf("check passed\n");
    return 0;
}

// ---- races ----

// Functions in a page or so each hold `movw r0, #value; b next`: one aligned
// word, so a write is whole. Their values go through `ValueOf`.
constexpr u32 kFunctions = 4000;
constexpr u32 kFunctionBase = 0x40000000;
constexpr u32 kStride = 16;

// Every fourth version is the one the saved file holds.
u32 ValueOf(u32 version) { return 0x8000 | (version % 4 == 0 ? 0 : version & 0x7fff); }

u32 PcOf(u32 function) { return kFunctionBase + function * kStride; }

u64 DescriptorOf(u32 function) {
    return A32::LocationDescriptor{PcOf(function), A32::PSR{0x30u}, A32::FPSCR{}}.UniqueHash();
}

void WriteVersion(u32 function, u32 version) {
    const u32 value = ValueOf(version);
    const u32 movw = (0xf240u | ((value >> 11) & 1) << 10 | value >> 12) | (((value >> 8) & 7) << 12 | (value & 0xff)) << 16;
    __atomic_store_n(reinterpret_cast<u32*>(g_arena + PcOf(function)), movw, __ATOMIC_RELAXED);
}

// The one order the threads below rarely hit: the code changes, and is
// invalidated, after a check has read it and before the check is noted.
void ChangeDuringCheck(const std::string& file) {
    auto store = std::make_shared<A32::SharedCode>();
    store->SaveTo(file, 1, 256u << 20, false);
    int checks = 0;
    A32::SavedCode::Found found;
    const A32::PackedBlock* const block = store->impl->saved.load()->Take(
        DescriptorOf(5),
        [&](const A32::PackedBlock& candidate) -> std::optional<u64> {
            if (++checks > 1) {
                return ~candidate.guest_hash;
            }
            store->impl->Invalidate(PcOf(5), 4);
            return candidate.guest_hash;
        },
        found);
    if (checks != 2 || block != nullptr || found != A32::SavedCode::Found::Stale) {
        Wrong("a check of code that changed meanwhile counted", DescriptorOf(5));
    }
}

// The code changes after the translator read it, and the run ends before the
// writer has invalidated it. The next launch finds the new code there.
void ChangeDuringTranslation(const std::string& file) {
    const std::string own = file + ".change";
    std::remove(own.c_str());
    const IR::LocationDescriptor descriptor{DescriptorOf(5)};
    WriteVersion(5, 0);
    {
        auto store = std::make_shared<A32::SharedCode>();
        store->SaveTo(own, 1, 256u << 20, false);
        Thread thread{store};
        thread.callbacks.after_code_read = [](u32 pc) {
            if (pc == PcOf(5)) {
                WriteVersion(5, 1);
            }
        };
        thread.space->GetOrEmit(descriptor);
    }
    auto store = std::make_shared<A32::SharedCode>();
    store->SaveTo(own, 1, 256u << 20, false);
    Thread thread{store};
    const TranslationStats a = GetTranslationStats();
    thread.space->GetOrEmit(descriptor);
    const TranslationStats b = GetTranslationStats();
    if (b.saved_stale - a.saved_stale != 1 || b.blocks - a.blocks != 1) {
        Wrong("a translation of the old code was saved as one of the new", descriptor.Value());
    }
    WriteVersion(5, 0);
    std::remove(own.c_str());
}

std::vector<u64> MakeRaceCode() {
    for (u32 page = kFunctionBase >> 12; page <= PcOf(kFunctions + 1) >> 12; ++page) {
        g_pages[page] = 1;
    }
    std::vector<u64> all;
    for (u32 f = 0; f < kFunctions; ++f) {
        WriteVersion(f, 0);
        const u32 branch = 0x4770e004;  // b .+16 (to the next function); bx lr
        std::memcpy(g_arena + PcOf(f) + 4, &branch, 4);
        all.push_back(DescriptorOf(f));
    }
    const u32 last = 0x47704770;  // bx lr
    std::memcpy(g_arena + PcOf(kFunctions), &last, 4);
    return all;
}

#include "ahead_modes.h"

int Races(const std::string& file, double seconds) {
    const std::vector<u64> all = MakeRaceCode();
    ::unlink(file.c_str());
    {
        auto store = std::make_shared<A32::SharedCode>();
        store->SaveTo(file, 1, 256u << 20, false);
        Thread first{store};
        GetAll(first, all);
    }
    ChangeDuringCheck(file);
    ChangeDuringTranslation(file);

    // What Jit holds for this (a32_interface.cpp): ranges other threads dropped,
    // taken between two runs.
    struct Runner {
        std::unique_ptr<Thread> thread;
        std::mutex mutex;
        Ranges ranges;
        std::vector<std::pair<u32, u32>> news;  // function, version its invalidation was for
        std::vector<u32> seen = std::vector<u32>(kFunctions, 0);
        u64 looked = 0;
        u64 changed = 0;
    };
    std::atomic<bool> stop{false};
    std::vector<std::atomic<u32>> written(kFunctions);
    u64 looked = 0, changed = 0, writes = 0, rounds = 0;
    const TranslationStats a = GetTranslationStats();
    const auto t0 = Clock::now();
    // Each round is a launch, so that the saved blocks and the unpacking of the
    // file are in the race too.
    while (Ns(Clock::now() - t0) < seconds * 1e9) {
        ++rounds;
        for (u32 f = 0; f < kFunctions; ++f) {
            WriteVersion(f, 0);
            written[f] = 0;
        }
        stop = false;
        auto store = std::make_shared<A32::SharedCode>();
        std::vector<std::unique_ptr<Runner>> runners;
        for (int i = 0; i < 4; ++i) {
            runners.push_back(std::make_unique<Runner>());
            runners.back()->thread = std::make_unique<Thread>(store);
        }
        store->SaveTo(file, 1, 256u << 20, false);
        // Every second launch with a thread that translates ahead.
        AheadThreads ahead{store, static_cast<int>(rounds % 2)};
        std::vector<std::thread> threads;
        for (int i = 0; i < 4; ++i) {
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
                        const CodePtr entry = space.GetOrEmit(IR::LocationDescriptor{DescriptorOf(f)});
                        const u32 now = written[f].load();
                        u32 value = 0;
                        for (u32 word = 0; word < 64 && value == 0; ++word) {
                            const u32 code = reinterpret_cast<const u32*>(entry)[word];
                            const u32 bits = (code >> 5) & 0xffff;
                            value = (code & 0xffe0'0000) == 0x5280'0000 && (bits & 0x8000) != 0 ? bits : 0;
                        }
                        bool fresh = false;
                        for (u32 version = me.seen[f]; version <= now && !fresh; ++version) {
                            fresh = ValueOf(version) == value;
                        }
                        if (!fresh) {
                            std::printf("WRONG: function %u holds value %04x, seen version %u, written %u\n", f, value, me.seen[f], now);
                            std::_Exit(1);
                        }
                        ++me.looked;
                        me.changed += now != 0;
                    }
                }
            });
        }
        // Two writers, each with its own functions: write, then invalidate.
        std::atomic<u64> count{0};
        for (u32 w = 0; w < 2; ++w) {
            threads.emplace_back([&, w] {
                std::mt19937 random(static_cast<u32>(1000 + w + rounds * 100));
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
                }
            });
        }
        std::this_thread::sleep_for(std::chrono::milliseconds{50});
        stop = true;
        for (auto& thread : threads) {
            thread.join();
        }
        writes += count;
        // All quiet: every cache, brought up to date, is right as a whole.
        Checker checker;
        for (auto& runner : runners) {
            runner->thread->space->InvalidateCacheRanges(runner->ranges);
            GetAll(*runner->thread, all);
            checker.Check(*runner->thread, all, "after the races");
            looked += runner->looked;
            changed += runner->changed;
        }
    }
    const TranslationStats b = GetTranslationStats();
    std::printf("races passed: %llu launches, %llu writes, %llu blocks looked at (%llu of changed code)\n"
                "    %llu translated, %llu copied, %llu loaded and checked, %llu publishes refused\n",
                static_cast<unsigned long long>(rounds), static_cast<unsigned long long>(writes),
                static_cast<unsigned long long>(looked), static_cast<unsigned long long>(changed),
                static_cast<unsigned long long>(b.blocks - a.blocks), static_cast<unsigned long long>(b.shared_copied - a.shared_copied),
                static_cast<unsigned long long>(b.saved_loaded - a.saved_loaded), static_cast<unsigned long long>(b.shared_stale - a.shared_stale));
    return 0;
}

#include "image_modes.h"

#endif  // JITLOAD_BASE

// ---- hole ----

// Each round is a program of its own, because what the threads wait for is made
// once in a program. Every thread has its translator ready and then translates
// one block, `mrc p15, 0, r0, c13, c0, 3; bx lr`, all at the same moment.
int Hole(unsigned threads, bool thumb) {
    constexpr int kRounds = 9;
    constexpr u32 kCode = 0x40000000;
    for (u32 page = kCode >> 12; page <= (kCode + threads * 16) >> 12; ++page) {
        g_pages[page] = 1;
    }
    for (u32 i = 0; i < threads; ++i) {
        const u32 arm[]{0xee1d0f70, 0xe12fff1e};
        const u16 half[]{0xee1d, 0x0f70, 0x4770, 0x4770};
        std::memcpy(g_arena + kCode + i * 16, thumb ? static_cast<const void*>(half) : arm, 8);
    }
    struct Numbers {
        double wall_ms;
        double ir_ms;
        double emit_ms;
    };
    std::vector<Numbers> all;
    for (int round = 0; round < kRounds; ++round) {
        int ends[2];
        if (::pipe(ends) != 0) {
            return 1;
        }
        const pid_t child = ::fork();
        if (child == 0) {
            const auto store = std::make_shared<A32::SharedCode>();
            std::vector<std::unique_ptr<Thread>> translators;
            for (unsigned i = 0; i < threads; ++i) {
                translators.push_back(std::make_unique<Thread>(store));
            }
            std::barrier start{static_cast<std::ptrdiff_t>(threads) + 1};
            std::vector<std::thread> running;
            // From when the first of them begins to when the last is done.
            std::vector<Clock::time_point> begun(threads), done(threads);
            for (unsigned i = 0; i < threads; ++i) {
                running.emplace_back([&, i] {
                    start.arrive_and_wait();
                    begun[i] = Clock::now();
                    translators[i]->space->GetOrEmit(A32::LocationDescriptor{kCode + i * 16, A32::PSR{thumb ? 0x30u : 0x10u}, A32::FPSCR{}});
                    done[i] = Clock::now();
                });
            }
            start.arrive_and_wait();
            for (auto& thread : running) {
                thread.join();
            }
            const double wall_ms = Ns(*std::max_element(done.begin(), done.end()) - *std::min_element(begun.begin(), begun.end())) / 1e6;
            const Numbers numbers{wall_ms, static_cast<double>(GetTranslationStats().ir_ns) / 1e6, static_cast<double>(GetTranslationStats().emit_ns) / 1e6};
            (void)!::write(ends[1], &numbers, sizeof(numbers));
            ::_exit(0);
        }
        ::close(ends[1]);
        Numbers numbers{};
        const bool got = ::read(ends[0], &numbers, sizeof(numbers)) == sizeof(numbers);
        ::close(ends[0]);
        ::waitpid(child, nullptr, 0);
        if (!got) {
            std::printf("a round failed\n");
            return 1;
        }
        all.push_back(numbers);
    }
    std::sort(all.begin(), all.end(), [](const Numbers& a, const Numbers& b) { return a.ir_ms < b.ir_ms; });
    std::vector<double> clock;
    for (const Numbers& numbers : all) {
        clock.push_back(numbers.wall_ms);
    }
    std::sort(clock.begin(), clock.end());
    std::printf("%u threads, first block of each (%s), %d rounds: translate_ir_ms %.2f (middle %.2f, most %.2f), translate_emit_ms %.2f, on the clock %.2f ms (middle %.2f)\n",
                threads, thumb ? "Thumb" : "ARM", kRounds, all.front().ir_ms, all[kRounds / 2].ir_ms, all.back().ir_ms, all.front().emit_ms, clock.front(),
                clock[kRounds / 2]);
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    g_arena = static_cast<u8*>(mmap(nullptr, kArena + 0x10000, PROT_READ | PROT_WRITE,
                                    MAP_ANON | MAP_PRIVATE | MAP_NORESERVE, -1, 0));
    std::setvbuf(stdout, nullptr, _IOLBF, 0);
    const std::string mode = argc > 1 ? argv[1] : "";
#ifndef JITLOAD_BASE
    A32::SharedCode::Impl::image_maker = &kImageMaker;
    if (mode == "races" && argc == 4) {
        return Races(argv[2], std::atof(argv[3]));
    }
    if (mode == "image-races" && argc == 4) {
        return ImageRaces(argv[2], std::atof(argv[3]));
    }
#endif
#ifndef JITLOAD_BASE
    if ((mode == "ahead" && argc > 4) || (mode == "ahead-check" && argc > 5)) {
        u32 base = 0xa0000000;
        for (int i = mode == "ahead" ? 4 : 5; i < argc; ++i) {
            base = LoadLibrary(argv[i], base);
        }
        const std::vector<u64> trace = MakeTrace(std::strtoull(argv[3], nullptr, 10));
        return mode == "ahead" ? AheadBench(trace, std::atof(argv[2])) : AheadCheck(argv[2], trace, std::atof(argv[4]));
    }
#endif
    if (mode == "hole" && argc == 4) {
        return Hole(static_cast<unsigned>(std::atoi(argv[2])), std::string(argv[3]) == "thumb");
    }
    if ((mode == "bench" || mode == "check" || mode == "image" || mode == "image-check") && argc > 4) {
        u32 base = 0xa0000000;
        for (int i = 4; i < argc; ++i) {
            base = LoadLibrary(argv[i], base);
        }
        const std::vector<u64> trace = MakeTrace(std::strtoull(argv[3], nullptr, 10));
        std::printf("%zu blocks\n", trace.size());
#ifndef JITLOAD_BASE
        if (mode == "check") {
            return Check(argv[2], trace);
        }
        if (mode == "image") {
            return ImageBench(argv[2], trace, 30);
        }
        if (mode == "image-check") {
            return ImageCheck(argv[2], trace);
        }
#endif
        return Bench(argv[2], trace);
    }
    std::fprintf(stderr, "usage: see the top of jitload_bench.cpp\n");
    return 2;
}
