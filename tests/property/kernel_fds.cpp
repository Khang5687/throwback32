// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// Whose descriptor is it? Guest and container share one table of descriptors.
// The guest closes and replaces its own, as a kernel lets it; a number the
// container holds is no descriptor of the guest's, whatever the guest calls.
#include "kernel_guest.h"

#include <sys/eventfd.h>
#include <sys/socket.h>
#include <sys/syscall.h>

#include <filesystem>
#include <map>

using kernel_guest::g_story;
using kernel_guest::Guest;
using kernel_guest::kAfter;
using kernel_guest::kData;
using kernel_guest::kHole;
using kernel_guest::Text;

namespace {

std::string g_folder;

Guest& Us() {
    static Guest guest;
    return guest;
}

// What a number stands for: a name, "" when it is closed.
std::string Holds(int fd) {
    char link[32];
    char target[200];
    std::snprintf(link, sizeof(link), "/proc/self/fd/%d", fd);
    const ssize_t length = ::readlink(link, target, sizeof(target));
    return length < 0 ? "" : std::string(target, static_cast<std::size_t>(length));
}

struct Held {
    std::string what;
    bool guest;
    bool cloexec;
};

constexpr int kFirst = 3;
constexpr int kLast = 60;

std::string Ownership(prop::Random& random) {
    Guest& us = Us();
    std::map<int, Held> model;
    std::string& story = g_story;
    story.clear();
    std::string broke;
    for (const char* const name : {"/one", "/two", "/three"}) {
        ::close(::open((g_folder + name).c_str(), O_CREAT | O_CLOEXEC, 0600));
    }
    const auto any = [&](std::uint32_t guests) {
        // Most often one the guest has, else any number near.
        std::vector<int> mine;
        for (const auto& [fd, held] : model) {
            if (held.guest) {
                mine.push_back(fd);
            }
        }
        const int near = kFirst + static_cast<int>(random.Below(20));
        return !mine.empty() && random.Chance(guests) ? random.Pick(mine) : near;
    };
    const auto took = [&](int fd, const std::string& call, bool cloexec) {
        story += " " + call + Text(" = %d;", fd);
        if (fd < kFirst || fd > kLast) {
            broke = "that is no new descriptor";
        } else if (model.count(fd) != 0) {
            broke = "that number was taken";
        } else {
            model[fd] = {Holds(fd), true, cloexec};
        }
    };
    const std::uint32_t steps = 5 + random.Below(25);
    for (std::uint32_t step = 0; step < steps && broke.empty(); ++step) {
        const std::uint32_t op = random.Below(16);
        const bool cloexec = random.Chance(50);
        const std::uint32_t flag = cloexec ? O_CLOEXEC : 0;
        const std::string name = g_folder + random.Pick(std::vector<std::string>{"/one", "/two", "/three"});
        const bool full = model.size() > 35;
        switch (full ? 9 : op) {
        case 0:
        case 1: {
            // The container opens or closes one of its own in between.
            int close = -1;
            for (const auto& [fd, held] : model) {
                if (!held.guest && random.Chance(40)) {
                    close = fd;
                }
            }
            if (close >= 0) {
                ::close(close);
                model.erase(close);
                story += Text(" the container closes %d;", close);
            } else {
                const int fd = ::open(name.c_str(), O_RDONLY | O_CLOEXEC);
                model[fd] = {Holds(fd), false, true};
                story += Text(" the container opens %d;", fd);
            }
            break;
        }
        case 2:
        case 3:
            if (random.Chance(20)) {
                // One the container opens for the guest, as an asset's.
                const int fd = ::open(name.c_str(), O_RDONLY | static_cast<int>(flag));
                us.Kernel().RegisterGuestFd(fd);
                took(fd, "a gift", cloexec);
                break;
            }
            std::memcpy(us.At(kAfter), name.c_str(), name.size() + 1);
            took(us.Call(5, {kAfter, flag}), "open", cloexec);
            break;
        case 4: {
            const std::uint32_t kind = random.Below(6);
            if (kind == 0) {
                took(us.Call(356, {0, flag}), "eventfd2", cloexec);
            } else if (kind == 1) {
                took(us.Call(357, {flag}), "epoll_create1", cloexec);
            } else if (kind == 2) {
                took(us.Call(250, {1}), "epoll_create", false);
            } else if (kind == 3) {
                took(us.Call(350, {1, flag}), "timerfd_create", cloexec);
            } else if (kind == 4) {
                took(us.Call(360, {flag}), "inotify_init1", cloexec);
            } else {
                took(us.Call(281, {AF_UNIX, SOCK_STREAM | flag, 0}), "socket", cloexec);
            }
            break;
        }
        case 5: {
            // Two at once; a place that cannot take the pair leaves none open.
            const bool nowhere = random.Chance(20);
            const std::uint32_t place = nowhere ? kHole - 4 : kData;
            const std::uint32_t kind = random.Below(3);
            const std::int32_t got = kind == 0   ? us.Call(42, {place})
                                     : kind == 1 ? us.Call(359, {place, flag})
                                                 : us.Call(288, {AF_UNIX, SOCK_STREAM | flag, 0, place});
            static const char* const kNames[] = {"pipe", "pipe2", "socketpair"};
            story += Text(" %s = %d;", kNames[kind], got);
            if (got != (nowhere ? -EFAULT : 0)) {
                broke = "that answer is wrong";
            } else if (!nowhere) {
                int pair[2];
                std::memcpy(pair, us.At(kData), sizeof(pair));
                took(pair[0], "its first", cloexec && kind != 0);
                if (broke.empty()) {
                    took(pair[1], "its second", cloexec && kind != 0);
                }
            }
            break;
        }
        case 6: {
            const int from = any(85);
            const std::uint32_t kind = random.Below(3);
            const std::uint32_t least = random.Below(30);
            const std::int32_t got = kind == 0 ? us.Call(41, {std::uint32_t(from)})
                                               : us.Call(221, {std::uint32_t(from), kind == 1 ? 0u : 1030u, least});
            const std::string call = kind == 0 ? Text("dup(%d)", from)
                                               : Text("fcntl(%d, %s, %u)", from, kind == 1 ? "F_DUPFD" : "F_DUPFD_CLOEXEC", least);
            if (model.count(from) == 0) {
                story += " " + call + Text(" = %d;", got);
                broke = got == -EBADF ? "" : "that number is closed";
            } else {
                took(got, call, kind == 2);
                if (broke.empty() && model[got].what != model[from].what) {
                    broke = "that is another file";
                }
            }
            break;
        }
        case 7:
        case 8: {
            const int from = any(80);
            const int to = random.Chance(10) ? from : any(60);
            const bool three = random.Chance(50);
            const std::int32_t got = three ? us.Call(358, {std::uint32_t(from), std::uint32_t(to), flag})
                                           : us.Call(63, {std::uint32_t(from), std::uint32_t(to)});
            story += Text(" %s(%d, %d) = %d;", three ? "dup3" : "dup2", from, to, got);
            const bool theirs = model.count(to) != 0 && !model[to].guest;
            std::int32_t want = to;
            if (three && from == to) {
                want = -EINVAL;
            } else if (model.count(from) == 0) {
                want = -EBADF;
            } else if (theirs) {
                want = -EBADF;
            }
            if (got != want && !(got < 0 && want < 0)) {
                broke = Text("it should be %d", want);
            } else if (got >= 0 && from != to) {
                model[to] = {model[from].what, true, three && cloexec};
            }
            break;
        }
        case 9:
            if (full || random.Chance(20)) {
                // close_range: the guest's own go, the container's stay.
                const int first = kFirst + static_cast<int>(random.Below(20));
                const int last = full ? kLast : first + static_cast<int>(random.Below(15));
                const bool mark = !full && random.Chance(30);
                const std::int32_t got = us.Call(436, {std::uint32_t(full ? kFirst : first), std::uint32_t(last), mark ? 4u : 0u});
                story += Text(" close_range(%d, %d%s) = %d;", full ? kFirst : first, last, mark ? ", CLOEXEC" : "", got);
                broke = got == 0 ? "" : "it should be 0";
                for (auto entry = model.lower_bound(full ? kFirst : first); entry != model.end() && entry->first <= last;) {
                    if (!entry->second.guest) {
                        ++entry;
                    } else if (mark) {
                        entry->second.cloexec = true;
                        ++entry;
                    } else {
                        entry = model.erase(entry);
                    }
                }
                break;
            }
            [[fallthrough]];
        default: {
            const int fd = any(70);
            const std::int32_t got = us.Call(6, {std::uint32_t(fd)});
            story += Text(" close(%d) = %d;", fd, got);
            const bool mine = model.count(fd) != 0 && model[fd].guest;
            if (got != (mine ? 0 : -EBADF)) {
                broke = mine ? "it was the guest's" : "it was not the guest's";
            }
            if (mine) {
                model.erase(fd);
            }
            break;
        }
        }
        for (int fd = kFirst; fd <= kLast && broke.empty(); ++fd) {
            const auto held = model.find(fd);
            const int flags = ::fcntl(fd, F_GETFD);
            if (held == model.end() && flags < 0) {
                continue;
            }
            const std::string want = held == model.end() ? "" : held->second.what;
            const std::string got = Holds(fd);
            if (got != want) {
                broke = Text("%d is \"%s\", not \"%s\"", fd, got.c_str(), want.c_str());
            } else if (held->second.guest && ((flags & FD_CLOEXEC) != 0) != held->second.cloexec) {
                broke = Text("%d has the wrong close-on-exec", fd);
            }
        }
    }
    // The next case starts with an empty table, whatever this one broke.
    for (int fd = kFirst; fd <= kLast; ++fd) {
        if (::fcntl(fd, F_GETFD) >= 0) {
            us.Call(6, {std::uint32_t(fd)});
            ::close(fd);
        }
    }
    return broke.empty() ? "" : story + " " + broke;
}

}  // namespace

int main(int argc, char** argv) {
    g_folder = std::filesystem::canonical(argc > 1 ? argv[1] : ".").string();
    // What the test's caller left open is nobody's in the model.
    for (int fd = 3; fd < 1024; ++fd) {
        ::close(fd);
    }
    prop::Check("descriptors of the guest and of the container", 1500, Ownership);
    return prop::Finish();
}
