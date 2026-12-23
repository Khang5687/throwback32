// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// Guest calls inside guest calls (A32Machine::CallFunction and CallNested). A
// guest function whose body is this test checks its arguments, puts values in
// its registers and its stack frame, and calls further functions, from inside
// an svc and at a safe point. A call must see its arguments, come back with
// r0:r1, and leave every other register and every live stack word as it was
// (8669b7e: a call at a safe point used the outer run's registers and stack).
// A call after one that ended in an error is a call like any other (3bcd630).
#include "property.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "armbat/a32_machine.h"
#include "armbat/guest_arena.h"
#include "armbat/log.h"

namespace {

using armbat::A32Machine;

constexpr std::uint32_t kCode = 0x00100000;   // svc 1; bx lr
constexpr std::uint32_t kThumb = kCode + 0x10;  // the same in Thumb
constexpr std::uint32_t kUndefined = kCode + 0x20;
constexpr std::uint32_t kUnhandled = kCode + 0x30;  // svc 9: nobody serves it
constexpr std::uint32_t kLoad = kCode + 0x40;       // ldr r0, [r0]; bx lr
constexpr std::uint32_t kTrap = kCode + 0x50;
constexpr std::uint32_t kStackLow = 0x00200000;
constexpr std::uint32_t kStackTop = 0x00220000;
constexpr std::uint32_t kNowhere = 0x00800000;
constexpr std::uint32_t kThumbBit = 0x20;

class Caller {
public:
    explicit Caller(armbat::GuestArena& arena) : arena_(arena), machine_(arena) {
        machine_.SetReturnTrap(kTrap);
        machine_.SetSp(kStackTop);
        machine_.AddSvcHandler([this](std::uint32_t svc, A32Machine&) {
            if (svc == 1) {
                Body();
            }
            return svc == 1;
        });
        machine_.SetSafePointHandler([this](A32Machine&) { SafePoint(); });
    }

    std::string Run(prop::Random& random, bool rounding) {
        random_ = &random;
        rounding_ = rounding;
        broke_.clear();
        depth_ = 0;
        calls_ = 3 + static_cast<int>(random.Below(20));
        at_safe_point_ = false;
        while (machine_.TakePendingSignal() != 0) {
        }
        machine_.ClearError();
        machine_.SetSp(kStackTop - 8 * random.Below(64));
        fpscr_ = AnyRounding();
        A32Machine::GuestContext context = machine_.SaveContext();
        context.fpscr = fpscr_;
        machine_.RestoreContext(context);
        while (calls_ > 0 && broke_.empty()) {
            if (random.Chance(15)) {
                Fail();
            } else {
                CallOne();
            }
        }
        return broke_;
    }

private:
    void Broke(const std::string& what) {
        if (broke_.empty()) {
            broke_ = what + ", " + std::to_string(depth_) + " calls deep" + (at_safe_point_ ? " at a safe point" : "");
        }
    }
    std::uint32_t AnyRounding() { return rounding_ ? random_->Below(8) << 22 : 0; }  // FZ and RMode

    // A call that dies: the runtime reports it, and the next one is not touched.
    void Fail() {
        --calls_;
        static const std::vector<std::uint32_t> kBad = {kUndefined, kUnhandled, kLoad};
        machine_.CallFunction(random_->Pick(kBad), {kNowhere + 4 * random_->Below(64)});
        if (machine_.LastError().empty()) {
            Broke("a call that cannot work reported nothing");
        }
        machine_.ClearError();
    }

    // One call, the way the runtime makes it: nested when guest code is under it.
    void CallOne() {
        --calls_;
        const bool nested = machine_.Executing();
        if (nested != (depth_ > 0)) {
            Broke(nested ? "an idle machine says it runs" : "a machine inside a call says it is idle");
            return;
        }
        const std::uint32_t count = random_->Chance(50) ? random_->Below(5) : random_->Below(24);
        std::vector<std::uint32_t> args(count);
        for (std::uint32_t& arg : args) {
            arg = random_->Word();
        }
        const A32Machine::GuestContext before = machine_.SaveContext();
        const std::uint32_t sp = before.regs[13];
        std::vector<std::uint32_t> stack;
        if (nested && sp != kStackTop) {
            stack.resize((kStackTop - sp) / 4);
            std::memcpy(stack.data(), arena_.Ptr(sp), 4 * stack.size());
        }
        args_ = args;
        const std::uint32_t entry = random_->Chance(50) ? kThumb | 1 : kCode;
        ++depth_;
        const bool safe_point = at_safe_point_;
        at_safe_point_ = false;
        const std::uint32_t result = nested ? machine_.CallNested(entry, args) : machine_.CallFunction(entry, args);
        --depth_;
        at_safe_point_ = safe_point;
        if (!broke_.empty()) {
            return;
        }
        if (!machine_.LastError().empty()) {
            Broke("a call failed: " + machine_.LastError());
            return;
        }
        const A32Machine::GuestContext after = machine_.SaveContext();
        if (result != result_[0] || (nested && (after.regs[0] != result_[0] || after.regs[1] != result_[1]))) {
            Broke("a call did not return what its function returned");
        }
        if (after.fpscr != fpscr_) {
            Broke("a call set the rounding mode and it is " + std::to_string(after.fpscr >> 22) + " after it, not " +
                  std::to_string(fpscr_ >> 22));
        }
        if (!nested) {
            return;
        }
        for (int i = 2; i < 16; ++i) {
            if (after.regs[i] != before.regs[i]) {
                Broke("a nested call changed r" + std::to_string(i));
            }
        }
        if (after.cpsr != before.cpsr || after.ext != before.ext) {
            Broke("a nested call changed the flags or d0-d31");
        }
        if (!stack.empty() && std::memcmp(stack.data(), arena_.Ptr(sp), 4 * stack.size()) != 0) {
            Broke("a nested call with " + std::to_string(count) + " arguments wrote to the caller's stack");
        }
    }

    // The guest function: r0-r3 and its stack hold what the caller gave it.
    void Body() {
        if (!broke_.empty()) {
            machine_.Stop();
            return;
        }
        A32Machine::GuestContext context = machine_.SaveContext();
        const std::vector<std::uint32_t> args = args_;
        for (std::uint32_t i = 0; i < args.size(); ++i) {
            const std::uint32_t slot = context.regs[13] + 4 * (i - 4);
            const std::uint32_t got = i < 4 ? context.regs[i] : *reinterpret_cast<std::uint32_t*>(arena_.Ptr(slot));
            if (got != args[i]) {
                Broke("argument " + std::to_string(i) + " of " + std::to_string(args.size()) + " arrived as " +
                      std::to_string(got) + ", not " + std::to_string(args[i]));
                break;
            }
        }
        if (context.regs[13] % 8 != 0) {
            Broke("a function starts with a stack pointer that is not a multiple of 8");
        }
        if (context.fpscr != fpscr_) {
            Broke("a function starts with rounding mode " + std::to_string(context.fpscr >> 22) + ", its caller has " +
                  std::to_string(fpscr_ >> 22));
        }
        // Its own frame and registers. The stack pointer may be any multiple of 4.
        const A32Machine::GuestContext entered = context;
        const std::uint32_t words = random_->Below(40);
        for (int i = 0; i < 13; ++i) {
            context.regs[i] = random_->Word();
        }
        for (std::uint32_t& word : context.ext) {
            word = static_cast<std::uint32_t>(random_->Next());
        }
        context.regs[13] -= 4 * words;
        for (std::uint32_t i = 0; i < words; ++i) {
            *reinterpret_cast<std::uint32_t*>(arena_.Ptr(context.regs[13] + 4 * i)) = random_->Word();
        }
        machine_.RestoreContext(context);
        for (int i = 0; i < 3 && depth_ < 9 && calls_ > 0 && broke_.empty() && random_->Chance(60); ++i) {
            CallOne();
        }
        if (!broke_.empty()) {
            machine_.Stop();
            return;
        }
        if (random_->Chance(30)) {
            fpscr_ = AnyRounding();
        }
        context = entered;
        context.fpscr = fpscr_;
        // A safe point after this svc calls too, in front of the return.
        const bool safe_point = calls_ > 0 && depth_ < 9 && random_->Chance(30);
        result_[0] = random_->Word();
        result_[1] = random_->Word();
        context.regs[0] = result_[0];
        context.regs[1] = result_[1];
        machine_.RestoreContext(context);
        if (safe_point) {
            machine_.RequestSignal(1);
        }
    }

    // Between two instructions of the function: what the code has must stay.
    void SafePoint() {
        while (machine_.TakePendingSignal() != 0) {
        }
        if (!broke_.empty()) {
            return;
        }
        const std::uint32_t mine[2] = {result_[0], result_[1]};
        const A32Machine::GuestContext before = machine_.SaveContext();
        if (before.regs[0] != mine[0]) {
            return;  // the flag of another level: nothing was asked here
        }
        at_safe_point_ = true;
        CallOne();
        at_safe_point_ = false;
        A32Machine::GuestContext after = machine_.SaveContext();
        after.regs[0] = before.regs[0];
        after.regs[1] = before.regs[1];
        machine_.RestoreContext(after);
        result_[0] = mine[0];
        result_[1] = mine[1];
        if (!broke_.empty()) {
            machine_.Stop();
        }
    }

    armbat::GuestArena& arena_;
    A32Machine machine_;
    prop::Random* random_ = nullptr;
    bool rounding_ = false;
    std::string broke_;
    int depth_ = 0;
    int calls_ = 0;
    bool at_safe_point_ = false;
    std::vector<std::uint32_t> args_;
    std::uint32_t result_[2] = {};
    std::uint32_t fpscr_ = 0;
};

}  // namespace

int main() {
    armbat::LogSetLevels(armbat::LogLevel::Off, armbat::LogLevel::Off);
    armbat::GuestArena arena;
    if (!arena.Map(kCode, 0x1000) || !arena.Map(kStackLow, kStackTop - kStackLow)) {
        std::printf("FAIL: no guest memory\n");
        return 1;
    }
    const auto put = [&](std::uint32_t at, const std::vector<std::uint32_t>& words) {
        std::memcpy(arena.Ptr(at), words.data(), 4 * words.size());
    };
    put(kCode, {0xEF000001, 0xE12FFF1E});
    put(kThumb, {0x4770DF01});
    put(kUndefined, {0xE7F000F0, 0xE12FFF1E});
    put(kUnhandled, {0xEF000009, 0xE12FFF1E});
    put(kLoad, {0xE5900000, 0xE12FFF1E});
    put(kTrap, {0xEFFFFFFF});

    auto caller = std::make_unique<Caller>(arena);
    const auto check = [&](bool rounding) {
        return [&, rounding](prop::Random& random) {
            const std::string broke = caller->Run(random, rounding);
            if (!broke.empty()) {
                caller.reset();
                caller = std::make_unique<Caller>(arena);
            }
            return broke;
        };
    };
    prop::Check("a guest call leaves its caller's registers and stack alone", 3000, check(false));
    prop::Check("a nested call shares its caller's rounding mode", 500, check(true));
    return prop::Finish();
}
