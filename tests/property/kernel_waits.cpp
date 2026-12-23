// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// Waiting and time as a 32-bit guest sees them: epoll, poll, select, timers and
// clocks answer what the machine's own kernel answers a 32-bit program that
// makes the same call (kernel_guest.h). Every wait here is over at once: its
// descriptor is ready, or its time is at most a millisecond.
#include "kernel_guest.h"

#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/time.h>

#include <algorithm>

using kernel_guest::Both;
using kernel_guest::g_story;
using kernel_guest::kData;
using kernel_guest::kHole;
using kernel_guest::Text;

namespace {

Both& Sides() {
    static Both both;
    return both;
}

std::uint32_t Read32(const void* bytes, std::uint32_t index = 0) {
    std::uint32_t value = 0;
    std::memcpy(&value, static_cast<const char*>(bytes) + index * 4, sizeof(value));
    return value;
}

// Two epoll sets, one of each side, watch the same descriptors.
std::string Epoll(prop::Random& random) {
    Both& both = Sides();
    both.Fill(random);
    std::string& story = g_story;
    story.clear();
    std::string broke;
    const std::uint32_t argument = random.Chance(80) ? 0 : random.Below(4);
    const bool flags = random.Chance(50);
    const std::int32_t ours = both.guest.Call(flags ? 357 : 250, {flags ? argument : argument + 1});
    const std::int32_t theirs = flags ? both.host.Call(329, {argument}) : both.host.Call(254, {argument + 1});
    if ((ours < 0 || theirs < 0) && ours != theirs) {
        broke = Text(" epoll_create1(%u) gave %d, not %d", argument, ours, theirs);
    }
    int fds[4];
    for (int& fd : fds) {
        fd = ::eventfd(random.Below(2), EFD_NONBLOCK | EFD_CLOEXEC);
    }
    const auto name = [&](std::uint32_t index) { return static_cast<std::uint32_t>(index < 4 ? fds[index] : 9999); };
    for (std::uint32_t step = 0; step < 14 && broke.empty() && ours >= 0; ++step) {
        const std::uint32_t kind = random.Below(10);
        const std::uint32_t index = random.Below(random.Chance(90) ? 4 : 5);
        if (kind < 5) {
            const std::uint32_t op = random.Chance(5) ? random.Below(6) : 1 + random.Below(3);
            const std::uint32_t events = random.Pick(std::vector<std::uint32_t>{
                EPOLLIN, EPOLLOUT, EPOLLIN | EPOLLOUT, 0, EPOLLIN | EPOLLET, EPOLLIN | EPOLLONESHOT});
            const std::uint32_t data[2] = {random.Word(), random.Word()};
            // DEL needs no event and may have any pointer; the others need one.
            const std::uint32_t at = random.Chance(op == EPOLL_CTL_DEL ? 50 : 5) ? (random.Chance(50) ? 0 : kHole) : kData;
            // ARM's structure has a hole before the 8 bytes of data, the x86 one has none.
            const std::uint32_t arm[4] = {events, random.Word(), data[0], data[1]};
            const std::uint32_t packed[3] = {events, data[0], data[1]};
            std::memcpy(both.guest.At(kData), arm, sizeof(arm));
            std::memcpy(both.host.At(kData), packed, sizeof(packed));
            const std::int32_t got = both.guest.Call(251, {std::uint32_t(ours), op, name(index), at});
            const std::int32_t want = both.host.Call(255, {std::uint32_t(theirs), op, name(index), at});
            story += Text(" epoll_ctl(%u, #%u, events %#x at %#x) = %d;", op, index, events, at, got);
            broke = got == want ? "" : Text("it should be %d", want);
        } else if (kind < 7 && index < 4) {
            const std::uint64_t one = 1;
            std::uint64_t count = 0;
            if (kind == 5) {
                static_cast<void>(::write(fds[index], &one, sizeof(one)));
            } else {
                static_cast<void>(::read(fds[index], &count, sizeof(count)));
            }
            story += Text(" %s #%u;", kind == 5 ? "raise" : "drain", index);
        } else {
            // A count above what the container asks the host for at once, too.
            const std::uint32_t most = random.Pick(std::vector<std::uint32_t>{1, 2, 3, 8, 64, 4096, 5000, 100000, 0, 0xFFFFFFFF});
            const bool masked = random.Chance(40);
            const std::int32_t got = masked ? both.guest.Call(346, {std::uint32_t(ours), kData, most, 0, 0, 8})
                                            : both.guest.Call(252, {std::uint32_t(ours), kData, most, 0});
            const std::int32_t want = masked ? both.host.Call(319, {std::uint32_t(theirs), kData, most, 0, 0, 8})
                                             : both.host.Call(256, {std::uint32_t(theirs), kData, most, 0});
            story += Text(" epoll_%swait(%d) = %d;", masked ? "p" : "", static_cast<int>(most), got);
            broke = got == want ? "" : Text("it should be %d", want);
            for (std::int32_t i = 0; i < got && broke.empty(); ++i) {
                const void* const mine = both.guest.At(kData + static_cast<std::uint32_t>(i) * 16);
                const void* const other = both.host.At(kData + static_cast<std::uint32_t>(i) * 12);
                if (Read32(mine) != Read32(other) || Read32(mine, 2) != Read32(other, 1) || Read32(mine, 3) != Read32(other, 2)) {
                    broke = Text("event %d is %#x with %08x%08x, not %#x with %08x%08x", i, Read32(mine), Read32(mine, 3),
                                 Read32(mine, 2), Read32(other), Read32(other, 2), Read32(other, 1));
                }
            }
        }
    }
    for (const int fd : fds) {
        ::close(fd);
    }
    if (ours >= 0) {
        both.guest.Call(6, {std::uint32_t(ours)});
        ::close(theirs);
    }
    return broke.empty() ? "" : story + " " + broke;
}

// The wait is told, both sides make it, and what each has left of the time is
// judged apart from the rest of the memory.
constexpr std::uint32_t kSets = kData;             // three fd sets, 0x100 apart, or the pollfds
constexpr std::uint32_t kTimeout = kData + 0x400;
constexpr std::uint32_t kMask = kData + 0x500;     // pselect6's {mask, size}

std::string Waits(prop::Random& random) {
    Both& both = Sides();
    both.Fill(random);
    std::string& story = g_story;
    // An eventfd that is readable, one that is not, a number far up, a closed one.
    int fds[4];
    fds[0] = ::eventfd(1, EFD_CLOEXEC);
    fds[1] = ::eventfd(0, EFD_CLOEXEC);
    fds[2] = ::fcntl(fds[1], F_DUPFD_CLOEXEC, 200 + random.Below(300));
    fds[3] = 900;
    const bool ready = random.Chance(50);  // the first is waited for, so any time will do
    const std::uint32_t form = random.Below(4);
    static const char* const kForms[] = {"poll", "ppoll", "select", "pselect6"};
    const bool polls = form < 2;
    std::uint32_t count = 0;
    std::string told;
    if (polls) {
        count = random.Below(6) + (ready ? 1 : 0);
        for (std::uint32_t i = 0; i < count; ++i) {
            const int fd = ready && i == 0 ? fds[0] : random.Chance(10) ? -1 : fds[random.Below(4)];
            const std::uint32_t events = ready && i == 0 ? 1 : random.Below(0x800);
            both.Word(kSets + i * 8, static_cast<std::uint32_t>(fd));
            both.Word(kSets + i * 8 + 4, events | random.Word() << 16);
            told += Text(" %d:%#x", fd, events);
        }
    } else {
        std::uint32_t sets[3][32] = {};
        int highest = 0;
        for (std::uint32_t i = 0; i < 8; ++i) {
            const std::uint32_t set = ready && i == 0 ? 0 : random.Below(3);
            const int fd = ready && i == 0 ? fds[0] : fds[random.Below(random.Chance(5) ? 4 : 3)];
            if (random.Chance(ready && i == 0 ? 100 : 40)) {
                sets[set][fd / 32] |= 1u << (fd % 32);
                highest = std::max(highest, fd);
                told += Text(" %d:%d", set, fd);
            }
        }
        for (std::uint32_t set = 0; set < 3; ++set) {
            both.Put(kSets + set * 0x100, sets[set], sizeof(sets[set]));
        }
        count = static_cast<std::uint32_t>(highest) + 1;
        if (!ready && random.Chance(20)) {
            count = random.Chance(50) ? 0xFFFFFFFF : random.Below(1025);
        }
    }
    // The time: none only when something is ready.
    const std::uint32_t second = form == 2 ? 1000000 : 1000000000;
    std::uint32_t time[2] = {0, ready ? random.Below(second) : random.Below(second / 1000)};
    time[0] = ready ? random.Below(1000) : 0;
    if (random.Chance(10)) {
        time[random.Below(2)] = 0x80000000u | random.Word();
    } else if (ready && random.Chance(10)) {
        time[1] = second + random.Below(1000000000);
    }
    both.Put(kTimeout, time, sizeof(time));
    const std::uint32_t timeout = ready && random.Chance(20) ? 0 : random.Chance(3) ? kHole - 4 : kTimeout;
    story = Text(" %s(%d, {%d, %d} at %#x), watched:", kForms[form], static_cast<int>(count), static_cast<int>(time[0]),
                 static_cast<int>(time[1]), timeout) + told;
    std::pair<std::int32_t, std::int32_t> got;
    if (form == 0) {
        got = both.Ask(168, 168, {kSets, count, ready ? time[1] >> 1 : random.Below(2)});
    } else if (form == 1) {
        got = both.Ask(336, 309, {kSets, count, timeout, 0, 8});
    } else {
        std::uint32_t at[3];
        for (std::uint32_t set = 0; set < 3; ++set) {
            at[set] = (set != 0 || !ready) && random.Chance(20) ? 0 : kSets + set * 0x100;
        }
        const std::uint32_t pair[2] = {0, 8};
        both.Put(kMask, pair, sizeof(pair));
        const std::uint32_t mask = random.Chance(50) ? kMask : 0;
        got = form == 2 ? both.Ask(142, 142, {count, at[0], at[1], at[2], timeout})
                        : both.Ask(335, 308, {count, at[0], at[1], at[2], timeout, mask});
    }
    for (int i = 0; i < 3; ++i) {
        ::close(fds[i]);
    }
    if (got.first != got.second) {
        return story + Text(" gave %d, not %d", got.first, got.second);
    }
    if (form != 0 && timeout == kTimeout) {
        // A clock ran between the two: the time left is compared to the second.
        std::int64_t left[2];
        for (int side = 0; side < 2; ++side) {
            const void* const bytes = side == 0 ? both.guest.At(kTimeout) : both.host.At(kTimeout);
            left[side] = std::int64_t{static_cast<std::int32_t>(Read32(bytes))} * second + static_cast<std::int32_t>(Read32(bytes, 1));
        }
        // A wait that took any time at all leaves less than it was given.
        const std::int64_t given = std::int64_t{static_cast<std::int32_t>(time[0])} * second + static_cast<std::int32_t>(time[1]);
        if (std::abs(left[0] - left[1]) > second * std::int64_t{5} ||
            (got.first >= 0 && (left[0] == given) != (left[1] == given))) {
            return story + Text(" left %lld of the time, not %lld", static_cast<long long>(left[0]), static_cast<long long>(left[1]));
        }
        both.Put(kTimeout, time, sizeof(time));
    }
    const std::uint32_t differs = both.Differs();
    return differs == 0 ? "" : story + Text(": the memory differs at %#x", differs);
}

std::int64_t Whole(const void* bytes, std::uint32_t index, std::int64_t second) {
    return std::int64_t{static_cast<std::int32_t>(Read32(bytes, index))} * second + static_cast<std::int32_t>(Read32(bytes, index + 1));
}

// A {interval, time left} pair a call wrote on each side: the interval equal,
// the time left to within five seconds. Then the two are made one.
std::string SameTimer(std::uint32_t at, std::int64_t second) {
    Both& both = Sides();
    const void* const ours = both.guest.At(at);
    const void* const theirs = both.host.At(at);
    std::string broke;
    if (Whole(ours, 0, second) != Whole(theirs, 0, second)) {
        broke = Text("the interval is %lld, not %lld", static_cast<long long>(Whole(ours, 0, second)),
                     static_cast<long long>(Whole(theirs, 0, second)));
    } else if (std::abs(Whole(ours, 2, second) - Whole(theirs, 2, second)) > 5 * second ||
               (Whole(ours, 2, second) == 0) != (Whole(theirs, 2, second) == 0)) {
        broke = Text("the time left is %lld, not %lld", static_cast<long long>(Whole(ours, 2, second)),
                     static_cast<long long>(Whole(theirs, 2, second)));
    }
    std::memcpy(both.guest.At(at), theirs, 16);
    return broke;
}

// Timers of a descriptor and of the process, none of which runs out in the test.
std::string Timers(prop::Random& random) {
    Both& both = Sides();
    both.Fill(random);
    std::string& story = g_story;
    std::string broke;
    const bool descriptor = random.Chance(60);
    const std::int64_t second = descriptor ? 1000000000 : 1000000;
    const std::uint32_t clock = random.Pick(std::vector<std::uint32_t>{0, 1, 1, 7, 2, 77});
    const std::uint32_t flags = random.Pick(std::vector<std::uint32_t>{0, 0x800, 0x80000, 0x80800, 1});
    std::uint32_t ours = random.Below(3);
    std::uint32_t theirs = ours;
    story = Text(" timer %u:", ours);
    if (descriptor) {
        ours = static_cast<std::uint32_t>(both.guest.Call(350, {clock, flags}));
        theirs = static_cast<std::uint32_t>(both.host.Call(322, {clock, flags}));
        story = Text(" timerfd_create(%u, %#x) = %d;", clock, flags, static_cast<int>(ours));
        if (static_cast<std::int32_t>(ours) < 0 || static_cast<std::int32_t>(theirs) < 0) {
            return ours == theirs ? "" : story + Text(" it should be %d", static_cast<int>(theirs));
        }
        if (::fcntl(static_cast<int>(ours), F_GETFL) != ::fcntl(static_cast<int>(theirs), F_GETFL) ||
            ::fcntl(static_cast<int>(ours), F_GETFD) != ::fcntl(static_cast<int>(theirs), F_GETFD)) {
            broke = "its flags are others";
        }
    } else {
        // Both start from no timer.
        both.Put(kData, "\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0", 16);
        both.Ask(104, 104, {ours, kData, 0});
    }
    for (std::uint32_t step = 0; step < 6 && broke.empty(); ++step) {
        std::uint32_t time[4] = {random.Below(2000), random.Below(static_cast<std::uint32_t>(second)), 100 + random.Below(2000000),
                                 random.Below(static_cast<std::uint32_t>(second))};
        if (random.Chance(20)) {
            time[2] = time[3] = 0;  // disarm
        }
        if (random.Chance(15)) {
            time[random.Below(4)] = random.Chance(50) ? 0x80000000u | random.Word() : static_cast<std::uint32_t>(second) + random.Below(5);
        }
        both.Put(kData, time, sizeof(time));
        const std::uint32_t old = random.Chance(40) ? 0 : random.Chance(5) ? kHole : kData + 0x100;
        const std::uint32_t value = random.Chance(4) ? kHole - 8 : kData;
        const bool sets = random.Chance(60);
        const std::uint32_t at = sets ? old : kData + 0x100;
        std::int32_t got = 0;
        std::int32_t want = 0;
        if (sets) {
            story += Text(" set {%d.%d, %d.%d} at %#x, old %#x", static_cast<int>(time[0]), static_cast<int>(time[1]),
                          static_cast<int>(time[2]), static_cast<int>(time[3]), value, old);
            got = descriptor ? both.guest.Call(353, {ours, 0, value, old}) : both.guest.Call(104, {ours, value, old});
            want = descriptor ? both.host.Call(325, {theirs, 0, value, old}) : both.host.Call(104, {theirs, value, old});
        } else {
            story += " get";
            got = descriptor ? both.guest.Call(354, {ours, at}) : both.guest.Call(105, {ours, at});
            want = descriptor ? both.host.Call(326, {theirs, at}) : both.host.Call(105, {theirs, at});
        }
        story += Text(" = %d;", got);
        if (got != want) {
            broke = Text("it should be %d", want);
        } else if (got == 0 && at != 0) {
            broke = SameTimer(at, second);
        }
        if (const std::uint32_t differs = both.Differs(); broke.empty() && differs != 0) {
            broke = Text("the memory differs at %#x", differs);
        }
    }
    if (descriptor) {
        const std::int32_t closed = both.guest.Call(6, {ours});
        ::close(static_cast<int>(theirs));
        broke = broke.empty() && closed != 0 ? Text("the guest cannot close it: %d", closed) : broke;
    } else {
        both.Put(kData, "\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0", 16);
        both.guest.Call(104, {ours, kData, 0});
        both.host.Call(104, {theirs, kData, 0});
    }
    return broke.empty() ? "" : story + " " + broke;
}

// The time of a clock lies between two readings of the reference around it.
std::string Clocks(prop::Random& random) {
    Both& both = Sides();
    both.Fill(random);
    const std::uint32_t self = static_cast<std::uint32_t>(::getpid());
    // The clocks by number, and the CPU clock of a process or a thread by its id.
    const std::uint32_t clock = random.Pick(std::vector<std::uint32_t>{0, 1, 2, 3, 4, 5, 6, 7, 11, 99, ~self << 3 | 2, ~self << 3 | 6,
                                                                       ~0u << 3 | 2, ~0x3FFFFFu << 3 | 2});
    const std::uint32_t at = random.Chance(5) ? kHole - 4 : random.Chance(5) ? 0 : kData + 8;
    const std::uint32_t form = random.Below(5);
    std::string& story = g_story;
    if (form == 0) {
        story = Text(" clock_getres(%#x, %#x)", clock, at);
        const auto [got, want] = both.Ask(264, 266, {clock, at});
        // With no such clock and no such memory, either is a fair error.
        if (got != want && !(at != kData + 8 && got < 0 && want < 0)) {
            return story + Text(" gave %d, not %d", got, want);
        }
        return got == 0 && both.Differs() != 0 ? story + ": the answer differs" : "";
    }
    if (form == 1) {
        // A sleep of nothing, of a moment, until the past, or of no valid time.
        std::uint32_t time[2] = {0, random.Below(2) * random.Below(20000)};
        if (random.Chance(30)) {
            time[random.Below(2)] = random.Chance(50) ? 0x80000000u | random.Word() : 0;
        }
        if (random.Chance(15)) {
            time[1] = 1000000000 + random.Below(1000);
        }
        both.Put(kData, time, sizeof(time));
        const std::uint32_t absolute = random.Chance(30) ? 1 : 0;
        const bool plain = random.Chance(40);
        const std::uint32_t request = random.Chance(5) ? kHole - 4 : kData;
        const std::uint32_t rest = random.Chance(50) ? 0 : kData + 0x100;
        story = plain ? Text(" nanosleep({%d, %d} at %#x)", static_cast<int>(time[0]), static_cast<int>(time[1]), request)
                      : Text(" clock_nanosleep(%#x, %u, {%d, %d} at %#x)", clock, absolute, static_cast<int>(time[0]),
                             static_cast<int>(time[1]), request);
        // A CPU clock moves only while its owner runs: no waiting on one. The
        // thread's own both libcs refuse with EINVAL, not the kernel's error.
        if (!plain && (clock == 3 || (time[1] != 0 && time[0] == 0 && (clock == 2 || clock > 99)))) {
            return "";
        }
        const auto [got, want] = plain ? both.Ask(162, 162, {request, rest}) : both.Ask(265, 267, {clock, absolute, request, rest});
        if (got != want && !(request != kData && got < 0 && want < 0)) {
            return story + Text(" gave %d, not %d", got, want);
        }
        return both.Differs() != 0 ? story + ": the memory differs" : "";
    }
    if (form == 2) {
        // gettimeofday: the time, the zone, either or neither.
        const std::uint32_t zone = random.Chance(50) ? 0 : random.Chance(10) ? kHole - 4 : kData + 0x100;
        story = Text(" gettimeofday(%#x, %#x)", at, zone);
        both.host.Call(78, {kData + 0x200, 0});
        const std::int64_t before = Whole(both.host.At(kData + 0x200), 0, 1000000);
        const std::int32_t got = both.guest.Call(78, {at, zone});
        const std::int32_t want = both.host.Call(78, {at, zone});
        both.host.Call(78, {kData + 0x200, 0});
        const std::int64_t after = Whole(both.host.At(kData + 0x200), 0, 1000000);
        if (got != want) {
            return story + Text(" gave %d, not %d", got, want);
        }
        if (got == 0 && at != 0) {
            const std::int64_t time = Whole(both.guest.At(at), 0, 1000000);
            if (time < before || time > after) {
                return story + Text(" says %lld, not %lld", static_cast<long long>(time), static_cast<long long>(before));
            }
        }
        if (got == 0 && zone != 0 && std::memcmp(both.guest.At(zone), both.host.At(zone), 8) != 0) {
            return story + Text(": the zone is %#x, not %#x", Read32(both.guest.At(zone)), Read32(both.host.At(zone)));
        }
        return "";
    }
    story = Text(" clock_gettime(%#x, %#x)", clock, at);
    std::int64_t around[2] = {0, 0};
    const auto host = [&] {
        both.host.Call(265, {clock, kData + 0x200});
        return Whole(both.host.At(kData + 0x200), 0, 1000000000);
    };
    around[0] = host();
    const std::int32_t got = both.guest.Call(263, {clock, at});
    const std::int32_t want = both.host.Call(265, {clock, at});
    around[1] = host();
    if (got != want && !(at != kData + 8 && got < 0 && want < 0)) {
        return story + Text(" gave %d, not %d", got, want);
    }
    if (got == 0) {
        const std::int64_t time = Whole(both.guest.At(at), 0, 1000000000);
        if (time < around[0] || time > around[1]) {
            return story + Text(" says %lld, not %lld", static_cast<long long>(time), static_cast<long long>(around[0]));
        }
    }
    return "";
}

}  // namespace

int main() {
    if (!Sides().host.Ready()) {
        std::printf("SKIP waits and time: this kernel runs no 32-bit program to compare with\n");
        return 0;
    }
    prop::Check("epoll", 3000, Epoll);
    prop::Check("poll and select", 3000, Waits);
    prop::Check("timers", 2000, Timers);
    prop::Check("clocks and sleeps", 3000, Clocks);
    return prop::Finish();
}
