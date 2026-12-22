// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// The CPU window lock and the choreographer (guest_platform.cpp) over a
// platform the test makes up: the guest draws into the window's own pixels and
// nothing beside them, and every callback runs once with the platform's time.
#if !__has_include(<android/choreographer.h>) || !__has_include(<android/looper.h>)
#include <cstdio>
int main() {
    std::puts("SKIP media_window: no NDK headers");
    return 0;
}
#else
#include "media_ndk.h"

#include <android/choreographer.h>
#include <android/native_window.h>
#include <dlfcn.h>

#include <algorithm>
#include <cstdio>
#include <map>
#include <vector>

#include "armbat/guest_memory.h"
#include "media_guest.h"
#include "media_jni.h"
#include "media_platform.h"
#include "property.h"

namespace armbat {
bool MediaPumpThreadLooperOnHost() { return false; }
}  // namespace armbat

#define JniBridge FakeJniBridge
#define CurrentJniBridge FakeCurrentJniBridge
#define dlopen FakeDlopen
#define dlsym FakeDlsym
#define RegisterPlatformFunctions MediaRegisterPlatformFunctions
#define PumpThreadLooperOnHost MediaPumpThreadLooperOnHost
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunknown-pragmas"
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
#include "guest_platform.cpp"
#pragma GCC diagnostic pop
#undef JniBridge
#undef CurrentJniBridge
#undef dlopen
#undef dlsym
#undef RegisterPlatformFunctions
#undef PumpThreadLooperOnHost

// Configurations and traces are the platform's own; no test here calls them.
#pragma weak AAssetManager_fromJava
#pragma weak AConfiguration_copy
#pragma weak AConfiguration_delete
#pragma weak AConfiguration_diff
#pragma weak AConfiguration_fromAssetManager
#pragma weak AConfiguration_getCountry
#pragma weak AConfiguration_getDensity
#pragma weak AConfiguration_getKeyboard
#pragma weak AConfiguration_getKeysHidden
#pragma weak AConfiguration_getLanguage
#pragma weak AConfiguration_getLayoutDirection
#pragma weak AConfiguration_getMcc
#pragma weak AConfiguration_getMnc
#pragma weak AConfiguration_getNavHidden
#pragma weak AConfiguration_getNavigation
#pragma weak AConfiguration_getOrientation
#pragma weak AConfiguration_getScreenHeightDp
#pragma weak AConfiguration_getScreenLong
#pragma weak AConfiguration_getScreenSize
#pragma weak AConfiguration_getScreenWidthDp
#pragma weak AConfiguration_getSdkVersion
#pragma weak AConfiguration_getSmallestScreenWidthDp
#pragma weak AConfiguration_getTouchscreen
#pragma weak AConfiguration_getUiModeNight
#pragma weak AConfiguration_getUiModeType
#pragma weak AConfiguration_isBetterThan
#pragma weak AConfiguration_match
#pragma weak AConfiguration_new
#pragma weak AConfiguration_setCountry
#pragma weak AConfiguration_setDensity
#pragma weak AConfiguration_setKeyboard
#pragma weak AConfiguration_setKeysHidden
#pragma weak AConfiguration_setLanguage
#pragma weak AConfiguration_setLayoutDirection
#pragma weak AConfiguration_setMcc
#pragma weak AConfiguration_setMnc
#pragma weak AConfiguration_setNavHidden
#pragma weak AConfiguration_setNavigation
#pragma weak AConfiguration_setOrientation
#pragma weak AConfiguration_setScreenHeightDp
#pragma weak AConfiguration_setScreenLong
#pragma weak AConfiguration_setScreenSize
#pragma weak AConfiguration_setScreenWidthDp
#pragma weak AConfiguration_setSdkVersion
#pragma weak AConfiguration_setSmallestScreenWidthDp
#pragma weak AConfiguration_setTouchscreen
#pragma weak AConfiguration_setUiModeNight
#pragma weak AConfiguration_setUiModeType
#pragma weak ATrace_beginSection
#pragma weak ATrace_endSection
#pragma weak ATrace_isEnabled

using prop::Random;

namespace {

constexpr std::uint32_t kOut = media::Guest::kCells;

media::Guest* g_guest = nullptr;

std::uint32_t Call(const char* name, const std::vector<std::uint32_t>& args) { return g_guest->Call(name, args); }

// ---- windows -------------------------------------------------------------------------

constexpr std::size_t kBeside = 4096;

struct Window {
    std::int32_t width = 1, height = 1, stride = 1, format = 1;
    std::string memory;  // the pixels, then memory of someone else
    bool locked = false;
    std::int32_t fails = 0;
    ARect dirty{};
    bool dirty_given = false;
    int posts = 0;
};
Window g_windows[2];

struct Format {
    std::int32_t format;
    std::uint32_t bytes;
};

}  // namespace

extern "C" {
std::int32_t ANativeWindow_lock(ANativeWindow* handle, ANativeWindow_Buffer* out, ARect* dirty) {
    Window& window = *reinterpret_cast<Window*>(handle);
    if (window.fails != 0) return window.fails;
    if (window.locked) return -38;
    window.locked = true;
    window.dirty_given = dirty != nullptr;
    if (dirty != nullptr) {
        window.dirty = *dirty;
        *dirty = {0, 0, window.width, window.height};  // the platform may ask for more
    }
    out->width = window.width;
    out->height = window.height;
    out->stride = window.stride;
    out->format = window.format;
    out->bits = window.memory.data();
    return 0;
}
std::int32_t ANativeWindow_unlockAndPost(ANativeWindow* handle) {
    Window& window = *reinterpret_cast<Window*>(handle);
    if (!window.locked) return -38;
    window.locked = false;
    ++window.posts;
    return 0;
}
}

namespace {

// Frames of windows that change their size and format: the guest sees the last
// frame, what it draws is what is posted, and memory beside the pixels, which
// others write meanwhile, is not touched.
std::string LockProperty(Random& random, const std::vector<Format>& formats) {
    for (Window& window : g_windows) window = Window{};
    std::string expected[2];
    const std::uint32_t count = 1 + random.Below(15);
    for (std::uint32_t step = 0; step < count; ++step) {
        const std::uint32_t which = random.Below(2);
        Window& window = g_windows[which];
        const std::uint32_t handle = armbat::RegisterHostHandle(&window);
        if (step < 2 || random.Chance(30) || window.memory.empty()) {
            const Format& format = random.Pick(formats);
            window.width = 1 + static_cast<std::int32_t>(random.Below(60));
            window.height = 1 + static_cast<std::int32_t>(random.Below(40));
            window.stride = window.width + static_cast<std::int32_t>(random.Below(8));
            window.format = format.format;
            expected[which].clear();
            for (std::size_t i = static_cast<std::size_t>(window.stride) * static_cast<std::size_t>(window.height) * format.bytes; i-- > 0;) {
                expected[which].push_back(static_cast<char>(random.Next()));
            }
            window.memory = expected[which] + std::string(kBeside * 8, 'b');
        }
        std::string& pixels = expected[which];
        const std::string text = std::to_string(window.stride) + " x " + std::to_string(window.height) + " pixels of format " + std::to_string(window.format);
        window.fails = random.Chance(10) ? -22 : 0;
        const bool with_dirty = random.Chance(50);
        const std::int32_t dirty[4] = {1, 2, static_cast<std::int32_t>(random.Below(60)), static_cast<std::int32_t>(random.Below(40))};
        g_guest->Put(kOut + 64, dirty);
        const auto status = static_cast<std::int32_t>(Call("ANativeWindow_lock", {handle, kOut, with_dirty ? kOut + 64 : 0}));
        if (status != window.fails) return "a lock answered " + std::to_string(status) + ", the platform " + std::to_string(window.fails);
        if (status != 0) continue;
        const std::int32_t shape[4] = {window.width, window.height, window.stride, window.format};
        if (std::memcmp(g_guest->Arena().Ptr(kOut), shape, sizeof(shape)) != 0) return "the locked buffer has another shape than " + text;
        if (window.dirty_given != with_dirty || (with_dirty && std::memcmp(&window.dirty, dirty, sizeof(dirty)) != 0)) return "the platform got another dirty rectangle";
        if (with_dirty && (g_guest->Get<std::int32_t>(kOut + 72) != window.width || g_guest->Get<std::int32_t>(kOut + 76) != window.height)) return "the guest did not get the larger dirty rectangle";
        const auto bits = g_guest->Get<std::uint32_t>(kOut + 16);
        if (bits == 0 || std::memcmp(g_guest->Arena().Ptr(bits), pixels.data(), pixels.size()) != 0) return "the locked pixels are not the last frame, " + text;
        for (int i = 0; i < 6; ++i) {
            const std::uint32_t at = random.Chance(20) ? static_cast<std::uint32_t>(pixels.size()) - 1 : random.Below(static_cast<std::uint32_t>(pixels.size()));
            pixels[at] = static_cast<char>(random.Next());
            g_guest->Put(bits + at, pixels[at]);
        }
        std::fill(window.memory.begin() + static_cast<std::ptrdiff_t>(pixels.size()), window.memory.end(), 'c');
        const int posts = window.posts;
        if (Call("ANativeWindow_unlockAndPost", {handle}) != 0 || window.posts != posts + 1) return "a frame was not posted once";
        if (window.memory.compare(0, pixels.size(), pixels) != 0) return "the posted frame is not what the guest drew, " + text;
        if (window.memory.find_first_not_of('c', pixels.size()) != std::string::npos) return "the post wrote past the pixels, " + text;
    }
    return "";
}

// ---- choreographer --------------------------------------------------------------------

struct Post {
    AChoreographer_frameCallback narrow = nullptr;
    AChoreographer_frameCallback64 wide = nullptr;
    void* cookie = nullptr;
    std::int64_t delay = 0;
};
std::vector<Post> g_posts;
std::vector<std::pair<AChoreographer_refreshRateCallback, void*>> g_rates;
int g_choreographer;

}  // namespace

extern "C" {
AChoreographer* AChoreographer_getInstance() { return reinterpret_cast<AChoreographer*>(&g_choreographer); }
void AChoreographer_postFrameCallback(AChoreographer*, AChoreographer_frameCallback callback, void* data) { g_posts.push_back({callback, nullptr, data, 0}); }
void AChoreographer_postFrameCallbackDelayed(AChoreographer*, AChoreographer_frameCallback callback, void* data, long delay) { g_posts.push_back({callback, nullptr, data, delay}); }
void AChoreographer_postFrameCallback64(AChoreographer*, AChoreographer_frameCallback64 callback, void* data) { g_posts.push_back({nullptr, callback, data, 0}); }
void AChoreographer_postFrameCallbackDelayed64(AChoreographer*, AChoreographer_frameCallback64 callback, void* data, std::uint32_t delay) { g_posts.push_back({nullptr, callback, data, delay}); }
void AChoreographer_registerRefreshRateCallback(AChoreographer*, AChoreographer_refreshRateCallback callback, void* data) { g_rates.emplace_back(callback, data); }
void AChoreographer_unregisterRefreshRateCallback(AChoreographer*, AChoreographer_refreshRateCallback callback, void* data) { std::erase(g_rates, std::pair{callback, data}); }
}

namespace {

// Posts of all four kinds and refresh-rate callbacks, then frames: every guest
// function runs once a post, with the time in as many bits as it has and its
// own data.
std::string ChoreographerProperty(Random& random, bool negative) {
    using Run = std::pair<std::uint32_t, std::vector<std::uint32_t>>;
    std::vector<Run> ran;
    armbat::FakeJniBridge bridge;
    bridge.call = [&ran](std::uint32_t callback, const std::vector<std::uint32_t>& args) {
        ran.emplace_back(callback, args);
        return 0u;
    };
    armbat::FakeBridge() = &bridge;
    g_posts.clear();
    std::string broke;
    const std::uint32_t handle = Call("AChoreographer_getInstance", {});
    struct Wanted {
        std::uint32_t callback, data;
        bool wide;
        std::int64_t delay;
    };
    std::vector<Wanted> wanted;
    std::vector<std::pair<std::uint32_t, std::uint32_t>> rates;
    const std::uint32_t count = 1 + random.Below(40);
    for (std::uint32_t step = 0; step < count && broke.empty(); ++step) {
        const std::uint32_t callback = 0x00710001 + 16 * random.Below(3);
        const std::uint32_t data = random.Chance(50) ? random.Below(3) : static_cast<std::uint32_t>(random.Next());
        const std::int64_t time = static_cast<std::int64_t>(random.Next() >> (1 + random.Below(40)));
        const auto low = static_cast<std::uint32_t>(time);
        const auto high = static_cast<std::uint32_t>(time >> 32);
        switch (random.Below(5)) {
            case 0:
            case 1: {
                const bool wide = random.Chance(50);
                const bool delayed = random.Chance(50);
                // delay is a signed long of 32 bits, or an unsigned word.
                const std::int32_t delay = !delayed ? 0 : negative && !wide && random.Chance(30) ? -1 - static_cast<std::int32_t>(random.Below(100)) : static_cast<std::int32_t>(random.Below(5000));
                Call((std::string("AChoreographer_postFrameCallback") + (delayed ? "Delayed" : "") + (wide ? "64" : "")).c_str(), {handle, callback, data, delayed ? static_cast<std::uint32_t>(delay) : 0xFFFFFFFFu});
                wanted.push_back({callback, data, wide, delay});
                break;
            }
            case 2: {
                const auto pair = std::pair{callback, data};
                const bool there = std::find(rates.begin(), rates.end(), pair) != rates.end();
                const bool add = random.Chance(60);
                Call(add ? "AChoreographer_registerRefreshRateCallback" : "AChoreographer_unregisterRefreshRateCallback", {handle, callback, data});
                if (add && !there) rates.push_back(pair);
                if (!add) std::erase(rates, pair);
                break;
            }
            case 3: {
                ran.clear();
                for (const auto& [function, cookie] : std::vector(g_rates)) function(time, cookie);
                std::vector<Run> expected;
                for (const auto& [function, own] : rates) expected.push_back({function, {low, high, own}});
                if (ran != expected) broke = std::to_string(rates.size()) + " refresh-rate callbacks are registered, " + std::to_string(ran.size()) + " or others ran";
                break;
            }
            default: {
                ran.clear();
                if (g_posts.size() != wanted.size()) {
                    broke = "posts were lost";
                    break;
                }
                for (std::size_t i = 0; i < wanted.size(); ++i) {
                    if (g_posts[i].delay != wanted[i].delay) broke = "a delay of " + std::to_string(wanted[i].delay) + " ms reached the platform as " + std::to_string(g_posts[i].delay);
                }
                for (const Post& post : g_posts) post.wide != nullptr ? post.wide(time, post.cookie) : post.narrow(static_cast<long>(time), post.cookie);
                std::vector<Run> expected;
                for (const Wanted& want : wanted) expected.push_back({want.callback, want.wide ? std::vector{low, high, want.data} : std::vector{low, want.data}});
                if (broke.empty() && ran != expected) broke = "a frame callback did not run once with its time and data";
                g_posts.clear();
                wanted.clear();
                break;
            }
        }
    }
    for (const Post& post : g_posts) post.wide != nullptr ? post.wide(0, post.cookie) : post.narrow(0, post.cookie);
    for (const auto& [callback, data] : rates) Call("AChoreographer_unregisterRefreshRateCallback", {handle, callback, data});
    if (broke.empty() && !g_rates.empty()) broke = "a refresh-rate callback stayed registered";
    g_rates.clear();
    armbat::FakeBridge() = nullptr;
    return broke;
}

}  // namespace

int main() {
    media::Guest guest;
    g_guest = &guest;
    armbat::GuestMemory memory(guest.Arena(), 0x04000000, 0x09000000, 0x03000000, 0x03100000);
    armbat::SetGuestMemory(&memory);
    armbat::MediaRegisterPlatformFunctions(guest.Registry());
    if (!guest.Ready()) {
        std::puts("FAIL media_window: no guest");
        return 1;
    }
    // hardware_buffer.h: RGBA_8888, RGBX_8888, RGB_888, RGB_565, RGBA_FP16,
    // RGBA_1010102; then R8, R16, RG1616 and RGBA_10101010.
    const std::vector<Format> common = {{1, 4}, {2, 4}, {3, 3}, {4, 2}, {0x16, 8}, {0x2b, 4}};
    const std::vector<Format> rare = {{0x38, 1}, {0x39, 2}, {0x3a, 4}, {0x3b, 8}};
    prop::Check("window: a locked window shows and takes its own pixels", 400, [&](Random& random) { return LockProperty(random, common); });
    prop::Check("choreographer: every callback runs once a post", 1000, [](Random& random) { return ChoreographerProperty(random, false); });
    prop::Check("window: a lock of a one, two or eight byte format keeps to its pixels", 400, [&](Random& random) { return LockProperty(random, rare); });
    prop::Check("choreographer: a delay below zero is one", 1000, [](Random& random) { return ChoreographerProperty(random, true); });
    armbat::SetGuestMemory(nullptr);
    return prop::Finish();
}
#endif
