// Modified for Throwback32: AddSplit (split installs): libraries from the split with the ABI directory, assets looked up in the base and then in every split; Extract replaces a file by rename instead of truncating it in place; an empty deflated entry reads as an empty file.
// Also: ExtractNativeLibraries unpacks a library once, not once to read its name and once to write it, and keeps the file of an earlier start while the archive and the file are unchanged (a stamp per library in <directory>.stamps); or takes the one PrepareNativeLibrary unpacked before the first start.
// Also: ExtractNativeLibraries removes the libraries an earlier game left in the folder (RemoveOtherLibraries).
#include "armbat/guest_apk.h"

#include <zlib.h>

#include <algorithm>
#include <cerrno>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <limits>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <utility>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include "armbat/dynamic_loader.h"
#include "armbat/elf32_loader.h"
#include "armbat/log.h"
#include "armbat/mapped_file.h"

namespace armbat {
namespace {

// "/a/b" and "./a/b" mean "a/b" to the asset manager; it never leaves assets/.
std::string AssetRelative(const std::string& name) {
    std::string relative = name;
    const std::size_t first = relative.find_first_not_of('/');
    relative = first == std::string::npos ? std::string() : relative.substr(first);
    if (relative.rfind("./", 0) == 0) {
        relative.erase(0, 2);
    }
    return relative;
}

constexpr std::uint32_t kEndOfCentralDirectory = 0x06054b50;
constexpr std::uint32_t kCentralHeader = 0x02014b50;
constexpr std::uint32_t kLocalHeader = 0x04034b50;
constexpr std::size_t kEndOfCentralDirectorySize = 22;
constexpr std::size_t kMaxComment = 0xFFFF;

std::uint16_t Read16(const std::uint8_t* bytes, std::size_t offset) {
    return static_cast<std::uint16_t>(bytes[offset] | (bytes[offset + 1] << 8));
}

std::uint32_t Read32(const std::uint8_t* bytes, std::size_t offset) {
    return static_cast<std::uint32_t>(bytes[offset]) |
           (static_cast<std::uint32_t>(bytes[offset + 1]) << 8) |
           (static_cast<std::uint32_t>(bytes[offset + 2]) << 16) |
           (static_cast<std::uint32_t>(bytes[offset + 3]) << 24);
}

bool EndsWith(const std::string& text, const char* suffix) {
    const std::size_t length = std::strlen(suffix);
    return text.size() >= length && text.compare(text.size() - length, length, suffix) == 0;
}

// Whether `entry` is a library right in `directory`, the only place Android
// installs libraries from.
bool IsLibraryIn(const std::string& directory, const std::string& entry) {
    return entry.rfind(directory, 0) == 0 && EndsWith(entry, ".so") &&
           entry.find('/', directory.size()) == std::string::npos;
}

// The entry that holds the code of one library name.
//
// An archive built to keep its libraries out of the install-time extraction
// ships a loader proxy under lib/<abi>/ and the image that proxy would load
// under assets/libs/<abi>/. The proxy is not the library: it reads the
// application's Java half -- UnityPlayer.currentActivity, then
// getPackageCodePath -- and links the asset itself, which is something only a
// device with the application running can do. The container maps the libraries
// before that Java half exists, so it takes the image and leaves the loader
// stub to System.loadLibrary, where the platform would have found it too.
//
// An empty asset is no image: Frontline Commando 2 has empty files of its
// libraries' names there and the libraries themselves under lib/<abi>/.
std::string LibraryEntryName(const GuestApk& apk, const std::string& library) {
    const std::string& abi = apk.AbiDirectory();
    // "lib/armeabi-v7a/" and "assets/libs/armeabi-v7a/" share the tail.
    const std::string asset = "assets/libs/" + abi.substr(4) + library;
    const GuestApk::Entry* image = apk.Find(asset);
    return image != nullptr && image->size != 0 ? asset : abi + library;
}

}  // namespace

GuestApk::~GuestApk() {
    if (fd_ >= 0) {
        ::close(fd_);
    }
}

bool GuestApk::ReadAt(std::uint64_t offset, void* out, std::size_t length) const {
    auto* bytes = static_cast<std::uint8_t*>(out);
    while (length != 0) {
        const ssize_t got = ::pread(fd_, bytes, length, static_cast<off_t>(offset));
        if (got < 0) {
            if (errno == EINTR) {
                continue;
            }
            return false;
        }
        if (got == 0) {
            return false;
        }
        bytes += got;
        offset += static_cast<std::uint64_t>(got);
        length -= static_cast<std::size_t>(got);
    }
    return true;
}

bool GuestApk::ExtractEntry(const Entry& entry, const std::string& name,
                            std::vector<std::uint8_t>* out, std::string* error) const {
    std::uint8_t header[30];
    if (!ReadAt(entry.local_offset, header, sizeof(header))) {
        if (error) *error = "cannot read the local header of '" + name + "'";
        return false;
    }
    if (Read32(header, 0) != kLocalHeader) {
        if (error) *error = "local header for '" + name + "' is corrupt";
        return false;
    }
    const std::uint16_t name_length = Read16(header, 26);
    const std::uint16_t extra_length = Read16(header, 28);
    const std::uint64_t data_offset =
        entry.local_offset + 30 + name_length + extra_length;
    if (data_offset + entry.compressed_size > size_) {
        if (error) *error = "data for '" + name + "' lies outside the file";
        return false;
    }

    if (entry.method == 0 ? entry.size != entry.compressed_size
                          : entry.size / 1032 > entry.compressed_size) {
        if (error) *error = "the sizes of '" + name + "' cannot be right";
        return false;
    }

    std::vector<std::uint8_t> raw(static_cast<std::size_t>(entry.compressed_size));
    if (!raw.empty() && !ReadAt(data_offset, raw.data(), raw.size())) {
        if (error) *error = "short read for '" + name + "'";
        return false;
    }

    if (entry.method == 0) {
        *out = std::move(raw);
        return true;
    }
    if (entry.method != 8) {
        if (error) {
            *error = "entry '" + name + "' uses unsupported compression method " +
                     std::to_string(entry.method);
        }
        return false;
    }
    // An empty file stored deflated: zlib refuses a null output buffer, and
    // there is nothing to inflate into. MX Player ships empty placeholders
    // (lib/armeabi-v7a/libmxsysdec.9.so is 0 bytes), and a refusal here failed
    // the whole extraction, so none of its libraries loaded.
    if (entry.size == 0) {
        out->clear();
        return true;
    }

    out->assign(static_cast<std::size_t>(entry.size), 0);
    z_stream stream{};
    if (inflateInit2(&stream, -MAX_WBITS) != Z_OK) {
        if (error) *error = "zlib refused to initialise";
        return false;
    }
    stream.next_in = raw.data();
    stream.avail_in = static_cast<uInt>(raw.size());
    stream.next_out = out->data();
    stream.avail_out = static_cast<uInt>(out->size());
    const int status = inflate(&stream, Z_FINISH);
    inflateEnd(&stream);
    if (status != Z_STREAM_END || stream.total_out != out->size()) {
        if (error) *error = "cannot inflate '" + name + "'";
        return false;
    }
    return true;
}

bool GuestApk::Open(const std::string& path, std::string* error) {
    path_ = path;
    abi_directory_.clear();
    entries_.clear();
    index_.clear();
    directories_.clear();
    splits_.clear();
    native_ = nullptr;
    if (fd_ >= 0) {
        ::close(fd_);
        fd_ = -1;
    }

    fd_ = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd_ < 0) {
        if (error) *error = "cannot open '" + path + "': " + strerror(errno);
        return false;
    }
    struct stat info {};
    if (::fstat(fd_, &info) != 0) {
        if (error) *error = "cannot measure '" + path + "': " + strerror(errno);
        return false;
    }
    size_ = static_cast<std::uint64_t>(info.st_size);
    if (size_ < kEndOfCentralDirectorySize) {
        if (error) *error = "'" + path + "' is too small to be an APK";
        return false;
    }

    // The end record sits at the very end, possibly followed by a comment of up
    // to 64 KiB, so only that tail is read. An archive can be hundreds of
    // megabytes, and reading the whole thing to find a 22-byte record copied the
    // file once per start.
    const std::uint64_t tail_size =
        std::min<std::uint64_t>(size_, kMaxComment + kEndOfCentralDirectorySize);
    std::vector<std::uint8_t> tail(static_cast<std::size_t>(tail_size));
    if (!ReadAt(size_ - tail_size, tail.data(), tail.size())) {
        if (error) *error = "cannot read the end of '" + path + "'";
        return false;
    }

    std::size_t end = 0;
    bool found = false;
    for (std::size_t offset = tail.size() - kEndOfCentralDirectorySize;; --offset) {
        if (Read32(tail.data(), offset) == kEndOfCentralDirectory) {
            end = offset;
            found = true;
            break;
        }
        if (offset == 0) {
            break;
        }
    }
    if (!found) {
        if (error) *error = "'" + path + "' has no zip end record";
        return false;
    }

    const std::uint32_t directory_size = Read32(tail.data(), end + 12);
    const std::uint32_t directory_offset = Read32(tail.data(), end + 16);
    if (static_cast<std::uint64_t>(directory_offset) + directory_size > size_) {
        if (error) *error = "central directory lies outside the file";
        return false;
    }

    // Only the central directory is read, and the walk is bounded by its own
    // length: the entry count in the end record is 16-bit and lies about large
    // archives.
    std::vector<std::uint8_t> directory(directory_size);
    if (!directory.empty() &&
        !ReadAt(directory_offset, directory.data(), directory.size())) {
        if (error) *error = "cannot read the central directory";
        return false;
    }

    std::size_t cursor = 0;
    while (cursor + 46 <= directory.size() &&
           Read32(directory.data(), cursor) == kCentralHeader) {
        Entry entry;
		entry.flags = Read16(directory.data(), cursor + 8);
        entry.method = Read16(directory.data(), cursor + 10);
        entry.compressed_size = Read32(directory.data(), cursor + 20);
        entry.size = Read32(directory.data(), cursor + 24);
        const std::uint16_t name_length = Read16(directory.data(), cursor + 28);
        const std::uint16_t extra_length = Read16(directory.data(), cursor + 30);
        const std::uint16_t comment_length = Read16(directory.data(), cursor + 32);
        entry.local_offset = Read32(directory.data(), cursor + 42);
        if (cursor + 46 + name_length > directory.size()) {
            if (error) *error = "entry name lies outside the central directory";
            return false;
        }
        entry.name.assign(reinterpret_cast<const char*>(directory.data() + cursor + 46),
                          name_length);

        index_[entry.name] = entries_.size();
        // The immediate children of its parent directory: a directory listing is
        // then one lookup instead of a scan of every entry in the archive. An
        // entry that is itself a directory ("a/b/") has no name after the slash
        // and is only a parent, not a child of anyone. Directories are not
        // listed to the guest -- AAssetDir_getNextFileName skips everything that
        // is not a regular file -- so an implicit parent stays invisible.
        const std::size_t slash = entry.name.rfind('/');
        if (slash != std::string::npos && slash + 1 < entry.name.size()) {
            directories_[entry.name.substr(0, slash)].push_back(
                entry.name.substr(slash + 1));
        }
        entries_.push_back(std::move(entry));
        cursor += 46 + name_length + extra_length + comment_length;
    }
    if (entries_.empty()) {
        if (error) *error = "'" + path + "' has an empty central directory";
        return false;
    }

    // Archive order is not a listing order: a file may appear anywhere in the
    // central directory. Sorting also makes the duplicates that a directory's
    // own entry produces collapse.
    for (auto& [parent, children] : directories_) {
        std::sort(children.begin(), children.end());
        children.erase(std::unique(children.begin(), children.end()), children.end());
    }
    // The platform picks exactly one ABI directory per application: armeabi-v7a
    // when the archive has one, armeabi otherwise. It never mixes them, and an
    // archive that carries an empty armeabi-v7a directory is an archive without
    // v7a libraries.
    for (const char* candidate : {"lib/armeabi-v7a/", "lib/armeabi/"}) {
        const bool found = std::any_of(entries_.begin(), entries_.end(), [&](const Entry& entry) {
            return IsLibraryIn(candidate, entry.name);
        });
        if (found) {
            abi_directory_ = candidate;
            break;
        }
    }
    return true;
}

const GuestApk::Entry* GuestApk::Find(const std::string& name) const {
    const auto it = index_.find(name);
    return it == index_.end() ? nullptr : &entries_[it->second];
}

bool GuestApk::AddSplit(const std::string& path, std::string* error) {
    auto split = std::make_unique<GuestApk>();
    if (!split->Open(path, error)) {
        return false;
    }
    // The platform picks one ABI directory for the whole install, v7a first,
    // from whichever APK of it has one.
    const std::string& current = NativeSource().abi_directory_;
    const std::string& offered = split->abi_directory_;
    if (!offered.empty() &&
        (current.empty() || (current == "lib/armeabi/" && offered == "lib/armeabi-v7a/"))) {
        native_ = split.get();
    }
    splits_.push_back(std::move(split));
    return true;
}

std::vector<std::string> GuestApk::NativeLibraries() const {
    if (native_ != nullptr) {
        return native_->NativeLibraries();
    }
    std::vector<std::string> names;
    if (abi_directory_.empty()) {
        return names;
    }
    for (const Entry& entry : entries_) {
        if (!IsLibraryIn(abi_directory_, entry.name)) {
            continue;
        }
        names.push_back(entry.name.substr(abi_directory_.size()));
    }
    return names;
}

bool GuestApk::Read(const std::string& name, std::vector<std::uint8_t>* out,
                    std::string* error) const {
    const Entry* entry = Find(name);
    if (entry == nullptr) {
        if (error) *error = "'" + name + "' is not in the archive";
        return false;
    }
    return ExtractEntry(*entry, name, out, error);
}

std::string GuestApk::AssetEntryName(const std::string& name) const {
    std::string relative = AssetRelative(name);
    if (relative.empty()) {
        return {};
    }
    std::string entry = "assets/" + relative;
    if (relative.rfind("assets/", 0) != 0 || Find(entry) != nullptr ||
        std::any_of(splits_.begin(), splits_.end(),
                    [&](const auto& split) { return split->Find(entry) != nullptr; })) {
        return entry;
    }
    return relative;
}

bool GuestApk::ReadAsset(const std::string& name, std::vector<std::uint8_t>* out,
                         std::string* error) const {
    const std::string relative = AssetEntryName(name);
    if (relative.empty()) {
        if (error) *error = "empty asset name";
        return false;
    }
    const Entry* entry = Find(relative);
    if (entry == nullptr) {
        for (const auto& split : splits_) {
            if (split->Find(relative) != nullptr) {
                return split->ReadAsset(name, out, error);
            }
        }
        if (error) *error = "'" + relative + "' is not in the archive";
        return false;
    }
    return ExtractEntry(*entry, relative, out, error);
}

int GuestApk::OpenAssetFileDescriptor(const std::string& name, std::uint64_t* start,
                                      std::uint64_t* length, std::string* error) const {
    if (start != nullptr) *start = 0;
    if (length != nullptr) *length = 0;

    const std::string relative = AssetEntryName(name);
    if (relative.empty()) {
        if (error) *error = "empty asset name";
        return -1;
    }
    const Entry* entry = Find(relative);
    if (entry == nullptr) {
        for (const auto& split : splits_) {
            if (split->Find(relative) != nullptr) {
                return split->OpenAssetFileDescriptor(name, start, length, error);
            }
        }
        if (error) *error = "'" + relative + "' is not in the archive";
        return -1;
    }

    // AAsset_openFileDescriptor exposes the asset's bytes directly inside the
    // APK. That is only possible for stored, unencrypted ZIP entries; a deflated
    // entry has no contiguous uncompressed byte range in the archive. Keep this
    // distinction instead of silently returning a descriptor to compressed data.
    constexpr std::uint16_t kEncryptedFlags = (1u << 0) | (1u << 6) | (1u << 13);
    if (entry->method != 0 || (entry->flags & kEncryptedFlags) != 0) {
        if (error) {
            *error = "asset '" + relative + "' is compressed or encrypted; direct fd access is unavailable";
        }
        return -1;
    }
    if (fd_ < 0) {
        if (error) *error = "APK file is not open";
        return -1;
    }

    std::uint8_t header[30];
    if (!ReadAt(entry->local_offset, header, sizeof(header))) {
        if (error) *error = "cannot read the local header of '" + relative + "'";
        return -1;
    }
    if (Read32(header, 0) != kLocalHeader) {
        if (error) *error = "local header for '" + relative + "' is corrupt";
        return -1;
    }

    const std::uint16_t local_flags = Read16(header, 6);
    const std::uint16_t local_method = Read16(header, 8);
    if (local_method != 0 || (local_flags & kEncryptedFlags) != 0) {
        if (error) *error = "local header for '" + relative + "' does not describe a stored, unencrypted entry";
        return -1;
    }
    const std::uint16_t name_length = Read16(header, 26);
    const std::uint16_t extra_length = Read16(header, 28);
    const std::uint64_t data_offset =
        entry->local_offset + 30u + name_length + extra_length;
    if (data_offset < entry->local_offset || data_offset > size_ ||
        entry->compressed_size > size_ - data_offset ||
        entry->compressed_size != entry->size) {
        if (error) *error = "data range for '" + relative + "' lies outside the APK or is inconsistent";
        return -1;
    }
    const std::uint64_t max_offset =
        static_cast<std::uint64_t>(std::numeric_limits<off_t>::max());
    if (data_offset > max_offset || entry->size > max_offset - data_offset) {
        if (error) *error = "asset range is not representable by the host file API";
        return -1;
    }

    // Reopen the same APK through its procfs descriptor link. Unlike dup(),
    // this gives the guest an independent open-file description and therefore
    // an independent file position when multiple assets are streamed at once.
    const std::string descriptor_path = "/proc/self/fd/" + std::to_string(fd_);
    const int descriptor = ::open(descriptor_path.c_str(), O_RDONLY | O_CLOEXEC);
    if (descriptor < 0) {
        if (error) *error = "cannot reopen APK descriptor: " + std::string(std::strerror(errno));
        return -1;
    }
    if (start != nullptr) *start = data_offset;
    if (length != nullptr) *length = entry->size;
    return descriptor;
}

std::vector<std::string> GuestApk::ListAssets(const std::string& directory) const {
    std::string relative = AssetRelative(directory);
    while (!relative.empty() && relative.back() == '/') {
        relative.pop_back();
    }
    std::string prefix = relative.empty() ? "assets" : "assets/" + relative;
    const auto has_folder = [&](const auto& apk) { return apk->directories_.count(prefix) != 0; };
    if ((relative == "assets" || relative.rfind("assets/", 0) == 0) && !has_folder(this) &&
        std::none_of(splits_.begin(), splits_.end(), has_folder)) {
        prefix = relative;
    }
    // One directory may be spread over several APKs of a split install (an
    // asset pack per folder of assets/); the listing is their union.
    std::vector<std::string> names;
    const auto it = directories_.find(prefix);
    if (it != directories_.end()) {
        names = it->second;
    }
    for (const auto& split : splits_) {
        const auto found = split->directories_.find(prefix);
        if (found != split->directories_.end()) {
            names.insert(names.end(), found->second.begin(), found->second.end());
        }
    }
    if (!splits_.empty()) {
        std::sort(names.begin(), names.end());
        names.erase(std::unique(names.begin(), names.end()), names.end());
    }
    return names;
}

namespace {

// The bytes go to a file of their own, which is then renamed over the target.
// Truncating the target in place would pull the pages out from under any
// process that has the old file mapped: a guest service slot boots a second
// world from the same archive while the main process runs its libraries from
// these very files, and a truncated mapping is SIGBUS on the next page-in.
// `about`, when given, gets the new file's stat, all zero when that failed.
bool ReplaceFile(const std::vector<std::uint8_t>& bytes, const std::string& host_path,
                 struct stat* about, std::string* error) {
    const std::string temporary = host_path + ".tmp-" + std::to_string(::getpid());
    std::FILE* file = std::fopen(temporary.c_str(), "wb");
    if (file == nullptr) {
        if (error) *error = "cannot create '" + temporary + "'";
        return false;
    }
    const bool written =
        (bytes.empty() || std::fwrite(bytes.data(), 1, bytes.size(), file) == bytes.size()) &&
        std::fflush(file) == 0;
    if (about != nullptr && ::fstat(::fileno(file), about) != 0) {
        *about = {};
    }
    const bool closed = std::fclose(file) == 0;
    if (!written || !closed) {
        ::unlink(temporary.c_str());
        if (error) *error = "short write to '" + temporary + "'";
        return false;
    }
    if (::rename(temporary.c_str(), host_path.c_str()) != 0) {
        const int saved = errno;
        ::unlink(temporary.c_str());
        if (error) *error = "cannot replace '" + host_path + "': " + std::strerror(saved);
        return false;
    }
    return true;
}

std::int64_t Nanoseconds(const struct timespec& time) {
    return static_cast<std::int64_t>(time.tv_sec) * 1000000000 + time.tv_nsec;
}

std::string StampPath(const std::string& directory, const std::string& library) {
    return directory + ".stamps/" + library;
}

// What an extracted library was made from: the archive's path, size and times
// and the entry's place in it. Every game's libraries share one folder and
// often one name (libmain.so), so the path is part of it.
std::string LibrarySource(const std::string& archive_path, const struct stat& archive,
                          const GuestApk::Entry& entry) {
    char line[192];
    std::snprintf(line, sizeof(line), "1 %lld %lld %lld %u %llu %llu %llu\n",
                  static_cast<long long>(archive.st_size),
                  static_cast<long long>(Nanoseconds(archive.st_mtim)),
                  static_cast<long long>(Nanoseconds(archive.st_ctim)), unsigned{entry.method},
                  static_cast<unsigned long long>(entry.compressed_size),
                  static_cast<unsigned long long>(entry.size),
                  static_cast<unsigned long long>(entry.local_offset));
    return line + archive_path + "\n" + entry.name + "\n";
}

// The stamp's text: the source, then the extracted file as it was left. A
// write to the file, or another file under its name, changes that part.
std::string LibraryStamp(const std::string& source, const struct stat& file) {
    char line[128];
    std::snprintf(line, sizeof(line), "%llu %lld %lld %lld\n",
                  static_cast<unsigned long long>(file.st_ino),
                  static_cast<long long>(file.st_size),
                  static_cast<long long>(Nanoseconds(file.st_mtim)),
                  static_cast<long long>(Nanoseconds(file.st_ctim)));
    return source + line;
}

// Whether `host_path` still is the file an earlier start extracted from `source`.
bool AlreadyExtracted(const std::string& source, const std::string& host_path,
                      const std::string& stamp_path) {
    struct stat file {};
    if (::stat(host_path.c_str(), &file) != 0 || !S_ISREG(file.st_mode)) {
        return false;
    }
    const MappedFile stamp(stamp_path);
    const std::string expected = LibraryStamp(source, file);
    return stamp.size() == expected.size() &&
           std::memcmp(stamp.data(), expected.data(), expected.size()) == 0;
}

struct WrittenLibrary {
    std::string source;
    std::string host_path;
    std::string stamp_path;
    struct stat about {};
};

// Stamps the libraries this start extracted. A stamp may only reach the disk
// after the library's own bytes did, or a crash of the phone could leave a
// broken library that every later start trusts. Waiting for the disk is not
// the start's business, so this runs on a thread of its own; a process that
// ends before it is done has no stamp, and the next start extracts again.
void StampLibraries(const std::vector<WrittenLibrary>& written) {
    for (const WrittenLibrary& library : written) {
        const int fd = ::open(library.host_path.c_str(), O_RDONLY | O_CLOEXEC);
        if (fd < 0) {
            continue;
        }
        struct stat file {};
        const bool ours = ::fsync(fd) == 0 && ::fstat(fd, &file) == 0 &&
                          file.st_ino == library.about.st_ino &&
                          file.st_size == library.about.st_size &&
                          Nanoseconds(file.st_mtim) == Nanoseconds(library.about.st_mtim);
        ::close(fd);
        if (ours) {
            const std::string stamp = LibraryStamp(library.source, file);
            ReplaceFile({stamp.begin(), stamp.end()}, library.stamp_path, nullptr, nullptr);
        }
    }
}

// Removes the libraries of the games before this one. All games share the
// folder and the guest's linker looks there first, so a file left behind
// answers for a system library of that name: FIFA Mobile 10.3 ships the NDK's
// empty libstdc++.so, and the next game's operator new then gave back the size
// it was asked for. Only *.so: another process of this game may be writing
// "<library>.tmp-<pid>".
void RemoveOtherLibraries(const std::string& directory, const std::vector<std::string>& own) {
    std::error_code ignored;
    std::vector<std::string> others;
    for (const auto& entry : std::filesystem::directory_iterator(directory, ignored)) {
        std::string name = entry.path().filename().string();
        if (name.ends_with(".so") && std::find(own.begin(), own.end(), name) == own.end()) {
            others.push_back(std::move(name));
        }
    }
    for (const std::string& name : others) {
        ::unlink(StampPath(directory, name).c_str());
        if (::unlink((directory + "/" + name).c_str()) != 0) {
            ARMBAT_LOG_WARN("Armbat", "startup: an earlier game's %s is still there: %s", name.c_str(),
                            std::strerror(errno));
        }
    }
    if (!others.empty()) {
        ARMBAT_LOG_INFO("Armbat", "startup: %zu libraries of an earlier game removed", others.size());
    }
}

// The files that PrepareNativeLibrary is unpacking in this process right now: a
// start that needs one waits for the rest of it and does not do it all again.
// Never destroyed: exit() may come while they are at it.
struct InTheMaking {
    std::mutex mutex;
    std::condition_variable less;
    std::set<std::string> files;

    static InTheMaking& Get() {
        static InTheMaking* const one = new InTheMaking;
        return *one;
    }
    static void Await(const std::string& file) {
        InTheMaking& all = Get();
        std::unique_lock lock(all.mutex);
        all.less.wait(lock, [&] { return !all.files.contains(file); });
    }
};

class Maker {
public:
    explicit Maker(std::string file) : file_(std::move(file)) {
        InTheMaking& all = InTheMaking::Get();
        const std::lock_guard lock(all.mutex);
        all.files.insert(file_);
    }
    ~Maker() {
        InTheMaking& all = InTheMaking::Get();
        {
            const std::lock_guard lock(all.mutex);
            all.files.erase(file_);
        }
        all.less.notify_all();
    }
    Maker(const Maker&) = delete;
    Maker& operator=(const Maker&) = delete;

private:
    const std::string file_;
};

}  // namespace

bool GuestApk::Extract(const std::string& name, const std::string& host_path,
                       std::string* error) const {
    std::vector<std::uint8_t> bytes;
    return Read(name, &bytes, error) && ReplaceFile(bytes, host_path, nullptr, error);
}

bool GuestApk::LoadNativeLibraries(DynamicLoader& dynamic, Elf32Loader& loader,
                                   const std::string& directory,
                                   std::vector<LoadedNative>* loaded,
                                   std::string* error) const {
    if (native_ != nullptr) {
        return native_->LoadNativeLibraries(dynamic, loader, directory, loaded, error);
    }
    if (loaded != nullptr) {
        loaded->clear();
    }

    struct Pending {
        std::string name;      // entry name inside the APK
        std::string file;      // name of the extracted file
        std::string soname;
        std::string path;      // host path after extraction
        std::vector<std::string> needed;
    };

    std::vector<Pending> pending;
    for (const std::string& library : NativeLibraries()) {
        Pending entry;
        entry.name = LibraryEntryName(*this, library);
        entry.file = library;
        entry.soname = library;
        entry.path = directory + "/" + library;

        std::vector<std::uint8_t> image;
        if (!Read(entry.name, &image, error)) {
            return false;
        }
        ImageIdentity identity;
        if (ReadImageIdentity(image.data(), image.size(), &identity)) {
            if (!identity.soname.empty()) {
                entry.soname = identity.soname;
            }
            entry.needed = std::move(identity.needed);
        }
        if (!ReplaceFile(image, entry.path, nullptr, error)) {
            return false;
        }
        pending.push_back(std::move(entry));
    }

    // The whole set is declared before anything is mapped, so a DT_NEEDED entry
    // that names a library of this application passes the loader's check.
    std::set<std::string, std::less<>> own;
    for (const Pending& entry : pending) {
        own.insert(entry.soname);
        loader.AddVirtualLibrary(entry.soname);
    }

    // Repeated passes instead of a topological sort: the dependency graph is a
    // handful of nodes, and a library that still cannot be satisfied after the
    // last pass names exactly what is missing.
    std::vector<bool> done(pending.size(), false);
    std::string last_error;
    bool failed = false;
    std::size_t remaining = pending.size();
    while (remaining != 0) {
        bool progress = false;
        for (std::size_t index = 0; index < pending.size(); ++index) {
            if (done[index]) {
                continue;
            }
            bool ready = true;
            for (const std::string& dependency : pending[index].needed) {
                const bool from_this_set = own.count(dependency) != 0;
                if (!from_this_set) {
                    continue;  // system libraries are virtual already
                }
                bool satisfied = false;
                if (loaded != nullptr) {
                    for (const LoadedNative& item : *loaded) {
                        if (item.soname == dependency) {
                            satisfied = true;
                            break;
                        }
                    }
                }
                if (!satisfied) {
                    ready = false;
                    break;
                }
            }
            if (!ready) {
                continue;
            }

            std::string load_error;
            const std::uint32_t base = dynamic.Open(pending[index].path, &load_error);
            if (base == 0) {
                last_error = pending[index].soname + ": " + load_error;
                failed = true;
                done[index] = true;  // do not retry forever
                --remaining;
                continue;
            }
            done[index] = true;
            --remaining;
            progress = true;
            if (loaded != nullptr) {
                loaded->push_back(LoadedNative{pending[index].file, pending[index].soname, base});
            }
        }
        if (!progress) {
            if (error) {
                *error = last_error.empty() ? "native library dependency cycle" : last_error;
            }
            return false;
        }
    }
    if (failed) {
        if (error) {
            *error = last_error;
        }
        return false;
    }
    return true;
}

bool GuestApk::PrepareNativeLibrary(std::size_t index, const std::string& prepared, std::string* error) const {
    if (native_ != nullptr) {
        return native_->PrepareNativeLibrary(index, prepared, error);
    }
    const std::vector<std::string> all = NativeLibraries();
    if (index >= all.size()) {
        return false;
    }
    const std::string& library = all[index];
    const std::string entry_name = LibraryEntryName(*this, library);
    const Entry* entry = Find(entry_name);
    struct stat archive {};
    if (entry == nullptr || ::fstat(fd_, &archive) != 0) {
        if (error) *error = "cannot read '" + entry_name + "'";
        return false;
    }
    WrittenLibrary file{LibrarySource(path_, archive, *entry), prepared + "/" + library,
                        StampPath(prepared, library)};
    const Maker maker(file.host_path);
    std::error_code ignored;
    std::filesystem::create_directories(prepared, ignored);
    std::filesystem::create_directories(prepared + ".stamps", ignored);
    if (AlreadyExtracted(file.source, file.host_path, file.stamp_path)) {
        return true;
    }
    std::vector<std::uint8_t> image;
    if (!Read(entry_name, &image, error) ||
        !ReplaceFile(image, file.host_path, &file.about, error)) {
        return false;
    }
    StampLibraries({file});
    if (!AlreadyExtracted(file.source, file.host_path, file.stamp_path)) {
        if (error) *error = "cannot stamp '" + file.host_path + "'";
        return false;
    }
    return true;
}

bool GuestApk::ExtractNativeLibraries(const std::string& directory,
                                      std::vector<ExtractedNative>* libraries,
                                      std::string* error, const std::string& prepared) const {
    if (native_ != nullptr) {
        return native_->ExtractNativeLibraries(directory, libraries, error, prepared);
    }
    if (libraries != nullptr) {
        libraries->clear();
    }
    ::mkdir(directory.c_str(), 0755);
    ::mkdir((directory + ".stamps").c_str(), 0755);
    struct stat archive {};
    const bool archive_known = ::fstat(fd_, &archive) == 0;
    std::vector<WrittenLibrary> written;
    std::size_t kept = 0;
    std::size_t taken = 0;
    for (const std::string& library : NativeLibraries()) {
        const std::string entry_name = LibraryEntryName(*this, library);
        const Entry* entry = Find(entry_name);
        if (entry == nullptr) {
            if (error) *error = "'" + entry_name + "' is not in the archive";
            return false;
        }
        const std::string host_path = directory + "/" + library;
        const std::string stamp_path = StampPath(directory, library);
        const std::string source = LibrarySource(path_, archive, *entry);

        ExtractedNative extracted;
        extracted.file = library;
        extracted.soname = library;
        ImageIdentity identity;
        bool identified = false;
        if (archive_known && AlreadyExtracted(source, host_path, stamp_path)) {
            const MappedFile image(host_path);
            identified = ReadImageIdentity(image.data(), image.size(), &identity);
            ++kept;
        } else {
            WrittenLibrary file{source, host_path, stamp_path};
            // Its stamp says that the file is whole and this very entry. The
            // move changes the file's times, so it gets a new stamp below.
            const std::string ahead = prepared + "/" + library;
            if (!prepared.empty()) {
                InTheMaking::Await(ahead);
            }
            if (archive_known && !prepared.empty() &&
                AlreadyExtracted(source, ahead, StampPath(prepared, library)) &&
                ::rename(ahead.c_str(), host_path.c_str()) == 0 &&
                ::stat(host_path.c_str(), &file.about) == 0) {
                const MappedFile image(host_path);
                identified = ReadImageIdentity(image.data(), image.size(), &identity);
                ++taken;
            } else {
                std::vector<std::uint8_t> image;
                if (!Read(entry_name, &image, error) ||
                    !ReplaceFile(image, host_path, &file.about, error)) {
                    return false;
                }
                identified = ReadImageIdentity(image.data(), image.size(), &identity);
            }
            if (archive_known) {
                written.push_back(std::move(file));
            }
        }
        if (identified) {
            if (!identity.soname.empty()) {
                extracted.soname = identity.soname;
            }
            extracted.needed = std::move(identity.needed);
        }
        if (libraries != nullptr) {
            libraries->push_back(std::move(extracted));
        }
    }
    RemoveOtherLibraries(directory, NativeLibraries());
    ARMBAT_LOG_INFO("Armbat",
                    "startup: %zu libraries kept from an earlier start, %zu unpacked ahead, %zu extracted",
                    kept, taken, written.size() - taken);
    if (!written.empty() || !prepared.empty()) {
        std::thread([written = std::move(written), prepared] {
            StampLibraries(written);
            if (!prepared.empty()) {
                // The game has its libraries: what is left there is of no use.
                std::error_code ignored;
                std::filesystem::remove_all(prepared, ignored);
                std::filesystem::remove_all(prepared + ".stamps", ignored);
            }
        }).detach();
    }
    return true;
}

}  // namespace armbat
