// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// `tb32-prop-sysroot_processes <cache-directory>`
//
// The guest's Android libraries are unpacked on an app's first start
// (runtime/src/bionic/guest_sysroot.cpp), and an app may start several
// processes at once: Rolling Sky right after its install has three. Each one
// must have every file whole when its Materialize returns, and a file another
// process may have mapped is not written or replaced any more. Before, the
// processes shared one temporary name, one of them failed, and its game died at
// the first native method ("No implementation found").
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <string>
#include <vector>

#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "armbat/guest_container.h"
#include "armbat/guest_sysroot.h"
#include "property.h"

namespace {

namespace fs = std::filesystem;

struct File {
    std::string bytes;
    ino_t inode;
    bool operator==(const File&) const = default;
};

std::map<std::string, File> FilesOf(const fs::path& directory) {
    std::map<std::string, File> files;
    for (const fs::directory_entry& entry : fs::directory_iterator(directory)) {
        std::ifstream file(entry.path(), std::ios::binary);
        struct stat about {};
        ::stat(entry.path().c_str(), &about);
        files[entry.path().filename().string()] =
            File{std::string(std::istreambuf_iterator<char>(file), {}), about.st_ino};
    }
    return files;
}

std::map<std::string, File> g_whole;  // one process alone made these

std::string StartTogether(prop::Random& random, const fs::path& directory) {
    fs::remove_all(directory);
    // What a start that was killed left behind: some files, one of them half.
    if (random.Chance(50)) {
        fs::create_directories(directory);
        for (const auto& [name, file] : g_whole) {
            if (random.Chance(30)) {
                std::ofstream(directory / name, std::ios::binary)
                    << (random.Chance(20) ? file.bytes.substr(0, file.bytes.size() / 2) : file.bytes);
            }
        }
        std::ofstream(directory / "libc.so.tmp", std::ios::binary) << "half";
    }
    struct Shared {
        std::atomic<int> ready;
    };
    auto* const shared = static_cast<Shared*>(
        ::mmap(nullptr, sizeof(Shared), PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0));
    const int processes = 2 + static_cast<int>(random.Below(4));
    std::vector<pid_t> children;
    std::fflush(stdout);  // or every child prints it again
    for (int i = 0; i < processes; ++i) {
        const pid_t child = ::fork();
        if (child == 0) {
            shared->ready.fetch_add(1);
            while (shared->ready.load() < processes) {
            }
            armbat::GuestSysroot sysroot(directory.string());
            std::string error;
            if (!sysroot.Materialize(&error)) {
                std::printf("  process %d: %s\n", i, error.c_str());
                std::fflush(stdout);
                shared->ready.fetch_add(1);
                ::_exit(1);
            }
            // Its files now, and again when the others are done with theirs.
            const auto mine = FilesOf(directory);
            shared->ready.fetch_add(1);
            while (shared->ready.load() < 2 * processes) {
                ::usleep(200);
            }
            const auto later = FilesOf(directory);
            for (const auto& [name, file] : g_whole) {
                const auto found = mine.find(name);
                if (found == mine.end() || found->second.bytes != file.bytes) {
                    ::_exit(2);
                }
                if (!(later.at(name) == found->second)) {
                    ::_exit(3);
                }
            }
            ::_exit(0);
        }
        children.push_back(child);
    }
    std::string wrong;
    for (const pid_t child : children) {
        int status = 0;
        ::waitpid(child, &status, 0);
        if (status != 0) {
            const int code = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
            wrong = code == 1   ? "a process got no guest libraries"
                    : code == 2 ? "a process went on with a file missing or not whole"
                    : code == 3 ? "a file changed after a process had started to use it"
                                : "a process died";
        }
    }
    ::munmap(shared, sizeof(Shared));
    return wrong.empty() ? "" : std::to_string(processes) + " processes: " + wrong;
}

// A world without the archive's libraries says so: the root module tells the
// game its library did not load.
std::string NoLibraries(const fs::path& directory) {
    fs::create_directories(directory);
    std::ofstream(directory / "empty.apk", std::ios::binary) << std::string("PK\5\6", 4) + std::string(18, '\0');
    armbat::GuestContainer container;
    std::string error;
    if (!container.Start(&error)) {
        return "the container did not start: " + error;
    }
    container.LoadApk((directory / "empty.apk").string(), (directory / "cache").string(), 0, &error);
    return container.LibrariesLoaded() ? "an archive without libraries has them loaded" : "";
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: %s <cache-directory>\n", argv[0]);
        return 2;
    }
    const fs::path directory = fs::path(argv[1]) / "sysroot-processes";
    fs::remove_all(directory);
    fs::create_directories(directory);
    {
        armbat::GuestSysroot alone((directory / "alone").string());
        std::string error;
        if (!alone.Materialize(&error)) {
            std::printf("FAIL one process alone: %s\n", error.c_str());
            return 1;
        }
        g_whole = FilesOf(directory / "alone");
    }
    prop::Check("processes that start at once each have every file", 40,
                [&](prop::Random& random) { return StartTogether(random, directory / "shared"); });
    prop::Check("a world without the archive's libraries says so", 1,
                [&](prop::Random&) { return NoLibraries(directory / "none"); });
    fs::remove_all(directory);
    return prop::Finish();
}
