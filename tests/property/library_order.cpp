// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// When an archive's libraries open (GuestContainer::LibraryPath, OpenGuestFile):
// at the point where a phone opens them, when the game's Java side loads them,
// and with them what they need. A made-up Apportable game (tests/hard/apportable.c,
// as The Blockheads) loads libv.so, sets what the others read in their
// constructors, and loads those, in any order and by name or by path; each must
// have read what was set, whether they name each other by name or by a path of
// their maker's computer (Slug it Out!). A library of the game that has the name
// of a system one is the game's. A library whose copy in the archive is
// scrambled, because the game unpacks the real one somewhere else, is the one at
// that path. A mod's library (tests/hard/mod_order.c, as PvZ TV Touch) finds the
// engine that was loaded before it. Each library lands at the same address
// whatever the order. And <data folder>/lib is the folder the game's libraries
// are in, as on a phone. A native activity is given the folders its Java side is.
#include "property.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <thread>
#include <vector>

#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <zlib.h>

#include "armbat/guest_arena.h"
#include "armbat/guest_container.h"
#include "armbat/guest_heap.h"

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
    std::string given;               // a name or a path
    std::vector<std::string> needs;  // whose natives come with it
    bool scrambled = false;          // in the archive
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

// Where the app keeps the game. Without a data folder the container picks one.
struct Home {
    std::string data;
    std::string shared;  // what the game sees as /sdcard
    std::string package;
    std::string cache;
    std::string installed;    // the installer's library folder: the root module, not the container
    bool boots_first = false;  // the module may boot the guest before it knows that folder
};

// The game's world with nothing loaded yet. Never destroyed: guest threads still
// run when the game has played. Null, and `why` says it, when it does not start.
armbat::GuestContainer* Launch(const std::string& apk, std::uint32_t target_sdk, std::string* why,
                               const Home& home = {}) {
    auto* const container = new armbat::GuestContainer;
    const std::string cache = home.cache.empty() ? g_cache : home.cache;
    if (!home.data.empty()) {
        container->SetGuestStorage(home.data, "", home.package, home.shared);
    }
    if (home.boots_first && !container->Boot(cache, why)) {
        return nullptr;
    }
    container->SetNativeLibraryDir(home.installed);
    if (!container->Start(why)) {
        return nullptr;
    }
    container->LoadApk(apk, cache, target_sdk, why);
    return container->LibrariesLoaded() ? container : nullptr;
}

// GuestNatives.libraryLoaded, without its JNI.
bool LoadLibrary(armbat::GuestContainer& container, const std::string& given, armbat::GuestContainer::GuestFile* file,
                 std::string* why) {
    std::uint32_t version = 0;
    return container.OpenGuestFile(container.LibraryPath(given), file, why) &&
           (file->on_load == 0 || container.CallHere(file->on_load, 0, 0, &version));
}

// What the native method answers, or -1 when the library does not have it.
long long Ask(armbat::GuestContainer& container, const armbat::GuestContainer::GuestFile& file,
              const std::string& method) {
    const auto native =
        std::find_if(file.exports.begin(), file.exports.end(), [&](const auto& entry) { return entry.symbol == method; });
    std::uint32_t low = 0;
    std::uint32_t high = 0;
    return native != file.exports.end() && container.RunOnGuestThread(native->address, {0, 0}, &low, &high) ? low : -1;
}

const std::string kMethods = "Java_dev_armbat_test_Apportable_";

// Runs the game in this process; what broke, or "".
std::string Play(const Game& game) {
    std::string broke;
    armbat::GuestContainer* const world = Launch(game.apk, game.target_sdk, &broke);
    if (world == nullptr) {
        return "launch: " + broke;
    }
    armbat::GuestContainer& container = *world;
    std::thread java([&] {
        armbat::GuestContainer::GuestFile file;
        if (!LoadLibrary(container, "v", &file, &broke)) {
            return;
        }
        const std::uint32_t set = container.FindExport("v_set");
        std::uint32_t low = 0;
        std::uint32_t high = 0;
        if (set == 0 || !container.RunOnGuestThread(set, {static_cast<std::uint32_t>(game.number), 0}, &low, &high)) {
            broke = "v_set did not run";
            return;
        }
        for (const Load& load : game.loads) {
            if (!LoadLibrary(container, load.given, &file, &broke)) {
                broke = load.given + ": " + broke;
                return;
            }
            const long long want = (load.name == "own" ? 7 : game.number) * 10 + 1;
            const long long got = Ask(container, file, kMethods + load.name);
            if (got != want) {
                broke = load.given + " answers " + std::to_string(got) + ", not " + std::to_string(want);
                return;
            }
            for (const std::string& needed : load.needs) {
                // Its JNI_OnLoad may not have run yet.
                if (Ask(container, file, kMethods + needed) / 10 != game.number) {
                    broke = load.given + " has no native method of lib" + needed + ".so, which it needs";
                    return;
                }
            }
        }
    });
    java.join();
    return broke;
}

// Runs it in a process of its own: a container is one per process, and a
// constructor that reads too early ends it.
template <typename Run>
std::string Apart(const Run& run) {
    int ends[2];
    if (pipe(ends) != 0) {
        return "no pipe";
    }
    const pid_t child = fork();
    if (child == 0) {
        const std::string broke = run();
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
    // libthree.so asks libtwo.so, which asks libone.so, which asks libv.so. And
    // libfour.so asks libicuuc.so, which a phone has one of, too.
    std::vector<std::string> names = {"one", "two", "three"};
    names.resize(1 + random.Below(3));
    names.insert(names.end(), {"icuuc", "four", "own"});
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
        Load load{name, name, {}};
        if (name == "two" || name == "three") {
            load.needs = {"one"};
        } else if (name == "four") {
            load.needs = {"icuuc"};
        }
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
    std::string broke = Apart([&] { return Play(game); });
    if (!broke.empty()) {
        broke += std::string(paths ? " (by path" : " (by name") + ", set " + std::to_string(game.number) + ", loads";
        for (const Load& load : game.loads) {
            broke += " " + load.given + (load.scrambled ? " (scrambled)" : "");
        }
        broke += ")";
    }
    return broke;
}

// The engine is loaded, then the mod that hooks it. No launch may open the mod
// before that, however the archive lists the two.
std::string AModFindsItsEngine(prop::Random& random) {
    std::vector<Entry> entries;
    for (const char* file : {"libtb32_engine.so", "libtb32_mod.so"}) {
        entries.push_back({std::string("lib/armeabi-v7a/") + file, Read(g_guests + "/" + file)});
    }
    Shuffle(random, entries);
    const std::string apk = g_cache + "/mod.apk";
    Write(apk, Zip(entries));
    const bool engine_first = random.Below(4) != 0;
    return Apart([&]() -> std::string {
        std::string why;
        armbat::GuestContainer* const container = Launch(apk, 0, &why);
        armbat::GuestContainer::GuestFile engine;
        armbat::GuestContainer::GuestFile mod;
        if (container == nullptr || (engine_first && !LoadLibrary(*container, "tb32_engine", &engine, &why)) ||
            !LoadLibrary(*container, "tb32_mod", &mod, &why)) {
            return why;
        }
        const long long found = Ask(*container, mod, "Java_dev_armbat_test_Mod_found");
        return found == (engine_first ? 1 : 0) ? "" : "the mod's constructor found " + std::to_string(found) + " engines";
    });
}

// Saved translations are of use only when the next start has the same code at the
// same address, and a game may load its libraries in another order then.
std::string SameAddressInAnyOrder(prop::Random& random) {
    std::vector<std::string> names = {"v", "one", "two", "three", "icuuc", "four", "own"};
    std::vector<Entry> entries;
    for (const std::string& name : names) {
        entries.push_back({"lib/armeabi-v7a/lib" + name + ".so", Read(g_guests + "/lib" + name + ".so")});
    }
    Shuffle(random, entries);
    const std::string apk = g_cache + "/places.apk";
    Write(apk, Zip(entries));
    std::string first;
    for (int start = 0; start < 2; ++start) {
        names.erase(names.begin());
        Shuffle(random, names);
        names.insert(names.begin(), "v");  // the others' constructors ask it
        const std::string now = Apart([&]() -> std::string {
            std::string why;
            armbat::GuestContainer* const container = Launch(apk, 0, &why);
            if (container == nullptr) {
                return why;
            }
            std::vector<std::string> places;
            for (const std::string& name : names) {
                armbat::GuestContainer::GuestFile file;
                if (!LoadLibrary(*container, name, &file, &why)) {
                    return why;
                }
                if (name == "v") {
                    const std::uint32_t set = container->FindExport("v_set");
                    std::uint32_t ignored = 0;
                    container->CallHere(set, 1, 0, &ignored);
                    places.push_back("v_set " + std::to_string(set));
                }
                for (const auto& entry : file.exports) {
                    places.push_back(entry.symbol + " " + std::to_string(entry.address));
                }
            }
            std::sort(places.begin(), places.end());
            places.erase(std::unique(places.begin(), places.end()), places.end());
            std::string text;
            for (const std::string& place : places) {
                text += place + "\n";
            }
            return text;
        });
        if (std::count(now.begin(), now.end(), '\n') != static_cast<long>(names.size())) {
            return "not one address for each: " + now;
        }
        if (start != 0 && now != first) {
            return "first\n" + first + "then\n" + now;
        }
        first = now;
    }
    return "";
}

// Unity 4's libmain.so opens the engine as <data folder>/lib/libunity.so. By any
// name of that folder, and by its own name, a library is one library: Glu's
// stand-in for libmono.so loads the real one when its JNI_OnLoad runs, and a
// second copy of it never learns where that is. A file of the game's own in the
// folder stays its own, and a library nobody has is missing.
std::string DataFolderHasTheLibraries(prop::Random& random) {
    const std::string apk = g_cache + "/link.apk";
    Write(apk, Zip({{"lib/armeabi-v7a/libtb32_link.so", Read(g_guests + "/libtb32_link.so")},
                    {"lib/armeabi-v7a/libtb32_engine.so", Read(g_guests + "/libtb32_engine.so")}}));
    const std::string engine = Read(g_guests + "/libtb32_engine.so");
    Home home;
    home.package = "com.old.game";
    std::vector<std::string> names = {"libtb32_engine.so", "/data/data/com.old.game/lib/libtb32_engine.so",
                                      "/data/user/0/com.old.game/lib/libtb32_engine.so"};
    const bool module = random.Below(3) == 0;
    bool made = false;
    if (module) {
        // The root module: an installed app, whose data folder has the installer's link.
        const std::string app = g_cache + "/installed";
        home.data = app + "/com.old.game";
        home.cache = home.data + "/code_cache";
        home.installed = app + "/lib/arm";
        home.boots_first = random.Below(2) == 0;
        std::filesystem::create_directories(home.cache);
        std::filesystem::create_directories(home.installed);
        Write(home.installed + "/libtb32_engine.so", engine);
        std::filesystem::remove(home.data + "/lib");
        std::filesystem::create_directory_symlink(home.installed, home.data + "/lib");
        names.push_back(home.installed + "/libtb32_engine.so");
    } else {
        // The container: on shared storage, or inside its own folder. No link there.
        home.data = g_cache + (random.Below(2) == 0 ? "/shared/com.old.game" : "/files/guest");
        std::filesystem::remove_all(home.data);
        made = random.Below(2) == 0;
        if (made) {
            std::filesystem::create_directories(home.data + "/lib");
            Write(home.data + "/lib/libmade.so", Read(g_guests + "/libtb32_mod.so"));
            if (random.Below(2) == 0) {
                Write(home.data + "/lib/libtb32_engine.so", engine);
            }
        }
    }
    const std::string folder = home.data + "/lib";
    names.push_back(folder + "/libtb32_engine.so");
    const std::uint32_t target = random.Below(2) == 0 ? 16 : 28;
    Shuffle(random, names);
    return Apart([&]() -> std::string {
        std::string why;
        armbat::GuestContainer* const container = Launch(apk, target, &why, home);
        if (container == nullptr) {
            return "launch: " + why;
        }
        const std::uint32_t open = container->FindExport("link_open");
        const std::uint32_t text = container->Heap().Allocate(4096);
        if (open == 0 || text == 0) {
            return "no link_open";
        }
        const auto handle = [&](const std::string& path) {
            std::memcpy(container->Arena().Ptr(text), path.c_str(), path.size() + 1);
            std::uint32_t low = 0;
            std::uint32_t high = 0;
            return container->RunOnGuestThread(open, {text, 0}, &low, &high) ? low : 0;
        };
        const std::uint32_t first = handle(names[0]);
        for (const std::string& name : names) {
            const std::uint32_t now = handle(name);
            if (now == 0 || now != first) {
                return name + (now == 0 ? " is missing" : " is another library than " + names[0]);
            }
        }
        if ((handle(folder + "/libmade.so") != 0) != made) {
            return made ? "the game's own file is missing" : "a file nobody made opens";
        }
        return handle(folder + "/libnobody.so") != 0 ? "a missing library opens" : "";
    });
}

// A native activity's external folder is Android/data/<package>/files, as
// getExternalFilesDir() answers it, whether the private one is apart from it
// (a game added new) or the same (GuestStorage.kt). The root module names no
// shared storage; its two folders stay one.
std::string AnActivityGetsItsFolders(prop::Random& random) {
    const std::string apk = g_cache + "/link.apk";
    Write(apk, Zip({{"lib/armeabi-v7a/libtb32_link.so", Read(g_guests + "/libtb32_link.so")}}));
    Home home;
    home.package = "com.old.game";
    const std::string tree = g_cache + "/tree";
    const std::uint32_t kind = random.Below(3);
    home.data = tree + (kind == 0 ? "/Android/private/" : "/Android/data/") + home.package;
    home.shared = kind == 2 ? "" : tree;
    const std::string external = (kind == 0 ? tree + "/Android/data/" + home.package : home.data) + "/files";
    return Apart([&]() -> std::string {
        std::string why;
        armbat::GuestContainer* const container = Launch(apk, 16, &why, home);
        if (container == nullptr) {
            return "launch: " + why;
        }
        container->StartNativeActivity(std::string(), "link_activity");
        for (const std::uint32_t which : {0u, 1u}) {
            std::uint32_t text = 0;
            if (!container->CallHere(container->FindExport("link_folder"), which, 0, &text) || text == 0) {
                return "no folder";
            }
            const std::string got = reinterpret_cast<const char*>(container->Arena().Ptr(text));
            if (got != (which == 0 ? home.data + "/files" : external)) {
                return (which == 0 ? "internal " : "external ") + got;
            }
        }
        return "";
    });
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
    prop::Check("order: a mod's constructor finds the engine loaded before it", 6, AModFindsItsEngine);
    prop::Check("order: a library has the same address whatever is loaded first", 6, SameAddressInAnyOrder);
    prop::Check("order: the data folder's lib has the archive's libraries", 24, DataFolderHasTheLibraries);
    prop::Check("order: a native activity gets its private and its external folder", 9, AnActivityGetsItsFolders);
    prop::Check("order: a file is the archive's library when it has its name and its bytes", 200, KnowsACopy);
    const int answer = prop::Finish();
    std::fflush(stdout);
    std::_Exit(answer);  // guest threads still run
}
