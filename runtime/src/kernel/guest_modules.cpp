// Modified for Throwback32: SetGuestPathTrace/LogGuestPathTrace; debug.armbat.probe code probes.
#include "armbat/guest_modules.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <string_view>

#include "armbat/log.h"

#include "armbat/symbolizer.h"

namespace armbat {
namespace {

// Every guest mapping is recorded, not just the merged image: a loader maps the
// head of an image to read its headers, unmaps it again, and then puts the real
// segments somewhere else. Merging those two into one range would claim the
// whole span between them, and every address inside would be described against
// the wrong base.
struct GuestMapping {
    std::uint32_t base;
    std::uint32_t length;
    std::string path;
};

std::mutex g_mutex;
std::vector<GuestMapping> g_mappings;

std::string BaseName(const std::string& path) {
    const std::size_t slash = path.find_last_of('/');
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

// The live mappings folded into one range per image. Caller holds g_mutex.
std::vector<GuestModule> Merged() {
    std::vector<GuestModule> modules;
    for (const GuestMapping& mapping : g_mappings) {
        bool merged = false;
        for (GuestModule& module : modules) {
            if (module.path != mapping.path) {
                continue;
            }
            module.base = std::min(module.base, mapping.base);
            module.end = std::max(module.end, mapping.base + mapping.length);
            merged = true;
            break;
        }
        if (!merged) {
            modules.push_back(
                GuestModule{mapping.base, mapping.base + mapping.length, mapping.path});
        }
    }
    return modules;
}

// One probe: an absolute guest address, armed until it fires once. It lives
// as long as the offset-0 mapping that armed it ([owner_base, owner_end)).
struct Probe {
    std::uint32_t address;
    std::uint32_t owner_base;
    std::uint32_t owner_end;
    std::string label;
    bool fired;
};

struct ProbeSpec {
    std::string file;
    std::vector<std::uint32_t> offsets;
};

// Never freed: threads still translate while the process exits, and Android ends
// a process that locks a destroyed mutex.
std::mutex& g_probe_mutex = *new std::mutex;
std::vector<Probe>& g_probes = *new std::vector<Probe>;
std::atomic<std::size_t> g_armed_probes{0};

// Read once, at the first file mapping: the log (and its switches directory)
// is running by then.
const ProbeSpec& Spec() {
    static const ProbeSpec spec = [] {
        ProbeSpec parsed;
        const std::string value = LogSwitch("debug.armbat.probe");
        const std::size_t colon = value.find(':');
        if (colon == std::string::npos || colon == 0) {
            return parsed;
        }
        parsed.file = value.substr(0, colon);
        std::size_t start = colon + 1;
        while (start < value.size()) {
            std::size_t end = value.find(',', start);
            if (end == std::string::npos) {
                end = value.size();
            }
            const std::string item = value.substr(start, end - start);
            char* rest = nullptr;
            const unsigned long offset = std::strtoul(item.c_str(), &rest, 16);
            if (!item.empty() && rest != nullptr && *rest == '\0') {
                parsed.offsets.push_back(static_cast<std::uint32_t>(offset) & ~1u);
            }
            start = end + 1;
        }
        ARMBAT_LOG_INFO("Armbat", "probe: %zu offset(s) in %s", parsed.offsets.size(),
                        parsed.file.c_str());
        return parsed;
    }();
    return spec;
}

// Caller holds g_probe_mutex.
void CountArmed() {
    std::size_t armed = 0;
    for (const Probe& probe : g_probes) {
        armed += probe.fired ? 0 : 1;
    }
    g_armed_probes.store(armed, std::memory_order_release);
}

}  // namespace

void RegisterGuestModuleMapping(std::uint32_t base, std::uint32_t length, const std::string& path) {
    if (base == 0 || length == 0 || path.empty() || path == "-") {
        return;
    }
    std::lock_guard<std::mutex> lock(g_mutex);
    g_mappings.push_back(GuestMapping{base, length, path});
}

void UnregisterGuestMappings(std::uint32_t address, std::uint32_t length) {
    if (address == 0 || length == 0) {
        return;
    }
    const std::uint32_t end = address + length;
    std::lock_guard<std::mutex> lock(g_mutex);
    std::vector<GuestMapping> kept;
    for (const GuestMapping& mapping : g_mappings) {
        const std::uint32_t mapping_end = mapping.base + mapping.length;
        if (mapping_end <= address || mapping.base >= end) {
            kept.push_back(mapping);
            continue;
        }
        if (mapping.base < address) {
            kept.push_back(GuestMapping{mapping.base, address - mapping.base, mapping.path});
        }
        if (mapping_end > end) {
            kept.push_back(GuestMapping{end, mapping_end - end, mapping.path});
        }
    }
    g_mappings = std::move(kept);
    // A probe whose image is gone must not patch whatever is mapped there next.
    // Often the arming mapping was only the header page a loader mapped to
    // read the ELF header; the probes lie far past it.
    std::lock_guard<std::mutex> probe_lock(g_probe_mutex);
    if (!g_probes.empty()) {
        g_probes.erase(std::remove_if(g_probes.begin(), g_probes.end(),
                                      [&](const Probe& probe) {
                                          return probe.owner_base < end &&
                                                 probe.owner_end > address;
                                      }),
                       g_probes.end());
        CountArmed();
    }
}

void NoteGuestFileMapping(std::uint32_t base, std::uint32_t length, std::uint32_t file_offset,
                          const std::string& path) {
    if (base == 0 || file_offset != 0) {
        return;
    }
    const ProbeSpec& spec = Spec();
    if (spec.offsets.empty() || BaseName(path) != spec.file) {
        return;
    }
    std::lock_guard<std::mutex> lock(g_probe_mutex);
    for (const std::uint32_t offset : spec.offsets) {
        const std::uint32_t address = base + offset;
        char label[384];
        std::snprintf(label, sizeof(label), "%s+0x%x (base 0x%08x, %s)", spec.file.c_str(), offset,
                      base, path.c_str());
        g_probes.push_back(Probe{address, base, base + length, label, false});
    }
    CountArmed();
    ARMBAT_LOG_INFO("Armbat", "probe: armed %zu at base 0x%08x in %s", spec.offsets.size(), base,
                    path.c_str());
}

std::uint32_t ApplyGuestProbes(std::uint32_t address, std::uint32_t word) {
    if (g_armed_probes.load(std::memory_order_acquire) == 0) {
        return word;
    }
    std::lock_guard<std::mutex> lock(g_probe_mutex);
    for (const Probe& probe : g_probes) {
        if (probe.fired || (probe.address & ~3u) != address) {
            continue;
        }
        // BKPT #0x7b, in the halfword the probe names.
        const unsigned shift = (probe.address & 2u) != 0 ? 16u : 0u;
        word = (word & ~(0xffffu << shift)) | (0xbe7bu << shift);
    }
    return word;
}

int TakeGuestProbe(std::uint32_t pc, std::string* label) {
    std::lock_guard<std::mutex> lock(g_probe_mutex);
    for (Probe& probe : g_probes) {
        if (probe.address != (pc & ~1u)) {
            continue;
        }
        if (probe.fired) {
            return 2;
        }
        probe.fired = true;
        CountArmed();
        if (label != nullptr) {
            *label = probe.label;
        }
        return 1;
    }
    return 0;
}

std::vector<GuestModule> GuestModules() {
    std::lock_guard<std::mutex> lock(g_mutex);
    return Merged();
}

bool IsGuestModuleAddress(std::uint32_t address) {
    std::lock_guard<std::mutex> lock(g_mutex);
    for (const GuestModule& module : Merged()) {
        if (address >= module.base && address < module.end) {
            return true;
        }
    }
    return false;
}

std::string DescribeGuestAddress(std::uint32_t address) {
    std::string path;
    std::uint32_t offset = 0;
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        // The file mapped at the address itself, before one that only has
        // mappings on both sides of it (an APK mapped twice, a library between).
        const auto owner = std::find_if(g_mappings.begin(), g_mappings.end(), [&](const GuestMapping& mapping) {
            return address >= mapping.base && address - mapping.base < mapping.length;
        });
        for (const GuestModule& module : Merged()) {
            if (owner != g_mappings.end() ? module.path == owner->path
                                          : address >= module.base && address < module.end) {
                path = module.path;
                offset = address - module.base;
                break;
            }
        }
    }
    if (path.empty()) {
        char plain[16];
        std::snprintf(plain, sizeof(plain), "0x%08x", address);
        return plain;
    }
    char suffix[24];
    std::snprintf(suffix, sizeof(suffix), "+0x%x", offset);
    std::string text = BaseName(path) + suffix;
    // The symbol is looked up outside the mapping lock: the first fault of a
    // session parses the image's symbol table, and no other thread should wait
    // for that to describe its own address.
    const std::string symbol = SymbolizeModuleOffset(path, offset);
    if (!symbol.empty()) {
        text += " (";
        text += symbol;
        text += ')';
    }
    return text;
}

namespace {
std::mutex g_trace_mutex;
std::function<std::string()> g_trace_source;
}  // namespace

void SetGuestPathTrace(std::function<std::string()> source) {
    const std::lock_guard lock(g_trace_mutex);
    g_trace_source = std::move(source);
}

void LogGuestPathTrace(const char* heading) {
    std::function<std::string()> source;
    {
        const std::lock_guard lock(g_trace_mutex);
        source = g_trace_source;
    }
    if (!source) {
        return;
    }
    // One record per path: a log record holds 896 bytes, and the whole list in
    // one record kept only its oldest eight entries.
    const std::string text = source();
    std::string_view rest = text;
    while (!rest.empty()) {
        const std::size_t end = rest.find('\n');
        const std::string line(rest.substr(0, end));
        rest = end == std::string_view::npos ? std::string_view() : rest.substr(end + 1);
        if (const std::size_t start = line.find_first_not_of(' '); start != std::string::npos) {
            ARMBAT_LOG_ERROR("Armbat", "%s%s", heading, line.c_str() + start);
        }
    }
}

}  // namespace armbat
