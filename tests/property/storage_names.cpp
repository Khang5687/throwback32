// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// `tb32-prop-storage_names <cache-directory>`
//
// Shared storage takes "android/obb" for "Android/obb". A guest that writes the
// folders of its own tree with other capital letters, under any of the names
// the tree has, opens the same file (SharedStorageName in
// runtime/src/runtime/guest_container.cpp). Angry Birds Go's engine writes
// every path in small letters: its data file was missing, and the game crashed.
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <utility>
#include <vector>

#include <fcntl.h>
#include <unistd.h>

#include "armbat/a32_machine.h"
#include "armbat/guest_arena.h"
#include "armbat/guest_container.h"
#include "property.h"

namespace {

namespace fs = std::filesystem;

constexpr std::uint32_t kCode = 0x00100000;
constexpr std::uint32_t kText = kCode + 0x1000;
constexpr const char* kPackage = "com.Exient.Game_1";

armbat::GuestContainer* g_container;
std::string g_shared;

// What a guest reads from `path` through open(2) and read(2).
std::string Read(const std::string& path) {
    auto& arena = g_container->Arena();
    auto& machine = g_container->Machine();
    std::memcpy(arena.Ptr(kText), path.c_str(), path.size() + 1);
    const auto call = [&](std::uint32_t number, std::uint32_t a, std::uint32_t b, std::uint32_t c) {
        return static_cast<std::int32_t>(machine.CallFunction(kCode, {a, b, c, number}));
    };
    const std::int32_t fd = call(5, kText, O_RDONLY, 0);
    if (fd < 0) {
        return "error " + std::to_string(-fd);
    }
    const std::int32_t count = call(3, static_cast<std::uint32_t>(fd), kText, 0x800);
    call(6, static_cast<std::uint32_t>(fd), 0, 0);
    return std::string(reinterpret_cast<const char*>(arena.Ptr(kText)),
                       static_cast<std::size_t>(count < 0 ? 0 : count));
}

// As it is, all small, all big, or any mix.
std::string Respell(prop::Random& random, std::string folder) {
    const std::uint32_t how = random.Below(4);
    for (char& letter : folder) {
        const bool small = letter >= 'a' && letter <= 'z';
        const bool big = letter >= 'A' && letter <= 'Z';
        if ((how == 1 && big) || (how == 2 && small) || (how == 3 && (small || big) && random.Chance(50))) {
            letter = static_cast<char>(letter ^ 0x20);
        }
    }
    return folder;
}

std::string OpensItsFile(prop::Random& random) {
    const std::vector<std::string> roots = {g_shared, "/sdcard", "/storage/emulated/0",
                                            "/storage/self/primary"};
    // A folder the container knows, and a file below it whose name keeps its letters.
    const std::string package = std::string("/") + kPackage;
    const std::vector<std::pair<std::string, std::string>> files = {
        {"/Android/obb" + package, "/main.4.obb"},
        {"/Android/data" + package, "/files/Save.dat"},
        {"/Android/media", "/com.other/Tune.mp3"},
        {"", "/Pictures/Android/Obb/a.png"},
        {"", "/androids.txt"},
    };
    const auto& [folder, file] = random.Pick(files);
    const std::string root = Respell(random, random.Pick(roots));
    const std::string path = root + Respell(random, folder) + file;
    const std::string read = Read(path);
    return read == folder + file ? "" : path + " gave " + read;
}

// A name that only begins like a known folder is another one.
std::string LeavesOthersAlone(prop::Random& random) {
    const std::vector<std::string> names = {
        std::string("/sdcard/Android/obb/") + kPackage + "2/main.4.obb",
        "/sdcard/Android/obbs/main.4.obb", "/sdcards/androids.txt", g_shared + "2/androids.txt"};
    const std::string path = random.Pick(names);
    const std::string read = Read(path);
    return read == "error 2" ? "" : path + " gave " + read;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: tb32-prop-storage_names <cache-directory>\n");
        return 2;
    }
    const fs::path root = fs::absolute(argv[1]) / "storage-names";
    std::error_code ignored;
    fs::remove_all(root, ignored);
    // As the app's: the guest's storage lies inside the app's own folder there.
    const fs::path shared = root / "Storage/Android/data/dev.App/files/armbat";
    const fs::path data = shared / "Android/data" / kPackage;
    const fs::path obb = shared / "Android/obb" / kPackage;
    g_shared = shared.string();
    for (const std::string& name :
         {std::string("/Android/obb/") + kPackage + "/main.4.obb",
          std::string("/Android/data/") + kPackage + "/files/Save.dat",
          std::string("/Android/media/com.other/Tune.mp3"),
          std::string("/Pictures/Android/Obb/a.png"), std::string("/androids.txt")}) {
        fs::create_directories(fs::path(g_shared + name).parent_path());
        std::ofstream(g_shared + name, std::ios::binary) << name;
    }
    fs::create_directories(root / "app/cache");

    armbat::GuestContainer container;
    std::string error;
    container.SetGuestStorage(data.string(), obb.string(), kPackage, g_shared);
    if (!container.Start(&error) || !container.Boot((root / "app/cache").string(), &error) ||
        !container.Arena().Map(kCode, 0x2000)) {
        std::printf("FAIL the guest did not start: %s\n", error.c_str());
        return 1;
    }
    // push {r7, lr}; mov r7, r3; svc #0; pop {r7, pc}
    constexpr std::uint32_t kCall[] = {0xE92D4080, 0xE1A07003, 0xEF000000, 0xE8BD8080};
    std::memcpy(container.Arena().Ptr(kCode), kCall, sizeof(kCall));
    g_container = &container;

    prop::Check("a path on shared storage opens its file, whatever its letters", 400, OpensItsFile);
    prop::Check("another folder stays another folder", 40, LeavesOthersAlone);
    const int result = prop::Finish();
    std::fflush(stdout);
    std::_Exit(result);  // the guest's own threads are still there
}
