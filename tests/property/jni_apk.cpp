// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// APK reading (runtime/src/loader/guest_apk.cpp): a made archive reads back as
// what was put into it, a split install finds its libraries and assets where
// Android does, and a damaged archive is refused or read right.
#include "property.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <new>
#include <set>
#include <string>
#include <vector>

#include <dirent.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include <zlib.h>

#include "armbat/guest_apk.h"

// The most one call may ask for: a damaged size must not cost 4 GB.
// Atomic, as libraries are stamped on a thread of their own.
static std::atomic<std::size_t> g_most_allowed{0};
static std::atomic<std::size_t> g_most_asked{0};

void* operator new(std::size_t size) {
    const std::size_t allowed = g_most_allowed.load(std::memory_order_relaxed);
    if (allowed != 0 && size > allowed) {
        g_most_asked = std::max(g_most_asked.load(std::memory_order_relaxed), size);
        throw std::bad_alloc();
    }
    if (void* const memory = std::malloc(size != 0 ? size : 1)) {
        return memory;
    }
    throw std::bad_alloc();
}
void operator delete(void* memory) noexcept { std::free(memory); }
void operator delete(void* memory, std::size_t) noexcept { std::free(memory); }

namespace {

using Bytes = std::vector<std::uint8_t>;

std::string g_folder;

void Put16(Bytes& out, std::uint32_t value) {
    out.push_back(static_cast<std::uint8_t>(value));
    out.push_back(static_cast<std::uint8_t>(value >> 8));
}
void Put32(Bytes& out, std::uint32_t value) {
    Put16(out, value & 0xffff);
    Put16(out, value >> 16);
}

struct File {
    std::string name;
    Bytes content;
    bool deflated = false;
    bool encrypted = false;
    // Where the parts of it are in the archive.
    std::size_t local = 0;
    std::size_t data = 0;
    std::size_t central = 0;
    std::uint32_t stored = 0;
};

struct Archive {
    std::vector<File> files;  // in the order of the central directory
    Bytes bytes;
    std::size_t directory = 0;
    std::size_t end = 0;

    const File* Find(const std::string& name) const {
        for (const File& file : files) {
            if (file.name == name) {
                return &file;
            }
        }
        return nullptr;
    }
};

Bytes Deflate(const Bytes& content, int level) {
    z_stream stream{};
    deflateInit2(&stream, level, Z_DEFLATED, -MAX_WBITS, 8, Z_DEFAULT_STRATEGY);
    Bytes out(deflateBound(&stream, content.size()) + 16);
    stream.next_in = const_cast<std::uint8_t*>(content.data());
    stream.avail_in = static_cast<uInt>(content.size());
    stream.next_out = out.data();
    stream.avail_out = static_cast<uInt>(out.size());
    deflate(&stream, Z_FINISH);
    out.resize(stream.total_out);
    deflateEnd(&stream);
    return out;
}

Bytes Content(prop::Random& random) {
    Bytes content(random.Chance(15) ? 0 : random.Below(random.Chance(10) ? 30000 : 300));
    const std::uint32_t kinds = random.Chance(50) ? 256 : 3;
    for (std::uint8_t& byte : content) {
        byte = static_cast<std::uint8_t>(random.Below(kinds));
    }
    return content;
}

template <typename T>
void Shuffle(prop::Random& random, std::vector<T>& items) {
    for (std::size_t i = items.size(); i > 1; --i) {
        std::swap(items[i - 1], items[random.Below(static_cast<std::uint32_t>(i))]);
    }
}

Bytes Junk(prop::Random& random, std::uint32_t most) {
    Bytes bytes(random.Below(most + 1));
    for (std::uint8_t& byte : bytes) {
        byte = static_cast<std::uint8_t>(random.Next());
    }
    return bytes;
}

// A zip of `files`: the data in an order of its own, padded, with the sizes in
// front of it or behind it, and extra fields and comments everywhere.
Archive Pack(prop::Random& random, std::vector<File> files) {
    Archive archive;
    archive.files = std::move(files);
    std::vector<std::size_t> order(archive.files.size());
    for (std::size_t i = 0; i < order.size(); ++i) {
        order[i] = i;
    }
    Shuffle(random, order);
    Bytes& out = archive.bytes;
    std::vector<std::uint32_t> sums(archive.files.size());
    std::vector<bool> behind(archive.files.size());
    for (const std::size_t index : order) {
        File& file = archive.files[index];
        const int level = static_cast<int>(random.Below(10));
        const Bytes data = file.deflated ? Deflate(file.content, level) : file.content;
        sums[index] = static_cast<std::uint32_t>(
            crc32(0, file.content.data(), static_cast<uInt>(file.content.size())));
        file.stored = static_cast<std::uint32_t>(data.size());
        behind[index] = random.Chance(20);
        const std::uint32_t flags = (file.encrypted ? 1u : 0u) | (behind[index] ? 8u : 0u);
        // The local extra field is the padding zipalign makes; the central
        // directory's is another one.
        const std::uint32_t padding = random.Chance(50) ? random.Below(random.Chance(10) ? 4096 : 8) : 0;
        file.local = out.size();
        Put32(out, 0x04034b50);
        Put16(out, 20);
        Put16(out, flags);
        Put16(out, file.deflated ? 8 : 0);
        Put32(out, random.Word());
        Put32(out, behind[index] ? 0 : sums[index]);
        Put32(out, behind[index] ? 0 : file.stored);
        Put32(out, behind[index] ? 0 : static_cast<std::uint32_t>(file.content.size()));
        Put16(out, static_cast<std::uint32_t>(file.name.size()));
        Put16(out, padding);
        out.insert(out.end(), file.name.begin(), file.name.end());
        out.insert(out.end(), padding, 0);
        file.data = out.size();
        out.insert(out.end(), data.begin(), data.end());
        if (behind[index]) {
            Put32(out, 0x08074b50);
            Put32(out, sums[index]);
            Put32(out, file.stored);
            Put32(out, static_cast<std::uint32_t>(file.content.size()));
        }
    }
    // The APK signature sits between the files and the directory.
    const Bytes signature = Junk(random, 200);
    out.insert(out.end(), signature.begin(), signature.end());
    archive.directory = out.size();
    for (std::size_t i = 0; i < archive.files.size(); ++i) {
        File& file = archive.files[i];
        const Bytes extra = random.Chance(20) ? Junk(random, 40) : Bytes();
        const Bytes comment = random.Chance(20) ? Junk(random, 40) : Bytes();
        file.central = out.size();
        Put32(out, 0x02014b50);
        Put16(out, 20);
        Put16(out, 20);
        Put16(out, (file.encrypted ? 1u : 0u) | (behind[i] ? 8u : 0u));
        Put16(out, file.deflated ? 8 : 0);
        Put32(out, random.Word());
        Put32(out, sums[i]);
        Put32(out, file.stored);
        Put32(out, static_cast<std::uint32_t>(file.content.size()));
        Put16(out, static_cast<std::uint32_t>(file.name.size()));
        Put16(out, static_cast<std::uint32_t>(extra.size()));
        Put16(out, static_cast<std::uint32_t>(comment.size()));
        Put16(out, 0);
        Put16(out, 0);
        Put32(out, 0);
        Put32(out, static_cast<std::uint32_t>(file.local));
        out.insert(out.end(), file.name.begin(), file.name.end());
        out.insert(out.end(), extra.begin(), extra.end());
        out.insert(out.end(), comment.begin(), comment.end());
    }
    archive.end = out.size();
    const Bytes comment = random.Chance(30) ? Junk(random, random.Chance(10) ? 65535 : 60) : Bytes();
    Put32(out, 0x06054b50);
    Put16(out, 0);
    Put16(out, 0);
    Put16(out, static_cast<std::uint32_t>(archive.files.size()));
    Put16(out, static_cast<std::uint32_t>(archive.files.size()));
    Put32(out, static_cast<std::uint32_t>(archive.end - archive.directory));
    Put32(out, static_cast<std::uint32_t>(archive.directory));
    Put16(out, static_cast<std::uint32_t>(comment.size()));
    out.insert(out.end(), comment.begin(), comment.end());
    return archive;
}

std::string WriteFile(const std::string& name, const Bytes& bytes) {
    const std::string path = g_folder + "/" + name;
    std::FILE* const file = std::fopen(path.c_str(), "wb");
    if (file == nullptr ||
        (!bytes.empty() && std::fwrite(bytes.data(), 1, bytes.size(), file) != bytes.size())) {
        std::printf("FAIL cannot write %s\n", path.c_str());
        std::exit(1);
    }
    std::fclose(file);
    return path;
}

Bytes ReadWhole(const std::string& path) {
    Bytes bytes;
    std::FILE* const file = std::fopen(path.c_str(), "rb");
    if (file != nullptr) {
        std::uint8_t part[4096];
        std::size_t got;
        while ((got = std::fread(part, 1, sizeof part, file)) != 0) {
            bytes.insert(bytes.end(), part, part + got);
        }
        std::fclose(file);
    }
    return bytes;
}

void RemoveFiles(const std::string& folder) {
    if (DIR* const directory = opendir(folder.c_str())) {
        while (const dirent* const entry = readdir(directory)) {
            unlink((folder + "/" + entry->d_name).c_str());
        }
        closedir(directory);
        rmdir(folder.c_str());
    }
}

const std::vector<std::string>& Folders() {
    // assets/assets/ is a folder many exporters make.
    static const std::vector<std::string> folders = {"", "data/", "data/maps/", "assets/", "libs/"};
    return folders;
}

std::string AssetName(prop::Random& random) {
    static const std::vector<std::string> names = {"a.txt", "b.png", "maps", "level 1.bin", "c.ogg"};
    const std::string& folder = random.Pick(Folders());
    return folder + random.Pick(names);
}

File MakeFile(prop::Random& random, const std::string& name) {
    File file;
    file.name = name;
    file.content = Content(random);
    file.deflated = random.Chance(50);
    return file;
}

void AddUnique(std::vector<File>& files, File file) {
    for (const File& other : files) {
        if (other.name == file.name) {
            return;
        }
    }
    files.push_back(std::move(file));
}

// What AAssetManager_openDir lists: the files right in the folder, by name.
std::set<std::string> Children(const std::vector<const Archive*>& archives, const std::string& folder) {
    std::set<std::string> names;
    for (const Archive* const archive : archives) {
        for (const File& file : archive->files) {
            if (file.name.rfind(folder, 0) == 0 && file.name.size() > folder.size() &&
                file.name.find('/', folder.size()) == std::string::npos) {
                names.insert(file.name.substr(folder.size()));
            }
        }
    }
    return names;
}

// ---- one archive -------------------------------------------------------------

std::string ReadsWhatWasPacked(prop::Random& random) {
    std::vector<File> files;
    AddUnique(files, MakeFile(random, "AndroidManifest.xml"));
    const std::uint32_t count = random.Below(12);
    for (std::uint32_t i = 0; i < count; ++i) {
        File file = MakeFile(random, random.Chance(80) ? "assets/" + AssetName(random) : "res/" + AssetName(random));
        file.encrypted = random.Chance(10);
        AddUnique(files, std::move(file));
        if (random.Chance(10)) {
            AddUnique(files, File{"assets/data/", {}});
        }
    }
    Shuffle(random, files);
    const Archive made = Pack(random, std::move(files));
    const std::string path = WriteFile("one.apk", made.bytes);
    armbat::GuestApk apk;
    std::string error;
    if (!apk.Open(path, &error)) {
        return "refused: " + error;
    }
    if (apk.Entries().size() != made.files.size()) {
        return "has " + std::to_string(apk.Entries().size()) + " entries, not " + std::to_string(made.files.size());
    }
    for (std::size_t i = 0; i < made.files.size(); ++i) {
        const File& file = made.files[i];
        if (apk.Entries()[i].name != file.name || apk.Entries()[i].size != file.content.size()) {
            return "entry " + std::to_string(i) + " is not " + file.name;
        }
        Bytes got;
        if (!file.encrypted && (!apk.Read(file.name, &got, &error) || got != file.content)) {
            return file.name + (file.deflated ? " (deflated, " : " (stored, ") + std::to_string(file.content.size()) +
                   " bytes) does not read back: " + error;
        }
    }
    Bytes got;
    if (apk.Read("no such entry", &got, &error)) {
        return "read an entry the archive does not have";
    }

    // A descriptor stands for a stored file: the range holds its bytes, and
    // each descriptor has a position of its own.
    int before = -1;
    std::string broke;
    for (const File& file : made.files) {
        if (file.name.rfind("assets/", 0) != 0 || file.name.back() == '/' ||
            made.Find("assets/" + file.name) != nullptr) {
            continue;
        }
        std::uint64_t start = 0;
        std::uint64_t length = 0;
        const int fd = apk.OpenAssetFileDescriptor(file.name.substr(7), &start, &length, &error);
        if ((fd >= 0) != (!file.deflated && !file.encrypted)) {
            broke = file.name + (fd >= 0 ? " is packed and got a descriptor" : " got no descriptor: " + error);
        } else if (fd >= 0) {
            Bytes range(file.content.size() + 1);
            if (length != file.content.size() ||
                pread(fd, range.data(), length, static_cast<off_t>(start)) != static_cast<ssize_t>(length) ||
                (length != 0 && std::memcmp(range.data(), file.content.data(), length) != 0)) {
                broke = file.name + ": the descriptor's range is not the file";
            }
            if (before >= 0) {
                lseek(before, 5, SEEK_SET);
                if (lseek(fd, 0, SEEK_CUR) != 0) {
                    broke = "two descriptors share a position";
                }
                close(before);
            }
            before = fd;
        }
        if (!broke.empty()) {
            break;
        }
    }
    if (before >= 0) {
        close(before);
    }
    return broke;
}

// ---- a split install ---------------------------------------------------------

// Library entries as archives have them, right or odd.
void AddLibraries(prop::Random& random, std::vector<File>& files) {
    static const std::vector<std::string> folders = {"lib/armeabi-v7a/", "lib/armeabi/", "lib/arm64-v8a/",
                                                     "lib/armeabi-v7a/", "assets/libs/armeabi-v7a/"};
    static const std::vector<std::string> names = {"libmain.so", "libgame.so", "libc++_shared.so", "libmain.so.txt",
                                                   "libz9.so"};
    const std::uint32_t count = random.Below(6);
    for (std::uint32_t i = 0; i < count; ++i) {
        const std::string& folder = random.Pick(folders);
        std::string name = random.Pick(names);
        // Android installs only what lies right in lib/<abi>/.
        if (random.Chance(8)) {
            name = (random.Chance(70) ? "old/" : "../../") + name;
        }
        AddUnique(files, MakeFile(random, folder + name));
    }
}

bool IsLibraryOf(const std::string& entry, const std::string& folder) {
    return entry.rfind(folder, 0) == 0 && entry.find('/', folder.size()) == std::string::npos &&
           entry.size() > folder.size() + 3 && entry.compare(entry.size() - 3, 3, ".so") == 0;
}

std::string SplitInstall(prop::Random& random) {
    std::vector<std::unique_ptr<Archive>> archives;
    armbat::GuestApk apk;
    std::string error;
    const std::uint32_t count = 1 + random.Below(3);
    for (std::uint32_t i = 0; i < count; ++i) {
        std::vector<File> files;
        AddUnique(files, MakeFile(random, "AndroidManifest.xml"));
        if (random.Chance(i == 0 ? 50 : 70)) {
            AddLibraries(random, files);
        }
        const std::uint32_t assets = random.Below(5);
        for (std::uint32_t j = 0; j < assets; ++j) {
            AddUnique(files, MakeFile(random, "assets/" + AssetName(random)));
        }
        Shuffle(random, files);
        archives.push_back(std::make_unique<Archive>(Pack(random, std::move(files))));
        const std::string path = WriteFile("split" + std::to_string(i) + ".apk", archives.back()->bytes);
        if (!(i == 0 ? apk.Open(path, &error) : apk.AddSplit(path, &error))) {
            return "refused: " + error;
        }
    }

    // armeabi-v7a wins over armeabi over the whole install; the first archive
    // that has it holds the libraries.
    const Archive* source = nullptr;
    std::string folder;
    for (const char* const abi : {"lib/armeabi-v7a/", "lib/armeabi/"}) {
        for (const auto& archive : archives) {
            const bool has = std::any_of(archive->files.begin(), archive->files.end(),
                                         [&](const File& file) { return IsLibraryOf(file.name, abi); });
            if (has && source == nullptr) {
                source = archive.get();
                folder = abi;
            }
        }
    }
    std::vector<std::string> want;
    if (source != nullptr) {
        for (const File& file : source->files) {
            if (IsLibraryOf(file.name, folder)) {
                want.push_back(file.name.substr(folder.size()));
            }
        }
    }
    if (apk.AbiDirectory() != folder) {
        return "libraries come from '" + apk.AbiDirectory() + "', not '" + folder + "'";
    }
    if (apk.NativeLibraries() != want) {
        std::string text = "libraries:";
        for (const std::string& name : apk.NativeLibraries()) {
            text += " " + name;
        }
        text += ", not";
        for (const std::string& name : want) {
            text += " " + name;
        }
        return text;
    }

    // Two installs share the folder, and the first one's process may still have
    // its libraries open: those keep their bytes.
    const std::string libraries = g_folder + "/libs";
    mkdir(libraries.c_str(), 0755);
    std::map<std::string, std::pair<int, Bytes>> open_files;
    std::string broke;
    for (const std::string& name : want) {
        if (random.Chance(50)) {
            const Bytes old = Junk(random, 100);
            const std::string path = WriteFile("libs/" + name, old);
            open_files[name] = {open(path.c_str(), O_RDONLY | O_CLOEXEC), old};
        }
    }
    std::vector<armbat::GuestApk::ExtractedNative> extracted;
    const bool done = apk.ExtractNativeLibraries(libraries, &extracted, &error);
    if (!done) {
        broke = "no libraries: " + error;
    } else if (extracted.size() != want.size()) {
        broke = "extracted " + std::to_string(extracted.size()) + " libraries, not " + std::to_string(want.size());
    }
    for (std::size_t i = 0; i < want.size() && broke.empty(); ++i) {
        // A stub under lib/ stands for the image under assets/libs/; an empty file there is none.
        const File* const image = source->Find("assets/libs/" + folder.substr(4) + want[i]);
        const File& file = image != nullptr && !image->content.empty() ? *image : *source->Find(folder + want[i]);
        if (extracted[i].file != want[i] || extracted[i].soname != want[i]) {
            broke = "library " + std::to_string(i) + " is " + extracted[i].file + ", not " + want[i];
        } else if (ReadWhole(libraries + "/" + want[i]) != file.content) {
            broke = want[i] + " is not the bytes of " + file.name;
        }
    }
    for (const auto& [name, old] : open_files) {
        Bytes now(old.second.size() + 1);
        const ssize_t got = pread(old.first, now.data(), now.size(), 0);
        now.resize(got > 0 ? static_cast<std::size_t>(got) : 0);
        if (now != old.second && broke.empty()) {
            broke = name + ": the file another process has open changed under it";
        }
        close(old.first);
    }
    // A thread of the reader's own writes the stamps; a file it writes late is
    // harmless and goes with the folder at the end.
    if (!broke.empty()) {
        return broke;
    }

    // An asset's name counts from assets/, whatever it starts with.
    std::vector<const Archive*> all;
    for (const auto& archive : archives) {
        all.push_back(archive.get());
    }
    for (int i = 0; i < 6; ++i) {
        const std::string name = AssetName(random);
        const File* file = nullptr;
        for (const auto& archive : archives) {
            if (file == nullptr) {
                file = archive->Find("assets/" + name);
            }
        }
        const bool in_nested = file == nullptr && name.rfind("assets/", 0) == 0;
        Bytes got;
        const std::string asked = (random.Chance(20) ? "./" : "") + name;
        const bool found = apk.ReadAsset(asked, &got, &error);
        if (file != nullptr && (!found || got != file->content)) {
            return "asset '" + asked + "' is not the first archive's that has it" + (found ? "" : ": " + error);
        }
        if (file == nullptr && found && !in_nested) {
            return "asset '" + asked + "' is in no archive and was read";
        }
        std::uint64_t start = 0;
        std::uint64_t length = 0;
        const int fd = apk.OpenAssetFileDescriptor(asked, &start, &length, &error);
        if (fd >= 0) {
            close(fd);
        }
        if (file != nullptr && ((fd >= 0) != !file->deflated || (fd >= 0 && length != file->content.size()))) {
            return "asset '" + asked + "': wrong descriptor";
        }
        std::string listed = random.Pick(Folders());
        const std::set<std::string> children = Children(all, "assets/" + listed);
        if (!listed.empty() && random.Chance(50)) {
            listed.pop_back();
        }
        const std::vector<std::string> names = apk.ListAssets(listed);
        if (std::set<std::string>(names.begin(), names.end()) != children && !(children.empty() && listed.rfind("assets", 0) == 0)) {
            return "folder '" + listed + "' lists " + std::to_string(names.size()) + " files, not " +
                   std::to_string(children.size());
        }
        if (std::set<std::string>(names.begin(), names.end()).size() != names.size()) {
            return "folder '" + listed + "' lists a name twice";
        }
    }
    return "";
}

// ---- damaged archives --------------------------------------------------------

std::string DamagedArchive(prop::Random& random) {
    std::vector<File> files;
    AddUnique(files, MakeFile(random, "AndroidManifest.xml"));
    for (int i = 0; i < 4; ++i) {
        AddUnique(files, MakeFile(random, "assets/" + AssetName(random)));
    }
    AddLibraries(random, files);
    Archive made = Pack(random, std::move(files));
    std::string what;
    if (random.Chance(30)) {
        made.bytes.resize(random.Below(static_cast<std::uint32_t>(made.bytes.size())));
        what = "cut to " + std::to_string(made.bytes.size()) + " bytes";
    } else {
        // One field of one file or of the end record gets another value.
        const File& file = random.Pick(made.files);
        const std::vector<std::pair<std::size_t, const char*>> fields = {
            {file.central + 20, "packed size"}, {file.central + 24, "size"},
            {file.central + 28, "name length"}, {file.central + 42, "place"},
            {file.local + 26, "local name length"}, {file.local, "local mark"},
            {file.data, "data"},                {made.end + 12, "directory size"},
            {made.end + 16, "directory place"}};
        const auto& [at, name] = random.Pick(fields);
        std::uint32_t value = random.Chance(50) ? random.Word() : random.Below(2000);
        if (random.Chance(20)) {
            value |= 0xf0000000;
        }
        std::memcpy(&made.bytes[at], &value, std::min<std::size_t>(4, made.bytes.size() - at));
        what = std::string(name) + " of " + file.name + " set to " + std::to_string(value);
    }
    const std::string path = WriteFile("damaged.apk", made.bytes);
    // zlib packs at most 1032 to 1.
    g_most_allowed = made.bytes.size() * 1032 + (std::size_t{1} << 20);
    g_most_asked = 0;
    std::string broke;
    try {
        armbat::GuestApk apk;
        std::string error;
        if (!apk.Open(path, &error)) {
            broke = error.empty() ? "refused without a reason" : "";
        } else {
            for (const auto& entry : apk.Entries()) {
                Bytes got;
                error.clear();
                if (apk.Read(entry.name, &got, &error)) {
                    if (got.size() != apk.Find(entry.name)->size) {
                        broke = "'" + entry.name + "' read as " + std::to_string(got.size()) + " bytes of " +
                                std::to_string(entry.size);
                    }
                } else if (error.empty()) {
                    broke = "a read failed without a reason";
                }
                std::uint64_t start = 0;
                std::uint64_t length = 0;
                const int fd = apk.OpenAssetFileDescriptor(entry.name, &start, &length, &error);
                if (fd >= 0) {
                    close(fd);
                    if (start + length > made.bytes.size()) {
                        broke = "'" + entry.name + "' has a range past the end of the archive";
                    }
                }
            }
        }
    } catch (const std::bad_alloc&) {
        broke = "asked for " + std::to_string(g_most_asked) + " bytes for an archive of " +
                std::to_string(made.bytes.size());
    }
    g_most_allowed = 0;
    return broke.empty() ? "" : what + ": " + broke;
}

}  // namespace

int main(int argc, char** argv) {
    g_folder = std::string(argc > 1 ? argv[1] : ".") + "/jni_apk";
    mkdir(g_folder.c_str(), 0755);
    prop::Check("an archive reads back as what was packed", 400, ReadsWhatWasPacked);
    prop::Check("a split install finds libraries and assets where Android does", 300, SplitInstall);
    prop::Check("a damaged archive is refused or read right", 900, DamagedArchive);
    const int result = prop::Finish();
    RemoveFiles(g_folder + "/libs");
    RemoveFiles(g_folder + "/libs.stamps");
    RemoveFiles(g_folder);
    std::fflush(stdout);
    _exit(result);  // a thread may still be stamping a library
}
