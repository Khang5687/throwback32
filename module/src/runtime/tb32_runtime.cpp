// Throwback32 file, GPL-3.0-or-later; see LICENSE.
// libtb32_runtime.so: the translator behind libtb32nb.so, dlopened only in an app child of Throwback32's zygote.
//
// It runs the container's guest world (GuestContainer: Android 7 guest bionic + Dynarmic) inside the real app
// process. The app's own APK is the "archive": its ARMv7 libraries are mapped with LoadApk, its Java_* exports
// are registered on its classes with JniBridge (host arm64 trampolines), and its JNI_OnLoad runs when ART asks
// for it. Log tags: tb32nb (this glue) and Armbat (the runtime).
#include <jni.h>

#include <android/dlext.h>
#include <android/log.h>
#include <dirent.h>
#include <dlfcn.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <exception>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "armbat/guest_container.h"
#include "armbat/guest_signal.h"
#include "armbat/guest_stdio.h"
#include "armbat/jni_bridge.h"
#include "armbat/log.h"

#include "../nb/native_bridge_abi.h"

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
// the fallback when no Java_* export names a class the library's own loader knows (LibraryClassLoader).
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

// The class loader of the library ART is loading. ART runs JNI_OnLoad inside Runtime.nativeLoad with the
// library's loader as the thread's class-loader override, and JNI FindClass answers through it there. So the
// first class a Java_* export names that FindClass resolves to a non-boot class tells us the loader. Must run
// inside HostJniOnLoad. `from` names the class that was used.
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
                return nullptr;
            }
            std::string name;
            for (std::size_t i = 0; i < split; ++i) {
                name += (i != 0 ? "/" : "") + parts[i];
            }
            jclass type = env->FindClass(name.c_str());
            if (type == nullptr) {
                ClearException(env);
                continue;
            }
            jobject loader = env->CallObjectMethod(type, get_loader);
            ClearException(env);
            env->DeleteLocalRef(type);
            if (loader != nullptr) {
                *from = name;
                return loader;
            }
            break;  // a boot class: try the next export
        }
    }
    return nullptr;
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

bool EnsureContainer(JNIEnv* env, const std::string& apk) {
    if (g_container != nullptr) {
        return true;
    }
    armbat::SetStdioSink(armbat::LineLogSink());
    // The app runs as itself here, with no crash watcher: a guest crash must reach the platform as a crash
    // (tombstone, ActivityManager's crash handling), or Android relaunches the top app after the SIGKILL.
    armbat::SetGuestFatalAbort(true);
    auto* container = new armbat::GuestContainer();
    // The app's real data dir is the guest's /data/data/<package>; the real shared storage is the guest's
    // /sdcard (empty shared root: no remapping). Must come before Start, which builds the path mapper.
    container->SetGuestStorage(g_data_dir, std::string(), g_package, std::string());
    // The installer's lib/arm next to base.apk: the guest's full-path dlopen of an app library must reach
    // the copy the container loads, not a second instance (see SetNativeLibraryDir).
    container->SetNativeLibraryDir(Parent(apk) + "/lib/arm");
    std::string error;
    try {
        if (!container->Start(&error)) {
            SetError("guest start failed: " + error);
            delete container;
            return false;
        }
        const std::uint32_t target_sdk = TargetSdk(env);
        const std::vector<std::string> splits = SplitsOf(apk);
        RT_LOG("LoadApk: %s target_sdk=%u splits=%zu cache=%s", apk.c_str(), target_sdk, splits.size(),
               g_cache_dir.c_str());
        const std::string report = container->LoadApk(apk, g_cache_dir, target_sdk, &error, splits);
        ARMBAT_LOG_TEXT(armbat::LogLevel::Info, "Armbat", report);
        if (!error.empty()) {
            RT_WARN("LoadApk reported: %s", error.c_str());
        }
    } catch (const std::exception& failure) {
        SetError(std::string("guest start threw: ") + failure.what());
        delete container;
        return false;
    }
    container->Jni().DropGuestException("after LoadApk");
    g_container = container;
    g_loaded_apk = apk;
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
    RT_LOG("runtime initialize: data=%s package=%s", g_data_dir.c_str(), g_package.c_str());
    return true;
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
    if (!apk.empty()) {
        if (!EnsureContainer(env, apk)) {
            delete handle;
            return nullptr;
        }
        if (apk != g_loaded_apk) {
            SetError("a second APK in one process is not supported: " + apk);
            delete handle;
            return nullptr;
        }
        handle->from_apk = true;
        return handle;
    }
    // A file outside the app's lib folder: needs a running world (started by a library of the app itself).
    if (g_container == nullptr) {
        SetError("no guest world yet for " + path + " (not an app library)");
        delete handle;
        return nullptr;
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

void* GetTrampoline(void* handle, const char* name, const char* /*shorty*/, uint32_t /*len*/,
                    int /*call_type*/) {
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
    // Java_* methods were bound with RegisterNatives at JNI_OnLoad time; a lookup here is a method that was
    // not (class missing then). Lazy trampolines are Phase 2.
    RT_WARN("getTrampoline: %s in %s not bound by RegisterExports", name, library->name.c_str());
    return nullptr;
}

const char* GetError() {
    return g_error.c_str();
}

}  // namespace

extern "C" __attribute__((visibility("default"))) const Tb32RuntimeV1 tb32_runtime_v1 = {
    1, &Initialize, &LoadLibrary, &GetTrampoline, &GetError,
};
