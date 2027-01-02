// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// The files a start leaves for the next one: which file of saved translations
// a machine gets, which files of other games are dropped, and the libraries
// taken out of an archive. A file that is used must be the one that a start
// with nothing on the disk would make.
#include "property.h"

#include <fcntl.h>
#include <sys/file.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <zlib.h>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "armbat/a32_machine.h"
#include "armbat/guest_apk.h"
#include "armbat/guest_arena.h"
#include "armbat/log.h"

namespace {

namespace fs = std::filesystem;
using armbat::A32Machine;

fs::path g_root;

fs::path Fresh(const char* name) {
    const fs::path folder = g_root / name;
    std::error_code ignored;
    fs::remove_all(folder, ignored);
    fs::create_directories(folder);
    return folder;
}

std::string Contents(const fs::path& path) {
    std::ifstream file(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

void WriteWhole(const fs::path& path, const std::string& bytes) {
    std::ofstream(path, std::ios::binary | std::ios::trunc) << bytes;
}

struct stat About(const fs::path& path) {
    struct stat about {};
    ::stat(path.c_str(), &about);
    return about;
}

// SaveTranslations and the switches count once for a process. How it ended,
// or "" when all is well.
std::string InChild(const std::function<void()>& body) {
    std::fflush(stdout);
    std::fflush(stderr);
    const pid_t child = ::fork();
    if (child == 0) {
        const rlimit none{1, 1};  // at 0 a core_pattern that is a pipe still runs
        ::setrlimit(RLIMIT_CORE, &none);
        body();
        std::exit(0);
    }
    int status = 0;
    if (child < 0 || ::waitpid(child, &status, 0) != child) {
        return "no process";
    }
    return WIFSIGNALED(status) ? "died of signal " + std::to_string(WTERMSIG(status))
           : status != 0       ? "ended with " + std::to_string(WEXITSTATUS(status))
                               : "";
}

// ---- One file for each kind of code ----

struct Settings {
    std::uint32_t bits;  // fastmem, linking, NEON with the guest's FPCR, cycle counting
};

using Files = std::map<std::string, std::string>;  // name -> the header, which holds the key

// The files that a process with these machines opens.
std::string Start(const fs::path& folder, const std::vector<Settings>& machines, std::uint32_t switched_off,
           std::uint32_t named_after, Files* files) {
    std::error_code ignored;
    fs::remove_all(folder, ignored);
    fs::create_directories(folder / "log" / "switches");
    char mask[16];
    std::snprintf(mask, sizeof mask, "%x", switched_off);
    WriteWhole(folder / "log" / "switches" / "debug.armbat.jitoff", mask);
    const std::string ended = InChild([&] {
        armbat::LogStart((folder / "log").string());
        armbat::GuestArena arena;
        std::vector<std::unique_ptr<A32Machine>> made;
        for (std::uint32_t i = 0; i <= machines.size(); ++i) {
            // The game's name is known before the first machine or after some.
            if (i == std::min<std::size_t>(named_after, machines.size())) {
                armbat::SaveTranslations((folder / "saved").string(), "game");
            }
            if (i < machines.size()) {
                A32Machine::Config config;
                config.fastmem = (machines[i].bits & 1) != 0;
                config.block_linking = (machines[i].bits & 2) != 0;
                config.neon_guest_fpcr = (machines[i].bits & 4) != 0;
                config.cycle_counting = (machines[i].bits & 8) != 0;
                config.processor_id = i;
                made.push_back(std::make_unique<A32Machine>(arena, config));
            }
        }
        armbat::LogStop();
    });
    for (const auto& entry : fs::directory_iterator(folder / "saved", ignored)) {
        (*files)[entry.path().filename().string()] = Contents(entry.path()).substr(0, 32);
    }
    return ended;
}

// Code made with other settings runs wrong, so it must not be found; code made
// with the same ones must be, whichever machine comes first and whenever the
// game's name is known.
std::string OneSetOfSettings(prop::Random& random) {
    const fs::path folder = Fresh("settings");
    // The switches of the code quality, 0x40 to 0x4000. Fast dispatch (4) is off:
    // its table is most of the work of making an x86-64 Jit.
    const std::uint32_t some = random.Below(0x200) << 6 | 4;
    std::uint32_t off[2] = {some, some};
    if (random.Chance(70)) {
        off[1] ^= 1u << (6 + random.Below(9));
    }
    std::vector<Settings> machines;
    const std::uint32_t count = 1 + random.Below(3);
    for (std::uint32_t i = 0; i < count; ++i) {
        machines.push_back({random.Below(16)});
    }
    std::map<std::pair<std::uint32_t, std::uint32_t>, std::pair<std::string, std::string>> alone;
    std::string what = "switches off " + std::to_string(off[0]) + " and " + std::to_string(off[1]) + ", machines";
    for (const Settings& machine : machines) {
        what += " " + std::to_string(machine.bits);
    }
    for (const std::uint32_t mask : off) {
        Files expected;
        for (const Settings& machine : machines) {
            auto& file = alone[{mask, machine.bits}];
            if (file.first.empty()) {
                Files files;
                const std::string ended = Start(folder, {machine}, mask, random.Below(2), &files);
                if (!ended.empty() || files.size() != 1) {
                    return what + ": one machine made " + std::to_string(files.size()) + " files, " + ended;
                }
                file = *files.begin();
            }
            expected.insert(file);
        }
        Files together;
        const std::string ended = Start(folder, machines, mask, random.Below(count + 1), &together);
        if (!ended.empty()) {
            return what + ": " + ended;
        }
        if (together != expected) {
            return what + ": together they made " + std::to_string(together.size()) + " files, not the " +
                   std::to_string(expected.size()) + " each made alone";
        }
    }
    for (const auto& [one, file] : alone) {
        for (const auto& [other, another] : alone) {
            if (one != other && file == another) {
                return what + ": switches off " + std::to_string(one.first) + " with machine " + std::to_string(one.second) + " and " +
                       std::to_string(other.first) + " with " + std::to_string(other.second) + " take each other's code";
            }
        }
    }
    return "";
}

// ---- All games' files stay under 1 GB ----

std::string OneFullFolder(prop::Random& random) {
    const fs::path folder = Fresh("trim");
    constexpr std::uint64_t kMegabyte = 1u << 20;
    constexpr std::uint64_t kRoom = (1024 - 256 - 128) * kMegabyte;  // beside a full file and code image of this game
    struct File {
        std::string name;
        std::uint64_t bytes;
        std::int64_t played;  // ns
        bool counts;          // another game's saved translations
        int held;             // the lock of a game that runs
    };
    std::vector<File> files;
    std::string what;
    const std::uint32_t count = random.Below(12);
    for (std::uint32_t i = 0; i < count; ++i) {
        File file{"", 0, 0, true, -1};
        const std::uint32_t kind = random.Below(10);
        // "game" is the one that starts; "game2" and "a.game-x" are others.
        static const char* const kGames[] = {"com.other", "game2", "a.game", "gam"};
        const std::string game = kGames[random.Below(4)];
        const std::string suffix = std::to_string(i) + (random.Chance(50) ? "-f1l1n1c0.tb32code" : "-f1l1n0c1.tb32code");
        if (kind == 0) {
            file.name = "game-" + suffix;
            file.counts = false;
        } else if (kind == 1) {
            file.name = game + std::to_string(i) + ".txt";
            file.counts = false;
        } else {
            file.name = game + suffix;
        }
        const std::uint32_t size = random.Below(300);
        file.bytes = random.Chance(15) ? size : size * kMegabyte;
        // Some within one second of each other.
        file.played = 1700000000000000000 + random.Range(0, random.Chance(50) ? 1000000000 : 1000000000000000);
        if (std::any_of(files.begin(), files.end(), [&](const File& f) { return f.played == file.played; })) {
            continue;
        }
        const fs::path path = folder / file.name;
        const int fd = ::open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
        if (fd < 0 || ::ftruncate(fd, static_cast<off_t>(file.bytes)) != 0) {
            return "can't make " + path.string();
        }
        const timespec times[2] = {{file.played / 1000000000, file.played % 1000000000}, {file.played / 1000000000, file.played % 1000000000}};
        ::futimens(fd, times);
        if (random.Chance(20)) {
            ::flock(fd, LOCK_EX);
            file.held = fd;
        } else {
            ::close(fd);
        }
        what += " " + file.name + ":" + std::to_string(file.bytes) + (file.held >= 0 ? ":held" : "") + "@" + std::to_string(file.played);
        files.push_back(file);
    }
    std::string broke = InChild([&] { armbat::SaveTranslations(folder.string(), "game"); });

    std::uint64_t left = 0;
    bool idle_left = false;
    std::int64_t newest_dropped = -1;
    std::uint64_t newest_dropped_bytes = 0;
    std::int64_t oldest_kept = INT64_MAX;
    for (const File& file : files) {
        const bool there = fs::exists(folder / file.name);
        if (!there && (!file.counts || file.held >= 0)) {
            broke = file.name + (file.counts ? ", which a running game holds," : ", which is not another game's,") + " was dropped";
        }
        if (there && file.counts) {
            left += file.bytes;
            if (file.held < 0) {
                idle_left = true;
                oldest_kept = std::min(oldest_kept, file.played);
            }
        } else if (!there && file.played > newest_dropped) {
            newest_dropped = file.played;
            newest_dropped_bytes = file.bytes;
        }
        if (file.held >= 0) {
            ::close(file.held);
        }
    }
    if (broke.empty() && left > kRoom && idle_left) {
        broke = std::to_string(left) + " bytes of other games are left";
    }
    if (broke.empty() && newest_dropped > oldest_kept) {
        broke = "a game played later was dropped before one played earlier";
    }
    if (broke.empty() && newest_dropped >= 0 && left + newest_dropped_bytes <= kRoom) {
        broke = "more was dropped than had to be";
    }
    return broke.empty() ? "" : broke + ":" + what;
}

// ---- The libraries of an archive ----

void Put16(std::string* out, std::uint32_t value) {
    out->push_back(static_cast<char>(value & 0xff));
    out->push_back(static_cast<char>(value >> 8 & 0xff));
}

void Put32(std::string* out, std::uint32_t value) {
    Put16(out, value & 0xffff);
    Put16(out, value >> 16);
}

using Libraries = std::map<std::string, std::string>;  // name -> bytes

std::string Archive(const Libraries& libraries) {
    std::string zip;
    std::string directory;
    for (const auto& [library, bytes] : libraries) {
        const std::string name = "lib/armeabi-v7a/" + library;
        const auto size = static_cast<std::uint32_t>(bytes.size());
        std::string common;  // what both headers hold, from the flags on
        Put32(&common, 0);
        Put32(&common, 0);
        Put32(&common, static_cast<std::uint32_t>(crc32(0, reinterpret_cast<const Bytef*>(bytes.data()), size)));
        Put32(&common, size);
        Put32(&common, size);
        Put32(&common, static_cast<std::uint32_t>(name.size()));
        Put32(&directory, 0x02014b50);
        Put32(&directory, 20 << 16 | 20);
        directory += common;
        Put32(&directory, 0);
        Put16(&directory, 0);
        Put32(&directory, 0);
        Put32(&directory, static_cast<std::uint32_t>(zip.size()));
        directory += name;
        Put32(&zip, 0x04034b50);
        Put16(&zip, 20);
        zip += common + name + bytes;
    }
    const auto start = static_cast<std::uint32_t>(zip.size());
    zip += directory;
    Put32(&zip, 0x06054b50);
    Put32(&zip, 0);
    Put16(&zip, static_cast<std::uint32_t>(libraries.size()));
    Put16(&zip, static_cast<std::uint32_t>(libraries.size()));
    Put32(&zip, static_cast<std::uint32_t>(directory.size()));
    Put32(&zip, start);
    Put16(&zip, 0);
    return zip;
}

std::int64_t Nanoseconds(const timespec& time) { return static_cast<std::int64_t>(time.tv_sec) * 1000000000 + time.tv_nsec; }

// Until a write gets a later time than every write before: the kernel's file
// times move in steps of a few ms, and two writes in one step look like one.
void NextFileTime() {
    const fs::path probe = g_root / "time";
    WriteWhole(probe, "");
    const std::int64_t before = Nanoseconds(About(probe).st_ctim);
    while (Nanoseconds(About(probe).st_ctim) == before) {
        std::this_thread::yield();
        ::chmod(probe.c_str(), 0600);
    }
}

// As a copy that keeps times does.
void KeepTimes(const fs::path& path, const struct stat& about) {
    const timespec times[2] = {about.st_atim, about.st_mtim};
    ::utimensat(AT_FDCWD, path.c_str(), times, 0);
}

// Two archives share one folder. Whatever happens between two starts, the
// files in it after a start are the libraries of its archive.
std::string OneLibraryFolder(prop::Random& random) {
    const fs::path root = Fresh("stamps");
    const fs::path folder = root / "app-libs";
    const fs::path stamps = root / "app-libs.stamps";
    static const char* const kNames[] = {"libmain.so", "libgame.so", "libc++_shared.so"};
    const std::uint32_t sizes = 1 + random.Below(3000);  // often the same in both archives
    const auto some_libraries = [&] {
        Libraries libraries;
        const std::uint32_t count = 1 + random.Below(3);
        for (std::uint32_t i = 0; i < count; ++i) {
            const char* const name = kNames[random.Below(3)];
            std::string bytes(random.Chance(80) ? sizes : sizes + random.Below(9), '\0');
            for (char& byte : bytes) {
                byte = static_cast<char>(random.Next());
            }
            libraries[name] = bytes;
        }
        return libraries;
    };
    const fs::path archives[2] = {root / "one.apk", root / "two.apk"};
    Libraries inside[2];
    // As small as a change can be: one byte.
    const auto one_byte_changed = [&](Libraries libraries) {
        std::string& bytes = std::next(libraries.begin(), random.Below(static_cast<std::uint32_t>(libraries.size())))->second;
        bytes[random.Below(static_cast<std::uint32_t>(bytes.size()))] ^= 1;
        return libraries;
    };
    // Two games are often the same size, and here made at the same time too.
    inside[0] = some_libraries();
    inside[1] = random.Chance(70) ? one_byte_changed(inside[0]) : some_libraries();
    NextFileTime();
    for (int i = 0; i < 2; ++i) {
        WriteWhole(archives[i], Archive(inside[i]));
    }

    std::string steps;
    int last = -1;  // the archive of the last start, when nothing happened since
    std::uint32_t used = 0;  // the archive of the last start
    const std::uint32_t count = 5 + random.Below(10);
    for (std::uint32_t step = 0; step < count; ++step) {
        // Every other step is a start, mostly from the archive of the last one.
        const std::uint32_t kind = step % 2 == 0 ? 0 : random.Below(100);
        const std::uint32_t which = random.Chance(70) ? used : 1 - used;
        const std::string name = kNames[random.Below(3)];
        const fs::path file = folder / name;
        const fs::path stamp = stamps / name;
        if (kind >= 20) {
            NextFileTime();
        }
        if (kind < 20) {
            const int archive = static_cast<int>(which);
            used = which;
            steps += " start " + std::to_string(archive);
            std::map<std::string, ino_t> before;
            for (const auto& [library, bytes] : inside[archive]) {
                before[library] = About(folder / library).st_ino;
            }
            armbat::GuestApk apk;
            std::string error;
            std::vector<armbat::GuestApk::ExtractedNative> found;
            if (!apk.Open(archives[archive].string(), &error)) {
                return error + ":" + steps;
            }
            const Libraries expected = inside[archive];
            if (random.Chance(15)) {
                // An update comes in while the game starts from the old one.
                steps += " with an update";
                NextFileTime();
                inside[archive] = some_libraries();
                WriteWhole(root / "new.apk", Archive(inside[archive]));
                fs::rename(root / "new.apk", archives[archive]);
                last = -1;
            }
            if (!apk.ExtractNativeLibraries(folder.string(), &found, &error) || found.size() != expected.size()) {
                return "no libraries, " + error + ":" + steps;
            }
            // The guest's linker takes whatever is there before the system's own.
            for (const auto& entry : fs::directory_iterator(folder)) {
                if (!expected.contains(entry.path().filename().string())) {
                    return entry.path().filename().string() + " is another archive's:" + steps;
                }
            }
            for (const auto& [library, bytes] : expected) {
                if (Contents(folder / library) != bytes) {
                    return library + " is not the archive's:" + steps;
                }
                if (last == archive && About(folder / library).st_ino != before[library]) {
                    return library + " was the same and was taken out again:" + steps;
                }
                // The stamps are written behind the start's back.
                const struct stat about = About(folder / library);
                const std::string line = "\n" + std::to_string(about.st_ino) + " " + std::to_string(about.st_size) + " " +
                                         std::to_string(Nanoseconds(about.st_mtim)) + " ";
                for (int i = 0; Contents(stamps / library).find(line) == std::string::npos; ++i) {
                    if (i == 10000) {
                        return library + " got no stamp:" + steps;
                    }
                    ::usleep(1000);
                }
            }
            last = inside[archive] == expected ? archive : -1;
            continue;
        }
        last = -1;
        if (kind < 55) {
            const bool keep = random.Chance(60);
            const bool in_place = random.Chance(50);
            steps += " archive " + std::to_string(which) + (in_place ? " written over" : " replaced") + (keep ? ", same time" : "");
            const struct stat about = About(archives[which]);
            const Libraries next = random.Chance(75) ? one_byte_changed(inside[which]) : some_libraries();
            inside[which] = next;
            if (in_place) {
                WriteWhole(archives[which], Archive(next));
            } else {
                WriteWhole(root / "new.apk", Archive(next));
                fs::rename(root / "new.apk", archives[which]);
            }
            if (keep) {
                KeepTimes(archives[which], about);
            }
        } else if (kind < 80) {
            std::string bytes = Contents(file);
            if (bytes.empty()) {
                continue;
            }
            const bool keep = random.Chance(60);
            steps += " " + name + " changed" + (keep ? ", same time" : "");
            const struct stat about = About(file);
            bytes[random.Below(static_cast<std::uint32_t>(bytes.size()))] ^= 1;
            WriteWhole(file, bytes);
            if (keep) {
                KeepTimes(file, about);
            }
        } else if (kind < 87) {
            steps += " " + name + " deleted";
            std::error_code ignored;
            fs::remove(file, ignored);
        } else if (kind < 93) {
            std::string text = Contents(stamp);
            if (text.empty()) {
                continue;
            }
            steps += " stamp of " + name + " damaged";
            if (random.Chance(50)) {
                text.resize(random.Below(static_cast<std::uint32_t>(text.size())));
            } else {
                text[random.Below(static_cast<std::uint32_t>(text.size()))] ^= 1;
            }
            WriteWhole(stamp, text);
        } else {
            // Another library's stamp in its place, and that library's file.
            const std::string other = kNames[random.Below(3)];
            if (!fs::exists(stamps / other) || !fs::exists(folder / other) || other == name) {
                continue;
            }
            steps += " " + other + " and its stamp copied over " + name;
            std::error_code ignored;
            fs::remove(file, ignored);
            fs::remove(stamp, ignored);
            fs::rename(folder / other, file, ignored);
            fs::rename(stamps / other, stamp, ignored);
        }
    }
    return "";
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: %s <cache folder>\n", argv[0]);
        return 2;
    }
    g_root = fs::path(argv[1]) / "prop-jitcache-files";
    std::error_code ignored;
    fs::remove_all(g_root, ignored);
    fs::create_directories(g_root);

    prop::Check("one file for each kind of code", 6, OneSetOfSettings);
    prop::Check("other games' files stay under their limit", 150, OneFullFolder);
    prop::Check("a kept library is the archive's", 40, OneLibraryFolder);

    fs::remove_all(g_root, ignored);
    return prop::Finish();
}
