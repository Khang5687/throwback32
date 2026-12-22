// Throwback32 file, GPL-3.0-or-later; see LICENSE. The table layout follows AOSP's nativebridge/native_bridge.h
// (Apache-2.0; LICENSE, NOTICE).
// The native bridge interface ART calls, as libnativebridge (art/libnativebridge, Android 16) lays it out.
// Only the layout matters: libnativebridge reads this table by offset from the "NativeBridgeItf" symbol.
#pragma once

#include <jni.h>
#include <signal.h>
#include <stdint.h>

extern "C" {

struct native_bridge_namespace_t;

enum Tb32JniCallType : int {
    kTb32JniCallTypeRegular = 1,
    kTb32JniCallTypeCriticalNative = 2,
};

// ART's side: method shorty lookups. The bridge never needs them (the shorty comes with each call).
struct NativeBridgeRuntimeCallbacks {
    const char* (*getMethodShorty)(JNIEnv* env, jmethodID mid);
    uint32_t (*getNativeMethodCount)(JNIEnv* env, jclass clazz);
    uint32_t (*getNativeMethods)(JNIEnv* env, jclass clazz, JNINativeMethod* methods,
                                 uint32_t method_count);
};

// Values libnativebridge writes into android.os.Build and os.arch for the bridged app.
struct NativeBridgeRuntimeValues {
    const char* os_arch;
    const char* cpu_abi;
    const char* cpu_abi2;
    const char** supported_abis;
    int32_t abi_count;
};

typedef bool (*NativeBridgeSignalHandlerFn)(int, siginfo_t*, void*);

struct NativeBridgeCallbacks {
    uint32_t version;
    // v1
    bool (*initialize)(const NativeBridgeRuntimeCallbacks* runtime_cbs, const char* private_dir,
                       const char* instruction_set);
    void* (*loadLibrary)(const char* libpath, int flag);
    void* (*getTrampoline)(void* handle, const char* name, const char* shorty, uint32_t len);
    bool (*isSupported)(const char* libpath);
    const NativeBridgeRuntimeValues* (*getAppEnv)(const char* instruction_set);
    // v2
    bool (*isCompatibleWith)(uint32_t bridge_version);
    NativeBridgeSignalHandlerFn (*getSignalHandler)(int signal);
    // v3
    int (*unloadLibrary)(void* handle);
    const char* (*getError)();
    bool (*isPathSupported)(const char* library_path);
    bool (*unused_initAnonymousNamespace)(const char*, const char*);
    native_bridge_namespace_t* (*createNamespace)(const char* name, const char* ld_library_path,
                                                  const char* default_library_path, uint64_t type,
                                                  const char* permitted_when_isolated_path,
                                                  native_bridge_namespace_t* parent_ns);
    bool (*linkNamespaces)(native_bridge_namespace_t* from, native_bridge_namespace_t* to,
                           const char* shared_libs_sonames);
    void* (*loadLibraryExt)(const char* libpath, int flag, native_bridge_namespace_t* ns);
    // v4
    native_bridge_namespace_t* (*getVendorNamespace)();
    // v5
    native_bridge_namespace_t* (*getExportedNamespace)(const char* name);
    // v6
    void (*preZygoteFork)();
    // v7
    void* (*getTrampolineWithJNICallType)(void* handle, const char* name, const char* shorty,
                                          uint32_t len, Tb32JniCallType jni_call_type);
    void* (*getTrampolineForFunctionPointer)(const void* method, const char* shorty, uint32_t len,
                                             Tb32JniCallType jni_call_type);
    // v8
    bool (*isNativeBridgeFunctionPointer)(const void* method);
};

}  // extern "C"

// The table libtb32_runtime.so exports as "tb32_runtime_v1". libtb32nb.so dlopens the runtime only in an
// app child, never in the zygote.
struct Tb32RuntimeV1 {
    uint32_t version;  // 2
    bool (*initialize)(const char* private_dir, const char* instruction_set);
    void* (*load_library)(const char* path, int flag, const char* search_paths);
    void* (*get_trampoline)(void* handle, const char* name, const char* shorty, uint32_t len,
                            int call_type);
    const char* (*get_error)();
    // The app's class loader is being made: none of its code has run yet. Called once, on that thread.
    void (*before_app_code)();
};
