// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// tb32-a32-blocktest: random guest programs of many linked blocks, run by the
// same JIT with its arm64 code-quality switches (patches/dynarmic/0071 to 0077)
// on and off. The run with all of them off is the reference: it takes the emit
// paths the patches leave alone. Each program also runs with exactly one switch
// off, so a failure names the patch behind it.
//
// Before those come fixed cases (TestKnown) whose right results are written down
// from the ARM rules: a mistake that every run makes shows only there.
//
//   tb32-a32-blocktest [--seeds <first> <count>] [--expect <file>]
//                      [--record <file>] [--image <file>] [--show <seed>]
//   tb32-a32-blocktest --code-images <folder> [<programs>]
//
// --seeds   which programs to run (default 0 4096). A seed is one program.
// --expect  also compares the reference runs with results recorded on another
//           backend. A difference there is not from patches 0071 to 0077; it is
//           counted and printed but does not fail the test.
// --record  writes such a file (tests/difftest/a32_blocktest.x64 is from the
//           x64 backend).
// --image   writes the guest programs for codedump --programs and runs nothing.
// --show    prints the words of one program and every run's result.
// --code-images runs programs from a code image (dynarmic SharedCode::UpdateImage)
//           made of an earlier run's saved blocks, in <folder>: alone, on four
//           threads, while their code changes, and after it changed between two
//           runs. A machine that keeps nothing is the reference.
//
// Exit status: 0 when every run of every program agrees and the fixed cases and
// the halt checks work, 1 when not. It needs no guest files and no root, and runs on arm64
// Linux and Android; on x86-64 the switches do nothing, so there it only checks
// the test itself and makes the record.

#include <sys/mman.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "dynarmic/interface/A32/a32.h"
#include "dynarmic/interface/A32/config.h"
#include "dynarmic/interface/A32/coprocessor.h"
#include "dynarmic/interface/A32/shared_code.h"
#include "dynarmic/interface/exclusive_monitor.h"
#include "dynarmic/interface/translation_stats.h"

namespace {

using std::uint16_t;
using std::uint32_t;
using std::uint64_t;
using std::uint8_t;

constexpr uint32_t kCodeAddr = 0x00100000;
constexpr uint32_t kSlotSize = 0x1000;
constexpr uint32_t kSlots = 16;
constexpr uint32_t kDataAddr = 0x00200000;
constexpr uint32_t kDataSize = 0x2000;
constexpr uint32_t kGuardAddr = kDataAddr + kDataSize;  // not mapped, but for TestKnown
constexpr uint32_t kGuardSize = 0x1000;
constexpr uint32_t kEndSvc = 0xFFFFFF;
constexpr uint32_t kSvcHalts = 0x100;

uint64_t SplitMix(uint64_t& state) {
    uint64_t z = (state += 0x9E3779B97F4A7C15ull);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}

uint64_t Hash(const void* data, std::size_t length, uint64_t hash = 0xCBF29CE484222325ull) {
    const auto* bytes = static_cast<const uint8_t*>(data);
    for (std::size_t i = 0; i < length; ++i) {
        hash = (hash ^ bytes[i]) * 0x100000001B3ull;
    }
    return hash;
}

// --- The guest programs -------------------------------------------------------

struct Program {
    uint64_t seed = 0;
    bool strict_neon = false;  // Unsafe_IgnoreStandardFPCRValue off
    bool portable = false;     // the result does not depend on the backend
    std::vector<uint32_t> code;
    std::array<uint32_t, 16> regs{};
    std::array<uint32_t, 64> ext{};
    uint32_t cpsr = 0;
    uint32_t fpscr = 0;
};

class Generator {
public:
    Generator(uint64_t seed, uint32_t at) : state_(seed * 0x5851F42D4C957F2Dull + 1), at_(at) {
        p_.seed = seed;
        p_.portable = seed % 2 == 0;
        p_.strict_neon = seed % 4 < 2;
    }

    Program Make() {
        std::array<uint32_t, 14> order;
        for (uint32_t i = 0; i < 14; ++i) {
            order[i] = i;
        }
        for (uint32_t i = 13; i > 0; --i) {
            std::swap(order[i], order[Below(i + 1)]);
        }
        base_ = order[0];
        counter_ = order[1] == 13 ? order[2] : order[1];
        for (uint32_t r = 0; r < 13; ++r) {
            if (r != base_ && r != counter_) {
                free_.push_back(r);
            }
        }

        for (auto& r : p_.regs) {
            r = Value();
        }
        for (auto& e : p_.ext) {
            e = Below(4) == 0 ? static_cast<uint32_t>(Next()) : FloatBits();
        }
        p_.regs[base_] = kDataAddr + kDataSize / 2;
        p_.regs[counter_] = 2 + Below(4);
        p_.regs[15] = at_;
        p_.cpsr = (static_cast<uint32_t>(Next()) & 0xF80F0000u) | 0x10u;
        p_.fpscr = Fpscr();

        // Outer body, one loop in it, calls to the leaves behind it.
        Units(2 + Below(6), true);
        if (p_.seed % 32 == 7) {
            // One block with more host code than the short branches reach.
            for (uint32_t i = 0; i < 600; ++i) {
                Put({0xE5100000u, (Chance(50) ? 0x00800000u : 0), (base_ << 16), (Free() << 12), Offset(0x800)});
            }
        }
        const std::size_t loop = Here();
        Units(3 + Below(12), true);
        Put(0xE2500001u | (counter_ << 16) | (counter_ << 12));  // subs counter, #1
        flags_live_ = true;
        Units(Below(4), false);  // a called leaf would set the flags
        flags_live_ = false;
        Branch(0x1, loop);  // bne loop
        Units(2 + Below(6), true);
        Put(0xEF000000u | kEndSvc);
        Put(0xEAFFFFFEu);

        for (auto& leaf : leaves_) {
            Leaf(leaf);
        }
        return std::move(p_);
    }

private:
    struct LeafInfo {
        bool thumb;
        std::vector<std::size_t> calls;  // the words of the BL / BLX
    };

    uint64_t Next() { return SplitMix(state_); }
    uint32_t Below(uint32_t n) { return static_cast<uint32_t>((Next() >> 32) * n >> 32); }
    bool Chance(uint32_t percent) { return Below(100) < percent; }
    std::size_t Here() const { return p_.code.size(); }
    void Put(uint32_t word) { p_.code.push_back(word); }
    // A braced list is evaluated from left to right, the operands of `|` are not:
    // a seed must give the same program with every compiler, so an expression
    // with more than one random part is a list.
    static uint32_t Or(std::initializer_list<uint32_t> parts) {
        uint32_t word = 0;
        for (const uint32_t part : parts) {
            word |= part;
        }
        return word;
    }
    void Put(std::initializer_list<uint32_t> parts) { Put(Or(parts)); }
    void PutHalf(std::initializer_list<uint32_t> parts) { half_.push_back(static_cast<uint16_t>(Or(parts))); }

    uint32_t FloatBits() {
        static constexpr uint32_t kSpecial[] = {
            0x00000000, 0x80000000, 0x3F800000, 0xBF800000, 0x7F800000, 0xFF800000, 0x7FC00000, 0x7F800001,
            0xFFC12345, 0x00000001, 0x807FFFFF, 0x00800000, 0x7F7FFFFF, 0x4B000000, 0x4F000000, 0xCF000000,
            0x3FF00000, 0x7FF00000, 0x7FF80000, 0x7FF00001, 0x00100000, 0x000FFFFF, 0x41E00000, 0xC1E00000,
        };
        if (Chance(35)) {
            return kSpecial[Below(std::size(kSpecial))];
        }
        return Or({static_cast<uint32_t>(Next()) & 0x807FFFFFu, (110 + Below(35)) << 23});
    }
    uint32_t Value() {
        switch (Below(4)) {
        case 0: return Below(64);
        case 1: return 0u - Below(64);
        case 2: return 0x7FFFFFF0u + Below(32);
        default: return static_cast<uint32_t>(Next());
        }
    }
    uint32_t Fpscr() {
        static constexpr uint32_t kModes[] = {0, 0, 0x03000000, 0x01000000, 0x02000000, 0x00400000, 0x00800000, 0x00C00000, 0x03C00000};
        return Or({kModes[Below(std::size(kModes))], static_cast<uint32_t>(Next()) & 0xF0000000u});
    }

    uint32_t Cond() { return (Chance(75) ? 14u : Below(14)) << 28; }
    uint32_t Free() { return !in_leaf_ && Chance(5) ? 14u : free_[Below(static_cast<uint32_t>(free_.size()))]; }
    uint32_t Any() { return Chance(10) ? base_ : Chance(8) ? counter_ : Free(); }
    // Aligned to 4 most of the time, never outside the data.
    uint32_t Offset(uint32_t limit) { return Chance(90) ? Below(limit / 4) * 4 : Below(limit); }

    void Mov32(uint32_t rd, uint32_t value) {
        Put(0xE3000000u | (rd << 12) | (value & 0xFFF) | ((value >> 12 & 0xF) << 16));
        Put(0xE3400000u | (rd << 12) | (value >> 16 & 0xFFF) | ((value >> 28) << 16));
    }
    static uint32_t BranchWord(uint32_t cond, std::size_t from, std::size_t to) {
        return (cond << 28) | 0x0A000000u | (static_cast<uint32_t>(static_cast<int>(to) - static_cast<int>(from) - 2) & 0xFFFFFF);
    }
    void Branch(uint32_t cond, std::size_t to) { Put(BranchWord(cond, Here(), to)); }

    void Units(uint32_t count, bool calls) {
        for (uint32_t i = 0; i < count; ++i) {
            const uint32_t kind = Below(100);
            if (kind < 10 && depth_ == 0) {
                // A forward branch over a few units.
                const std::size_t branch = Here();
                const uint32_t cond = Below(14);
                Put(0);
                ++depth_;
                Units(1 + Below(4), calls);
                --depth_;
                p_.code[branch] = BranchWord(cond, branch, Here());
            } else if (kind < 16 && calls) {
                Call();
            } else if (kind < 18) {
                // An indirect branch to the next word.
                const uint32_t rd = Free();
                Mov32(rd, at_ + static_cast<uint32_t>(Here() + 3) * 4);
                Put(0xE12FFF10u | rd);
            } else if (kind < 20) {
                Put({0xEF000000u, Free(), (Chance(30) ? kSvcHalts : 0)});
            } else if (kind < 44) {
                Integer();
            } else if (kind < 60) {
                Memory();
            } else if (kind < 76) {
                Vfp();
            } else if (kind < 95) {
                Neon();
            } else if (kind < 97) {
                Fpscr(Free());
            } else if (kind < 99) {
                Exclusive();
            } else if (!p_.portable && Chance(40)) {
                WildAccess();
            }
        }
    }

    void Call() {
        const uint32_t which = Below(3);
        while (leaves_.size() <= which) {
            leaves_.push_back({Chance(40), {}});
        }
        leaves_[which].calls.push_back(Here());
        Put(0);
    }

    void Leaf(LeafInfo& leaf) {
        for (const std::size_t call : leaf.calls) {
            const uint32_t offset = static_cast<uint32_t>(Here() - call - 2) & 0xFFFFFF;
            p_.code[call] = (leaf.thumb ? 0xFA000000u : 0xEB000000u) | offset;
        }
        if (leaf.calls.empty()) {
            return;
        }
        in_leaf_ = true;
        if (leaf.thumb) {
            Thumb();
        } else {
            Units(1 + Below(6), false);
            if (Chance(15)) {
                Put(0x012FFF1Eu | (Below(14) << 28));  // bx<c> lr
                Units(1 + Below(3), false);
            }
            Put(Chance(80) ? 0xE12FFF1Eu : 0xE1A0F00Eu);  // bx lr / mov pc, lr
        }
        in_leaf_ = false;
    }

    // --- Integer ---

    uint32_t Operand2() {
        const uint32_t rm = Any();
        switch (Below(4)) {
        case 0: return Or({0x02000000u, Chance(70) ? 0 : Below(16) << 8, Below(256)});
        case 1: return rm;
        case 2: return Or({Below(32) << 7, Below(4) << 5, rm});
        default: return Or({Free() << 8, Below(4) << 5, 0x10u, rm});
        }
    }

    void Integer() {
        const uint32_t cond = Cond();
        const uint32_t rd = Free(), rn = Any(), rm = Any();
        const uint32_t kind = Below(100);
        const uint32_t s = !flags_live_ && Chance(45) ? 0x00100000u : 0;
        if (kind < 65) {
            const uint32_t op = Below(16);
            if (op >= 8 && op < 12) {
                if (!flags_live_) {
                    Put(cond | (op << 21) | 0x00100000u | (rn << 16) | Operand2());
                }
            } else {
                Put(cond | (op << 21) | s | (op == 13 || op == 15 ? 0 : rn << 16) | (rd << 12) | Operand2());
            }
        } else if (kind < 75) {
            const uint32_t rs = Free(), hi = Free();
            switch (Below(hi == rd ? 2 : 5)) {
            case 0: Put(cond | s | 0x00000090u | (rd << 16) | (rs << 8) | rm); break;                    // mul
            case 1: Put(cond | s | 0x00200090u | (rd << 16) | (rn << 12) | (rs << 8) | rm); break;       // mla
            case 2: Put(cond | s | 0x00800090u | (hi << 16) | (rd << 12) | (rs << 8) | rm); break;       // umull
            case 3: Put(cond | s | 0x00E00090u | (hi << 16) | (rd << 12) | (rs << 8) | rm); break;       // smlal
            default: Put(cond | 0x00400090u | (hi << 16) | (rd << 12) | (rs << 8) | rm); break;          // umaal
            }
        } else if (kind < 92) {
            const uint32_t lsb = Below(32), rs = Free();
            const uint32_t d = cond | (rd << 12);
            switch (Below(16)) {
            case 0: Put(d | 0x06AF0070u | (Below(4) << 10) | rm); break;                       // sxtb
            case 1: Put(d | 0x06FF0070u | (Below(4) << 10) | rm); break;                       // uxth
            case 2: Put(d | 0x06E00070u | (rn << 16) | (Below(4) << 10) | rm); break;          // uxtab
            case 3: Put(d | 0x06BF0F30u | rm); break;                                          // rev
            case 4: Put(d | 0x016F0F10u | rm); break;                                          // clz
            case 5: Put(d | 0x07E00050u | (Below(32 - lsb) << 16) | (lsb << 7) | rm); break;   // ubfx
            case 6: Put(d | 0x07A00050u | (Below(32 - lsb) << 16) | (lsb << 7) | rm); break;   // sbfx
            case 7: Put(d | 0x07C00010u | ((lsb + Below(32 - lsb)) << 16) | (lsb << 7) | rm); break;  // bfi
            case 8: Put(d | 0x06500F10u | (rn << 16) | (Below(4) << 5) | rm); break;           // uadd16 and family
            case 9: Put(d | 0x06100F90u | (rn << 16) | rm); break;                             // sadd8
            case 10: Put(d | 0x06800FB0u | (rn << 16) | rm); break;                            // sel
            case 11: Put(d | 0x01000050u | (rn << 16) | rm); break;                            // qadd
            case 12: Put(d | 0x06E00010u | (Below(32) << 16) | (lsb << 7) | rm); break;        // usat
            case 13: Put(cond | 0x01600080u | (rd << 16) | (rs << 8) | (Below(4) << 5) | rm); break;  // smulxy
            case 14: Put(cond | 0x07500010u | (rd << 16) | (rn << 12) | (rs << 8) | rm); break;       // smmla
            default: Put(d | 0x06800010u | (rn << 16) | (lsb << 7) | rm); break;               // pkhbt
            }
        } else if (kind < 96 || flags_live_) {
            Put(cond | 0x010F0000u | (rd << 12));  // mrs rd, apsr
        } else {
            static constexpr uint32_t kMasks[] = {0x80000, 0x40000, 0xC0000};
            Put(cond | 0x0120F000u | kMasks[Below(3)] | rm);  // msr apsr_x, rm
        }
    }

    // --- Memory ---

    void Memory() {
        const uint32_t cond = Cond();
        const uint32_t rd = Free();
        const uint32_t load = Chance(55) ? 0x00100000u : 0;
        const uint32_t up = Chance(70) ? 0x00800000u : 0;
        const uint32_t base = base_ << 16;
        switch (Below(9)) {
        case 0:
        case 1: Put(cond | 0x05000000u | load | up | base | (rd << 12) | Offset(0x800)); break;
        case 2: Put(cond | 0x05400000u | load | up | base | (rd << 12) | Below(0x800)); break;
        case 3: {
            static constexpr uint32_t kOps[] = {0xB0, 0xD0, 0xF0};
            const uint32_t op = load ? kOps[Below(3)] : 0xB0;
            const uint32_t imm = Offset(0x100);
            Put(cond | 0x01400000u | load | up | base | (rd << 12) | ((imm >> 4) << 8) | op | (imm & 0xF));
            break;
        }
        case 4: {  // ldrd / strd
            const uint32_t even = Below(6) * 2;
            if (Taken(even) || Taken(even + 1)) {
                break;
            }
            const uint32_t imm = Below(0x40) * 4;
            Put(cond | 0x01400000u | up | base | (even << 12) | ((imm >> 4) << 8) | (load ? 0xD0 : 0xF0) | (imm & 0xF));
            break;
        }
        case 5:
        case 6: {  // scaled index
            const uint32_t index = Free();
            if (index == rd && !load) {
                break;
            }
            const uint32_t shift = Below(4);
            Put(0xE2000000u | (Any() << 16) | (index << 12) | 0xFF);
            Put(cond | 0x07000000u | (Chance(30) ? 0x00400000u : 0) | load | up | base | (rd << 12) | (shift << 7) | index);
            break;
        }
        case 7: {  // write-back, and the base back where it was
            const uint32_t imm = 4 + Below(8) * 4;
            Put(0xE4000000u | (Chance(50) ? 0x01200000u : 0) | load | 0x00800000u | base | (rd << 12) | imm);
            Put(0xE2400000u | base | (base_ << 12) | imm);
            break;
        }
        default: {  // ldm / stm
            uint32_t list = 0;
            for (uint32_t i = 2 + Below(6); i > 0; --i) {
                list |= 1u << Free();
            }
            Put(cond | (Chance(50) ? 0x09000000u : 0x08800000u) | load | base | list);
            break;
        }
        }
    }

    bool Taken(uint32_t reg) const { return reg == base_ || reg == counter_; }

    // Most likely unmapped: the run ends with a memory abort there.
    void WildAccess() {
        const uint32_t rn = Free(), rd = Free();
        switch (Below(4)) {
        case 0: Put(0xE5900000u | (rn << 16) | (rd << 12) | Offset(0x100)); break;
        case 1: Put(0xE5800000u | (rn << 16) | (rd << 12) | Offset(0x100)); break;
        case 2: Put({0xED900B00u, (rn << 16), (Below(16) << 12), Below(64)}); break;
        default: Put(0xF4200A8Fu | (rn << 16) | (Below(15) << 12)); break;
        }
    }

    void Exclusive() {
        const uint32_t address = Free(), status = Free(), value = Free();
        if (address == status || value == status || value == address) {
            return;
        }
        Put(0xE2800000u | (base_ << 16) | (address << 12) | (Below(64) * 4));
        if (Chance(35)) {
            // swp / swpb: its block ends in a link to itself for a lost reservation.
            Put({Cond(), 0x01000090u, Chance(40) ? 0x00400000u : 0, address << 16, status << 12, value});
            return;
        }
        Put(0xE1900F9Fu | (address << 16) | (value << 12));                    // ldrex
        Put(0xE2800001u | (value << 16) | (value << 12));                      // add
        Put(0xE1800F90u | (address << 16) | (status << 12) | value);           // strex
        if (Chance(40)) {
            Put(0xF57FF05Fu);  // dmb
        }
    }

    // --- Floating point ---

    void Fpscr(uint32_t rd) {
        if (Chance(50)) {
            Put(0xEEF10A10u | (rd << 12));  // vmrs rd, fpscr
            if (p_.portable) {
                Put(0xE3C0009Fu | (rd << 16) | (rd << 12));
            }
        } else {
            Mov32(rd, Fpscr());
            Put(0xEEE10A10u | (rd << 12));  // vmsr fpscr, rd
        }
    }

    // A VFP register's bits in the instruction, for the fields at 12, 16 and 0.
    static uint32_t Vd(uint32_t n, bool dbl) { return dbl ? (n & 15) << 12 | (n >> 4) << 22 : (n >> 1) << 12 | (n & 1) << 22; }
    static uint32_t Vn(uint32_t n, bool dbl) { return dbl ? (n & 15) << 16 | (n >> 4) << 7 : (n >> 1) << 16 | (n & 1) << 7; }
    static uint32_t Vm(uint32_t n, bool dbl) { return dbl ? (n & 15) | (n >> 4) << 5 : (n >> 1) | (n & 1) << 5; }
    // Few registers, so that S, D and Q views of the same one meet often.
    // And often around d8 and d16: the arm64 JIT may keep s0 to s15 in host
    // registers one by one, q4 to q7 in memory, and q8 up as they are.
    uint32_t F(bool dbl) {
        const uint32_t kind = Below(100);
        if (kind < 45) {
            return Below(dbl ? 6 : 12);
        }
        if (kind < 57) {
            return dbl ? 6 + Below(4) : 12 + Below(8);
        }
        return kind < 82 ? (dbl ? 13 + Below(6) : 26 + Below(6)) : Below(32);
    }

    // Core registers straight from vector ones into a long multiply, where every
    // bit above the word would count.
    void LongMultiplyOfVfp() {
        const uint32_t rn = Free(), rm = Free(), lo = Free(), hi = Free();
        if (lo == hi || rn == rm) {
            return;
        }
        if (Chance(60)) {
            Put({0xEE100A10u, (rn << 12), Vn(F(false), false)});  // vmov rn, s
        } else {
            Put({0xEC500B10u, (rm << 16), (rn << 12), Vm(F(true), true)});  // vmov rn, rm, d
        }
        if (Chance(30)) {
            Put({0xE1900F9Fu, (base_ << 16), (Free() << 12)});  // ldrex: a call, so values are spilled
        }
        static constexpr uint32_t kOps[] = {0xE0800090, 0xE0A00090, 0xE0C00090, 0xE0E00090, 0xE0400090};
        const uint32_t op = kOps[Below(std::size(kOps))];
        const bool swapped = Chance(50);
        Put(op | (hi << 16) | (lo << 12) | (swapped ? rn << 8 | rm : rm << 8 | rn));
    }

    void Vfp() {
        if (Chance(15)) {
            LongMultiplyOfVfp();
            return;
        }
        const uint32_t cond = Cond();
        const bool dbl = Chance(50);
        const uint32_t sz = dbl ? 0x100u : 0;
        const uint32_t d = Vd(F(dbl), dbl), n = Vn(F(dbl), dbl), m = Vm(F(dbl), dbl);
        const uint32_t kind = Below(100);
        if (kind < 40) {
            static constexpr uint32_t kOps[] = {0x0E300A00, 0x0E300A40, 0x0E200A00, 0x0E200A40, 0x0E800A00,
                                                0x0E000A00, 0x0E000A40, 0x0E100A00, 0x0E100A40};
            Put(cond | kOps[Below(std::size(kOps))] | sz | d | n | m);
        } else if (kind < 52) {
            static constexpr uint32_t kOps[] = {0x0EB10AC0, 0x0EB00AC0, 0x0EB10A40, 0x0EB00A40};
            Put(cond | kOps[Below(std::size(kOps))] | sz | d | m);
        } else if (kind < 64) {
            Put({cond, (Chance(70) ? 0x0EB40A40u | m : 0x0EB50A40u), (Chance(30) ? 0x80u : 0), sz, d});  // vcmp
            if (!flags_live_ && Chance(80)) {
                Put(0xEEF1FA10u);  // vmrs apsr_nzcv, fpscr
            }
        } else if (kind < 74) {
            const uint32_t s = F(false);
            switch (Below(3)) {
            case 0: Put(cond | 0x0EB70AC0u | sz | Vd(F(!dbl), !dbl) | m); break;                      // f32 <-> f64
            case 1: Put(cond | 0x0EB80A40u | (Chance(50) ? 0x80u : 0) | sz | d | Vm(s, false)); break;  // from integer
            default: Put({cond, (Chance(50) ? 0x0EBC0A40u : 0x0EBD0A40u), (Chance(70) ? 0x80u : 0), sz, Vd(s, false), m}); break;
            }
        } else if (kind < 86) {
            const uint32_t rt = Free(), rt2 = Free();
            const uint32_t to_core = Chance(50) ? 0x00100000u : 0;
            switch (Below(3)) {
            case 0: Put(cond | 0x0E000A10u | to_core | (rt << 12) | Vn(F(false), false)); break;
            case 1:
                if (rt != rt2 || !to_core) {
                    Put(cond | 0x0C400B10u | to_core | (rt2 << 16) | (rt << 12) | Vm(F(true), true));
                }
                break;
            default: Put({cond, 0x0E000B10u, to_core, (Below(2) << 21), (rt << 12), Vn(F(true), true)}); break;
            }
        } else if (kind < 96) {
            Put({cond, 0x0D000A00u, (Chance(55) ? 0x00100000u : 0), (Chance(70) ? 0x00800000u : 0), sz, (base_ << 16), d, Below(256)});
        } else {  // vldm / vstm
            const uint32_t count = 1 + Below(6);
            const uint32_t first = Chance(50) ? Below(12) : (dbl ? 11 : 20) + Below(6);
            Put(cond | 0x0C800A00u | (Chance(55) ? 0x00100000u : 0) | sz | (base_ << 16) | Vd(first, dbl) | (dbl ? count * 2 : count));
        }
    }

    void Neon() {
        const bool quad = Chance(65);
        const uint32_t q = quad ? 0x40u : 0;
        const auto reg = [&](bool even) { return even ? F(true) & ~1u : F(true); };
        const uint32_t d = Vd(reg(quad), true), n = Vn(reg(quad), true), m = Vm(reg(quad), true);
        const uint32_t size = Below(3);
        const uint32_t u = Chance(50) ? 0x01000000u : 0;
        const uint32_t kind = Below(100);
        if (kind < 30) {
            static constexpr uint32_t kOps[] = {
                0xF2000D00, 0xF2200D00, 0xF3000D10, 0xF2000D10, 0xF2200D10, 0xF2000F00, 0xF2200F00, 0xF2000E00,
                0xF3000E00, 0xF3200E00, 0xF3000E10, 0xF3200E10, 0xF3200D00, 0xF2000F10, 0xF2200F10,
            };
            Put(kOps[Below(std::size(kOps))] | q | d | n | m);
        } else if (kind < 33) {
            const uint32_t op = Chance(50) ? 0xF3000D00u : 0xF3000F00u;  // vpadd / vpmax
            Put({op, Vd(F(true), true), Vn(F(true), true), Vm(F(true), true)});
        } else if (kind < 45) {
            static constexpr uint32_t kOps[] = {0x800, 0x810, 0x300, 0x310, 0x600, 0x610, 0x700, 0x710, 0x900,
                                                0x000, 0x100, 0x010, 0x210, 0x400, 0x410, 0x500};
            Put(0xF2000000u | kOps[Below(std::size(kOps))] | u | (size << 20) | q | d | n | m);
        } else if (kind < 52) {
            Put(0xF2000110u | u | (Below(4) << 20) | q | d | n | m);  // vand, vorr, veor, vbsl, ...
        } else if (kind < 57) {
            static constexpr uint32_t kOps[] = {0x000, 0x200, 0x700, 0x800, 0xA00, 0xC00};
            Put({0xF2800000u, kOps[Below(std::size(kOps))], u, (size << 20), Vd(reg(true), true), Vn(F(true), true), Vm(F(true), true)});
        } else if (kind < 63) {  // float by scalar
            static constexpr uint32_t kOps[] = {0x940, 0x140, 0x540};
            Put({0xF2A00000u, kOps[Below(3)], (quad ? 0x01000000u : 0), d, n, Below(16), (Below(2) << 5)});
        } else if (kind < 78) {
            struct Misc {
                uint32_t op;
                uint32_t sizes;
            };
            static constexpr Misc kOps[] = {
                {0xF3B90700, 1}, {0xF3B90780, 1}, {0xF3B90500, 1}, {0xF3BB0500, 1}, {0xF3BB0580, 1}, {0xF3BB0400, 1},
                {0xF3BB0600, 1}, {0xF3BB0680, 1}, {0xF3BB0700, 1}, {0xF3BB0780, 1}, {0xF3B00000, 3}, {0xF3B00080, 2},
                {0xF3B00480, 3}, {0xF3B00500, 1}, {0xF3B00580, 1}, {0xF3B10300, 3}, {0xF3B20000, 1}, {0xF3B20080, 3},
                {0xF3B20100, 2}, {0xF3B20180, 2},
            };
            const Misc& misc = kOps[Below(std::size(kOps))];
            Put(misc.op | (Below(misc.sizes) << 18) | q | d | m);
        } else if (kind < 81) {
            static constexpr uint32_t kOps[] = {0xF3B20200, 0xF3B20280, 0xF3B202C0, 0xF3B20240};
            Put({kOps[Below(4)], (size << 18), Vd(F(true), true), Vm(reg(true), true)});
        } else if (kind < 86) {
            static constexpr uint32_t kOps[] = {0xF2800010, 0xF2800110, 0xF3800010, 0xF2800510, 0xF2800710, 0xF3800710};
            Put({kOps[Below(std::size(kOps))], ((8 + Below(56)) << 16), q, d, m});
        } else if (kind < 88) {
            Put(0xF2B00000u | (Below(quad ? 16 : 8) << 8) | q | d | n | m);  // vext
        } else if (kind < 90) {
            Put({0xF3B40C00u, (Below(2) << 19), q, d, Vm(F(true), true)});  // vdup.32 from a lane
        } else if (kind < 91) {
            Put(0xEE800B10u | (quad ? 0x00200000u : 0) | (Free() << 12) | (d & 0xF000u) << 4 | (d & 0x00400000u) >> 15);  // vdup from core
        } else if (kind < 92) {
            Put({0xF2800010u, (Below(16) << 8), Below(16), (Below(8) << 16), u, q, d});  // vmov / vorr / vbic immediate
        } else if (kind < 94) {  // vtbl / vtbx
            const uint32_t length = 1 + Below(4);
            const uint32_t first = std::min(F(true), 32 - length);
            Put({0xF3B00800u, ((length - 1) << 8), (Below(2) << 6), d, Vn(first, true), Vm(F(true), true)});
        } else {
            NeonMemory(size);
        }
    }

    void NeonMemory(uint32_t size) {
        const uint32_t load = Chance(55) ? 0x00200000u : 0;
        const uint32_t address = Free();
        Put(0xE2800000u | (base_ << 16) | (address << 12) | (Below(16) * 8));
        const uint32_t d = Chance(50) ? Below(12) : 12 + Below(6);
        if (Chance(70)) {
            static constexpr uint32_t kTypes[] = {0x7, 0xA, 0x6, 0x2, 0x8};  // vld1 of 1 to 4, vld2
            Put({0xF400000Fu, load, (address << 16), Vd(d, true), (kTypes[Below(5)] << 8), ((Chance(80) ? 2 : size) << 6)});
        } else {
            Put(0xF480080Fu | load | (address << 16) | Vd(d, true) | (Below(2) << 7));  // vld1.32 of a lane
        }
        if (Chance(50)) {
            // Again with the address moved on by the access.
            Put(0xF400070Du | load | (address << 16) | Vd(d + 4, true) | (2 << 6));
        }
    }

    // --- Thumb ---

    std::vector<uint16_t> half_;

    void ThumbOp() {
        for (;;) {
            const uint32_t op = Below(0x4400);
            const uint32_t rd = op >= 0x2000 && op < 0x4000 ? op >> 8 & 7 : op & 7;
            if (Taken(rd)) {
                continue;
            }
            half_.push_back(static_cast<uint16_t>(op));
            return;
        }
    }

    void Thumb() {
        half_.clear();
        for (uint32_t i = 3 + Below(10); i > 0; --i) {
            const uint32_t kind = Below(100);
            if (kind < 45) {
                ThumbOp();
            } else if (kind < 60) {
                const uint32_t count = 1 + Below(4);
                const uint32_t mask = ((Below(16) << 1 | 1) << (4 - count)) & 0xF;
                half_.push_back(static_cast<uint16_t>(0xBF00 | Below(14) << 4 | mask));
                for (uint32_t j = 0; j < count; ++j) {
                    ThumbOp();
                }
            } else if (kind < 70) {
                if (Chance(60)) {
                    PutHalf({0xD000u, Below(14) << 8});
                } else {
                    PutHalf({0xB100u, Below(2) << 11, Below(8)});
                }
                ThumbOp();  // skipped when the branch is taken
            } else if (kind < 82) {
                static constexpr uint32_t kOps[] = {0xEB00, 0xEBA0, 0xEA00, 0xEA40, 0xEA80, 0xEBC0, 0xEA20};
                PutHalf({kOps[Below(std::size(kOps))], Below(2) << 4, Free()});
                PutHalf({Below(8) << 12, Free() << 8, Below(4) << 6, Below(4) << 4, Free()});
            } else {  // ldr.w / str.w rt, [base, #imm]
                half_.push_back(static_cast<uint16_t>((Chance(50) ? 0xF8D0 : 0xF8C0) | base_));
                PutHalf({Free() << 12, Offset(0x800)});
            }
        }
        half_.push_back(0x4770);  // bx lr
        if (half_.size() % 2 != 0) {
            half_.push_back(0xBF00);
        }
        for (std::size_t i = 0; i < half_.size(); i += 2) {
            Put(half_[i] | static_cast<uint32_t>(half_[i + 1]) << 16);
        }
    }

    Program p_;
    uint64_t state_;
    uint32_t at_;
    uint32_t base_ = 0;
    uint32_t counter_ = 0;
    std::vector<uint32_t> free_;
    std::vector<LeafInfo> leaves_;
    uint32_t depth_ = 0;
    bool in_leaf_ = false;
    bool flags_live_ = false;
};

// --- The machine --------------------------------------------------------------

struct Result {
    uint32_t status = 0;  // 0: reached the end
    uint32_t where = 0;
    std::array<uint32_t, 16> regs{};
    uint32_t cpsr = 0;
    uint32_t fpscr = 0;
    std::array<uint32_t, 64> ext{};
    uint64_t memory = 0;
    uint64_t calls = 0;  // everything the supervisor calls saw

    bool operator==(const Result&) const = default;
};

enum Status : uint32_t { kEnd = 0, kAbort = 1, kException = 2, kFallback = 3 };

class Env final : public Dynarmic::A32::UserCallbacks {
public:
    explicit Env(uint8_t* base) : base_(base) {}

    Dynarmic::A32::Jit* jit = nullptr;
    Result result;
    bool done = false;
    uint64_t budget = 0;
    uint64_t ticks_left = 0;
    bool guard_open = false;  // the page after the data is mapped as well
    uint32_t code_addr = kCodeAddr;
    uint32_t code_slots = kSlots;
    uint32_t data_addr = kDataAddr;

    const uint8_t* GuestCode(uint32_t a, std::size_t n) override {
        return a >= code_addr && a + n <= code_addr + code_slots * kSlotSize ? base_ + a : nullptr;
    }
    std::optional<uint32_t> MemoryReadCode(uint32_t a) override {
        if (a < code_addr || a >= code_addr + code_slots * kSlotSize) {
            return std::nullopt;
        }
        uint32_t value;
        std::memcpy(&value, base_ + a, 4);
        return value;
    }
    uint8_t MemoryRead8(uint32_t a) override { return Read<uint8_t>(a); }
    uint16_t MemoryRead16(uint32_t a) override { return Read<uint16_t>(a); }
    uint32_t MemoryRead32(uint32_t a) override { return Read<uint32_t>(a); }
    uint64_t MemoryRead64(uint32_t a) override { return Read<uint64_t>(a); }
    void MemoryWrite8(uint32_t a, uint8_t v) override { Write(a, v); }
    void MemoryWrite16(uint32_t a, uint16_t v) override { Write(a, v); }
    void MemoryWrite32(uint32_t a, uint32_t v) override { Write(a, v); }
    void MemoryWrite64(uint32_t a, uint64_t v) override { Write(a, v); }
    bool MemoryWriteExclusive8(uint32_t a, uint8_t v, uint8_t) override { return Write(a, v); }
    bool MemoryWriteExclusive16(uint32_t a, uint16_t v, uint16_t) override { return Write(a, v); }
    bool MemoryWriteExclusive32(uint32_t a, uint32_t v, uint32_t) override { return Write(a, v); }
    bool MemoryWriteExclusive64(uint32_t a, uint64_t v, uint64_t) override { return Write(a, v); }

    void InterpreterFallback(uint32_t pc, std::size_t) override { Stop(kFallback, pc); }
    void ExceptionRaised(uint32_t pc, Dynarmic::A32::Exception e) override {
        Stop(kException | static_cast<uint32_t>(e) << 8, pc);
    }

    // As an Android API call: it reads and writes the guest's registers.
    void CallSVC(uint32_t swi) override {
        if (swi == kEndSvc) {
            Stop(kEnd, 0);
            return;
        }
        auto& regs = jit->Regs();
        auto& ext = jit->ExtRegs();
        result.calls = Hash(regs.data(), 15 * sizeof(uint32_t), result.calls);
        result.calls = Hash(ext.data(), sizeof(ext), result.calls);
        const uint32_t cpsr = jit->Cpsr();
        result.calls = Hash(&cpsr, sizeof(cpsr), result.calls);
        const uint32_t reg = swi & 0xF;
        regs[reg] = regs[reg] * 0x9E3779B1u + swi;
        ext[reg * 3 % 32] ^= 0x00400001u;
        if (swi & kSvcHalts) {
            jit->HaltExecution(Dynarmic::HaltReason::UserDefined2);
        }
    }

    void AddTicks(uint64_t ticks) override { ticks_left -= std::min(ticks, ticks_left); }
    uint64_t GetTicksRemaining() override { return ticks_left; }

private:
    bool Mapped(uint32_t a, std::size_t n) const {
        return (a >= data_addr && a + n <= data_addr + kDataSize + (guard_open ? kGuardSize : 0)) || (a >= code_addr && a + n <= code_addr + code_slots * kSlotSize);
    }
    template<typename T>
    T Read(uint32_t a) {
        T value{};
        if (!Mapped(a, sizeof(T))) {
            Abort(a, sizeof(T));
        } else {
            std::memcpy(&value, base_ + a, sizeof(T));
        }
        return value;
    }
    template<typename T>
    bool Write(uint32_t a, T value) {
        if (!Mapped(a, sizeof(T)) || (a >= code_addr && a < code_addr + code_slots * kSlotSize)) {
            Abort(a, sizeof(T));
            return false;
        }
        std::memcpy(base_ + a, &value, sizeof(T));
        return true;
    }
    // As a kernel reports it: the first byte that is not there.
    void Abort(uint32_t a, std::size_t n) {
        for (std::size_t i = 1; i < n && Mapped(a, i); ++i) {
            if (!Mapped(a, i + 1)) {
                a += static_cast<uint32_t>(i);
                break;
            }
        }
        Stop(kAbort, a);
        jit->HaltExecution(Dynarmic::HaltReason::MemoryAbort);
    }
    void Stop(uint32_t status, uint32_t where) {
        if (!done) {
            done = true;
            result.status = status;
            result.where = where;
        }
        jit->HaltExecution(Dynarmic::HaltReason::UserDefined1);
    }

    uint8_t* base_;
};

struct Switch {
    const char* name;
    uint32_t bit;
};
// interface/optimization_flags.h, by the patch that adds each.
constexpr Switch kSwitches[] = {
    {"0071 HostFlags", 0x40},    {"0072 BlockExits", 0x80}, {"0073 PinRegisters", 0x100},    {"0074 PinVectors", 0x200},
    {"0075 VectorMemory", 0x400}, {"0076 FpcrRuns", 0x800},  {"0077 ShiftedOperands", 0x1000},
    {"0080 PinLowVectors", 0x2000}, {"0081 PinSingles", 0x4000},   {"0093 QuadMemory", 0x8000},
};
constexpr uint32_t kAllSwitches = 0xFFC0;

struct Variant {
    std::string name;
    uint32_t off = 0;
    bool fastmem = true;
    bool cycles = false;
    bool step = false;
};

// cp15's thread pointer, one word of a machine.
class ThreadPointer final : public Dynarmic::A32::Coprocessor {
public:
    uint32_t word = 0;

    using Reg = Dynarmic::A32::CoprocReg;
    std::optional<Callback> CompileInternalOperation(bool, unsigned, Reg, Reg, Reg, unsigned) override { return std::nullopt; }
    CallbackOrAccessOneWord CompileSendOneWord(bool, unsigned, Reg, Reg, unsigned) override { return &word; }
    CallbackOrAccessTwoWords CompileSendTwoWords(bool, unsigned, Reg) override { return {}; }
    CallbackOrAccessOneWord CompileGetOneWord(bool, unsigned, Reg, Reg, unsigned) override { return &word; }
    CallbackOrAccessTwoWords CompileGetTwoWords(bool, unsigned, Reg) override { return {}; }
    std::optional<Callback> CompileLoadWords(bool, bool, Reg, std::optional<uint8_t>) override { return std::nullopt; }
    std::optional<Callback> CompileStoreWords(bool, bool, Reg, std::optional<uint8_t>) override { return std::nullopt; }
};

struct Machine {
    Machine(uint8_t* base, const Variant& v, bool strict_neon, std::shared_ptr<Dynarmic::A32::SharedCode> shared = nullptr)
            : variant(v), env(base), monitor(1), cp15(std::make_shared<ThreadPointer>()) {
        Dynarmic::A32::UserConfig config{};
        config.shared_code = std::move(shared);
        config.coprocessors[15] = cp15;
        config.coprocessor_words[0] = &cp15->word;
        config.callbacks = &env;
        config.global_monitor = &monitor;
        config.arch_version = Dynarmic::A32::ArchVersion::v7;
        config.enable_cycle_counting = v.cycles;
        config.always_little_endian = true;
        config.code_cache_size = 16 * 1024 * 1024;
        config.check_halt_on_memory_access = true;
        if (v.fastmem) {
            config.fastmem_pointer = reinterpret_cast<std::uintptr_t>(base);
        }
        if (!strict_neon) {
            config.unsafe_optimizations = true;
            config.optimizations |= Dynarmic::OptimizationFlag::Unsafe_IgnoreStandardFPCRValue;
        }
        config.optimizations &= ~static_cast<Dynarmic::OptimizationFlag>(v.off);
        jit = std::make_unique<Dynarmic::A32::Jit>(config);
        env.jit = jit.get();
    }

    Variant variant;
    Env env;
    Dynarmic::ExclusiveMonitor monitor;
    std::shared_ptr<ThreadPointer> cp15;
    std::unique_ptr<Dynarmic::A32::Jit> jit;
};

void ResetData(uint8_t* data, uint64_t seed) {
    for (uint32_t off = 0; off < kDataSize; off += 4) {
        // Small numbers as floats, so that sums and products stay finite.
        const uint64_t word = SplitMix(seed);
        const uint32_t value = (static_cast<uint32_t>(word) & 0x807FFFFFu) | (110 + static_cast<uint32_t>(word >> 32) % 35) << 23;
        std::memcpy(data + off, &value, 4);
    }
}

Result RunProgram(uint8_t* base, Machine& machine, const Program& program) {
    using Dynarmic::HaltReason;
    auto& jit = *machine.jit;
    auto& env = machine.env;
    uint8_t* const data = base + env.data_addr;
    ResetData(data, program.seed);
    env.result = {};
    env.done = false;
    jit.Regs() = program.regs;
    if (env.data_addr != kDataAddr) {
        std::replace(jit.Regs().begin(), jit.Regs().end(), kDataAddr + kDataSize / 2, env.data_addr + kDataSize / 2);
    }
    jit.ExtRegs() = program.ext;
    jit.SetCpsr(program.cpsr);
    jit.SetFpscr(program.fpscr);
    jit.ClearExclusiveState();
    while (!env.done) {
        env.ticks_left = 40;
        if (machine.variant.step) {
            jit.Step();
        } else {
            jit.Run();
        }
    }
    jit.ClearHalt(HaltReason::UserDefined1);
    jit.ClearHalt(HaltReason::UserDefined2);
    jit.ClearHalt(HaltReason::MemoryAbort);
    Result result = env.result;
    result.regs = jit.Regs();
    result.cpsr = jit.Cpsr();
    result.fpscr = jit.Fpscr();
    result.ext = jit.ExtRegs();
    result.memory = Hash(data, kDataSize);
    return result;
}

void PrintDifference(const Result& want, const Result& got) {
    const auto line = [](const std::string& name, uint64_t a, uint64_t b) {
        if (a != b) {
            std::printf("    %-8s reference %llx, this run %llx\n", name.c_str(), static_cast<unsigned long long>(a), static_cast<unsigned long long>(b));
        }
    };
    line("status", want.status, got.status);
    line("where", want.where, got.where);
    for (std::size_t i = 0; i < 16; ++i) {
        line("r" + std::to_string(i), want.regs[i], got.regs[i]);
    }
    line("cpsr", want.cpsr, got.cpsr);
    line("fpscr", want.fpscr, got.fpscr);
    for (std::size_t i = 0; i < 64; ++i) {
        line("s" + std::to_string(i), want.ext[i], got.ext[i]);
    }
    line("memory", want.memory, got.memory);
    line("svc", want.calls, got.calls);
}

// What another backend must also get: all but the cumulative exception bits.
uint64_t PortableHash(Result result) {
    result.fpscr &= ~0x9Fu;
    uint64_t hash = Hash(&result.status, sizeof(result.status));
    hash = Hash(result.regs.data(), sizeof(result.regs), hash);
    hash = Hash(&result.cpsr, sizeof(result.cpsr), hash);
    hash = Hash(&result.fpscr, sizeof(result.fpscr), hash);
    hash = Hash(result.ext.data(), sizeof(result.ext), hash);
    hash = Hash(&result.memory, sizeof(result.memory), hash);
    return Hash(&result.calls, sizeof(result.calls), hash);
}

void PrintState(const Result& result) {
    std::printf("  strict: status %x cpsr %08x fpscr %08x memory %016llx calls %016llx\n", result.status, result.cpsr, result.fpscr,
                static_cast<unsigned long long>(result.memory), static_cast<unsigned long long>(result.calls));
    const auto row = [](const char* name, const auto& values) {
        for (std::size_t i = 0; i < values.size(); ++i) {
            std::printf("%s%s%-2zu %08x", i % 8 ? " " : "    ", name, i, values[i]);
            if (i % 8 == 7) {
                std::puts("");
            }
        }
    };
    row("r", result.regs);
    row("s", result.ext);
}

// --- Halting ------------------------------------------------------------------

// Endless guest loops: Run must return soon after another thread asks for it,
// with every kind of link the loop can close by.
int TestHalts(uint8_t* base, const std::vector<Variant>& variants) {
    struct Loop {
        const char* name;
        std::vector<uint32_t> code;
    };
    const uint32_t at = kCodeAddr;
    const Loop loops[] = {
        {"b to itself", {0xEAFFFFFE}},
        {"backward bne", {0xE3B00001, 0xE2800001, 0xE3500000, 0x1AFFFFFC, 0xEAFFFFFA}},
        {"forward branch, then back", {0xEA000000, 0xE1A00000, 0xE2800001, 0xEAFFFFFB}},
        {"call and return", {0xEB000000, 0xEAFFFFFD, 0xE2800001, 0xE12FFF1E}},
#ifndef __x86_64__  // the x64 backend never asks there
        {"bx to itself", {0xE3000000 | (at & 0xFFF) | (at >> 12 & 0xF) << 16, 0xE3400000 | (at >> 16 & 0xFFF), 0xE12FFF10}},
#endif
    };
    int failures = 0;
    for (const Variant& variant : variants) {
        if (variant.step || variant.cycles) {
            continue;
        }
        Machine machine(base, variant, false);
        for (const Loop& loop : loops) {
            std::memcpy(base + at, loop.code.data(), loop.code.size() * 4);
            machine.jit->InvalidateCacheRange(kCodeAddr, kSlotSize);
            machine.jit->Regs() = {};
            machine.jit->Regs()[15] = at;
            machine.jit->SetCpsr(0x10);
            std::atomic<bool> returned = false;
            std::thread other([&] {
                std::this_thread::sleep_for(std::chrono::milliseconds(3));
                machine.jit->HaltExecution(Dynarmic::HaltReason::UserDefined3);
                for (int i = 0; i < 3000 && !returned; ++i) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                }
                if (!returned) {
                    std::printf("FAIL halt: \"%s\" never stopped with %s\n", loop.name, variant.name.c_str());
                    std::fflush(stdout);
                    std::_Exit(1);  // the guest thread can not be stopped
                }
            });
            const auto reason = machine.jit->Run();
            returned = true;
            other.join();
            machine.jit->ClearHalt(Dynarmic::HaltReason::UserDefined3);
            if (!Dynarmic::Has(reason, Dynarmic::HaltReason::UserDefined3)) {
                std::printf("FAIL halt: \"%s\" stopped for another reason with %s\n", loop.name, variant.name.c_str());
                ++failures;
            }
        }
    }
    return failures;
}

// For the watchdog: what was running.
volatile uint64_t g_seed = 0;
const char* volatile g_case = nullptr;  // or a fixed case
const char* volatile g_variant = "";

void OnAlarm(int) {
    if (g_case) {
        std::printf("FAIL known: \"%s\" did not end in time with %s\n", g_case, g_variant);
    } else {
        std::printf("FAIL seed %llu: did not end in time with %s\n", static_cast<unsigned long long>(g_seed), g_variant);
    }
    std::fflush(stdout);
    std::_Exit(1);
}

// --- Known results ------------------------------------------------------------

struct Known {
    using Values = std::vector<std::pair<uint32_t, uint32_t>>;
    const char* name;
    std::vector<uint32_t> code;  // the end call comes after it
    bool thumb = false;          // half words, the first one low; `bx pc` goes back to ARM
    Values regs, ext, memory;    // before: number or address, value
    Values want_regs, want_ext, want_memory;
    // The access that reaches kGuardAddr aborts there with register `base` as it
    // was. Then the page is mapped and the instruction runs again. An S register
    // that is not in want_ext keeps its value, at the abort and at the end.
    std::optional<uint32_t> base{};
};

std::vector<Known> KnownCases() {
    constexpr uint32_t G = kGuardAddr;
    constexpr uint32_t kVmovR0S0 = 0xEE100A10;
    constexpr uint32_t kBxPc = 0x46C04778;  // bx pc; nop
    constexpr uint32_t kOne = 0x3F800000, kTiny = 0x33000000;  // 1.0f, 2^-25
    constexpr uint32_t kRoundUp = 0x00400000, kFlush = 0x01000000, kDefaultNan = 0x02000000;
    const uint32_t end = kCodeAddr + 4;  // of a program of one word
    // d14 to d17 as eight words, there and in memory, and d13 and d18 beside them.
    const Known::Values kLoaded{{28, 11}, {29, 12}, {30, 13}, {31, 14}, {32, 15}, {33, 16}, {34, 17}, {35, 18}};
    const Known::Values kSides{{26, 1}, {27, 2}, {36, 3}, {37, 4}};
    const auto count_up = [](uint32_t first, uint32_t count, uint32_t value) {
        Known::Values values;
        for (uint32_t i = 0; i < count; ++i) {
            values.push_back({first + i, value + i});
        }
        return values;
    };
    const auto words = [](uint32_t at) {
        Known::Values values;
        for (uint32_t i = 0; i < 8; ++i) {
            values.push_back({at + i * 4, 11 + i});
        }
        return values;
    };
    return {
        // The mode VMSR sets holds from the next instruction on.
        // vmsr fpscr, r0; vadd.f32 s2, s0, s1; vmsr fpscr, r1; vadd.f32 s3, s0, s1
        {"vmsr: round up, then to nearest", {0xEEE10A10, 0xEE301A20, 0xEEE11A10, 0xEE701A20}, false,
         {{0, kRoundUp}, {1, 0}}, {{0, kOne}, {1, kTiny}}, {}, {}, {{2, kOne + 1}, {3, kOne}}, {}},
        {"vmsr in Thumb: round up", {0x0A10EEE1, 0x1A20EE30, kBxPc}, true,
         {{0, kRoundUp}}, {{0, kOne}, {1, kTiny}}, {}, {}, {{2, kOne + 1}}, {}},
        {"vmsr: round up, across a supervisor call", {0xEEE10A10, 0xEF000007, 0xEE301A20}, false,
         {{0, kRoundUp}}, {{0, kOne}, {1, kTiny}}, {}, {}, {{2, kOne + 1}, {21, kRoundUp + 1}}, {}},  // the call changes s21
        // ... vadd.f32 s4, s5, s6 and s7, s5, s6
        {"vmsr: denormals to zero, then kept", {0xEEE10A10, 0xEE322A83, 0xEEE11A10, 0xEE723A83}, false,
         {{0, kFlush}, {1, 0}}, {{5, 1}, {6, 0}}, {}, {}, {{4, 0}, {7, 1}}, {}},
        {"vmsr: default NaN, then the operand's", {0xEEE10A10, 0xEE322A83, 0xEEE11A10, 0xEE723A83}, false,
         {{0, kDefaultNan}, {1, 0}}, {{5, 0x7FC12345}, {6, kOne}}, {}, {}, {{4, 0x7FC00000}, {7, 0x7FC12345}}, {}},

        // vmov r0, s0 and a long multiply by r3 into r1 (low) and r2: s1 is no part of it.
        {"vmov, umull", {kVmovR0S0, 0xE0821390}, false, {{3, 7}}, {{0, 3}, {1, 5}}, {}, {{0, 3}, {1, 21}, {2, 0}}, {}, {}},
        {"vmov, umull the other way round", {kVmovR0S0, 0xE0821093}, false, {{3, 7}}, {{0, 3}, {1, 5}}, {}, {{1, 21}, {2, 0}}, {}, {}},
        {"vmov, umlal", {kVmovR0S0, 0xE0A21390}, false, {{1, 1}, {2, 2}, {3, 7}}, {{0, 3}, {1, 5}}, {}, {{1, 22}, {2, 2}}, {}, {}},
        {"vmov, umaal", {kVmovR0S0, 0xE0421390}, false, {{1, 1}, {2, 2}, {3, 7}}, {{0, 3}, {1, 5}}, {}, {{1, 24}, {2, 0}}, {}, {}},
        {"vmov, smull", {kVmovR0S0, 0xE0C21390}, false, {{3, 7}}, {{0, 0xFFFFFFFD}, {1, 5}}, {}, {{1, 0xFFFFFFEB}, {2, 0xFFFFFFFF}}, {}, {}},
        // vmov r1, s0 first: the low half of what umaal and umlal add to r4 * r3
        {"vmov into the sum, umaal", {0xEE101A10, 0xE0421394}, false, {{2, 2}, {3, 7}, {4, 3}}, {{0, 1}, {1, 5}}, {}, {{1, 24}, {2, 0}}, {}, {}},
        {"vmov into the sum, umlal", {0xEE101A10, 0xE0A21394}, false, {{2, 2}, {3, 7}, {4, 3}}, {{0, 1}, {1, 5}}, {}, {{1, 22}, {2, 2}}, {}, {}},
        {"vmov, umull in Thumb", {0x0A10EE10, 0x1203FBA0, kBxPc}, true, {{3, 7}}, {{0, 3}, {1, 5}}, {}, {{1, 21}, {2, 0}}, {}, {}},
        // ldrex r5, [r6] between them: a call, over which the value is spilled
        {"vmov, ldrex, umull", {kVmovR0S0, 0xE1965F9F, 0xE0821390}, false, {{3, 7}, {6, kDataAddr}}, {{0, 3}, {1, 5}}, {{kDataAddr, 99}},
         {{1, 21}, {2, 0}, {5, 99}}, {}, {}},
        {"vmov, ldr from there", {kVmovR0S0, 0xE5901000}, false, {}, {{0, kDataAddr + 8}, {1, 5}}, {{kDataAddr + 8, 77}}, {{1, 77}}, {}, {}},

        // An access that aborts leaves the base register alone.
        {"ldr r1, [r0], #4", {0xE4901004}, false, {{0, G}}, {}, {{G, 11}}, {{0, G + 4}, {1, 11}}, {}, {}, 0},
        {"str r1, [r0, #4]!", {0xE5A01004}, false, {{0, G - 4}, {1, 11}}, {}, {}, {{0, G}}, {}, {{G, 11}}, 0},
        {"ldrd r2, r3, [r0], #8", {0xE0C020D8}, false, {{0, G}}, {}, {{G, 11}, {G + 4, 12}}, {{0, G + 8}, {2, 11}, {3, 12}}, {}, {}, 0},
        {"strd r2, r3, [r0], #8", {0xE0C020F8}, false, {{0, G}, {2, 11}, {3, 12}}, {}, {}, {{0, G + 8}}, {}, {{G, 11}, {G + 4, 12}}, 0},
        {"ldm r0!, {r1, r2}", {0xE8B00006}, false, {{0, G - 4}}, {}, {{G - 4, 11}, {G, 12}}, {{0, G + 4}, {1, 11}, {2, 12}}, {}, {}, 0},
        {"stm r0!, {r1, r2}", {0xE8A00006}, false, {{0, G - 4}, {1, 11}, {2, 12}}, {}, {}, {{0, G + 4}}, {}, {{G - 4, 11}, {G, 12}}, 0},
        {"ldm r0, {r0, r1, r2}", {0xE8900007}, false, {{0, G - 4}}, {}, {{G - 4, 11}, {G, 12}, {G + 4, 13}}, {{0, 11}, {1, 12}, {2, 13}}, {}, {}, 0},
        {"pop {r1, pc}", {0xE8BD8002}, false, {{13, G - 4}}, {}, {{G - 4, 11}, {G, end}}, {{1, 11}, {13, G + 4}}, {}, {}, 13},
        {"ldm r0!, {r1, r2} in Thumb", {0xBF00C806, kBxPc}, true, {{0, G - 4}}, {}, {{G - 4, 11}, {G, 12}}, {{0, G + 4}, {1, 11}, {2, 12}}, {}, {}, 0},
        {"pop {r1, r2} in Thumb", {0xBF00BC06, kBxPc}, true, {{13, G - 4}}, {}, {{G - 4, 11}, {G, 12}}, {{13, G + 4}, {1, 11}, {2, 12}}, {}, {}, 13},
        {"vpop {d0, d1}", {0xECBD0B04}, false, {{13, G - 8}}, {}, {{G - 8, 11}, {G - 4, 12}, {G, 13}, {G + 4, 14}},
         {{13, G + 8}}, {{0, 11}, {1, 12}, {2, 13}, {3, 14}}, {}, 13},
        {"vpush {d0, d1}", {0xED2D0B04}, false, {{13, G + 8}}, {{0, 11}, {1, 12}, {2, 13}, {3, 14}}, {},
         {{13, G - 8}}, {}, {{G - 8, 11}, {G - 4, 12}, {G, 13}, {G + 4, 14}}, 13},
        {"vldm r0!, {s0-s3}", {0xECB00A04}, false, {{0, G - 8}}, {}, {{G - 8, 11}, {G - 4, 12}, {G, 13}, {G + 4, 14}},
         {{0, G + 8}}, {{0, 11}, {1, 12}, {2, 13}, {3, 14}}, {}, 0},
        {"vstm r0!, {s0-s3}", {0xECA00A04}, false, {{0, G - 8}}, {{0, 11}, {1, 12}, {2, 13}, {3, 14}}, {},
         {{0, G + 8}}, {}, {{G - 8, 11}, {G - 4, 12}, {G, 13}, {G + 4, 14}}, 0},

        // The cumulative flags of a conversion stay when more follows a read of FPSCR.
        {"vmrs; vcvt.f32.s32; vadd; vmrs", {0xEEF10A10, 0xF3BB0603, 0xEE3AAA8B, 0xEEF11A10}, false, {}, {{6, 0x4220C82F}}, {},
         {{0, 0}, {1, 0x10}}, {{0, 0x4E844190}}, {}},
        {"vcvt.f32.u32 before the end", {0xEEF10A10, 0xF3BB0683}, false, {}, {{6, 0x4220C82F}}, {}, {{0, 0}}, {{0, 0x4E844190}}, {}},

        // Across d15 and d16: q0 to q7 can live in memory while q8 to q15 are in host registers.
        {"vldm r0!, {d14-d17}", {0xECB0EB08}, false, {{0, kDataAddr}}, kSides, words(kDataAddr), {{0, kDataAddr + 32}}, kLoaded, {}},
        {"vldm r0, {d14-d17}", {0xEC90EB08}, false, {{0, kDataAddr}}, kSides, words(kDataAddr), {{0, kDataAddr}}, kLoaded, {}},
        {"vstm r0!, {d14-d17}", {0xECA0EB08}, false, {{0, kDataAddr}}, kLoaded, {}, {{0, kDataAddr + 32}}, {}, words(kDataAddr)},
        {"vstm r0, {d14-d17}", {0xEC80EB08}, false, {{0, kDataAddr}}, kLoaded, {}, {{0, kDataAddr}}, {}, words(kDataAddr)},
        {"vld1.32 {d14-d17}, [r0]!", {0xF420E28D}, false, {{0, kDataAddr}}, kSides, words(kDataAddr), {{0, kDataAddr + 32}}, kLoaded, {}},
        {"vst1.32 {d14-d17}, [r0]!", {0xF400E28D}, false, {{0, kDataAddr}}, kLoaded, {}, {{0, kDataAddr + 32}}, {}, words(kDataAddr)},
        {"vswp d15, d16", {0xF3B2F020}, false, {}, kLoaded, {}, {}, {{30, 15}, {31, 16}, {32, 13}, {33, 14}}, {}},
        {"vswp q0, q8", {0xF3B20060}, false, {}, {{0, 1}, {1, 2}, {2, 3}, {3, 4}, {4, 5}, {31, 6}, {32, 7}, {33, 8}, {34, 9}, {35, 10}, {36, 11}}, {}, {},
         {{0, 7}, {1, 8}, {2, 9}, {3, 10}, {32, 1}, {33, 2}, {34, 3}, {35, 4}}, {}},
        // Byte n of the table is 0x10 + n in the first two, 8 + n in the third; an index past it gives 0, or keeps the byte.
        {"vtbl.8 d0, {d15, d16}, d1", {0xF3BF0901}, false, {},
         {{2, 0x0F080700}, {3, 0x0C030910}, {30, 0x13121110}, {31, 0x17161514}, {32, 0x1B1A1918}, {33, 0x1F1E1D1C}}, {}, {},
         {{0, 0x1F181710}, {1, 0x1C131900}}, {}},
        {"vtbl.8 d16, {d15, d16}, d1", {0xF3FF0901}, false, {},
         {{2, 0x0F080700}, {3, 0x0C030910}, {30, 0x13121110}, {31, 0x17161514}, {32, 0x1B1A1918}, {33, 0x1F1E1D1C}}, {}, {},
         {{32, 0x1F181710}, {33, 0x1C131900}}, {}},
        {"vtbx.8 d0, {d14-d17}, d1", {0xF3BE0B41}, false, {},
         {{1, 0xAABBCCDD}, {2, 0x18100800}, {3, 0x0F07201F}, {28, 0x0B0A0908}, {29, 0x0F0E0D0C}, {30, 0x13121110}, {31, 0x17161514},
          {32, 0x1B1A1918}, {33, 0x1F1E1D1C}, {34, 0x23222120}, {35, 0x27262524}}, {}, {},
         {{0, 0x20181008}, {1, 0x170FCC27}}, {}},
        // d16 or d17 past the edge, or d16 across it.
        {"vldm r0!, {d14-d17}, d16 past the edge", {0xECB0EB08}, false, {{0, G - 16}}, kSides, words(G - 16), {{0, G + 16}}, kLoaded, {}, 0},
        {"vldm r0!, {d14-d17}, d17 past the edge", {0xECB0EB08}, false, {{0, G - 24}}, kSides, words(G - 24), {{0, G + 8}}, kLoaded, {}, 0},
        {"vldm r0!, {d14-d17}, d16 over the edge", {0xECB0EB08}, false, {{0, G - 20}}, kSides, words(G - 20), {{0, G + 12}}, kLoaded, {}, 0},
        {"vldm r0, {d14-d17}, d16 past the edge", {0xEC90EB08}, false, {{0, G - 16}}, kSides, words(G - 16), {{0, G - 16}}, kLoaded, {}, 0},
        {"vstm r0!, {d14-d17}, d16 past the edge", {0xECA0EB08}, false, {{0, G - 16}}, kLoaded, {}, {{0, G + 16}}, {}, words(G - 16), 0},
        {"vstm r0!, {d14-d17}, d17 past the edge", {0xECA0EB08}, false, {{0, G - 24}}, kLoaded, {}, {{0, G + 8}}, {}, words(G - 24), 0},
        {"vstm r0!, {d14-d17}, d16 over the edge", {0xECA0EB08}, false, {{0, G - 20}}, kLoaded, {}, {{0, G + 12}}, {}, words(G - 20), 0},
        {"vstm r0, {d14-d17}, d16 past the edge", {0xEC80EB08}, false, {{0, G - 16}}, kLoaded, {}, {{0, G - 16}}, {}, words(G - 16), 0},
        {"vpop {d14-d17}, d16 past the edge", {0xECBDEB08}, false, {{13, G - 16}}, kSides, words(G - 16), {{13, G + 16}}, kLoaded, {}, 13},
        {"vpush {d14-d17}, d16 past the edge", {0xED2DEB08}, false, {{13, G + 16}}, kLoaded, {}, {{13, G - 16}}, {}, words(G - 16), 13},

        // S, D and Q views of the same registers.
        {"vmov s1, r0; vmov r1, r2, d0", {0xEE000A90, 0xEC521B10}, false, {{0, 77}}, count_up(0, 4, 1), {}, {{1, 1}, {2, 77}}, {{1, 77}}, {}},
        {"vmov d0, r0, r1; vmov s0, r2; vmov r3, s1; vmov r4, r5, d0", {0xEC410B10, 0xEE002A10, 0xEE103A90, 0xEC554B10}, false,
         {{0, 11}, {1, 12}, {2, 13}}, count_up(0, 4, 1), {}, {{3, 12}, {4, 13}, {5, 12}}, {{0, 13}, {1, 12}}, {}},
        {"vmov d0, r0, r1; vmov d1, d0; vmov s0, r2", {0xEC410B10, 0xEEB01B40, 0xEE002A10}, false,
         {{0, 11}, {1, 12}, {2, 13}}, count_up(0, 5, 1), {}, {}, {{0, 13}, {1, 12}, {2, 11}, {3, 12}}, {}},
        {"vmov s1, r0; vadd.i32 q0, q0, q1", {0xEE000A90, 0xF2200842}, false, {{0, 100}}, count_up(0, 9, 1), {}, {},
         {{0, 6}, {1, 106}, {2, 10}, {3, 12}}, {}},
        {"vmov.i32 q0, #1; vmov d0[1], r0", {0xF2800051, 0xEE200B10}, false, {{0, 100}}, count_up(0, 5, 1), {}, {},
         {{0, 1}, {1, 100}, {2, 1}, {3, 1}}, {}},
        {"vcvt.f32.s32 s0, s0", {0xEEB80AC0}, false, {}, {{0, 3}, {1, 5}}, {}, {}, {{0, 0x40400000}}, {}},
        {"vcvt.f64.s32 d0, s0; vcvt.f32.f64 s1, d0; vcvt.f64.f32 d1, s1", {0xEEB80BC0, 0xEEF70BC0, 0xEEB71AE0}, false, {}, {{0, 3}, {1, 5}}, {}, {},
         {{0, 0}, {1, 0x40400000}, {2, 0}, {3, 0x40080000}}, {}},
        {"vmov s2, s0; vmov s0, s1; vmov s1, s2", {0xEEB01A40, 0xEEB00A60, 0xEEF00A41}, false, {}, count_up(0, 4, 1), {}, {}, {{0, 2}, {1, 1}, {2, 1}}, {}},
        {"vswp d0, d1", {0xF3B20001}, false, {}, count_up(0, 5, 1), {}, {}, {{0, 3}, {1, 4}, {2, 1}, {3, 2}}, {}},
        {"vswp q0, q1", {0xF3B20042}, false, {}, count_up(0, 9, 1), {}, {},
         {{0, 5}, {1, 6}, {2, 7}, {3, 8}, {4, 1}, {5, 2}, {6, 3}, {7, 4}}, {}},
        {"vtbx.8 d4, {d0-d3}, d5", {0xF3B04B45}, false, {},
         {{0, 0x03020100}, {1, 0x07060504}, {2, 0x0B0A0908}, {3, 0x0F0E0D0C}, {4, 0x13121110}, {5, 0x17161514}, {6, 0x1B1A1918}, {7, 0x1F1E1D1C},
          {8, 0xAABBCCDD}, {9, 0x11223344}, {10, 0x1F000820}, {11, 0x21100701}}, {}, {},
         {{8, 0x1F0008DD}, {9, 0x11100701}}, {}},
        // Six quad registers read before uasx and vpadd are read after them as well.
        {"uasx and vpadd among many vectors", {0xF2600842, 0xF2642846, 0xF268484A, 0xE6502F31, 0xF3406D03, 0xF2608846, 0xF262A844, 0xF268C84A}, false,
         {{0, 0x00050007}, {1, 0x00020003}},
         {{0, 0x3F800000}, {1, 0x40000000}, {2, 3}, {3, 4}, {4, 5}, {5, 6}, {6, 0x40400000}, {7, 0x40800000}, {8, 9}, {9, 10}, {10, 11}, {11, 12},
          {12, 13}, {13, 14}, {14, 15}, {15, 16}, {16, 17}, {17, 18}, {18, 19}, {19, 20}, {20, 21}, {21, 22}, {22, 23}, {23, 24}}, {},
         {{2, 0x00080005}},
         {{32, 0x3F800005}, {33, 0x40000006}, {34, 0x40400003}, {35, 0x40800004}, {36, 22}, {37, 24}, {38, 26}, {39, 28},
          {40, 38}, {41, 40}, {42, 42}, {43, 44}, {44, 0x40400000}, {45, 0x40E00000}, {48, 0x3F80000D}, {49, 0x4000000E}, {50, 18}, {51, 20},
          {52, 14}, {53, 16}, {54, 0x4040000B}, {55, 0x4080000C}, {56, 38}, {57, 40}, {58, 42}, {59, 44}}, {}},

        // Across s15 and s16: the ones above may be in memory.
        {"vmov q4, q3", {0xF2268156}, false, {}, count_up(11, 10, 1), {}, {}, count_up(16, 4, 2), {}},
        {"vmov q3, q4", {0xF2286158}, false, {}, count_up(11, 10, 1), {}, {}, count_up(12, 4, 6), {}},
        {"vmov s16, s15", {0xEEB08A67}, false, {}, count_up(14, 4, 1), {}, {}, {{16, 2}}, {}},
        {"vmov s15, s16", {0xEEF07A48}, false, {}, count_up(14, 4, 1), {}, {}, {{15, 3}}, {}},
        {"vldr s1 past the edge", {0xEDD00A00}, false, {{0, G}}, {{0, 1}, {2, 3}}, {{G, 11}}, {{0, G}}, {{1, 11}}, {}, 0},
        {"vldm r0!, {s14-s17}, s16 past the edge", {0xECB07A04}, false, {{0, G - 8}}, {{13, 1}, {18, 2}}, {{G - 8, 11}, {G - 4, 12}, {G, 13}, {G + 4, 14}}, {{0, G + 8}},
         count_up(14, 4, 11), {}, 0},
        {"vstm r0!, {s14-s17}, s16 past the edge", {0xECA07A04}, false, {{0, G - 8}}, count_up(14, 4, 11), {}, {{0, G + 8}}, {}, {{G - 8, 11}, {G - 4, 12}, {G, 13}, {G + 4, 14}}, 0},
        {"vldm r0!, {d6-d9}, d8 past the edge", {0xECB06B08}, false, {{0, G - 16}}, {{11, 1}, {20, 2}}, words(G - 16), {{0, G + 16}},
         count_up(12, 8, 11), {}, 0},
        {"vldm r0!, {d6-d9}, d7 past the edge", {0xECB06B08}, false, {{0, G - 8}}, {{11, 1}, {20, 2}}, words(G - 8), {{0, G + 24}},
         count_up(12, 8, 11), {}, 0},
        {"vldm r0!, {d6-d9}, d7 over the edge", {0xECB06B08}, false, {{0, G - 12}}, {{11, 1}, {20, 2}}, words(G - 12), {{0, G + 20}},
         count_up(12, 8, 11), {}, 0},
        {"vstm r0!, {d6-d9}, d7 over the edge", {0xECA06B08}, false, {{0, G - 12}}, count_up(12, 8, 11), {}, {{0, G + 20}}, {}, words(G - 12), 0},

        // One access over the edge: the address of the abort is the edge.
        {"vstr d0 over the edge", {0xED800B00}, false, {{0, G - 4}}, {{0, 11}, {1, 12}}, {}, {{0, G - 4}}, {}, {{G - 4, 11}, {G, 12}}, 0},
        {"vldr d0 over the edge", {0xED900B00}, false, {{0, G - 4}}, {}, {{G - 4, 11}, {G, 12}}, {{0, G - 4}}, {{0, 11}, {1, 12}}, {}, 0},
        {"strd r2, r3 over the edge", {0xE1C020F0}, false, {{0, G - 4}, {2, 11}, {3, 12}}, {}, {}, {{0, G - 4}}, {}, {{G - 4, 11}, {G, 12}}, 0},
    };
}

int TestKnown(uint8_t* base, const std::vector<Variant>& variants) {
    const std::vector<Known> cases = KnownCases();
    int failures = 0;
    const auto guard = [&](int access) { ::mprotect(base + kGuardAddr, kGuardSize, access); };
    for (const Variant& variant : variants) {
        Machine machine(base, variant, false);
        Env& env = machine.env;
        Dynarmic::A32::Jit& jit = *machine.jit;
        for (const Known& known : cases) {
            g_case = known.name;
            g_variant = variant.name.c_str();
            ::alarm(20);
            const auto check = [&](const char* what, uint32_t number, uint32_t want, uint32_t got) {
                if (want != got) {
                    std::printf("FAIL known: \"%s\" with %s: %s %x is %08x, not %08x\n", known.name, variant.name.c_str(), what, number, got, want);
                    ++failures;
                }
            };

            std::vector<uint32_t> code = known.code;
            code.push_back(0xEF000000u | kEndSvc);
            std::memcpy(base + kCodeAddr, code.data(), code.size() * 4);
            jit.InvalidateCacheRange(kCodeAddr, kSlotSize);
            guard(PROT_READ | PROT_WRITE);
            std::memset(base + kDataAddr, 0, kDataSize + kGuardSize);
            for (const auto& [address, value] : known.memory) {
                std::memcpy(base + address, &value, 4);
            }
            guard(PROT_NONE);
            env.guard_open = false;
            env.result = {};
            env.done = false;
            jit.Regs() = {};
            jit.ExtRegs() = {};
            for (const auto& [reg, value] : known.regs) {
                jit.Regs()[reg] = value;
            }
            for (const auto& [reg, value] : known.ext) {
                jit.ExtRegs()[reg] = value;
            }
            jit.Regs()[15] = kCodeAddr;
            jit.SetCpsr(known.thumb ? 0x30 : 0x10);
            jit.SetFpscr(0);
            jit.ClearExclusiveState();
            const auto run = [&] {
                while (!env.done) {
                    env.ticks_left = 40;
                    if (variant.step) {
                        jit.Step();
                    } else {
                        jit.Run();
                    }
                }
                jit.ClearHalt(Dynarmic::HaltReason::UserDefined1);
                jit.ClearHalt(Dynarmic::HaltReason::MemoryAbort);
            };
            const auto check_other_ext = [&](const char* what) {
                std::array<uint32_t, 64> before{};
                for (const auto& [reg, value] : known.ext) {
                    before[reg] = value;
                }
                for (uint32_t e = 0; e < 64; ++e) {
                    if (std::none_of(known.want_ext.begin(), known.want_ext.end(), [&](const auto& want) { return want.first == e; })) {
                        check(what, e, before[e], jit.ExtRegs()[e]);
                    }
                }
            };
            run();
            if (known.base) {
                check_other_ext("at the abort, s");
                check("the first end,", 0, kAbort, env.result.status);
                check("the abort's address,", 0, kGuardAddr, env.result.where);
                for (const auto& [reg, value] : known.regs) {
                    if (reg == *known.base) {
                        check("at the abort, r", reg, value, jit.Regs()[reg]);
                    }
                }
                check("at the abort, r", 15, kCodeAddr, jit.Regs()[15]);
                guard(PROT_READ | PROT_WRITE);
                env.guard_open = true;
                env.done = false;
                env.result = {};
                if (jit.Regs()[15] == kCodeAddr) {
                    run();
                }
            }
            check("the end,", 0, kEnd, env.result.status);
            for (const auto& [reg, value] : known.want_regs) {
                check("r", reg, value, jit.Regs()[reg]);
            }
            check_other_ext("untouched s");
            for (const auto& [reg, value] : known.want_ext) {
                check("s", reg, value, jit.ExtRegs()[reg]);
            }
            for (const auto& [address, value] : known.want_memory) {
                uint32_t got = 0;
                if (address < kGuardAddr || env.guard_open) {
                    std::memcpy(&got, base + address, 4);
                }
                check("memory at", address, value, got);
            }
        }
    }
    ::alarm(0);
    g_case = nullptr;
    guard(PROT_NONE);
    std::printf("known results: %zu cases, %zu runs each, %d wrong\n", cases.size(), variants.size(), failures);
    return failures;
}

// --- Code images --------------------------------------------------------------

constexpr uint32_t kImageCodeAddr = 0x01000000;

// A guest address space of its own with `slots` programs in it, of which every
// 64th only reads the thread pointer. Read-only code, as in RunProgram's others.
struct Guest {
    Guest(uint32_t slots, uint64_t seed) : programs(slots) {
        void* const space = ::mmap(nullptr, 1ull << 32, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
        if (space == MAP_FAILED) {
            std::perror("mmap");
            std::exit(2);
        }
        base = static_cast<uint8_t*>(space);
        for (uint32_t thread = 0; thread < kThreads; ++thread) {
            ::mprotect(base + DataOf(thread), kDataSize, PROT_READ | PROT_WRITE);
        }
        for (uint32_t slot = 0; slot < slots; ++slot) {
            Put(slot, seed + slot);
        }
    }
    ~Guest() { ::munmap(base, 1ull << 32); }

    void Put(uint32_t slot, uint64_t seed) {
        const uint32_t at = kImageCodeAddr + slot * kSlotSize;
        Program& program = programs[slot];
        program = Generator(seed, at).Make();
        program.strict_neon = false;
        if (slot % 64 == 63) {
            // mrc p15, 0, r0, c13, c0, 3; add r1, r0, #seed; mcr p15, 0, r1, c13, c0, 2; mrc p15, 0, r2, c13, c0, 2
            program.code = {0xEE1D0F70, 0xE2801000 | static_cast<uint32_t>(seed & 0xFF), 0xEE0D1F50, 0xEE1D2F50, 0xEF000000u | kEndSvc, 0xEAFFFFFEu};
        }
        ::mprotect(base + at, kSlotSize, PROT_READ | PROT_WRITE);
        std::memset(base + at, 0, kSlotSize);
        std::memcpy(base + at, program.code.data(), program.code.size() * 4);
        ::mprotect(base + at, kSlotSize, PROT_READ);
    }

    // Every thread has data of its own.
    static constexpr uint32_t kThreads = 4;
    static uint32_t DataOf(uint32_t thread) { return kDataAddr + thread * 0x10000; }

    uint8_t* base;
    std::vector<Program> programs;
};

int TestImages(const std::string& folder, uint32_t slots) {
#ifndef __aarch64__
    std::printf("code images: the arm64 backend makes them, so there is nothing to test here (%s, %u)\n", folder.c_str(), slots);
    return 0;
#else
    using Dynarmic::A32::SharedCode;
    std::atomic<int> failures{0};
    const Variant variants[] = {
        {"all on"}, {"cycle counting", 0, true, true}, {"no block exits", 0x80}, {"no host flags", 0x40}, {"memory through callbacks", 0, false},
    };
    for (const Variant& variant : variants) {
        g_variant = variant.name.c_str();
        const std::string file = folder + "/blocktest-" + std::to_string(::getpid()) + ".tb32code";
        const std::string image_file = folder + "/blocktest-" + std::to_string(::getpid()) + "-image.tb32code";
        const auto open = [&] {
            auto store = std::make_shared<SharedCode>();
            if (!store->SaveTo(file, 1, 256u << 20, false)) {
                std::printf("FAIL code images: can't use %s\n", file.c_str());
                std::exit(1);
            }
            return store;
        };
        const auto machine = [&](Guest& guest, std::shared_ptr<SharedCode> store, uint32_t pointer) {
            auto made = std::make_unique<Machine>(guest.base, variant, false, std::move(store));
            made->env.code_addr = kImageCodeAddr;
            made->env.code_slots = slots;
            made->cp15->word = pointer;
            return made;
        };
        const auto same = [&](Guest& guest, Machine& reference, Machine& tested, uint32_t slot, const char* when) {
            const Program& program = guest.programs[slot];
            g_seed = program.seed;
            const Result want = RunProgram(guest.base, reference, program);
            const Result got = RunProgram(guest.base, tested, program);
            if (got != want || reference.cp15->word != tested.cp15->word) {
                std::printf("FAIL code images: slot %u, seed %llu %s, %s\n", slot, static_cast<unsigned long long>(program.seed), when, variant.name.c_str());
                PrintDifference(want, got);
                ++failures;
            }
        };
        // Everything once, then again: links are set, faults have been met.
        const auto all_twice = [&](Guest& guest, const std::shared_ptr<SharedCode>& store, uint32_t pointer, const char* when) {
            const auto reference = machine(guest, nullptr, pointer);
            const auto tested = machine(guest, store, pointer);
            for (int pass = 0; pass < 2; ++pass) {
                for (uint32_t slot = 0; slot < slots; ++slot) {
                    ::alarm(120);
                    same(guest, *reference, *tested, slot, when);
                }
            }
            ::alarm(0);
        };
        // What of it was translated, not counting the reference's blocks.
        const auto stats = [] { return Dynarmic::GetTranslationStats(); };

        Guest guest(slots, 0);
        {
            const auto store = open();
            all_twice(guest, store, 0x1000, "with no image yet");
            const auto made = store->UpdateImage([&](uint32_t at, std::size_t) { return guest.base + at; });
            if (made != SharedCode::ImageUpdate::Written) {
                std::printf("FAIL code images: none was made, %s\n", variant.name.c_str());
                return 1;
            }
        }
        const auto before = stats();
        all_twice(guest, open(), 0x2000, "from the image");
        const auto after = stats();
        std::printf("code images, %s: %llu blocks in the image; from it, %u programs twice: %llu blocks saved anew, %llu copied, %llu loaded, %llu killed by faults\n",
                    variant.name.c_str(), static_cast<unsigned long long>(after.image_blocks - before.image_blocks), slots,
                    static_cast<unsigned long long>(after.saved_written - before.saved_written), static_cast<unsigned long long>(after.shared_copied - before.shared_copied),
                    static_cast<unsigned long long>(after.saved_loaded - before.saved_loaded), static_cast<unsigned long long>(after.image_killed - before.image_killed));

        // Four threads on one image. Half of the programs all of them run; of
        // the rest each thread has its own, which it changes as it goes.
        {
            const auto store = open();
            Guest shared(slots, 0);
            const auto killed = stats().image_killed;
            std::vector<std::thread> threads;
            for (uint32_t t = 0; t < Guest::kThreads; ++t) {
                threads.emplace_back([&, t] {
                    const auto reference = machine(shared, nullptr, 0x3000 + t);
                    const auto tested = machine(shared, store, 0x3000 + t);
                    reference->env.data_addr = tested->env.data_addr = Guest::DataOf(t);
                    uint64_t random = t;
                    for (uint32_t i = 0; i < slots * 2; ++i) {
                        ::alarm(120);
                        uint32_t slot = static_cast<uint32_t>(SplitMix(random) % slots);
                        if (slot % 2 == 0) {
                            slot = slot / (2 * Guest::kThreads) * (2 * Guest::kThreads) + 2 * t;
                        }
                        if (slot % 2 == 0 && SplitMix(random) % 4 == 0) {
                            shared.Put(slot, 100000 + SplitMix(random) % 1000);
                            reference->jit->InvalidateCacheRange(kImageCodeAddr + slot * kSlotSize, kSlotSize);
                            tested->jit->InvalidateCacheRange(kImageCodeAddr + slot * kSlotSize, kSlotSize);
                        }
                        same(shared, *reference, *tested, slot, "on four threads with code that changes");
                    }
                });
            }
            for (auto& thread : threads) {
                thread.join();
            }
            ::alarm(0);
            std::printf("code images, %s: four threads done, %llu blocks of the image killed\n", variant.name.c_str(),
                        static_cast<unsigned long long>(stats().image_killed - killed));
        }

        // An update of the game: some programs are others at the next start.
        for (uint32_t slot = 5; slot < slots; slot += 23) {
            guest.Put(slot, 200000 + slot);
        }
        const auto stale = stats().image_killed;
        all_twice(guest, open(), 0x4000, "after the code changed between runs");
        std::printf("code images, %s: changed between runs, %llu blocks of the image not used\n", variant.name.c_str(),
                    static_cast<unsigned long long>(stats().image_killed - stale));
        ::unlink(file.c_str());
        ::unlink(image_file.c_str());
    }
    std::printf("code images: %d wrong\n", failures.load());
    return failures;
#endif
}

}  // namespace

int main(int argc, char** argv) {
    uint64_t first = 0, count = 4096;
    const char* expect_path = nullptr;
    const char* record_path = nullptr;
    const char* image_path = nullptr;
    bool show = false;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        const int left = argc - i - 1;
        if (arg == "--seeds" && left >= 2) {
            first = std::strtoull(argv[++i], nullptr, 0);
            count = std::strtoull(argv[++i], nullptr, 0);
        } else if (arg == "--expect" && left >= 1) {
            expect_path = argv[++i];
        } else if (arg == "--record" && left >= 1) {
            record_path = argv[++i];
        } else if (arg == "--image" && left >= 1) {
            image_path = argv[++i];
        } else if (arg == "--code-images" && left >= 1) {
            std::setvbuf(stdout, nullptr, _IOLBF, 0);
            std::signal(SIGALRM, OnAlarm);
            return TestImages(argv[i + 1], left >= 2 ? static_cast<uint32_t>(std::atoi(argv[i + 2])) : 1024) != 0 ? 1 : 0;
        } else if (arg == "--show" && left >= 1) {
            show = true;
            first = std::strtoull(argv[++i], nullptr, 0);
            count = 1;
        } else {
            std::fprintf(stderr, "usage: %s [--seeds <first> <count>] [--expect <file>] [--record <file>] [--image <file>] [--show <seed>]\n", argv[0]);
            return 2;
        }
    }
    std::setvbuf(stdout, nullptr, _IOLBF, 0);

    const auto slot_of = [](uint64_t seed) { return kCodeAddr + static_cast<uint32_t>(seed % kSlots) * kSlotSize; };

    if (image_path) {
        // One slot each: the address, the FPSCR, then the words.
        std::FILE* out = std::fopen(image_path, "wb");
        if (!out) {
            std::perror(image_path);
            return 2;
        }
        for (uint64_t seed = first; seed < first + count; ++seed) {
            Program program = Generator(seed, slot_of(seed)).Make();
            std::vector<uint32_t> slot{slot_of(seed), program.fpscr, program.strict_neon};
            slot.insert(slot.end(), program.code.begin(), program.code.end());
            slot.resize(kSlotSize / 4, 0xEAFFFFFEu);
            std::fwrite(slot.data(), 4, slot.size(), out);
        }
        std::fclose(out);
        return 0;
    }

    void* space = ::mmap(nullptr, 1ull << 32, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (space == MAP_FAILED) {
        std::perror("mmap");
        return 2;
    }
    auto* base = static_cast<uint8_t*>(space);
    if (::mprotect(base + kCodeAddr, kSlots * kSlotSize, PROT_READ | PROT_WRITE) != 0
        || ::mprotect(base + kDataAddr, kDataSize, PROT_READ | PROT_WRITE) != 0) {
        std::perror("mprotect");
        return 2;
    }

    std::vector<Variant> variants{{"all off (reference)", kAllSwitches}, {"all on"}};
    for (const Switch& s : kSwitches) {
        variants.push_back({std::string("all on but ") + s.name, s.bit});
    }
    variants.push_back({"all on, memory through callbacks", 0, false});
    variants.push_back({"all on but 0081 PinSingles, memory through callbacks", 0x4000, false});
    variants.push_back({"all on but 0080 and 0081", 0x6000});
    variants.push_back({"all on but 0080 and 0081, memory through callbacks", 0x6000, false});
    variants.push_back({"all on, cycle counting", 0, true, true});
    variants.push_back({"all on, one instruction at a time", 0, true, false, true});

    std::signal(SIGALRM, OnAlarm);
    int failures = TestHalts(base, variants);
#ifdef __x86_64__
    // Without cycle counting the x64 backend goes on with the host's MXCSR after
    // an SVC (EmitA32CallSupervisor); with it, its links do not look for a halt.
    for (Variant& variant : variants) {
        variant.cycles = true;
    }
#endif
    failures += TestKnown(base, variants);

    std::vector<uint64_t> expected;
    if (expect_path) {
        std::FILE* in = std::fopen(expect_path, "r");
        if (!in) {
            std::perror(expect_path);
            return 2;
        }
        unsigned long long seed, hash;
        while (std::fscanf(in, "%llu %llx", &seed, &hash) == 2) {
            expected.resize(std::max<std::size_t>(expected.size(), seed + 1));
            expected[seed] = hash;
        }
        std::fclose(in);
    }
    std::FILE* record = nullptr;
    if (record_path && !(record = std::fopen(record_path, "w"))) {
        std::perror(record_path);
        return 2;
    }

    std::vector<std::unique_ptr<Machine>> machines[2];
    for (const Variant& variant : variants) {
        machines[0].push_back(std::make_unique<Machine>(base, variant, false));
        machines[1].push_back(std::make_unique<Machine>(base, variant, true));
    }

    int failed_programs = 0, foreign = 0, compared = 0;
    std::array<int, 4> ends{};
    for (uint64_t seed = first; seed < first + count; ++seed) {
        const uint32_t at = slot_of(seed);
        const Program program = Generator(seed, at).Make();
        if (program.code.size() * 4 > kSlotSize) {
            std::printf("FAIL seed %llu: the program does not fit its slot\n", static_cast<unsigned long long>(seed));
            return 1;
        }
        // Writable only here: a wild store into the code ends with an abort, as
        // it does through the callbacks.
        const auto protect = [&](int access) { ::mprotect(base + kCodeAddr, kSlots * kSlotSize, access); };
        protect(PROT_READ | PROT_WRITE);
        std::memset(base + at, 0, kSlotSize);
        std::memcpy(base + at, program.code.data(), program.code.size() * 4);
        protect(PROT_READ);
        g_seed = seed;
        if (show) {
            for (std::size_t i = 0; i < program.code.size(); ++i) {
                std::printf("%08x: %08x\n", static_cast<uint32_t>(at + i * 4), program.code[i]);
            }
            std::fflush(stdout);
        }

        std::vector<Result> results;
        for (auto& machine : machines[program.strict_neon]) {
            g_variant = machine->variant.name.c_str();
            ::alarm(20);
            machine->jit->InvalidateCacheRange(at, kSlotSize);
            results.push_back(RunProgram(base, *machine, program));
        }
        ::alarm(0);
        ends[results[0].status & 0xFF]++;

        if (show) {
            std::printf("fpscr %08x cpsr %08x %s\n", program.fpscr, program.cpsr, program.strict_neon ? "strict" : "shipped NEON mode");
            for (std::size_t r = 0; r < 16; ++r) {
                std::printf("r%zu %08x -> %08x\n", r, program.regs[r], results[0].regs[r]);
            }
            for (std::size_t e = 0; e < program.ext.size(); ++e) {
                std::printf("s%zu %08x -> %08x\n", e, program.ext[e], results[0].ext[e]);
            }
            for (std::size_t i = 0; i < results.size(); ++i) {
                std::printf("fpscr %08x with %s\n", results[i].fpscr, variants[i].name.c_str());
            }
            std::printf("status %x where %x\n", results[0].status, results[0].where);
        }

        bool bad = false;
        for (std::size_t i = 1; i < results.size(); ++i) {
            if (results[i] == results[0]) {
                continue;
            }
            if (!bad && ++failed_programs <= 10) {
                std::printf("FAIL seed %llu (%s%s)\n", static_cast<unsigned long long>(seed), program.strict_neon ? "strict" : "shipped NEON mode",
                            results[0].status == kAbort ? ", ends with a memory abort" : "");
            }
            bad = true;
            if (failed_programs <= 10) {
                std::printf("  %s\n", variants[i].name.c_str());
                if (i == 1 || results[1] == results[0]) {
                    PrintDifference(results[0], results[i]);
                }
            }
        }
        if (bad && failed_programs <= 10) {
            for (std::size_t i = 0; i < std::size(kSwitches); ++i) {
                if (results[1] != results[0] && results[2 + i] == results[0]) {
                    std::printf("  right again without %s\n", kSwitches[i].name);
                }
            }
        }

        if (program.portable) {
            // Without strict_neon each backend cuts its own corners: arm64 runs
            // NEON under the guest's FPCR, x64 keeps default NaNs and more of
            // the standard value. Only the strict result is the manual's.
            Result strict = results[0];
            if (!program.strict_neon) {
                Machine& machine = *machines[1][0];
                g_variant = "all off, strict";
                ::alarm(20);
                machine.jit->InvalidateCacheRange(at, kSlotSize);
                strict = RunProgram(base, machine, program);
                ::alarm(0);
            }
            const uint64_t hash = PortableHash(strict);
            if (show) {
                PrintState(strict);
            }
            if (record) {
                std::fprintf(record, "%llu %016llx\n", static_cast<unsigned long long>(seed), static_cast<unsigned long long>(hash));
            }
            if (seed < expected.size() && expected[seed] != 0) {
                ++compared;
                if (expected[seed] != hash && ++foreign <= 10) {
                    std::printf("note: seed %llu differs from the recorded result with every switch off\n", static_cast<unsigned long long>(seed));
                    PrintState(strict);  // compare with --show on the other backend
                }
            }
        }
    }
    if (record) {
        std::fclose(record);
    }
    failures += failed_programs;
    std::printf("%s: %llu programs, %zu runs each, %d failed; %d reached the end, %d memory aborts, %d exceptions, %d fallbacks\n",
                failures == 0 ? "PASS" : "FAIL", static_cast<unsigned long long>(count), variants.size(), failures,
                ends[kEnd], ends[kAbort], ends[kException], ends[kFallback]);
    if (expect_path) {
        std::printf("recorded results: %d compared, %d differ\n", compared, foreign);
    }
    return failures == 0 ? 0 : 1;
}
