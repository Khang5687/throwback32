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

#include <chrono>
#include <iterator>
#include <string_view>
#include <thread>

namespace tb32 {
namespace {

#define FIX_LOG(...) __android_log_print(ANDROID_LOG_INFO, "tb32nb", __VA_ARGS__)
#define FIX_WARN(...) __android_log_print(ANDROID_LOG_WARN, "tb32nb", __VA_ARGS__)

struct Fixes {
    std::string_view package;  // ending in '.': every package that starts with it
    bool http;                 // ModuleFixes.http: follows a redirect from http to https
    bool web_view;             // ModuleFixes.webView: what WebView pages had in their era
    bool telephony;            // ModuleFixes.telephony: the network type without READ_PHONE_STATE
};

// Listed games only, http too: an app may show or follow such a redirect itself, a live app may look for foreign
// code in its process, and one that needs no fix would load our dex at each start for nothing.
constexpr Fixes kFixes[] = {
    // http: Asphalt 8's 1.4 GB of data. telephony: UtilsNetworkStateReceiver asks for the network type.
    {"com.gameloft.", true, false, true},
    {"it.greenaddress.cordova", false, true, false},  // its pages need applicationCache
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

// dev.armbat.ModuleFixes out of the dex, under a class loader of its own. Its parent is the boot class loader,
// so the game's classes and ours never see each other. Null when a step failed.
jclass LoadFixes(JNIEnv* env, const void* dex, std::size_t dex_size) {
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
    jobject fixes = env->CallObjectMethod(loader, load, env->NewStringUTF("dev.armbat.ModuleFixes"));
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

// Play offline: every ConnectivityManager finds the connectivity service in ServiceManager's cache, before it asks the
// system for it.
void InstallOffline(JNIEnv* env, jclass fixes) {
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
        fixes, "offline",
        "(Ljava/lang/Object;Ljava/lang/Class;Ljava/lang/Object;Ljava/lang/Class;)Ljava/lang/Object;");
    if (Threw(env, "ModuleFixes.offline")) {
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
        FIX_LOG("java fixes: plays offline, Android answers as in flight mode");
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

// ThreadWindows.java gets the platform's list of windows, which its owner keeps in four fields.
void InstallThreadWindows(JNIEnv* env, jclass fixes) {
    jclass type = env->FindClass("android/view/WindowManagerGlobal");
    jclass root = env->FindClass("android/view/ViewRootImpl");
    if (Threw(env, "WindowManagerGlobal")) {
        return;
    }
    const jmethodID get = env->GetStaticMethodID(type, "getInstance", "()Landroid/view/WindowManagerGlobal;");
    if (Threw(env, "WindowManagerGlobal.getInstance")) {
        return;
    }
    jobject global = env->CallStaticObjectMethod(type, get);
    if (Threw(env, "the list of windows")) {
        return;
    }
    static constexpr const char* kFields[][2] = {{"mLock", "Ljava/lang/Object;"},
                                                 {"mViews", "Ljava/util/ArrayList;"},
                                                 {"mRoots", "Ljava/util/ArrayList;"},
                                                 {"mParams", "Ljava/util/ArrayList;"}};
    jobject lists[std::size(kFields)];
    for (std::size_t i = 0; i < std::size(kFields); ++i) {
        const jfieldID field = env->GetFieldID(type, kFields[i][0], kFields[i][1]);
        if (Threw(env, kFields[i][0])) {
            return;
        }
        lists[i] = env->GetObjectField(global, field);
    }
    const jfieldID handler = env->GetFieldID(root, "mHandler", "Landroid/view/ViewRootImpl$ViewRootHandler;");
    if (Threw(env, "ViewRootImpl.mHandler")) {
        return;
    }
    const jmethodID set_stopped = env->GetMethodID(root, "setWindowStopped", "(Z)V");
    if (Threw(env, "ViewRootImpl.setWindowStopped")) {
        return;
    }
    const jmethodID install = env->GetStaticMethodID(
        fixes, "threadWindows",
        "(Ljava/lang/Object;Ljava/util/List;Ljava/util/List;Ljava/util/List;Ljava/lang/reflect/Field;"
        "Ljava/lang/reflect/Method;)V");
    if (Threw(env, "ModuleFixes.threadWindows")) {
        return;
    }
    env->CallStaticVoidMethod(fixes, install, lists[0], lists[1], lists[2], lists[3],
                              env->ToReflectedField(root, handler, JNI_FALSE),
                              env->ToReflectedMethod(root, set_stopped, JNI_FALSE));
    if (!Threw(env, "the windows of other threads")) {
        FIX_LOG("java fixes: the main thread does not wait for windows of the game's threads");
    }
}

// Runs `install` with ModuleFixes on a thread of its own and waits for it.
//
// A thread without a Java frame: ART takes the caller of a JNI lookup from the first Java frame on the stack and
// trusts a thread that has none, so its hidden API rules let URL.handlers and the rest through on every release
// (GetJniAccessContext, art/runtime/jni/jni_internal.cc). On the calling thread the frame is the framework's or
// the app's, which those rules may refuse.
template <typename Install>
void WithFixes(JavaVM* vm, const void* dex, std::size_t dex_size, Install install) {
    std::thread worker([&] {
        const auto started = std::chrono::steady_clock::now();
        JNIEnv* env = nullptr;
        if (vm->AttachCurrentThreadAsDaemon(&env, nullptr) != JNI_OK) {
            FIX_WARN("java fixes: no JNIEnv; the game runs without");
            return;
        }
        // One frame for every local reference made here.
        if (env->PushLocalFrame(32) == JNI_OK) {
            jclass fixes = LoadFixes(env, dex, dex_size);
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
            InstallOffline(env, fixes);
        }
        if (listed != nullptr && fps != 0) {
            InstallFpsLimit(env, fixes, files_dir, fps);
        }
    });
}

void InstallGameWindows(JavaVM* vm, float rate, jint (*window_surfaces)(JNIEnv*, jclass), const void* dex,
                        std::size_t dex_size) {
    WithFixes(vm, dex, dex_size, [&](JNIEnv* env, jclass fixes) {
        const JNINativeMethod count{"windowSurfaces", "()I", reinterpret_cast<void*>(window_surfaces)};
        env->RegisterNatives(fixes, &count, 1);
        if (Threw(env, "ModuleFixes.windowSurfaces")) {
            return;
        }
        InstallThreadWindows(env, fixes);
        jobject current = CurrentApplication(env);
        if (current == nullptr) {
            return;
        }
        const jmethodID watch = env->GetStaticMethodID(fixes, "gameWindows", "(Ljava/lang/reflect/Method;F)V");
        if (Threw(env, "ModuleFixes.gameWindows")) {
            return;
        }
        env->CallStaticVoidMethod(fixes, watch, current, static_cast<double>(rate));
        if (!Threw(env, "watching the game's windows")) {
            FIX_LOG("java fixes: frame rate asked for, stored %g Hz", static_cast<double>(rate));
        }
    });
}

}  // namespace tb32
