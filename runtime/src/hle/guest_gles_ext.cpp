// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// The GLES and EGL entry points tools/gen_gles_thunks.py generates from the
// Khronos registries (gl.xml, egl.xml): the ES 1.1 calls the hand-written layer
// has no handler for, the GL and EGL extension commands of the vendors Android
// drivers ship, the EGL 1.5 calls, and the extension commands that are an ES
// core call under another name (registered as a second name of that handler).
// The generator's header comment says what each forwarder assumes and what is
// left out; this file holds the helpers its code calls and the extension tables.
//
// The guest is armeabi-v7a softfp: floats arrive as bits in core registers and a
// 64-bit value in an even register pair or an 8-aligned stack slot; the arena is
// ordinary host memory, so a guest pointer the driver reads or writes in place
// only needs the arena check. EGL objects cross through the handle table.

#include "gles_ext.h"

#include <dlfcn.h>

#include <algorithm>
#include <bit>
#include <cstdint>
#include <cstring>
#include <functional>
#include <mutex>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "armbat/handles.h"
#include "armbat/hle.h"
#include "armbat/log.h"

namespace armbat {
namespace {

constexpr std::int32_t kEglNone = 0x3038;
constexpr std::size_t kMaxAttribPairs = 256;

struct ExtensionCommands {
    const char* name;
    std::uint16_t first;
    std::uint16_t count;
};

// Registers a generated handler only where the hand-written layer has none.
struct AddIfMissing {
    HleRegistry& registry;
    void operator()(const char* name, HleFunction function) const {
        if (registry.Resolve(name) == 0) {
            registry.Add(name, std::move(function));
        }
    }
};

void* Library(const char* name) {
    return dlopen(name, RTLD_NOW | RTLD_LOCAL);
}

void* HostEglProc(const char* name) {
    using GetProcAddress = void* (*)(const char*);
    static void* const egl = Library("libEGL.so");
    static const auto get_proc =
        egl != nullptr ? reinterpret_cast<GetProcAddress>(dlsym(egl, "eglGetProcAddress")) : nullptr;
    return get_proc != nullptr ? get_proc(name) : nullptr;
}

// The host entry point. library 1: an ES 1.1 call, from libGLESv1_CM first;
// 0: a GL extension, from the driver through eglGetProcAddress first; 2: EGL.
void* GlesEglProc(const char* name, int library) {
    static void* const gles1 = Library("libGLESv1_CM.so");
    static void* const gles2 = Library("libGLESv2.so");
    static void* const egl = Library("libEGL.so");
    void* found = nullptr;
    switch (library) {
    case 1:
        found = gles1 != nullptr ? dlsym(gles1, name) : nullptr;
        break;
    case 2:
        found = egl != nullptr ? dlsym(egl, name) : nullptr;
        break;
    default:
        break;
    }
    if (found == nullptr) {
        found = HostEglProc(name);
    }
    if (found == nullptr && library == 0) {
        found = gles2 != nullptr ? dlsym(gles2, name) : nullptr;
        if (found == nullptr && gles1 != nullptr) {
            found = dlsym(gles1, name);
        }
    }
    return found;
}

// Said once per name: a guest that calls an extension the host driver lacks
// gets nothing done, as on a device without it.
void Missing(HleCall&, const char* name) {
    static std::mutex mutex;
    static std::set<std::string> seen;
    const std::lock_guard lock(mutex);
    if (seen.size() < 200 && seen.insert(name).second) {
        ARMBAT_LOG_WARN("Armbat", "gles: %s is not in the host driver; call dropped", name);
    }
}

void Unmapped(HleCall& call, const char* name) {
    static std::mutex mutex;
    static std::set<std::string> seen;
    const std::lock_guard lock(mutex);
    if (seen.size() < 200 && seen.insert(name).second) {
        ARMBAT_LOG_WARN("Armbat", "gles: %s skipped: unmapped guest pointer (args %08x %08x %08x %08x)",
                        name, call.Arg(0), call.Arg(1), call.Arg(2), call.Arg(3));
    }
}

// A guest pointer the driver reads or writes in place. Null stays null.
bool GuestPointer(HleCall& call, std::uint32_t address, void** out) {
    if (address == 0) {
        *out = nullptr;
        return true;
    }
    *out = call.Mapped(address, 1);
    return *out != nullptr;
}

float FloatBits(std::uint32_t bits) {
    return std::bit_cast<float>(bits);
}

// For a generated call that returns a float; none of the current registry's do.
[[maybe_unused]] std::uint32_t FloatToBits(float value) {
    return std::bit_cast<std::uint32_t>(value);
}

double DoubleBits(std::uint64_t bits) {
    return std::bit_cast<double>(bits);
}

// A 64-bit argument starting at AAPCS word `slot` (the generator aligns it).
std::uint64_t Pair(HleCall& call, std::size_t slot) {
    return static_cast<std::uint64_t>(call.Arg(slot)) |
           (static_cast<std::uint64_t>(call.Arg(slot + 1)) << 32);
}

void ReturnPair64(HleCall& call, std::uint64_t value) {
    call.ReturnPair(static_cast<std::uint32_t>(value), static_cast<std::uint32_t>(value >> 32));
}

#include "gles_thunks.inc"

const ExtensionCommands* FindExtension(ExtensionApi api, std::string_view name) {
    const ExtensionCommands* begin = nullptr;
    const ExtensionCommands* end = nullptr;
    switch (api) {
    case ExtensionApi::kGles1:
        begin = std::begin(kGles1ExtensionCommands);
        end = std::end(kGles1ExtensionCommands);
        break;
    case ExtensionApi::kGles2:
        begin = std::begin(kGles2ExtensionCommands);
        end = std::end(kGles2ExtensionCommands);
        break;
    case ExtensionApi::kEgl:
        begin = std::begin(kEglExtensionCommands);
        end = std::end(kEglExtensionCommands);
        break;
    }
    const auto found = std::lower_bound(
        begin, end, name,
        [](const ExtensionCommands& entry, std::string_view key) { return entry.name < key; });
    return found != end && found->name == name ? found : nullptr;
}

}  // namespace

bool ExtensionServed(const HleRegistry& registry, ExtensionApi api, std::string_view name,
                     bool* known) {
    const ExtensionCommands* entry = FindExtension(api, name);
    if (known != nullptr) {
        *known = entry != nullptr;
    }
    if (entry == nullptr) {
        return false;
    }
    for (std::uint16_t i = 0; i < entry->count; ++i) {
        if (registry.Resolve(kExtensionCommandList[entry->first + i]) == 0) {
            return false;
        }
    }
    return true;
}

bool IsExtensionCommand(std::string_view name) {
    const auto found = std::lower_bound(
        std::begin(kGlesEglExtensionNames), std::end(kGlesEglExtensionNames), name,
        [](const char* entry, std::string_view key) { return std::string_view(entry) < key; });
    return found != std::end(kGlesEglExtensionNames) && *found == name;
}

void RegisterGeneratedGlesFunctions(HleRegistry& registry) {
    const AddIfMissing add{registry};
    // An alias shares the core call's handler, marshalling and state included.
    for (const auto& alias : kGlAliases) {
        if (registry.Resolve(alias[0]) == 0 && registry.Resolve(alias[1]) != 0) {
            registry.AddAlias(alias[0], alias[1]);
        }
    }
    RegisterGeneratedGl(add);
}

void RegisterGeneratedEglFunctions(HleRegistry& registry) {
    RegisterGeneratedEgl(AddIfMissing{registry});
}

std::vector<std::string> GlesEglReachableNames() {
    return {std::begin(kGlesEglReachable), std::end(kGlesEglReachable)};
}

bool WidenAttribs(HleCall& call, std::uint32_t address, std::vector<std::intptr_t>* out) {
    out->clear();
    if (address == 0) {
        return true;
    }
    for (std::size_t pair = 0; pair < kMaxAttribPairs; ++pair) {
        std::int32_t key = 0;
        if (!call.CopyIn(address + static_cast<std::uint32_t>(pair * 8), &key, 4)) {
            return false;
        }
        out->push_back(key);
        if (key == kEglNone) {
            return true;
        }
        std::int32_t value = 0;
        if (!call.CopyIn(address + static_cast<std::uint32_t>(pair * 8 + 4), &value, 4)) {
            return false;
        }
        out->push_back(value);
    }
    return false;
}

bool ReadAttribInts(HleCall& call, std::uint32_t address, std::vector<std::int32_t>* out) {
    out->clear();
    if (address == 0) {
        out->push_back(kEglNone);
        return true;
    }
    for (std::size_t pair = 0; pair < kMaxAttribPairs; ++pair) {
        std::int32_t key = 0;
        if (!call.CopyIn(address + static_cast<std::uint32_t>(pair * 8), &key, 4)) {
            return false;
        }
        out->push_back(key);
        if (key == kEglNone) {
            return true;
        }
        std::int32_t value = 0;
        if (!call.CopyIn(address + static_cast<std::uint32_t>(pair * 8 + 4), &value, 4)) {
            return false;
        }
        out->push_back(value);
    }
    out->push_back(kEglNone);
    return true;
}

}  // namespace armbat
