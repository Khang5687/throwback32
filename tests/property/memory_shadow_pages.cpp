// Throwback32 file, GPL-3.0-or-later; see LICENSE.
// The guest's copy of memory that a driver holds too (shadow_pages): any order
// of guest writes, GPU writes, pushes and waits, with the page faults the
// guest's accesses cause, loses no write on either side. One buffer of the
// latest bytes stands beside the two copies. tests/runtime/shadow_pages_test
// has the exact cases, several threads and the speed.
//
// memory_shadow_pages [cache folder] [guest apk folder]: neither is used.
#include <sys/mman.h>
#include <unistd.h>

#include <algorithm>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "property.h"
#include "shadow_pages.h"

namespace {

namespace pages = armbat::shadow_pages;

constexpr std::size_t kMost = 320;  // pages of a buffer at most
const std::size_t kSize = pages::PageSize();

// A write of the guest in the middle of a push: the page of the driver's copy
// at `gate` is closed, so the push stops in its copy there and this runs.
struct Middle {
    std::byte* gate = nullptr;
    std::byte* at = nullptr;  // the guest's byte
    std::byte value{};
} g_middle;

// Installed before the first Track, so the tracker's handler passes on to it
// every fault that is not in a tracked page.
void OnFault(int signal, siginfo_t* info, void*) {
    auto* const address = static_cast<std::byte*>(info->si_addr);
    if (g_middle.gate == nullptr || address < g_middle.gate || address >= g_middle.gate + kSize) {
        std::signal(signal, SIG_DFL);
        return;
    }
    // The guest's write has a fault of its own.
    sigset_t fault;
    sigemptyset(&fault);
    sigaddset(&fault, SIGSEGV);
    pthread_sigmask(SIG_UNBLOCK, &fault, nullptr);
    *const_cast<volatile std::byte*>(g_middle.at) = g_middle.value;
    ::mprotect(g_middle.gate, kSize, PROT_READ | PROT_WRITE);
    g_middle.gate = nullptr;
}

std::byte* Reserve() {
    void* const at = ::mmap(nullptr, (kMost + 1) * kSize, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (at == MAP_FAILED) {
        std::printf("FAIL no memory for the test\n");
        std::exit(1);
    }
    return static_cast<std::byte*>(at);
}

enum Op { kWrite, kRead, kGpu, kPush, kPushAndWrite, kWait, kMark, kTrackAgain };
struct Call {
    std::uint32_t op, a, b, c;
};

// The driver writes only what it may: pages that are marked, that the guest
// has not written since the last push, and before the next wait. The guest
// leaves pages the driver has written alone until that wait. Anything else is
// a race in the app, on a device too.
class Buffers {
public:
    Buffers(prop::Random random, std::string* story) : story_(story) {
        count_ = random.Chance(25) ? 1 + random.Below(4) : 1 + random.Below(90);
        length_ = count_ * kSize - (random.Chance(50) ? random.Below(static_cast<std::uint32_t>(kSize)) : 0);
        truth_.resize(length_);
        tail_.assign(count_ * kSize - length_, std::byte{0x5A});
        for (std::size_t i = 0; i < length_; i += 64) {
            std::memset(&truth_[i], static_cast<int>(random.Next()), std::min<std::size_t>(64, length_ - i));
        }
        ::mprotect(other_, (kMost + 1) * kSize, PROT_READ | PROT_WRITE);
        std::memcpy(other_, truth_.data(), length_);
        std::memset(other_ + length_, 0xC3, (kMost + 1) * kSize - length_);
        ::mprotect(guest_, (kMost + 1) * kSize, PROT_READ | PROT_WRITE);
        std::memset(guest_, 0x5A, (kMost + 1) * kSize);
        marked_.resize(count_);
        for (std::size_t page = 0; page < count_; page += 8) {
            const bool mark = random.Chance(50);
            for (std::size_t i = page; i < std::min(count_, page + 8); ++i) {
                marked_[i] = mark;
            }
        }
        written_.resize(count_);
        gpu_.resize(count_);
        slot_ = pages::Track(guest_, other_, length_, marked_.data());
        Tell("    " + std::to_string(length_) + " bytes, " + std::to_string(count_) + " pages\n");
    }
    ~Buffers() { pages::Untrack(slot_); }
    Buffers(const Buffers&) = delete;
    Buffers& operator=(const Buffers&) = delete;

    // What broke, or "".
    std::string Run(const std::vector<Call>& calls) {
        if (slot_ < 0) {
            return "a buffer cannot be tracked";
        }
        for (const Call& call : calls) {
            const std::string broke = One(call);
            if (!broke.empty()) {
                return broke;
            }
            Tell("\n");
        }
        Tell("    push, wait and read everything");
        pages::Push(slot_);
        std::string broke = CheckOther();
        if (broke.empty()) {
            Wait();
            broke = CheckGuest(0, length_);
        }
        if (broke.empty() && !std::equal(tail_.begin(), tail_.end(), guest_ + length_)) {
            broke = "what the guest has after the buffer changed";
        }
        return broke;
    }

private:
    void Tell(const std::string& text) {
        if (story_ != nullptr) {
            *story_ += text;
        }
    }
    std::string Place(std::size_t at, std::size_t length) const {
        return std::to_string(at) + "+" + std::to_string(length) + " (page " + std::to_string(at / kSize) + ")";
    }

    std::string One(const Call& call) {
        const std::size_t page = call.a % count_;
        std::size_t at = page * kSize + (call.a >> 16) % kSize;
        // A few bytes, or a run of pages.
        std::size_t length = (call.b & 3) != 0 ? 1 + (call.b >> 2) % 64 : (1 + (call.b >> 2) % 40) * kSize;
        at = (call.b & 3) != 0 ? at : page * kSize;
        at = std::min(at, length_ - 1);
        length = std::min(length, length_ - at);
        const auto value = static_cast<std::byte>(call.c);
        switch (call.op) {
        case kWrite: {
            // Up to the first page that is the driver's until the next wait.
            std::size_t end = at;
            while (end < at + length && !gpu_[end / kSize]) {
                end = (end / kSize + 1) * kSize;
            }
            length = std::min(end, at + length) - at;
            if (length == 0) {
                return "";
            }
            Tell("    the guest writes " + Place(at, length));
            for (std::size_t i = at; i < at + length; i = (i / kSize + 1) * kSize) {
                const std::size_t run = std::min((i / kSize + 1) * kSize, at + length) - i;
                std::memset(guest_ + i, static_cast<int>(value), run);
                std::memset(&truth_[i], static_cast<int>(value), run);
                written_[i / kSize] = true;
            }
            return "";
        }
        case kRead:
            Tell("    the guest reads " + Place(at, length));
            return CheckGuest(at, length);
        case kGpu: {
            if (marked_[page] == 0 || written_[page]) {
                return "";
            }
            at = page * kSize + (at % kSize) / 2;
            at = std::min(at, length_ - 1);
            length = std::min({length, length_ - at, (page + 1) * kSize - at});
            Tell("    the GPU writes " + Place(at, length));
            std::memset(other_ + at, static_cast<int>(value), length);
            std::memset(&truth_[at], static_cast<int>(value), length);
            gpu_[page] = true;
            return "";
        }
        case kPush:
            Tell("    push");
            pages::Push(slot_);
            std::fill(written_.begin(), written_.end(), false);
            return CheckOther();
        case kPushAndWrite: {
            // The push stops at the first byte of a page it copies, the guest
            // writes one byte, and the push goes on.
            std::size_t gate = page;
            while (gate < count_ && !written_[gate]) {
                ++gate;
            }
            const std::size_t write = std::min(((call.b >> 8) % count_) * kSize + (call.a >> 16) % kSize, length_ - 1);
            if (gate == count_ || gpu_[write / kSize]) {
                return "";
            }
            Tell("    push, and at page " + std::to_string(gate) + " of it the guest writes " + Place(write, 1));
            g_middle = {other_ + gate * kSize, guest_ + write, value};
            ::mprotect(other_ + gate * kSize, kSize, PROT_NONE);
            pages::Push(slot_);
            std::fill(written_.begin(), written_.end(), false);
            if (g_middle.gate != nullptr) {
                g_middle.gate = nullptr;
                ::mprotect(other_ + gate * kSize, kSize, PROT_READ | PROT_WRITE);
                return "the push did not copy a page the guest wrote";
            }
            truth_[write] = value;
            written_[write / kSize] = true;
            pages::Push(slot_);
            std::fill(written_.begin(), written_.end(), false);
            return CheckOther();
        }
        case kWait:
            Tell("    wait");
            Wait();
            return "";
        case kMark: {
            Tell("    the GPU may write " + Place(at, length));
            pages::Push(slot_);
            std::fill(written_.begin(), written_.end(), false);
            pages::MarkGpuWritable(slot_, at, length);
            for (std::size_t i = at / kSize; i <= (at + length - 1) / kSize; ++i) {
                marked_[i] = 1;
            }
            return "";
        }
        case kTrackAgain:
            if ((call.c & 3) != 0) {
                return "";
            }
            Tell("    track again");
            pages::Push(slot_);
            std::fill(written_.begin(), written_.end(), false);
            Wait();
            {
                const std::string broke = CheckGuest(at, length);
                pages::Untrack(slot_);
                if (!broke.empty()) {
                    return broke;
                }
            }
            // Plain memory again, with what was read still there.
            if (std::memcmp(guest_ + at, &truth_[at], length) != 0) {
                return "a page lost its bytes when tracking ended";
            }
            std::memset(guest_, 0x11, length_);
            slot_ = pages::Track(guest_, other_, length_, marked_.data());
            return slot_ < 0 ? "a buffer cannot be tracked again" : "";
        default:
            return "";
        }
    }

    void Wait() {
        pages::Expire(slot_);
        std::fill(gpu_.begin(), gpu_.end(), false);
    }

    // What the guest reads, but for pages the driver wrote since the last wait.
    std::string CheckGuest(std::size_t at, std::size_t length) {
        for (std::size_t i = at; i < at + length;) {
            const std::size_t end = std::min((i / kSize + 1) * kSize, at + length);
            if (!gpu_[i / kSize] && std::memcmp(guest_ + i, &truth_[i], end - i) != 0) {
                return "the guest does not read the latest bytes of page " + std::to_string(i / kSize);
            }
            i = end;
        }
        return "";
    }
    // After a push the driver's copy is up to date, and nothing after it changed.
    std::string CheckOther() const {
        for (std::size_t i = 0; i < length_; i += kSize) {
            if (std::memcmp(other_ + i, &truth_[i], std::min(kSize, length_ - i)) != 0) {
                return "a write to page " + std::to_string(i / kSize) + " is lost: the driver's copy does not have it";
            }
        }
        return std::all_of(other_ + length_, other_ + (count_ + 1) * kSize, [](std::byte byte) { return byte == std::byte{0xC3}; })
                   ? ""
                   : "a push wrote past the driver's copy";
    }

    static inline std::byte* const guest_ = Reserve();
    static inline std::byte* const other_ = Reserve();
    std::string* const story_;
    std::size_t count_ = 0;
    std::size_t length_ = 0;
    std::vector<std::byte> truth_;  // the latest bytes, whoever wrote them
    std::vector<std::byte> tail_;
    std::vector<std::uint8_t> marked_;  // pages the GPU may write
    std::vector<bool> written_;         // by the guest since the last push
    std::vector<bool> gpu_;             // by the GPU since the last wait
    int slot_ = -1;
};

std::string Writes(prop::Random& random) {
    const prop::Random shape(random.Next());
    std::vector<Call> calls(5 + random.Below(60));
    for (Call& call : calls) {
        static const std::vector<std::uint32_t> kOps = {kWrite, kWrite, kWrite, kRead, kGpu, kGpu, kGpu, kPush,
                                                        kPushAndWrite, kWait, kWait, kMark, kTrackAgain};
        call.op = random.Pick(kOps);
        call.a = static_cast<std::uint32_t>(random.Next());
        call.b = static_cast<std::uint32_t>(random.Next());
        call.c = static_cast<std::uint32_t>(random.Next());
    }
    const auto run = [&](const std::vector<Call>& list, std::string* story) { return Buffers(shape, story).Run(list); };
    if (run(calls, nullptr).empty()) {
        return "";
    }
    calls = prop::Shrink(calls, [&](const std::vector<Call>& fewer) { return !run(fewer, nullptr).empty(); });
    std::string story;
    const std::string broke = run(calls, &story);
    return broke + "\n" + story + "   <- here\n";
}

struct Buffer {
    Buffer(std::size_t count, bool gpu) : guest(Reserve()), other(Reserve()) {
        const std::vector<std::uint8_t> marks(count, gpu ? 1 : 0);
        slot = pages::Track(guest, other, count * kSize, marks.data());
    }
    ~Buffer() {
        pages::Untrack(slot);
        ::munmap(guest, (kMost + 1) * kSize);
        ::munmap(other, (kMost + 1) * kSize);
    }
    Buffer(const Buffer&) = delete;
    Buffer& operator=(const Buffer&) = delete;
    void Touch(std::size_t from, std::size_t to, bool write) {
        for (std::size_t page = from; page < to; ++page) {
            auto* const at = reinterpret_cast<volatile std::uint8_t*>(guest + page * kSize);
            if (write) {
                *at = static_cast<std::uint8_t>(*at + 1);
            } else {
                (void)*at;
            }
        }
    }
    std::byte* guest;
    std::byte* other;
    int slot;
};

// A ring: two regions side by side, each written and pushed by its own submit,
// round after round. A round writes a region with one fault, and pushes no
// page of the other region with it.
std::string Ring(prop::Random& random) {
    const std::size_t first = 1 + random.Below(120);
    const std::size_t second = 1 + random.Below(120);
    Buffer buffer(first + second, false);
    buffer.Touch(0, first + second, false);
    for (int round = 0; round < 2; ++round) {
        buffer.Touch(0, first, true);
        pages::Push(buffer.slot);
        buffer.Touch(first, first + second, true);
        pages::Push(buffer.slot);
    }
    (void)pages::TakeCounters();
    const std::size_t start = random.Below(static_cast<std::uint32_t>(first));
    buffer.Touch(start, first, true);
    const std::size_t pushed = pages::Push(buffer.slot) / kSize;
    const std::uint64_t faults = pages::TakeCounters().write_faults;
    return pushed == first - start && faults == 1
               ? ""
               : "regions of " + std::to_string(first) + " and " + std::to_string(second) + " pages, written again from page " +
                     std::to_string(start) + ": " + std::to_string(pushed) + " pages pushed, " + std::to_string(faults) +
                     " faults";
}

// A page the GPU may write but did not costs the guest no fault after a wait.
std::string Unchanged(prop::Random& random) {
    const std::size_t count = 2 + random.Below(60);
    Buffer buffer(count, true);
    const std::size_t changed = random.Below(static_cast<std::uint32_t>(count));
    // Backwards: a page read ahead with the one before it is not compared.
    for (std::size_t page = count; page > 0; --page) {
        buffer.Touch(page - 1, page, false);
    }
    for (std::uint32_t waits = 1 + random.Below(6); waits > 0; --waits) {
        buffer.other[changed * kSize] ^= std::byte{1};
        (void)pages::TakeCounters();
        pages::Expire(buffer.slot);
        buffer.Touch(0, count, false);
        const std::uint64_t faults = pages::TakeCounters().stale_reads;
        if (faults != 1 || buffer.guest[changed * kSize] != buffer.other[changed * kSize]) {
            return std::to_string(count) + " pages, page " + std::to_string(changed) + " changed: " + std::to_string(faults) +
                   " faults after the wait";
        }
    }
    return "";
}

}  // namespace

int main() {
    struct sigaction action {};
    action.sa_sigaction = OnFault;
    action.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sigaction(SIGSEGV, &action, nullptr);
    prop::Check("no write of the guest or the GPU is lost", 1500, Writes);
    prop::Check("a region written again takes one fault and no page of the next region", 60, Ring);
    prop::Check("a wait keeps the pages the GPU did not change", 60, Unchanged);
    return prop::Finish();
}
