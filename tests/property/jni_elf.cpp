// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// 32-bit ARM libraries (runtime/src/loader/elf32_loader.cpp, relocations.cpp,
// dynamic_loader.cpp): a made library lands in guest memory as the ELF for ARM
// rules say, a name is found where a search of every symbol finds it, and a cut
// or damaged file is refused without a read past its end.
#include "property.h"

#include <algorithm>
#include <csetjmp>
#include <csignal>
#include <cstdint>
#include <cstring>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include <elf.h>
#include <sys/mman.h>

#include "armbat/a32_machine.h"
#include "armbat/dynamic_loader.h"
#include "armbat/elf32_loader.h"
#include "armbat/guest_arena.h"

namespace {

using Bytes = std::vector<std::uint8_t>;

constexpr std::uint32_t kPage = 4096;

std::uint32_t PageDown(std::uint64_t value) { return static_cast<std::uint32_t>(value & ~std::uint64_t{kPage - 1}); }
std::uint64_t PageUp(std::uint64_t value) { return (value + kPage - 1) & ~std::uint64_t{kPage - 1}; }

void Put32(Bytes& bytes, std::size_t at, std::uint32_t value) { std::memcpy(&bytes[at], &value, 4); }
std::uint32_t Get32(const Bytes& bytes, std::size_t at) {
    std::uint32_t value = 0;
    std::memcpy(&value, &bytes[at], 4);
    return value;
}

struct Symbol {
    std::string name;
    std::uint32_t value = 0;
    unsigned bind = STB_GLOBAL;
    unsigned type = STT_FUNC;
    std::uint16_t section = SHN_UNDEF;

    bool Exported() const { return section != SHN_UNDEF && bind != STB_LOCAL; }
};

struct Relocation {
    std::uint32_t where = 0;  // address in the library
    std::uint32_t type = 0;
    std::uint32_t symbol = 0;
    std::uint32_t addend = 0;
    bool plt = false;
};

// A library as its maker knows it, and its file.
struct Library {
    Bytes file;
    std::string soname;
    std::vector<std::string> needed;
    std::vector<Elf32_Phdr> loads;
    std::vector<Symbol> symbols;  // in table order, the null symbol first
    std::vector<Relocation> relocations;
    std::uint32_t exidx = 0;
    std::uint32_t exidx_count = 0;
    std::size_t headers_end = 0;
    std::vector<std::size_t> words;  // file offsets of the words that steer the loader
    std::string about;

    const Symbol* Find(const std::string& name) const {
        for (const Symbol& symbol : symbols) {
            if (symbol.Exported() && symbol.name == name) {
                return &symbol;
            }
        }
        return nullptr;
    }
};

std::uint32_t SysvHash(const std::string& name) {
    unsigned long h = 0;
    for (const char c : name) {
        h = (h << 4) + static_cast<unsigned char>(c);
        const unsigned long g = h & 0xf0000000ul;
        if (g != 0) {
            h ^= g >> 24;
        }
        h &= ~g;
    }
    return static_cast<std::uint32_t>(h);
}

std::uint32_t GnuHash(const std::string& name) {
    std::uint32_t h = 5381;
    for (const char c : name) {
        h = h * 33 + static_cast<unsigned char>(c);
    }
    return h;
}

std::string MakeName(prop::Random& random) {
    static const std::vector<std::string> common = {"a",        "b",          "foo",      "foobar",
                                                    "JNI_OnLoad", "Java_a_B_c", "_Z3barv", "bar"};
    if (random.Chance(60)) {
        return random.Pick(common);
    }
    std::string name;
    const std::uint32_t length = 1 + random.Below(random.Chance(10) ? 200 : 12);
    for (std::uint32_t i = 0; i < length; ++i) {
        // A name is bytes: an obfuscator writes UTF-8 ones, above 0x7f.
        name += static_cast<char>(random.Chance(10) ? 0x80 + random.Below(0x80) : 'a' + random.Below(26));
    }
    return name;
}

Library Make(prop::Random& random, const std::string& soname) {
    Library made;
    made.soname = soname;
    if (random.Chance(50)) {
        made.needed.push_back("libc.so");
    }
    if (random.Chance(30)) {
        made.needed.push_back("libm.so");
    }

    // Undefined and local names, then the exported ones: DT_GNU_HASH wants
    // that order. A name may be all three, but is exported once.
    std::vector<Symbol> hidden(1);
    std::vector<Symbol> exported;
    hidden[0].bind = STB_LOCAL;
    hidden[0].type = STT_NOTYPE;
    std::set<std::string> taken;
    const std::uint32_t wanted = random.Below(30);
    for (std::uint32_t i = 0; i < wanted; ++i) {
        Symbol symbol;
        symbol.name = MakeName(random);
        static const std::vector<unsigned> types = {STT_FUNC, STT_FUNC, STT_OBJECT, STT_NOTYPE, STT_TLS};
        symbol.type = random.Pick(types);
        const std::uint32_t kind = random.Below(10);
        symbol.bind = random.Chance(30) ? STB_WEAK : STB_GLOBAL;
        if (kind < 2) {
            if (symbol.type == STT_TLS) {
                symbol.type = STT_OBJECT;
            }
            hidden.push_back(symbol);
        } else {
            symbol.section = random.Chance(10) && symbol.type != STT_TLS ? static_cast<std::uint16_t>(SHN_ABS)
                                                                        : static_cast<std::uint16_t>(1 + random.Below(9));
            if (kind < 4) {
                symbol.bind = STB_LOCAL;
                hidden.push_back(symbol);
            } else if (taken.insert(symbol.name).second) {
                exported.push_back(symbol);
            }
        }
    }
    const std::uint32_t table = random.Below(4);  // 0 none, 1 SysV, 2 GNU, 3 both
    const std::uint32_t buckets = 1 + random.Below(static_cast<std::uint32_t>(exported.size()) + 3);
    std::stable_sort(exported.begin(), exported.end(), [&](const Symbol& a, const Symbol& b) {
        return GnuHash(a.name) % buckets < GnuHash(b.name) % buckets;
    });
    const auto first_exported = static_cast<std::uint32_t>(hidden.size());
    made.symbols = hidden;
    made.symbols.insert(made.symbols.end(), exported.begin(), exported.end());
    const auto count = static_cast<std::uint32_t>(made.symbols.size());

    std::string strings(1, '\0');
    const bool share_tails = random.Chance(50);
    const auto intern = [&](const std::string& text) -> std::uint32_t {
        if (text.empty()) {
            return 0;
        }
        const std::string ended = text + '\0';
        const std::size_t at = share_tails ? strings.find(ended) : std::string::npos;
        if (at != std::string::npos) {
            return static_cast<std::uint32_t>(at);
        }
        strings += ended;
        return static_cast<std::uint32_t>(strings.size() - ended.size());
    };
    std::vector<std::uint32_t> name_at;
    for (const Symbol& symbol : made.symbols) {
        name_at.push_back(intern(symbol.name));
    }
    const std::uint32_t soname_at = intern(made.soname);
    std::vector<std::uint32_t> needed_at;
    for (const std::string& name : made.needed) {
        needed_at.push_back(intern(name));
    }

    // Two relocations never touch one word.
    const std::uint32_t data_slots = 1 + random.Below(60);
    const std::uint32_t text_slots = 1 + random.Below(30);
    std::vector<std::uint32_t> free_slots;
    for (std::uint32_t i = 0; i < data_slots; ++i) {
        free_slots.push_back(i);
    }
    const std::uint32_t rel_count = random.Below(data_slots + 1);
    std::uint32_t plt_count = 0;
    std::vector<std::uint32_t> normal;
    std::vector<std::uint32_t> thread_local_symbols{0};
    for (std::uint32_t i = 0; i < count; ++i) {
        (made.symbols[i].type == STT_TLS ? thread_local_symbols : normal).push_back(i);
    }
    static const std::vector<std::uint32_t> types = {
        R_ARM_RELATIVE, R_ARM_RELATIVE,     R_ARM_ABS32,        R_ARM_ABS32, R_ARM_GLOB_DAT,
        R_ARM_REL32,    R_ARM_TLS_DTPMOD32, R_ARM_TLS_DTPOFF32, 42 /* PREL31 */, R_ARM_JUMP_SLOT,
        38 /* TARGET1 */, R_ARM_NONE};
    for (std::uint32_t i = 0; i < rel_count; ++i) {
        Relocation relocation;
        relocation.type = random.Pick(types);
        const std::uint32_t slot = random.Below(static_cast<std::uint32_t>(free_slots.size()));
        relocation.where = free_slots[slot] * 8 + (random.Chance(10) ? random.Below(5) : 0);
        free_slots.erase(free_slots.begin() + slot);
        const bool of_thread = relocation.type == R_ARM_TLS_DTPMOD32 || relocation.type == R_ARM_TLS_DTPOFF32;
        relocation.symbol = relocation.type == R_ARM_RELATIVE ? 0 : random.Pick(of_thread ? thread_local_symbols : normal);
        relocation.addend = random.Word();
        relocation.plt = relocation.type == R_ARM_JUMP_SLOT;
        plt_count += relocation.plt ? 1 : 0;
        made.relocations.push_back(relocation);
    }

    // ---- where everything goes ----
    const std::uint32_t segment_count = 4 + (random.Chance(30) ? 1u : 0u);
    std::uint32_t at = sizeof(Elf32_Ehdr) + segment_count * sizeof(Elf32_Phdr);
    made.headers_end = at;
    const auto place = [&at](std::uint64_t size) {
        const std::uint32_t here = at;
        at = static_cast<std::uint32_t>((at + size + 3) & ~std::uint64_t{3});
        return here;
    };
    const bool early_sections = random.Chance(30);
    std::uint32_t sections_at = early_sections ? place(3 * sizeof(Elf32_Shdr)) : 0;
    // patchelf moves a table that grew behind everything else.
    const bool late_tables = random.Chance(30);
    std::uint32_t symbols_at = late_tables ? 0 : place(count * sizeof(Elf32_Sym));
    std::uint32_t strings_at = late_tables ? 0 : place(strings.size());
    const std::uint32_t sysv_at = place((table & 1) != 0 ? 4 * (2 + buckets + count) : 0);
    const std::uint32_t gnu_at = place((table & 2) != 0 ? 4 * (4 + 1 + buckets + exported.size()) : 0);
    const std::uint32_t rel_at = place((made.relocations.size() - plt_count) * sizeof(Elf32_Rel));
    const std::uint32_t plt_at = place(plt_count * sizeof(Elf32_Rel));
    made.exidx_count = random.Below(4);
    const std::uint32_t exidx_at = place(made.exidx_count * 8);
    const std::uint32_t text_at = place(text_slots * 8);
    const std::uint32_t first_end = at;

    const std::uint32_t first_address = random.Below(3) * kPage;
    const std::uint32_t dynamic_at = place(40 * sizeof(Elf32_Dyn));
    const std::uint32_t data_at = place(data_slots * 8);
    if (late_tables) {
        symbols_at = place(count * sizeof(Elf32_Sym));
        strings_at = place(strings.size());
    }
    const std::uint32_t second_end = at;
    // The second segment starts in the first one's last page (old linkers), on
    // the next page, or some pages later.
    const std::uint32_t gap = random.Below(4);
    const std::uint32_t second_address =
        gap == 0 ? first_address + dynamic_at : first_address + dynamic_at + gap * kPage;
    const std::uint32_t extra = random.Chance(50) ? random.Below(3 * kPage) : 0;
    const std::uint32_t tables_address = late_tables ? second_address - dynamic_at : first_address;
    if (sections_at == 0) {
        sections_at = place(3 * sizeof(Elf32_Shdr));
    }

    made.file.resize(at);
    Bytes& file = made.file;
    for (std::size_t i = made.headers_end; i < file.size(); ++i) {
        file[i] = static_cast<std::uint8_t>(random.Next());
    }

    // ---- values that need addresses ----
    for (Symbol& symbol : made.symbols) {
        if (symbol.section == SHN_UNDEF) {
            continue;
        }
        symbol.value = symbol.section == SHN_ABS  ? random.Word()
                       : symbol.type == STT_TLS   ? random.Below(256)
                                                  : first_address + text_at + random.Below(text_slots * 8);
        if (symbol.value == 0) {
            symbol.value = symbol.type == STT_TLS ? 0 : 1;
        }
    }
    for (Relocation& relocation : made.relocations) {
        relocation.where += second_address + (data_at - dynamic_at);
        // Bit 31 of a PREL31 word is the unwinder's own; the rest is a signed
        // 31-bit addend.
        Put32(file, relocation.where - second_address + dynamic_at, relocation.addend);
    }

    // ---- the headers ----
    Elf32_Ehdr header{};
    std::memcpy(header.e_ident, ELFMAG, SELFMAG);
    header.e_ident[EI_CLASS] = ELFCLASS32;
    header.e_ident[EI_DATA] = ELFDATA2LSB;
    header.e_ident[EI_VERSION] = EV_CURRENT;
    header.e_type = ET_DYN;
    header.e_machine = EM_ARM;
    header.e_version = EV_CURRENT;
    header.e_phoff = sizeof(Elf32_Ehdr);
    header.e_shoff = sections_at;
    header.e_flags = 0x05000200;
    header.e_ehsize = sizeof(Elf32_Ehdr);
    header.e_phentsize = sizeof(Elf32_Phdr);
    header.e_phnum = static_cast<Elf32_Half>(segment_count);
    header.e_shentsize = sizeof(Elf32_Shdr);
    header.e_shnum = 3;
    std::memcpy(file.data(), &header, sizeof header);
    made.words.push_back(offsetof(Elf32_Ehdr, e_phoff));
    made.words.push_back(offsetof(Elf32_Ehdr, e_shoff));

    std::vector<Elf32_Phdr> segments;
    const auto segment = [&](std::uint32_t type, std::uint32_t offset, std::uint32_t address, std::uint32_t size,
                             std::uint32_t memory) {
        Elf32_Phdr entry{};
        entry.p_type = type;
        entry.p_offset = offset;
        entry.p_vaddr = entry.p_paddr = address;
        entry.p_filesz = size;
        entry.p_memsz = memory;
        entry.p_align = kPage;
        segments.push_back(entry);
        if (type == PT_LOAD) {
            made.loads.push_back(entry);
        }
    };
    if (random.Chance(50)) {
        segment(PT_DYNAMIC, dynamic_at, second_address, 40 * sizeof(Elf32_Dyn), 40 * sizeof(Elf32_Dyn));
    }
    segment(PT_LOAD, 0, first_address, first_end, first_end);
    segment(PT_LOAD, dynamic_at, second_address, second_end - dynamic_at, second_end - dynamic_at + extra);
    if (segment_count == 5) {
        // Memory without a file part, on pages of its own.
        const auto address = static_cast<std::uint32_t>(PageUp(second_address + second_end - dynamic_at + extra)) +
                             random.Below(3) * kPage;
        segment(PT_LOAD, second_end, address, 0, 1 + random.Below(2 * kPage));
    }
    if (segments[0].p_type != PT_DYNAMIC) {
        segment(PT_DYNAMIC, dynamic_at, second_address, 40 * sizeof(Elf32_Dyn), 40 * sizeof(Elf32_Dyn));
    }
    segment(PT_ARM_EXIDX, exidx_at, first_address + exidx_at, made.exidx_count * 8, made.exidx_count * 8);
    made.exidx = made.exidx_count != 0 ? first_address + exidx_at : 0;
    for (std::size_t i = 0; i < segments.size(); ++i) {
        const std::size_t where = sizeof(Elf32_Ehdr) + i * sizeof(Elf32_Phdr);
        std::memcpy(&file[where], &segments[i], sizeof(Elf32_Phdr));
        for (std::size_t word = 0; word < 6; ++word) {
            made.words.push_back(where + word * 4);
        }
    }

    // ---- the tables ----
    for (std::uint32_t i = 0; i < count; ++i) {
        const Symbol& symbol = made.symbols[i];
        Elf32_Sym entry{};
        entry.st_name = name_at[i];
        entry.st_value = symbol.value;
        entry.st_info = static_cast<unsigned char>(ELF32_ST_INFO(symbol.bind, symbol.type));
        entry.st_shndx = symbol.section;
        const std::size_t where = symbols_at + i * sizeof(Elf32_Sym);
        std::memcpy(&file[where], &entry, sizeof entry);
        made.words.push_back(where);
    }
    std::memcpy(&file[strings_at], strings.data(), strings.size());
    if ((table & 1) != 0) {
        Bytes words(4 * (2 + buckets + count));
        Put32(words, 0, buckets);
        Put32(words, 4, count);
        for (std::uint32_t i = 1; i < count; ++i) {
            const std::size_t head = 4 * (2 + SysvHash(made.symbols[i].name) % buckets);
            Put32(words, 4 * (2 + buckets + i), Get32(words, head));
            Put32(words, head, i);
        }
        std::copy(words.begin(), words.end(), file.begin() + sysv_at);
        for (std::size_t i = 0; i < words.size(); i += 4) {
            made.words.push_back(sysv_at + i);
        }
    }
    if ((table & 2) != 0) {
        Put32(file, gnu_at, buckets);
        Put32(file, gnu_at + 4, first_exported);
        Put32(file, gnu_at + 8, 1);
        Put32(file, gnu_at + 12, 5);
        Put32(file, gnu_at + 16, 0xffffffffu);
        const std::size_t heads = gnu_at + 20;
        for (std::uint32_t i = 0; i < buckets; ++i) {
            Put32(file, heads + i * 4, 0);
        }
        for (std::uint32_t i = 0; i < exported.size(); ++i) {
            const std::uint32_t hash = GnuHash(exported[i].name);
            const bool last = i + 1 == exported.size() || GnuHash(exported[i + 1].name) % buckets != hash % buckets;
            Put32(file, heads + (buckets + i) * 4, (hash & ~1u) | (last ? 1u : 0u));
            const std::size_t head = heads + hash % buckets * 4;
            if (Get32(file, head) == 0) {
                Put32(file, head, first_exported + i);
            }
        }
        for (std::size_t i = 0; i < 5 + buckets + exported.size(); ++i) {
            made.words.push_back(gnu_at + i * 4);
        }
    }
    std::uint32_t rel_next = rel_at;
    std::uint32_t plt_next = plt_at;
    for (const Relocation& relocation : made.relocations) {
        std::uint32_t& next = relocation.plt ? plt_next : rel_next;
        Put32(file, next, relocation.where);
        Put32(file, next + 4, ELF32_R_INFO(relocation.symbol, relocation.type));
        made.words.push_back(next);
        made.words.push_back(next + 4);
        next += sizeof(Elf32_Rel);
    }

    std::vector<std::pair<std::int32_t, std::uint32_t>> dynamic = {
        {DT_SYMTAB, tables_address + symbols_at}, {DT_STRTAB, tables_address + strings_at},
        {DT_SYMENT, sizeof(Elf32_Sym)},           {DT_SONAME, soname_at},
        {DT_FLAGS, 0},
    };
    // Some linkers leave the string table's size out.
    if (random.Chance(90)) {
        dynamic.emplace_back(DT_STRSZ, static_cast<std::uint32_t>(strings.size()));
    }
    for (const std::uint32_t name : needed_at) {
        dynamic.emplace_back(DT_NEEDED, name);
    }
    if ((table & 1) != 0) {
        dynamic.emplace_back(DT_HASH, first_address + sysv_at);
    }
    if ((table & 2) != 0) {
        dynamic.emplace_back(DT_GNU_HASH, first_address + gnu_at);
    }
    if (rel_next != rel_at) {
        dynamic.emplace_back(DT_REL, first_address + rel_at);
        dynamic.emplace_back(DT_RELSZ, rel_next - rel_at);
        dynamic.emplace_back(DT_RELENT, sizeof(Elf32_Rel));
    }
    if (plt_next != plt_at) {
        dynamic.emplace_back(DT_JMPREL, first_address + plt_at);
        dynamic.emplace_back(DT_PLTRELSZ, plt_next - plt_at);
        dynamic.emplace_back(DT_PLTREL, DT_REL);
    }
    for (std::size_t i = dynamic.size(); i > 1; --i) {
        std::swap(dynamic[i - 1], dynamic[random.Below(static_cast<std::uint32_t>(i))]);
    }
    // The tags come in any order, the needed libraries in theirs.
    std::size_t next_needed = 0;
    for (auto& [tag, value] : dynamic) {
        if (tag == DT_NEEDED) {
            value = needed_at[next_needed++];
        }
    }
    dynamic.emplace_back(DT_NULL, 0);
    // The table ends at DT_NULL, whatever follows it.
    dynamic.emplace_back(DT_RELA, first_address);
    dynamic.emplace_back(DT_STRTAB, 0);
    for (std::size_t i = 0; i < dynamic.size(); ++i) {
        const std::size_t where = dynamic_at + i * sizeof(Elf32_Dyn);
        Put32(file, where, static_cast<std::uint32_t>(dynamic[i].first));
        Put32(file, where + 4, dynamic[i].second);
        made.words.push_back(where);
        made.words.push_back(where + 4);
    }

    Elf32_Shdr sections[3]{};
    sections[1].sh_type = SHT_DYNSYM;
    sections[1].sh_offset = symbols_at;
    sections[1].sh_size = count * static_cast<std::uint32_t>(sizeof(Elf32_Sym));
    sections[1].sh_entsize = sizeof(Elf32_Sym);
    sections[1].sh_link = 2;
    sections[2].sh_type = SHT_STRTAB;
    sections[2].sh_offset = strings_at;
    sections[2].sh_size = static_cast<std::uint32_t>(strings.size());
    std::memcpy(&file[sections_at], sections, sizeof sections);
    for (const std::size_t word : {4, 5, 6, 9}) {
        made.words.push_back(sections_at + sizeof(Elf32_Shdr) + word * 4);
        made.words.push_back(sections_at + 2 * sizeof(Elf32_Shdr) + word * 4);
    }

    static const char* const kTables[] = {"no hash table", "DT_HASH", "DT_GNU_HASH", "both hash tables"};
    made.about = made.soname + " (" + std::to_string(count) + " symbols, " + kTables[table] + ")";
    return made;
}

using Imports = std::map<std::string, std::uint32_t>;

// What the ELF for ARM rules put into memory for `made` at `base`: each page
// of a segment zero, then the file's bytes, then the relocations. False with
// the name when a needed name is nowhere.
bool Expected(const Library& made, std::uint32_t base, const Imports& imports, std::map<std::uint32_t, Bytes>* pages,
              std::string* missing) {
    const auto byte = [&](std::uint32_t address) -> std::uint8_t& {
        Bytes& page = (*pages)[PageDown(address)];
        page.resize(kPage);
        return page[address % kPage];
    };
    for (const Elf32_Phdr& load : made.loads) {
        for (std::uint64_t page = PageDown(base + load.p_vaddr); page < PageUp(base + load.p_vaddr + load.p_memsz);
             page += kPage) {
            byte(static_cast<std::uint32_t>(page));
        }
    }
    for (const Elf32_Phdr& load : made.loads) {
        for (std::uint32_t i = 0; i < load.p_filesz; ++i) {
            byte(base + load.p_vaddr + i) = made.file[load.p_offset + i];
        }
    }
    for (const Relocation& relocation : made.relocations) {
        if (relocation.type == R_ARM_NONE) {
            continue;
        }
        const Symbol& symbol = made.symbols[relocation.symbol];
        std::uint32_t s = 0;
        if (relocation.symbol != 0 && symbol.section == SHN_UNDEF) {
            const auto found = imports.find(symbol.name);
            if (found != imports.end()) {
                s = found->second;
            } else if (symbol.bind != STB_WEAK) {
                *missing = symbol.name;
                return false;
            }
        } else if (relocation.symbol != 0) {
            s = symbol.section == SHN_ABS || symbol.type == STT_TLS ? symbol.value : base + symbol.value;
        }
        const std::uint32_t a = relocation.addend;
        const std::uint32_t p = base + relocation.where;
        std::uint32_t word = 0;
        switch (relocation.type) {
        case R_ARM_RELATIVE: word = base + a; break;
        case R_ARM_ABS32:
        case 38: word = s + a; break;
        case R_ARM_REL32: word = s + a - p; break;
        case R_ARM_GLOB_DAT:
        case R_ARM_JUMP_SLOT: word = s; break;
        case 42: {
            // S + A - P in 31 bits, A being the word's low 31 with their sign.
            const std::int64_t addend = (a & 0x40000000u) != 0 ? std::int64_t{a & 0x7fffffffu} - 0x80000000ll
                                                               : std::int64_t{a & 0x7fffffffu};
            word = static_cast<std::uint32_t>((std::int64_t{s} + addend - std::int64_t{p}) & 0x7fffffff) |
                   (a & 0x80000000u);
            break;
        }
        case R_ARM_TLS_DTPMOD32: word = 1; break;
        // The variable's place in its library's thread block, not an address.
        case R_ARM_TLS_DTPOFF32: word = s + a; break;
        default: break;
        }
        for (std::uint32_t i = 0; i < 4; ++i) {
            byte(p + i) = static_cast<std::uint8_t>(word >> (8 * i));
        }
    }
    return true;
}

// Where memory differs from what the rules say, or "".
std::string Compare(const armbat::GuestArena& arena, const Library& made, std::uint32_t base,
                    const std::map<std::uint32_t, Bytes>& pages) {
    char text[200];
    for (const auto& [address, page] : pages) {
        if (!arena.IsMapped(address, kPage)) {
            std::snprintf(text, sizeof text, "page 0x%08x is not mapped", address);
            return text;
        }
        if (std::memcmp(arena.Ptr(address), page.data(), kPage) == 0) {
            continue;
        }
        std::uint32_t at = 0;
        while (static_cast<std::uint8_t>(arena.Ptr(address)[at]) == page[at]) {
            ++at;
        }
        const std::uint32_t inside = address + at - base;
        std::string what;
        for (const Relocation& relocation : made.relocations) {
            if (inside >= relocation.where && inside < relocation.where + 4) {
                what = ", a relocation of type " + std::to_string(relocation.type);
            }
        }
        std::snprintf(text, sizeof text, "byte +0x%x is %02x, not %02x", inside,
                      static_cast<unsigned>(arena.Ptr(address)[at]), page[at]);
        return text + what;
    }
    return "";
}

std::uint32_t AddressOf(const Symbol& symbol, std::uint32_t base) {
    return symbol.section == SHN_ABS ? symbol.value : base + symbol.value;
}

std::string Printable(const std::string& name) {
    std::string text;
    for (const char c : name) {
        char hex[8];
        std::snprintf(hex, sizeof hex, "\\x%02x", static_cast<unsigned char>(c));
        text += c > ' ' && c < 0x7f ? std::string(1, c) : std::string(hex);
    }
    return "'" + text + "'";
}

std::vector<std::string> DeclaredFunctions(const Library& made) {
    std::vector<std::string> names;
    for (const Symbol& symbol : made.symbols) {
        // A label without a type is an entry point too: Facebook's
        // libsuperpackmerged.so has its JNI_OnLoad as one.
        if (symbol.Exported() &&
            (symbol.type == STT_FUNC || (symbol.type == STT_NOTYPE && symbol.section != SHN_ABS))) {
            names.push_back(symbol.name);
        }
    }
    return names;
}

std::string LoadsAsMade(prop::Random& random, armbat::GuestArena& arena) {
    const Library made = Make(random, "libmade.so");
    Imports imports;
    for (const Symbol& symbol : made.symbols) {
        if (symbol.section == SHN_UNDEF && !symbol.name.empty() && !random.Chance(symbol.bind == STB_WEAK ? 50 : 3)) {
            imports[symbol.name] = 0x1000 + (random.Word() & 0x7fffffff);
        }
    }
    static const std::vector<std::uint32_t> bases = {0x00100000, 0x10000000, 0x7ffff000, 0xf0000000};
    const std::uint32_t base = random.Pick(bases) + random.Below(16) * kPage;

    std::map<std::uint32_t, Bytes> pages;
    std::string missing;
    const bool loads = Expected(made, base, imports, &pages, &missing);

    armbat::Elf32Loader loader(arena);
    loader.AddVirtualLibrary("libc.so");
    loader.AddVirtualLibrary("libm.so");
    loader.SetImportResolver([&](std::string_view name) {
        const auto found = imports.find(std::string(name));
        return found != imports.end() ? found->second : 0u;
    });
    std::string error;
    const auto library = loader.Load(made.file.data(), made.file.size(), base, &error);
    std::string broke;
    if (!loads) {
        // The names the platform prints for a missing symbol are how a report
        // is read.
        if (library.has_value()) {
            broke = "loaded without " + Printable(missing);
        } else if (error.find(missing) == std::string::npos) {
            broke = "refused without naming " + Printable(missing) + ": " + error;
        }
        for (const auto& [address, page] : pages) {
            if (broke.empty() && !library.has_value() && arena.IsMapped(address)) {
                broke = "a refused library stayed mapped";
            }
        }
    } else if (!library.has_value()) {
        broke = "refused: " + error;
    } else {
        broke = Compare(arena, made, base, pages);
        if (broke.empty() && (library->soname != made.soname || library->needed != made.needed)) {
            broke = "soname or needed libraries read wrong: " + library->soname;
        }
        if (broke.empty() && library->exidx_count != made.exidx_count) {
            broke = "unwind table of " + std::to_string(library->exidx_count) + " entries, not " +
                    std::to_string(made.exidx_count);
        }
        if (broke.empty() && made.exidx_count != 0 && library->exidx != base + made.exidx) {
            broke = "unwind table in the wrong place";
        }
        for (const Symbol& symbol : made.symbols) {
            if (!broke.empty() || symbol.name.empty() || symbol.type == STT_TLS) {
                continue;
            }
            const Symbol* const found = made.Find(symbol.name);
            if (found != nullptr && found->type == STT_TLS) {
                continue;
            }
            const std::uint32_t want = found != nullptr ? AddressOf(*found, base) : 0;
            const std::uint32_t got = loader.Sym(*library, symbol.name);
            if (got != want) {
                char text[64];
                std::snprintf(text, sizeof text, " is 0x%08x, not 0x%08x", got, want);
                broke = Printable(symbol.name) + text;
            }
        }
        const std::string absent = MakeName(random) + "?";
        if (broke.empty() && loader.Sym(*library, absent) != 0) {
            broke = "found " + Printable(absent) + ", which it does not have";
        }
        if (broke.empty()) {
            std::vector<std::pair<std::string, std::uint32_t>> want;
            for (const Symbol& symbol : made.symbols) {
                if (symbol.Exported() && symbol.type == STT_FUNC) {
                    want.emplace_back(symbol.name, AddressOf(symbol, base));
                }
            }
            if (loader.Exports(*library) != want) {
                broke = "the exported functions are not the " + std::to_string(want.size()) + " made";
            }
        }
    }
    for (const auto& [address, page] : pages) {
        arena.Unmap(address, kPage);
    }

    armbat::ImageIdentity identity;
    if (broke.empty() && (!armbat::ReadImageIdentity(made.file.data(), made.file.size(), &identity) ||
                          identity.soname != made.soname || identity.needed != made.needed)) {
        broke = "the file's own soname or needed libraries read wrong: " + Printable(identity.soname);
    }
    if (broke.empty() &&
        armbat::ReadDynamicFunctionNames(made.file.data(), made.file.size()) != DeclaredFunctions(made)) {
        broke = "the file's function names are not the ones made";
    }
    return broke.empty() ? "" : made.about + ": " + broke;
}

// ---- several libraries -------------------------------------------------------

// A name one library asks another for is the first one opened that has it, and
// a library asked by handle answers only for itself.
std::string OpensInOrder(prop::Random& random, armbat::GuestArena& arena, armbat::A32Machine& machine) {
    constexpr std::uint32_t kFirst = 0x20000000;
    armbat::Elf32Loader loader(arena);
    loader.AddVirtualLibrary("libc.so");
    loader.AddVirtualLibrary("libm.so");
    armbat::DynamicLoader dynamic(machine, arena, loader, kFirst);
    loader.SetImportResolver([&](std::string_view name) { return dynamic.Resolve(name); });

    struct Opened {
        Library made;
        std::uint32_t handle;
    };
    std::vector<Opened> opened;
    const auto first_with = [&](const std::string& name) -> std::uint32_t {
        for (const Opened& library : opened) {
            const Symbol* const found = library.made.Find(name);
            if (found != nullptr) {
                return AddressOf(*found, library.handle);
            }
        }
        return 0;
    };
    std::string broke;
    std::set<std::uint32_t> mapped;
    const std::uint32_t count = 2 + random.Below(3);
    for (std::uint32_t i = 0; i < count && broke.empty(); ++i) {
        Library made = Make(random, "lib" + std::to_string(i) + ".so");
        for (Symbol& symbol : made.symbols) {
            if (symbol.type == STT_TLS) {
                symbol.type = STT_OBJECT;  // no thread variables across libraries here
            }
        }
        std::erase_if(made.relocations, [](const Relocation& r) { return r.type == R_ARM_TLS_DTPOFF32; });
        Imports imports;
        for (const Symbol& symbol : made.symbols) {
            const std::uint32_t address = first_with(symbol.name);
            if (symbol.section == SHN_UNDEF && address != 0) {
                imports[symbol.name] = address;
            }
        }
        std::string missing;
        std::string error;
        const std::uint32_t handle = dynamic.OpenEmbedded(made.file.data(), made.file.size(), made.soname, &error);
        std::map<std::uint32_t, Bytes> pages;
        const bool loads = Expected(made, handle, imports, &pages, &missing);
        if ((handle != 0) != loads) {
            broke = made.about + (loads ? " refused: " + error : " loaded without " + Printable(missing));
        } else if (loads) {
            for (const Relocation& relocation : made.relocations) {
                std::uint32_t got = 0;
                std::memcpy(&got, arena.Ptr(handle + relocation.where), 4);
                std::uint32_t want = 0;
                for (std::uint32_t b = 0; b < 4; ++b) {
                    const std::uint32_t address = handle + relocation.where + b;
                    want |= std::uint32_t{pages[PageDown(address)][address % kPage]} << (8 * b);
                }
                if (got != want && broke.empty()) {
                    broke = made.about + ": import of " + Printable(made.symbols[relocation.symbol].name) +
                            " is not the first library's that has it";
                }
            }
            for (const auto& [address, page] : pages) {
                if (!mapped.insert(address).second && broke.empty()) {
                    broke = made.about + " shares a page with an earlier library";
                }
            }
            opened.push_back(Opened{std::move(made), handle});
        }
    }
    for (std::uint32_t i = 0; i < 8 && broke.empty(); ++i) {
        const std::string name = MakeName(random);
        if (dynamic.Resolve(name) != first_with(name)) {
            broke = Printable(name) + " is not the first opened library's";
        }
        for (const Opened& library : opened) {
            const Symbol* const own = library.made.Find(name);
            if (dynamic.Symbol(library.handle, name) != (own != nullptr ? AddressOf(*own, library.handle) : 0)) {
                broke = library.made.about + " asked by handle for " + Printable(name) + " answers another's";
            }
        }
    }
    for (const std::uint32_t address : mapped) {
        arena.Unmap(address, kPage);
    }
    return broke;
}

// ---- damaged files -----------------------------------------------------------

sigjmp_buf g_fault_return;

void OnFault(int) { siglongjmp(g_fault_return, 1); }

// A buffer whose last byte is followed by a page nobody may read.
class GuardedFile {
public:
    explicit GuardedFile(const Bytes& bytes) : size_(PageUp(bytes.size()) + kPage) {
        start_ = static_cast<std::uint8_t*>(
            mmap(nullptr, size_, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
        // The headers stay aligned, so up to three bytes past the end can hide.
        data_ = start_ + size_ - kPage - ((bytes.size() + 3) & ~std::size_t{3});
        std::memset(start_, 0xaa, size_);
        std::copy(bytes.begin(), bytes.end(), data_);
        mprotect(start_ + size_ - kPage, kPage, PROT_NONE);
    }
    ~GuardedFile() { munmap(start_, size_); }
    GuardedFile(const GuardedFile&) = delete;
    GuardedFile& operator=(const GuardedFile&) = delete;
    const std::uint8_t* data() const { return data_; }

private:
    std::size_t size_;
    std::uint8_t* start_;
    std::uint8_t* data_;
};

std::string DamagedIsRefused(prop::Random& random, armbat::GuestArena& arena) {
    Library made = Make(random, "libmade.so");
    std::string what;
    bool must_refuse = false;
    const bool cut = random.Chance(50);
    if (cut) {
        const auto whole = static_cast<std::uint32_t>(made.file.size());
        const std::size_t size = random.Chance(40) ? whole - 1 - random.Below(200) : random.Below(whole);
        must_refuse = size < made.headers_end;
        for (const Elf32_Phdr& load : made.loads) {
            must_refuse = must_refuse || load.p_offset + load.p_filesz > size;
        }
        what = "cut from " + std::to_string(made.file.size()) + " to " + std::to_string(size) + " bytes";
        made.file.resize(size);
    } else {
        const std::uint32_t changes = 1 + random.Below(2);
        for (std::uint32_t i = 0; i < changes; ++i) {
            const std::size_t at = random.Pick(made.words);
            // Tables stay on a word: the loader reads them as words.
            const std::uint32_t value = random.Word() & ~3u;
            Put32(made.file, at, value);
            char text[64];
            std::snprintf(text, sizeof text, "%sword at %zu set to 0x%x", i == 0 ? "" : ", ", at, value);
            what += text;
        }
    }
    const std::vector<std::string> functions = DeclaredFunctions(made);
    const auto file = std::make_unique<GuardedFile>(made.file);
    // Written after sigsetjmp and read after the jump.
    const char* volatile step = "";
    if (sigsetjmp(g_fault_return, 1) != 0) {
        return made.about + ", " + what + ": " + step + " read outside the file or the library";
    }

    step = "ReadImageIdentity";
    armbat::ImageIdentity identity;
    const bool named = armbat::ReadImageIdentity(file->data(), made.file.size(), &identity);
    if (cut && named && (identity.soname != made.soname || identity.needed != made.needed)) {
        return made.about + ", " + what + ": read soname " + Printable(identity.soname);
    }
    step = "ReadDynamicFunctionNames";
    const std::vector<std::string> names = armbat::ReadDynamicFunctionNames(file->data(), made.file.size());
    if (cut && !names.empty() && names != functions) {
        return made.about + ", " + what + ": read half of its function names";
    }

    step = "Elf32Loader";
    armbat::Elf32Loader loader(arena);
    loader.AddVirtualLibrary("libc.so");
    loader.AddVirtualLibrary("libm.so");
    loader.SetImportResolver([](std::string_view) { return 0x1000u; });
    std::string error;
    const auto library = loader.Load(file->data(), made.file.size(), 0x00100000, &error);
    std::string broke;
    if (library.has_value()) {
        if (must_refuse) {
            broke = "loaded";
        }
        loader.Sym(*library, "foo");
        loader.Sym(*library, "no such name");
        loader.Exports(*library);
    } else {
        if (error.empty()) {
            broke = "refused without a reason";
        } else if (!arena.MappedRanges().empty()) {
            broke = "a refused library stayed mapped";
        }
    }
    for (const auto& [start, length] : arena.MappedRanges()) {
        arena.Unmap(static_cast<std::uint32_t>(start), length);
    }
    return broke.empty() ? "" : made.about + ", " + what + ": " + broke;
}

}  // namespace

int main() {
    armbat::GuestArena arena;
    prop::Check("a library lands as the ELF for ARM rules say", 1500,
                [&](prop::Random& random) { return LoadsAsMade(random, arena); });
    {
        armbat::A32Machine machine(arena);
        prop::Check("a name is the first opened library's that has it", 300,
                    [&](prop::Random& random) { return OpensInOrder(random, arena, machine); });
    }

    struct sigaction action{};
    action.sa_handler = OnFault;
    action.sa_flags = SA_NODEFER;
    sigaction(SIGSEGV, &action, nullptr);
    sigaction(SIGBUS, &action, nullptr);
    armbat::GuestArena small(32u << 20);
    prop::Check("a cut or damaged library is refused and nothing past it is read", 4000,
                [&](prop::Random& random) { return DamagedIsRefused(random, small); });
    return prop::Finish();
}
