// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// The GLES/EGL entry points generated from the Khronos registries
// (tools/gen_gles_thunks.py -> guest_gles_ext.cpp) and the extension tables the
// GLES and EGL layers filter the guest's extension lists with.
#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace armbat {

class HleCall;
class HleRegistry;

// Which registry API an extension list belongs to.
enum class ExtensionApi { kGles1, kGles2, kEgl };

// True when `name` is an extension the registry knows for `api` and every
// command it adds for that API resolves in the HLE table. `known` (optional)
// says whether the registry knows the name at all.
bool ExtensionServed(const HleRegistry& registry, ExtensionApi api, std::string_view name,
                     bool* known = nullptr);

// True for a GL or EGL command name that only an extension adds (not core in any
// ES or EGL version).
bool IsExtensionCommand(std::string_view name);

// The generated GL extension and ES 1.1 calls and the extension aliases of ES core
// calls. Each registers only when no hand-written handler has the name, so call
// it after the hand-written GLES layer.
void RegisterGeneratedGlesFunctions(HleRegistry& registry);

// The generated EGL 1.5 and EGL extension calls; after the hand-written EGL layer.
void RegisterGeneratedEglFunctions(HleRegistry& registry);

// Every GLES/EGL name a guest can reach that the container serves: the selftest
// resolves each.
std::vector<std::string> GlesEglReachableNames();

// An EGLAttrib list (4-byte guest words, EGL_NONE-terminated, keys at even
// indices) widened to host intptr_t, terminator included. A null list stays
// empty. False when the guest list is unmapped or has no terminator within
// 256 pairs.
bool WidenAttribs(HleCall& call, std::uint32_t address, std::vector<std::intptr_t>* out);

// Integer state the GLES layer answers itself for every glGet* form
// (guest_gles.cpp): GL_MAJOR/MINOR_VERSION as glGetString promises, and
// GL_NUM_EXTENSIONS as the filtered list counts. False for any other pname.
bool GlesOverrideValue(const HleRegistry& registry, unsigned int pname, std::int64_t* value);

// Where the game's .obb files lie. Set before the guest starts: an Unreal
// Engine 3 game is offered the texture formats its data file holds (ue3_data.h).
void SetGameDataFolder(const std::string& folder);

// An EGLint attribute list copied pair by pair up to EGL_NONE (at most 256
// pairs), terminator included; a null list becomes {EGL_NONE}. False when a word
// is unmapped.
bool ReadAttribInts(HleCall& call, std::uint32_t address, std::vector<std::int32_t>* out);

}  // namespace armbat
