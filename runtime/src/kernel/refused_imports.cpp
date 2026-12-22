// Throwback32 file, GPL-3.0-or-later; see LICENSE.
#include "armbat/refused_imports.h"

#include <elf.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_set>
#include <vector>

#include "armbat/log.h"

namespace armbat {
namespace {

const std::unordered_set<std::string_view>& RefusedNames() {
    static const std::unordered_set<std::string_view> names = {
#include "refused_names.inc"
    };
    return names;
}

// The parts of a library file the linker binds imports with.
class DynamicFile {
public:
    explicit DynamicFile(int fd) : fd_(fd) {}

    bool Read() {
        Elf32_Ehdr header{};
        if (!At(0, &header, sizeof(header)) || std::memcmp(header.e_ident, ELFMAG, SELFMAG) != 0 ||
            header.e_ident[EI_CLASS] != ELFCLASS32 || header.e_machine != EM_ARM ||
            header.e_type != ET_DYN || header.e_phentsize != sizeof(Elf32_Phdr) ||
            header.e_phnum > 64) {
            return false;
        }
        segments_.resize(header.e_phnum);
        if (!At(header.e_phoff, segments_.data(), segments_.size() * sizeof(Elf32_Phdr))) {
            return false;
        }
        const auto dynamic = std::find_if(segments_.begin(), segments_.end(),
                                          [](const Elf32_Phdr& p) { return p.p_type == PT_DYNAMIC; });
        if (dynamic == segments_.end() || dynamic->p_filesz > kMostBytes) {
            return false;
        }
        std::vector<Elf32_Dyn> entries(dynamic->p_filesz / sizeof(Elf32_Dyn));
        if (!At(dynamic->p_offset, entries.data(), entries.size() * sizeof(Elf32_Dyn))) {
            return false;
        }
        std::uint32_t symbols = 0;
        std::uint32_t strings = 0;
        std::uint32_t strings_size = 0;
        std::uint32_t hash = 0;
        std::uint32_t gnu_hash = 0;
        for (const Elf32_Dyn& entry : entries) {
            if (entry.d_tag == DT_NULL) {
                break;
            }
            switch (entry.d_tag) {
                case DT_NEEDED: needed.push_back(entry.d_un.d_val); break;
                case DT_SYMTAB: symbols = entry.d_un.d_ptr; break;
                case DT_STRTAB: strings = entry.d_un.d_ptr; break;
                case DT_STRSZ: strings_size = entry.d_un.d_val; break;
                case DT_HASH: hash = entry.d_un.d_ptr; break;
                case DT_GNU_HASH: gnu_hash = entry.d_un.d_ptr; break;
                default: break;
            }
        }
        std::uint32_t chains[2] = {};  // DT_HASH: buckets, then one entry per symbol
        const std::uint32_t count = hash != 0 && At(FileOffset(hash), chains, sizeof(chains))
                                        ? chains[1]
                                        : GnuHashSymbols(gnu_hash);
        strings_offset = FileOffset(strings);
        const std::uint64_t symbols_offset = FileOffset(symbols);
        if (strings_offset == 0 || symbols_offset == 0 || strings_size == 0 ||
            strings_size > kMostBytes || count == 0 || count > kMostBytes / sizeof(Elf32_Sym)) {
            return false;
        }
        text.resize(strings_size);
        table.resize(count);
        return At(strings_offset, text.data(), text.size()) && text.back() == '\0' &&
               At(symbols_offset, table.data(), table.size() * sizeof(Elf32_Sym));
    }

    const char* Text(std::uint32_t at) const { return at < text.size() ? text.data() + at : ""; }

    std::vector<std::uint32_t> needed;
    std::vector<Elf32_Sym> table;
    std::vector<char> text;
    std::uint64_t strings_offset = 0;

private:
    static constexpr std::uint32_t kMostBytes = 64u << 20;

    bool At(std::uint64_t offset, void* out, std::size_t size) const {
        return size != 0 && ::pread(fd_, out, size, static_cast<off_t>(offset)) ==
                                static_cast<ssize_t>(size);
    }

    // DT_GNU_HASH has no count: the last symbol ends the chain that starts last.
    std::uint32_t GnuHashSymbols(std::uint32_t address) const {
        std::uint32_t header[4] = {};  // buckets, first hashed symbol, bloom words, bloom shift
        const std::uint64_t at = address != 0 ? FileOffset(address) : 0;
        if (at == 0 || !At(at, header, sizeof(header)) || header[0] > kMostBytes / 4 ||
            header[2] > kMostBytes / 4) {
            return 0;
        }
        std::vector<std::uint32_t> buckets(header[0]);
        const std::uint64_t first = at + sizeof(header) + std::uint64_t(header[2]) * 4;
        if (!At(first, buckets.data(), buckets.size() * 4)) {
            return 0;
        }
        std::uint32_t last = *std::max_element(buckets.begin(), buckets.end());
        if (last < header[1]) {
            return header[1];
        }
        const std::uint64_t chain = first + buckets.size() * 4;
        for (std::uint32_t value = 0; last < kMostBytes / sizeof(Elf32_Sym); ++last) {
            if (!At(chain + std::uint64_t(last - header[1]) * 4, &value, sizeof(value))) {
                return 0;
            }
            if ((value & 1u) != 0) {
                return last + 1;
            }
        }
        return 0;
    }

    std::uint64_t FileOffset(std::uint32_t address) const {
        for (const Elf32_Phdr& p : segments_) {
            if (p.p_type == PT_LOAD && address >= p.p_vaddr && address - p.p_vaddr < p.p_filesz) {
                return std::uint64_t(p.p_offset) + (address - p.p_vaddr);
            }
        }
        return 0;
    }

    int fd_;
    std::vector<Elf32_Phdr> segments_;
};

// The imports of `file` a library next to it exports: an application that
// brings its own copy of a newer platform library keeps using it.
void DropOwn(const DynamicFile& file, const std::string& folder,
             std::vector<std::uint32_t>* names) {
    for (const std::uint32_t needed : file.needed) {
        if (names->empty()) {
            return;
        }
        FILE* sibling = std::fopen((folder + file.Text(needed)).c_str(), "re");
        if (sibling == nullptr) {
            continue;
        }
        std::unordered_set<std::string_view> own;
        DynamicFile library(::fileno(sibling));
        if (library.Read()) {
            for (const Elf32_Sym& symbol : library.table) {
                if (symbol.st_shndx != SHN_UNDEF) {
                    own.insert(library.Text(symbol.st_name));
                }
            }
        }
        std::fclose(sibling);
        names->erase(std::remove_if(names->begin(), names->end(),
                                    [&](std::uint32_t at) { return own.count(file.Text(at)) != 0; }),
                     names->end());
    }
}

// The file offsets of the first letters to hide.
std::vector<std::uint64_t> FindRefused(int fd, const char* path) {
    DynamicFile file(fd);
    if (!file.Read()) {
        return {};
    }
    const std::string whole = path;
    const std::string folder = whole.substr(0, whole.find_last_of('/') + 1);
    std::vector<std::uint32_t> names;
    for (const Elf32_Sym& symbol : file.table) {
        if (symbol.st_shndx == SHN_UNDEF && ELF32_ST_BIND(symbol.st_info) == STB_GLOBAL &&
            RefusedNames().count(file.Text(symbol.st_name)) != 0) {
            names.push_back(symbol.st_name);
        }
    }
    DropOwn(file, folder, &names);
    for (const std::uint32_t needed : file.needed) {
        const char* name = file.Text(needed);
        if (RefusedNames().count(name) != 0 && ::access((folder + name).c_str(), F_OK) != 0) {
            names.push_back(needed);
        }
    }
    std::vector<std::uint64_t> offsets;
    std::string told;
    for (const std::uint32_t name : names) {
        // A longer string may end in this one; its letter is not ours to change.
        if (name != 0 && file.text[name - 1] == '\0') {
            offsets.push_back(file.strings_offset + name);
            told += std::string(" ") + file.Text(name);
        }
    }
    if (!offsets.empty()) {
        ARMBAT_LOG_INFO("Armbat", "api: %s cannot load without what is not offered:%s",
                        whole.c_str() + folder.size(), told.c_str());
    }
    return offsets;
}

}  // namespace

void RedirectRefusedImports(int fd, const char* path, std::uint64_t offset, std::byte* bytes,
                            std::size_t length) {
    using Key = std::tuple<dev_t, ino_t, off_t, std::int64_t, std::int64_t>;
    static std::mutex mutex;
    static auto& files = *new std::map<Key, std::vector<std::uint64_t>>;
    struct stat about {};
    if (::fstat(fd, &about) != 0 || !S_ISREG(about.st_mode)) {
        return;
    }
    const Key key{about.st_dev, about.st_ino, about.st_size,
                  static_cast<std::int64_t>(about.st_mtim.tv_sec),
                  static_cast<std::int64_t>(about.st_mtim.tv_nsec)};
    const std::lock_guard<std::mutex> lock(mutex);
    auto found = files.find(key);
    if (found == files.end()) {
        found = files.emplace(key, FindRefused(fd, path)).first;
    }
    for (const std::uint64_t at : found->second) {
        if (at >= offset && at - offset < length) {
            bytes[at - offset] = std::byte{'_'};
        }
    }
}

}  // namespace armbat
