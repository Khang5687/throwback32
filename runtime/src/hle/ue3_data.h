// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// Which kind of compressed textures an Unreal Engine 3 game's data file holds.
//
// The engine was cooked once per GPU family, and each data file holds one kind:
// Textures_DXT.tfc, Textures_ATITC.tfc, Textures_PVRTC.tfc or Textures_ETC.tfc.
// It opens the first kind of that order GL_EXTENSIONS names, and reads through
// a null pointer when the file is not there. Phones of its day named one kind
// (an Adreno 330: ATC, no S3TC); today's Adreno names S3TC too, and a data file
// made for the Adreno of 2013 crashed (Batman: Arkham Origins).
//
// Free of GL and header-only. The file: "UE3AndroidOBB", the number of files,
// then per file its name's length, the name with its ending zero, a 64-bit
// offset and a 32-bit size, all little endian.
#pragma once

#include <dirent.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <string_view>

#include "texture_decode.h"

namespace armbat {

// The families (TextureFamily bits) of the .tfc files `path` names; 0 when it
// is not an Unreal Engine 3 data file, or its list does not read to the end.
inline unsigned int Ue3DataFileFamilies(const std::string& path) {
    const std::unique_ptr<std::FILE, int (*)(std::FILE*)> file(std::fopen(path.c_str(), "rbe"), std::fclose);
    if (file == nullptr) {
        return 0;
    }
    const auto read = [&file](void* to, std::size_t size) { return std::fread(to, 1, size, file.get()) == size; };
    const auto word = [&read](std::uint32_t* value) {
        std::uint8_t b[4];
        if (!read(b, sizeof(b))) {
            return false;
        }
        *value = b[0] | b[1] << 8 | b[2] << 16 | static_cast<std::uint32_t>(b[3]) << 24;
        return true;
    };
    char magic[13];
    std::uint32_t count = 0;
    if (!read(magic, sizeof(magic)) || std::memcmp(magic, "UE3AndroidOBB", sizeof(magic)) != 0 || !word(&count)) {
        return 0;
    }
    constexpr struct {
        std::string_view ending;
        unsigned int families;
    } kKinds[] = {
        {"_DXT.tfc", kTextureDxt1 | kTextureS3tc},
        {"_ATITC.tfc", kTextureAtc},
        {"_PVRTC.tfc", kTexturePvrtc},
        {"_ETC.tfc", kTextureEtc1},
    };
    unsigned int families = 0;
    char name[4096];
    for (std::uint32_t i = 0; i < count; ++i) {
        std::uint32_t length = 0;
        std::uint8_t place[12];
        if (!word(&length) || length > sizeof(name) || !read(name, length) || !read(place, sizeof(place))) {
            return 0;
        }
        const std::string_view text(name, strnlen(name, length));
        for (const auto& kind : kKinds) {
            if (text.ends_with(kind.ending)) {
                families |= kind.families;
            }
        }
    }
    return families;
}

// The families of all the data files (main and patch) in `folder`.
inline unsigned int Ue3DataFolderFamilies(const std::string& folder) {
    const std::unique_ptr<DIR, int (*)(DIR*)> dir(folder.empty() ? nullptr : opendir(folder.c_str()), closedir);
    unsigned int families = 0;
    while (const dirent* const entry = dir != nullptr ? readdir(dir.get()) : nullptr) {
        if (std::string_view(entry->d_name).ends_with(".obb")) {
            families |= Ue3DataFileFamilies(folder + "/" + entry->d_name);
        }
    }
    return families;
}

}  // namespace armbat
