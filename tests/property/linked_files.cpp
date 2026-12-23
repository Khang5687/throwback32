// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// A game has its expansion files before they are copied (linked_files.h). The
// user, the copy behind the game and the game itself take steps in any order;
// after each one the picked files are as the user left them, and the game finds
// a whole file or none, the same one by every call: a 32-bit system call, the C
// functions here, and those another library was made to call instead of its own.
#include "kernel_guest.h"

#include "armbat/linked_files.h"

#include <sys/syscall.h>

#include <algorithm>
#include <climits>
#include <filesystem>
#include <map>
#include <optional>

using kernel_guest::g_story;
using kernel_guest::Guest;
using kernel_guest::kData;
using kernel_guest::Text;
namespace linked = armbat::linked_files;

namespace {

constexpr std::uint32_t kPath = kData;
constexpr std::uint32_t kPath2 = kData + 0x1000;
constexpr std::uint32_t kBuffer = kData + 0x2000;
constexpr std::uint32_t kBufferSize = 0x4000;
// ARM's own numbers for two flags.
constexpr std::uint32_t kArmDirectory = 040000;

const std::vector<std::string> kNames = {"main.7.com.g.obb", "patch.7.com.g.obb"};

std::string g_folder;  // everything of this test

Guest& Us() {
    static Guest guest;
    return guest;
}

std::uint32_t PutPath(std::uint32_t address, const std::string& path) {
    std::memcpy(Us().At(address), path.c_str(), path.size() + 1);
    return address;
}

// ---- The test's own files, by plain system calls ---------------------------

void Write(const std::string& path, const std::string& content) {
    const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0 || ::write(fd, content.data(), content.size()) != static_cast<ssize_t>(content.size())) {
        std::printf("FAIL cannot write %s\n", path.c_str());
        std::exit(1);
    }
    ::close(fd);
}

std::optional<std::string> ReadAll(int fd) {
    if (fd < 0) {
        return std::nullopt;
    }
    std::string content(0x4000, '\0');
    const ssize_t length = ::read(fd, content.data(), content.size());
    ::close(fd);
    content.resize(static_cast<std::size_t>(std::max<ssize_t>(length, 0)));
    return content;
}

struct Own {
    std::string content;
    timespec time{};
    bool readable = true;
    int version = 0;
};

struct Expected {
    std::optional<std::string> placed;
    std::string linked;  // the picked file, or ""
    int version = 0;     // of the picked file when it was picked
};

struct World {
    prop::Random& random;
    std::string game = g_folder + "/lib/Android/obb/com.g";
    std::string records = g_folder + "/records/com.g";
    std::string downloads = g_folder + "/downloads";
    std::map<std::string, Own> own;
    std::map<std::string, Expected> expected;
    // The copies under way: name to the bytes it is of.
    std::map<std::string, std::string> staged;
    int made = 0;

    explicit World(prop::Random& from) : random(from) {
        for (const std::string& folder : {game, records, downloads}) {
            const std::string command = "rm -rf '" + folder + "'; mkdir -p '" + folder + "'";
            if (std::system(command.c_str()) != 0) {
                std::exit(1);
            }
        }
        for (const std::string& name : kNames) {
            expected[name];
        }
    }

    std::string Content() {
        std::string content(100 + 3 * static_cast<std::size_t>(++made), '\0');
        for (char& c : content) {
            c = static_cast<char>(random.Below(256));
        }
        return content;
    }

    void Put(const std::string& path, const std::string& content) {
        ::chmod(path.c_str(), 0600);
        Write(path, content);
        // A change is a later time, though this test takes no second.
        const timespec times[2] = {{1600000000 + made, 0}, {1600000000 + ++made, 250000000}};
        ::utimensat(AT_FDCWD, path.c_str(), times, 0);
        own[path] = Own{content, times[1], true, made};
    }

    bool Sound(const std::string& name) {
        const Expected& what = expected[name];
        const auto file = own.find(what.linked);
        return file != own.end() && file->second.version == what.version && file->second.readable;
    }

    std::optional<std::string> Want(const std::string& name) {
        return Sound(name) ? own[expected[name].linked].content : expected[name].placed;
    }

    const std::string* AnyOwn() {
        if (own.empty()) {
            return nullptr;
        }
        auto found = own.begin();
        std::advance(found, random.Below(static_cast<std::uint32_t>(own.size())));
        return &found->first;
    }

    // The game's paths: with the odd step a game leaves in, and shared storage's any case of the folder.
    std::string Path(const std::string& name) {
        switch (random.Below(4)) {
        case 0:
            return game + "//" + name;
        case 1:
            return game + "/../com.g/./" + name;
        default:
            return game + "/" + name;
        }
    }

    std::string Step();
    std::string Look();
};

// One step of the user, the copy or the game; what went wrong, or "".
std::string World::Step() {
    const std::string name = random.Pick(kNames);
    Expected& what = expected[name];
    const std::string record = records + "/" + name;
    const std::string stage = g_folder + "/lib/" + name + ".copy";
    const bool sound = Sound(name);
    const std::string path = Path(name);
    const bool guest = random.Chance(60);
    const std::uint32_t step = random.Below(14);
    const std::string* const file = step >= 2 && step <= 3 ? AnyOwn() : nullptr;
    const auto say = [&](const std::string& did) { g_story += "\n  " + did + (sound ? " (linked)" : ""); };
    if (step <= 1) {
        const std::string picked = downloads + Text("/%d %s", made, name.c_str());
        Put(picked, Content());
        const Own& put = own[picked];
        // As ObbLinks.save() writes it, replacing an older one in one move.
        Write(records + "/." + name, Text("%zu\n%lld\n%s\n12\nCOPYING\nfalse\n", put.content.size(),
                                           static_cast<long long>(put.time.tv_sec) * 1000 + put.time.tv_nsec / 1000000,
                                           picked.c_str()));
        ::rename((records + "/." + name).c_str(), record.c_str());
        what.linked = picked;
        what.version = put.version;
        staged.erase(name);
        say("picked " + name);
    } else if (step == 2 && file != nullptr) {
        say("the user deletes " + *file);
        ::unlink(file->c_str());
        own.erase(*file);
    } else if (step == 3 && file != nullptr) {
        if (random.Chance(50)) {
            say("the user changes " + *file);
            Put(*file, random.Chance(50) ? Content() : std::string(own[*file].content.size(), 'x'));
        } else if (::geteuid() != 0) {  // root reads everything
            Own& locked = own[*file];
            locked.readable = !locked.readable;
            say("the user locks or unlocks " + *file);
            ::chmod(file->c_str(), locked.readable ? 0600 : 0);
        }
    } else if (step == 4 && sound) {
        say("a copy of " + name);
        staged[name] = own[what.linked].content;
        Write(stage, staged[name]);
    } else if ((step == 5 || step == 6) && staged.count(name) != 0 && !what.linked.empty()) {
        say("the copy of " + name + " moves in");
        // The app's own move, in a process whose calls know the links or not.
        const bool knows = random.Chance(50);
        const int moved = knows ? linked::Rename(stage.c_str(), (game + "/" + name).c_str())
                                : ::rename(stage.c_str(), (game + "/" + name).c_str());
        if (moved != 0) {
            return Text("the copy cannot move in: %s", std::strerror(errno));
        }
        what.placed = staged[name];
        staged.erase(name);
        if (!knows) {
            // Both are there now, and the game may look.
            if (std::string broke = Look(); !broke.empty()) {
                return broke;
            }
            ::unlink(record.c_str());
        }
        what.linked.clear();
    } else if (step == 7) {
        say("the game deletes " + path);
        const bool there = Want(name).has_value();
        const int got = guest             ? Us().Call(10, {PutPath(kPath, path)})
                        : random.Chance(50) ? linked::Unlink(path.c_str())
                                            : linked::Remove(path.c_str());
        if ((got == 0) != there) {
            return Text("deleting gave %d", got);
        }
        what.placed.reset();
        if (sound) {
            what.linked.clear();
            staged.erase(name);
        }
    } else if (step == 8) {
        // Its own file in its place, in one go or by a new file moved over it.
        const std::string content = Content();
        say("the game writes " + path);
        int fd = -1;
        if (random.Chance(50)) {
            fd = guest ? Us().Call(5, {PutPath(kPath, path), O_WRONLY | O_CREAT | O_TRUNC, 0600})
                       : linked::Open(path.c_str(), O_RDWR | O_CREAT | O_TRUNC, 0600);
            if (fd < 0 || ::write(fd, content.data(), content.size()) != static_cast<ssize_t>(content.size())) {
                return Text("writing gave %d", fd);
            }
            if (guest) {
                Us().Call(6, {static_cast<std::uint32_t>(fd)});
            } else {
                ::close(fd);
            }
        } else {
            const std::string part = game + "/part";
            Write(part, content);
            const int got = guest ? Us().Call(38, {PutPath(kPath, part), PutPath(kPath2, path)})
                                  : linked::Rename(part.c_str(), path.c_str());
            if (got != 0) {
                return Text("moving over it gave %d", got);
            }
        }
        what.placed = content;
        what.linked.clear();
        staged.erase(name);
    } else if (step == 9 && sound) {
        say("the game moves " + path + " away");
        const std::string away = game + "/away";
        const int got = guest ? Us().Call(38, {PutPath(kPath, path), PutPath(kPath2, away)})
                              : linked::Rename(path.c_str(), away.c_str()) == 0 ? 0 : -errno;
        if (got != -EXDEV) {
            return Text("moving gave %d", got);
        }
    } else if (step == 10 && sound) {
        say("the game writes into " + path);
        // For reading and writing: it can be read, and not written.
        const int fd = guest ? Us().Call(5, {PutPath(kPath, path), O_RDWR | O_CREAT, 0600})
                             : linked::Open(path.c_str(), O_RDWR | O_CREAT, 0600);
        if (fd < 0 || ::write(fd, "x", 1) == 1) {
            return Text("open for reading and writing gave %d", fd);
        }
        if (ReadAll(fd) != Want(name)) {
            return "read something else";
        }
        const int got = guest ? Us().Call(5, {PutPath(kPath, path), O_WRONLY | O_APPEND, 0})
                              : linked::Open(path.c_str(), O_WRONLY | O_APPEND, 0) < 0 ? -errno : 0;
        if (got != -EACCES) {
            return Text("open for writing gave %d", got);
        }
        const int fresh = guest ? Us().Call(5, {PutPath(kPath, path), O_RDWR | O_CREAT | O_EXCL, 0600})
                                : linked::Open(path.c_str(), O_RDWR | O_CREAT | O_EXCL, 0600) < 0 ? -errno : 0;
        if (fresh != -EEXIST) {
            return Text("a new file gave %d", fresh);
        }
    }
    return "";
}

// The names a guest finds in its folder, sorted. By getdents64 or getdents, twice with a rewind.
std::string GuestNames(const std::string& folder, std::uint32_t number, std::uint32_t room, std::vector<std::string>* names) {
    const std::int32_t fd = Us().Call(5, {PutPath(kPath, folder), kArmDirectory, 0});
    if (fd < 0) {
        return Text("opening the folder gave %d", fd);
    }
    for (int round = 0; round < 2; ++round) {
        std::vector<std::string> found;
        std::int32_t length = 0;
        while ((length = Us().Call(number, {static_cast<std::uint32_t>(fd), kBuffer, room})) > 0) {
            const auto* const bytes = static_cast<const char*>(Us().At(kBuffer));
            for (std::int32_t at = 0; at < length;) {
                std::uint16_t size = 0;
                std::memcpy(&size, bytes + at + (number == 217 ? 16 : 8), 2);
                found.emplace_back(bytes + at + (number == 217 ? 19 : 10));
                at += size;
            }
        }
        if (length < 0) {
            return Text("listing gave %d", length);
        }
        std::sort(found.begin(), found.end());
        if (round == 1 && found != *names) {
            return "another listing after a rewind";
        }
        *names = found;
        Us().Call(19, {static_cast<std::uint32_t>(fd), 0, SEEK_SET});
    }
    Us().Call(6, {static_cast<std::uint32_t>(fd)});
    return "";
}

std::string World::Look() {
    for (const auto& [path, file] : own) {
        struct stat status {};
        if (::stat(path.c_str(), &status) != 0 || status.st_mtim.tv_sec != file.time.tv_sec ||
            status.st_size != static_cast<off_t>(file.content.size()) ||
            (file.readable && ReadAll(::open(path.c_str(), O_RDONLY)) != file.content)) {
            return "the user's file changed: " + path;
        }
    }
    std::vector<std::string> names = {".", ".."};
    for (const std::string& name : kNames) {
        const std::optional<std::string> want = Want(name);
        const std::string path = Path(name);
        const auto size = want ? static_cast<long long>(want->size()) : -1ll;
        if (want) {
            names.push_back(name);
        }
        // Another library's calls.
        std::error_code error;
        const auto seen = std::filesystem::file_size(path, error);
        if ((error ? -1ll : static_cast<long long>(seen)) != size) {
            return Text("%s: another library finds %lld bytes, not %lld", path.c_str(), error ? -1ll : static_cast<long long>(seen), size);
        }
        struct stat status {};
        const long long host = linked::Stat(path.c_str(), &status) == 0 ? static_cast<long long>(status.st_size) : -1;
        const long long lhost = linked::Lstat(path.c_str(), &status) == 0 && S_ISREG(status.st_mode) ? static_cast<long long>(status.st_size) : -1;
        if (host != size || lhost != size || (linked::Access(path.c_str(), R_OK) == 0) != want.has_value()) {
            return Text("%s: stat %lld, lstat %lld, not %lld", path.c_str(), host, lhost, size);
        }
        if (ReadAll(linked::Open(path.c_str(), O_RDONLY, 0)) != want) {
            return path + ": read something else";
        }
        // stat64, lstat64, fstatat64: st_size is 48 bytes in.
        for (const std::uint32_t number : {195u, 196u, 327u}) {
            const std::uint32_t at = PutPath(kPath, path);
            const std::int32_t got = number == 327 ? Us().Call(number, {std::uint32_t(AT_FDCWD), at, kBuffer, 0})
                                                   : Us().Call(number, {at, kBuffer});
            std::int64_t bytes = -1;
            if (got == 0) {
                std::memcpy(&bytes, static_cast<const char*>(Us().At(kBuffer)) + 48, 8);
            }
            if (bytes != size) {
                return Text("%s: guest call %u finds %lld bytes, not %lld", path.c_str(), number, static_cast<long long>(bytes), size);
            }
        }
        if ((Us().Call(33, {PutPath(kPath, path), R_OK}) == 0) != want.has_value()) {
            return path + ": the guest's access()";
        }
        // By its whole path, or by its name in the open folder.
        std::int32_t folder = AT_FDCWD;
        if (random.Chance(30)) {
            folder = Us().Call(5, {PutPath(kPath, game), kArmDirectory, 0});
        }
        const std::int32_t fd = Us().Call(322, {static_cast<std::uint32_t>(folder), PutPath(kPath, folder == AT_FDCWD ? path : name), O_RDONLY, 0});
        std::optional<std::string> read;
        if (fd >= 0) {
            const std::int32_t length = Us().Call(3, {static_cast<std::uint32_t>(fd), kBuffer, kBufferSize});
            read = std::string(static_cast<const char*>(Us().At(kBuffer)), static_cast<std::size_t>(std::max(length, 0)));
            Us().Call(6, {static_cast<std::uint32_t>(fd)});
        }
        if (folder != AT_FDCWD) {
            Us().Call(6, {static_cast<std::uint32_t>(folder)});
        }
        if (read != want) {
            return path + ": the guest reads something else";
        }
    }
    std::sort(names.begin(), names.end());
    std::vector<std::string> found;
    const std::uint32_t number = random.Chance(50) ? 217 : 141;
    if (std::string broke = GuestNames(game, number, random.Chance(50) ? 48 : 4096, &found); !broke.empty()) {
        return broke;
    }
    if (found != names) {
        std::string list;
        for (const std::string& name : found) {
            list += " " + name;
        }
        return "the guest lists" + list;
    }
    return "";
}

}  // namespace

int main() {
    char folder[] = "/tmp/tb32-prop-linked-XXXXXX";
    g_folder = ::mkdtemp(folder);
    linked::Use(g_folder + "/lib/Android/obb", g_folder + "/records");
    linked::Use(g_folder + "/lib/Android/obb", g_folder + "/records");
    if (linked::Hook({"libstdc++.so.6"}) < 4) {
        std::printf("FAIL the calls of libstdc++ were not changed\n");
        return 1;
    }

    prop::Check("a game finds a whole expansion file or none, and the picked file stays", 600, [](prop::Random& random) {
        g_story.clear();
        World world(random);
        const std::uint32_t steps = 3 + random.Below(25);
        for (std::uint32_t i = 0; i < steps; ++i) {
            std::string broke = world.Step();
            if (broke.empty()) {
                broke = world.Look();
            }
            if (!broke.empty()) {
                return broke + g_story;
            }
        }
        return std::string();
    });

    static_cast<void>(std::system(("chmod -R u+rw '" + g_folder + "'; rm -rf '" + g_folder + "'").c_str()));
    return prop::Finish();
}
