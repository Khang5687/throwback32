// Throwback32 file, GPL-3.0-or-later; see LICENSE.
// libtb32nb.so: the native bridge ART loads in Throwback32's own zygote (-XX:NativeBridge=libtb32nb.so).
//
// This file is loaded into the zygote, so it does nothing at load time: no threads, no files, no allocation.
// The translator (libtb32_runtime.so) is dlopened in initialize(), which ART only calls in an app child whose
// instruction set is "arm". Without the runtime file the bridge stays a logging stub: every callback logs and
// library loads fail cleanly (the app gets UnsatisfiedLinkError), which proves the zygote plumbing alone.
//
// Log tag: tb32nb.
#include <android/log.h>
#include <dlfcn.h>
#include <errno.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "native_bridge_abi.h"

namespace {

constexpr const char* kTag = "tb32nb";
constexpr uint32_t kVersion = 8;
constexpr const char* kRuntimeName = "libtb32_runtime.so";

#define NB_LOG(...) __android_log_print(ANDROID_LOG_INFO, kTag, __VA_ARGS__)
#define NB_WARN(...) __android_log_print(ANDROID_LOG_WARN, kTag, __VA_ARGS__)

const Tb32RuntimeV1* g_runtime = nullptr;
char g_error[512] = "no error";
pthread_mutex_t g_error_lock = PTHREAD_MUTEX_INITIALIZER;

void SetError(const char* format, ...) {
    pthread_mutex_lock(&g_error_lock);
    va_list args;
    va_start(args, format);
    vsnprintf(g_error, sizeof(g_error), format, args);
    va_end(args);
    pthread_mutex_unlock(&g_error_lock);
    NB_WARN("error: %s", g_error);
}

// Bookkeeping namespaces. The guest linker inside the runtime resolves every library; these only carry the
// search paths libnativeloader gave us so loadLibraryExt can find a bare name.
struct native_bridge_namespace_store {
    char name[64];
    char* search_paths;  // default_library_path, colon separated
};

native_bridge_namespace_store g_exported[8];
int g_exported_count = 0;
pthread_mutex_t g_ns_lock = PTHREAD_MUTEX_INITIALIZER;

native_bridge_namespace_t* AsNamespace(native_bridge_namespace_store* store) {
    return reinterpret_cast<native_bridge_namespace_t*>(store);
}

native_bridge_namespace_store* FromNamespace(native_bridge_namespace_t* ns) {
    return reinterpret_cast<native_bridge_namespace_store*>(ns);
}

// One path element is ours when it is an app's 32-bit ARM library folder: the extracted
// ".../lib/arm" or the in-APK ".../base.apk!/lib/armeabi-v7a" (and "armeabi").
bool ElementIsArm(const char* begin, size_t length) {
    static const char kExtracted[] = "/lib/arm";
    const size_t extracted = sizeof(kExtracted) - 1;
    if (length >= extracted && memcmp(begin + length - extracted, kExtracted, extracted) == 0) {
        return true;
    }
    static const char kInApk[] = "!/lib/armeabi";
    const size_t in_apk = sizeof(kInApk) - 1;
    for (size_t i = 0; i + in_apk <= length; ++i) {
        if (memcmp(begin + i, kInApk, in_apk) == 0) {
            return true;
        }
    }
    return false;
}

bool PathListIsArm(const char* paths) {
    if (paths == nullptr) {
        return false;
    }
    const char* at = paths;
    while (*at != '\0') {
        const char* end = strchr(at, ':');
        const size_t length = end != nullptr ? static_cast<size_t>(end - at) : strlen(at);
        if (length > 0 && ElementIsArm(at, length)) {
            return true;
        }
        if (end == nullptr) {
            break;
        }
        at = end + 1;
    }
    return false;
}

// ---- callbacks ---------------------------------------------------------------------------------------------

bool Initialize(const NativeBridgeRuntimeCallbacks* runtime_cbs, const char* private_dir,
                const char* instruction_set) {
    NB_LOG("initialize: pid=%d private_dir=%s isa=%s runtime_cbs=%p", getpid(),
           private_dir != nullptr ? private_dir : "(null)",
           instruction_set != nullptr ? instruction_set : "(null)", runtime_cbs);
    if (instruction_set == nullptr || strcmp(instruction_set, "arm") != 0) {
        SetError("instruction set %s is not arm", instruction_set != nullptr ? instruction_set : "(null)");
        return false;
    }
    // The system namespace (this library's own) has /system/lib64, where the module puts the runtime.
    void* handle = dlopen(kRuntimeName, RTLD_NOW | RTLD_LOCAL);
    if (handle == nullptr) {
        NB_WARN("initialize: %s not loaded (%s): stub mode, every library load fails", kRuntimeName,
                dlerror());
        return true;
    }
    const auto* table = static_cast<const Tb32RuntimeV1*>(dlsym(handle, "tb32_runtime_v1"));
    if (table == nullptr || table->version != 2) {
        NB_WARN("initialize: %s has no tb32_runtime_v1 table (version 2): stub mode", kRuntimeName);
        return true;
    }
    if (!table->initialize(private_dir, instruction_set)) {
        NB_WARN("initialize: runtime refused (%s): stub mode", table->get_error());
        return true;
    }
    g_runtime = table;
    NB_LOG("initialize: runtime %s ready", kRuntimeName);
    return true;
}

void* LoadLibraryExt(const char* libpath, int flag, native_bridge_namespace_t* ns) {
    native_bridge_namespace_store* store = FromNamespace(ns);
    NB_LOG("loadLibraryExt: %s flag=0x%x ns=%s paths=%s", libpath != nullptr ? libpath : "(null)", flag,
           store != nullptr ? store->name : "(none)",
           store != nullptr && store->search_paths != nullptr ? store->search_paths : "");
    if (libpath == nullptr) {
        SetError("loadLibraryExt: null path");
        return nullptr;
    }
    if (g_runtime == nullptr) {
        SetError("Throwback32 native bridge stub: no translator loaded, cannot open %s", libpath);
        return nullptr;
    }
    void* handle = g_runtime->load_library(libpath, flag, store != nullptr ? store->search_paths : nullptr);
    if (handle == nullptr) {
        SetError("%s", g_runtime->get_error());
    }
    NB_LOG("loadLibraryExt: %s -> %p", libpath, handle);
    return handle;
}

void* LoadLibrary(const char* libpath, int flag) {
    return LoadLibraryExt(libpath, flag, nullptr);
}

void* GetTrampolineWithJniCallType(void* handle, const char* name, const char* shorty, uint32_t len,
                                   Tb32JniCallType jni_call_type) {
    void* trampoline = nullptr;
    if (g_runtime != nullptr) {
        trampoline = g_runtime->get_trampoline(handle, name, shorty, len, jni_call_type);
    }
    NB_LOG("getTrampoline: handle=%p name=%s shorty=%s type=%d -> %p", handle, name != nullptr ? name : "(null)",
           shorty != nullptr ? shorty : "(null)", static_cast<int>(jni_call_type), trampoline);
    return trampoline;
}

void* GetTrampoline(void* handle, const char* name, const char* shorty, uint32_t len) {
    return GetTrampolineWithJniCallType(handle, name, shorty, len, kTb32JniCallTypeRegular);
}

bool IsSupported(const char* libpath) {
    if (libpath == nullptr) {
        return false;
    }
    // A bare soname is not ours to claim; a full path decides by its folder.
    const char* slash = strrchr(libpath, '/');
    const bool ours = slash != nullptr && ElementIsArm(libpath, static_cast<size_t>(slash - libpath));
    NB_LOG("isSupported: %s -> %d", libpath, ours ? 1 : 0);
    return ours;
}

const NativeBridgeRuntimeValues* GetAppEnv(const char* instruction_set) {
    static const char* abis[] = {"armeabi-v7a", "armeabi"};
    static const NativeBridgeRuntimeValues values = {"armv7l", "armeabi-v7a", "armeabi", abis, 2};
    NB_LOG("getAppEnv: isa=%s -> os.arch=armv7l CPU_ABI=armeabi-v7a",
           instruction_set != nullptr ? instruction_set : "(null)");
    return &values;
}

bool IsCompatibleWith(uint32_t bridge_version) {
    return bridge_version != 0 && bridge_version <= kVersion;
}

NativeBridgeSignalHandlerFn GetSignalHandler(int /*signal*/) {
    // The runtime installs its own handlers through sigchain, as the container app does.
    return nullptr;
}

int UnloadLibrary(void* handle) {
    NB_LOG("unloadLibrary: %p (kept mapped)", handle);
    return 0;
}

const char* GetError() {
    return g_error;
}

bool IsPathSupported(const char* library_path) {
    const bool ours = PathListIsArm(library_path);
    NB_LOG("isPathSupported: %s -> %d", library_path != nullptr ? library_path : "(null)", ours ? 1 : 0);
    return ours;
}

bool UnusedInitAnonymousNamespace(const char*, const char*) {
    return true;
}

native_bridge_namespace_t* CreateNamespace(const char* name, const char* ld_library_path,
                                           const char* default_library_path, uint64_t type,
                                           const char* permitted_when_isolated_path,
                                           native_bridge_namespace_t* parent_ns) {
    auto* store = static_cast<native_bridge_namespace_store*>(calloc(1, sizeof(native_bridge_namespace_store)));
    if (store == nullptr) {
        SetError("createNamespace: out of memory");
        return nullptr;
    }
    snprintf(store->name, sizeof(store->name), "%s", name != nullptr ? name : "");
    store->search_paths = strdup(default_library_path != nullptr ? default_library_path : "");
    NB_LOG("createNamespace: %s paths=%s ld=%s type=0x%llx permitted=%s parent=%s -> %p", store->name,
           store->search_paths, ld_library_path != nullptr ? ld_library_path : "",
           static_cast<unsigned long long>(type),
           permitted_when_isolated_path != nullptr ? permitted_when_isolated_path : "",
           parent_ns != nullptr ? FromNamespace(parent_ns)->name : "(none)", store);
    // The first one is the app's own class loader (LoadedApk, on the thread that binds the app; libnativeloader
    // makes one namespace at a time, under its lock).
    static bool app_code_next = true;
    if (g_runtime != nullptr && app_code_next) {
        app_code_next = false;
        g_runtime->before_app_code();
    }
    return AsNamespace(store);
}

bool LinkNamespaces(native_bridge_namespace_t* from, native_bridge_namespace_t* to,
                    const char* shared_libs_sonames) {
    NB_LOG("linkNamespaces: %s -> %s (%zu bytes of sonames)", from != nullptr ? FromNamespace(from)->name : "(none)",
           to != nullptr ? FromNamespace(to)->name : "(default)",
           shared_libs_sonames != nullptr ? strlen(shared_libs_sonames) : 0);
    return true;
}

native_bridge_namespace_t* GetExportedNamespace(const char* name) {
    if (name == nullptr) {
        return nullptr;
    }
    pthread_mutex_lock(&g_ns_lock);
    native_bridge_namespace_store* found = nullptr;
    for (int i = 0; i < g_exported_count; ++i) {
        if (strcmp(g_exported[i].name, name) == 0) {
            found = &g_exported[i];
            break;
        }
    }
    if (found == nullptr && g_exported_count < static_cast<int>(sizeof(g_exported) / sizeof(g_exported[0]))) {
        found = &g_exported[g_exported_count++];
        snprintf(found->name, sizeof(found->name), "%s", name);
        found->search_paths = nullptr;
        NB_LOG("getExportedNamespace: %s -> %p (new)", name, found);
    }
    pthread_mutex_unlock(&g_ns_lock);
    return found != nullptr ? AsNamespace(found) : nullptr;
}

native_bridge_namespace_t* GetVendorNamespace() {
    return GetExportedNamespace("sphal");
}

void PreZygoteFork() {
    NB_LOG("preZygoteFork");
}

// RegisterNatives in a bridged namespace hands every pointer to us. The runtime registers host trampolines
// (JniBridge's arm64 stubs), so they are already callable by ART: return them unchanged.
void* GetTrampolineForFunctionPointer(const void* method, const char* shorty, uint32_t /*len*/,
                                      Tb32JniCallType jni_call_type) {
    static int logged = 0;
    if (logged < 16) {
        ++logged;
        NB_LOG("getTrampolineForFunctionPointer: %p shorty=%s type=%d -> same pointer", method,
               shorty != nullptr ? shorty : "(null)", static_cast<int>(jni_call_type));
    }
    return const_cast<void*>(method);
}

bool IsNativeBridgeFunctionPointer(const void* /*method*/) {
    return false;
}

}  // namespace

extern "C" __attribute__((visibility("default"))) NativeBridgeCallbacks NativeBridgeItf = {
    kVersion,
    &Initialize,
    &LoadLibrary,
    &GetTrampoline,
    &IsSupported,
    &GetAppEnv,
    &IsCompatibleWith,
    &GetSignalHandler,
    &UnloadLibrary,
    &GetError,
    &IsPathSupported,
    &UnusedInitAnonymousNamespace,
    &CreateNamespace,
    &LinkNamespaces,
    &LoadLibraryExt,
    &GetVendorNamespace,
    &GetExportedNamespace,
    &PreZygoteFork,
    &GetTrampolineWithJniCallType,
    &GetTrampolineForFunctionPointer,
    &IsNativeBridgeFunctionPointer,
};
