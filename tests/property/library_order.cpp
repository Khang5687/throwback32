// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// When an archive's libraries open (GuestContainer::LoadApk, LateLibraryPath):
// not before the point where a phone opens them, if they would notice. A made-up
// Apportable game (tests/hard/apportable.c) loads libv.so, sets what the others
// read in their constructors, and loads those, in any order and by name or by
// path; each must have read what was set, whether they name each other by name
// or by a path of their maker's computer. And a library whose copy in the
// archive is scrambled, because the game unpacks the real one somewhere else,
// is the one at that path.
#include "property.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>
#include <thread>
#include <vector>

#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <zlib.h>

#include "armbat/guest_container.h"

namespace {

std::string g_cache;
std::string g_guests;

struct Entry {
    std::string name;
    std::string bytes;
};

std::string Read(const std::string& path) {
    std::ifstream file(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(file), {}};
}

void Write(const std::string& path, const std::string& bytes) {
    std::ofstream(path, std::ios::binary) << bytes;
}

void Put(std::string& out, std::uint64_t value, int bytes) {
    for (; bytes > 0; --bytes, value >>= 8) {
        out.push_back(static_cast<char>(value));
    }
}

// An APK with stored entries.
std::string Zip(const std::vector<Entry>& entries) {
    std::string out;
    std::string directory;
    for (const Entry& entry : entries) {
        std::string common;
        Put(common, 0, 8);  // flags, method, time, date
        Put(common, crc32(0, reinterpret_cast<const Bytef*>(entry.bytes.data()), static_cast<uInt>(entry.bytes.size())), 4);
        Put(common, entry.bytes.size(), 4);
        Put(common, entry.bytes.size(), 4);
        Put(common, entry.name.size(), 2);
        Put(common, 0, 2);
        Put(directory, 0x02014b50, 4);
        Put(directory, 20, 2);
        Put(directory, 20, 2);
        directory += common;
        Put(directory, 0, 10);  // comment, disk, attributes
        Put(directory, out.size(), 4);
        directory += entry.name;
        Put(out, 0x04034b50, 4);
        Put(out, 20, 2);
        out += common + entry.name + entry.bytes;
    }
    const std::size_t start = out.size();
    out += directory;
    Put(out, 0x06054b50, 4);
    Put(out, 0, 4);
    Put(out, entries.size(), 2);
    Put(out, entries.size(), 2);
    Put(out, directory.size(), 4);
    Put(out, start, 4);
    Put(out, 0, 2);
    return out;
}

// One library the game's Java side loads.
struct Load {
    std::string name;
    std::string given;       // a name or a path
    bool waits = false;      // stays closed until then
    bool scrambled = false;  // in the archive
};

struct Game {
    std::string apk;
    std::vector<Load> loads;
    int number = 0;  // what the Java side sets
    std::uint32_t target_sdk = 0;
};

template <typename T>
void Shuffle(prop::Random& random, std::vector<T>& list) {
    for (std::size_t at = list.size(); at > 1; --at) {
        std::swap(list[at - 1], list[random.Below(static_cast<std::uint32_t>(at))]);
    }
}

// Runs the game in this process; what broke, or "".
std::string Play(const Game& game) {
    // Never destroyed: guest threads still run when the game has played.
    armbat::GuestContainer& container = *new armbat::GuestContainer;
    std::string error;
    if (!container.Start(&error)) {
        return "start: " + error;
    }
    container.LoadApk(game.apk, g_cache, game.target_sdk, &error);
    if (!container.LibrariesLoaded()) {
        return "no libraries: " + error;
    }
    for (const Load& load : game.loads) {
        if (!load.scrambled && container.LateLibraryPath(load.name).empty() == load.waits) {
            return load.name + (load.waits ? " is open" : " is closed") + " after launch";
        }
    }
    const std::uint32_t set = container.FindExport("v_set");
    std::string broke;
    std::thread java([&] {
        std::uint32_t low = 0;
        std::uint32_t high = 0;
        if (set == 0 || !container.RunOnGuestThread(set, {static_cast<std::uint32_t>(game.number), 0}, &low, &high)) {
            broke = "v_set did not run";
            return;
        }
        for (const Load& load : game.loads) {
            // GuestNatives.libraryLoaded, without its JNI.
            std::vector<armbat::GuestContainer::GuestExport> exports = container.BionicExports();
            if (const std::string path = container.LateLibraryPath(load.given); !path.empty()) {
                armbat::GuestContainer::GuestFile file;
                std::string why;
                if (!container.OpenGuestFile(path, &file, &why)) {
                    broke = load.given + ": " + why;
                    return;
                }
                container.CallHere(file.on_load, 0, 0, &low);
                exports = file.exports;
            } else {
                container.CallOnLoad(load.given, &low);
            }
            const std::string method = "Java_dev_armbat_test_Apportable_" + load.name;
            const auto native = std::find_if(exports.begin(), exports.end(),
                                             [&](const auto& entry) { return entry.symbol == method; });
            if (native == exports.end()) {
                broke = load.given + ": " + method + " is not there";
                return;
            }
            const int want = (load.waits ? game.number : 7) * 10 + 1;
            if (!container.RunOnGuestThread(native->address, {0, 0}, &low, &high) || static_cast<int>(low) != want) {
                broke = load.given + ": " + method + " answers " + std::to_string(low) + ", not " + std::to_string(want);
                return;
            }
        }
    });
    java.join();
    return broke;
}

// Runs it in a process of its own: a container is one per process, and a
// constructor that reads too early ends it.
std::string PlayApart(const Game& game) {
    int ends[2];
    if (pipe(ends) != 0) {
        return "no pipe";
    }
    const pid_t child = fork();
    if (child == 0) {
        const std::string broke = Play(game);
        _exit(write(ends[1], broke.data(), broke.size()) < 0 ? 3 : 0);
    }
    close(ends[1]);
    std::string broke;
    char part[512];
    for (ssize_t got; (got = read(ends[0], part, sizeof(part))) > 0;) {
        broke.append(part, static_cast<std::size_t>(got));
    }
    close(ends[0]);
    int status = 0;
    waitpid(child, &status, 0);
    if (WIFSIGNALED(status)) {
        return "the game died of signal " + std::to_string(WTERMSIG(status));
    }
    return WEXITSTATUS(status) != 0 ? "the game ended, exit " + std::to_string(WEXITSTATUS(status)) : broke;
}

std::string LoadsAsAPhoneDoes(prop::Random& random) {
    const std::string folder = g_cache + "/unpacked";
    mkdir(folder.c_str(), 0700);
    // libthree.so asks libtwo.so, which asks libone.so, which asks libv.so.
    std::vector<std::string> names = {"one", "two", "three"};
    names.resize(1 + random.Below(3));
    names.push_back("own");
    Game game;
    game.apk = g_cache + "/game.apk";
    game.number = static_cast<int>(random.Range(1, 9999));
    // Android's linker takes a path for the name at its end for an app of that time only.
    const bool paths = random.Below(2) == 0;
    game.target_sdk = paths ? 14 : 0;
    const std::string guests = g_guests + (paths ? "-paths" : "");
    std::vector<Entry> entries = {{"lib/armeabi-v7a/libv.so", Read(guests + "/libv.so")}};
    for (const std::string& name : names) {
        const std::string file = "lib" + name + ".so";
        const std::string path = folder + "/" + file;
        std::string bytes = Read(guests + "/" + file);
        Load load{name, name, name != "own"};
        const std::uint32_t how = random.Below(4);
        if (how != 0) {
            load.given = path;
            Write(path, how == 1 ? "" : bytes);  // an empty stand-in, or the library itself
        }
        if (how == 3 && name == "own") {  // the archive's is noise behind its headers
            load.scrambled = true;
            for (std::size_t at = 52 + 32 * 10; at < bytes.size(); ++at) {
                bytes[at] = static_cast<char>(random.Below(256));
            }
        }
        game.loads.push_back(load);
        entries.push_back({"lib/armeabi-v7a/" + file, bytes});
    }
    Shuffle(random, entries);
    Shuffle(random, game.loads);
    Write(game.apk, Zip(entries));
    std::string broke = PlayApart(game);
    if (!broke.empty()) {
        broke += std::string(paths ? " (by path" : " (by name") + ", set " + std::to_string(game.number) + ", loads";
        for (const Load& load : game.loads) {
            broke += " " + load.given + (load.scrambled ? " (scrambled)" : "");
        }
        broke += ")";
    }
    return broke;
}

// A copy has the same name and the same bytes.
std::string KnowsACopy(prop::Random& random) {
    static armbat::GuestContainer& container = *new armbat::GuestContainer;
    static const std::string own = Read(g_guests + "/libown.so");
    static const bool started = [] {
        Write(g_cache + "/copy.apk", Zip({{"lib/armeabi-v7a/libown.so", own}}));
        std::string error;
        const bool ok = container.Start(&error);
        container.LoadApk(g_cache + "/copy.apk", g_cache, 0, &error);
        return ok && container.LibrariesLoaded();
    }();
    if (!started) {
        return "no world";
    }
    const auto size = static_cast<std::uint32_t>(own.size());
    std::string bytes = own;
    std::string name = "libown.so";
    const std::uint32_t change = random.Below(5);
    if (change == 0) {
        const std::uint32_t at = random.Below(size);
        bytes[at] = static_cast<char>(bytes[at] ^ (1 << random.Below(8)));
    } else if (change == 1) {
        bytes.resize(random.Below(size));
    } else if (change == 2) {
        bytes.push_back('\0');
    } else if (change == 3) {
        name = "libother.so";
    }
    const std::string path = g_cache + "/" + name;
    Write(path, bytes);
    const bool answer = container.IsArchiveCopy(path);
    unlink(path.c_str());
    if (container.IsArchiveCopy(path)) {
        return "a missing file is a copy";
    }
    return answer == (change == 4) ? "" : "change " + std::to_string(change) + ": " + (answer ? "a copy" : "no copy");
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 3) {
        std::fprintf(stderr, "usage: tb32-prop-library_order <folder> <build>/bench\n");
        return 2;
    }
    g_cache = argv[1];
    g_guests = std::string(argv[2]) + "/apportable";
    prop::Check("order: each library reads what the game's Java side set before it loaded it", 12, LoadsAsAPhoneDoes);
    prop::Check("order: a file is the archive's library when it has its name and its bytes", 200, KnowsACopy);
    const int answer = prop::Finish();
    std::fflush(stdout);
    std::_Exit(answer);  // guest threads still run
}
