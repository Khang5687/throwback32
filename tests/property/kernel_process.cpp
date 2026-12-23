// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// What the kernel tells a 32-bit guest about its own process, its devices and
// its shared memory: the answers a 32-bit program gets from the machine's own
// kernel (kernel_guest.h) where it has the same thing, a small model where
// Android's kernel has something of its own (/dev/ashmem).
#include "kernel_guest.h"

#include "armbat/a32_machine.h"
#include "armbat/guest_pthread.h"

#include <linux/sockios.h>
#include <net/if.h>
#include <sys/eventfd.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/syscall.h>

#include <algorithm>
#include <cerrno>
#include <condition_variable>
#include <mutex>
#include <optional>
#include <set>
#include <thread>

using kernel_guest::Both;
using kernel_guest::g_story;
using kernel_guest::kAfter;
using kernel_guest::kData;
using kernel_guest::kHole;
using kernel_guest::Text;

namespace {

Both& Sides() {
    static Both both;
    return both;
}

std::uint32_t Read32(const void* bytes) {
    std::uint32_t value = 0;
    std::memcpy(&value, bytes, sizeof(value));
    return value;
}

// Calls that only ask, or set what is set already: any pointer, any id.
std::string Questions(prop::Random& random) {
    Both& both = Sides();
    both.Fill(random);
    const auto self = static_cast<std::uint32_t>(::getpid());
    const std::uint32_t id = random.Pick(std::vector<std::uint32_t>{0, 0, self, 0xFFFFFFFF, 99999999});
    const std::uint32_t at = random.Chance(8) ? kHole : random.Chance(8) ? 0 : kData + 4 * random.Below(8);
    const std::uint32_t small = random.Below(20);
    // The container keeps every guest thread at the ordinary policy and says so
    // for any thread, so only the policies without a priority are asked about.
    const std::uint32_t policy = random.Below(2) * 3;
    const std::uint32_t own = random.Chance(50) ? 0 : self;
    struct Question {
        const char* name;
        std::uint32_t arm;
        std::uint32_t x86;
        std::vector<std::uint32_t> args;
    };
    const std::uint32_t nice = static_cast<std::uint32_t>(::getpriority(PRIO_PROCESS, 0));
    const std::vector<Question> questions = {
        {"getpgrp", 65, 65, {}},
        {"getpgid", 132, 132, {id}},
        {"getsid", 147, 147, {id}},
        {"setpgid", 57, 57, {id == 0 || id == self ? 99999999 : id, 0}},
        {"getpriority", 96, 96, {random.Below(4), id}},
        {"setpriority", 97, 97, {random.Below(5), id == 0xFFFFFFFF ? 0 : id, nice}},
        {"sched_getparam", 155, 155, {own, at}},
        {"sched_getscheduler", 157, 157, {own}},
        {"sched_get_priority_max", 159, 159, {policy}},
        {"sched_get_priority_min", 160, 160, {policy}},
        {"sched_rr_get_interval", 161, 161, {own, at}},
        {"ugetrlimit", 191, 191, {small, at}},
        {"prlimit64", 369, 340, {0, small, 0, at}},
        {"getrandom", 384, 355, {kData, random.Below(3) * 4, random.Below(random.Chance(80) ? 4 : 20)}},
    };
    const Question& ask = random.Pick(questions);
    std::uint32_t args[6] = {};
    std::string& story = g_story;
    story = Text(" %s(", ask.name);
    for (std::size_t i = 0; i < ask.args.size(); ++i) {
        args[i] = ask.args[i];
        story += Text("%s%#x", i == 0 ? "" : ", ", args[i]);
    }
    story += ")";
    // The ARM stub puts junk in the registers past the call's own.
    std::pair<std::int32_t, std::int32_t> got;
    switch (ask.args.size()) {
    case 0: got = both.Ask(ask.arm, ask.x86, {}); break;
    case 1: got = both.Ask(ask.arm, ask.x86, {args[0]}); break;
    case 2: got = both.Ask(ask.arm, ask.x86, {args[0], args[1]}); break;
    case 3: got = both.Ask(ask.arm, ask.x86, {args[0], args[1], args[2]}); break;
    default: got = both.Ask(ask.arm, ask.x86, {args[0], args[1], args[2], args[3]}); break;
    }
    // No such limit and no such memory: either is a fair error.
    const bool two = (ask.arm == 191 || ask.arm == 369) && small > 15 && (at == 0 || at == kHole);
    if (got.first != got.second && !(two && got.first < 0 && got.second < 0)) {
        return story + Text(" gave %d, not %d", got.first, got.second);
    }
    if (ask.arm == 384 && got.first > 0) {
        std::memcpy(both.guest.At(kData), both.host.At(kData), static_cast<std::size_t>(got.first));
    }
    const std::uint32_t differs = both.Differs();
    return differs == 0 ? "" : story + Text(": the memory differs at %#x: %#x, not %#x", differs,
                                            Read32(both.guest.At(differs & ~3u)), Read32(both.host.At(differs & ~3u)));
}

// What a program asks a descriptor's driver, struct ifreq in its 32 bytes.
std::string DeviceQuestions(prop::Random& random) {
    Both& both = Sides();
    both.Fill(random);
    int pipe[2] = {-1, -1};
    static_cast<void>(::pipe2(pipe, O_CLOEXEC));
    const std::string waiting(random.Below(100), 'w');
    static_cast<void>(::write(pipe[1], waiting.data(), waiting.size()));
    const int socket = ::socket(random.Chance(70) ? AF_INET : AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    const int urandom = ::open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    const int fd = random.Pick(std::vector<int>{pipe[0], socket, socket, socket, urandom, 999});
    struct Request {
        const char* name;
        std::uint32_t number;
    };
    const Request request = random.Pick(std::vector<Request>{
        {"FIONREAD", 0x541B}, {"FIONBIO", 0x5421}, {"SIOCGIFADDR", SIOCGIFADDR}, {"SIOCGIFBRDADDR", SIOCGIFBRDADDR},
        {"SIOCGIFNETMASK", SIOCGIFNETMASK}, {"SIOCGIFMTU", SIOCGIFMTU}, {"SIOCGIFHWADDR", SIOCGIFHWADDR},
        {"SIOCGIFINDEX", SIOCGIFINDEX}, {"SIOCGIFFLAGS", SIOCGIFFLAGS}, {"RNDGETENTCNT", 0x80045200}, {"TCGETS", 0x5401},
        {"FIOCLEX", 0x5451}, {"FIONCLEX", 0x5450}});
    ::fcntl(fd, F_SETFD, random.Chance(50) ? FD_CLOEXEC : 0);
    const std::uint32_t at = random.Chance(5) ? kHole : kData + 4 * random.Below(8);
    char name[IFNAMSIZ] = "lo";
    if (random.Chance(25)) {
        std::snprintf(name, sizeof(name), "none%u", random.Below(100));
    }
    if (at != kHole) {
        if (request.number >= 0x8900 && request.number < 0x9000) {
            both.Put(at, name, sizeof(name));
        } else {
            both.Word(at, random.Below(2));
        }
    }
    g_story = Text(" ioctl(%s, %s, %#x) with \"%s\"",
                   fd == pipe[0] ? "a pipe" : fd == socket ? "a socket" : fd == urandom ? "/dev/urandom" : "nothing", request.name, at, name);
    std::string broke;
    const std::int32_t got = both.guest.Call(54, {std::uint32_t(fd), request.number, at});
    const int ours = ::fcntl(fd, F_GETFL);
    const int closes = ::fcntl(fd, F_GETFD);
    if (fd != 999) {
        ::fcntl(fd, F_SETFL, ours & ~O_NONBLOCK);
    }
    const std::int32_t want = both.host.Call(54, {std::uint32_t(fd), request.number, at});
    // The random device refuses a request it does not know with an error of its
    // own; the container answers with the one every other device gives. A wrong
    // request with no memory to answer in has two errors to choose from.
    if (got != want && !((fd == urandom || at == kHole) && got < 0 && want < 0)) {
        broke = Text(" gave %d, not %d", got, want);
    } else if ((request.number == 0x5421 && ours != ::fcntl(fd, F_GETFL)) || closes != ::fcntl(fd, F_GETFD)) {
        broke = " did not set what it should";
    } else if (const std::uint32_t differs = both.Differs(); differs != 0) {
        broke = Text(": the memory differs at %#x", differs);
    }
    for (const int open : {pipe[0], pipe[1], socket, urandom}) {
        ::close(open);
    }
    return broke.empty() ? "" : g_story + broke;
}

// A guest thread's name is its host thread's: what either sets, the other reads.
std::string ThreadName(prop::Random& random) {
    Both& both = Sides();
    both.Fill(random);
    std::string name;
    for (std::uint32_t left = random.Below(24); left != 0; --left) {
        name += static_cast<char>('!' + random.Below(90));
    }
    const std::uint32_t from = random.Chance(5) ? kHole : random.Chance(10) ? kHole - random.Below(20) : kData + random.Below(8);
    if (from + name.size() < kHole) {
        both.Put(from, name.c_str(), name.size() + 1);
    }
    const std::uint32_t to = random.Chance(5) ? kHole - random.Below(16) : kData + 0x100 + random.Below(8);
    const std::int32_t set = both.guest.Call(172, {PR_SET_NAME, from});
    char seen[16] = {};
    ::prctl(PR_GET_NAME, seen);
    const std::string story = Text(" prctl(PR_SET_NAME, %#x \"%s\") = %d; PR_GET_NAME at %#x", from, name.c_str(), set, to);
    const std::string before = seen;
    const std::int32_t want = both.host.Call(172, {PR_SET_NAME, from});
    ::prctl(PR_GET_NAME, seen);
    if (set != want || before != seen) {
        return story + Text(": the thread is \"%s\", not \"%s\" (%d)", before.c_str(), seen, want);
    }
    const auto [got, wanted] = both.Ask(172, 172, {PR_GET_NAME, to});
    if (got != wanted) {
        return story + Text(" gave %d, not %d", got, wanted);
    }
    return got == 0 && both.Differs() != 0 ? story + ": the name read differs" : "";
}

// process_vm_readv of the guest's own memory in any pieces, holes among them.
std::string ReadsItself(prop::Random& random) {
    Both& both = Sides();
    both.Fill(random);
    constexpr std::uint32_t kLocal = kData;
    constexpr std::uint32_t kRemote = kData + 0x100;
    std::string& story = g_story;
    story = " process_vm_readv";
    std::uint32_t counts[2];
    for (int side = 0; side < 2; ++side) {
        counts[side] = random.Below(5);
        story += side == 0 ? " into" : " from";
        for (std::uint32_t i = 0; i < counts[side]; ++i) {
            const std::uint32_t length = random.Chance(15) ? 0 : random.Below(random.Chance(20) ? 6000 : 80);
            std::uint32_t at = kData + (side == 0 ? 0x400 : 0x8000) + random.Below(0x4000);
            if (random.Chance(8)) {
                at = kHole - random.Below(60);
            }
            both.Word((side == 0 ? kLocal : kRemote) + i * 8, at);
            both.Word((side == 0 ? kLocal : kRemote) + i * 8 + 4, length);
            story += Text(" %u at %#x", length, at);
        }
    }
    const std::uint32_t pid = random.Chance(95) ? static_cast<std::uint32_t>(::getpid()) : 99999999;
    const std::uint32_t flags = random.Chance(95) ? 0 : 1;
    const auto [got, want] = both.Ask(376, 347, {pid, kLocal, counts[0], kRemote, counts[1], flags});
    if (got != want) {
        return story + Text(" gave %d, not %d", got, want);
    }
    const std::uint32_t differs = both.Differs();
    return differs == 0 ? "" : story + Text(": the memory differs at %#x", differs);
}

// A descriptor of shared memory: what kind it is, through each way to it.
struct Region {
    std::uint32_t fd;
    bool ashmem;
    std::uint32_t object;
};

// /dev/ashmem against its driver's rules: a character device whose size is set
// once and read by GET_SIZE, the same through every descriptor of it, while a
// memfd or a plain file answers none of its requests.
std::string Ashmem(prop::Random& random) {
    Both& both = Sides();
    both.Fill(random);
    constexpr std::uint32_t kPath = kData;
    constexpr std::uint32_t kStat = kData + 0x200;
    std::vector<Region> regions;
    std::vector<std::uint32_t> sizes;  // by object
    std::string& story = g_story;
    story.clear();
    std::string broke;
    const auto expect = [&](const std::string& told, std::int32_t got, std::int32_t want) {
        story += " " + told + Text(" = %d;", got);
        if (got != want) {
            broke = Text("it should be %d", want);
        }
    };
    const std::uint32_t steps = 2 + random.Below(14);
    for (std::uint32_t step = 0; step < steps && broke.empty(); ++step) {
        const std::uint32_t op = regions.empty() ? 0 : random.Below(10);
        if (op == 0) {
            // The device, its name with a boot id behind it, or something else.
            const std::uint32_t kind = random.Below(6);
            std::string path = kind < 3 ? "/dev/ashmem" : kind == 3 ? "/dev/ashmem3f2c8d1e-1111" : kind == 4 ? "ashmem" : "/dev/zero";
            both.Put(kPath, path.c_str(), path.size() + 1);
            const std::int32_t fd = kind == 4 ? both.guest.Call(385, {kPath, 0}) : both.guest.Call(5, {kPath, 2, 0});
            story += Text(" %s(%s) = %d;", kind == 4 ? "memfd_create" : "open", path.c_str(), fd);
            if (fd < 0) {
                broke = "it cannot be opened";
                break;
            }
            regions.push_back({static_cast<std::uint32_t>(fd), kind < 4, static_cast<std::uint32_t>(sizes.size())});
            sizes.push_back(0);
            continue;
        }
        const std::size_t index = random.Below(static_cast<std::uint32_t>(regions.size()));
        const Region region = regions[index];
        std::uint32_t& size = sizes[region.object];
        const std::int32_t refused = -ENOTTY;
        const std::string on = Text("#%u ", region.fd);
        if (op == 1) {
            const std::int32_t fd = both.guest.Call(41, {region.fd});
            story += Text(" dup(#%u) = %d;", region.fd, fd);
            regions.push_back({static_cast<std::uint32_t>(fd), region.ashmem, region.object});
        } else if (op < 4) {
            const std::uint32_t asked = 1 + random.Below(random.Chance(80) ? 100000 : 0x7FFFFFFE);
            const std::int32_t want = !region.ashmem ? refused : size != 0 ? -EINVAL : 0;
            expect(on + Text("SET_SIZE %u", asked), both.guest.Call(54, {region.fd, 0x40047703, asked}), want);
            size = want == 0 ? asked : size;
        } else if (op < 6) {
            expect(on + "GET_SIZE", both.guest.Call(54, {region.fd, 0x7704, 0}), region.ashmem ? static_cast<std::int32_t>(size) : refused);
        } else if (op == 6) {
            both.Put(kPath, "a name", 7);
            expect(on + "SET_NAME", both.guest.Call(54, {region.fd, 0x41007701, kPath}), region.ashmem ? 0 : refused);
        } else if (op == 7) {
            // Nothing is purged, so what is pinned again was kept.
            static const std::uint32_t kPins[] = {0x40087707, 0x40087708};
            both.Put(kPath, "\0\0\0\0\0\0\0\0", 8);
            expect(on + "PIN or UNPIN", both.guest.Call(54, {region.fd, random.Pick(std::vector<std::uint32_t>(kPins, kPins + 2)), kPath}),
                   region.ashmem ? 0 : refused);
        } else if (op == 8) {
            // fstat64 is how libcutils tells an ashmem descriptor.
            const std::int32_t got = both.guest.Call(197, {region.fd, kStat});
            const std::uint32_t mode = Read32(both.guest.At(kStat + 16));
            const std::uint32_t length = Read32(both.guest.At(kStat + 48));
            expect(on + Text("fstat64, mode %o, size %u", mode, length), got, 0);
            struct stat host {};
            ::fstat(static_cast<int>(region.fd), &host);
            if (broke.empty() && region.ashmem && ((mode & S_IFMT) != S_IFCHR || length != 0)) {
                broke = "that is no device";
            } else if (broke.empty() && !region.ashmem && mode != host.st_mode) {
                broke = Text("the mode is %o", host.st_mode);
            }
        } else {
            expect(on + "close", both.guest.Call(6, {region.fd}), 0);
            regions.erase(regions.begin() + static_cast<std::ptrdiff_t>(index));
        }
    }
    for (const Region& region : regions) {
        both.guest.Call(6, {region.fd});
    }
    return broke.empty() ? "" : story + " " + broke;
}

// Threads that stand still until the end of the object: one of the container's
// and `count` of the guest's.
class StandingThreads {
public:
    explicit StandingThreads(std::uint32_t count) {
        static armbat::A32Machine machine(Sides().guest.Arena());
        for (std::uint32_t i = 0; i <= count; ++i) {
            threads_.emplace_back([this, i] {
                if (i != 0) {
                    armbat::RegisterLiveGuestThread(machine);
                }
                std::unique_lock lock(mutex_);
                ++standing_;
                if (i != 0) {
                    names_.insert(std::to_string(::syscall(SYS_gettid)));
                }
                changed_.notify_all();
                changed_.wait(lock, [this] { return over_; });
                if (i != 0) {
                    armbat::UnregisterLiveGuestThread(machine);
                }
            });
        }
        std::unique_lock lock(mutex_);
        changed_.wait(lock, [&] { return standing_ == count + 1; });
    }
    ~StandingThreads() {
        {
            const std::lock_guard lock(mutex_);
            over_ = true;
        }
        changed_.notify_all();
        for (std::thread& thread : threads_) {
            thread.join();
        }
    }
    // The numbers of the guest's threads.
    const std::multiset<std::string>& Names() const { return names_; }

private:
    std::mutex mutex_;
    std::condition_variable changed_;
    std::multiset<std::string> names_;
    std::uint32_t standing_ = 0;
    bool over_ = false;
    std::vector<std::thread> threads_;
};

// The guest's own /proc files, by each of their names: the auxiliary vector as
// the boot gave it, the maps of the guest and not the container's, the list of
// threads whole in any size of buffer, and the program's own name.
std::string OwnProcess(prop::Random& random) {
    Both& both = Sides();
    both.Fill(random);
    constexpr std::uint32_t kPath = kData;
    constexpr std::uint32_t kBuffer = kData + 0x400;
    const auto self = static_cast<unsigned>(::getpid());
    const auto thread = static_cast<unsigned>(::syscall(SYS_gettid));
    const std::uint32_t kind = random.Below(4);
    static const char* const kFiles[] = {"auxv", "maps", "task", "exe"};
    std::vector<std::string> folders = {"/proc/self/", Text("/proc/%u/", self)};
    if (kind < 2) {
        folders.insert(folders.end(), {"/proc/thread-self/", Text("/proc/self/task/%u/", thread), Text("/proc/%u/task/%u/", self, thread)});
    }
    const std::string path = kind == 3 ? "/proc/self/exe" : random.Pick(folders) + kFiles[kind];
    g_story = " " + path;
    both.Put(kPath, path.c_str(), path.size() + 1);
    std::vector<std::uint32_t> vector;
    if (kind == 0) {
        vector.resize(2 * (1 + random.Below(20)));
        for (std::uint32_t& word : vector) {
            word = random.Word();
        }
        armbat::SetGuestAuxv(vector.data(), vector.size() * 4);
    }
    if (kind == 3) {
        const std::string name = "/system/bin/" + std::string(random.Below(60), 'x');
        both.guest.Kernel().SetExecutablePath(name);
        const std::uint32_t room = 1 + random.Below(80);
        const std::vector<char> before(static_cast<char*>(both.guest.At(kBuffer)), static_cast<char*>(both.guest.At(kBuffer)) + 100);
        const std::int32_t got = both.guest.Call(85, {kPath, kBuffer, room});
        const std::string want = name.substr(0, room);
        const char* const bytes = static_cast<const char*>(both.guest.At(kBuffer));
        if (got != static_cast<std::int32_t>(want.size()) || std::memcmp(bytes, want.data(), want.size()) != 0) {
            return g_story + Text(" in %u bytes gave %d: ", room, got) + std::string(bytes, 80);
        }
        return std::equal(bytes + got, bytes + 100, before.begin() + got) ? "" : g_story + " wrote past its end";
    }
    std::optional<StandingThreads> threads;
    if (kind == 2) {
        threads.emplace(random.Below(6));
    }
    const std::int32_t fd = both.guest.Call(5, {kPath, 0, 0});
    if (fd < 0) {
        return g_story + Text(" cannot be opened: %d", fd);
    }
    std::string broke;
    if (kind == 2) {
        const bool old = random.Chance(50);
        std::multiset<std::string> names;
        for (int call = 0; call < 1000; ++call) {
            const std::uint32_t room = 40 + random.Below(200);
            const std::int32_t got = both.guest.Call(old ? 141 : 217, {std::uint32_t(fd), kBuffer, room});
            if (got <= 0) {
                broke = got < 0 ? Text(" getdents(%u) gave %d", room, got) : "";
                break;
            }
            for (std::int32_t at = 0; at < got && broke.empty();) {
                const char* const record = static_cast<const char*>(both.guest.At(kBuffer + static_cast<std::uint32_t>(at)));
                std::uint16_t length = 0;
                std::memcpy(&length, record + (old ? 8 : 16), 2);
                if (length < 12 || at + length > got) {
                    broke = " holds a broken record";
                    break;
                }
                names.insert(record + (old ? 10 : 19));
                at += length;
            }
        }
        std::multiset<std::string> want = threads->Names();
        want.insert({".", ".."});
        if (broke.empty() && names != want) {
            broke = Text(" lists %zu names, not the %zu of the guest's threads and the two folders", names.size(), want.size());
        }
    } else {
        std::string text;
        for (;;) {
            const std::uint32_t room = 1 + random.Below(3000);
            const std::int32_t got = both.guest.Call(3, {std::uint32_t(fd), kBuffer, room});
            if (got <= 0) {
                break;
            }
            text.append(static_cast<const char*>(both.guest.At(kBuffer)), static_cast<std::size_t>(got));
        }
        if (kind == 0 && text != std::string(reinterpret_cast<const char*>(vector.data()), vector.size() * 4)) {
            broke = Text(" has %zu bytes, not the %zu of the guest's", text.size(), vector.size() * 4);
        } else if (kind == 1) {
            // The guest's pages by the guest's addresses, eight digits each.
            std::set<std::uint32_t> pages;
            for (std::size_t at = 0; at < text.size() && broke.empty(); at = text.find('\n', at) + 1) {
                unsigned long long start = 0;
                unsigned long long end = 0;
                if (std::sscanf(text.c_str() + at, "%llx-%llx ", &start, &end) != 2 || start >= end || end > 0x100000000ull) {
                    broke = " has the line " + text.substr(at, text.find('\n', at) - at);
                } else if (start <= kData && end > kData) {
                    pages.insert(kData);
                } else if (start <= kAfter && end > kAfter) {
                    pages.insert(kAfter);
                }
            }
            broke = broke.empty() && pages.size() != 2 ? " does not show the guest's memory" : broke;
        }
    }
    const std::int32_t closed = both.guest.Call(6, {std::uint32_t(fd)});
    broke = broke.empty() && closed != 0 ? Text(" cannot be closed: %d", closed) : broke;
    return broke.empty() ? "" : g_story + broke;
}

}  // namespace

int main() {
    // The guest's program leads its own process group, as an app does.
    static_cast<void>(::setpgid(0, 0));
    if (Sides().host.Ready()) {
        prop::Check("questions about the process", 5000, Questions);
        prop::Check("questions to a device", 3000, DeviceQuestions);
        prop::Check("the name of a thread", 2000, ThreadName);
        prop::Check("process_vm_readv", 2000, ReadsItself);
    } else {
        std::printf("SKIP the calls compared with a 32-bit program's: this kernel runs none\n");
    }
    prop::Check("ashmem", 2000, Ashmem);
    prop::Check("the guest's own /proc files", 2000, OwnProcess);
    return prop::Finish();
}
