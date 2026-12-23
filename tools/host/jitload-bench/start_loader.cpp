/* Throwback32 file, GPL-3.0-or-later; see LICENSE. See start_loader.h.
 *
 * The Jits are set up as that commit's A32Machine::Impl::AddJit did, and guest
 * memory is read as its callbacks did, without what they noted for the log.
 */

#include "start_loader.h"

#include <cstdlib>
#include <cstring>
#include <unordered_map>

#include <boost/icl/interval_set.hpp>

#include "dynarmic/backend/arm64/a32_address_space.h"
#include "dynarmic/backend/exception_handler.h"
#include "dynarmic/common/saved_code.h"
#include "dynarmic/common/shared_code.h"
#include "dynarmic/interface/A32/a32.h"
#include "dynarmic/interface/A32/coprocessor.h"
#include "dynarmic/interface/exclusive_monitor.h"
#include "dynarmic/interface/translation_stats.h"

using namespace Dynarmic;

namespace Dynarmic::Backend {
// As in jitload_bench.cpp: no code runs here.
struct ExceptionHandler::Impl final {};
ExceptionHandler::ExceptionHandler() = default;
ExceptionHandler::~ExceptionHandler() = default;
void ExceptionHandler::Register(oaknut::CodeBlock&, std::size_t) {}
bool ExceptionHandler::SupportsFastmem() const noexcept { return true; }
void ExceptionHandler::SetFastmemCallback(std::function<FakeCall(u64)>) {}
}  // namespace Dynarmic::Backend

namespace start_loader {
namespace {

std::uint8_t* g_arena;
const std::vector<std::atomic<std::uint8_t>>* g_pages;

struct Callbacks final : A32::UserCallbacks {
    u64 reads = 0;
    template<typename T>
    T Read(u32 addr) {
        ++reads;
        const u64 last = (u64{addr} + sizeof(T) - 1) >> 12;
        for (u64 page = addr >> 12; page <= last; ++page) {
            if (page >= g_pages->size() || (*g_pages)[page].load(std::memory_order_acquire) == 0) {
                return 0;
            }
        }
        T value;
        std::memcpy(&value, g_arena + addr, sizeof(T));
        return value;
    }
    std::optional<u32> MemoryReadCode(u32 a) override { return Read<u32>(a & ~3u); }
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

struct StartStore final : Store {
    std::shared_ptr<A32::SharedCode> code = std::make_shared<A32::SharedCode>();

    std::optional<Block> Saved(std::uint64_t descriptor) const override {
        const auto block = code->impl->saved.load()->Find(descriptor);
        if (!block) {
            return std::nullopt;
        }
        return Block{static_cast<u32>(block->end_descriptor), static_cast<u32>(block->code.size() * 4)};
    }
};

struct StartThread final : Thread {
    Callbacks callbacks;
    std::shared_ptr<A32::SharedCode> code;
    std::unique_ptr<Backend::Arm64::A32AddressSpace> space;

    explicit StartThread(std::shared_ptr<A32::SharedCode> shared) : code(std::move(shared)) {
        static ExclusiveMonitor monitor{512};
        A32::UserConfig conf{};
        conf.callbacks = &callbacks;
        conf.global_monitor = &monitor;
        conf.arch_version = A32::ArchVersion::v7;
        conf.enable_cycle_counting = true;
        conf.always_little_endian = true;
        conf.code_cache_size = 128 * 1024 * 1024;
        conf.check_halt_on_memory_access = true;
        conf.fastmem_pointer = reinterpret_cast<std::uintptr_t>(g_arena);
        conf.coprocessors[15] = std::make_shared<Cp15>();
        conf.shared_code = code;
        space = std::make_unique<Backend::Arm64::A32AddressSpace>(conf);
    }
    void GetAll(std::span<const std::uint64_t> trace, std::vector<std::byte*>& entries) override {
        for (std::size_t i = 0; i < trace.size(); ++i) {
            entries[i] = space->GetOrEmit(IR::LocationDescriptor{trace[i]});
        }
    }
    void Flush(std::uint32_t at, std::uint32_t size) override {
        code->impl->Invalidate(at, size);
        boost::icl::interval_set<u32> range;
        range.add(boost::icl::discrete_interval<u32>::closed(at, at + size - 1));
        space->InvalidateCacheRanges(range);
    }
};

}  // namespace

void SetGuest(std::uint8_t* arena, const std::vector<std::atomic<std::uint8_t>>& pages) {
    g_arena = arena;
    g_pages = &pages;
}

std::uint64_t Translated() { return GetTranslationStats().blocks; }

std::shared_ptr<Store> Open(const std::string& file) {
    auto store = std::make_shared<StartStore>();
    if (!store->code->SaveTo(file, 1, 256u << 20, false)) {
        std::abort();
    }
    return store;
}

std::unique_ptr<Thread> NewThread(const std::shared_ptr<Store>& store) {
    return std::make_unique<StartThread>(static_cast<StartStore&>(*store).code);
}

}  // namespace start_loader
