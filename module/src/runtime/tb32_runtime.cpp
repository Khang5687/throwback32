// Throwback32 file, GPL-3.0-or-later; see LICENSE.
// libtb32_runtime.so: the translator behind libtb32nb.so, dlopened only in an app child of Throwback32's zygote.
//
// It runs the container's guest world (GuestContainer: Android 7 guest bionic + Dynarmic) inside the real app
// process. The app's own APK is the "archive": its ARMv7 libraries are mapped with LoadApk, its Java_* exports
// are registered on its classes with JniBridge (host arm64 trampolines), and its JNI_OnLoad runs when ART asks
// for it. android.app.NativeActivity gets the archive's entry point through a host shim (HostNativeActivityOnCreate)
// that wires the platform's activity callbacks and input queue to the guest's. Log tags: tb32nb (this glue) and
// Armbat (the runtime).
#include <jni.h>

#include <android/dlext.h>
#include <android/input.h>
#include <android/log.h>
#include <android/looper.h>
#include <android/native_activity.h>
#include <android/native_window.h>
#include <dirent.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/timerfd.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <exception>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "armbat/frame_pacing.h"
#include "armbat/guest_container.h"
#include "armbat/guest_input.h"
#include "armbat/guest_signal.h"
#include "armbat/guest_stdio.h"
#include "armbat/hle.h"
#include "armbat/jni_bridge.h"
#include "armbat/log.h"

#include "../nb/native_bridge_abi.h"
#include "choice.h"
#include "held_keys.h"
#include "host_java.h"
#include "java_fixes.h"
#include "storage_access.h"

// The compiled ../fixes/java (fixes_dex.S).
extern "C" const unsigned char tb32_fixes_dex[];
extern "C" const unsigned char tb32_fixes_dex_end[];

namespace {

constexpr const char* kTag = "tb32nb";
#define RT_LOG(...) __android_log_print(ANDROID_LOG_INFO, kTag, __VA_ARGS__)
#define RT_WARN(...) __android_log_print(ANDROID_LOG_WARN, kTag, __VA_ARGS__)

std::recursive_mutex& g_mutex = *new std::recursive_mutex;
std::string& g_error = *new std::string("no error");
std::string& g_cache_dir = *new std::string;  // <data>/code_cache, from initialize
std::string& g_data_dir = *new std::string;   // <data>
std::string& g_package = *new std::string;
armbat::GuestContainer* g_container = nullptr;
std::string& g_loaded_apk = *new std::string;
bool g_exports_registered = false;
std::string& g_loader_from = *new std::string;  // the class whose loader they got

// One handle per library ART opened through us. ART keeps it for the life of the process.
struct LibraryHandle {
    std::string path;
    std::string name;      // file name, "libhello.so"
    bool from_apk = true;  // mapped by LoadApk; false: opened alone (OpenGuestFile) or natively (host)
    std::uint32_t on_load = 0;
    std::vector<armbat::GuestContainer::GuestExport> exports;
    void* host = nullptr;  // another APK's arm64 twin, loaded natively (LoadArm64Twin)
};

thread_local LibraryHandle* t_pending_on_load = nullptr;

void SetError(const std::string& text) {
    g_error = text;
    RT_WARN("error: %s", text.c_str());
}

JNIEnv* CurrentEnv() {
    JavaVM* vm = nullptr;
    jsize count = 0;
    if (JNI_GetCreatedJavaVMs(&vm, 1, &count) != JNI_OK || count < 1 || vm == nullptr) {
        return nullptr;
    }
    JNIEnv* env = nullptr;
    if (vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) != JNI_OK) {
        return nullptr;
    }
    return env;
}

void ClearException(JNIEnv* env) {
    if (env != nullptr && env->ExceptionCheck()) {
        env->ExceptionClear();
    }
}

// VMRuntime.getRuntime().getTargetSdkVersion(): the app's targetSdkVersion, set at bind time.
std::uint32_t TargetSdk(JNIEnv* env) {
    jclass runtime_class = env->FindClass("dalvik/system/VMRuntime");
    if (runtime_class == nullptr) {
        ClearException(env);
        return 0;
    }
    jmethodID get_runtime = env->GetStaticMethodID(runtime_class, "getRuntime", "()Ldalvik/system/VMRuntime;");
    jmethodID get_target = env->GetMethodID(runtime_class, "getTargetSdkVersion", "()I");
    if (get_runtime == nullptr || get_target == nullptr) {
        ClearException(env);
        env->DeleteLocalRef(runtime_class);
        return 0;
    }
    jobject runtime = env->CallStaticObjectMethod(runtime_class, get_runtime);
    jint target = runtime != nullptr ? env->CallIntMethod(runtime, get_target) : 0;
    ClearException(env);
    if (runtime != nullptr) {
        env->DeleteLocalRef(runtime);
    }
    env->DeleteLocalRef(runtime_class);
    return target > 0 ? static_cast<std::uint32_t>(target) : 0;
}

// Thread.currentThread().getContextClassLoader(): the app's PathClassLoader on the main thread after bind. Only
// the fallback when LibraryClassLoader finds none: an app with a sharedUserId, or in a process of another name,
// has a loader there that knows no class of the app (LoadedApk.initializeJavaContextClassLoader).
jobject ContextClassLoader(JNIEnv* env) {
    jclass thread_class = env->FindClass("java/lang/Thread");
    if (thread_class == nullptr) {
        ClearException(env);
        return nullptr;
    }
    jmethodID current = env->GetStaticMethodID(thread_class, "currentThread", "()Ljava/lang/Thread;");
    jmethodID get_loader = env->GetMethodID(thread_class, "getContextClassLoader", "()Ljava/lang/ClassLoader;");
    jobject loader = nullptr;
    if (current != nullptr && get_loader != nullptr) {
        jobject thread = env->CallStaticObjectMethod(thread_class, current);
        if (thread != nullptr) {
            loader = env->CallObjectMethod(thread, get_loader);
            env->DeleteLocalRef(thread);
        }
    }
    ClearException(env);
    env->DeleteLocalRef(thread_class);
    return loader;
}

// "Java_com_foo_Bar_1Baz_run__I" -> {"com", "foo", "Bar_Baz", "run"}. False for names with escapes a class
// lookup cannot use (_0xxxx unicode, _2 ';', _3 '[' outside the "__" signature part).
bool SplitJniName(const std::string& symbol, std::vector<std::string>* parts) {
    if (symbol.rfind("Java_", 0) != 0) {
        return false;
    }
    std::string current;
    for (std::size_t i = 5; i < symbol.size(); ++i) {
        const char c = symbol[i];
        if (c != '_') {
            current += c;
            continue;
        }
        const char next = i + 1 < symbol.size() ? symbol[i + 1] : '\0';
        if (next == '1') {
            current += '_';
            ++i;
            continue;
        }
        if (next == '0' || next == '2' || next == '3') {
            return false;
        }
        parts->push_back(current);
        current.clear();
        if (next == '_') {
            return parts->size() >= 2;  // the overload signature follows
        }
    }
    parts->push_back(current);
    return parts->size() >= 2;
}

// The loader of the class JNI FindClass answers for `name`, null when there is no such class or it is a boot class.
// Class.getClassLoader answers null for a boot class in a JVM, and on Android a BootClassLoader, which knows no
// class of the app: java.lang.Object's.
jobject LoaderOfClass(JNIEnv* env, const std::string& name, jmethodID get_loader, bool* found) {
    jclass type = env->FindClass(name.c_str());
    *found = type != nullptr;
    if (type == nullptr) {
        ClearException(env);
        return nullptr;
    }
    jobject loader = env->CallObjectMethod(type, get_loader);
    ClearException(env);
    env->DeleteLocalRef(type);
    jclass object = env->FindClass("java/lang/Object");
    jobject boot = env->CallObjectMethod(object, get_loader);
    ClearException(env);
    if (loader != nullptr && env->IsSameObject(loader, boot)) {
        env->DeleteLocalRef(loader);
        loader = nullptr;
    }
    env->DeleteLocalRef(boot);
    env->DeleteLocalRef(object);
    return loader;
}

// The same from the Java class that called System.loadLibrary, whose loader the library belongs to: the first
// class on the stack that is the app's.
jobject CallerClassLoader(JNIEnv* env, jmethodID get_loader, std::string* from) {
    jclass thread_class = env->FindClass("java/lang/Thread");
    jclass frame_class = env->FindClass("java/lang/StackTraceElement");
    jmethodID current = thread_class != nullptr
                            ? env->GetStaticMethodID(thread_class, "currentThread", "()Ljava/lang/Thread;")
                            : nullptr;
    jmethodID get_stack = thread_class != nullptr ? env->GetMethodID(thread_class, "getStackTrace",
                                                                     "()[Ljava/lang/StackTraceElement;")
                                                  : nullptr;
    jmethodID get_name = frame_class != nullptr ? env->GetMethodID(frame_class, "getClassName", "()Ljava/lang/String;")
                                                : nullptr;
    jobject loader = nullptr;
    if (current != nullptr && get_stack != nullptr && get_name != nullptr) {
        jobject thread = env->CallStaticObjectMethod(thread_class, current);
        ClearException(env);
        auto* stack = static_cast<jobjectArray>(env->CallObjectMethod(thread, get_stack));
        ClearException(env);
        const jsize count = stack != nullptr ? env->GetArrayLength(stack) : 0;
        for (jsize i = 0; i < count && loader == nullptr; ++i) {
            jobject frame = env->GetObjectArrayElement(stack, i);
            auto* text = static_cast<jstring>(env->CallObjectMethod(frame, get_name));
            ClearException(env);
            const char* chars = text != nullptr ? env->GetStringUTFChars(text, nullptr) : nullptr;
            if (chars != nullptr) {
                std::string name = chars;
                env->ReleaseStringUTFChars(text, chars);
                std::replace(name.begin(), name.end(), '.', '/');
                bool found = false;
                loader = LoaderOfClass(env, name, get_loader, &found);
                if (loader != nullptr) {
                    *from = name;
                }
            }
            ClearException(env);
            env->DeleteLocalRef(text);
            env->DeleteLocalRef(frame);
        }
        env->DeleteLocalRef(stack);
        env->DeleteLocalRef(thread);
    }
    ClearException(env);
    env->DeleteLocalRef(thread_class);
    env->DeleteLocalRef(frame_class);
    return loader;
}

// The class loader of the library ART is loading. ART runs JNI_OnLoad inside Runtime.nativeLoad with the
// library's loader as the thread's class-loader override, and JNI FindClass answers through it there. So the
// first class a Java_* export names that FindClass resolves to a non-boot class tells us the loader. A library may
// have no such export (The Blockheads' first one has none): then the class that loads it does. Must run inside
// HostJniOnLoad. `from` names the class that was used.
jobject LibraryClassLoader(JNIEnv* env, std::string* from) {
    if (g_container == nullptr) {
        return nullptr;
    }
    jclass class_class = env->FindClass("java/lang/Class");
    jmethodID get_loader =
        class_class != nullptr ? env->GetMethodID(class_class, "getClassLoader", "()Ljava/lang/ClassLoader;") : nullptr;
    ClearException(env);
    if (class_class != nullptr) {
        env->DeleteLocalRef(class_class);
    }
    if (get_loader == nullptr) {
        return nullptr;
    }
    int tries = 0;
    for (const armbat::GuestContainer::GuestExport& entry : g_container->BionicExports()) {
        std::vector<std::string> parts;
        if (!SplitJniName(entry.symbol, &parts)) {
            continue;
        }
        // The class part may hold underscores: the longest split first.
        for (std::size_t split = parts.size() - 1; split >= 1; --split) {
            if (++tries > 64) {
                return CallerClassLoader(env, get_loader, from);
            }
            std::string name;
            for (std::size_t i = 0; i < split; ++i) {
                name += (i != 0 ? "/" : "") + parts[i];
            }
            bool found = false;
            jobject loader = LoaderOfClass(env, name, get_loader, &found);
            if (loader != nullptr) {
                *from = name;
                return loader;
            }
            if (found) {
                break;  // a boot class: try the next export
            }
        }
    }
    return CallerClassLoader(env, get_loader, from);
}

std::string FileName(const std::string& path) {
    const std::size_t slash = path.rfind('/');
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

std::string Parent(const std::string& path) {
    const std::size_t slash = path.rfind('/');
    return slash == std::string::npos ? std::string() : path.substr(0, slash);
}

bool EndsWith(const std::string& text, const char* suffix) {
    const std::size_t length = strlen(suffix);
    return text.size() >= length && text.compare(text.size() - length, length, suffix) == 0;
}

// The APK a library path belongs to: ".../base.apk!/lib/armeabi-v7a/libx.so" names it directly;
// ".../<app dir>/lib/arm/libx.so" is an extracted copy next to <app dir>/base.apk.
std::string ApkOf(const std::string& path) {
    const std::size_t bang = path.find("!/");
    if (bang != std::string::npos) {
        return path.substr(0, bang);
    }
    const std::string folder = Parent(path);  // .../lib/arm
    if (!EndsWith(folder, "/lib/arm")) {
        return std::string();
    }
    const std::string app_dir = Parent(Parent(folder));
    const std::string apk = app_dir + "/base.apk";
    return access(apk.c_str(), R_OK) == 0 ? apk : std::string();
}

// The app's own APKs live in "<...>/<package>-<suffix>/"; any other APK (WebView, a Play services module) is
// a library provider the app's class loaders reach.
bool IsOwnApk(const std::string& apk) {
    const std::string dir = FileName(Parent(apk));
    return dir.compare(0, g_package.size() + 1, g_package + "-") == 0;
}

// The app's own APK, from the library paths of the class loader that asks (libnativeloader's: "<app dir>/lib/arm"
// and "<apk>!/lib/<abi>", colon separated); empty when they name none.
std::string OwnApkIn(const char* search_paths) {
    std::string left = search_paths != nullptr ? search_paths : "";
    while (!left.empty()) {
        const std::size_t end = left.find(':');
        const std::string apk = ApkOf(left.substr(0, end) + "/");
        if (!apk.empty() && IsOwnApk(apk)) {
            const std::string base = Parent(apk) + "/base.apk";
            return access(base.c_str(), R_OK) == 0 ? base : apk;
        }
        left.erase(0, end == std::string::npos ? std::string::npos : end + 1);
    }
    return std::string();
}

// A plain file that is an AArch64 ELF (not a path inside an APK).
bool IsAarch64Elf(const std::string& path) {
    if (path.find("!/") != std::string::npos) {
        return false;
    }
    FILE* file = fopen(path.c_str(), "rbe");
    if (file == nullptr) {
        return false;
    }
    unsigned char header[20] = {};
    const bool read = fread(header, 1, sizeof(header), file) == sizeof(header);
    fclose(file);
    return read && memcmp(header, "\177ELF", 4) == 0 && header[4] == 2 /* ELFCLASS64 */ &&
           header[18] == 183 /* EM_AARCH64, low byte */ && header[19] == 0;
}

// Another APK's library, by its arm64 build. The process is a 64-bit ART that only claims the arm ISA, so
// a provider that ships arm64 code (WebView's 64/32 builds, Play services modules) runs natively: no guest
// world for an APK that is not the app. Loaded in one shared namespace per APK folder with the twin's
// folder and /system/lib64 as its search path.
void* LoadArm64Twin(const std::string& path, const std::string& apk) {
    std::string twin;
    std::string twin_dir;
    // An arm64 path (Play services picks its own ABI folder) is its own twin.
    for (const auto& [from, to] : {std::pair{"!/lib/armeabi-v7a/", "!/lib/arm64-v8a/"},
                                   std::pair{"/lib/arm/", "/lib/arm64/"},
                                   std::pair{"!/lib/arm64-v8a/", "!/lib/arm64-v8a/"},
                                   std::pair{"/lib/arm64/", "/lib/arm64/"}}) {
        const std::size_t at = path.rfind(from);
        if (at != std::string::npos) {
            twin = path.substr(0, at) + to + path.substr(at + strlen(from));
            twin_dir = path.substr(0, at) + std::string(to, strlen(to) - 1);
            break;
        }
    }
    if (twin.empty()) {
        SetError("no arm64 twin for " + path);
        return nullptr;
    }
    using CreateNamespace = struct android_namespace_t* (*)(const char*, const char*, const char*, uint64_t,
                                                            const char*, struct android_namespace_t*);
    static const auto create =
        reinterpret_cast<CreateNamespace>(dlsym(RTLD_DEFAULT, "android_create_namespace"));
    if (create == nullptr) {
        SetError("android_create_namespace is missing");
        return nullptr;
    }
    constexpr uint64_t kShared = 2;  // ANDROID_NAMESPACE_TYPE_SHARED, not isolated
    static std::map<std::string, struct android_namespace_t*>& namespaces =
        *new std::map<std::string, struct android_namespace_t*>;
    const std::string folder = Parent(apk);
    struct android_namespace_t*& ns = namespaces[folder];
    if (ns == nullptr) {
        const std::string search = twin_dir + ":/system/lib64";
        ns = create(("tb32-host:" + FileName(folder)).c_str(), nullptr, search.c_str(), kShared, nullptr,
                    nullptr);
    }
    if (ns == nullptr) {
        const char* why = dlerror();
        SetError("namespace for " + twin + ": " + (why != nullptr ? why : "no reason"));
        return nullptr;
    }
    android_dlextinfo info{};
    info.flags = ANDROID_DLEXT_USE_NAMESPACE;
    info.library_namespace = ns;
    void* host = android_dlopen_ext(twin.c_str(), RTLD_NOW, &info);
    if (host == nullptr) {
        const char* why = dlerror();
        SetError("arm64 twin " + twin + ": " + (why != nullptr ? why : "no reason"));
        return nullptr;
    }
    RT_LOG("LoadArm64Twin: %s runs natively as %s", path.c_str(), twin.c_str());
    return host;
}

// The other APKs of a split install, next to base.apk.
std::vector<std::string> SplitsOf(const std::string& apk) {
    std::vector<std::string> splits;
    const std::string dir = Parent(apk);
    DIR* listing = opendir(dir.c_str());
    if (listing == nullptr) {
        return splits;
    }
    while (dirent* entry = readdir(listing)) {
        const std::string name = entry->d_name;
        if (name != "base.apk" && EndsWith(name, ".apk")) {
            splits.push_back(dir + "/" + name);
        }
    }
    closedir(listing);
    return splits;
}

// The compiled Java fixes' size, which the assembler's two marks give.
std::size_t FixesDexSize() {
    return static_cast<std::size_t>(tb32_fixes_dex_end - tb32_fixes_dex);
}

// A developer switch (LogSwitch) set to 0: that part stays off for this app.
bool SwitchedOff(const char* name) { return armbat::LogSwitch(name) == "0"; }

// A number the user chose for this game in the Throwback32 app (RootModule), or 0. An app before 0.1.8 leaves it as a
// developer switch.
float ChosenNumber(const std::string& name) {
    const std::string choice = tb32::Choice(name, g_package);
    return strtof((choice.empty() ? armbat::LogSwitch(("debug.armbat." + name).c_str()) : choice).c_str(), nullptr);
}

std::unique_ptr<armbat::GuestContainer> NewContainer() {
    // Whatever the panel does, the game's frames are held to its rate (frame_pacing.h): 60, unless the user chose
    // one a panel can have.
    const float rate = ChosenNumber("framerate");
    armbat::pacing::SetGuestRate(rate >= 30 && rate <= 240 ? rate : armbat::pacing::kDefaultRate);
    armbat::SetStdioSink(armbat::LineLogSink());
    // The app runs as itself here, with no crash watcher: a guest crash must reach the platform as a crash
    // (tombstone, ActivityManager's crash handling), or Android relaunches the top app after the SIGKILL.
    armbat::SetGuestFatalAbort(true);
    auto container = std::make_unique<armbat::GuestContainer>();
    // The app's real data dir is the guest's /data/data/<package>; the real shared storage is the guest's
    // /sdcard (empty shared root: no remapping). Must come before Start, which builds the path mapper.
    container->SetGuestStorage(g_data_dir, std::string(), g_package, std::string());
    return container;
}

// ---- the early world ----------------------------------------------------------------------------------------
// The guest's Android libraries take a moment to boot, and the app's first library load would wait for it. A
// process that needed them last time boots them on a thread of its own while Android is still making the app
// (class loader, content providers), which takes longer. It needs no Java and nothing of the app.

struct EarlyWorld {
    std::thread thread;
    std::unique_ptr<armbat::GuestContainer> container;  // null when the boot failed; read after the join
};
EarlyWorld* g_early = nullptr;  // never deleted: exit() must not meet a running thread's destructor
// The file that says this process (an app may have several) loaded an app library in its last run.
std::string& g_early_marker = *new std::string;

// Runs in initialize: the zygote has just named the process, and its main thread carries that name.
void StartEarlyWorld() {
    char name[17] = {};
    prctl(PR_GET_NAME, name);
    std::replace(name, name + sizeof(name), '/', '_');
    g_early_marker = g_cache_dir + "/tb32-early-" + name;
    // The mark goes first and comes back with the library load: a boot that crashes here is not tried again.
    if (SwitchedOff("debug.armbat.early_start") || unlink(g_early_marker.c_str()) != 0) {
        return;
    }
    g_early = new EarlyWorld;
    g_early->thread = std::thread([early = g_early] {
        // A child of the zygote still runs at its start-up priority here, and every guest thread would inherit it.
        setpriority(PRIO_PROCESS, 0, 0);
        std::string error;
        try {
            auto container = NewContainer();
            if (container->Boot(g_cache_dir, &error)) {
                early->container = std::move(container);
            }
        } catch (const std::exception& failure) {
            error = failure.what();
        }
        if (early->container == nullptr) {
            RT_WARN("early start failed: %s", error.c_str());
        }
    });
}

std::unique_ptr<armbat::GuestContainer> TakeEarlyWorld() {
    if (g_early == nullptr || !g_early->thread.joinable()) {
        return nullptr;
    }
    g_early->thread.join();
    return std::move(g_early->container);
}

bool EnsureContainer(JNIEnv* env, const std::string& apk) {
    if (g_container != nullptr) {
        return true;
    }
    std::unique_ptr<armbat::GuestContainer> container = TakeEarlyWorld();
    if (container == nullptr) {
        container = NewContainer();
    }
    // The installer's lib/arm next to base.apk: the guest's full-path dlopen of an app library must reach
    // the copy the container loads, not a second instance (see SetNativeLibraryDir).
    container->SetNativeLibraryDir(Parent(apk) + "/lib/arm");
    std::string error;
    try {
        if (!container->Start(&error)) {
            SetError("guest start failed: " + error);
            return false;
        }
        container->Jni().UseVm(env);
        const std::uint32_t target_sdk = TargetSdk(env);
        const std::vector<std::string> splits = SplitsOf(apk);
        RT_LOG("LoadApk: %s target_sdk=%u splits=%zu cache=%s", apk.c_str(), target_sdk, splits.size(),
               g_cache_dir.c_str());
        const std::string report = container->LoadApk(apk, g_cache_dir, target_sdk, &error, splits);
        ARMBAT_LOG_TEXT(armbat::LogLevel::Info, "Armbat", report);
        // The app hears it from System.loadLibrary. It used to be told that the load went well, and met
        // "No implementation found" at its first native method, which says nothing about the cause.
        if (!container->LibrariesLoaded()) {
            SetError("guest libraries of " + apk + " not loaded: " + (error.empty() ? "it has none" : error));
            return false;
        }
        if (!error.empty()) {
            RT_WARN("LoadApk reported: %s", error.c_str());
        }
    } catch (const std::exception& failure) {
        SetError(std::string("guest start threw: ") + failure.what());
        return false;
    }
    container->Jni().DropGuestException("after LoadApk");
    g_container = container.release();
    g_loaded_apk = apk;
    JavaVM* vm = nullptr;
    if (g_container->DrawsItself() && env->GetJavaVM(&vm) == JNI_OK) {
        tb32::InstallGameWindows(
            vm, ChosenNumber("framerate"),
            [](JNIEnv*, jclass) { return static_cast<jint>(armbat::GuestWindowSurfaceCount()); }, tb32_fixes_dex,
            FixesDexSize());
    }
    const int marker = open(g_early_marker.c_str(), O_CREAT | O_WRONLY | O_CLOEXEC, 0600);
    if (marker >= 0) {
        close(marker);
    }
    return true;
}

// ART calls this as the library's JNI_OnLoad, with the library's class loader as the override.
jint HostJniOnLoad(JavaVM* vm, void* /*reserved*/) {
    LibraryHandle* library = t_pending_on_load;
    t_pending_on_load = nullptr;
    const std::lock_guard lock(g_mutex);
    JNIEnv* env = nullptr;
    if (library == nullptr || g_container == nullptr ||
        vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) != JNI_OK) {
        RT_WARN("JNI_OnLoad: no pending library");
        return JNI_VERSION_1_6;
    }
    armbat::GuestContainer& container = *g_container;
    if (!g_exports_registered) {
        std::string from;
        jobject loader = LibraryClassLoader(env, &from);
        if (loader == nullptr) {
            loader = ContextClassLoader(env);
            from = "thread context loader";
        }
        const std::string report = container.Jni().RegisterExports(env, loader);
        ARMBAT_LOG_TEXT(armbat::LogLevel::Info, "Armbat", report);
        RT_LOG("RegisterExports: loader=%p from %s", loader, from.c_str());
        g_loader_from = from;
        if (loader != nullptr) {
            env->DeleteLocalRef(loader);
        }
        g_exports_registered = true;
        container.Jni().DropGuestException("after RegisterExports");
    }
    if (!library->from_apk) {
        const std::string report = container.Jni().BindExports(env, library->exports);
        ARMBAT_LOG_TEXT(armbat::LogLevel::Info, "Armbat", report);
    }
    const armbat::LibraryEntryScope entry;
    std::uint32_t version = 0;
    bool ran = false;
    if (library->from_apk) {
        ran = container.CallOnLoad(library->name, &version);
    } else if (library->on_load != 0) {
        ran = container.CallHere(library->on_load, container.Jni().GuestVm(), 0, &version);
    }
    container.Jni().DropGuestException("after JNI_OnLoad");
    if (!ran) {
        RT_LOG("JNI_OnLoad: %s has no guest entry: JNI_VERSION_1_6", library->name.c_str());
        return JNI_VERSION_1_6;
    }
    RT_LOG("JNI_OnLoad: %s guest entry returned 0x%08x", library->name.c_str(), version);
    return version == 0 ? JNI_ERR : static_cast<jint>(version);
}

// ---- android.app.NativeActivity -----------------------------------------------------------------------------
// The platform's NativeActivity loads the archive through us (loadNativeCode -> LoadLibrary) and asks for its entry
// point (the manifest's android.app.func_name, ANativeActivity_onCreate by default) with getTrampoline and no
// shorty. ART never calls that entry itself: NativeActivity calls it with the platform's ANativeActivity. The
// answer is HostNativeActivityOnCreate, which builds the guest's own ANativeActivity and runs the archive's entry
// (GuestContainer::StartNativeActivity), then fills the platform's callback table with the Host* functions below;
// each hands its callback to the guest's table (GuestContainer::NotifyNative). The platform's input queue is read
// on the UI thread's looper and every event goes to the queue the guest reads (GuestInputQueue). NativeActivity
// makes every one of these calls on the UI thread, so they need no lock of their own.

std::string& g_activity_entry = *new std::string("ANativeActivity_onCreate");

void LogReport(const std::string& report) {
    if (!report.empty()) {
        ARMBAT_LOG_TEXT(armbat::LogLevel::Info, "Armbat", report);
    }
}

void Notify(int index, std::uint32_t argument, bool has_argument) {
    if (g_container != nullptr) {
        LogReport(g_container->NotifyNative(index, argument, has_argument));
    }
}

// The keys the guest has not answered yet. AInputQueue_finishEvent may be called from any thread.
tb32::HeldKeys& g_keys = *new tb32::HeldKeys([](void* queue, void* event, bool handled) {
    AInputQueue_finishEvent(static_cast<AInputQueue*>(queue), static_cast<AInputEvent*>(event), handled ? 1 : 0);
});
constexpr std::int64_t kKeyWaitMs = 4000;  // Android calls an app stuck after 5 s
int g_key_timer = -1;

std::int64_t NowMs() {
    timespec now{};
    clock_gettime(CLOCK_MONOTONIC, &now);
    return static_cast<std::int64_t>(now.tv_sec) * 1000 + now.tv_nsec / 1000000;
}

void ArmKeyTimer(std::int64_t wait_ms) {
    itimerspec spec{};
    spec.it_value.tv_sec = static_cast<time_t>(wait_ms / 1000);
    spec.it_value.tv_nsec = static_cast<long>(wait_ms % 1000) * 1000000;
    timerfd_settime(g_key_timer, 0, &spec, nullptr);
}

int HostKeyTimer(int fd, int /*events*/, void* /*data*/) {
    std::uint64_t ticks = 0;
    (void)!read(fd, &ticks, sizeof(ticks));
    const std::int64_t now = NowMs();
    const std::int64_t oldest = g_keys.Expire(now - kKeyWaitMs);
    if (oldest >= 0) {
        ArmKeyTimer(std::max<std::int64_t>(oldest + kKeyWaitMs - now, 1));
    }
    return 1;  // keep the callback
}

// Gives a key to the platform's queue holder until the guest answers it. 0 without the timer that bounds the wait.
std::uint64_t HoldKey(AInputQueue* queue, AInputEvent* event) {
    if (g_key_timer < 0) {
        return 0;
    }
    const std::uint64_t ticket = g_keys.Hold(queue, event, NowMs());
    itimerspec armed{};
    timerfd_gettime(g_key_timer, &armed);
    if (armed.it_value.tv_sec == 0 && armed.it_value.tv_nsec == 0) {
        ArmKeyTimer(kKeyWaitMs);
    }
    return ticket;
}

// One platform input event, copied into the guest queue's form. The NDK gives times in nanoseconds, the queue
// keeps milliseconds (MotionEvent's unit). False when the guest has not taken its queue or the event is of a
// kind it cannot read: the platform then handles the event itself (Back finishes the activity).
bool PushHostEvent(const AInputEvent* event, std::uint64_t ticket) {
    constexpr std::int64_t kNanosPerMilli = 1000000;
    armbat::InputEvent input;
    input.ticket = ticket;
    input.type = AInputEvent_getType(event);
    input.source = AInputEvent_getSource(event);
    input.device_id = AInputEvent_getDeviceId(event);
    if (input.type == AINPUT_EVENT_TYPE_KEY) {
        input.action = AKeyEvent_getAction(event);
        input.key_code = AKeyEvent_getKeyCode(event);
        input.meta_state = AKeyEvent_getMetaState(event);
        input.repeat_count = AKeyEvent_getRepeatCount(event);
        input.flags = AKeyEvent_getFlags(event);
        input.scan_code = AKeyEvent_getScanCode(event);
        input.down_time = AKeyEvent_getDownTime(event) / kNanosPerMilli;
        input.event_time = AKeyEvent_getEventTime(event) / kNanosPerMilli;
    } else if (input.type == AINPUT_EVENT_TYPE_MOTION) {
        input.action = AMotionEvent_getAction(event);
        input.meta_state = AMotionEvent_getMetaState(event);
        input.button_state = AMotionEvent_getButtonState(event);
        input.flags = AMotionEvent_getFlags(event);
        input.edge_flags = AMotionEvent_getEdgeFlags(event);
        input.down_time = AMotionEvent_getDownTime(event) / kNanosPerMilli;
        input.event_time = AMotionEvent_getEventTime(event) / kNanosPerMilli;
        const std::size_t count = std::min<std::size_t>(AMotionEvent_getPointerCount(event), 10);
        for (std::size_t index = 0; index < count; ++index) {
            armbat::InputPointer pointer;
            pointer.id = AMotionEvent_getPointerId(event, index);
            pointer.x = AMotionEvent_getX(event, index);
            pointer.y = AMotionEvent_getY(event, index);
            pointer.raw_x = AMotionEvent_getRawX(event, index);
            pointer.raw_y = AMotionEvent_getRawY(event, index);
            pointer.pressure = AMotionEvent_getPressure(event, index);
            pointer.size = AMotionEvent_getSize(event, index);
            pointer.touch_major = AMotionEvent_getTouchMajor(event, index);
            pointer.touch_minor = AMotionEvent_getTouchMinor(event, index);
            pointer.tool_type = AMotionEvent_getToolType(event, index);
            input.pointers.push_back(pointer);
        }
        if (input.pointers.empty()) {
            return false;
        }
    } else {
        return false;
    }
    return armbat::GuestInputQueue::Instance().Push(std::move(input));
}

// The platform's input queue has events: hand each to the guest and tell the platform whether it was taken. A touch
// the guest reads counts as taken; a key waits for the guest's own answer (HeldKeys).
int HostInputReady(int /*fd*/, int /*events*/, void* data) {
    auto* queue = static_cast<AInputQueue*>(data);
    AInputEvent* event = nullptr;
    while (AInputQueue_getEvent(queue, &event) >= 0) {
        if (AInputQueue_preDispatchEvent(queue, event) != 0) {
            continue;  // an input method took it
        }
        const std::uint64_t ticket =
            AInputEvent_getType(event) == AINPUT_EVENT_TYPE_KEY ? HoldKey(queue, event) : 0;
        const bool pushed = PushHostEvent(event, ticket);
        if (ticket == 0) {
            AInputQueue_finishEvent(queue, event, pushed ? 1 : 0);
        } else if (!pushed) {
            g_keys.Answer(ticket, false);
        }
    }
    return 1;  // keep the callback
}

void HostOnStart(ANativeActivity*) { Notify(0, 0, false); }
void HostOnResume(ANativeActivity*) { Notify(1, 0, false); }

// The platform frees the answer with free().
void* HostOnSaveInstanceState(ANativeActivity*, size_t* size) {
    *size = 0;
    const std::vector<std::uint8_t> state =
        g_container != nullptr ? g_container->SaveNativeState() : std::vector<std::uint8_t>();
    void* copy = state.empty() ? nullptr : malloc(state.size());
    if (copy != nullptr) {
        memcpy(copy, state.data(), state.size());
        *size = state.size();
    }
    return copy;
}

void HostOnPause(ANativeActivity*) { Notify(3, 0, false); }
void HostOnStop(ANativeActivity*) { Notify(4, 0, false); }

void HostOnDestroy(ANativeActivity*) {
    Notify(5, 0, false);
    armbat::SetHostNativeActivity(nullptr);  // the platform frees its activity after this returns
}

void HostOnWindowFocusChanged(ANativeActivity*, int has_focus) { Notify(6, has_focus != 0 ? 1 : 0, true); }

void HostOnNativeWindowCreated(ANativeActivity*, ANativeWindow* window) {
    if (g_container == nullptr) {
        return;
    }
    // SetNativeWindow gives one reference back after onNativeWindowDestroyed; the platform keeps its own.
    ANativeWindow_acquire(window);
    LogReport(g_container->SetNativeWindow(window));
}

void HostOnNativeWindowResized(ANativeActivity*, ANativeWindow*) {
    if (g_container != nullptr && g_container->NativeWindow() != 0) {
        Notify(8, g_container->NativeWindow(), true);
    }
}

void HostOnNativeWindowRedrawNeeded(ANativeActivity*, ANativeWindow*) {
    if (g_container != nullptr && g_container->NativeWindow() != 0) {
        Notify(9, g_container->NativeWindow(), true);
    }
}

void HostOnNativeWindowDestroyed(ANativeActivity*, ANativeWindow*) {
    if (g_container != nullptr) {
        LogReport(g_container->SetNativeWindow(nullptr));
    }
}

void HostOnInputQueueCreated(ANativeActivity*, AInputQueue* queue) {
    if (g_key_timer < 0) {
        g_key_timer = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
        if (g_key_timer >= 0) {
            ALooper_addFd(ALooper_forThread(), g_key_timer, ALOOPER_POLL_CALLBACK, ALOOPER_EVENT_INPUT, &HostKeyTimer,
                          nullptr);
            armbat::GuestInputQueue::Instance().SetAnswerHandler(
                [](std::uint64_t ticket, bool handled) { g_keys.Answer(ticket, handled); });
        }
    }
    AInputQueue_attachLooper(queue, ALooper_forThread(), ALOOPER_POLL_CALLBACK, &HostInputReady, queue);
    // The guest gets its own queue now, window or not, as from the platform. Unity's activity draws on a view of its
    // own (takeSurface(null)), so its window never comes: while the queue waited for that, Stack got no touch at all.
    if (g_container != nullptr) {
        LogReport(g_container->SetNativeInputQueue());
    }
}

void HostOnInputQueueDestroyed(ANativeActivity*, AInputQueue* queue) {
    AInputQueue_detachLooper(queue);
    g_keys.Forget(queue);
}

// All a phone tells a native game of an open keyboard's size: its window stays as large as it was.
void HostOnContentRectChanged(ANativeActivity*, const ARect* rect) {
    if (g_container != nullptr) {
        LogReport(g_container->NotifyContentRect({rect->left, rect->top, rect->right, rect->bottom}));
    }
}

void HostOnConfigurationChanged(ANativeActivity*) { Notify(14, 0, false); }
void HostOnLowMemory(ANativeActivity*) { Notify(15, 0, false); }

// The class loader of an object's class (an activity's: the app's PathClassLoader). Null for a boot class.
jobject ClassLoaderOf(JNIEnv* env, jobject object) {
    jclass type = env->GetObjectClass(object);
    jclass class_class = env->FindClass("java/lang/Class");
    jmethodID get_loader =
        class_class != nullptr ? env->GetMethodID(class_class, "getClassLoader", "()Ljava/lang/ClassLoader;") : nullptr;
    jobject loader = type != nullptr && get_loader != nullptr ? env->CallObjectMethod(type, get_loader) : nullptr;
    ClearException(env);
    if (class_class != nullptr) {
        env->DeleteLocalRef(class_class);
    }
    if (type != nullptr) {
        env->DeleteLocalRef(type);
    }
    return loader;
}

// NativeActivity calls this as the archive's entry point, on the UI thread, during onCreate.
void HostNativeActivityOnCreate(ANativeActivity* activity, void* saved_state, size_t saved_size) {
    if (g_container == nullptr) {
        RT_WARN("native activity: no guest world");
        ANativeActivity_finish(activity);
        return;
    }
    armbat::GuestContainer& container = *g_container;
    container.SetActivityObject(container.Jni().KeepObject(activity->env, activity->clazz));
    {
        // An archive that never went through System.loadLibrary had no JNI_OnLoad from ART, so its Java_* methods
        // (a NativeActivity subclass's natives) are bound here, on the activity's class loader.
        const std::lock_guard lock(g_mutex);
        if (!g_exports_registered) {
            jobject loader = ClassLoaderOf(activity->env, activity->clazz);
            LogReport(container.Jni().RegisterExports(activity->env, loader));
            RT_LOG("RegisterExports: loader=%p from the native activity", loader);
            if (loader != nullptr) {
                activity->env->DeleteLocalRef(loader);
            }
            g_exports_registered = true;
            container.Jni().DropGuestException("after RegisterExports");
        }
    }
    armbat::SetHostNativeActivity(activity);
    const auto* state = static_cast<const std::uint8_t*>(saved_state);
    const std::string report = container.StartNativeActivity(
        std::string(), g_activity_entry,
        state != nullptr ? std::vector<std::uint8_t>(state, state + saved_size) : std::vector<std::uint8_t>());
    LogReport(report);
    container.Jni().DropGuestException("after the native activity's entry");
    // StartNativeActivity's report starts with this line only when the entry ran; otherwise it names why not
    // (no such export, no guest memory).
    if (report.rfind("native activity: on_create", 0) != 0) {
        RT_WARN("native activity: %s did not run; the activity finishes", g_activity_entry.c_str());
        armbat::SetHostNativeActivity(nullptr);
        ANativeActivity_finish(activity);
        return;
    }
    ANativeActivityCallbacks* callbacks = activity->callbacks;
    callbacks->onStart = &HostOnStart;
    callbacks->onResume = &HostOnResume;
    callbacks->onSaveInstanceState = &HostOnSaveInstanceState;
    callbacks->onPause = &HostOnPause;
    callbacks->onStop = &HostOnStop;
    callbacks->onDestroy = &HostOnDestroy;
    callbacks->onWindowFocusChanged = &HostOnWindowFocusChanged;
    callbacks->onNativeWindowCreated = &HostOnNativeWindowCreated;
    callbacks->onNativeWindowResized = &HostOnNativeWindowResized;
    callbacks->onNativeWindowRedrawNeeded = &HostOnNativeWindowRedrawNeeded;
    callbacks->onNativeWindowDestroyed = &HostOnNativeWindowDestroyed;
    callbacks->onInputQueueCreated = &HostOnInputQueueCreated;
    callbacks->onInputQueueDestroyed = &HostOnInputQueueDestroyed;
    callbacks->onContentRectChanged = &HostOnContentRectChanged;
    callbacks->onConfigurationChanged = &HostOnConfigurationChanged;
    callbacks->onLowMemory = &HostOnLowMemory;
    RT_LOG("native activity: %s ran; platform callbacks wired", g_activity_entry.c_str());
}

// ---- table for libtb32nb.so -----------------------------------------------------------------------------

bool Initialize(const char* private_dir, const char* /*instruction_set*/) {
    const std::lock_guard lock(g_mutex);
    if (private_dir == nullptr || private_dir[0] != '/') {
        SetError("no private dir");
        return false;
    }
    g_cache_dir = private_dir;
    g_data_dir = Parent(g_cache_dir);
    g_package = FileName(g_data_dir);
    // Developer switches, as the container's: root puts files in <data>/files/throwback32/switches (README).
    armbat::LogSwitchesFrom(g_data_dir + "/files/throwback32");
    RT_LOG("runtime initialize: data=%s package=%s", g_data_dir.c_str(), g_package.c_str());
    if (JNIEnv* env = CurrentEnv(); env != nullptr) {
        tb32::LearnPlatform(env);
        if (!SwitchedOff("debug.armbat.is64bit")) {
            tb32::AnswerIs64Bit(env);
        }
    }
    StartEarlyWorld();
    return true;
}

void BeforeAppCode() {
    JNIEnv* env = CurrentEnv();
    JavaVM* vm = nullptr;
    if (env != nullptr && env->GetJavaVM(&vm) == JNI_OK) {
        // The game's external files; its 60 fps switch and "Play offline" in the Throwback32 app.
        const std::string files =
            "/storage/emulated/" + std::to_string(getuid() / 100000) + "/Android/data/" + g_package + "/files";
        const bool offline = !tb32::Choice("offline", g_package).empty();
        tb32::InstallJavaFixes(vm, g_package, tb32_fixes_dex, FixesDexSize(), files,
                               static_cast<int>(ChosenNumber("fpslimit")), offline);
        tb32::WatchRefusedCreates(vm, tb32_fixes_dex, FixesDexSize());
    }
}

void* LoadLibrary(const char* path_c, int /*flag*/, const char* search_paths) {
    const std::lock_guard lock(g_mutex);
    std::string path = path_c;
    // A bare name (System.loadLibrary of a library that is not in the app's folder): try the namespace paths.
    if (path.find('/') == std::string::npos && search_paths != nullptr) {
        std::string paths = search_paths;
        std::size_t start = 0;
        while (start <= paths.size()) {
            const std::size_t end = paths.find(':', start);
            const std::string dir = paths.substr(start, end == std::string::npos ? std::string::npos : end - start);
            const std::string candidate = dir + "/" + path;
            if (!dir.empty() && dir.find("!/") == std::string::npos && access(candidate.c_str(), R_OK) == 0) {
                path = candidate;
                break;
            }
            if (end == std::string::npos) {
                break;
            }
            start = end + 1;
        }
    }
    JNIEnv* env = CurrentEnv();
    if (env == nullptr) {
        SetError("no JNIEnv on this thread for " + path);
        return nullptr;
    }
    const std::string apk = ApkOf(path);
    auto* handle = new LibraryHandle;
    handle->path = path;
    handle->name = FileName(path);
    // A 64-bit platform library asked for in an arm namespace: the Java side runs on the 64-bit ART and
    // names /system/lib64 when it asks VMRuntime.is64Bit() (WebView's libwebviewchromium_plat_support.so).
    if (IsAarch64Elf(path)) {
        handle->host = dlopen(path.c_str(), RTLD_NOW);
        if (handle->host == nullptr) {
            const char* why = dlerror();
            SetError("native " + path + ": " + (why != nullptr ? why : "no reason"));
            delete handle;
            return nullptr;
        }
        RT_LOG("loadLibrary: %s is arm64, runs natively", path.c_str());
        handle->from_apk = false;
        return handle;
    }
    if (!apk.empty() && !IsOwnApk(apk)) {
        handle->host = LoadArm64Twin(path, apk);
        if (handle->host == nullptr) {
            delete handle;
            return nullptr;
        }
        handle->from_apk = false;
        return handle;
    }
    // A file outside the app's lib folder, one the app unpacked itself: the world has the app's own APK all the
    // same. It may be the first library the app loads (Asphalt 8's installer: temp/<random>/libasphalt8.so).
    const std::string own = !apk.empty() ? apk : g_container == nullptr ? OwnApkIn(search_paths) : g_loaded_apk;
    if (own.empty()) {
        SetError("no guest world yet for " + path + " (not an app library, and no app APK in its loader's paths)");
        delete handle;
        return nullptr;
    }
    if ((!apk.empty() || g_container == nullptr) && !SwitchedOff("debug.armbat.hardware_windows")) {
        tb32::AccelerateStartingActivities(env);
    }
    if (!EnsureContainer(env, own)) {
        delete handle;
        return nullptr;
    }
    // Any APK of the install names it: LoadApk took the splits too.
    if (Parent(own) != Parent(g_loaded_apk)) {
        SetError("a second APK in one process is not supported: " + own);
        delete handle;
        return nullptr;
    }
    // The app's own copy of one of its libraries is that library, not a second one.
    if (!apk.empty() || g_container->IsArchiveCopy(path)) {
        const std::string late = g_container->LateLibraryPath(handle->name);
        if (late.empty()) {
            handle->from_apk = true;
            return handle;
        }
        // Not open since launch: it needs a library the app only unpacks later, or what the app's Java side sets
        // first (LateLibraryPath). As the platform, it is opened now, with whatever is loaded by now, and the app
        // is told when that fails.
        RT_LOG("loadLibrary: %s was not open yet, opening %s now", handle->name.c_str(), late.c_str());
        path = late;
    }
    armbat::GuestContainer::GuestFile file;
    std::string error;
    if (!g_container->OpenGuestFile(path, &file, &error)) {
        SetError("guest dlopen failed: " + error);
        delete handle;
        return nullptr;
    }
    handle->from_apk = false;
    handle->on_load = file.on_load;
    handle->exports = std::move(file.exports);
    return handle;
}

void* GetTrampoline(void* handle, const char* name, const char* shorty, uint32_t /*len*/, int /*call_type*/) {
    if (handle == nullptr || name == nullptr) {
        return nullptr;
    }
    auto* library = static_cast<LibraryHandle*>(handle);
    if (library->host != nullptr) {
        // Native code: ART calls the symbol itself, JNI_OnLoad included.
        void* symbol = dlsym(library->host, name);
        if (symbol == nullptr) {
            RT_WARN("getTrampoline: %s not in the arm64 twin of %s", name, library->name.c_str());
        }
        return symbol;
    }
    if (strcmp(name, "JNI_OnLoad") == 0) {
        // ART calls the answer at once, on this thread (JavaVMExt::LoadNativeLibrary).
        t_pending_on_load = library;
        return reinterpret_cast<void*>(&HostJniOnLoad);
    }
    if (shorty == nullptr && strncmp(name, "Java_", 5) != 0) {
        // android.app.NativeActivity's entry point: it calls the answer with its own ANativeActivity.
        g_activity_entry = name;
        return reinterpret_cast<void*>(&HostNativeActivityOnCreate);
    }
    // Java_* methods were bound with RegisterNatives at JNI_OnLoad time; a lookup here is a method that was
    // not (class missing then). Lazy trampolines are Phase 2.
    // The loader again: Android drops an app's log lines past 300 at once, and the line above is among them.
    RT_WARN("getTrampoline: %s in %s not bound by RegisterExports (class loader of %s)", name, library->name.c_str(),
            g_loader_from.c_str());
    return nullptr;
}

const char* GetError() {
    return g_error.c_str();
}

}  // namespace

extern "C" __attribute__((visibility("default"))) const Tb32RuntimeV1 tb32_runtime_v1 = {
    2, &Initialize, &LoadLibrary, &GetTrampoline, &GetError, &BeforeAppCode,
};
