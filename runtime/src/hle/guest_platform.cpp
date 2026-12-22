// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// libandroid calls the container forwards to the platform's own libandroid:
//
// - AConfiguration. A guest configuration is a platform AConfiguration behind
//   a handle. AConfiguration_fromAssetManager fills it from the AssetManager
//   of the running application (ActivityThread.currentApplication().getAssets(),
//   the guest's own resources once a guest runs), whose configuration is the
//   device's: density, orientation, locale, screen size, UI mode, SDK level.
//   The guest's AAssetManager argument is the container's own handle and has
//   no platform object behind it, so it is not used.
// - AChoreographer. getInstance answers the calling thread's platform
//   choreographer. A guest thread that prepared a guest looper (Swappy's
//   choreographer thread) gets a platform looper too, and its guest
//   pollOnce/pollAll waits on it (PumpThreadLooperOnHost), so frames arrive on
//   that thread inside the guest's own loop, as on a device. A thread with no
//   looper of either kind gets null, as on a device. Frame, vsync and
//   refresh-rate callbacks are posted with host trampolines that run the guest
//   function on the thread the platform calls them on. The legacy frame
//   callback takes a 32-bit `long`, so the guest gets the low half of the
//   frame time, exactly what a 32-bit device hands it. A vsync callback's
//   AChoreographerFrameCallbackData is a per-thread token the
//   AChoreographerFrameCallbackData_* calls answer from while it runs. While
//   the panel is faster than the guest's rate, the frames come from the
//   guest's own clock instead (armbat/frame_pacing.h).
// - ANativeWindow_setFrameRate(WithChangeStrategy), setBuffersTransform,
//   set/getBuffersDataSpace and tryAllocateBuffers, straight through.
// - ATrace, straight through.
// - ANativeWindow_lock / unlockAndPost. The window's buffer is host memory the
//   guest cannot address, so a lock hands out a guest copy of it (made from
//   the buffer, which holds the previous frame) and unlockAndPost copies the
//   copy back before posting. One copy per window, kept between frames.

#include <android/asset_manager_jni.h>
#include <android/choreographer.h>
#include <android/configuration.h>
#include <android/hardware_buffer.h>
#include <android/native_window.h>
#include <android/trace.h>
#include <jni.h>

#include <dlfcn.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <tuple>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

#include "armbat/a32_machine.h"
#include "armbat/frame_pacing.h"
#include "armbat/guest_arena.h"
#include "armbat/handles.h"
#include "armbat/hle.h"
#include "armbat/jni_bridge.h"
#include "armbat/log.h"

namespace armbat {
namespace {

constexpr char kTag[] = "Armbat";

// ---- configuration -------------------------------------------------------------

std::mutex g_config_mutex;
std::unordered_map<std::uint32_t, AConfiguration*> g_configs;
std::uint32_t g_next_config = 0x0EC00001u;

AConfiguration* FindConfig(std::uint32_t handle) {
    const std::lock_guard lock(g_config_mutex);
    const auto it = g_configs.find(handle);
    return it != g_configs.end() ? it->second : nullptr;
}

// The application's AssetManager as the platform sees it, or null when this
// thread cannot reach Java. The global reference is kept: the object lives
// as long as the application, and its native configuration follows the
// device (a rotation updates it in place).
AAssetManager* ApplicationAssets() {
    static std::mutex mutex;
    static jobject assets = nullptr;
    const std::lock_guard lock(mutex);
    JniBridge* bridge = CurrentJniBridge();
    JNIEnv* env = bridge != nullptr ? bridge->HostEnvironment() : nullptr;
    if (env == nullptr) {
        return nullptr;
    }
    if (assets == nullptr) {
        jclass thread = env->FindClass("android/app/ActivityThread");
        jmethodID current = thread != nullptr
                                ? env->GetStaticMethodID(thread, "currentApplication",
                                                         "()Landroid/app/Application;")
                                : nullptr;
        jobject application =
            current != nullptr ? env->CallStaticObjectMethod(thread, current) : nullptr;
        jclass context = env->FindClass("android/content/Context");
        jmethodID get_assets =
            context != nullptr ? env->GetMethodID(context, "getAssets",
                                                  "()Landroid/content/res/AssetManager;")
                               : nullptr;
        jobject local = (application != nullptr && get_assets != nullptr)
                            ? env->CallObjectMethod(application, get_assets)
                            : nullptr;
        if (env->ExceptionCheck()) {
            env->ExceptionClear();
            local = nullptr;
        }
        if (local != nullptr) {
            assets = env->NewGlobalRef(local);
        }
        for (jobject reference : {static_cast<jobject>(thread), application,
                                  static_cast<jobject>(context), local}) {
            if (reference != nullptr) {
                env->DeleteLocalRef(reference);
            }
        }
        if (assets == nullptr) {
            ARMBAT_LOG_WARN(kTag, "configuration: the application's AssetManager is unreachable");
            return nullptr;
        }
    }
    return AAssetManager_fromJava(env, assets);
}

void RegisterConfiguration(HleRegistry& registry) {
    registry.Add("AConfiguration_new", [](HleCall& call) {
        AConfiguration* host = AConfiguration_new();
        if (host == nullptr) {
            call.Return(0);
            return;
        }
        const std::lock_guard lock(g_config_mutex);
        const std::uint32_t handle = g_next_config++;
        g_configs[handle] = host;
        call.Return(handle);
    });
    registry.Add("AConfiguration_delete", [](HleCall& call) {
        AConfiguration* host = nullptr;
        {
            const std::lock_guard lock(g_config_mutex);
            const auto it = g_configs.find(call.Arg(0));
            if (it != g_configs.end()) {
                host = it->second;
                g_configs.erase(it);
            }
        }
        if (host != nullptr) {
            AConfiguration_delete(host);
        }
    });
    registry.Add("AConfiguration_fromAssetManager", [](HleCall& call) {
        AConfiguration* config = FindConfig(call.Arg(0));
        AAssetManager* assets = config != nullptr ? ApplicationAssets() : nullptr;
        if (assets != nullptr) {
            AConfiguration_fromAssetManager(config, assets);
        } else if (config != nullptr) {
            ARMBAT_LOG_WARN(kTag, "configuration: 0x%08x left unset (no Java on this thread)",
                            call.Arg(0));
        }
    });
    registry.Add("AConfiguration_copy", [](HleCall& call) {
        AConfiguration* destination = FindConfig(call.Arg(0));
        AConfiguration* source = FindConfig(call.Arg(1));
        if (destination != nullptr && source != nullptr) {
            AConfiguration_copy(destination, source);
        }
    });
    registry.Add("AConfiguration_diff", [](HleCall& call) {
        AConfiguration* first = FindConfig(call.Arg(0));
        AConfiguration* second = FindConfig(call.Arg(1));
        call.Return(first != nullptr && second != nullptr
                        ? static_cast<std::uint32_t>(AConfiguration_diff(first, second))
                        : 0u);
    });
    registry.Add("AConfiguration_match", [](HleCall& call) {
        AConfiguration* base = FindConfig(call.Arg(0));
        AConfiguration* requested = FindConfig(call.Arg(1));
        call.Return(base != nullptr && requested != nullptr
                        ? static_cast<std::uint32_t>(AConfiguration_match(base, requested))
                        : 0u);
    });
    registry.Add("AConfiguration_isBetterThan", [](HleCall& call) {
        AConfiguration* base = FindConfig(call.Arg(0));
        AConfiguration* test = FindConfig(call.Arg(1));
        AConfiguration* requested = FindConfig(call.Arg(2));
        call.Return(base != nullptr && test != nullptr && requested != nullptr
                        ? static_cast<std::uint32_t>(
                              AConfiguration_isBetterThan(base, test, requested))
                        : 0u);
    });
    // Two characters, not terminated, as the platform writes them.
    registry.Add("AConfiguration_getLanguage", [](HleCall& call) {
        char text[2] = {};
        if (AConfiguration* config = FindConfig(call.Arg(0))) {
            AConfiguration_getLanguage(config, text);
        }
        if (call.Arg(1) != 0) {
            call.CopyOut(call.Arg(1), text, sizeof(text));
        }
    });
    registry.Add("AConfiguration_getCountry", [](HleCall& call) {
        char text[2] = {};
        if (AConfiguration* config = FindConfig(call.Arg(0))) {
            AConfiguration_getCountry(config, text);
        }
        if (call.Arg(1) != 0) {
            call.CopyOut(call.Arg(1), text, sizeof(text));
        }
    });
    registry.Add("AConfiguration_setLanguage", [](HleCall& call) {
        AConfiguration* config = FindConfig(call.Arg(0));
        char text[2] = {};
        if (config != nullptr) {
            const bool given = call.Arg(1) != 0 && call.CopyIn(call.Arg(1), text, sizeof(text));
            AConfiguration_setLanguage(config, given ? text : nullptr);
        }
    });
    registry.Add("AConfiguration_setCountry", [](HleCall& call) {
        AConfiguration* config = FindConfig(call.Arg(0));
        char text[2] = {};
        if (config != nullptr) {
            const bool given = call.Arg(1) != 0 && call.CopyIn(call.Arg(1), text, sizeof(text));
            AConfiguration_setCountry(config, given ? text : nullptr);
        }
    });

    struct Field {
        const char* getter;
        const char* setter;
        int32_t (*get)(AConfiguration*);
        void (*set)(AConfiguration*, int32_t);
    };
    static constexpr Field kFields[] = {
        {"AConfiguration_getMcc", "AConfiguration_setMcc", AConfiguration_getMcc,
         AConfiguration_setMcc},
        {"AConfiguration_getMnc", "AConfiguration_setMnc", AConfiguration_getMnc,
         AConfiguration_setMnc},
        {"AConfiguration_getOrientation", "AConfiguration_setOrientation",
         AConfiguration_getOrientation, AConfiguration_setOrientation},
        {"AConfiguration_getTouchscreen", "AConfiguration_setTouchscreen",
         AConfiguration_getTouchscreen, AConfiguration_setTouchscreen},
        {"AConfiguration_getDensity", "AConfiguration_setDensity", AConfiguration_getDensity,
         AConfiguration_setDensity},
        {"AConfiguration_getKeyboard", "AConfiguration_setKeyboard", AConfiguration_getKeyboard,
         AConfiguration_setKeyboard},
        {"AConfiguration_getNavigation", "AConfiguration_setNavigation",
         AConfiguration_getNavigation, AConfiguration_setNavigation},
        {"AConfiguration_getKeysHidden", "AConfiguration_setKeysHidden",
         AConfiguration_getKeysHidden, AConfiguration_setKeysHidden},
        {"AConfiguration_getNavHidden", "AConfiguration_setNavHidden",
         AConfiguration_getNavHidden, AConfiguration_setNavHidden},
        {"AConfiguration_getSdkVersion", "AConfiguration_setSdkVersion",
         AConfiguration_getSdkVersion, AConfiguration_setSdkVersion},
        {"AConfiguration_getScreenSize", "AConfiguration_setScreenSize",
         AConfiguration_getScreenSize, AConfiguration_setScreenSize},
        {"AConfiguration_getScreenLong", "AConfiguration_setScreenLong",
         AConfiguration_getScreenLong, AConfiguration_setScreenLong},
        {"AConfiguration_getUiModeType", "AConfiguration_setUiModeType",
         AConfiguration_getUiModeType, AConfiguration_setUiModeType},
        {"AConfiguration_getUiModeNight", "AConfiguration_setUiModeNight",
         AConfiguration_getUiModeNight, AConfiguration_setUiModeNight},
        {"AConfiguration_getScreenWidthDp", "AConfiguration_setScreenWidthDp",
         AConfiguration_getScreenWidthDp, AConfiguration_setScreenWidthDp},
        {"AConfiguration_getScreenHeightDp", "AConfiguration_setScreenHeightDp",
         AConfiguration_getScreenHeightDp, AConfiguration_setScreenHeightDp},
        {"AConfiguration_getSmallestScreenWidthDp", "AConfiguration_setSmallestScreenWidthDp",
         AConfiguration_getSmallestScreenWidthDp, AConfiguration_setSmallestScreenWidthDp},
        {"AConfiguration_getLayoutDirection", "AConfiguration_setLayoutDirection",
         AConfiguration_getLayoutDirection, AConfiguration_setLayoutDirection},
    };
    for (const Field& field : kFields) {
        const auto get = field.get;
        const auto set = field.set;
        registry.Add(field.getter, [get](HleCall& call) {
            AConfiguration* config = FindConfig(call.Arg(0));
            call.Return(config != nullptr ? static_cast<std::uint32_t>(get(config)) : 0u);
        });
        registry.Add(field.setter, [set](HleCall& call) {
            if (AConfiguration* config = FindConfig(call.Arg(0))) {
                set(config, static_cast<int32_t>(call.Arg(1)));
            }
        });
    }
}

// ---- choreographer -------------------------------------------------------------

struct FrameCallback {
    std::uint32_t callback = 0;
    std::uint32_t data = 0;
};

void WarnNoGuestContext(std::uint32_t callback) {
    if (LogAllowed("choreographer", 8)) {
        ARMBAT_LOG_WARN(kTag, "choreographer: no guest context for callback 0x%08x", callback);
    }
}

// Runs a guest callback on the thread the platform calls it on. Inside a
// pumped guest poll the guest is mid-call on this thread, so the callback runs
// nested on its machine; elsewhere (a Java looper thread) the bridge lends one.
void CallGuestHere(std::uint32_t callback, const std::vector<std::uint32_t>& args) {
    A32Machine* machine = CurrentGuestMachine();
    if (machine != nullptr && machine->Executing()) {
        machine->CallNested(callback, args);
        return;
    }
    JniBridge* bridge = CurrentJniBridge();
    std::uint32_t ignored = 0;
    if (bridge == nullptr || !bridge->CallGuest(callback, args, &ignored)) {
        WarnNoGuestContext(callback);
    }
}

void RunFrameCallback(const FrameCallback& frame, std::int64_t nanos, bool wide) {
    const auto bits = static_cast<std::uint64_t>(nanos);
    CallGuestHere(frame.callback,
                  wide ? std::vector<std::uint32_t>{static_cast<std::uint32_t>(bits),
                                                    static_cast<std::uint32_t>(bits >> 32),
                                                    frame.data}
                       : std::vector<std::uint32_t>{static_cast<std::uint32_t>(bits), frame.data});
}

void HostFrame(long nanos, void* cookie) {
    const std::unique_ptr<FrameCallback> frame(static_cast<FrameCallback*>(cookie));
    RunFrameCallback(*frame, nanos, false);
}

void HostFrame64(std::int64_t nanos, void* cookie) {
    const std::unique_ptr<FrameCallback> frame(static_cast<FrameCallback*>(cookie));
    RunFrameCallback(*frame, nanos, true);
}

// API 33 calls, looked up at run time: the container is built for API 31.
struct VsyncApi {
    using Callback = void (*)(const AChoreographerFrameCallbackData*, void*);
    using Post = int (*)(const AChoreographer*, Callback, void*);
    using Wide = std::int64_t (*)(const AChoreographerFrameCallbackData*);
    using Size = std::size_t (*)(const AChoreographerFrameCallbackData*);
    using WideAt = std::int64_t (*)(const AChoreographerFrameCallbackData*, std::size_t);

    Post post = nullptr;
    Wide frame_time = nullptr;
    Size timelines = nullptr;
    Size preferred = nullptr;
    WideAt vsync_id = nullptr;
    WideAt presentation = nullptr;
    WideAt deadline = nullptr;
};

const VsyncApi& Vsync() {
    static const VsyncApi api = [] {
        VsyncApi table;
        void* library = ::dlopen("libandroid.so", RTLD_NOW | RTLD_LOCAL);
        if (library == nullptr) {
            return table;
        }
        const auto load = [library](auto& slot, const char* name) {
            slot = reinterpret_cast<std::remove_reference_t<decltype(slot)>>(::dlsym(library, name));
        };
        load(table.post, "AChoreographer_postVsyncCallback");
        load(table.frame_time, "AChoreographerFrameCallbackData_getFrameTimeNanos");
        load(table.timelines, "AChoreographerFrameCallbackData_getFrameTimelinesLength");
        load(table.preferred, "AChoreographerFrameCallbackData_getPreferredFrameTimelineIndex");
        load(table.vsync_id, "AChoreographerFrameCallbackData_getFrameTimelineVsyncId");
        load(table.presentation,
             "AChoreographerFrameCallbackData_getFrameTimelineExpectedPresentationTimeNanos");
        load(table.deadline, "AChoreographerFrameCallbackData_getFrameTimelineDeadlineNanos");
        return table;
    }();
    return api;
}

// The frame data a vsync callback receives lives only while the callback runs,
// on the thread that runs it: the guest gets this token for it, and the
// accessors answer from the data of the callback running on their thread.
constexpr std::uint32_t kFrameDataToken = 0x0EF00001u;
thread_local const AChoreographerFrameCallbackData* t_frame_data = nullptr;
// The frame time instead, for a callback on the guest's own clock.
thread_local std::int64_t t_own_frame_time = 0;

void HostVsync(const AChoreographerFrameCallbackData* data, void* cookie) {
    auto* frame = static_cast<FrameCallback*>(cookie);
    const AChoreographerFrameCallbackData* const outer = t_frame_data;
    t_frame_data = data;
    CallGuestHere(frame->callback, {kFrameDataToken, frame->data});
    t_frame_data = outer;
    delete frame;
}

void OwnVsync(const FrameCallback& frame, std::int64_t frame_time) {
    const std::int64_t outer = std::exchange(t_own_frame_time, frame_time);
    CallGuestHere(frame.callback, {kFrameDataToken, frame.data});
    t_own_frame_time = outer;
}

const AChoreographerFrameCallbackData* FrameData(std::uint32_t token) {
    return token == kFrameDataToken ? t_frame_data : nullptr;
}

// The frame time of the callback running on the guest's own clock, 0 outside
// one. Its frame data is one timeline: ready by the next refresh, shown at the
// one after, and no vsync id of the platform's (-1, its "none").
std::int64_t OwnFrameTime(std::uint32_t token) {
    return token == kFrameDataToken ? t_own_frame_time : 0;
}

void ReturnWide(HleCall& call, std::int64_t value) {
    const auto bits = static_cast<std::uint64_t>(value);
    call.ReturnPair(static_cast<std::uint32_t>(bits), static_cast<std::uint32_t>(bits >> 32));
}

// One registration per (choreographer, callback, data), as the platform keeps
// them. The cookie stays allocated after unregistering: the platform may be
// running it on the looper thread at that moment.
struct RefreshRateCallback {
    std::uint32_t callback = 0;
    std::uint32_t data = 0;
};

std::mutex g_refresh_mutex;
std::map<std::tuple<std::uint32_t, std::uint32_t, std::uint32_t>, RefreshRateCallback*>
    g_refresh_callbacks;

void HostRefreshRate(std::int64_t period, void* cookie) {
    const RefreshRateCallback target = *static_cast<const RefreshRateCallback*>(cookie);
    // Swappy counts how many of these its frame takes: 16.7 ms on a 90 Hz panel
    // is two, so 45 frames a second.
    const auto bits = static_cast<std::uint64_t>(pacing::ReportedPeriod(period));
    CallGuestHere(target.callback,
                  {static_cast<std::uint32_t>(bits), static_cast<std::uint32_t>(bits >> 32),
                   target.data});
}

void RegisterChoreographer(HleRegistry& registry) {
    registry.Add("AChoreographer_getInstance", [](HleCall& call) {
        // A guest looper on this thread gets the platform looper the
        // choreographer needs, and its waits pump it from now on.
        const bool pumped = PumpThreadLooperOnHost();
        AChoreographer* host = AChoreographer_getInstance();
        const std::uint32_t handle = host != nullptr ? RegisterHostHandle(host) : 0u;
        if (host != nullptr) {
            pacing::AdoptChoreographer(host);
        }
        if (LogAllowed("choreographer.instance", 16)) {
            ARMBAT_LOG_INFO(kTag, "choreographer: tid %d gets %u (guest looper pumped: %s)",
                            ::gettid(), handle, pumped ? "yes" : "no");
        }
        call.Return(handle);
    });
    // (choreographer, callback, data[, delay]): one post is one call.
    const auto post = [&registry](const char* name, bool wide, bool delayed) {
        registry.Add(name, [wide, delayed](HleCall& call) {
            auto* host = static_cast<AChoreographer*>(LookupHostHandle(call.Arg(0)));
            if (host == nullptr || call.Arg(1) == 0) {
                return;
            }
            const FrameCallback posted{call.Arg(1), call.Arg(2)};
            const std::uint32_t delay = delayed ? call.Arg(3) : 0;  // the 32-bit-time call's is a signed long
            const std::int64_t wait = wide ? std::int64_t{delay} : std::max(static_cast<std::int32_t>(delay), 0);
            if (pacing::PanelOutruns() &&
                pacing::PostTick(host, wait, [posted, wide](std::int64_t frame_time) {
                    RunFrameCallback(posted, frame_time, wide);
                })) {
                return;
            }
            auto* frame = new FrameCallback(posted);
            // The 32-bit-time calls are deprecated from API 29 but still the
            // platform's; the guest chose them.
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
            if (wide && delayed) {
                AChoreographer_postFrameCallbackDelayed64(host, HostFrame64, frame, delay);
            } else if (wide) {
                AChoreographer_postFrameCallback64(host, HostFrame64, frame);
            } else if (delayed) {
                AChoreographer_postFrameCallbackDelayed(host, HostFrame, frame,
                                                        static_cast<std::int32_t>(delay));
            } else {
                AChoreographer_postFrameCallback(host, HostFrame, frame);
            }
#pragma clang diagnostic pop
        });
    };
    post("AChoreographer_postFrameCallback", false, false);
    post("AChoreographer_postFrameCallbackDelayed", false, true);
    post("AChoreographer_postFrameCallback64", true, false);
    post("AChoreographer_postFrameCallbackDelayed64", true, true);

    // (choreographer, callback, data) -> 0, or -1 on a platform without it.
    registry.Add("AChoreographer_postVsyncCallback", [](HleCall& call) {
        auto* host = static_cast<AChoreographer*>(LookupHostHandle(call.Arg(0)));
        if (host == nullptr || call.Arg(1) == 0 || Vsync().post == nullptr) {
            call.Return(static_cast<std::uint32_t>(-1));
            return;
        }
        const FrameCallback posted{call.Arg(1), call.Arg(2)};
        if (pacing::PanelOutruns() &&
            pacing::PostTick(host, 0, [posted](std::int64_t frame_time) { OwnVsync(posted, frame_time); })) {
            call.Return(0);
            return;
        }
        auto* frame = new FrameCallback(posted);
        const int result = Vsync().post(host, HostVsync, frame);
        if (result != 0) {
            delete frame;
        }
        call.Return(static_cast<std::uint32_t>(result));
    });
    registry.Add("AChoreographerFrameCallbackData_getFrameTimeNanos", [](HleCall& call) {
        const auto* data = FrameData(call.Arg(0));
        ReturnWide(call, data != nullptr && Vsync().frame_time != nullptr ? Vsync().frame_time(data)
                                                                          : OwnFrameTime(call.Arg(0)));
    });
    registry.Add("AChoreographerFrameCallbackData_getFrameTimelinesLength", [](HleCall& call) {
        const auto* data = FrameData(call.Arg(0));
        call.Return(data != nullptr && Vsync().timelines != nullptr
                        ? static_cast<std::uint32_t>(Vsync().timelines(data))
                        : OwnFrameTime(call.Arg(0)) != 0 ? 1u : 0u);
    });
    registry.Add("AChoreographerFrameCallbackData_getPreferredFrameTimelineIndex",
                 [](HleCall& call) {
                     const auto* data = FrameData(call.Arg(0));
                     call.Return(data != nullptr && Vsync().preferred != nullptr
                                     ? static_cast<std::uint32_t>(Vsync().preferred(data))
                                     : 0u);
                 });
    // `periods`: how many refreshes after the frame time the guest's own clock
    // puts it; -1 for the vsync id.
    const auto timeline = [&registry](const char* name, VsyncApi::WideAt VsyncApi::*field, int periods) {
        registry.Add(name, [field, periods](HleCall& call) {
            if (const std::int64_t own = OwnFrameTime(call.Arg(0)); own != 0) {
                const bool first = call.Arg(1) == 0;
                ReturnWide(call, periods < 0 ? -1 : first ? own + periods * pacing::GuestPeriod() : 0);
                return;
            }
            const auto* data = FrameData(call.Arg(0));
            const VsyncApi::WideAt read = Vsync().*field;
            // The platform aborts on an index past the timelines; the guest
            // gets 0 for one instead.
            const bool valid = data != nullptr && read != nullptr && Vsync().timelines != nullptr &&
                               call.Arg(1) < Vsync().timelines(data);
            ReturnWide(call, valid ? read(data, call.Arg(1)) : 0);
        });
    };
    timeline("AChoreographerFrameCallbackData_getFrameTimelineVsyncId", &VsyncApi::vsync_id, -1);
    timeline("AChoreographerFrameCallbackData_getFrameTimelineExpectedPresentationTimeNanos",
             &VsyncApi::presentation, 2);
    timeline("AChoreographerFrameCallbackData_getFrameTimelineDeadlineNanos",
             &VsyncApi::deadline, 1);

    // (choreographer, callback, data)
    registry.Add("AChoreographer_registerRefreshRateCallback", [](HleCall& call) {
        auto* host = static_cast<AChoreographer*>(LookupHostHandle(call.Arg(0)));
        if (host == nullptr || call.Arg(1) == 0) {
            return;
        }
        const std::lock_guard lock(g_refresh_mutex);
        RefreshRateCallback*& cookie = g_refresh_callbacks[{call.Arg(0), call.Arg(1), call.Arg(2)}];
        if (cookie != nullptr) {
            return;  // the platform ignores a second registration of the pair
        }
        cookie = new RefreshRateCallback{call.Arg(1), call.Arg(2)};
        AChoreographer_registerRefreshRateCallback(host, HostRefreshRate, cookie);
    });
    registry.Add("AChoreographer_unregisterRefreshRateCallback", [](HleCall& call) {
        auto* host = static_cast<AChoreographer*>(LookupHostHandle(call.Arg(0)));
        if (host == nullptr) {
            return;
        }
        const std::lock_guard lock(g_refresh_mutex);
        const auto it = g_refresh_callbacks.find({call.Arg(0), call.Arg(1), call.Arg(2)});
        if (it == g_refresh_callbacks.end()) {
            return;
        }
        AChoreographer_unregisterRefreshRateCallback(host, HostRefreshRate, it->second);
        g_refresh_callbacks.erase(it);
    });
}

// ---- trace -----------------------------------------------------------------------

void RegisterTrace(HleRegistry& registry) {
    registry.Add("ATrace_isEnabled", [](HleCall& call) {
        call.Return(ATrace_isEnabled() ? 1u : 0u);
    });
    registry.Add("ATrace_beginSection", [](HleCall& call) {
        std::string name;
        if (call.ReadCString(call.Arg(0), name, 1024)) {
            ATrace_beginSection(name.c_str());
        }
    });
    registry.Add("ATrace_endSection", [](HleCall&) { ATrace_endSection(); });
}

// ---- CPU window locking ------------------------------------------------------------

// ANativeWindow_Buffer as a 32-bit guest lays it out.
struct GuestWindowBuffer {
    std::int32_t width;
    std::int32_t height;
    std::int32_t stride;
    std::int32_t format;
    std::uint32_t bits;
    std::uint32_t reserved[6];
};
static_assert(sizeof(GuestWindowBuffer) == 44, "the guest layout is 32-bit");

struct LockedWindow {
    std::uint32_t shadow = 0;
    std::uint32_t capacity = 0;
    std::size_t bytes = 0;  // of the current lock
    void* host_bits = nullptr;
};

std::mutex g_lock_mutex;
std::unordered_map<ANativeWindow*, LockedWindow> g_locked;

std::size_t BytesPerPixel(std::int32_t format) {
    switch (format) {
        case AHARDWAREBUFFER_FORMAT_R8_UNORM:
            return 1;
        case AHARDWAREBUFFER_FORMAT_R5G6B5_UNORM:
        case AHARDWAREBUFFER_FORMAT_R16_UINT:
            return 2;
        case AHARDWAREBUFFER_FORMAT_R8G8B8_UNORM:
            return 3;
        case AHARDWAREBUFFER_FORMAT_R16G16B16A16_FLOAT:
        case AHARDWAREBUFFER_FORMAT_R10G10B10A10_UNORM:
            return 8;
        default:
            return 4;  // RGBA_8888, RGBX_8888, RGBA_1010102, R16G16
    }
}

void RegisterWindowLock(HleRegistry& registry) {
    // (window, ANativeWindow_Buffer* out, ARect* inOutDirtyBounds)
    registry.Add("ANativeWindow_lock", [&registry](HleCall& call) {
        auto* window = static_cast<ANativeWindow*>(LookupHostHandle(call.Arg(0)));
        if (window == nullptr || call.Arg(1) == 0) {
            call.Return(static_cast<std::uint32_t>(-EINVAL));
            return;
        }
        ARect dirty{};
        const bool has_dirty =
            call.Arg(2) != 0 && call.CopyIn(call.Arg(2), &dirty, sizeof(dirty));
        ANativeWindow_Buffer buffer{};
        const std::int32_t status = ANativeWindow_lock(window, &buffer, has_dirty ? &dirty : nullptr);
        if (status != 0) {
            call.Return(static_cast<std::uint32_t>(status));
            return;
        }
        const std::size_t bytes = static_cast<std::size_t>(std::max(buffer.stride, 0)) *
                                  static_cast<std::size_t>(std::max(buffer.height, 0)) *
                                  BytesPerPixel(buffer.format);
        std::uint32_t shadow = 0;
        {
            const std::lock_guard lock(g_lock_mutex);
            LockedWindow& locked = g_locked[window];
            if (locked.shadow == 0 || locked.capacity < bytes) {
                ReleaseGuestAnonymous(locked.shadow, locked.capacity);
                locked.capacity = static_cast<std::uint32_t>(std::max<std::size_t>(bytes, 1));
                locked.shadow = bytes <= UINT32_MAX ? AllocateGuestAnonymous(locked.capacity) : 0;
                if (locked.shadow == 0) {
                    locked.capacity = 0;
                }
            }
            locked.bytes = bytes;
            locked.host_bits = buffer.bits;
            shadow = locked.shadow;
        }
        if (shadow == 0) {
            ANativeWindow_unlockAndPost(window);
            ARMBAT_LOG_WARN(kTag, "window: no guest memory for a %zu-byte lock", bytes);
            call.Return(static_cast<std::uint32_t>(-ENOMEM));
            return;
        }
        std::memcpy(registry.Arena().Ptr(shadow), buffer.bits, bytes);
        GuestWindowBuffer out{};
        out.width = buffer.width;
        out.height = buffer.height;
        out.stride = buffer.stride;
        out.format = buffer.format;
        out.bits = shadow;
        call.CopyOut(call.Arg(1), &out, sizeof(out));
        if (has_dirty) {
            call.CopyOut(call.Arg(2), &dirty, sizeof(dirty));
        }
        call.Return(0);
    });
    registry.Add("ANativeWindow_unlockAndPost", [&registry](HleCall& call) {
        auto* window = static_cast<ANativeWindow*>(LookupHostHandle(call.Arg(0)));
        if (window == nullptr) {
            call.Return(static_cast<std::uint32_t>(-EINVAL));
            return;
        }
        {
            const std::lock_guard lock(g_lock_mutex);
            const auto it = g_locked.find(window);
            if (it != g_locked.end() && it->second.host_bits != nullptr) {
                std::memcpy(it->second.host_bits, registry.Arena().Ptr(it->second.shadow),
                            it->second.bytes);
                it->second.host_bits = nullptr;
            }
        }
        pacing::BeforePresent(window);
        call.Return(static_cast<std::uint32_t>(ANativeWindow_unlockAndPost(window)));
    });
}

// ---- window frame rate and transform -----------------------------------------------

float GuestFloat(std::uint32_t bits) {
    float value = 0.0f;
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}

// libnativewindow's, looked up at run time: the container links libandroid only.
struct WindowRateApi {
    using SetFrameRate = std::int32_t (*)(ANativeWindow*, float, std::int8_t);
    using SetFrameRateStrategy = std::int32_t (*)(ANativeWindow*, float, std::int8_t, std::int8_t);
    using SetTransform = std::int32_t (*)(ANativeWindow*, std::int32_t);
    using SetDataSpace = std::int32_t (*)(ANativeWindow*, std::int32_t);
    using GetDataSpace = std::int32_t (*)(ANativeWindow*);
    using TryAllocate = void (*)(ANativeWindow*);

    SetFrameRate set_frame_rate = nullptr;
    SetFrameRateStrategy set_frame_rate_strategy = nullptr;
    SetTransform set_transform = nullptr;
    SetDataSpace set_data_space = nullptr;
    GetDataSpace get_data_space = nullptr;
    TryAllocate try_allocate = nullptr;
};

const WindowRateApi& WindowRate() {
    static const WindowRateApi api = [] {
        WindowRateApi table;
        void* library = ::dlopen("libnativewindow.so", RTLD_NOW | RTLD_LOCAL);
        if (library == nullptr) {
            return table;
        }
        table.set_frame_rate = reinterpret_cast<WindowRateApi::SetFrameRate>(
            ::dlsym(library, "ANativeWindow_setFrameRate"));
        table.set_frame_rate_strategy = reinterpret_cast<WindowRateApi::SetFrameRateStrategy>(
            ::dlsym(library, "ANativeWindow_setFrameRateWithChangeStrategy"));
        table.set_transform = reinterpret_cast<WindowRateApi::SetTransform>(
            ::dlsym(library, "ANativeWindow_setBuffersTransform"));
        table.set_data_space = reinterpret_cast<WindowRateApi::SetDataSpace>(
            ::dlsym(library, "ANativeWindow_setBuffersDataSpace"));
        table.get_data_space = reinterpret_cast<WindowRateApi::GetDataSpace>(
            ::dlsym(library, "ANativeWindow_getBuffersDataSpace"));
        table.try_allocate = reinterpret_cast<WindowRateApi::TryAllocate>(
            ::dlsym(library, "ANativeWindow_tryAllocateBuffers"));
        return table;
    }();
    return api;
}

void RegisterWindowRate(HleRegistry& registry) {
    // (window, float frameRate, int8_t compatibility): armeabi-v7a passes the
    // float in a core register.
    registry.Add("ANativeWindow_setFrameRate", [](HleCall& call) {
        auto* window = static_cast<ANativeWindow*>(LookupHostHandle(call.Arg(0)));
        const auto set = WindowRate().set_frame_rate;
        call.Return(static_cast<std::uint32_t>(
            window != nullptr && set != nullptr
                ? set(window, GuestFloat(call.Arg(1)), static_cast<std::int8_t>(call.Arg(2)))
                : -EINVAL));
    });
    registry.Add("ANativeWindow_setFrameRateWithChangeStrategy", [](HleCall& call) {
        auto* window = static_cast<ANativeWindow*>(LookupHostHandle(call.Arg(0)));
        const auto set = WindowRate().set_frame_rate_strategy;
        call.Return(static_cast<std::uint32_t>(
            window != nullptr && set != nullptr
                ? set(window, GuestFloat(call.Arg(1)), static_cast<std::int8_t>(call.Arg(2)),
                      static_cast<std::int8_t>(call.Arg(3)))
                : -EINVAL));
    });
    registry.Add("ANativeWindow_setBuffersTransform", [](HleCall& call) {
        auto* window = static_cast<ANativeWindow*>(LookupHostHandle(call.Arg(0)));
        const auto set = WindowRate().set_transform;
        call.Return(static_cast<std::uint32_t>(
            window != nullptr && set != nullptr
                ? set(window, static_cast<std::int32_t>(call.Arg(1)))
                : -EINVAL));
    });
    registry.Add("ANativeWindow_setBuffersDataSpace", [](HleCall& call) {
        auto* window = static_cast<ANativeWindow*>(LookupHostHandle(call.Arg(0)));
        const auto set = WindowRate().set_data_space;
        call.Return(static_cast<std::uint32_t>(
            window != nullptr && set != nullptr
                ? set(window, static_cast<std::int32_t>(call.Arg(1)))
                : -EINVAL));
    });
    // A window the container does not know answers -EINVAL, as the platform
    // does for a null window.
    registry.Add("ANativeWindow_getBuffersDataSpace", [](HleCall& call) {
        auto* window = static_cast<ANativeWindow*>(LookupHostHandle(call.Arg(0)));
        const auto get = WindowRate().get_data_space;
        call.Return(static_cast<std::uint32_t>(
            window != nullptr && get != nullptr ? get(window) : -EINVAL));
    });
    registry.Add("ANativeWindow_tryAllocateBuffers", [](HleCall& call) {
        auto* window = static_cast<ANativeWindow*>(LookupHostHandle(call.Arg(0)));
        const auto allocate = WindowRate().try_allocate;
        if (window != nullptr && allocate != nullptr) {
            allocate(window);
        }
    });
}

}  // namespace

void RegisterPlatformFunctions(HleRegistry& registry) {
    RegisterConfiguration(registry);
    RegisterChoreographer(registry);
    RegisterTrace(registry);
    RegisterWindowLock(registry);
    RegisterWindowRate(registry);
}

}  // namespace armbat
