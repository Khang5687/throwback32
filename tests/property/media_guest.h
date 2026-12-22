// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// A guest small enough for a property test of the media and input calls: one
// machine, one registry, some memory. A test calls a registered name with guest
// arguments, the way guest code does, and gives the guest callbacks of its own.
#pragma once

#include <cstdint>
#include <cstring>
#include <functional>
#include <string>
#include <utility>
#include <vector>

#include "armbat/a32_machine.h"
#include "armbat/guest_arena.h"
#include "armbat/hle.h"

namespace media {

// The argument words of a call as the ARM ABI lays them out (AAPCS 6.4): a
// 64-bit value starts at an even word, so it may leave one unused before it.
class Words {
public:
    Words& Add(std::uint32_t word) {
        words_.push_back(word);
        return *this;
    }
    Words& Add64(std::int64_t value) {
        if (words_.size() % 2 != 0) words_.push_back(0x5EEDF00Du);  // whatever the register held
        const auto bits = static_cast<std::uint64_t>(value);
        words_.push_back(static_cast<std::uint32_t>(bits));
        words_.push_back(static_cast<std::uint32_t>(bits >> 32));
        return *this;
    }
    operator const std::vector<std::uint32_t>&() const { return words_; }

private:
    std::vector<std::uint32_t> words_;
};

class Guest {
public:
    static constexpr std::uint32_t kCells = 0x00500000;
    static constexpr std::uint32_t kCellBytes = 0x00100000;

    Guest() : arena_(0x0A000000), machine_(arena_), registry_(machine_, arena_, 0x00E00000) {
        constexpr std::uint32_t kTrap = 0x00F00000;
        constexpr std::uint32_t kStack = 0x00800000;
        constexpr std::uint32_t kStackBytes = 0x00040000;
        constexpr std::uint32_t kHalt = 0xEFFFFFFFu;  // SVC #0xFFFFFF: the called function is back
        ok_ = arena_.Ok() && arena_.Map(kTrap, 0x1000) && arena_.Map(kStack, kStackBytes) &&
              arena_.Map(kCells, kCellBytes);
        if (ok_) {
            std::memcpy(arena_.Ptr(kTrap), &kHalt, sizeof(kHalt));
            machine_.SetSp(kStack + kStackBytes - 64);
            machine_.SetReturnTrap(kTrap);
        }
    }

    armbat::HleRegistry& Registry() { return registry_; }
    armbat::A32Machine& Machine() { return machine_; }
    armbat::GuestArena& Arena() { return arena_; }

    // A guest function that runs `body`. All of them come before Ready().
    void Callback(const char* name, armbat::HleFunction body) { registry_.Add(name, std::move(body)); }
    bool Ready() {
        std::string error;
        return ok_ && registry_.Prepare(&error);
    }
    std::uint32_t Address(const char* name) const { return registry_.Resolve(name); }

    // r0 of one call; High() is r1 of the same call.
    std::uint32_t Call(const char* name, const std::vector<std::uint32_t>& args) {
        return CallAt(Address(name), args);
    }
    std::uint32_t CallAt(std::uint32_t entry, const std::vector<std::uint32_t>& args) {
        const std::uint32_t low = machine_.CallFunction(entry, args);
        high_ = machine_.SaveContext().regs[1];
        return low;
    }
    std::int64_t Call64(const char* name, const std::vector<std::uint32_t>& args) {
        const std::uint64_t low = Call(name, args);
        return static_cast<std::int64_t>(low | (static_cast<std::uint64_t>(high_) << 32));
    }

    // Guest memory of the test's own, from kCells on.
    template <typename T>
    void Put(std::uint32_t address, const T& value) { std::memcpy(arena_.Ptr(address), &value, sizeof(value)); }
    template <typename T>
    T Get(std::uint32_t address) {
        T value{};
        std::memcpy(&value, arena_.Ptr(address), sizeof(value));
        return value;
    }
    void PutText(std::uint32_t address, const std::string& text) {
        std::memcpy(arena_.Ptr(address), text.c_str(), text.size() + 1);
    }
    std::string Text(std::uint32_t address) {
        return address != 0 ? std::string(reinterpret_cast<const char*>(arena_.Ptr(address))) : std::string("(null)");
    }

private:
    armbat::GuestArena arena_;
    armbat::A32Machine machine_;
    armbat::HleRegistry registry_;
    std::uint32_t high_ = 0;
    bool ok_ = false;
};

}  // namespace media
