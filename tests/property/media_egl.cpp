// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// EGL (guest_android.cpp) over a driver the test makes up: a guest that calls
// through the runtime gets the driver's answers, its error included, and never
// an output the driver did not give.
#if !__has_include(<android/looper.h>)
#include <cstdio>
int main() {
    std::puts("SKIP media_egl: no NDK headers");
    return 0;
}
#else
#include "media_android.h"

#include <algorithm>
#include <cstdio>
#include <set>
#include <vector>

#include "property.h"

using prop::Random;

namespace {

constexpr std::uint32_t kOut = media::Guest::kCells;
constexpr std::uint32_t kName = media::Guest::kCells + 0x1000;
constexpr std::uint32_t kList = media::Guest::kCells + 0x2000;
constexpr std::uint32_t kEnd = media::Guest::kCells + media::Guest::kCellBytes;  // nothing is mapped from here on
constexpr std::uint32_t kPoison = 0xBADBAD00u;
constexpr std::int32_t kNone = 0x3038;
constexpr std::int32_t kSuccess = 0x3000;

media::Guest* g_guest = nullptr;

// The driver: objects are addresses above 4 GiB, as on a phone.
struct Driver {
    std::int32_t error = kSuccess;
    int error_reads = 0;
    std::uint32_t configs = 0;
    bool fail = false;               // the next call fails, with an error
    std::uint64_t next = 0x7100000000ull;
    std::set<std::uint64_t> live;    // contexts and surfaces
    std::vector<std::int32_t> attribs;
    std::uint64_t current[3] = {};   // draw, read, context
    std::string extensions;
    std::set<std::string> commands;  // extension functions it has
};
Driver g_driver;
constexpr std::uint64_t kDisplay = 0x7200000010ull;
constexpr std::uint64_t kConfigs = 0x7300000000ull;
constexpr std::uint64_t kWindow = 0x7400000040ull;

std::uint64_t Id(void* pointer) { return reinterpret_cast<std::uint64_t>(pointer); }
void* Object(std::uint64_t id) { return reinterpret_cast<void*>(id); }

int Fail(std::int32_t error) {
    g_driver.error = error;
    return 0;
}
// EGL_NOT_INITIALIZED, _BAD_ALLOC, _BAD_SURFACE and _CONTEXT_LOST.
bool Failed() {
    static const std::int32_t errors[] = {0x3001, 0x3003, 0x300D, 0x300E};
    if (!g_driver.fail) return false;
    Fail(errors[g_driver.next % 4]);
    return true;
}
bool BadConfig(void* config) { return Id(config) < kConfigs || Id(config) >= kConfigs + g_driver.configs * 16; }
std::int32_t ValueOf(std::uint64_t object, int attribute) { return static_cast<std::int32_t>(object * 31 + static_cast<std::uint64_t>(attribute)); }
void KeepAttribs(const int* list) {
    g_driver.attribs.clear();
    for (std::size_t i = 0; list != nullptr; i += 2) {
        g_driver.attribs.push_back(list[i]);
        if (list[i] == kNone) break;
        g_driver.attribs.push_back(list[i + 1]);
    }
}
void* Create() {
    g_driver.next += 0x40;
    g_driver.live.insert(g_driver.next);
    return Object(g_driver.next);
}
int Configs(void** out, int size, int* count) {
    const int total = static_cast<int>(g_driver.configs);
    if (out == nullptr) {
        *count = total;
        return 1;
    }
    *count = std::min(size, total);
    for (int i = 0; i < *count; ++i) out[i] = Object(kConfigs + static_cast<std::uint64_t>(i) * 16);
    return 1;
}
int Attribute(void* display, void* object, int attribute, int* out) {
    if (Id(display) != kDisplay) return Fail(0x3008);
    if (Failed()) return 0;
    *out = ValueOf(Id(object), attribute);
    return 1;
}
int DestroyObject(void*, void* object) {
    if (Failed()) return 0;
    return g_driver.live.erase(Id(object)) != 0 ? 1 : Fail(0x300D);
}

void ProvideDriver() {
    media::Provide("eglGetError", +[] {
        ++g_driver.error_reads;
        return std::exchange(g_driver.error, kSuccess);
    });
    media::Provide("eglGetDisplay", +[](void* native) { return native == nullptr ? Object(kDisplay) : nullptr; });
    media::Provide("eglInitialize", +[](void* display, int* major, int* minor) {
        if (Id(display) != kDisplay) return Fail(0x3008);
        if (Failed()) return 0;
        *major = 1;
        *minor = 5;
        return 1;
    });
    media::Provide("eglChooseConfig", +[](void* display, const int* attribs, void** out, int size, int* count) {
        if (Id(display) != kDisplay) return Fail(0x3008);
        if (Failed()) return 0;
        KeepAttribs(attribs);
        return Configs(out, size, count);
    });
    media::Provide("eglGetConfigs", +[](void* display, void** out, int size, int* count) {
        if (Id(display) != kDisplay) return Fail(0x3008);
        return Failed() ? 0 : Configs(out, size, count);
    });
    media::Provide("eglGetConfigAttrib", +[](void* display, void* config, int attribute, int* out) {
        return BadConfig(config) ? Fail(0x3005) : Attribute(display, config, attribute, out);
    });
    media::Provide("eglQuerySurface", Attribute);
    media::Provide("eglQueryContext", Attribute);
    media::Provide("eglCreateContext", +[](void* display, void* config, void*, const int* attribs) -> void* {
        KeepAttribs(attribs);
        std::int32_t major = 1;
        std::int32_t minor = 0;
        for (std::size_t i = 0; i + 1 < g_driver.attribs.size(); i += 2) {
            if (g_driver.attribs[i] == 0x3098) major = g_driver.attribs[i + 1];
            if (g_driver.attribs[i] == 0x30FB) minor = g_driver.attribs[i + 1];
        }
        const bool version = major == 1 ? minor <= 1 : major == 2 ? minor == 0 : major == 3 && minor <= 2;
        if (Id(display) != kDisplay || BadConfig(config) || !version) {
            Fail(version ? 0x3005 : 0x3009);
            return nullptr;
        }
        return Failed() ? nullptr : Create();
    });
    media::Provide("eglCreateWindowSurface", +[](void* display, void* config, void* window, const int* attribs) -> void* {
        KeepAttribs(attribs);
        if (Id(display) != kDisplay || BadConfig(config) || Id(window) != kWindow) {
            Fail(0x300B);
            return nullptr;
        }
        return Failed() ? nullptr : Create();
    });
    media::Provide("eglMakeCurrent", +[](void* display, void* draw, void* read, void* context) {
        if (Id(display) != kDisplay) return Fail(0x3008);
        if (Failed()) return 0;
        g_driver.current[0] = Id(draw);
        g_driver.current[1] = Id(read);
        g_driver.current[2] = Id(context);
        return 1;
    });
    media::Provide("eglSwapBuffers", +[](void*, void* surface) {
        if (Failed()) return 0;
        return g_driver.live.contains(Id(surface)) ? 1 : Fail(0x300D);
    });
    media::Provide("eglDestroySurface", DestroyObject);
    media::Provide("eglDestroyContext", DestroyObject);
    media::Provide("eglGetCurrentContext", +[] { return Object(g_driver.current[2]); });
    media::Provide("eglGetCurrentSurface", +[](int which) { return Object(g_driver.current[which == 0x3059 ? 0 : 1]); });
    media::Provide("eglQueryString", +[](void*, int name) -> const char* {
        switch (name) {
            case 0x3053: return "a vendor";
            case 0x3054: return "1.5 a version";
            case 0x3055: return g_driver.extensions.c_str();
            default: Fail(0x300C); return nullptr;
        }
    });
    media::Provide("eglGetProcAddress", +[](const char* name) -> void* { return g_driver.commands.contains(name) ? &g_driver : nullptr; });
}

std::uint32_t Call(const char* name, const std::vector<std::uint32_t>& args) { return g_guest->Call(name, args); }

// An attribute list in guest memory, sometimes the last thing before memory
// that is not there.
std::uint32_t PutList(Random& random, const std::vector<std::int32_t>& list) {
    if (list.empty()) return 0;
    const auto bytes = static_cast<std::uint32_t>(list.size() * 4);
    const std::uint32_t address = random.Chance(40) ? kEnd - bytes : kList;
    std::memcpy(g_guest->Arena().Ptr(address), list.data(), bytes);
    return address;
}

std::string Text(const std::vector<std::int32_t>& list) {
    std::string text;
    for (const std::int32_t value : list) text += " " + std::to_string(value);
    return "[" + text + " ]";
}

// Calls in any order, with failures at any of them: each answer, output and
// error is the driver's.
std::string EglProperty(Random& random, std::uint32_t most_configs) {
    g_driver = {};
    g_driver.configs = 1 + random.Below(random.Chance(30) ? most_configs : 12);
    const std::uint32_t display = Call("eglGetDisplay", {0});
    if (armbat::LookupHostHandle(display) != Object(kDisplay)) return "eglGetDisplay is not the driver's display";
    if (Call("eglGetDisplay", {5}) != 0) return "a display that is not there has a handle";
    const std::uint32_t window = armbat::RegisterHostHandle(Object(kWindow));
    std::vector<std::uint32_t> configs;
    std::vector<std::uint32_t> objects;
    const auto pick = [&](const std::vector<std::uint32_t>& from) { return from.empty() || random.Chance(5) ? 0u : from[random.Below(static_cast<std::uint32_t>(from.size()))]; };
    const auto outputs_kept = [](std::uint32_t first, std::uint32_t count) {
        for (std::uint32_t i = first; i < count; ++i) {
            if (g_guest->Get<std::uint32_t>(kOut + i * 4) != kPoison) return false;
        }
        return true;
    };
    const std::uint32_t count = 5 + random.Below(40);
    for (std::uint32_t step = 0; step < count; ++step) {
        for (std::uint32_t i = 0; i < 220; ++i) g_guest->Put(kOut + i * 4, kPoison);
        g_driver.fail = random.Chance(20);
        g_driver.error_reads = 0;
        const std::int32_t error = g_driver.error;
        std::string name;
        std::string broke;
        switch (random.Below(10)) {
            case 0: {
                name = "eglInitialize";
                const bool ok = Call("eglInitialize", {display, kOut, kOut + 4}) != 0;
                if (ok == g_driver.fail) broke = "a wrong answer";
                if (ok ? g_guest->Get<std::int32_t>(kOut) != 1 || g_guest->Get<std::int32_t>(kOut + 4) != 5 : !outputs_kept(0, 2)) broke = "wrong versions";
                break;
            }
            case 1:
            case 2: {
                const bool choose = random.Chance(70);
                name = choose ? "eglChooseConfig" : "eglGetConfigs";
                const std::uint32_t size = random.Below(random.Chance(20) ? 210 : 12);
                const bool array = size != 0 && random.Chance(80);
                std::vector<std::int32_t> list;
                if (random.Chance(90)) {
                    for (std::uint32_t i = random.Below(6); i-- > 0;) {
                        list.push_back(0x3020 + static_cast<std::int32_t>(random.Below(20)));
                        list.push_back(static_cast<std::int32_t>(random.Below(0x3100)));
                    }
                    list.push_back(kNone);
                }
                const std::uint32_t into = array ? kOut + 4 : 0;
                const bool ok = choose ? Call("eglChooseConfig", {display, PutList(random, list), into, size, kOut}) != 0 : Call("eglGetConfigs", {display, into, size, kOut}) != 0;
                name += "(size " + std::to_string(size) + ", " + std::to_string(g_driver.configs) + " fit)";
                if (ok == g_driver.fail) broke = "a wrong answer";
                if (!ok) {
                    if (!outputs_kept(0, 220)) broke = "an output of a call that failed";
                    break;
                }
                if (choose && g_driver.attribs != list) broke = "the driver got attributes " + Text(g_driver.attribs) + ", the guest's are " + Text(list);
                // eglChooseConfig: num_config is the number written, or with no
                // array the number there is.
                const std::uint32_t expected = array ? std::min(size, g_driver.configs) : g_driver.configs;
                if (g_guest->Get<std::uint32_t>(kOut) != expected) broke = "num_config " + std::to_string(g_guest->Get<std::uint32_t>(kOut)) + ", expected " + std::to_string(expected);
                if (!outputs_kept(array ? 1 + expected : 1, 220)) broke = "more configs written than counted";
                for (std::uint32_t i = 0; array && i < expected; ++i) {
                    const auto handle = g_guest->Get<std::uint32_t>(kOut + 4 + i * 4);
                    if (Id(armbat::LookupHostHandle(handle)) != kConfigs + i * 16) broke = "config " + std::to_string(i) + " is another one";
                    configs.push_back(handle);
                }
                break;
            }
            case 3: {
                name = "eglGetConfigAttrib";
                const std::uint32_t config = pick(configs);
                const std::uint32_t attribute = 0x3020 + random.Below(32);
                const bool ok = Call("eglGetConfigAttrib", {display, config, attribute, kOut}) != 0;
                if (ok != (config != 0 && !g_driver.fail)) broke = "a wrong answer";
                if (ok ? g_guest->Get<std::int32_t>(kOut) != ValueOf(Id(armbat::LookupHostHandle(config)), static_cast<int>(attribute)) : !outputs_kept(0, 1)) broke = "a wrong value";
                break;
            }
            case 4: {
                // The version attributes come in any place of the list, and their
                // numbers may stand there as values.
                std::vector<std::pair<std::int32_t, std::int32_t>> pairs;
                const std::int32_t major = random.Chance(10) ? 4 : 1 + static_cast<std::int32_t>(random.Below(3));
                const std::int32_t minor = static_cast<std::int32_t>(random.Below(3));
                const bool says_minor = random.Chance(60);
                pairs.emplace_back(0x3098, major);
                if (says_minor) pairs.emplace_back(0x30FB, minor);
                if (random.Chance(30)) pairs.emplace_back(0x3100, random.Chance(50) ? 0x3098 : 3);
                for (std::size_t i = pairs.size(); i > 1; --i) std::swap(pairs[i - 1], pairs[random.Below(static_cast<std::uint32_t>(i))]);
                std::vector<std::int32_t> list;
                for (const auto& [key, value] : pairs) {
                    list.push_back(key);
                    list.push_back(value);
                }
                list.push_back(kNone);
                name = "eglCreateContext " + Text(list);
                const std::uint32_t config = pick(configs);
                const std::uint32_t context = Call("eglCreateContext", {display, config, pick(objects), PutList(random, list)});
                // The guest is told ES 3.0 everywhere, so 3.1 and 3.2 are refused
                // as by a driver without them.
                const std::int32_t asked = says_minor ? minor : 0;
                const bool version = major == 1 ? asked <= 1 : major < 4 && asked == 0;
                if ((context != 0) != (version && config != 0 && !g_driver.fail)) broke = context != 0 ? "a context the guest must not get" : "refused";
                if (context == 0 && g_driver.error == kSuccess) broke = "refused without an error";
                if (version && g_driver.attribs != list) broke = "the driver got " + Text(g_driver.attribs);
                if (context != 0) objects.push_back(context);
                break;
            }
            case 5: {
                name = "eglCreateWindowSurface";
                std::vector<std::int32_t> list;
                if (random.Chance(50)) list = {0x3086, 0x3084, kNone};
                const std::uint32_t config = pick(configs);
                const std::uint32_t surface = Call("eglCreateWindowSurface", {display, config, window, PutList(random, list)});
                if ((surface != 0) != (config != 0 && !g_driver.fail)) broke = "a wrong answer";
                if (g_driver.attribs != list) broke = "the driver got attributes " + Text(g_driver.attribs) + ", the guest's are " + Text(list);
                if (surface != 0) objects.push_back(surface);
                break;
            }
            case 6: {
                name = "eglMakeCurrent";
                const std::uint32_t draw = pick(objects), read = pick(objects), context = pick(objects);
                if ((Call("eglMakeCurrent", {display, draw, read, context}) != 0) == g_driver.fail) broke = "a wrong answer";
                if (!g_driver.fail && (Call("eglGetCurrentSurface", {0x3059}) != draw || Call("eglGetCurrentSurface", {0x305A}) != read || Call("eglGetCurrentContext", {}) != context)) {
                    broke = "what is current is not what was made current";
                }
                break;
            }
            case 7: {
                name = "eglSwapBuffers";
                const std::uint32_t surface = pick(objects);
                const bool expected = !g_driver.fail && g_driver.live.contains(Id(armbat::LookupHostHandle(surface)));
                if ((Call("eglSwapBuffers", {display, surface}) != 0) != expected) broke = "a wrong answer";
                break;
            }
            case 8: {
                const bool surface = random.Chance(50);
                name = surface ? "eglQuerySurface" : "eglQueryContext";
                const std::uint32_t object = pick(objects);
                const bool ok = Call(name.c_str(), {display, object, 0x3057, kOut}) != 0;
                if (ok == g_driver.fail) broke = "a wrong answer";
                if (ok ? g_guest->Get<std::int32_t>(kOut) != ValueOf(Id(armbat::LookupHostHandle(object)), 0x3057) : !outputs_kept(0, 1)) broke = "a wrong value";
                break;
            }
            default: {
                name = "eglDestroySurface";
                const std::uint32_t object = pick(objects);
                const bool expected = !g_driver.fail && g_driver.live.contains(Id(armbat::LookupHostHandle(object)));
                if ((Call(random.Chance(50) ? "eglDestroySurface" : "eglDestroyContext", {display, object}) != 0) != expected) broke = "a wrong answer";
                break;
            }
        }
        // The error is the guest's to read: a runtime that asks for it leaves
        // EGL_SUCCESS behind, and an engine then keeps a dead surface.
        if (broke.empty() && g_driver.error_reads != 0) broke = "the runtime read the guest's error";
        if (broke.empty() && !g_driver.fail && g_driver.error == kSuccess && error != kSuccess) broke = "an old error is gone";
        if (broke.empty() && random.Chance(40)) {
            const std::int32_t expected = g_driver.error;
            if (static_cast<std::int32_t>(Call("eglGetError", {})) != expected) broke = "eglGetError is not the driver's error";
        }
        if (!broke.empty()) return name + (g_driver.fail ? " (the driver fails it)" : "") + ": " + broke;
    }
    return "";
}

// egl.xml: extensions and the functions each adds.
struct Extension {
    const char* name;
    std::vector<const char*> commands;
};
const std::vector<Extension>& Extensions() {
    static const std::vector<Extension> list = {
        {"EGL_ANDROID_get_frame_timestamps",
         {"eglGetNextFrameIdANDROID", "eglGetCompositorTimingANDROID", "eglGetCompositorTimingSupportedANDROID", "eglGetFrameTimestampsANDROID", "eglGetFrameTimestampSupportedANDROID"}},
        {"EGL_ANDROID_presentation_time", {"eglPresentationTimeANDROID"}},
        {"EGL_ANDROID_native_fence_sync", {"eglDupNativeFenceFDANDROID"}},
        {"EGL_ANDROID_blob_cache", {"eglSetBlobCacheFuncsANDROID"}},
        {"EGL_KHR_fence_sync", {"eglCreateSyncKHR", "eglDestroySyncKHR", "eglClientWaitSyncKHR", "eglGetSyncAttribKHR"}},
        {"EGL_KHR_wait_sync", {"eglWaitSyncKHR"}},
        {"EGL_KHR_image_base", {"eglCreateImageKHR", "eglDestroyImageKHR"}},
        {"EGL_KHR_partial_update", {"eglSetDamageRegionKHR"}},
        {"EGL_KHR_swap_buffers_with_damage", {"eglSwapBuffersWithDamageKHR"}},
        {"EGL_KHR_stream", {"eglCreateStreamKHR", "eglDestroyStreamKHR", "eglStreamAttribKHR", "eglQueryStreamKHR", "eglQueryStreamu64KHR"}},
        {"EGL_NV_system_time", {"eglGetSystemTimeNV", "eglGetSystemTimeFrequencyNV"}},
        {"EGL_NV_sync", {"eglClientWaitSyncNV", "eglCreateFenceSyncNV", "eglDestroySyncNV", "eglFenceNV", "eglGetSyncAttribNV", "eglSignalSyncNV"}},
        {"EGL_NV_post_sub_buffer", {"eglPostSubBufferNV"}},
        {"EGL_MESA_image_dma_buf_export", {"eglExportDMABUFImageMESA", "eglExportDMABUFImageQueryMESA"}},
        {"EGL_KHR_lock_surface", {"eglLockSurfaceKHR", "eglUnlockSurfaceKHR"}},
        {"EGL_KHR_gl_colorspace", {}},
        {"EGL_KHR_surfaceless_context", {}},
        {"EGL_KHR_create_context", {}},
        {"EGL_IMG_context_priority", {}},
        {"EGL_EXT_pixel_format_float", {}},
        {"EGL_XYZ_not_in_the_registry", {}},
    };
    return list;
}

std::uint32_t Proc(const std::string& name) {
    g_guest->PutText(kName, name);
    return Call("eglGetProcAddress", {kName});
}

// The guest is offered no extension whose functions it cannot get, keeps every
// one that adds none, and gets no function the driver lacks.
std::string ExtensionProperty(Random& random) {
    g_driver = {};
    std::set<std::string> has;
    for (std::uint32_t i = random.Below(14); i-- > 0;) {
        const Extension& extension = random.Pick(Extensions());
        if (!has.insert(extension.name).second) continue;
        g_driver.extensions += (g_driver.extensions.empty() ? "" : random.Chance(10) ? "  " : " ") + std::string(extension.name);
        g_driver.commands.insert(extension.commands.begin(), extension.commands.end());
    }
    if (random.Chance(30)) g_driver.extensions += " ";
    static std::uint32_t last_cell = 0;
    static std::string last_text;
    const std::uint32_t cell = Call("eglQueryString", {Call("eglGetDisplay", {0}), 0x3055});
    const std::string offered = g_guest->Text(cell);
    if (last_cell != 0 && last_cell != cell && g_guest->Text(last_cell) != last_text) return "a string the guest still holds changed";
    last_cell = cell;
    last_text = offered;
    std::set<std::string> names;
    for (std::size_t at = 0; at < offered.size();) {
        const std::size_t end = std::min(offered.find(' ', at), offered.size());
        if (end > at && !names.insert(offered.substr(at, end - at)).second) return "an extension twice";
        at = end + 1;
    }
    for (const std::string& name : names) {
        if (!has.contains(name)) return "'" + name + "' is not the driver's";
    }
    if (names.contains("EGL_KHR_lock_surface")) return "EGL_KHR_lock_surface is offered: it hands out a host pointer";
    for (const Extension& extension : Extensions()) {
        const bool in_list = names.contains(extension.name);
        if (extension.commands.empty() && in_list != has.contains(extension.name)) return std::string(extension.name) + " adds no function and was dropped";
        for (const char* command : extension.commands) {
            const bool there = Proc(command) != 0;
            if (in_list && !there) return std::string(extension.name) + " is offered and " + command + " is null";
            if (there && !has.contains(extension.name)) return std::string(command) + " has an address and the driver has no such function";
        }
    }
    return "";
}

// An engine calls a gl function without a check: a name nobody knows is a
// function that raises an error, not address 0. Other names stay null.
std::string UnknownProcProperty(Random& random) {
    g_driver = {};
    std::string name;
    for (std::uint32_t i = 1 + random.Below(20); i-- > 0;) name += static_cast<char>((random.Chance(30) ? 'A' : 'a') + random.Below(26));
    const char* const starts[] = {"gl", "egl", "", "vk"};
    const std::string start = starts[random.Below(4)];
    if (start == "gl") {
        return Proc("glQq" + name) == g_guest->Address(armbat::kUnresolvedGlName) ? "" : "glQq" + name + " has no error function";
    }
    return Proc(start + "Qq" + name) == 0 ? "" : start + "Qq" + name + " has an address";
}

}  // namespace

int main() {
    ProvideDriver();
    media::Guest guest;
    g_guest = &guest;
    guest.Callback(armbat::kUnresolvedGlName, [](armbat::HleCall&) {});
    armbat::MediaRegisterAndroidFunctions(guest.Registry());
    if (!guest.Ready()) {
        std::puts("FAIL media_egl: no guest");
        return 1;
    }
    prop::Check("egl: answers, outputs and errors are the driver's", 1500, [](Random& random) { return EglProperty(random, 64); });
    prop::Check("egl: an extension that is offered can be called", 400, ExtensionProperty);
    prop::Check("egl: an unknown gl name is an error function", 1000, UnknownProcProperty);
    prop::Check("egl: every config is counted, past 64 too", 500, [](Random& random) { return EglProperty(random, 200); });
    return prop::Finish();
}
#endif
