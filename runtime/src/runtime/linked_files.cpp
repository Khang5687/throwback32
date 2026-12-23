// Throwback32 file, GPL-3.0-or-later; see LICENSE.
#include "armbat/linked_files.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <climits>
#include <cstdarg>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string_view>
#include <utility>

#include <fcntl.h>
#include <link.h>
#include <strings.h>
#include <sys/mman.h>
#include <unistd.h>

namespace armbat::linked_files {
namespace {

struct Place {
    std::string folder;
    std::string records;
};

// Replaced as a whole and never freed: a call on another thread may read it.
std::atomic<const std::vector<Place>*> g_places{nullptr};
std::mutex g_places_mutex;

struct Link {
    std::string record;
    std::string file;
    // The picked file is there, and it is the one that was picked.
    bool sound = false;
};

// `path` without empty, "." and ".." steps, in `out`. False when it is not absolute or too long.
bool Plain(const char* path, char (&out)[PATH_MAX]) {
    if (path == nullptr || path[0] != '/') {
        return false;
    }
    std::size_t used = 0;
    while (*path != '\0') {
        while (*path == '/') {
            ++path;
        }
        const std::size_t length = ::strcspn(path, "/");
        if (length == 2 && path[0] == '.' && path[1] == '.') {
            while (used > 0 && out[--used] != '/') {
            }
        } else if (length != 0 && !(length == 1 && path[0] == '.')) {
            if (used + length + 2 > sizeof(out)) {
                return false;
            }
            out[used++] = '/';
            std::memcpy(out + used, path, length);
            used += length;
        }
        path += length;
    }
    out[used] = '\0';
    return used != 0;
}

// What follows the expansion folder in the plain path `path` ("<package>" or
// "<package>/<name>"), and the records it belongs to. Shared storage takes
// any case for a name.
const char* Inside(const std::vector<Place>& places, const char* path, const Place** place) {
    for (const Place& candidate : places) {
        const std::size_t length = candidate.folder.size();
        if (::strncasecmp(path, candidate.folder.c_str(), length) == 0 && path[length] == '/') {
            *place = &candidate;
            return path + length + 1;
        }
    }
    return nullptr;
}

std::optional<Link> Load(const std::string& record) {
    const int fd = ::open(record.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        return std::nullopt;
    }
    char text[PATH_MAX + 128];
    const ssize_t length = ::read(fd, text, sizeof(text) - 1);
    ::close(fd);
    Link link;
    link.record = record;
    if (length <= 0) {
        return link;
    }
    text[length] = '\0';
    char* rest = nullptr;
    const long long size = std::strtoll(text, &rest, 10);
    const long long time = std::strtoll(rest, &rest, 10);
    char* const file = *rest == '\n' ? rest + 1 : rest;
    char* const end = std::strchr(file, '\n');
    if (file[0] != '/' || end == nullptr) {
        return link;
    }
    *end = '\0';
    link.file = file;
    struct stat status {};
    link.sound = ::stat(file, &status) == 0 && S_ISREG(status.st_mode) && status.st_size == size &&
                 status.st_mtime == time / 1000 && ::access(file, R_OK) == 0;
    return link;
}

// Names of the records in `folder`.
std::vector<std::string> Records(const std::string& folder) {
    std::vector<std::string> names;
    if (DIR* const directory = ::opendir(folder.c_str())) {
        while (const dirent* const entry = ::readdir(directory)) {
            // The rest are records on their way in.
            if (entry->d_name[0] != '.') {
                names.emplace_back(entry->d_name);
            }
        }
        ::closedir(directory);
    }
    return names;
}

std::optional<Link> Find(const char* path) {
    const std::vector<Place>* const places = g_places.load(std::memory_order_acquire);
    if (places == nullptr) {
        return std::nullopt;
    }
    const int before = errno;
    std::optional<Link> found;
    char plain[PATH_MAX];
    const Place* place = nullptr;
    if (const char* const rest = Plain(path, plain) ? Inside(*places, plain, &place) : nullptr) {
        const char* const name = std::strchr(rest, '/');
        if (name != nullptr && std::strchr(name + 1, '/') == nullptr) {
            const std::string folder = place->records + "/" + std::string(rest, name);
            for (const std::string& record : Records(folder)) {
                if (::strcasecmp(record.c_str(), name + 1) == 0) {
                    found = Load(folder + "/" + record);
                    break;
                }
            }
        }
    }
    errno = before;
    return found;
}

// Listings the platform's Java code has open, and what is still to be added to each.
struct Listing {
    std::vector<std::string> names;
    dirent entry{};
};
std::mutex g_listings_mutex;
std::map<DIR*, Listing> g_listings;
std::atomic<int> g_listing_count{0};

DIR* Opendir(const char* path) {
    DIR* const directory = ::opendir(path);
    if (directory != nullptr) {
        if (std::vector<std::string> names = Unlisted(path); !names.empty()) {
            const std::lock_guard lock(g_listings_mutex);
            g_listings[directory].names = std::move(names);
            g_listing_count.store(static_cast<int>(g_listings.size()), std::memory_order_release);
        }
    }
    return directory;
}

dirent* Readdir(DIR* directory) {
    dirent* const entry = ::readdir(directory);
    if (g_listing_count.load(std::memory_order_acquire) == 0) {
        return entry;
    }
    const int before = errno;
    const std::lock_guard lock(g_listings_mutex);
    const auto found = g_listings.find(directory);
    errno = before;
    if (found == g_listings.end()) {
        return entry;
    }
    Listing& listing = found->second;
    if (entry != nullptr) {
        // Its copy came in after the folder was opened.
        std::erase_if(listing.names, [&](const std::string& name) { return ::strcasecmp(name.c_str(), entry->d_name) == 0; });
        return entry;
    }
    if (listing.names.empty()) {
        return nullptr;
    }
    const std::string name = std::move(listing.names.back());
    listing.names.pop_back();
    listing.entry = {};
    listing.entry.d_ino = 1;
    listing.entry.d_type = DT_REG;
    listing.entry.d_reclen = sizeof(dirent);
    std::memcpy(listing.entry.d_name, name.c_str(), std::min(name.size() + 1, sizeof(listing.entry.d_name) - 1));
    return &listing.entry;
}

int Closedir(DIR* directory) {
    if (g_listing_count.load(std::memory_order_acquire) != 0) {
        const std::lock_guard lock(g_listings_mutex);
        g_listings.erase(directory);
        g_listing_count.store(static_cast<int>(g_listings.size()), std::memory_order_release);
    }
    return ::closedir(directory);
}

int OpenVariadic(const char* path, int flags, ...) {
    mode_t mode = 0;
    if ((flags & O_CREAT) != 0) {
        va_list rest;
        va_start(rest, flags);
        mode = static_cast<mode_t>(va_arg(rest, int));
        va_end(rest);
    }
    return Open(path, flags, mode);
}

// What a checked build calls when open has no mode.
int OpenChecked(const char* path, int flags) { return Open(path, flags, 0); }

struct Replacement {
    std::string_view name;
    void* function;
};

// The 64-bit names are the same functions on 64-bit Linux.
const Replacement kReplacements[] = {
    {"open", reinterpret_cast<void*>(&OpenVariadic)},
    {"open64", reinterpret_cast<void*>(&OpenVariadic)},
    {"__open_2", reinterpret_cast<void*>(&OpenChecked)},
    {"__open64_2", reinterpret_cast<void*>(&OpenChecked)},
    {"stat", reinterpret_cast<void*>(&Stat)},
    {"stat64", reinterpret_cast<void*>(&Stat)},
    {"lstat", reinterpret_cast<void*>(&Lstat)},
    {"lstat64", reinterpret_cast<void*>(&Lstat)},
    {"access", reinterpret_cast<void*>(&Access)},
    {"unlink", reinterpret_cast<void*>(&Unlink)},
    {"remove", reinterpret_cast<void*>(&Remove)},
    {"rename", reinterpret_cast<void*>(&Rename)},
    {"opendir", reinterpret_cast<void*>(&Opendir)},
    {"readdir", reinterpret_cast<void*>(&Readdir)},
    {"readdir64", reinterpret_cast<void*>(&Readdir)},
    {"closedir", reinterpret_cast<void*>(&Closedir)},
};
static_assert(sizeof(void*) == 8, "the 64-bit names above, and Elf64 below");

#if defined(__aarch64__)
constexpr std::uint32_t kJumpSlot = 1026;  // R_AARCH64_JUMP_SLOT
#else
constexpr std::uint32_t kJumpSlot = 7;  // R_X86_64_JUMP_SLOT
#endif

// Writes the replacements into the table a loaded library calls other libraries through.
int HookLibrary(const dl_phdr_info& info) {
    const ElfW(Dyn)* dynamic = nullptr;
    ElfW(Addr) fixed_start = 0;  // the part the linker made read-only
    ElfW(Addr) fixed_end = 0;
    for (int i = 0; i < info.dlpi_phnum; ++i) {
        const ElfW(Phdr)& header = info.dlpi_phdr[i];
        if (header.p_type == PT_DYNAMIC) {
            dynamic = reinterpret_cast<const ElfW(Dyn)*>(info.dlpi_addr + header.p_vaddr);
        } else if (header.p_type == PT_GNU_RELRO) {
            fixed_start = info.dlpi_addr + header.p_vaddr;
            fixed_end = fixed_start + header.p_memsz;
        }
    }
    if (dynamic == nullptr) {
        return 0;
    }
    // glibc has made these addresses absolute, bionic leaves them as they are in the file.
    const auto at = [&info](ElfW(Addr) value) { return value < info.dlpi_addr ? info.dlpi_addr + value : value; };
    const ElfW(Rela)* calls = nullptr;
    std::size_t count = 0;
    const ElfW(Sym)* symbols = nullptr;
    const char* strings = nullptr;
    for (; dynamic->d_tag != DT_NULL; ++dynamic) {
        switch (dynamic->d_tag) {
        case DT_JMPREL:
            calls = reinterpret_cast<const ElfW(Rela)*>(at(dynamic->d_un.d_ptr));
            break;
        case DT_PLTRELSZ:
            count = dynamic->d_un.d_val / sizeof(ElfW(Rela));
            break;
        case DT_SYMTAB:
            symbols = reinterpret_cast<const ElfW(Sym)*>(at(dynamic->d_un.d_ptr));
            break;
        case DT_STRTAB:
            strings = reinterpret_cast<const char*>(at(dynamic->d_un.d_ptr));
            break;
        default:
            break;
        }
    }
    if (calls == nullptr || symbols == nullptr || strings == nullptr) {
        return 0;
    }
    const auto page = static_cast<ElfW(Addr)>(::sysconf(_SC_PAGESIZE));
    int changed = 0;
    for (std::size_t i = 0; i < count; ++i) {
        if (ELF64_R_TYPE(calls[i].r_info) != kJumpSlot) {
            continue;
        }
        const std::string_view name = strings + symbols[ELF64_R_SYM(calls[i].r_info)].st_name;
        const auto* const found = std::find_if(std::begin(kReplacements), std::end(kReplacements),
                                               [name](const Replacement& item) { return item.name == name; });
        if (found == std::end(kReplacements)) {
            continue;
        }
        const ElfW(Addr) slot = info.dlpi_addr + calls[i].r_offset;
        void* const first = reinterpret_cast<void*>(slot & ~(page - 1));
        const bool fixed = slot >= fixed_start && slot < fixed_end;
        if (fixed && ::mprotect(first, page, PROT_READ | PROT_WRITE) != 0) {
            continue;
        }
        __atomic_store_n(reinterpret_cast<void**>(slot), found->function, __ATOMIC_RELEASE);
        if (fixed) {
            ::mprotect(first, page, PROT_READ);
        }
        ++changed;
    }
    return changed;
}

}  // namespace

void Use(const std::string& folder, const std::string& records) {
    const std::lock_guard lock(g_places_mutex);
    const std::vector<Place>* const places = g_places.load(std::memory_order_relaxed);
    char plain[PATH_MAX];
    if (!Plain(folder.c_str(), plain)) {
        return;
    }
    auto more = places == nullptr ? std::make_unique<std::vector<Place>>() : std::make_unique<std::vector<Place>>(*places);
    if (std::none_of(more->begin(), more->end(),
                     [&](const Place& place) { return place.folder == plain && place.records == records; })) {
        more->push_back(Place{plain, records});
        g_places.store(more.release(), std::memory_order_release);
    }
}

int Open(const char* path, int flags, mode_t mode) {
    const std::optional<Link> link = Find(path);
    if (!link) {
        return ::open(path, flags, mode);
    }
    if (link->sound && (flags & (O_CREAT | O_EXCL)) == (O_CREAT | O_EXCL)) {
        errno = EEXIST;
        return -1;
    }
    if (link->sound && (flags & O_TRUNC) == 0) {
        if ((flags & O_ACCMODE) == O_WRONLY) {
            errno = EACCES;
            return -1;
        }
        return ::open(link->file.c_str(), (flags & ~(O_ACCMODE | O_CREAT | O_APPEND)) | O_RDONLY);
    }
    if (link->sound || (flags & O_CREAT) != 0) {
        // The game makes the file itself: from here on it is the game's own.
        const int fd = ::open(path, flags | O_CREAT, (flags & O_CREAT) != 0 ? mode : 0660);
        if (fd >= 0) {
            ::unlink(link->record.c_str());
        }
        return fd;
    }
    return ::open(path, flags, mode);
}

int Stat(const char* path, struct stat* status) {
    const std::optional<Link> link = Find(path);
    return ::stat(link && link->sound ? link->file.c_str() : path, status);
}

int Lstat(const char* path, struct stat* status) {
    const std::optional<Link> link = Find(path);
    // A plain file, also when the user picked it through a link.
    return link && link->sound ? ::stat(link->file.c_str(), status) : ::lstat(path, status);
}

int Access(const char* path, int mode) {
    const std::optional<Link> link = Find(path);
    return ::access(link && link->sound ? link->file.c_str() : path, mode);
}

int Unlink(const char* path) {
    const std::optional<Link> link = Find(path);
    if (!link || !link->sound) {
        return ::unlink(path);
    }
    // The record goes last: until then the game still has the whole file. A
    // file below the link, an older one or the finished copy, goes with it.
    if (::unlink(path) != 0 && errno != ENOENT) {
        return -1;
    }
    return ::unlink(link->record.c_str());
}

int Remove(const char* path) {
    const std::optional<Link> link = Find(path);
    return link && link->sound ? Unlink(path) : ::remove(path);
}

int Rename(const char* from, const char* to) {
    if (g_places.load(std::memory_order_acquire) == nullptr) {
        return ::rename(from, to);
    }
    const std::optional<Link> moved = Find(from);
    const std::optional<Link> replaced = Find(to);
    if (moved && moved->sound) {
        if (replaced && replaced->record == moved->record) {
            return 0;
        }
        // As between two file systems: who gets this copies and deletes.
        errno = EXDEV;
        return -1;
    }
    const int result = ::rename(from, to);
    if (result == 0 && replaced) {
        ::unlink(replaced->record.c_str());
    }
    return result;
}

std::string Whole(int directory, std::string name) {
    const std::vector<Place>* const places = g_places.load(std::memory_order_acquire);
    if (places == nullptr || directory < 0 || name.empty() || name[0] == '/') {
        return name;
    }
    char folder[PATH_MAX];
    const ssize_t length =
        ::readlink(("/proc/self/fd/" + std::to_string(directory)).c_str(), folder, sizeof(folder) - 1);
    if (length <= 0) {
        return name;
    }
    folder[length] = '\0';
    const Place* place = nullptr;
    return Inside(*places, folder, &place) != nullptr ? std::string(folder) + "/" + name : name;
}

std::vector<std::string> Unlisted(const char* path) {
    std::vector<std::string> names;
    const std::vector<Place>* const places = g_places.load(std::memory_order_acquire);
    char plain[PATH_MAX];
    const Place* place = nullptr;
    if (places == nullptr || !Plain(path, plain)) {
        return names;
    }
    const char* const package = Inside(*places, plain, &place);
    if (package == nullptr || std::strchr(package, '/') != nullptr) {
        return names;
    }
    const int before = errno;
    const std::string folder = place->records + "/" + package;
    for (std::string& name : Records(folder)) {
        const std::optional<Link> link = Load(folder + "/" + name);
        if (link && link->sound && ::access((std::string(plain) + "/" + name).c_str(), F_OK) != 0) {
            names.push_back(std::move(name));
        }
    }
    errno = before;
    return names;
}

int Hook(const std::vector<std::string>& libraries) {
    struct Work {
        const std::vector<std::string>& libraries;
        int changed = 0;
    } work{libraries};
    ::dl_iterate_phdr(
        [](dl_phdr_info* info, std::size_t, void* data) {
            Work& todo = *static_cast<Work*>(data);
            const std::string_view path = info->dlpi_name != nullptr ? info->dlpi_name : "";
            const std::string_view name = path.substr(path.rfind('/') + 1);
            if (std::find(todo.libraries.begin(), todo.libraries.end(), name) != todo.libraries.end()) {
                todo.changed += HookLibrary(*info);
            }
            return 0;
        },
        &work);
    return work.changed;
}

int HookPlatform() {
    // java.io, java.nio.file and java.util.zip; then AssetManager and the zip reader below it.
    return Hook({"libjavacore.so", "libopenjdk.so", "libopenjdkjvm.so", "libandroidfw.so", "libziparchive.so"});
}

}  // namespace armbat::linked_files
