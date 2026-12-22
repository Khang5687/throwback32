// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// `tb32-linked-archive <any-guest.apk> <cache-directory> [folder]`
//
// A game added by reference (GameLinks.kt) starts through a link to the file
// the user picked; the link moves to the library's copy while the game runs,
// and the user may delete the picked file after that. The guest must read its
// own archive all along: by the path it was given, which must look like a
// plain file, by the canonical path its Java half may hand it, and through
// what it already had open.
//
// [folder] is where the picked file lies, by default inside the cache
// directory. A folder below /storage/emulated/0 also shows that the guest's
// own /sdcard does not hide the file.
//
// One "LINKED <name> PASS|FAIL detail" line per check, then "LINKED DONE
// fails=N"; the exit status is 0 only when nothing failed.

#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

#include "armbat/a32_machine.h"
#include "armbat/guest_arena.h"
#include "armbat/guest_container.h"
#include "armbat/log.h"

namespace fs = std::filesystem;

int main(int argc, char** argv) {
    if (argc < 3) {
        std::fprintf(stderr, "usage: tb32-linked-archive <any-guest.apk> <cache-directory> [folder]\n");
        return 2;
    }
    const fs::path root = fs::absolute(argv[2]) / "linked-archive";
    std::error_code ignored;
    fs::remove_all(root, ignored);
    const fs::path cache = root / "container" / "cache";
    const fs::path links = root / "container" / "files" / "linked";
    const fs::path library = root / "shared" / "armbat";
    const fs::path downloads = argc > 3 ? fs::path(argv[3]) : root / "shared" / "Download";
    for (const fs::path& folder : {cache, links, library, downloads}) {
        fs::create_directories(folder);
    }
    const fs::path picked = downloads / "tb32-picked.apk";
    const fs::path placed = library / "game.apk";
    const fs::path link = links / "game.apk";
    fs::copy_file(argv[1], picked, fs::copy_options::overwrite_existing);
    fs::create_symlink(picked, link);
    std::ifstream file(picked, std::ios::binary);
    const std::string content{std::istreambuf_iterator<char>(file), {}};

    armbat::GuestContainer container;
    std::string error;
    if (!container.Start(&error)) {
        std::fprintf(stderr, "container: %s\n", error.c_str());
        return 125;
    }
    container.SetGuestStorage((root / "data").string(), (root / "obb").string(),
                              "dev.armbat.linked", library.string());
    const std::string report = container.LoadApk(link.string(), cache.string(), 0, &error);
    if (!error.empty()) {
        std::fputs(report.c_str(), stderr);
        std::fprintf(stderr, "error: %s\n", error.c_str());
        return 125;
    }

    // Opens the archive's library, and with it the libc the calls below find.
    if (container.FindExport("main") == 0) {
        std::fprintf(stderr, "error: no library exports main\n");
        return 125;
    }

    int fails = 0;
    const auto check = [&fails](const char* name, bool ok, const std::string& detail) {
        std::printf("LINKED %s %s %s\n", name, ok ? "PASS" : "FAIL", detail.c_str());
        std::fflush(stdout);
        fails += ok ? 0 : 1;
    };
    const auto call = [&container](const char* name,
                                   std::initializer_list<std::uint32_t> args) -> std::uint32_t {
        const std::uint32_t entry = container.FindExport(name);
        if (entry == 0) {
            std::fprintf(stderr, "error: the guest has no %s\n", name);
            std::_Exit(125);
        }
        return container.Machine().CallFunction(entry, args);
    };
    const std::uint32_t text = call("malloc", {PATH_MAX});
    const std::uint32_t answer = call("malloc", {PATH_MAX});
    const std::uint32_t bytes = call("malloc", {static_cast<std::uint32_t>(content.size() + 1)});
    if (text == 0 || answer == 0 || bytes == 0) {
        std::fprintf(stderr, "error: no guest memory\n");
        return 125;
    }

    const auto open = [&](const std::string& path) -> int {
        std::memcpy(container.Arena().Ptr(text), path.c_str(), path.size() + 1);
        return static_cast<int>(call("open", {text, 0}));
    };
    // Whether the guest reads the whole archive through `fd`, from its start.
    const auto reads = [&](int fd) {
        if (fd < 0 || call("lseek", {static_cast<std::uint32_t>(fd), 0, 0}) != 0) {
            return false;
        }
        const std::uint32_t count =
            call("read", {static_cast<std::uint32_t>(fd), bytes,
                          static_cast<std::uint32_t>(content.size() + 1)});
        return count == content.size() &&
               std::memcmp(container.Arena().Ptr(bytes), content.data(), content.size()) == 0;
    };
    const auto real = [&](const std::string& path) -> std::string {
        std::memcpy(container.Arena().Ptr(text), path.c_str(), path.size() + 1);
        if (call("realpath", {text, answer}) == 0) {
            return {};
        }
        return reinterpret_cast<const char*>(container.Arena().Ptr(answer));
    };

    const int early = open(link.string());
    check("read_by_its_path", reads(early), link.string());
    const std::string before = real(link.string());
    check("path_is_a_plain_file", before == link.string(), before);
    check("read_by_its_canonical_path", reads(open(picked.string())), picked.string());

    // The swap, as GameLinks makes it: the copy is complete, then one rename.
    fs::copy_file(picked, placed);
    fs::create_symlink(placed, links / ".game.apk.new");
    fs::rename(links / ".game.apk.new", link);
    check("open_file_after_swap", reads(early), "");
    fs::remove(picked);
    check("open_file_after_delete", reads(early), "");
    check("read_by_its_path_after_swap", reads(open(link.string())), "");
    const std::string after = real(link.string());
    check("path_is_a_plain_file_after_swap", after == link.string(), after);
    check("read_by_its_canonical_path_after_swap", reads(open(placed.string())), placed.string());

    std::printf("LINKED DONE fails=%d\n", fails);
    std::fflush(stdout);
    armbat::LogFlush();
    // _Exit, not return: see tests/run_tool.cpp.
    std::_Exit(fails == 0 ? 0 : 1);
}
