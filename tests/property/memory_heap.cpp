// Throwback32 file, GPL-3.0-or-later; see LICENSE.
// The guest's malloc (GuestHeap): any order of malloc, calloc, realloc,
// memalign, posix_memalign and free against a list of the blocks that are
// live. No two overlap, each is aligned and as large as it says, realloc keeps
// the bytes, calloc clears them, and freed memory comes back as one piece.
//
// memory_heap [cache folder] [guest apk folder]: neither is used.
#include <algorithm>
#include <csetjmp>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <new>
#include <string>
#include <vector>

#include "armbat/a32_machine.h"
#include "armbat/guest_arena.h"
#include "armbat/guest_heap.h"
#include "armbat/hle.h"
#include "armbat/log.h"
#include "property.h"

namespace {

constexpr std::uint32_t kArena = 0x02000000;
constexpr std::uint32_t kTrap = 0x00010000;
constexpr std::uint32_t kStack = 0x00020000;
constexpr std::uint32_t kCell = 0x00030000;  // where posix_memalign answers
constexpr std::uint32_t kStubs = 0x01000000;
constexpr std::uint32_t kBase = 0x00100000;
constexpr std::uint32_t kSize = 0x00040000;  // nothing is mapped after it
constexpr std::uint32_t kEnd = kBase + kSize;

// Rules that are asked for on their own, so that one that is broken does not
// hide the others.
enum Extra : unsigned {
    kNone = 0,
    kSmallAlignment = 1,  // memalign to 16 bytes
    kShifted = 2,         // usable size and any realloc of memory memalign moved up
    kHuge = 4,            // realloc to almost 4 GiB
    kWrongFree = 8,       // free of what is not a block: freed before, or the middle of one
    kDamage = 16,         // the guest writes to memory it freed
};

struct Call {
    std::uint32_t op, a, b, c;
};

// One arena and one CPU for all cases; the heap starts over in place, over
// bytes that are not zero, so that what must be cleared is seen to be.
class Machine {
public:
    Machine() : arena(kArena), machine(arena), registry(machine, arena, kStubs) {
        (void)arena.Map(kTrap, 0x1000);
        (void)arena.Map(kStack, 0x8000);
        (void)arena.Map(kCell, 0x1000);
        const std::uint32_t halt = 0xEF000000u;  // svc #0
        std::memcpy(arena.Ptr(kTrap), &halt, sizeof(halt));
        machine.SetSp(kStack + 0x8000 - 64);
        machine.SetReturnTrap(kTrap);
        new (room_) armbat::GuestHeap(arena, kBase, kSize);
        Heap().RegisterFunctions(registry);
        std::string error;
        ready = registry.Prepare(&error);
    }
    armbat::GuestHeap& Heap() { return *std::launder(reinterpret_cast<armbat::GuestHeap*>(room_)); }
    void Restart() {
        // A case that faulted leaves this machine for good, its lock may be held.
        Heap().~GuestHeap();
        new (room_) armbat::GuestHeap(arena, kBase, kSize);
        (void)arena.Map(kBase, kSize);
        std::memset(arena.Ptr(kBase), 0xEE, kSize);
        std::string error;
        (void)Heap().Init(&error);
    }
    std::uint32_t Guest(const char* name, std::initializer_list<std::uint32_t> arguments) {
        return machine.CallFunction(registry.Resolve(name), arguments);
    }

    armbat::GuestArena arena;
    armbat::A32Machine machine;
    armbat::HleRegistry registry;
    bool ready = false;

private:
    alignas(armbat::GuestHeap) unsigned char room_[sizeof(armbat::GuestHeap)];
};

Machine* g_machine = nullptr;

class Blocks {
public:
    Blocks(unsigned extra, std::string* story) : m_(*g_machine), extra_(extra), story_(story) { m_.Restart(); }

    // What broke, or "".
    std::string Run(const std::vector<Call>& calls) {
        for (const Call& call : calls) {
            std::string broke = One(call);
            if (broke.empty() && !damaged_) {
                broke = Check();
            }
            if (!broke.empty()) {
                return broke;
            }
            Tell("\n");
        }
        Tell("    free everything");
        while (!live_.empty()) {
            const std::uint32_t address = live_.begin()->first;
            const bool freed = m_.Heap().Release(address);
            live_.erase(live_.begin());
            if (!freed && !damaged_) {
                return "free refused a live block at " + Hex(address);
            }
        }
        if (!damaged_ && m_.Heap().InUse() != 0) {
            return std::to_string(m_.Heap().InUse()) + " bytes are in use after everything was freed";
        }
        if (!damaged_ && m_.Heap().Allocate(kSize - 16) == 0) {
            return "the free heap is not one piece: malloc of all of it failed";
        }
        return "";
    }

private:
    struct Block {
        std::uint32_t size;    // asked for
        std::uint32_t usable;  // may be written
        std::uint32_t before;  // most bytes memalign may have skipped in front of it
        unsigned char byte;    // every usable byte
    };

    static std::string Hex(std::uint32_t value) {
        char text[16];
        std::snprintf(text, sizeof(text), "0x%x", value);
        return text;
    }
    void Tell(const std::string& text) {
        if (story_ != nullptr) {
            *story_ += text;
        }
    }
    unsigned char* At(std::uint32_t address) { return reinterpret_cast<unsigned char*>(m_.arena.Ptr(address)); }
    // Bytes of which four in a row are no size a block can have.
    unsigned char NextByte() { return next_ = static_cast<unsigned char>(next_ == 0 ? 0xFF : next_ - 1); }
    static bool Filled(const unsigned char* at, std::uint32_t length, unsigned char byte) {
        return length == 0 || (at[0] == byte && std::memcmp(at, at + 1, length - 1) == 0);
    }
    // Mostly small, some as large as a good part of the heap.
    static std::uint32_t Size(std::uint32_t random) {
        const std::uint32_t kind = random % 8;
        random >>= 3;
        return kind < 4 ? random % 80 : kind < 7 ? random % 3000 : random % 60000;
    }

    // Whether a run of bytes between live blocks holds `need`, which it has to
    // when freed neighbours are joined.
    bool Room(std::uint64_t need) const {
        std::uint64_t free = kBase;
        for (const auto& [address, block] : live_) {
            const std::uint64_t start = std::uint64_t{address} - 8 - block.before;
            if (start >= free + need) {
                return true;
            }
            // A block that memalign moved ends within 32 bytes of what it needs.
            free = std::uint64_t{address} + block.usable + (block.before != 0 ? block.before + 32 : 0);
        }
        return kEnd >= free + need;
    }

    std::string Added(std::uint32_t address, std::uint32_t size, std::uint32_t alignment, bool exact) {
        Tell(" = " + Hex(address));
        const bool aligns = alignment > 8;
        if (address == 0) {
            const std::uint64_t need = std::uint64_t{size} + 8 + 15 + 16 + (aligns ? alignment + 4 : 0);
            return !damaged_ && Room(need) ? "no memory for " + std::to_string(size) + " bytes, but there is" : "";
        }
        if (damaged_) {
            return "";  // the list of free blocks is the guest's own mess now
        }
        if (address % std::max(alignment, 8u) != 0) {
            return "not aligned to " + std::to_string(std::max(alignment, 8u));
        }
        Block block{size, size, aligns ? alignment : 0, 0};
        if (!aligns || (extra_ & kShifted) != 0) {
            block.usable = exact ? m_.Guest("malloc_usable_size", {address}) : m_.Heap().UsableSize(address);
        }
        if (block.usable < size) {
            return "malloc_usable_size is " + std::to_string(block.usable) + ", less than what was asked for";
        }
        if (address < kBase + 8 || std::uint64_t{address} + block.usable > kEnd) {
            return "the block is not inside the heap";
        }
        const auto after = live_.lower_bound(address);
        if ((after != live_.end() && address + block.usable + 8 > after->first) ||
            (after != live_.begin() && std::prev(after)->first + std::prev(after)->second.usable + 8 > address)) {
            return "the block overlaps another one";
        }
        live_.emplace(address, block);
        return "";
    }
    void Fill(std::uint32_t address) {
        const auto block = live_.find(address);
        if (block != live_.end()) {
            block->second.byte = NextByte();
            std::memset(At(address), block->second.byte, block->second.usable);
        }
    }

    std::string One(const Call& call) {
        auto picked = live_.begin();
        if (!live_.empty()) {
            std::advance(picked, call.a % live_.size());
        }
        const std::uint32_t size = Size(call.b);
        const std::string bytes = std::to_string(size);
        switch (call.op) {
        case 0:
        case 1: {
            Tell("    malloc(" + bytes + ")");
            const std::uint32_t address = m_.Heap().Allocate(size);
            const std::string broke = Added(address, size, 0, false);
            Fill(address);
            return broke;
        }
        case 2: {
            // The count and the size of one, by way of guest code; 1 in 8 whose
            // product does not fit 32 bits.
            const bool wide = call.c % 8 == 0;
            const std::uint32_t each = wide ? 0x10001 : 1 + call.c % 9;
            const std::uint32_t count = wide ? 0xFFFF + call.b % 3 : size / each;
            Tell("    calloc(" + std::to_string(count) + ", " + std::to_string(each) + ")");
            const std::uint32_t address = m_.Guest("calloc", {count, each});
            if (std::uint64_t{count} * each > kSize) {
                return address == 0 ? "" : "calloc gave memory for more than there is";
            }
            const std::string broke = Added(address, count * each, 0, true);
            if (broke.empty() && address != 0 && !damaged_ && !Filled(At(address), count * each, 0)) {
                return "calloc gave memory that is not zero";
            }
            Fill(address);
            return broke;
        }
        case 3: {
            const std::uint32_t alignment = Alignment(call.c);
            Tell("    memalign(" + std::to_string(alignment) + ", " + bytes + ")");
            const std::uint32_t address = m_.Heap().AllocateAligned(alignment, size);
            const std::string broke = Added(address, size, alignment, false);
            Fill(address);
            return broke;
        }
        case 4: {
            const std::uint32_t alignment = call.c % 8 == 0 ? call.c >> 28 : Alignment(call.c);
            Tell("    posix_memalign(" + std::to_string(alignment) + ", " + bytes + ")");
            std::memset(At(kCell), 0, 4);
            const std::uint32_t error = m_.Guest("posix_memalign", {alignment, size, kCell});
            std::uint32_t address = 0;
            std::memcpy(&address, At(kCell), 4);
            if (alignment < 4 || (alignment & (alignment - 1)) != 0) {
                return error == 22 && address == 0 ? "" : "posix_memalign took an alignment it must refuse";
            }
            if ((error == 0) != (address != 0)) {
                return "posix_memalign answers " + std::to_string(error) + " with " + Hex(address);
            }
            const std::string broke =
                Added(address, size, alignment == 16 && (extra_ & kSmallAlignment) == 0 ? 8 : alignment, true);
            Fill(address);
            return broke;
        }
        case 5:
        case 6:
        case 7:
            return Realloc(call, picked, size);
        case 8:
        case 9:
        case 10: {
            if (live_.empty()) {
                return "";
            }
            Tell("    free(" + Hex(picked->first) + ")");
            const bool freed = m_.Heap().Release(picked->first);
            freed_.push_back(picked->first);
            live_.erase(picked);
            return freed || damaged_ ? "" : "free refused a live block";
        }
        case 11: {
            if ((extra_ & kWrongFree) == 0) {
                return "";
            }
            std::uint32_t address = 0;
            if ((call.c & 1) != 0 && !freed_.empty()) {
                address = freed_[call.a % freed_.size()];
            } else if (!live_.empty() && picked->second.usable > 32) {
                address = picked->first + 8 + (call.b % (picked->second.usable - 16));
                address = (call.c & 2) != 0 ? address / 16 * 16 + 8 : address;
            }
            // One that starts a live block again, also one memalign moved up,
            // is no wrong free any more.
            const auto next = live_.lower_bound(address);
            if (address == 0 || (next != live_.end() && next->first - address <= next->second.before)) {
                return "";
            }
            Tell("    free(" + Hex(address) + "), not a block");
            return m_.Heap().Release(address) ? "free took what is not a live block" : "";
        }
        case 12: {
            if ((extra_ & kDamage) == 0 || freed_.empty()) {
                return "";
            }
            const std::uint32_t address = freed_[call.a % freed_.size()];
            const std::uint32_t words[2] = {Pointer(call.b), Pointer(call.c)};
            if (InUse(address)) {
                return "";
            }
            Tell("    the guest writes " + Hex(words[0]) + ", " + Hex(words[1]) + " to freed " + Hex(address));
            std::memcpy(At(address), words, sizeof(words));
            damaged_ = true;
            return "";
        }
        default:
            return "";
        }
    }

    std::uint32_t Alignment(std::uint32_t random) const {
        const std::uint32_t alignment = 8u << (random >> 4) % 14;
        return alignment == 16 && (extra_ & kSmallAlignment) == 0 ? 32 : alignment;
    }
    // Something a stray write leaves where the list of free blocks was: any
    // word, or an address at one of the heap's ends.
    static std::uint32_t Pointer(std::uint32_t random) {
        const std::uint32_t kind = random % 4;
        random >>= 2;
        return kind == 0 ? random * 4 : kind == 1 ? kEnd - random % 40 : kind == 2 ? kBase + random % 40 : random % kSize + kBase;
    }
    bool InUse(std::uint32_t address) const {
        const auto after = live_.upper_bound(address + 8);
        return after != live_.begin() && std::prev(after)->first + std::prev(after)->second.usable + 8 > address;
    }

    std::string Realloc(const Call& call, std::map<std::uint32_t, Block>::iterator picked, std::uint32_t size) {
        if (live_.empty() || call.c % 16 == 0) {
            Tell("    realloc(0, " + std::to_string(size) + ")");
            const std::uint32_t address = m_.Heap().Reallocate(0, size);
            const std::string broke = Added(address, size, 0, false);
            Fill(address);
            return broke;
        }
        const std::uint32_t old = picked->first;
        const Block block = picked->second;
        // Half of them a little more or less than now, as a growing string.
        size = (call.c & 32) != 0 ? block.size + (call.b >> 4) % 64 - std::min(block.size, 32u) : size;
        if (block.before != 0 && (extra_ & kShifted) == 0) {
            size = std::min(size, block.size);
        }
        if ((extra_ & kHuge) != 0 && call.c % 4 == 1) {
            size = 0u - 1 - (call.b >> 4) % 64;
        }
        Tell("    realloc(" + Hex(old) + ", " + std::to_string(size) + ")");
        const std::uint32_t address = (call.c & 64) != 0 && !damaged_ ? m_.Guest("realloc", {old, size})
                                                                    : m_.Heap().Reallocate(old, size);
        if (damaged_) {
            if (address != 0) {
                live_.erase(picked);
            }
            return "";
        }
        if (address == 0 && size != 0) {
            // The block stays as it was, and there is room for it to stay in.
            Tell(" = 0");
            return size <= kSize && Room(std::uint64_t{size} + 8 + 15 + 16) ? "realloc found no memory, but there is" : "";
        }
        live_.erase(picked);
        if (size == 0) {
            Tell(" = " + Hex(address));
            freed_.push_back(old);
            return address == 0 ? "" : "realloc to nothing gave a block";
        }
        if (size > kSize) {
            return "realloc gave " + Hex(address) + " for more than the heap has";
        }
        std::string broke = Added(address, size, 0, false);
        if (broke.empty() && !Filled(At(address), std::min(block.usable, size), block.byte)) {
            broke = "realloc lost bytes of the block";
        }
        Fill(address);
        if (address != old) {
            freed_.push_back(old);
        }
        return broke;
    }

    std::string Check() {
        std::uint64_t usable = 0;
        bool shifted = false;
        for (const auto& [address, block] : live_) {
            if (!Filled(At(address), block.usable, block.byte)) {
                return "the bytes of the block at " + Hex(address) + " changed";
            }
            usable += block.usable;
            shifted = shifted || block.before != 0;
        }
        return shifted || usable == m_.Heap().InUse()
                   ? ""
                   : std::to_string(m_.Heap().InUse()) + " bytes count as in use, not " + std::to_string(usable);
    }

    Machine& m_;
    const unsigned extra_;
    std::string* const story_;
    std::map<std::uint32_t, Block> live_;
    std::vector<std::uint32_t> freed_;
    unsigned char next_ = 0;
    bool damaged_ = false;
};

sigjmp_buf g_jump;
volatile std::sig_atomic_t g_replaying = 0;
struct sigaction g_previous[2];

// The heap touched memory outside itself.
void OnFault(int signal, siginfo_t* info, void* context) {
    if (g_replaying != 0) {
        siglongjmp(g_jump, 1);
    }
    const struct sigaction& previous = g_previous[signal == SIGBUS ? 1 : 0];
    if ((previous.sa_flags & SA_SIGINFO) != 0) {
        previous.sa_sigaction(signal, info, context);
        return;
    }
    std::signal(signal, SIG_DFL);
}

std::string g_broke;

std::string Replay(unsigned extra, const std::vector<Call>& calls, std::string* story) {
    Blocks* const blocks = new Blocks(extra, story);
    g_broke.clear();
    g_replaying = 1;
    if (sigsetjmp(g_jump, 1) == 0) {
        g_broke = blocks->Run(calls);
        g_replaying = 0;
        delete blocks;
    } else {
        // The CPU may still be inside the call that faulted.
        g_replaying = 0;
        g_machine = new Machine;
        g_broke = "the heap touched memory outside itself (SIGSEGV)";
    }
    return g_broke;
}

std::string RandomCalls(prop::Random& random, unsigned extra) {
    std::vector<Call> calls(10 + random.Below(70));
    for (Call& call : calls) {
        call.op = random.Below(13);
        call.a = static_cast<std::uint32_t>(random.Next());
        call.b = static_cast<std::uint32_t>(random.Next());
        call.c = static_cast<std::uint32_t>(random.Next());
    }
    if (Replay(extra, calls, nullptr).empty()) {
        return "";
    }
    calls = prop::Shrink(calls, [&](const std::vector<Call>& fewer) { return !Replay(extra, fewer, nullptr).empty(); });
    std::string story;
    const std::string broke = Replay(extra, calls, &story);
    return broke + "\n" + story + "   <- here\n";
}

}  // namespace

int main() {
    armbat::LogSetLevels(armbat::LogLevel::Off, armbat::LogLevel::Off);  // it reports each refused call
    g_machine = new Machine;
    if (!g_machine->ready) {
        std::printf("FAIL the heap's functions are not registered\n");
        return 1;
    }
    struct sigaction action {};
    action.sa_sigaction = OnFault;
    action.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sigaction(SIGSEGV, &action, &g_previous[0]);
    sigaction(SIGBUS, &action, &g_previous[1]);
    const auto check = [](const char* name, std::uint64_t cases, unsigned extra) {
        prop::Check(name, cases, [&](prop::Random& random) { return RandomCalls(random, extra); });
    };
    check("malloc, calloc, realloc, memalign and free against a list of blocks", 4000, kNone);
    check("memalign to 16 bytes is aligned to 16", 300, kSmallAlignment);
    check("memory memalign moved up has its size, and realloc moves it", 500, kShifted);
    check("realloc to almost 4 GiB fails and keeps the block", 300, kHuge);
    check("free of what is not a block changes nothing", 500, kWrongFree);
    check("a write to freed memory does not send the heap outside itself", 3000, kDamage);
    return prop::Finish();
}
