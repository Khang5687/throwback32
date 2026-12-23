// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// The guest's view of names: a run of path calls through the container leaves
// the guest the same answers and the same folder as the same run made by the
// host in a folder of its own. The guest's folder is reached under two names,
// as an app's is (/data/data and /data/user/0), through the path mapper.
#include "kernel_guest.h"

#include <dirent.h>
#include <sys/inotify.h>
#include <sys/syscall.h>
#include <sys/xattr.h>

#include <algorithm>
#include <filesystem>
#include <map>

using kernel_guest::g_story;
using kernel_guest::Guest;
using kernel_guest::kAfter;
using kernel_guest::kData;
using kernel_guest::Text;

namespace {

constexpr std::uint32_t kHere = 0xFFFFFF9C;  // AT_FDCWD
constexpr std::uint32_t kFirst = kAfter;
constexpr std::uint32_t kSecond = kAfter + 0x1000;
constexpr std::uint32_t kOut = kData;

std::string g_ours;
std::string g_theirs;

Guest& Us() {
    static Guest guest;
    return guest;
}

std::int32_t Answer(long result) { return result < 0 ? -errno : static_cast<std::int32_t>(result); }

// One name in the guest's words and the host's.
struct Name {
    std::string guest;
    std::string host;
};

// The folder's fixed part: `keep` and `keep/deep` are always there, so that a
// spelling may go through them; `p` and `q` are the names FIFOs get.
const std::vector<std::string> kPlain = {"a", "b", "keep/a", "keep/b", "d", "d/a", "keep/deep/a", "e"};
const std::vector<std::string> kPipes = {"p", "q"};

// The name `of` with steps that change nothing: //, ./ and keep/../.
std::string Spelled(prop::Random& random, const std::string& of) {
    std::string text;
    if (random.Chance(15)) {
        text += "keep/../";
    }
    for (const char letter : of) {
        text += letter;
        if (letter == '/') {
            const std::uint32_t kind = random.Below(12);
            text += kind == 0 ? "/" : kind == 1 ? "./" : "";
        }
    }
    return text;
}

struct World {
    std::string cwd;  // "" or "keep", under the guest's folder
    mode_t mask = 0;
};

Name Named(prop::Random& random, const World& world, const std::string& of) {
    const std::string text = Spelled(random, of);
    const std::uint32_t kind = random.Below(10);
    if (kind < 3) {
        const std::string relative = (world.cwd.empty() ? "" : "../") + text;
        return {relative, relative};
    }
    // The same folder by its other name.
    return {(kind == 3 ? "/h/" : "/g/") + text, g_theirs + "/" + text};
}

void PutName(std::uint32_t address, const std::string& name) {
    std::memcpy(Us().At(address), name.c_str(), name.size() + 1);
}

struct Look {
    std::int32_t answer = 0;
    std::uint32_t mode = 0;
    std::uint32_t links = 0;
    std::int64_t size = 0;
    std::int64_t accessed = 0;
    std::int64_t modified = 0;
    bool now = false;

    bool operator==(const Look& other) const {
        return answer == other.answer && mode == other.mode && links == other.links && size == other.size;
    }
};

std::string Words(const Look& look) {
    return look.answer != 0 ? Text("error %d", look.answer)
                            : Text("mode %o, %u links, %lld bytes", look.mode, look.links,
                                   static_cast<long long>(look.size));
}

// lstat of a name of the folder, or stat, asked by the guest and by the host. A
// folder's own size and links are the file system's business.
std::pair<Look, Look> LookAt(const std::string& of, bool follow = false) {
    Look ours;
    Look theirs;
    PutName(kFirst, "/g/" + of);
    ours.answer = Us().Call(follow ? 195 : 196, {kFirst, kOut});
    if (ours.answer == 0) {
        const auto* const bytes = static_cast<const std::uint8_t*>(Us().At(kOut));
        const auto word = [&](std::uint32_t at) {
            std::uint32_t value = 0;
            std::memcpy(&value, bytes + at, 4);
            return value;
        };
        ours.mode = word(16);
        const bool folder = S_ISDIR(ours.mode);
        ours.links = folder ? 0 : word(20);
        ours.size = folder ? 0 : static_cast<std::int64_t>(word(48)) | static_cast<std::int64_t>(word(52)) << 32;
        ours.accessed = word(72) * 1000000000ll + word(76);
        ours.modified = word(80) * 1000000000ll + word(84);
        ours.now = word(80) == word(88) && word(84) == word(92);
    }
    struct stat host {};
    theirs.answer = Answer(::fstatat(AT_FDCWD, (g_theirs + "/" + of).c_str(), &host, follow ? 0 : AT_SYMLINK_NOFOLLOW));
    if (theirs.answer == 0) {
        const bool folder = S_ISDIR(host.st_mode);
        theirs.mode = host.st_mode;
        theirs.links = folder ? 0 : static_cast<std::uint32_t>(host.st_nlink);
        theirs.size = folder ? 0 : host.st_size;
        theirs.accessed = host.st_atim.tv_sec * 1000000000ll + host.st_atim.tv_nsec;
        theirs.modified = host.st_mtim.tv_sec * 1000000000ll + host.st_mtim.tv_nsec;
        theirs.now = host.st_mtim.tv_sec == host.st_ctim.tv_sec && host.st_mtim.tv_nsec == host.st_ctim.tv_nsec;
    }
    return {ours, theirs};
}

// The entries of an open folder: name and kind, FIFO names left out. The guest
// lists with getdents64 (217) or the old getdents (141) and a buffer of `room`.
std::int32_t List(std::int32_t fd, std::uint32_t number, std::uint32_t room, std::map<std::string, int>* names) {
    for (;;) {
        const std::int32_t filled = Us().Call(number, {std::uint32_t(fd), kOut, room});
        if (filled <= 0) {
            return filled;
        }
        const auto* const bytes = static_cast<const std::uint8_t*>(Us().At(kOut));
        for (std::uint32_t at = 0; at < std::uint32_t(filled);) {
            const std::uint32_t head = number == 217 ? 16 : 8;
            std::uint16_t length = 0;
            std::memcpy(&length, bytes + at + head, 2);
            if (length == 0 || at + length > std::uint32_t(filled)) {
                (*names)["a broken record"] = 0;
                return 0;
            }
            const std::string name(reinterpret_cast<const char*>(bytes + at + head + (number == 217 ? 3 : 2)));
            const int kind = number == 217 ? bytes[at + 18] : bytes[at + length - 1];
            if (!(*names).emplace(name, kind).second) {
                (*names)[name + " twice"] = 0;
            }
            at += length;
        }
    }
}

std::int32_t HostList(const std::string& path, std::uint32_t room, std::map<std::string, int>* names) {
    const int fd = ::open(path.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    std::vector<char> bytes(room + 1);
    long filled = 0;
    while ((filled = ::syscall(SYS_getdents64, fd, bytes.data(), room)) > 0) {
        for (long at = 0; at < filled;) {
            const auto* const entry = reinterpret_cast<const dirent64*>(bytes.data() + at);
            (*names)[entry->d_name] = entry->d_type;
            at += entry->d_reclen;
        }
    }
    const std::int32_t answer = Answer(filled);
    ::close(fd);
    return answer;
}

std::string Listing(const std::map<std::string, int>& names) {
    std::string text;
    for (const auto& [name, kind] : names) {
        text += Text(" %s(%d)", name.c_str(), kind);
    }
    return text;
}

// The names an inotify descriptor reported, with what happened to them.
std::string Events(int fd, bool guest) {
    std::string text;
    std::vector<char> bytes(0x8000);
    for (;;) {
        const long filled = guest ? Us().Call(3, {std::uint32_t(fd), kOut, 0x8000})
                                  : Answer(::read(fd, bytes.data(), bytes.size()));
        if (filled <= 0) {
            return text + Text(" end %ld", filled);
        }
        if (guest) {
            std::memcpy(bytes.data(), Us().At(kOut), static_cast<std::size_t>(filled));
        }
        for (long at = 0; at < filled;) {
            inotify_event event {};
            std::memcpy(&event, bytes.data() + at, sizeof(event));
            const char* const name = event.len != 0 ? bytes.data() + at + sizeof(event) : "";
            text += Text(" %#x %s", event.mask, name);
            at += static_cast<long>(sizeof(event) + event.len);
        }
    }
}

std::string PathCalls(prop::Random& random) {
    Guest& us = Us();
    World world;
    std::error_code ignored;
    for (const std::string& root : {g_ours, g_theirs}) {
        // A folder the last case left without permissions opens again first.
        for (const char* const folder : {"", "/keep", "/keep/deep", "/a", "/b", "/d", "/e", "/keep/a", "/keep/b"}) {
            ::chmod((root + folder).c_str(), 0700);
        }
        std::filesystem::remove_all(root, ignored);
        std::filesystem::create_directories(root + "/keep/deep");
    }
    // Every case starts without FIFOs: the names of an earlier one are gone.
    for (const std::string& pipe : kPipes) {
        PutName(kFirst, "/g/" + pipe);
        us.Call(10, {kFirst});
    }
    ::umask(0);
    PutName(kFirst, "/g");
    us.Call(12, {kFirst});
    static_cast<void>(::chdir(g_theirs.c_str()));
    const std::int32_t watch = us.Call(360, {IN_NONBLOCK | IN_CLOEXEC});
    const int mine = ::inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    PutName(kFirst, "/g/keep");
    const std::uint32_t mask = IN_CREATE | IN_DELETE | IN_MODIFY | IN_MOVED_FROM | IN_MOVED_TO | IN_ATTRIB | IN_CLOSE_WRITE;
    // Not in every case: the kernel takes some 10 ms to let go of a watch.
    const bool watches = random.Chance(8);
    const std::int32_t watched = watches ? us.Call(317, {std::uint32_t(watch), kFirst, mask}) : 0;
    const int host_watched = watches ? ::inotify_add_watch(mine, (g_theirs + "/keep").c_str(), mask) : 0;
    std::string broke = watched == host_watched ? "" : Text("inotify_add_watch gave %d", watched);
    PutName(kFirst, "keep");
    const std::int32_t folder = us.Call(322, {kHere, kFirst, 040000 | 02000000});
    const int host_folder = ::open("keep", O_RDONLY | O_DIRECTORY | O_CLOEXEC);

    std::string& story = g_story;
    story.clear();
    const std::uint32_t steps = 3 + random.Below(12);
    for (std::uint32_t step = 0; step < steps && broke.empty(); ++step) {
        const std::uint32_t op = random.Below(24);
        const auto any = [&] { return random.Chance(45) ? random.Pick(kPipes) : random.Pick(kPlain); };
        std::string first = any();
        const bool pipe = std::find(kPipes.begin(), kPipes.end(), first) != kPipes.end();
        // A FIFO moves between the names the listings leave out.
        std::string second = pipe && (op == 9 || op == 10) ? random.Pick(kPipes) : any();
        Name one = Named(random, world, first);
        Name two = Named(random, world, second);
        // The form that names an open folder takes a plain name in `keep`.
        const bool in_folder = random.Chance(20);
        std::uint32_t at = kHere;
        int host_at = AT_FDCWD;
        if (in_folder) {
            first = random.Chance(50) ? "keep/a" : "keep/b";
            one = {first.substr(5), first.substr(5)};
            at = static_cast<std::uint32_t>(folder);
            host_at = host_folder;
        }
        const char* const from = one.host.c_str();
        PutName(kFirst, one.guest);
        PutName(kSecond, two.guest);
        const std::uint32_t mode = random.Below(8) == 0 ? random.Below(01000) : 0600 | random.Below(0200);
        std::string told;
        std::int32_t got = 0;
        std::int32_t want = 0;
        bool times = false;
        switch (op) {
        case 0:
        case 1:
        case 2:
        case 3: {
            // Open, write or read a few bytes, close.
            const bool writes = op < 3;
            std::uint32_t flags = (writes ? O_WRONLY : O_RDONLY) | O_NONBLOCK;
            flags |= writes && random.Chance(80) ? O_CREAT : 0;
            flags |= writes && random.Chance(20) ? O_EXCL : 0;
            flags |= writes && random.Chance(30) ? O_TRUNC : 0;
            flags |= random.Chance(30) ? O_APPEND : 0;
            // creat() cannot say O_NONBLOCK: at a FIFO it would wait for a reader.
            struct stat there {};
            const bool fifo = ::fstatat(host_at, from, &there, 0) == 0 && S_ISFIFO(there.st_mode);
            const bool creat = writes && !in_folder && random.Chance(10) && !fifo;
            told = Text("%s(%s, %#o, %o)", creat ? "creat" : "open", one.guest.c_str(), flags, mode);
            const std::int32_t fd = creat ? us.Call(8, {kFirst, mode}) : us.Call(322, {at, kFirst, flags, mode});
            const int host = creat ? ::creat(from, mode) : ::openat(host_at, from, static_cast<int>(flags), mode);
            want = host < 0 ? -errno : 0;
            got = fd < 0 ? fd : 0;
            if (got == 0 && want == 0) {
                const std::uint32_t text = static_cast<std::uint32_t>(random.Next());
                char theirs[64] = {};
                std::memset(us.At(kOut), 0, sizeof(theirs));
                std::memcpy(us.At(kOut), &text, writes ? 4 : 0);
                got = us.Call(writes ? 4 : 3, {std::uint32_t(fd), kOut, writes ? 4u : 64u});
                want = Answer(writes ? ::write(host, &text, 4) : ::read(host, theirs, sizeof(theirs)));
                told += Text(" and %s %d", writes ? "write" : "read", want);
                if (!writes && std::memcmp(us.At(kOut), theirs, sizeof(theirs)) != 0) {
                    broke = "the guest read other bytes";
                }
            }
            if (fd >= 0) {
                us.Call(6, {std::uint32_t(fd)});
            }
            if (host >= 0) {
                ::close(host);
            }
            break;
        }
        case 4:
            told = Text("mkdir(%s, %o)", one.guest.c_str(), mode | 0700);
            got = in_folder ? us.Call(323, {at, kFirst, mode | 0700}) : us.Call(39, {kFirst, mode | 0700});
            want = Answer(::mkdirat(host_at, from, mode | 0700));
            break;
        case 5:
            told = Text("rmdir(%s)", one.guest.c_str());
            got = in_folder ? us.Call(328, {at, kFirst, AT_REMOVEDIR}) : us.Call(40, {kFirst});
            want = Answer(::unlinkat(host_at, from, AT_REMOVEDIR));
            break;
        case 6:
        case 7:
        case 8:
            told = Text("unlink(%s)", one.guest.c_str());
            got = in_folder || random.Chance(30) ? us.Call(328, {at, kFirst, 0}) : us.Call(10, {kFirst});
            want = Answer(::unlinkat(host_at, from, 0));
            break;
        case 9:
        case 10:
            told = Text("rename(%s, %s)", one.guest.c_str(), two.guest.c_str());
            got = in_folder || random.Chance(30) ? us.Call(329, {at, kFirst, kHere, kSecond}) : us.Call(38, {kFirst, kSecond});
            want = Answer(::renameat(host_at, from, AT_FDCWD, two.host.c_str()));
            break;
        case 11:
            told = Text("link(%s, %s)", one.guest.c_str(), two.guest.c_str());
            got = in_folder ? us.Call(330, {at, kFirst, kHere, kSecond, 0}) : us.Call(9, {kFirst, kSecond});
            want = Answer(::linkat(host_at, from, AT_FDCWD, two.host.c_str(), 0));
            break;
        case 12: {
            // What a link holds is the guest's text, not a name to look up.
            const std::string target = random.Pick(std::vector<std::string>{"a", "keep", "nothing there", "/g/a"});
            PutName(kSecond, target);
            told = Text("symlink(%s, %s)", target.c_str(), one.guest.c_str());
            got = in_folder ? us.Call(331, {kSecond, at, kFirst}) : us.Call(83, {kSecond, kFirst});
            want = Answer(::symlinkat(target.c_str(), host_at, from));
            break;
        }
        case 13: {
            const std::uint32_t room = random.Chance(20) ? 1 + random.Below(4) : 100;
            char theirs[100];
            std::memset(theirs, 7, sizeof(theirs));
            std::memset(us.At(kOut), 7, sizeof(theirs));
            told = Text("readlink(%s, %u)", one.guest.c_str(), room);
            got = in_folder ? us.Call(332, {at, kFirst, kOut, room}) : us.Call(85, {kFirst, kOut, room});
            want = Answer(::readlinkat(host_at, from, theirs, room));
            if (std::memcmp(us.At(kOut), theirs, sizeof(theirs)) != 0) {
                broke = "the guest read another target";
            }
            break;
        }
        case 14: {
            const std::uint32_t access = random.Below(8);
            told = Text("access(%s, %u)", one.guest.c_str(), access);
            got = in_folder || random.Chance(50) ? us.Call(334, {at, kFirst, access}) : us.Call(33, {kFirst, access});
            want = Answer(::faccessat(host_at, from, static_cast<int>(access), 0));
            break;
        }
        case 15:
            // `keep` stays open to a search: the container takes keep/../ out of
            // a name without looking at the folder.
            told = Text("chmod(%s, %o)", one.guest.c_str(), mode | 0700);
            got = in_folder ? us.Call(333, {at, kFirst, mode | 0700}) : us.Call(15, {kFirst, mode | 0700});
            want = Answer(::fchmodat(host_at, from, mode | 0700, 0));
            break;
        case 16:
        case 17:
        case 18: {
            first = in_folder ? first : random.Pick(kPipes);
            if (!in_folder) {
                one = Named(random, world, first);
                PutName(kFirst, one.guest);
            }
            told = Text("mkfifo(%s, %o)", one.guest.c_str(), mode | 0600);
            got = in_folder || random.Chance(50) ? us.Call(324, {at, kFirst, S_IFIFO | mode | 0600, 0})
                                                 : us.Call(14, {kFirst, S_IFIFO | mode | 0600, 0});
            want = Answer(::mknodat(host_at, one.host.c_str(), S_IFIFO | mode | 0600, 0));
            // Shared storage, where the guest's folder is on a phone, holds no FIFO.
            if (struct stat status {}; !in_folder && got == 0 && ::lstat((g_ours + "/" + first).c_str(), &status) == 0) {
                broke = "the FIFO " + first + " lies in the guest's own folder";
            }
            break;
        }
        case 19:
        case 20: {
            // Times, the time of the call, or a time left as it is.
            timespec host[2];
            std::int32_t guest[4];
            for (int i = 0; i < 2; ++i) {
                const std::uint32_t kind = random.Below(5);
                host[i].tv_sec = random.Range(0, INT32_MAX);
                host[i].tv_nsec = kind == 0 ? UTIME_OMIT : random.Range(0, 999999999);
                if (kind == 1 && i == 1) {
                    host[i].tv_nsec = UTIME_NOW;
                }
                guest[i * 2] = static_cast<std::int32_t>(host[i].tv_sec);
                guest[i * 2 + 1] = static_cast<std::int32_t>(host[i].tv_nsec);
            }
            std::memcpy(us.At(kOut), guest, sizeof(guest));
            const std::uint32_t flags = random.Chance(30) ? AT_SYMLINK_NOFOLLOW : 0;
            if (random.Chance(15)) {
                first = "keep";
                told = Text("utimensat(the open folder, null, %d %d %d %d)", guest[0], guest[1], guest[2], guest[3]);
                got = us.Call(348, {std::uint32_t(folder), 0, kOut, 0});
                want = Answer(::futimens(host_folder, host));
            } else {
                told = Text("utimensat(%s, %d %d %d %d, %#x)", one.guest.c_str(), guest[0], guest[1], guest[2], guest[3], flags);
                got = us.Call(348, {at, kFirst, kOut, flags});
                want = Answer(::utimensat(host_at, from, host, static_cast<int>(flags)));
            }
            times = got == 0 && want == 0;
            if (times) {
                const auto [ours, theirs] = LookAt(first, flags == 0);
                if (host[1].tv_nsec == UTIME_NOW ? ours.now != theirs.now
                                                 : host[1].tv_nsec != UTIME_OMIT && ours.modified != theirs.modified) {
                    broke = Text("the time written is %lld, not %lld", static_cast<long long>(ours.modified),
                                 static_cast<long long>(theirs.modified));
                } else if (host[0].tv_nsec != UTIME_OMIT && ours.accessed != theirs.accessed) {
                    broke = Text("the time read is %lld, not %lld", static_cast<long long>(ours.accessed),
                                 static_cast<long long>(theirs.accessed));
                }
            }
            break;
        }
        case 21: {
            // The working directory, and how the guest is told of it.
            world.cwd = random.Chance(50) ? "keep" : "";
            const std::string path = "/g/" + world.cwd;
            PutName(kFirst, path);
            told = "chdir(" + path + ")";
            std::string shown = world.cwd.empty() ? "/g" : "/g/keep";
            if (random.Chance(30) && !world.cwd.empty()) {
                // A descriptor has no guest name: the container's folders are
                // open to the guest under their host names as well.
                shown = g_ours + "/keep";
                told = "fchdir(the open folder)";
                got = us.Call(133, {std::uint32_t(folder)});
            } else {
                got = us.Call(12, {kFirst});
            }
            want = Answer(::chdir((g_theirs + "/" + world.cwd).c_str()));
            const std::uint32_t room = random.Chance(20) ? random.Below(10) : 1000;
            std::memset(us.At(kOut), 7, 1000);
            const std::int32_t length = us.Call(183, {kOut, room});
            const std::int32_t expected = room > shown.size() ? static_cast<std::int32_t>(shown.size() + 1) : -ERANGE;
            if (length != expected || (length > 0 && shown != static_cast<const char*>(us.At(kOut)))) {
                broke = Text("getcwd(%u) gave %d, not %d %s", room, length, expected, shown.c_str());
            }
            break;
        }
        case 22: {
            const std::uint32_t number = random.Chance(50) ? 217 : 141;
            const std::uint32_t room = 280 + random.Below(1000);
            const std::string of = random.Pick(std::vector<std::string>{"", "keep", "keep/deep"});
            told = Text("%s(%s, %u)", number == 217 ? "getdents64" : "getdents", of.c_str(), room);
            PutName(kFirst, "/g/" + of);
            const std::int32_t fd = us.Call(5, {kFirst, 040000});
            std::map<std::string, int> ours;
            std::map<std::string, int> theirs;
            got = List(fd, number, room, &ours);
            want = HostList(g_theirs + "/" + of, room, &theirs);
            us.Call(6, {std::uint32_t(fd)});
            for (const std::string& pipe : kPipes) {
                ours.erase(pipe);
                theirs.erase(pipe);
            }
            if (ours != theirs) {
                broke = "the guest sees" + Listing(ours) + ", not" + Listing(theirs);
            }
            break;
        }
        default: {
            const mode_t next = static_cast<mode_t>(random.Below(8) * 8 + random.Below(8));
            told = Text("umask(%o)", next);
            got = us.Call(60, {next});
            want = static_cast<std::int32_t>(world.mask);
            world.mask = next;
            break;
        }
        }
        story += " " + told + Text(" = %d;", want);
        if (got != want) {
            broke = Text("the last call gave the guest %d", got);
        }
        for (const std::string& name : {first, second}) {
            const auto [ours, theirs] = LookAt(name);
            if (broke.empty() && !(ours == theirs)) {
                broke = "the guest sees " + name + " as " + Words(ours) + ", not " + Words(theirs);
            }
        }
    }
    if (broke.empty()) {
        for (const std::vector<std::string>* const names : {&kPlain, &kPipes}) {
            for (const std::string& name : *names) {
                const auto [ours, theirs] = LookAt(name);
                if (broke.empty() && !(ours == theirs)) {
                    broke = "at the end the guest sees " + name + " as " + Words(ours) + ", not " + Words(theirs);
                }
            }
        }
        const std::string ours = Events(watch, true);
        const std::string theirs = Events(mine, false);
        if (broke.empty() && ours != theirs) {
            broke = "inotify told the guest" + ours + ", not" + theirs;
        }
    }
    for (const std::int32_t fd : {watch, folder}) {
        us.Call(6, {std::uint32_t(fd)});
    }
    ::close(mine);
    ::close(host_folder);
    ::umask(022);
    return broke.empty() ? "" : story + " " + broke;
}

}  // namespace

int main(int argc, char** argv) {
    const std::string folder = std::filesystem::absolute(argc > 1 ? argv[1] : ".").lexically_normal().string();
    g_ours = folder + "/ours";
    g_theirs = folder + "/theirs";
    Us().Kernel().SetPathMapper([](const std::string& path) {
        const bool guest = path.compare(0, 2, "/g") == 0 || path.compare(0, 2, "/h") == 0;
        return guest && (path.size() == 2 || path[2] == '/') ? g_ours + path.substr(2) : path;
    });
    // A run that was killed left its FIFOs.
    std::error_code ignored;
    std::filesystem::remove_all(folder + "/fifos", ignored);
    Us().Kernel().SetFifoDirectory(folder + "/fifos");
    prop::Check("path calls", 1000, PathCalls);
    return prop::Finish();
}
