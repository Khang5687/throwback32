// Throwback32 file, GPL-3.0-or-later; see LICENSE.
// Puts the per-game Java fixes (../fixes/java) into a module game's process.
//
// The container app rewrites a guest's own calls before it runs them. Here the game is an installed app that
// ART runs as it is, so a fix goes in through a seam the platform has: java.net.URL's table of protocol
// handlers, and the Application's activity callbacks. Not URL.setURLStreamHandlerFactory: it may be called only
// once in a process, and the game's own call (OkHttp's, say) would then throw "factory already defined".
//
// The dex is loaded from memory (InMemoryDexClassLoader), so nothing is written to the game's folders, and
// nothing of it is in the zygote or in an app that needs none of it.
#include "java_fixes.h"

#include <android/log.h>

#include <algorithm>
#include <chrono>
#include <iterator>
#include <string_view>
#include <thread>

#include "armbat/platform_windows.h"

namespace tb32 {
namespace {

#define FIX_LOG(...) __android_log_print(ANDROID_LOG_INFO, "tb32nb", __VA_ARGS__)
#define FIX_WARN(...) __android_log_print(ANDROID_LOG_WARN, "tb32nb", __VA_ARGS__)

struct Fixes {
    std::string_view package;  // ending in '.': every package that starts with it
    bool http;                 // ModuleFixes.http: follows a redirect from http to https
    bool web_view;             // ModuleFixes.webView: what WebView pages had in their era
    bool telephony;            // ModuleFixes.telephony: the network type without READ_PHONE_STATE
    bool unblocked;            // ModuleFixes.unblocked: no network is named while Android keeps it from the app
};

// Listed games only, http too: an app may show or follow such a redirect itself, a live app may look for foreign
// code in its process, and one that needs no fix would load our dex at each start for nothing.
constexpr Fixes kFixes[] = {
    // http: Asphalt 8's 1.4 GB of data. telephony: UtilsNetworkStateReceiver asks for the network type.
    {"com.gameloft.", true, false, true, false},
    {"it.greenaddress.cordova", false, true, false, false},  // its pages need applicationCache
    // Its InMobi ads ask for the kind of the network that is named, and stop the game when there is none after all.
    {"com.fingersoft.hillclimb", false, false, false, true},
};

const Fixes* FixesFor(std::string_view package) {
    for (const Fixes& fixes : kFixes) {
        const bool family = fixes.package.back() == '.';
        if (family ? package.substr(0, fixes.package.size()) == fixes.package : package == fixes.package) {
            return &fixes;
        }
    }
    return nullptr;
}

// True, and the exception is logged and cleared, when the last JNI call threw.
bool Threw(JNIEnv* env, const char* step) {
    if (!env->ExceptionCheck()) {
        return false;
    }
    env->ExceptionDescribe();
    env->ExceptionClear();
    FIX_WARN("java fixes: %s failed; the game runs without", step);
    return true;
}

// The class `name` (dev.armbat) out of the dex, under a class loader of its own. Its parent is the boot class
// loader, so the game's classes and ours never see each other. Null when a step failed.
jclass LoadFixes(JNIEnv* env, const void* dex, std::size_t dex_size, const char* name) {
    static constexpr char kStep[] = "loading the dex";
    jclass class_class = env->FindClass("java/lang/Class");
    jclass loader_class = env->FindClass("dalvik/system/InMemoryDexClassLoader");
    if (Threw(env, kStep)) {
        return nullptr;
    }
    const jmethodID get_loader = env->GetMethodID(class_class, "getClassLoader", "()Ljava/lang/ClassLoader;");
    const jmethodID create =
        env->GetMethodID(loader_class, "<init>", "(Ljava/nio/ByteBuffer;Ljava/lang/ClassLoader;)V");
    if (Threw(env, kStep)) {
        return nullptr;
    }
    const jmethodID load = env->GetMethodID(loader_class, "loadClass", "(Ljava/lang/String;)Ljava/lang/Class;");
    // The runtime copies the buffer when it opens the dex.
    jobject buffer = env->NewDirectByteBuffer(const_cast<void*>(dex), static_cast<jlong>(dex_size));
    jobject boot = env->CallObjectMethod(class_class, get_loader);
    if (Threw(env, kStep)) {
        return nullptr;
    }
    jobject loader = env->NewObject(loader_class, create, buffer, boot);
    if (Threw(env, kStep)) {
        return nullptr;
    }
    jobject fixes = env->CallObjectMethod(loader, load, env->NewStringUTF(name));
    return Threw(env, kStep) ? nullptr : static_cast<jclass>(fixes);
}

void InstallHttp(JNIEnv* env, jclass fixes) {
    static constexpr char kHandlerToHandler[] = "(Ljava/net/URLStreamHandler;)Ljava/net/URLStreamHandler;";
    jclass url = env->FindClass("java/net/URL");
    jclass table_class = env->FindClass("java/util/Hashtable");
    const jmethodID get = env->GetStaticMethodID(url, "getURLStreamHandler",
                                                 "(Ljava/lang/String;)Ljava/net/URLStreamHandler;");
    if (Threw(env, "URL.getURLStreamHandler")) {
        return;
    }
    const jfieldID handlers = env->GetStaticFieldID(url, "handlers", "Ljava/util/Hashtable;");
    if (Threw(env, "URL.handlers")) {
        return;
    }
    const jmethodID wrap = env->GetStaticMethodID(fixes, "http", kHandlerToHandler);
    if (Threw(env, "ModuleFixes.http")) {
        return;
    }
    const jmethodID put =
        env->GetMethodID(table_class, "put", "(Ljava/lang/Object;Ljava/lang/Object;)Ljava/lang/Object;");
    jstring http = env->NewStringUTF("http");
    jobject platform = env->CallStaticObjectMethod(url, get, http);
    if (Threw(env, "the platform's http handler")) {
        return;
    }
    jobject ours = env->CallStaticObjectMethod(fixes, wrap, platform);
    if (Threw(env, "our http handler")) {
        return;
    }
    env->CallObjectMethod(env->GetStaticObjectField(url, handlers), put, http, ours);
    if (!Threw(env, "the handler table")) {
        FIX_LOG("java fixes: http handler installed");
    }
}

// ActivityThread.currentApplication, which the fixes that follow the app's activities start from; else null.
jobject CurrentApplication(JNIEnv* env) {
    jclass activity_thread = env->FindClass("android/app/ActivityThread");
    if (Threw(env, "ActivityThread")) {
        return nullptr;
    }
    const jmethodID current =
        env->GetStaticMethodID(activity_thread, "currentApplication", "()Landroid/app/Application;");
    if (Threw(env, "ActivityThread.currentApplication")) {
        return nullptr;
    }
    return env->ToReflectedMethod(activity_thread, current, JNI_TRUE);
}

// TelephonyManager keeps the phone service in a static field and asks the system for it only while that is null.
void InstallTelephony(JNIEnv* env, jclass fixes) {
    static constexpr char kField[] = "Lcom/android/internal/telephony/ITelephony;";
    jclass manager = env->FindClass("android/telephony/TelephonyManager");
    if (Threw(env, "TelephonyManager")) {
        return;
    }
    const jfieldID kept = env->GetStaticFieldID(manager, "sITelephony", kField);
    if (Threw(env, "TelephonyManager.sITelephony")) {
        return;
    }
    jclass type = env->FindClass("com/android/internal/telephony/ITelephony");
    jclass stub = env->FindClass("com/android/internal/telephony/ITelephony$Stub");
    jclass services = env->FindClass("android/os/ServiceManager");
    if (Threw(env, "ITelephony")) {
        return;
    }
    const jmethodID get = env->GetStaticMethodID(services, "getService", "(Ljava/lang/String;)Landroid/os/IBinder;");
    if (Threw(env, "ServiceManager.getService")) {
        return;
    }
    const jmethodID as_interface = env->GetStaticMethodID(
        stub, "asInterface", "(Landroid/os/IBinder;)Lcom/android/internal/telephony/ITelephony;");
    if (Threw(env, "ITelephony.Stub.asInterface")) {
        return;
    }
    const jmethodID wrap =
        env->GetStaticMethodID(fixes, "telephony", "(Ljava/lang/Object;Ljava/lang/Class;)Ljava/lang/Object;");
    if (Threw(env, "ModuleFixes.telephony")) {
        return;
    }
    jobject binder = env->CallStaticObjectMethod(services, get, env->NewStringUTF("phone"));
    if (Threw(env, "the phone service") || binder == nullptr) {
        return;  // a tablet without one: TelephonyManager then answers "unknown" itself
    }
    jobject phone = env->CallStaticObjectMethod(stub, as_interface, binder);
    if (Threw(env, "the phone service's interface")) {
        return;
    }
    jobject quiet = env->CallStaticObjectMethod(fixes, wrap, phone, type);
    if (Threw(env, "our phone service")) {
        return;
    }
    env->SetStaticObjectField(manager, kept, quiet);
    FIX_LOG("java fixes: the phone service answers without READ_PHONE_STATE");
}

// Every ConnectivityManager finds the connectivity service in ServiceManager's cache, before it asks the system for it.
// `entry` is the ModuleFixes method that wraps it: "offline" for a game that plays offline, or "unblocked".
void InstallConnectivity(JNIEnv* env, jclass fixes, const char* entry, const char* done) {
    static constexpr char kService[] = "android/net/IConnectivityManager";
    jclass services = env->FindClass("android/os/ServiceManager");
    jclass binder_type = env->FindClass("android/os/IBinder");
    jclass type = env->FindClass(kService);
    jclass stub = env->FindClass("android/net/IConnectivityManager$Stub");
    jclass map = env->FindClass("java/util/Map");
    if (Threw(env, kService)) {
        return;
    }
    const jfieldID cache = env->GetStaticFieldID(services, "sCache", "Ljava/util/Map;");
    if (Threw(env, "ServiceManager.sCache")) {
        return;
    }
    const jmethodID get = env->GetStaticMethodID(services, "getService", "(Ljava/lang/String;)Landroid/os/IBinder;");
    if (Threw(env, "ServiceManager.getService")) {
        return;
    }
    const jmethodID as_interface = env->GetStaticMethodID(
        stub, "asInterface", "(Landroid/os/IBinder;)Landroid/net/IConnectivityManager;");
    if (Threw(env, "IConnectivityManager.Stub.asInterface")) {
        return;
    }
    const jmethodID put =
        env->GetMethodID(map, "put", "(Ljava/lang/Object;Ljava/lang/Object;)Ljava/lang/Object;");
    const jmethodID wrap = env->GetStaticMethodID(
        fixes, entry,
        "(Ljava/lang/Object;Ljava/lang/Class;Ljava/lang/Object;Ljava/lang/Class;)Ljava/lang/Object;");
    if (Threw(env, "ModuleFixes' connectivity service")) {
        return;
    }
    jstring name = env->NewStringUTF("connectivity");
    jobject binder = env->CallStaticObjectMethod(services, get, name);
    if (Threw(env, "the connectivity service") || binder == nullptr) {
        return;
    }
    jobject service = env->CallStaticObjectMethod(stub, as_interface, binder);
    if (Threw(env, "the connectivity service's interface")) {
        return;
    }
    jobject quiet = env->CallStaticObjectMethod(fixes, wrap, binder, binder_type, service, type);
    if (Threw(env, "our connectivity service")) {
        return;
    }
    env->CallObjectMethod(env->GetStaticObjectField(services, cache), put, name, quiet);
    if (!Threw(env, "the service cache")) {
        FIX_LOG("java fixes: %s", done);
    }
}

// The 60 fps switch: ModuleFixes.fpsLimit sets it in the game's file before the game reads that.
void InstallFpsLimit(JNIEnv* env, jclass fixes, const std::string& files_dir, int fps) {
    const jmethodID set = env->GetStaticMethodID(fixes, "fpsLimit", "(Ljava/lang/String;I)V");
    if (Threw(env, "ModuleFixes.fpsLimit")) {
        return;
    }
    env->CallStaticVoidMethod(fixes, set, env->NewStringUTF(files_dir.c_str()), static_cast<jint>(fps));
    Threw(env, "the fps limit");
}

void InstallWebView(JNIEnv* env, jclass fixes) {
    jobject current = CurrentApplication(env);
    if (current == nullptr) {
        return;
    }
    const jmethodID watch = env->GetStaticMethodID(fixes, "webView", "(Ljava/lang/reflect/Method;)V");
    if (Threw(env, "ModuleFixes.webView")) {
        return;
    }
    env->CallStaticVoidMethod(fixes, watch, current);
    if (!Threw(env, "the WebView fix")) {
        FIX_LOG("java fixes: WebViews watched");
    }
}

// ThreadWindows.java gets the platform's list of windows.
void InstallThreadWindows(JNIEnv* env, jclass fixes) {
    armbat::PlatformWindows windows{};
    if (const char* missing = armbat::FindPlatformWindows(env, windows); missing != nullptr) {
        Threw(env, missing);
        return;
    }
    const jmethodID install =
        env->GetStaticMethodID(fixes, "threadWindows", "(" ARMBAT_PLATFORM_WINDOWS_TYPES ")V");
    if (Threw(env, "ModuleFixes.threadWindows")) {
        return;
    }
    jvalue arguments[armbat::PlatformWindows::kCount];
    std::transform(std::begin(windows.values), std::end(windows.values), arguments, [](jobject value) {
        return jvalue{.l = value};
    });
    env->CallStaticVoidMethodA(fixes, install, arguments);
    if (!Threw(env, "the windows of other threads")) {
        FIX_LOG("java fixes: the main thread does not wait for windows of the game's threads");
    }
}

// Runs `install` with ModuleFixes, or with the class `name`, on a thread of its own and waits for it.
//
// A thread without a Java frame: ART takes the caller of a JNI lookup from the first Java frame on the stack and
// trusts a thread that has none, so its hidden API rules let URL.handlers and the rest through on every release
// (GetJniAccessContext, art/runtime/jni/jni_internal.cc). On the calling thread the frame is the framework's or
// the app's, which those rules may refuse.
template <typename Install>
void WithFixes(JavaVM* vm, const void* dex, std::size_t dex_size, Install install,
               const char* name = "dev.armbat.ModuleFixes") {
    std::thread worker([&] {
        const auto started = std::chrono::steady_clock::now();
        JNIEnv* env = nullptr;
        if (vm->AttachCurrentThreadAsDaemon(&env, nullptr) != JNI_OK) {
            FIX_WARN("java fixes: no JNIEnv; the game runs without");
            return;
        }
        // One frame for every local reference made here.
        if (env->PushLocalFrame(32) == JNI_OK) {
            jclass fixes = LoadFixes(env, dex, dex_size, name);
            if (fixes != nullptr) {
                install(env, fixes);
            }
            env->PopLocalFrame(nullptr);
        }
        vm->DetachCurrentThread();
        const std::chrono::duration<double, std::milli> took = std::chrono::steady_clock::now() - started;
        FIX_LOG("java fixes: took %.1f ms", took.count());
    });
    worker.join();
}

}  // namespace

void InstallJavaFixes(JavaVM* vm, const std::string& package, const void* dex, std::size_t dex_size,
                      const std::string& files_dir, int fps, bool offline) {
    const Fixes* listed = FixesFor(package);
    if (listed == nullptr && !offline) {
        return;
    }
    constexpr Fixes kNone{};
    const Fixes* wanted = listed != nullptr ? listed : &kNone;
    WithFixes(vm, dex, dex_size, [&](JNIEnv* env, jclass fixes) {
        if (wanted->http) {
            InstallHttp(env, fixes);
        }
        if (wanted->web_view) {
            InstallWebView(env, fixes);
        }
        if (wanted->telephony) {
            InstallTelephony(env, fixes);
        }
        if (offline) {
            InstallConnectivity(env, fixes, "offline", "plays offline, Android answers as in flight mode");
        } else if (wanted->unblocked) {
            InstallConnectivity(env, fixes, "unblocked", "a network that Android keeps from the game is not named");
        }
        if (listed != nullptr && fps != 0) {
            InstallFpsLimit(env, fixes, files_dir, fps);
        }
    });
}

bool MayAskForStorage(JavaVM* vm, const void* dex, std::size_t dex_size) {
    bool may = false;
    WithFixes(
        vm, dex, dex_size,
        [&](JNIEnv* env, jclass note) {
            jobject current = CurrentApplication(env);
            if (current == nullptr) {
                return;
            }
            const jmethodID ask = env->GetStaticMethodID(note, "mayAsk", "(Ljava/lang/reflect/Method;)Z");
            if (Threw(env, "StorageNote.mayAsk")) {
                return;
            }
            const bool answer = env->CallStaticBooleanMethod(note, ask, current) == JNI_TRUE;
            may = !Threw(env, "asking about storage") && answer;
        },
        "dev.armbat.StorageNote");
    return may;
}

void ShowStorageNote(JavaVM* vm, bool saved, const void* dex, std::size_t dex_size) {
    WithFixes(
        vm, dex, dex_size,
        [&](JNIEnv* env, jclass note) {
            jobject current = CurrentApplication(env);
            if (current == nullptr) {
                return;
            }
            const jmethodID show = env->GetStaticMethodID(note, "note", "(Ljava/lang/reflect/Method;Z)V");
            if (Threw(env, "StorageNote.note")) {
                return;
            }
            env->CallStaticVoidMethod(note, show, current, static_cast<jboolean>(saved));
            Threw(env, "the storage note");
        },
        "dev.armbat.StorageNote");
}

void InstallGameWindows(JavaVM* vm, float rate, jint (*window_surfaces)(JNIEnv*, jclass),
                        jint (*frames_shown)(JNIEnv*, jclass), const void* dex, std::size_t dex_size) {
    WithFixes(vm, dex, dex_size, [&](JNIEnv* env, jclass fixes) {
        const JNINativeMethod counts[] = {
            {"windowSurfaces", "()I", reinterpret_cast<void*>(window_surfaces)},
            {"framesShown", "()I", reinterpret_cast<void*>(frames_shown)},
        };
        env->RegisterNatives(fixes, counts, frames_shown != nullptr ? 2 : 1);
        if (Threw(env, "ModuleFixes' native methods")) {
            return;
        }
        InstallThreadWindows(env, fixes);
        jobject current = CurrentApplication(env);
        if (current == nullptr) {
            return;
        }
        const jmethodID watch = env->GetStaticMethodID(fixes, "gameWindows", "(Ljava/lang/reflect/Method;FZ)V");
        if (Threw(env, "ModuleFixes.gameWindows")) {
            return;
        }
        env->CallStaticVoidMethod(fixes, watch, current, static_cast<double>(rate),
                                  static_cast<jboolean>(frames_shown != nullptr));
        if (!Threw(env, "watching the game's windows")) {
            FIX_LOG("java fixes: frame rate asked for, stored %g Hz", static_cast<double>(rate));
        }
    });
}

}  // namespace tb32
