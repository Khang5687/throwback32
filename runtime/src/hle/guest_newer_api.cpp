// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// Platform calls newer than API 24 that the container answers with the phone's
// own libraries: thermal status, SurfaceTexture, shared memory and hardware
// buffers that come from Java, the process network, socket tags, permission
// checks, file descriptors, async trace sections, sync files, and the guest's
// Java VM. The calls it does not offer are in guest_api_errors.cpp. The host
// build has no phone behind it and leaves the file out.

#if !defined(ARMBAT_HOST_BUILD)

#include "armbat/guest_newer_api.h"

#include <android/configuration.h>
#include <android/hardware_buffer_jni.h>
#include <android/multinetwork.h>
#include <android/native_window_jni.h>
#include <android/permission_manager.h>
#include <android/sharedmem_jni.h>
#include <android/surface_texture.h>
#include <android/surface_texture_jni.h>
#include <android/thermal.h>
#include <android/trace.h>
#include <jni.h>
#include <linux/sync_file.h>
#include <sys/ioctl.h>

#include <dlfcn.h>
#include <unistd.h>

#include <cerrno>
#include <cstdint>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <string>
#include <tuple>
#include <vector>

#include "armbat/guest_kernel.h"
#include "armbat/handles.h"
#include "armbat/hardware_buffer.h"
#include "armbat/hle.h"
#include "armbat/jni_bridge.h"
#include "armbat/log.h"

namespace armbat {
namespace {

constexpr char kTag[] = "Armbat";

void Fail(HleCall& call, int error, std::uint32_t answer) {
    const auto value = static_cast<std::uint32_t>(error);
    call.CopyOut(call.ErrnoCell(), &value, sizeof(value));
    call.Return(answer);
}

void FailErrno(HleCall& call, int error) { Fail(call, error, static_cast<std::uint32_t>(-1)); }

// A function of one of the phone's libraries that this one does not link, or
// null on a phone without it.
template <typename Function>
Function HostFunction(const char* library, const char* name) {
    void* handle = ::dlopen(library, RTLD_NOW | RTLD_LOCAL);
    return handle != nullptr ? reinterpret_cast<Function>(::dlsym(handle, name)) : nullptr;
}

// A host call that answers 0, or -1 with errno.
void ReturnErrno(HleCall& call, int result) {
    if (result != 0) {
        FailErrno(call, errno);
        return;
    }
    call.Return(0);
}

void ReturnFloatBits(HleCall& call, float value) {
    std::uint32_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    call.Return(bits);
}

// The JNIEnv of this thread and the Java object behind a guest reference.
struct JavaObject {
    JniBridge* bridge = CurrentJniBridge();
    JNIEnv* jni = bridge != nullptr ? bridge->HostEnvironment() : nullptr;
    jobject object = nullptr;

    explicit JavaObject(std::uint32_t reference) {
        if (jni != nullptr && reference != 0) {
            object = bridge->ResolveGuestObject(reference);
        }
    }
};

// ---- thermal (API 30) ----------------------------------------------------------

struct ThermalListener {
    std::uint32_t callback;
    std::uint32_t data;
};

std::mutex g_thermal_mutex;
std::map<std::tuple<std::uint32_t, std::uint32_t, std::uint32_t>, ThermalListener*>
    g_thermal_listeners;

// Runs on a binder thread, which borrows a guest context.
void HostThermalStatus(void* cookie, AThermalStatus status) {
    ThermalListener listener{};
    {
        const std::lock_guard lock(g_thermal_mutex);
        for (const auto& entry : g_thermal_listeners) {
            if (entry.second == cookie) {
                listener = *entry.second;
            }
        }
    }
    if (listener.callback == 0) {
        return;  // unregistered meanwhile
    }
    JniBridge* bridge = CurrentJniBridge();
    std::uint32_t ignored = 0;
    if (bridge == nullptr ||
        !bridge->CallGuest(listener.callback,
                           {listener.data, static_cast<std::uint32_t>(status)}, &ignored)) {
        ARMBAT_LOG_WARN(kTag, "thermal: no guest context for callback 0x%08x", listener.callback);
    }
}

AThermalManager* Thermal(HleCall& call) {
    return static_cast<AThermalManager*>(LookupHostHandle(call.Arg(0)));
}

void RegisterThermal(HleRegistry& registry) {
    registry.Add("AThermal_acquireManager", [](HleCall& call) {
        call.Return(RegisterHostHandle(AThermal_acquireManager()));
    });
    // The platform's manager is freed with its last holder and would leave the
    // handle dangling; the listeners are the guest's to unregister, as on a
    // device. One manager per process stays.
    registry.Add("AThermal_releaseManager", [](HleCall&) {});
    registry.Add("AThermal_getCurrentThermalStatus", [](HleCall& call) {
        AThermalManager* manager = Thermal(call);
        call.Return(static_cast<std::uint32_t>(
            manager != nullptr ? AThermal_getCurrentThermalStatus(manager) : ATHERMAL_STATUS_ERROR));
    });
    registry.Add("AThermal_getThermalHeadroom", [](HleCall& call) {
        AThermalManager* manager = Thermal(call);
        ReturnFloatBits(call, manager != nullptr
                                  ? AThermal_getThermalHeadroom(manager, static_cast<int>(call.Arg(1)))
                                  : __builtin_nanf(""));
    });
    registry.Add("AThermal_registerThermalStatusListener", [](HleCall& call) {
        AThermalManager* manager = Thermal(call);
        const auto key = std::make_tuple(call.Arg(0), call.Arg(1), call.Arg(2));
        if (manager == nullptr || call.Arg(1) == 0) {
            call.Return(EINVAL);
            return;
        }
        auto* listener = new ThermalListener{call.Arg(1), call.Arg(2)};
        {
            const std::lock_guard lock(g_thermal_mutex);
            if (!g_thermal_listeners.emplace(key, listener).second) {
                delete listener;
                call.Return(EINVAL);  // registered already, as on the platform
                return;
            }
        }
        const int result = AThermal_registerThermalStatusListener(manager, HostThermalStatus, listener);
        if (result != 0) {
            const std::lock_guard lock(g_thermal_mutex);
            g_thermal_listeners.erase(key);
            delete listener;
        }
        call.Return(static_cast<std::uint32_t>(result));
    });
    registry.Add("AThermal_unregisterThermalStatusListener", [](HleCall& call) {
        AThermalManager* manager = Thermal(call);
        ThermalListener* listener = nullptr;
        {
            const std::lock_guard lock(g_thermal_mutex);
            const auto found = g_thermal_listeners.find(
                std::make_tuple(call.Arg(0), call.Arg(1), call.Arg(2)));
            if (found != g_thermal_listeners.end()) {
                listener = found->second;
                g_thermal_listeners.erase(found);
            }
        }
        if (manager == nullptr || listener == nullptr) {
            call.Return(EINVAL);
            return;
        }
        const int result = AThermal_unregisterThermalStatusListener(manager, HostThermalStatus, listener);
        delete listener;
        call.Return(static_cast<std::uint32_t>(result));
    });
}

// ---- SurfaceTexture (API 28) ---------------------------------------------------

// A guest reference and the platform's object, one of each per
// ASurfaceTexture_fromSurfaceTexture.
std::mutex g_texture_mutex;
std::map<std::uint32_t, ASurfaceTexture*> g_textures;
std::uint32_t g_next_texture = 0x0EB00001u;

ASurfaceTexture* Texture(HleCall& call) {
    const std::lock_guard lock(g_texture_mutex);
    const auto found = g_textures.find(call.Arg(0));
    return found != g_textures.end() ? found->second : nullptr;
}

void RegisterSurfaceTexture(HleRegistry& registry) {
    registry.Add("ASurfaceTexture_fromSurfaceTexture", [](HleCall& call) {
        const JavaObject java(call.Arg(1));
        ASurfaceTexture* texture =
            java.object != nullptr ? ASurfaceTexture_fromSurfaceTexture(java.jni, java.object) : nullptr;
        if (texture == nullptr) {
            call.Return(0);
            return;
        }
        const std::lock_guard lock(g_texture_mutex);
        const std::uint32_t handle = g_next_texture++;
        g_textures.emplace(handle, texture);
        call.Return(handle);
    });
    registry.Add("ASurfaceTexture_release", [](HleCall& call) {
        ASurfaceTexture* texture = nullptr;
        {
            const std::lock_guard lock(g_texture_mutex);
            const auto found = g_textures.find(call.Arg(0));
            if (found != g_textures.end()) {
                texture = found->second;
                g_textures.erase(found);
            }
        }
        if (texture != nullptr) {
            ASurfaceTexture_release(texture);
        }
    });
    registry.Add("ASurfaceTexture_acquireANativeWindow", [](HleCall& call) {
        ASurfaceTexture* texture = Texture(call);
        call.Return(texture != nullptr
                        ? RegisterHostHandle(ASurfaceTexture_acquireANativeWindow(texture))
                        : 0);
    });
    // libandroid had this call up to API 13: the window of a Java SurfaceTexture.
    registry.Add("ANativeWindow_fromSurfaceTexture", [](HleCall& call) {
        const JavaObject java(call.Arg(1));
        ASurfaceTexture* texture =
            java.object != nullptr ? ASurfaceTexture_fromSurfaceTexture(java.jni, java.object) : nullptr;
        ANativeWindow* window =
            texture != nullptr ? ASurfaceTexture_acquireANativeWindow(texture) : nullptr;
        if (texture != nullptr) {
            ASurfaceTexture_release(texture);
        }
        call.Return(window != nullptr ? RegisterHostHandle(window) : 0);
    });
    registry.Add("ASurfaceTexture_attachToGLContext", [](HleCall& call) {
        ASurfaceTexture* texture = Texture(call);
        call.Return(static_cast<std::uint32_t>(
            texture != nullptr ? ASurfaceTexture_attachToGLContext(texture, call.Arg(1)) : -EINVAL));
    });
    registry.Add("ASurfaceTexture_detachFromGLContext", [](HleCall& call) {
        ASurfaceTexture* texture = Texture(call);
        call.Return(static_cast<std::uint32_t>(
            texture != nullptr ? ASurfaceTexture_detachFromGLContext(texture) : -EINVAL));
    });
    registry.Add("ASurfaceTexture_updateTexImage", [](HleCall& call) {
        ASurfaceTexture* texture = Texture(call);
        call.Return(static_cast<std::uint32_t>(
            texture != nullptr ? ASurfaceTexture_updateTexImage(texture) : -EINVAL));
    });
    registry.Add("ASurfaceTexture_getTransformMatrix", [](HleCall& call) {
        float matrix[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
        if (ASurfaceTexture* texture = Texture(call); texture != nullptr) {
            ASurfaceTexture_getTransformMatrix(texture, matrix);
        }
        call.CopyOut(call.Arg(1), matrix, sizeof(matrix));
    });
    registry.Add("ASurfaceTexture_getTimestamp", [](HleCall& call) {
        ASurfaceTexture* texture = Texture(call);
        const auto time =
            static_cast<std::uint64_t>(texture != nullptr ? ASurfaceTexture_getTimestamp(texture) : 0);
        call.ReturnPair(static_cast<std::uint32_t>(time), static_cast<std::uint32_t>(time >> 32));
    });
}

// ---- objects that come from Java -----------------------------------------------

void RegisterJavaObjects(HleRegistry& registry) {
    registry.Add("ASharedMemory_dupFromJava", [](HleCall& call) {
        const JavaObject java(call.Arg(1));
        const int fd = java.object != nullptr ? ASharedMemory_dupFromJava(java.jni, java.object) : -1;
        if (fd >= 0 && CurrentGuestKernel() != nullptr) {
            CurrentGuestKernel()->RegisterGuestFd(fd);
        }
        call.Return(static_cast<std::uint32_t>(fd));
    });
    // The platform takes no reference here: the Java object holds the buffer and
    // the guest calls acquire for more. Its life is not visible from here, so
    // the container's references go to the latest buffers.
    registry.Add("AHardwareBuffer_fromHardwareBuffer", [](HleCall& call) {
        const JavaObject java(call.Arg(1));
        AHardwareBuffer* buffer =
            java.object != nullptr ? AHardwareBuffer_fromHardwareBuffer(java.jni, java.object) : nullptr;
        bool first = false;
        const std::uint32_t handle = BorrowHostHardwareBuffer(buffer, &first);
        if (first) {
            constexpr std::size_t kKept = 32;
            static std::mutex mutex;
            static std::deque<std::uint32_t> borrowed;
            const std::lock_guard lock(mutex);
            borrowed.push_back(handle);
            if (borrowed.size() > kKept) {
                ReturnBorrowedHardwareBuffer(borrowed.front());
                borrowed.pop_front();
            }
        }
        call.Return(handle);
    });
    registry.Add("AHardwareBuffer_toHardwareBuffer", [](HleCall& call) {
        const JavaObject java(0);
        AHardwareBuffer* buffer = HostHardwareBuffer(call.Arg(1));
        jobject object = java.jni != nullptr && buffer != nullptr
                             ? AHardwareBuffer_toHardwareBuffer(java.jni, buffer)
                             : nullptr;
        call.Return(object != nullptr ? java.bridge->GuestObject(java.jni, object) : 0);
    });

    // java.io.FileDescriptor (API 31, libnativehelper).
    registry.Add("AFileDescriptor_create", [](HleCall& call) {
        static const auto create =
            HostFunction<jobject (*)(JNIEnv*)>("libnativehelper.so", "AFileDescriptor_create");
        const JavaObject java(0);
        jobject object = java.jni != nullptr && create != nullptr ? create(java.jni) : nullptr;
        call.Return(object != nullptr ? java.bridge->GuestObject(java.jni, object) : 0);
    });
    registry.Add("AFileDescriptor_getFd", [](HleCall& call) {
        static const auto get =
            HostFunction<int (*)(JNIEnv*, jobject)>("libnativehelper.so", "AFileDescriptor_getFd");
        const JavaObject java(call.Arg(1));
        call.Return(static_cast<std::uint32_t>(
            java.object != nullptr && get != nullptr ? get(java.jni, java.object) : -1));
    });
    registry.Add("AFileDescriptor_setFd", [](HleCall& call) {
        static const auto set = HostFunction<void (*)(JNIEnv*, jobject, int)>(
            "libnativehelper.so", "AFileDescriptor_setFd");
        const JavaObject java(call.Arg(1));
        if (java.object != nullptr && set != nullptr) {
            set(java.jni, java.object, static_cast<int>(call.Arg(2)));
        }
    });

    // The one Java VM of the process is the guest's view of it.
    registry.Add("JNI_GetCreatedJavaVMs", [](HleCall& call) {
        JniBridge* bridge = CurrentJniBridge();
        const std::uint32_t vm = bridge != nullptr ? bridge->GuestVm() : 0;
        const std::uint32_t count = vm != 0 ? 1 : 0;
        if (count != 0 && static_cast<std::int32_t>(call.Arg(1)) > 0) {
            call.CopyOut(call.Arg(0), &vm, sizeof(vm));
        }
        if (call.Arg(2) != 0) {
            call.CopyOut(call.Arg(2), &count, sizeof(count));
        }
        call.Return(JNI_OK);
    });
    for (const char* name : {"JNI_CreateJavaVM", "JNI_GetDefaultJavaVMInitArgs"}) {
        registry.Add(name, [](HleCall& call) { call.Return(static_cast<std::uint32_t>(JNI_ERR)); });
    }

    // ADATASPACE_UNKNOWN is the platform's answer for a bitmap with no color
    // space and for a failed query.
    registry.Add("AndroidBitmap_getDataSpace", [](HleCall& call) {
        static const auto get = HostFunction<std::int32_t (*)(JNIEnv*, jobject)>(
            "libjnigraphics.so", "AndroidBitmap_getDataSpace");
        const JavaObject java(call.Arg(1));
        call.Return(static_cast<std::uint32_t>(
            java.object != nullptr && get != nullptr ? get(java.jni, java.object) : 0));
    });
}

// ---- network, permissions, trace -----------------------------------------------

void RegisterSystem(HleRegistry& registry) {
    // The guest is the whole process as far as the platform can tell, so its
    // default network is the process's. net_handle_t is 64-bit: r0:r1.
    const auto set_network = [&registry](const char* name, int (*set)(net_handle_t)) {
        registry.Add(name, [set](HleCall& call) {
            ReturnErrno(call, set((static_cast<std::uint64_t>(call.Arg(1)) << 32) | call.Arg(0)));
        });
    };
    set_network("android_setprocnetwork", android_setprocnetwork);
    set_network("android_setprocdns", android_setprocdns);
    const auto get_network = [&registry](const char* name, int (*get)(net_handle_t*)) {
        registry.Add(name, [get](HleCall& call) {
            net_handle_t network = 0;
            if (get(&network) != 0) {
                FailErrno(call, errno);
                return;
            }
            if (!call.CopyOut(call.Arg(0), &network, sizeof(network))) {
                FailErrno(call, EFAULT);
                return;
            }
            call.Return(0);
        });
    };
    get_network("android_getprocnetwork", android_getprocnetwork);
    get_network("android_getprocdns", android_getprocdns);

    // Socket tags (API 33): an older phone has no such call.
    registry.Add("android_tag_socket_with_uid", [](HleCall& call) {
        static const auto tag = HostFunction<int (*)(int, std::uint32_t, uid_t)>(
            "libandroid.so", "android_tag_socket_with_uid");
        call.Return(static_cast<std::uint32_t>(
            tag != nullptr ? tag(static_cast<int>(call.Arg(0)), call.Arg(1), call.Arg(2)) : -ENOSYS));
    });
    registry.Add("android_tag_socket", [](HleCall& call) {
        static const auto tag =
            HostFunction<int (*)(int, std::uint32_t)>("libandroid.so", "android_tag_socket");
        call.Return(static_cast<std::uint32_t>(
            tag != nullptr ? tag(static_cast<int>(call.Arg(0)), call.Arg(1)) : -ENOSYS));
    });
    registry.Add("android_untag_socket", [](HleCall& call) {
        static const auto untag = HostFunction<int (*)(int)>("libandroid.so", "android_untag_socket");
        call.Return(static_cast<std::uint32_t>(
            untag != nullptr ? untag(static_cast<int>(call.Arg(0))) : -ENOSYS));
    });

    // No guest thread runs a binder transaction; outside one the platform
    // answers the process's own ids.
    registry.Add("AIBinder_getCallingPid",
                 [](HleCall& call) { call.Return(static_cast<std::uint32_t>(::getpid())); });
    registry.Add("AIBinder_getCallingUid",
                 [](HleCall& call) { call.Return(static_cast<std::uint32_t>(::getuid())); });

    // API 34: what the window's buffers have when nobody sets a data space.
    registry.Add("ANativeWindow_getBuffersDefaultDataSpace", [](HleCall& call) {
        static const auto get = HostFunction<std::int32_t (*)(ANativeWindow*)>(
            "libnativewindow.so", "ANativeWindow_getBuffersDefaultDataSpace");
        auto* window = static_cast<ANativeWindow*>(LookupHostHandle(call.Arg(0)));
        call.Return(static_cast<std::uint32_t>(window == nullptr ? -EINVAL
                                               : get != nullptr  ? get(window)
                                                                 : 0));  // ADATASPACE_UNKNOWN
    });
    registry.Add("AConfiguration_getScreenRound",
                 [](HleCall& call) { call.Return(ACONFIGURATION_SCREENROUND_NO); });

    registry.Add("APermissionManager_checkPermission", [](HleCall& call) {
        std::string permission;
        std::int32_t result = PERMISSION_MANAGER_PERMISSION_DENIED;
        const std::int32_t status =
            call.ReadCString(call.Arg(0), permission, 1024)
                ? APermissionManager_checkPermission(permission.c_str(),
                                                     static_cast<pid_t>(call.Arg(1)), call.Arg(2),
                                                     &result)
                : PERMISSION_MANAGER_STATUS_ERROR_UNKNOWN;
        call.CopyOut(call.Arg(3), &result, sizeof(result));
        call.Return(static_cast<std::uint32_t>(status));
    });

    const auto section = [&registry](const char* name, void (*trace)(const char*, std::int32_t)) {
        registry.Add(name, [trace](HleCall& call) {
            std::string label;
            if (ATrace_isEnabled() && call.ReadCString(call.Arg(0), label, 1024)) {
                trace(label.c_str(), static_cast<std::int32_t>(call.Arg(1)));
            }
        });
    };
    section("ATrace_beginAsyncSection", ATrace_beginAsyncSection);
    section("ATrace_endAsyncSection", ATrace_endAsyncSection);
    // (name, int64_t value): the value is in r2:r3.
    registry.Add("ATrace_setCounter", [](HleCall& call) {
        std::string label;
        if (ATrace_isEnabled() && call.ReadCString(call.Arg(0), label, 1024)) {
            ATrace_setCounter(label.c_str(),
                              static_cast<std::int64_t>(
                                  (static_cast<std::uint64_t>(call.Arg(3)) << 32) | call.Arg(2)));
        }
    });
}

// ---- libsync (API 26) ----------------------------------------------------------

// The two ioctls behind libsync, whose structs are the same in a 32-bit
// process: sync_fence_info is a 64-bit field there too.
void RegisterSync(HleRegistry& registry) {
    registry.Add("sync_merge", [](HleCall& call) {
        std::string name;
        call.ReadCString(call.Arg(0), name, 256);
        struct sync_merge_data data {};
        name.copy(data.name, sizeof(data.name) - 1);
        data.fd2 = static_cast<int>(call.Arg(2));
        if (::ioctl(static_cast<int>(call.Arg(1)), SYNC_IOC_MERGE, &data) < 0) {
            FailErrno(call, errno);
            return;
        }
        if (CurrentGuestKernel() != nullptr) {
            CurrentGuestKernel()->RegisterGuestFd(data.fence);
        }
        call.Return(static_cast<std::uint32_t>(data.fence));
    });
    registry.Add("sync_file_info", [&registry](HleCall& call) {
        const int fd = static_cast<int>(call.Arg(0));
        struct sync_file_info info {};
        if (::ioctl(fd, SYNC_IOC_FILE_INFO, &info) < 0) {
            Fail(call, errno, 0);
            return;
        }
        std::vector<struct sync_fence_info> fences(info.num_fences);
        if (!fences.empty()) {
            info.sync_fence_info = reinterpret_cast<std::uintptr_t>(fences.data());
            if (::ioctl(fd, SYNC_IOC_FILE_INFO, &info) < 0) {
                Fail(call, errno, 0);
                return;
            }
        }
        const auto fence_bytes =
            static_cast<std::uint32_t>(fences.size() * sizeof(struct sync_fence_info));
        const std::uint32_t block = registry.AllocateData(sizeof(info) + fence_bytes);
        if (block == 0) {
            Fail(call, ENOMEM, 0);
            return;
        }
        info.sync_fence_info = fences.empty() ? 0 : block + sizeof(info);
        call.CopyOut(block, &info, sizeof(info));
        if (!fences.empty()) {
            call.CopyOut(block + sizeof(info), fences.data(), fence_bytes);
        }
        call.Return(block);
    });
    registry.Add("sync_file_info_free", [&registry](HleCall& call) {
        if (call.Arg(0) != 0) {
            registry.ReleaseData(call.Arg(0));
        }
    });
}

}  // namespace

void RegisterNewerApiFunctions(HleRegistry& registry) {
    RegisterThermal(registry);
    RegisterSurfaceTexture(registry);
    RegisterJavaObjects(registry);
    RegisterSystem(registry);
    RegisterSync(registry);
}

}  // namespace armbat

#endif
