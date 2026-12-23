// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// Guest code that changes while it is used: what runs after a flush is the code
// that is there now, on every thread, in nested calls, in a cache that fills up
// and in the next launch. Small made-up guest functions run through the JIT and
// through a model of a few lines. On x86_64 a Jit keeps its blocks to itself;
// on an ARM machine they are also shared and saved (Dynarmic's arm64 backend),
// so the bugs of those only show there.
#include "property.h"

#include <signal.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <exception>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <numeric>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "armbat/a32_machine.h"
#include "armbat/guest_arena.h"
#include "armbat/log.h"
#include "dynarmic/interface/A32/a32.h"
#include "dynarmic/interface/A32/config.h"
#include "dynarmic/interface/A32/coprocessor.h"
#include "dynarmic/interface/A32/shared_code.h"
#include "dynarmic/interface/exclusive_monitor.h"
#include "dynarmic/interface/optimization_flags.h"

#if defined(__SANITIZE_THREAD__)
#define TB32_GUEST_STORE __attribute__((no_sanitize("thread")))
#else
#define TB32_GUEST_STORE
#endif

namespace {

namespace fs = std::filesystem;
using armbat::A32Machine;
using armbat::GuestArena;

fs::path g_folder;

// The x86-64 Jit's table for fast dispatch is 16 MB, cleared by every flush.
// Most cases do without it there, or they would do little else.
Dynarmic::OptimizationFlag SwitchedOff([[maybe_unused]] prop::Random& random) {
#if defined(__x86_64__)
    if (random.Chance(85)) {
        return Dynarmic::OptimizationFlag::FastDispatch;
    }
#endif
    return Dynarmic::no_optimizations;
}

// ---- Guest functions ----

constexpr std::uint32_t kSlots = 48;      // one function each
constexpr std::uint32_t kSlotWords = 32;
constexpr std::uint32_t kWords = kSlots * kSlotWords;
constexpr std::uint32_t kCode = 0x40000000;
constexpr std::uint32_t kTrap = 0x40010000;
constexpr std::uint32_t kStack = 0x50000000;
constexpr std::uint32_t kStackSize = 0x10000;
constexpr std::uint32_t kData = 0x20000000;
constexpr std::uint32_t kUser = 0x10;  // CPSR
constexpr std::uint32_t kThumb = 0x20;

std::uint32_t Data(std::uint32_t address) { return (address >> 2) * 0x01000193u + 5; }
std::uint32_t EntryOf(std::uint32_t slot) { return kCode + slot * kSlotWords * 4; }
// One state for a slot's life: a call to it is made for that state.
bool IsThumb(std::uint32_t slot) { return slot % 3 == 1; }

struct Op {
    enum Kind {
        kAdd,     // r0 += n
        kXor,     // r0 ^= n
        kShift,   // r0 += r0 << n
        kIfAdd,   // if r0 is odd, r0 += n, with a condition on the instruction
        kIfXor,   // if r0 is odd, r0 ^= n, with a branch
        kRound,   // r0 += 1.0f + 2^-30, which the FPSCR's rounding decides
        kTls,     // r0 += the thread's TLS register
        kLoad,    // r0 += the data word n
        kCall,    // r0 = function n of r0
        kSvc,     // what the run says (Action), once
        kTail,    // the last one: goes to function n and does not return
    } kind;
    std::uint32_t n;
};
using Function = std::vector<Op>;

// The function that `version` of `slot` is.
Function MakeFunction(std::uint32_t slot, std::uint32_t version) {
    prop::Random random(slot * 1000 + version);
    Function function;
    const std::uint32_t count = 1 + random.Below(6);
    const std::uint32_t later = kSlots - 1 - slot;  // calls go up, so they end
    for (std::uint32_t i = 0; i < count; ++i) {
        const std::uint32_t kind = random.Below(16);
        const std::uint32_t n = 1 + random.Below(255);
        if (kind < 5) {
            function.push_back({static_cast<Op::Kind>(kind), kind == Op::kShift ? 1 + n % 7 : n});
        } else if (kind == 5) {
            function.push_back({Op::kRound, 0});
        } else if (kind == 6) {
            function.push_back({Op::kTls, 0});
        } else if (kind == 7) {
            function.push_back({Op::kLoad, n % 32});
        } else if (kind == 8) {
            function.push_back({Op::kSvc, 0});
        } else if (kind < 13 && later != 0) {
            function.push_back({Op::kCall, slot + 1 + random.Below(std::min(later, 6u))});
        }
    }
    if (later > 3 && random.Chance(20)) {
        function.push_back({Op::kTail, slot + 3});  // the same state
    }
    return function;
}

class Assembler {
public:
    explicit Assembler(std::uint32_t slot) : slot_(slot), thumb_(IsThumb(slot)) {}

    std::array<std::uint32_t, kSlotWords> Take(const Function& function) {
        const bool tail = !function.empty() && function.back().kind == Op::kTail;
        const bool calls = std::any_of(function.begin(), function.end(), [](const Op& op) { return op.kind == Op::kCall; });
        if (calls) {
            thumb_ ? Half(0xb510) : Word(0xe92d4010);  // push {r4, lr}
        }
        for (const Op& op : function) {
            if (op.kind != Op::kTail) {
                thumb_ ? Thumb(op) : Arm(op);
            }
        }
        if (calls && tail) {
            thumb_ ? Wide(0xe8bd, 0x4010) : Word(0xe8bd4010);  // pop {r4, lr}
        } else if (calls) {
            thumb_ ? Half(0xbd10) : Word(0xe8bd8010);  // pop {r4, pc}
        }
        if (tail) {
            Branch(function.back().n);
        } else if (!calls) {
            thumb_ ? Half(0x4770) : Word(0xe12fff1e);  // bx lr
        }
        std::array<std::uint32_t, kSlotWords> words;
        half_.resize(kSlotWords * 2, 0xde00);  // udf
        for (std::uint32_t i = 0; i < kSlotWords; ++i) {
            words[i] = half_[2 * i] | std::uint32_t{half_[2 * i + 1]} << 16;
        }
        return words;
    }

private:
    void Half(std::uint32_t half) { half_.push_back(static_cast<std::uint16_t>(half)); }
    void Word(std::uint32_t word) {
        Half(word & 0xffff);
        Half(word >> 16);
    }
    void Wide(std::uint32_t first, std::uint32_t second) {
        Half(first);
        Half(second);
    }
    std::uint32_t Here() const { return EntryOf(slot_) + static_cast<std::uint32_t>(half_.size()) * 2; }

    void Arm(const Op& op) {
        switch (op.kind) {
        case Op::kAdd: Word(0xe2800000 | op.n); break;           // add r0, r0, #n
        case Op::kXor: Word(0xe2200000 | op.n); break;           // eor r0, r0, #n
        case Op::kShift: Word(0xe0800000 | op.n << 7); break;    // add r0, r0, r0, lsl #n
        case Op::kIfAdd:
            Word(0xe3100001);         // tst r0, #1
            Word(0x12800000 | op.n);  // addne r0, r0, #n
            break;
        case Op::kIfXor:
            Word(0xe3100001);         // tst r0, #1
            Word(0x0a000000);         // beq over the next
            Word(0xe2200000 | op.n);  // eor r0, r0, #n
            break;
        case Op::kRound:
            Word(0xee310a21);  // vadd.f32 s0, s2, s3
            Word(0xee101a10);  // vmov r1, s0
            Word(0xe0800001);  // add r0, r0, r1
            break;
        case Op::kTls:
            Word(0xee1d1f70);  // mrc p15, 0, r1, c13, c0, 3
            Word(0xe0800001);
            break;
        case Op::kLoad:
            Word(0xe3a01202);              // mov r1, #0x20000000
            Word(0xe5911000 | op.n * 4);   // ldr r1, [r1, #n * 4]
            Word(0xe0800001);
            break;
        case Op::kCall: {
            const std::uint32_t offset = (EntryOf(op.n) - Here() - 8) >> 2 & 0xffffff;
            Word((IsThumb(op.n) ? 0xfa000000 : 0xeb000000) | offset);  // blx or bl
            break;
        }
        case Op::kSvc: Word(0xef000001); break;
        case Op::kTail: break;
        }
    }

    void Thumb(const Op& op) {
        switch (op.kind) {
        case Op::kAdd: Half(0x3000 | op.n); break;  // adds r0, #n
        case Op::kXor:
            Half(0x2100 | op.n);  // movs r1, #n
            Half(0x4048);         // eors r0, r1
            break;
        case Op::kShift:
            Half(op.n << 6 | 1);  // lsls r1, r0, #n
            Half(0x1840);         // adds r0, r0, r1
            break;
        case Op::kIfAdd:
            Half(0x2101);         // movs r1, #1
            Half(0x4208);         // tst r0, r1
            Half(0xbf18);         // it ne
            Half(0x3000 | op.n);  // addne r0, #n
            break;
        case Op::kIfXor:
            Half(0x2101);
            Half(0x4208);
            Half(0xd001);         // beq over the next two
            Half(0x2100 | op.n);
            Half(0x4048);
            break;
        case Op::kRound:
            Wide(0xee31, 0x0a21);
            Wide(0xee10, 0x1a10);
            Half(0x1840);
            break;
        case Op::kTls:
            Wide(0xee1d, 0x1f70);
            Half(0x1840);
            break;
        case Op::kLoad:
            Half(0x2101);             // movs r1, #1
            Half(0x0749);             // lsls r1, r1, #29
            Half(0x6809 | op.n << 6);  // ldr r1, [r1, #n * 4]
            Half(0x1840);
            break;
        case Op::kCall: {
            const bool same = IsThumb(op.n);
            const std::uint32_t from = same ? Here() + 4 : (Here() + 4) & ~3u;
            const std::uint32_t offset = EntryOf(op.n) - from;
            Wide(0xf000 | (offset >> 12 & 0x3ff), (same ? 0xf800 : 0xe800) | (offset >> 1 & 0x7ff));  // bl or blx
            break;
        }
        case Op::kSvc: Half(0xdf01); break;
        case Op::kTail: break;
        }
    }

    void Branch(std::uint32_t target) {
        if (thumb_) {
            const std::uint32_t offset = EntryOf(target) - Here() - 4;
            Wide(0xf000 | (offset >> 12 & 0x3ff), 0xb800 | (offset >> 1 & 0x7ff));
        } else {
            Word(0xea000000 | ((EntryOf(target) - Here() - 8) >> 2 & 0xffffff));
        }
    }

    const std::uint32_t slot_;
    const bool thumb_;
    std::vector<std::uint16_t> half_;
};

// ---- What the guest's memory holds, and what it does ----

// What an svc of a run does, the first time it is in a function below `slot`.
struct Action {
    enum Kind { kNothing, kRewrite, kNested } kind = kNothing;
    std::uint32_t slot = 0;
    std::uint32_t version = 0;
};

struct Guest {
    std::array<Function, kSlots> functions;
    std::array<std::uint32_t, kWords> words;
    std::array<bool, kWords> dirty{};  // written and not flushed

    Guest() {
        for (std::uint32_t slot = 0; slot < kSlots; ++slot) {
            Write(slot, 0);
        }
        dirty.fill(false);
    }

    // The words of the slot that changed: first and one past the last.
    std::pair<std::uint32_t, std::uint32_t> Write(std::uint32_t slot, std::uint32_t version) {
        functions[slot] = MakeFunction(slot, version);
        const auto now = Assembler(slot).Take(functions[slot]);
        std::uint32_t first = kWords;
        std::uint32_t last = 0;
        for (std::uint32_t i = 0; i < kSlotWords; ++i) {
            const std::uint32_t at = slot * kSlotWords + i;
            if (words[at] != now[i]) {
                words[at] = now[i];
                dirty[at] = true;
                first = std::min(first, at);
                last = at + 1;
            }
        }
        return {first == kWords ? slot * kSlotWords : first, std::max(last, slot * kSlotWords + 1)};
    }
    void Flush(std::uint32_t first, std::uint32_t last) {
        std::fill(dirty.begin() + first, dirty.begin() + last, false);
    }
    bool Dirty(std::uint32_t slot) const {
        const auto at = dirty.begin() + slot * kSlotWords;
        return std::any_of(at, at + kSlotWords, [](bool d) { return d; });
    }
};

// Runs a function of the guest as the model does. No answer when it is too
// long, or comes to code that was written and not flushed: that may run as it
// was or as it is.
struct Model {
    Guest guest;
    Action action;
    std::uint32_t tls;
    bool rounds_up;
    bool nested = false;
    bool ok = true;
    std::uint32_t steps = 0;

    std::uint32_t Call(std::uint32_t slot, std::uint32_t r0) {
        for (;;) {
            if (!ok || guest.Dirty(slot) || ++steps > 1500) {
                ok = false;
                return 0;
            }
            const Function function = guest.functions[slot];
            std::uint32_t next = kSlots;
            for (const Op& op : function) {
                switch (op.kind) {
                case Op::kAdd: r0 += op.n; break;
                case Op::kXor: r0 ^= op.n; break;
                case Op::kShift: r0 += r0 << op.n; break;
                case Op::kIfAdd: r0 += (r0 & 1) != 0 ? op.n : 0; break;
                case Op::kIfXor: r0 ^= (r0 & 1) != 0 ? op.n : 0; break;
                case Op::kRound:
                    ok = ok && !nested;  // a nested call has float registers of its own
                    r0 += rounds_up ? 0x3f800001 : 0x3f800000;
                    break;
                case Op::kTls: r0 += tls; break;
                case Op::kLoad: r0 += Data(kData + op.n * 4); break;
                case Op::kCall: r0 = Call(op.n, r0); break;
                case Op::kSvc:
                    if (action.kind != Action::kNothing && action.slot > slot) {
                        const Action now = action;
                        action.kind = Action::kNothing;
                        if (now.kind == Action::kRewrite) {
                            guest.Write(now.slot, now.version);
                            guest.Flush(now.slot * kSlotWords, (now.slot + 1) * kSlotWords);
                        } else {
                            const bool outer = nested;
                            nested = true;
                            r0 = Call(now.slot, r0);
                            nested = outer;
                        }
                    }
                    break;
                case Op::kTail: next = op.n; break;
                }
            }
            if (next == kSlots) {
                return r0;
            }
            slot = next;
        }
    }
};

// ---- The worlds the same steps run in ----

constexpr std::uint32_t kThreads = 2;

// Making an x86-64 Jit takes 35 ms, and nothing is shared or saved there: few
// cases, and no launches. An arm64 one is quick.
#if defined(__aarch64__)
constexpr bool kSaves = true;
constexpr int Cases(int x86) { return 4 * x86; }
#else
constexpr bool kSaves = false;
constexpr int Cases(int x86) { return x86; }
#endif

struct Call {
    std::uint32_t thread;
    std::uint32_t slot;
    std::uint32_t r0;
    std::uint32_t mode;  // the FPSCR's rounding: 1 is up
    // The svc in function `from`; gives r0.
    std::function<std::uint32_t(std::uint32_t from, std::uint32_t r0)> svc;
};

std::uint32_t TlsOf(std::uint32_t thread) { return 0x10000 * (thread + 1) + 1; }

class World {
public:
    virtual ~World() = default;
    virtual std::uint32_t* Code() = 0;
    virtual void Flush(std::uint32_t thread, std::uint32_t address, std::uint32_t bytes) = 0;
    virtual std::uint32_t Run(const Call& call, std::string* error) = 0;
    virtual std::uint32_t Nested(std::uint32_t thread, std::uint32_t slot, std::uint32_t r0) = 0;
    virtual void Restart(std::uint32_t thread) = 0;  // the thread ends, another starts
    virtual void ClearCache(std::uint32_t thread) = 0;
    virtual void Launch() = 0;  // everything ends and starts again, but the guest's code
};

// As a game has it: A32Machine, with its shared and saved blocks. A process
// opens its saved translations once, so a launch is a process of its own.
class Machines final : public World {
public:
    explicit Machines(Dynarmic::OptimizationFlag off) : arena_(std::make_unique<GuestArena>()) {
        char mask[16];
        std::snprintf(mask, sizeof mask, "%x", static_cast<unsigned>(off));
        fs::create_directories(g_folder / "log" / "switches");
        std::ofstream(g_folder / "log" / "switches" / "debug.armbat.jitoff") << mask;
        armbat::LogStart((g_folder / "log").string());
        arena_->Map(kCode, 0x11000);
        arena_->Map(kStack, kStackSize * kThreads);
        arena_->Map(kData, 0x1000);
        for (std::uint32_t at = 0; at < 0x1000; at += 4) {
            const std::uint32_t word = Data(kData + at);
            std::memcpy(arena_->Ptr(kData + at), &word, 4);
        }
        const std::uint32_t trap = 0xefffffff;  // svc #0xffffff
        std::memcpy(arena_->Ptr(kTrap), &trap, 4);
        armbat::SaveTranslations((g_folder / "game").string(), "game");
        for (std::uint32_t thread = 0; thread < kThreads; ++thread) {
            Restart(thread);
        }
    }

    ~Machines() override { armbat::LogStop(); }
    Machines(const Machines&) = delete;
    Machines& operator=(const Machines&) = delete;

    std::uint32_t* Code() override { return reinterpret_cast<std::uint32_t*>(arena_->Ptr(kCode)); }
    void Flush(std::uint32_t thread, std::uint32_t address, std::uint32_t bytes) override {
        machines_[thread]->InvalidateCacheRange(address, bytes);
    }
    std::uint32_t Run(const Call& call, std::string* error) override {
        A32Machine& machine = *machines_[call.thread];
        call_ = &call;
        A32Machine::GuestContext context = machine.SaveContext();
        context.ext[2] = 0x3f800000;  // 1.0
        context.ext[3] = 0x30800000;  // 2^-30
        context.fpscr = call.mode << 22;
        machine.RestoreContext(context);
        const std::uint32_t result = machine.CallFunction(EntryOf(call.slot) | (IsThumb(call.slot) ? 1 : 0), {call.r0});
        if (!machine.LastError().empty()) {
            *error = machine.LastError();
            machine.ClearError();
        }
        return result;
    }
    std::uint32_t Nested(std::uint32_t thread, std::uint32_t slot, std::uint32_t r0) override {
        return machines_[thread]->CallNested(EntryOf(slot) | (IsThumb(slot) ? 1 : 0), {r0});
    }
    void Restart(std::uint32_t thread) override {
        machines_[thread].reset();
        A32Machine::Config config;
        config.exclusive_monitor = monitor_;
        config.processor_id = thread;
        machines_[thread] = std::make_unique<A32Machine>(*arena_, config);
        A32Machine& machine = *machines_[thread];
        machine.SetSp(kStack + kStackSize * (thread + 1));
        machine.SetReturnTrap(kTrap);
        machine.SetTlsBase(TlsOf(thread));
        machine.AddSvcHandler([this](std::uint32_t, A32Machine& at) {
            at.SetReg(0, call_->svc((at.Reg(15) - kCode - 2) / (kSlotWords * 4), at.Reg(0)));
            return true;
        });
    }
    void ClearCache(std::uint32_t thread) override { machines_[thread]->ClearCache(); }
    void Launch() override {}

private:
    std::unique_ptr<GuestArena> arena_;
    std::shared_ptr<Dynarmic::ExclusiveMonitor> monitor_ =
        std::make_shared<Dynarmic::ExclusiveMonitor>(A32Machine::Config::kProcessorLimit);
    std::array<std::unique_ptr<A32Machine>, kThreads> machines_;
    const Call* call_ = nullptr;
};

// Four GiB of nothing with the guest's code and stacks in it; the data page is
// left out, so a load from it faults and is served by the callback.
class Space {
public:
    Space() {
        void* const at = ::mmap(nullptr, 1ull << 32, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
        if (at == MAP_FAILED) {
            std::perror("mmap");
            std::exit(2);
        }
        base_ = static_cast<std::uint8_t*>(at);
        ::mprotect(base_ + kCode, 0x11000, PROT_READ | PROT_WRITE);
        ::mprotect(base_ + kStack, kStackSize * kThreads, PROT_READ | PROT_WRITE);
    }
    ~Space() { ::munmap(base_, 1ull << 32); }
    Space(const Space&) = delete;
    Space& operator=(const Space&) = delete;
    std::uint8_t* Base() const { return base_; }

private:
    std::uint8_t* base_ = nullptr;
};

class Tls final : public Dynarmic::A32::Coprocessor {
public:
    using Reg = Dynarmic::A32::CoprocReg;
    explicit Tls(std::uint32_t value) : value_(value) {}
    std::optional<Callback> CompileInternalOperation(bool, unsigned, Reg, Reg, Reg, unsigned) override { return std::nullopt; }
    CallbackOrAccessOneWord CompileSendOneWord(bool, unsigned, Reg, Reg, unsigned) override { return {}; }
    CallbackOrAccessTwoWords CompileSendTwoWords(bool, unsigned, Reg) override { return {}; }
    CallbackOrAccessOneWord CompileGetOneWord(bool, unsigned, Reg, Reg, unsigned) override { return &value_; }
    CallbackOrAccessTwoWords CompileGetTwoWords(bool, unsigned, Reg) override { return {}; }
    std::optional<Callback> CompileLoadWords(bool, bool, Reg, std::optional<std::uint8_t>) override { return std::nullopt; }
    std::optional<Callback> CompileStoreWords(bool, bool, Reg, std::optional<std::uint8_t>) override { return std::nullopt; }

private:
    std::uint32_t value_;
};

struct Thread final : Dynarmic::A32::UserCallbacks {
    Thread(std::uint8_t* memory, std::uint32_t number, std::size_t cache, const std::shared_ptr<Dynarmic::A32::SharedCode>& shared,
           Dynarmic::OptimizationFlag off = Dynarmic::no_optimizations)
        : memory(memory) {
        Dynarmic::A32::UserConfig config{};
        config.callbacks = this;
        config.arch_version = Dynarmic::A32::ArchVersion::v7;
        config.always_little_endian = true;
        config.code_cache_size = cache;
        config.check_halt_on_memory_access = true;
        config.enable_cycle_counting = false;
        config.fastmem_pointer = reinterpret_cast<std::uintptr_t>(memory);
        config.coprocessors[15] = std::make_shared<Tls>(TlsOf(number));
        config.shared_code = shared;
        config.optimizations = Dynarmic::all_safe_optimizations & ~off;
        jit = std::make_unique<Dynarmic::A32::Jit>(config);
    }

    static bool Mapped(std::uint32_t address, std::size_t size) {
        return (address >= kCode && address + size <= kCode + 0x11000) ||
               (address >= kStack && address + size <= kStack + kStackSize * kThreads);
    }
    void Fail(const std::string& what) {
        error = what;
        jit->HaltExecution(Dynarmic::HaltReason::UserDefined1);
    }
    template <typename T>
    T Read(std::uint32_t address) {
        T value{};
        if (Mapped(address, sizeof(T))) {
            std::memcpy(&value, memory + address, sizeof(T));
        } else if (address >= kData && address < kData + 0x1000 && sizeof(T) == 4) {
            value = static_cast<T>(Data(address));
        } else {
            Fail("read of " + std::to_string(address));
        }
        return value;
    }
    template <typename T>
    void Write(std::uint32_t address, T value) {
        if (Mapped(address, sizeof(T))) {
            std::memcpy(memory + address, &value, sizeof(T));
        } else {
            Fail("write to " + std::to_string(address));
        }
    }
    std::optional<std::uint32_t> MemoryReadCode(std::uint32_t address) override {
        const auto word = Mapped(address, 4) ? std::optional<std::uint32_t>{Read<std::uint32_t>(address)} : std::nullopt;
        CodeWasRead();
        return word;
    }
    const std::uint8_t* GuestCode(std::uint32_t start, std::size_t size) override {
        CodeWasRead();
        return Mapped(start, size) ? memory + start : nullptr;
    }
    void CodeWasRead() {
        if (reads_left != 0 && --reads_left == 0) {
            meanwhile();
        }
    }
    std::uint8_t MemoryRead8(std::uint32_t a) override { return Read<std::uint8_t>(a); }
    std::uint16_t MemoryRead16(std::uint32_t a) override { return Read<std::uint16_t>(a); }
    std::uint32_t MemoryRead32(std::uint32_t a) override { return Read<std::uint32_t>(a); }
    std::uint64_t MemoryRead64(std::uint32_t a) override { return Read<std::uint64_t>(a); }
    void MemoryWrite8(std::uint32_t a, std::uint8_t v) override { Write(a, v); }
    void MemoryWrite16(std::uint32_t a, std::uint16_t v) override { Write(a, v); }
    void MemoryWrite32(std::uint32_t a, std::uint32_t v) override { Write(a, v); }
    void MemoryWrite64(std::uint32_t a, std::uint64_t v) override { Write(a, v); }
    void InterpreterFallback(std::uint32_t, std::size_t) override { Fail("interpreter"); }
    void CallSVC(std::uint32_t number) override {
        if (number == 1) {
            jit->Regs()[0] = call->svc((jit->Regs()[15] - kCode - 2) / (kSlotWords * 4), jit->Regs()[0]);
        } else {
            jit->HaltExecution(Dynarmic::HaltReason::UserDefined1);
        }
    }
    void ExceptionRaised(std::uint32_t pc, Dynarmic::A32::Exception) override { Fail("exception at " + std::to_string(pc)); }
    void AddTicks(std::uint64_t) override {}
    std::uint64_t GetTicksRemaining() override { return 1u << 20; }

    std::uint8_t* memory;
    std::unique_ptr<Dynarmic::A32::Jit> jit;
    const Call* call = nullptr;
    std::string error;
    // What another thread does after so many looks at the guest's code.
    std::uint32_t reads_left = 0;
    std::function<void()> meanwhile;
};

// Jits with a cache that holds a part of the program only, so it fills up and
// starts over in the middle of a run.
class SmallCaches final : public World {
public:
    SmallCaches(std::uint32_t size, Dynarmic::OptimizationFlag off) : off_(off) {
#if defined(__aarch64__)
        // It starts over with less than 1 MiB left.
        static constexpr std::array<std::size_t, 4> kSizes{0x114000, 0x120000, 0x140000, 0x800000};
#else
        // 2 MiB of it are for constants.
        static constexpr std::array<std::size_t, 4> kSizes{0x480000, 0x500000, 0x600000, 0x1000000};
#endif
        cache_ = kSizes[size % kSizes.size()];
        const std::uint32_t trap = 0xefffffff;
        std::memcpy(space_.Base() + kTrap, &trap, 4);
        Launch();
    }

    std::uint32_t* Code() override { return reinterpret_cast<std::uint32_t*>(space_.Base() + kCode); }
    void Flush(std::uint32_t, std::uint32_t address, std::uint32_t bytes) override {
        for (auto& thread : threads_) {
            thread->jit->InvalidateCacheRange(address, bytes);
        }
    }
    std::uint32_t Run(const Call& call, std::string* error) override {
        Thread& thread = *threads_[call.thread];
        Dynarmic::A32::Jit& jit = *thread.jit;
        thread.call = &call;
        jit.Regs().fill(0);
        jit.Regs()[0] = call.r0;
        jit.Regs()[13] = kStack + kStackSize * (call.thread + 1);
        jit.Regs()[14] = kTrap;
        jit.Regs()[15] = EntryOf(call.slot);
        jit.SetCpsr(kUser | (IsThumb(call.slot) ? kThumb : 0));
        jit.SetFpscr(call.mode << 22);
        jit.ExtRegs()[2] = 0x3f800000;
        jit.ExtRegs()[3] = 0x30800000;
        while (!Dynarmic::Has(jit.Run(), Dynarmic::HaltReason::UserDefined1)) {
        }
        jit.ClearHalt(Dynarmic::HaltReason::UserDefined1);
        std::swap(*error, thread.error);
        return jit.Regs()[0];
    }
    std::uint32_t Nested(std::uint32_t, std::uint32_t, std::uint32_t r0) override { return r0; }
    void Restart(std::uint32_t thread) override {
        threads_[thread].reset();
        threads_[thread] = std::make_unique<Thread>(space_.Base(), thread, cache_, shared_, off_);
    }
    void ClearCache(std::uint32_t thread) override { threads_[thread]->jit->ClearCache(); }
    void Launch() override {
        for (auto& thread : threads_) {
            thread.reset();
        }
        shared_.reset();
        shared_ = std::make_shared<Dynarmic::A32::SharedCode>();
        shared_->SaveTo((g_folder / "small.tb32code").string(), 77, 8u << 20, false);
        for (std::uint32_t thread = 0; thread < kThreads; ++thread) {
            Restart(thread);
        }
    }

private:
    Space space_;
    const Dynarmic::OptimizationFlag off_;
    std::size_t cache_;
    std::shared_ptr<Dynarmic::A32::SharedCode> shared_;
    std::array<std::unique_ptr<Thread>, kThreads> threads_;
};

// ---- The steps ----

struct Step {
    enum Kind { kRun, kWrite, kFlush, kRestart, kClear, kLaunch } kind = kRun;
    std::uint32_t thread = 0;
    std::uint32_t slot = 0;
    std::uint32_t version = 0;  // kWrite
    std::uint32_t range = 0;    // kWrite: what is flushed with it
    std::uint32_t r0 = 0;       // kRun
    std::uint32_t mode = 0;
    Action action;
};

std::string Text(const std::vector<Step>& steps) {
    std::string text;
    for (const Step& s : steps) {
        const std::string who = " thread " + std::to_string(s.thread);
        const std::string slot = " f" + std::to_string(s.slot);
        switch (s.kind) {
        case Step::kRun:
            text += who + " runs" + slot + "(" + std::to_string(s.r0) + ") rounding " + std::to_string(s.mode);
            if (s.action.kind != Action::kNothing) {
                text += std::string(s.action.kind == Action::kRewrite ? ", svc writes f" : ", svc calls f") +
                        std::to_string(s.action.slot) + "." + std::to_string(s.action.version);
            }
            break;
        case Step::kWrite: text += who + " writes" + slot + "." + std::to_string(s.version) + " flush " + std::to_string(s.range); break;
        case Step::kFlush: text += who + " flushes all"; break;
        case Step::kRestart: text += who + " starts again"; break;
        case Step::kClear: text += who + " clears its cache"; break;
        case Step::kLaunch: text += " next launch"; break;
        }
        text += ";";
    }
    return text;
}

// Plays the steps in `world`, or, without one, only in the model.
class Play {
public:
    void Enter(World* world) {
        world_ = world;
        if (world != nullptr) {
            std::copy(guest_.words.begin(), guest_.words.end(), world->Code());
            guest_.dirty.fill(false);  // nothing is translated yet
        }
    }

    std::string Do(const Step& step) {
        switch (step.kind) {
        case Step::kRun: return Run(step);
        case Step::kWrite: {
            const auto [first, last] = Write(step.slot, step.version);
            const std::uint32_t slot = step.slot * kSlotWords;
            const std::uint32_t middle = (first + last) / 2;
            switch (step.range) {
            case 0: break;
            case 1: Flush(step.thread, first, last); break;
            case 2: Flush(step.thread, slot, slot + kSlotWords); break;
            case 3: Flush(step.thread, slot / 1024 * 1024, std::min(slot / 1024 * 1024 + 1024, kWords)); break;
            default:
                Flush(step.thread, middle, last);
                Flush(step.thread, first, middle);
                break;
            }
            return "";
        }
        case Step::kFlush: Flush(step.thread, 0, kWords); return "";
        case Step::kRestart:
            if (world_ != nullptr) {
                world_->Restart(step.thread);
            }
            return "";
        case Step::kClear:
            if (world_ != nullptr) {
                world_->ClearCache(step.thread);
            }
            return "";
        case Step::kLaunch:
            if (world_ != nullptr) {
                world_->Launch();
            }
            guest_.dirty.fill(false);
            return "";
        }
        return "";
    }

    static inline std::uint64_t ran = 0;

private:
    std::pair<std::uint32_t, std::uint32_t> Write(std::uint32_t slot, std::uint32_t version) {
        const auto changed = guest_.Write(slot, version);
        if (world_ != nullptr) {
            std::copy(guest_.words.begin() + changed.first, guest_.words.begin() + changed.second, world_->Code() + changed.first);
        }
        return changed;
    }
    void Flush(std::uint32_t thread, std::uint32_t first, std::uint32_t last) {
        if (first >= last) {
            return;
        }
        guest_.Flush(first, last);
        if (world_ != nullptr) {
            world_->Flush(thread, kCode + first * 4, (last - first) * 4);
        }
    }

    std::string Run(const Step& step) {
        Model model{guest_, step.action, TlsOf(step.thread), step.mode == 1};
        const std::uint32_t expected = model.Call(step.slot, step.r0);
        if (!model.ok) {
            return "";
        }
        if (world_ == nullptr) {
            guest_ = model.guest;
            return "";
        }
        ++ran;
        Action action = step.action;
        Call call{step.thread, step.slot, step.r0, step.mode, [&](std::uint32_t from, std::uint32_t r0) {
                      if (action.kind == Action::kNothing || action.slot <= from) {
                          return r0;
                      }
                      const Action now = action;
                      action.kind = Action::kNothing;
                      if (now.kind == Action::kNested) {
                          return world_->Nested(step.thread, now.slot, r0);
                      }
                      Write(now.slot, now.version);
                      Flush(step.thread, now.slot * kSlotWords, (now.slot + 1) * kSlotWords);
                      return r0;
                  }};
        std::string error;
        const std::uint32_t got = world_->Run(call, &error);
        if (!error.empty()) {
            return "f" + std::to_string(step.slot) + ": " + error;
        }
        return got == expected ? "" : "f" + std::to_string(step.slot) + "(" + std::to_string(step.r0) + ") is " +
                                          std::to_string(expected) + ", ran as " + std::to_string(got);
    }

    Guest guest_;
    World* world_ = nullptr;
};

std::vector<Step> SomeSteps(prop::Random& random, bool nested) {
    std::vector<Step> steps;
    const std::uint32_t count = 60 + random.Below(120);
    const std::uint32_t busy = random.Below(kSlots - 12);
    const std::uint32_t versions = 2 + random.Below(3);  // few, so code comes back as it was
    for (std::uint32_t i = 0; i < count; ++i) {
        Step step;
        step.thread = random.Below(kThreads);
        step.slot = random.Chance(80) ? busy + random.Below(12) : random.Below(kSlots);
        const std::uint32_t kind = random.Below(100);
        if (kind < 62) {
            step.r0 = random.Word();
            step.mode = random.Below(4);
            if (random.Chance(40)) {
                step.action.kind = nested && random.Chance(50) ? Action::kNested : Action::kRewrite;
                step.action.slot = std::min(step.slot + 1 + random.Below(12), kSlots - 1);
                step.action.version = random.Below(versions);
            }
        } else if (kind < 90) {
            step.kind = Step::kWrite;
            step.version = random.Below(versions);
            step.range = random.Chance(15) ? 0 : 1 + random.Below(4);
        } else if (kind < 93) {
            step.kind = Step::kFlush;
        } else if (kind < 96) {
            step.kind = Step::kClear;
        } else if (kind == 96) {
            step.kind = Step::kRestart;
        } else {
            step.kind = kSaves ? Step::kLaunch : Step::kFlush;
        }
        steps.push_back(step);
    }
    return steps;
}

// ---- A process of its own ----

// What `body` says, or how its process ended.
std::string InChild(const std::function<std::string()>& body) {
    static char* const shared =
        static_cast<char*>(::mmap(nullptr, 4096, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0));
    std::memset(shared, 0, 4096);
    std::fflush(stdout);
    std::fflush(stderr);
    const pid_t child = ::fork();
    if (child == 0) {
        const rlimit none{1, 1};  // at 0 a core_pattern that is a pipe still runs
        ::setrlimit(RLIMIT_CORE, &none);
        ::alarm(60);  // a run that never ends is a failure too
        const std::string text = body();
        std::strncpy(shared, text.c_str(), 4095);
        std::exit(0);  // the saved blocks are written when the process ends
    }
    int status = 0;
    if (child < 0 || ::waitpid(child, &status, 0) != child) {
        return "no process";
    }
    if (WIFSIGNALED(status)) {
        return "the process died of signal " + std::to_string(WTERMSIG(status));
    }
    if (shared[0] == '\0' && WEXITSTATUS(status) != 0) {
        return "the process ended with " + std::to_string(WEXITSTATUS(status));
    }
    return shared;
}

std::string PlayMachines(const std::vector<Step>& steps, Dynarmic::OptimizationFlag off) {
    std::error_code ignored;
    fs::remove_all(g_folder / "game", ignored);
    for (std::size_t first = 0; first <= steps.size();) {
        std::size_t end = first;
        while (end < steps.size() && steps[end].kind != Step::kLaunch) {
            ++end;
        }
        const std::string broke = InChild([&]() -> std::string {
            Play play;
            for (std::size_t i = 0; i < first; ++i) {
                play.Do(steps[i]);
            }
            Machines machines(off);
            play.Enter(&machines);
            for (std::size_t i = first; i < end; ++i) {
                if (std::string text = play.Do(steps[i]); !text.empty()) {
                    return text;
                }
            }
            return "";
        });
        if (!broke.empty()) {
            return broke;
        }
        first = end + 1;
    }
    return "";
}

std::string PlaySmall(const std::vector<Step>& steps, std::uint32_t size, Dynarmic::OptimizationFlag off) {
    std::error_code ignored;
    fs::remove(g_folder / "small.tb32code", ignored);
    return InChild([&]() -> std::string {
        Play play;
        SmallCaches small(size, off);
        play.Enter(&small);
        for (const Step& step : steps) {
            if (std::string text = play.Do(step); !text.empty()) {
                return text;
            }
        }
        return "";
    });
}

template <typename Run>
std::string Shortest(std::vector<Step> steps, Run&& run) {
    if (run(steps).empty()) {
        return "";
    }
    steps = prop::Shrink(steps, [&](const std::vector<Step>& some) { return !run(some).empty(); });
    return run(steps) + ":" + Text(steps);
}

std::string OneGame(prop::Random& random) {
    const Dynarmic::OptimizationFlag off = SwitchedOff(random);
    return Shortest(SomeSteps(random, true), [&](const std::vector<Step>& some) { return PlayMachines(some, off); });
}

std::string OneSmallCache(prop::Random& random) {
    const std::uint32_t size = random.Below(4);
    const Dynarmic::OptimizationFlag off = SwitchedOff(random);
    return Shortest(SomeSteps(random, false), [&](const std::vector<Step>& some) { return PlaySmall(some, size, off); });
}

// ---- A flush from another thread ----

TB32_GUEST_STORE void StoreWord(std::byte* at, std::uint32_t word) { *reinterpret_cast<volatile std::uint32_t*>(at) = word; }

// Two threads each write a number that only goes up into one half of
// "movw r0, #a; movt r0, #b" and flush it; a third one runs that in a loop: as a
// call, a nested call and a signal handler. A run that starts after a flush gives
// that flush's number or a later one, wherever the flush met the run before it:
// inside, in the middle of the last flush, or as it ended.
std::string OneRace(prop::Random& random) {
    GuestArena arena;
    arena.Map(kCode, 0x11000);
    arena.Map(kStack, kStackSize);
    // Short, so that a flush often meets a run's end; or 16 times as long, so
    // that several come in one run.
    const bool longer = random.Chance(60);
    const std::uint32_t loops = 1 + random.Below(60);
    const std::uint32_t code[] = {
        0xe3a01000 | loops | (longer ? 0xe00u : 0u),  // f: mov r1, #loops
        0xe3000000,          // 1:  movw r0, #a
        0xe3400000,          //     movt r0, #b
        0xe2511001,          //     subs r1, r1, #1
        0x1afffffb,          //     bne 1b
        0xe12fff1e,          //     bx lr
        0xef000002,          // svc 2: f as a nested call
        0xe12fff1e,
        0xef000003,          // svc 3: f as a signal handler
        0xe12fff1e,
        0xebfffff4,          // the handler: bl f
        0xef000004,          // svc 4: it is done
    };
    static constexpr std::array<std::uint32_t, 3> kEntries{0, 6 * 4, 8 * 4};
    static const char* const kWays[] = {"call", "nested call", "signal handler"};
    std::memcpy(arena.Ptr(kCode), code, sizeof code);
    const std::uint32_t trap = 0xefffffff;
    std::memcpy(arena.Ptr(kTrap), &trap, 4);

    constexpr std::uint32_t kFlushes = 2000;
    struct Half {
        std::atomic<std::uint32_t> written{0};
        std::atomic<std::uint32_t> flushed{0};
    };
    std::array<Half, 2> halves;
    std::atomic<std::uint32_t> calls{0};
    const auto write = [&](std::uint32_t number, prop::Random delays) {
        A32Machine::Config config;
        config.processor_id = 1 + number;
        A32Machine machine(arena, config);
        const std::uint32_t at = kCode + 4 + number * 4;
        for (std::uint32_t n = 1; n <= kFlushes; ++n) {
            halves[number].written.store(n);
            StoreWord(arena.Ptr(at), (number == 0 ? 0xe3000000 : 0xe3400000) | (n & 0xf000) << 4 | (n & 0xfff));
            machine.InvalidateCacheRange(at, 4);
            halves[number].flushed.store(n);
            // Mostly the next one comes while the reader still handles this one.
            if (n != kFlushes && delays.Chance(8)) {
                const std::uint32_t before = calls.load();
                while (calls.load() - before < 4) {
                    std::this_thread::yield();
                }
            } else {
                for (volatile std::uint32_t wait = delays.Below(1500); wait != 0; wait = wait - 1) {
                }
            }
        }
    };

    A32Machine machine(arena, A32Machine::Config{});
    // The case before this one left its last code here, and the Jits share it.
    machine.InvalidateCacheRange(kCode, sizeof code);
    const std::uint32_t sp = kStack + kStackSize;
    machine.SetSp(sp);
    machine.SetReturnTrap(kTrap);
    machine.AddSvcHandler([&](std::uint32_t svc, A32Machine& at) {
        if (svc == 2) {
            at.CallNested(kCode, {0});
        } else if (svc == 3) {
            A32Machine::GuestContext context;
            context.regs[13] = sp - 0x1000;
            context.regs[15] = kCode + 10 * 4;
            context.cpsr = kUser;
            at.RunGuestContext(context, sp - kStackSize, sp);
            at.SetReg(0, context.regs[0]);
        } else {
            at.EndGuestContext();
        }
        return true;
    });
    std::vector<std::thread> threads;
    for (std::uint32_t number = 0; number < 2; ++number) {
        threads.emplace_back(write, number, prop::Random(random.Next()));
    }
    std::string broke;
    for (bool last = false; !last;) {
        const std::array<std::uint32_t, 2> before{halves[0].flushed.load(), halves[1].flushed.load()};
        last = before[0] == kFlushes && before[1] == kFlushes;
        const std::uint32_t way = calls.load() % 3;
        const std::uint32_t got = machine.CallFunction(kCode + kEntries[way], {});
        for (std::uint32_t half = 0; half < 2 && broke.empty(); ++half) {
            const std::uint32_t number = half == 0 ? got & 0xffff : got >> 16;
            if (number < before[half] || number > halves[half].written.load()) {
                broke = std::string(kWays[way]) + " of " + std::to_string(longer ? 16 * loops : loops) + " loops: after flush " +
                        std::to_string(before[half]) + " the code of write " + std::to_string(number) + " ran";
            }
        }
        calls.fetch_add(1);
    }
    for (std::thread& thread : threads) {
        thread.join();
    }
    return broke;
}

// ---- A change while the code is looked at ----

// "add r0, r0, #n" a few times. Another thread changes one of them while the
// block is translated, or while a saved one is compared with the code. The run
// it falls into may take either; after a flush, or in the next launch, only the
// new one is right. A block must not be saved with the hash of code it is not of.
std::string OneChangeMeanwhile(prop::Random& random) {
    const Dynarmic::OptimizationFlag off = SwitchedOff(random);
    const Space space;
    const auto word = [&](std::uint32_t address) { return reinterpret_cast<std::uint32_t*>(space.Base() + address); };
    *word(kTrap) = 0xefffffff;
    std::vector<std::uint32_t> adds(1 + random.Below(12));
    for (std::uint32_t i = 0; i < adds.size(); ++i) {
        adds[i] = random.Below(256);
        *word(kCode + i * 4) = 0xe2800000 | adds[i];
    }
    *word(kCode + static_cast<std::uint32_t>(adds.size()) * 4) = 0xe12fff1e;
    const auto sum = [&] { return std::accumulate(adds.begin(), adds.end(), 0u); };

    const std::string file = (g_folder / "meanwhile.tb32code").string();
    std::error_code ignored;
    fs::remove(file, ignored);
    std::string steps = std::to_string(adds.size()) + " words";
    for (std::uint32_t launch = 0; launch < (kSaves ? 4u : 1u); ++launch) {
        steps += "; launch";
        const auto shared = std::make_shared<Dynarmic::A32::SharedCode>();
        shared->SaveTo(file, 78, 8u << 20, false);
        Thread thread(space.Base(), 0, 0x800000, shared, off);
        const auto run = [&] {
            thread.jit->Regs().fill(0);
            thread.jit->Regs()[14] = kTrap;
            thread.jit->Regs()[15] = kCode;
            thread.jit->SetCpsr(kUser);
            while (!Dynarmic::Has(thread.jit->Run(), Dynarmic::HaltReason::UserDefined1)) {
            }
            thread.jit->ClearHalt(Dynarmic::HaltReason::UserDefined1);
            return thread.jit->Regs()[0];
        };
        const std::uint32_t runs = 1 + random.Below(3);
        for (std::uint32_t i = 0; i < runs; ++i) {
            const std::uint32_t before = sum();
            const std::uint32_t at = random.Below(static_cast<std::uint32_t>(adds.size()));
            const std::uint32_t value = random.Below(256);
            const bool flushes = random.Chance(30);
            bool changed = false;
            thread.reads_left = random.Chance(70) ? 1 + random.Below(static_cast<std::uint32_t>(adds.size()) + 3) : 0;
            steps += ", run" + (thread.reads_left == 0 ? "" : " with word " + std::to_string(at) + " changed after look " +
                                                                  std::to_string(thread.reads_left) + (flushes ? " and flushed" : ""));
            thread.meanwhile = [&] {
                adds[at] = value;
                *word(kCode + at * 4) = 0xe2800000 | value;
                if (flushes) {
                    thread.jit->InvalidateCacheRange(kCode + at * 4, 4);
                }
                changed = true;
            };
            const std::uint32_t got = run();
            thread.reads_left = 0;
            if (got != before && got != sum()) {
                return "gave " + std::to_string(got) + ", not " + std::to_string(before) + " or " + std::to_string(sum()) + ": " + steps;
            }
            if (changed && !flushes) {
                if (random.Chance(50)) {
                    break;  // the game ends before it flushes
                }
                thread.jit->InvalidateCacheRange(kCode + at * 4, 4);
            }
            if (const std::uint32_t after = run(); after != sum()) {
                return "gave " + std::to_string(after) + ", not " + std::to_string(sum()) + ": " + steps;
            }
        }
    }
    return "";
}

// ---- Memory ----

std::uint64_t Faults() {
    rusage usage{};
    ::getrusage(RUSAGE_SELF, &usage);
    return static_cast<std::uint64_t>(usage.ru_minflt);
}

// A cache is paid for as it fills: making and ending a Jit touches the same
// few pages whatever its size is.
std::string OneCacheSize(prop::Random& random) {
    const Space space;
    const auto cost = [&](std::size_t megabytes) {
        std::uint64_t least = ~std::uint64_t{0};
        for (int i = 0; i < 3; ++i) {
            const std::uint64_t before = Faults();
            { const Thread thread(space.Base(), 0, megabytes << 20, nullptr); }
            least = std::min(least, Faults() - before);
        }
        return least;
    };
    const std::size_t small = 4 + random.Below(8);
    const std::size_t large = 32 + random.Below(97);
    cost(small);
    const std::uint64_t first = cost(small);
    const std::uint64_t second = cost(large);
    return second <= first + 128 ? "" : "a Jit with " + std::to_string(small) + " MB touches " + std::to_string(first) +
                                            " pages, one with " + std::to_string(large) + " MB " + std::to_string(second);
}

// The system has no memory for a Jit: the caller is told, and nothing is left
// half made.
std::string OneRefusal(prop::Random& random) {
    const std::size_t megabytes = 16 + random.Below(113);
    const std::size_t room = random.Below(static_cast<std::uint32_t>(megabytes));
    return InChild([&]() -> std::string {
        const Space space;
        const std::uint32_t trap = 0xefffffff;
        std::memcpy(space.Base() + kTrap, &trap, 4);
        std::size_t pages = 0;
        if (std::FILE* const file = std::fopen("/proc/self/statm", "r")) {
            if (std::fscanf(file, "%zu", &pages) != 1) {
                pages = 0;
            }
            std::fclose(file);
        }
        rlimit limit{};
        ::getrlimit(RLIMIT_AS, &limit);
        const rlimit before = limit;
        limit.rlim_cur = pages * static_cast<std::size_t>(::sysconf(_SC_PAGESIZE)) + (room << 20);
        ::setrlimit(RLIMIT_AS, &limit);
        bool told = false;
        try {
            const Thread thread(space.Base(), 0, megabytes << 20, nullptr);
        } catch (const std::exception&) {
            told = true;
        }
        ::setrlimit(RLIMIT_AS, &before);
        if (!told) {
            return "a Jit of " + std::to_string(megabytes) + " MB was made with " + std::to_string(room) + " MB of memory left";
        }
        Thread thread(space.Base(), 0, megabytes << 20, nullptr);
        thread.jit->Regs()[15] = kTrap;
        thread.jit->SetCpsr(kUser);
        thread.jit->Run();
        return thread.error;
    });
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: %s <cache folder>\n", argv[0]);
        return 2;
    }
    g_folder = fs::path(argv[1]) / "prop-jitcache-flush";
    std::error_code ignored;
    fs::remove_all(g_folder, ignored);
    fs::create_directories(g_folder);

    prop::Check("changed code runs as it is now, in a game", Cases(6), OneGame);
    prop::Check("changed code runs as it is now, in a small cache", Cases(6), OneSmallCache);
    prop::Check("code that changes while it is translated", Cases(4), OneChangeMeanwhile);
    prop::Check("a flush from another thread is not lost", 3, OneRace);
#if !defined(__SANITIZE_ADDRESS__) && !defined(__SANITIZE_THREAD__)
    // A sanitizer takes memory and address space of its own.
    prop::Check("a Jit costs the same whatever its cache is", 2, OneCacheSize);
    prop::Check("a refused Jit is told", 3, OneRefusal);
#endif

    fs::remove_all(g_folder, ignored);
    return prop::Finish();
}
