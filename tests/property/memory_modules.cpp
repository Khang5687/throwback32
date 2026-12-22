// Throwback32 file, GPL-3.0-or-later; see LICENSE.
// The names the runtime gives guest addresses (guest_modules): any order of
// mapping and unmapping files against a table of who owns each page, the code
// probes that go away with their mapping, and the list of the guest's last
// paths in a fault report.
//
// memory_modules [cache folder] [guest apk folder]: the log and its switches
// go into the first.
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <string>
#include <vector>

#include "armbat/guest_modules.h"
#include "armbat/log.h"
#include "property.h"

namespace {

constexpr std::uint32_t kPage = 4096;
constexpr std::uint32_t kStart = 0x40000000;
constexpr std::uint32_t kPages = 160;
const char* const kProbed = "libprobed.so";
const std::vector<std::uint32_t> kProbes = {0x100, 0x2002, 0x5ffe};

const std::vector<std::string> kPaths = {"/data/app/one/lib/arm/libmain.so", "/data/app/one/lib/arm/libunity.so",
                                         "/system/lib/libc.so", "/data/app/one/base.apk"};

std::string Hex(std::uint32_t value) {
    char text[16];
    std::snprintf(text, sizeof(text), "0x%08x", value);
    return text;
}
std::string BaseName(const std::string& path) { return path.substr(path.find_last_of('/') + 1); }

struct Call {
    std::uint32_t op, a, b, c;
};

std::vector<Call> SomeCalls(prop::Random& random, std::uint32_t most) {
    std::vector<Call> calls(1 + random.Below(most));
    for (Call& call : calls) {
        call.op = random.Below(8);
        call.a = static_cast<std::uint32_t>(random.Next());
        call.b = static_cast<std::uint32_t>(random.Next());
        call.c = static_cast<std::uint32_t>(random.Next());
    }
    return calls;
}

template <typename Replay>
std::string Shortest(std::vector<Call> calls, Replay&& replay) {
    if (replay(calls, nullptr).empty()) {
        return "";
    }
    calls = prop::Shrink(calls, [&](const std::vector<Call>& fewer) { return !replay(fewer, nullptr).empty(); });
    std::string story;
    const std::string broke = replay(calls, &story);
    return broke + "\n" + story;
}

// Every page of a mapped file is named after that file, with the distance from
// the file's first page; a page nobody has is not named after a file that has
// nothing on both sides of it. `apart`: each file keeps to its own part of the
// address space; else one file can lie around another.
std::string Names(const std::vector<Call>& calls, bool apart, std::string* story) {
    armbat::UnregisterGuestMappings(kStart, kPages * kPage);
    std::vector<int> owner(kPages, -1);
    const auto tell = [&](const std::string& text) {
        if (story != nullptr) {
            *story += "    " + text + "\n";
        }
    };
    for (const Call& call : calls) {
        const auto file = static_cast<int>(call.c % kPaths.size());
        const std::uint32_t zone = apart ? kPages / static_cast<std::uint32_t>(kPaths.size()) : kPages;
        const std::uint32_t from = call.a % zone + (apart ? static_cast<std::uint32_t>(file) * zone : 0);
        const std::uint32_t count = std::min(1 + call.b % 12, (from / zone + 1) * zone - from);
        const std::uint32_t at = kStart + from * kPage;
        // What was there goes first, as the kernel's mmap and munmap tell it.
        armbat::UnregisterGuestMappings(at, count * kPage);
        std::fill_n(owner.begin() + from, count, -1);
        if (call.op < 5) {
            tell("map " + std::to_string(count) + " pages of " + kPaths[static_cast<std::size_t>(file)] + " at " + Hex(at));
            armbat::RegisterGuestModuleMapping(at, count * kPage, kPaths[static_cast<std::size_t>(file)]);
            std::fill_n(owner.begin() + from, count, file);
        } else {
            tell("unmap " + std::to_string(count) + " pages at " + Hex(at));
        }
    }
    for (std::uint32_t page = 0; page < kPages; ++page) {
        const std::uint32_t address = kStart + page * kPage + 0x123;
        const std::string name = armbat::DescribeGuestAddress(address);
        if (owner[page] >= 0) {
            const auto first = static_cast<std::uint32_t>(std::find(owner.begin(), owner.end(), owner[page]) - owner.begin());
            char want[128];
            std::snprintf(want, sizeof(want), "%s+0x%x", BaseName(kPaths[static_cast<std::size_t>(owner[page])]).c_str(),
                          (page - first) * kPage + 0x123);
            if (name != want || !armbat::IsGuestModuleAddress(address)) {
                return Hex(address) + " is " + want + ", but is called " + name;
            }
            continue;
        }
        bool inside = false;  // of a file with pages on both sides: its .bss, or a hole
        for (std::size_t file = 0; file < kPaths.size(); ++file) {
            const auto is = [&](int who) { return who == static_cast<int>(file); };
            inside = inside || (std::any_of(owner.begin(), owner.begin() + page, is) &&
                                std::any_of(owner.begin() + page, owner.end(), is) &&
                                name.rfind(BaseName(kPaths[file]) + "+", 0) == 0);
        }
        if (!inside && name != Hex(address)) {
            return Hex(address) + " belongs to no file, but is called " + name;
        }
    }
    return "";
}

// A probe patches its halfword once, and only while the mapping it came with
// is whole: what is mapped there next is not its code.
std::string Probes(const std::vector<Call>& calls, std::string* story) {
    armbat::UnregisterGuestMappings(kStart, kPages * kPage);
    struct Mapping {
        std::uint32_t base;
        std::uint32_t end;
        std::vector<bool> fired;
    };
    std::vector<Mapping> armed;
    const auto tell = [&](const std::string& text) {
        if (story != nullptr) {
            *story += "    " + text + "\n";
        }
    };
    const auto unmap = [&](std::uint32_t at, std::uint32_t length) {
        armbat::UnregisterGuestMappings(at, length);
        armed.erase(std::remove_if(armed.begin(), armed.end(),
                                   [&](const Mapping& mapping) { return mapping.base < at + length && mapping.end > at; }),
                    armed.end());
    };
    for (const Call& call : calls) {
        const std::uint32_t from = call.a % (kPages - 12);
        const std::uint32_t length = (1 + call.b % 12) * kPage;
        const std::uint32_t at = kStart + from * kPage;
        if (call.op < 4) {
            const bool probed = call.c % 4 != 0;
            const std::uint32_t offset = (call.c >> 4) % 4 == 0 ? kPage : 0;
            tell(std::string("map ") + (probed ? kProbed : "libother.so") + " from " + std::to_string(offset) + " at " + Hex(at) +
                 ", " + std::to_string(length / kPage) + " pages");
            unmap(at, length);
            armbat::NoteGuestFileMapping(at, length, offset, std::string("/data/app/one/lib/arm/") + (probed ? kProbed : "libother.so"));
            // Two images that reach over each other would share probes.
            if (probed && offset == 0) {
                armed.push_back({at, at + length, std::vector<bool>(kProbes.size())});
            }
        } else if (call.op < 6) {
            tell("unmap " + std::to_string(length / kPage) + " pages at " + Hex(at));
            unmap(at, length);
        } else if (!armed.empty()) {
            Mapping& mapping = armed[call.a % armed.size()];
            const std::size_t which = call.b % kProbes.size();
            const std::uint32_t pc = mapping.base + kProbes[which];
            // The same address by way of another image fires that one first.
            const auto same = [&](const Mapping& other) {
                return std::any_of(kProbes.begin(), kProbes.end(), [&](std::uint32_t offset) { return other.base + offset == pc; });
            };
            if (std::count_if(armed.begin(), armed.end(), same) != 1) {
                continue;
            }
            tell("the guest runs into " + Hex(pc));
            std::string label;
            const int got = armbat::TakeGuestProbe(pc | (call.c & 1), &label);
            const int want = mapping.fired[which] ? 2 : 1;
            mapping.fired[which] = true;
            if (got != want || (got == 1 && label.rfind(std::string(kProbed) + "+0x", 0) != 0)) {
                return "the breakpoint at " + Hex(pc) + " is " + std::to_string(got) + ", not " + std::to_string(want);
            }
        }
    }
    std::map<std::uint32_t, std::uint32_t> want;
    for (std::uint32_t at = kStart; at < kStart + (kPages + 12) * kPage; at += 2) {
        if ((at & 0xFFF) == 0x100 || (at & 0xFFF) == 0x2 || (at & 0xFFF) == 0xffe || (at & 0xFFF) == 0x800) {
            want[at & ~3u] = 0x47704770;
        }
    }
    for (const Mapping& mapping : armed) {
        for (std::size_t i = 0; i < kProbes.size(); ++i) {
            const std::uint32_t at = mapping.base + kProbes[i];
            std::uint32_t& word = want[at & ~3u];
            if (!mapping.fired[i]) {
                word = (at & 2) != 0 ? (word & 0xFFFF) | 0xBE7B0000 : (word & 0xFFFF0000) | 0xBE7B;
            }
        }
    }
    for (const auto& [at, word] : want) {
        const std::uint32_t got = armbat::ApplyGuestProbes(at, 0x47704770);
        if (got != word) {
            return "the code word at " + Hex(at) + " is run as " + Hex(got) + ", not " + Hex(word);
        }
    }
    return "";
}

// Every path is in the log as a record of its own, in order, however many and
// however long: a record holds 896 bytes, and all of them in one lost the newest.
std::vector<std::string> g_lines;
std::string PathTrace(prop::Random& random) {
    std::vector<std::string> paths(1 + random.Below(40));
    std::string text;
    for (std::string& path : paths) {
        const std::uint32_t length = 1 + random.Below(random.Chance(12) ? 500 : 60);
        path = "/data/data/";
        for (std::uint32_t i = 0; i < length; ++i) {
            path += static_cast<char>('!' + random.Below(94));
        }
        path += " = -" + std::to_string(random.Below(40));
        text += std::string(random.Below(5), ' ') + path + "\n";
    }
    if (random.Chance(50)) {
        text.pop_back();
    }
    armbat::SetGuestPathTrace([text] { return text; });
    armbat::LogGuestPathTrace("guest path: ");
    g_lines.clear();
    armbat::LogLastLines(static_cast<std::uint32_t>(paths.size()),
                         [](const char* line, std::size_t length) { g_lines.emplace_back(line, length); });
    armbat::SetGuestPathTrace(nullptr);
    armbat::LogFlush();
    for (std::size_t i = 0; i < paths.size(); ++i) {
        const std::string want = "guest path: " + paths[i] + "\n";
        if (i >= g_lines.size() || g_lines[i].size() < want.size() ||
            g_lines[i].compare(g_lines[i].size() - want.size(), want.size(), want) != 0) {
            return "path " + std::to_string(i + 1) + " of " + std::to_string(paths.size()) + " is not in the log as itself: " +
                   paths[i].substr(0, 60);
        }
    }
    return "";
}

}  // namespace

int main(int argc, char** argv) {
    // Its own folder: the switches are for this process only.
    const std::string folder = std::string(argc > 1 ? argv[1] : "/tmp") + "/memory_modules." + std::to_string(::getpid());
    const std::string file = folder + "/switches/debug.armbat.probe";
    ::mkdir(folder.c_str(), 0700);
    ::mkdir((folder + "/switches").c_str(), 0700);
    if (std::FILE* const out = std::fopen(file.c_str(), "w"); out != nullptr) {
        std::fprintf(out, "%s:", kProbed);
        for (const std::uint32_t offset : kProbes) {
            std::fprintf(out, "%s%x", offset == kProbes[0] ? "" : ",", offset);
        }
        std::fclose(out);
    }
    if (!armbat::LogStart(folder)) {
        std::printf("FAIL no log in %s\n", folder.c_str());
        return 1;
    }
    armbat::LogSetLevels(armbat::LogLevel::Error, armbat::LogLevel::Off);

    prop::Check("a guest address is named after the file that is mapped there", 1000, [](prop::Random& random) {
        return Shortest(SomeCalls(random, 30), [](const std::vector<Call>& calls, std::string* story) { return Names(calls, true, story); });
    });
    prop::Check("also when another file is mapped on both sides of it", 300, [](prop::Random& random) {
        return Shortest(SomeCalls(random, 30), [](const std::vector<Call>& calls, std::string* story) { return Names(calls, false, story); });
    });
    prop::Check("a code probe goes with its mapping and fires once", 1000,
                [](prop::Random& random) { return Shortest(SomeCalls(random, 30), Probes); });
    prop::Check("a fault report has every path of the guest's last paths", 200, PathTrace);

    armbat::LogStop();
    ::unlink(file.c_str());
    ::rmdir((folder + "/switches").c_str());
    for (const char* const name : {"/current.log", "/current.1.log", "/previous.log"}) {
        ::unlink((folder + name).c_str());
    }
    ::rmdir(folder.c_str());
    return prop::Finish();
}
