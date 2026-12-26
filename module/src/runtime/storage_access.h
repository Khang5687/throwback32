// Throwback32 file, GPL-3.0-or-later; see LICENSE.
// A game from Android 10 (targetSdk 29) on a newer Android has the storage permission but may only make files in
// Android's own folders, not in one of its own such as /sdcard/Minetest. When such a create is refused, the game's
// process asks the module's root side for old-style storage for this one app (ksu/storage.sh, which checks who
// asks) and tries again.
#pragma once

#include <jni.h>
#include <strings.h>

#include <cstddef>
#include <filesystem>
#include <string>
#include <string_view>

namespace tb32 {

// True for a path on `user`'s shared storage, under any of its names, that is not in a folder every app may make
// files in: MediaProvider's default folders (FileUtils.DEFAULT_FOLDER_NAMES, compared without case) and Android/.
inline bool OutsideAllowedFolders(std::string_view path, unsigned user) {
    static constexpr const char* kAllowed[] = {"Android",   "Music",    "Podcasts",   "Ringtones", "Alarms",
                                               "Notifications", "Pictures", "Movies", "Download",  "DCIM",
                                               "Documents", "Audiobooks", "Recordings"};
    const std::string normal = std::filesystem::path(path).lexically_normal().string();
    const std::string emulated = "/storage/emulated/" + std::to_string(user);
    for (const std::string_view root : {std::string_view("/sdcard"), std::string_view("/mnt/sdcard"),
                                        std::string_view("/storage/self/primary"), std::string_view(emulated)}) {
        const std::string_view all = normal;
        if (all.size() <= root.size() || all.substr(0, root.size()) != root || all[root.size()] != '/') {
            continue;
        }
        const std::string_view below = all.substr(root.size() + 1);
        const std::string first(below.substr(0, below.find('/')));
        for (const char* allowed : kAllowed) {
            if (strcasecmp(first.c_str(), allowed) == 0) {
                return false;
            }
        }
        return !first.empty();
    }
    return false;
}

// From now on a refused create of the guest's is looked at, in this process only. `dex` is the compiled
// ../fixes/java (StorageNote.java). Call it once, before the app's code runs.
void WatchRefusedCreates(JavaVM* vm, const void* dex, std::size_t dex_size);

}  // namespace tb32
