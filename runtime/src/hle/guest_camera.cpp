// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// libcamera2ndk for 32-bit guests. The guest links the libcamera2ndk shim
// generated from the NDK's API-24 stub library; every call traps here by name.
//
// What is the platform's own: the camera manager, its camera list and
// availability callbacks, each camera's characteristics, and the output
// objects a session would be built from (output targets, session outputs and
// their container), which only wrap a window.
//
// What is refused: opening a camera. Capture would need the device's state
// callbacks, sessions with their own callbacks and every capture request
// carried across, none of which is bridged, so ACameraManager_openCamera
// answers ACAMERA_ERROR_CAMERA_DISABLED (what a device whose policy turned the
// camera off answers) and hands out no device. With no device there is never a
// session or a request either, so those calls answer the platform's error for
// an invalid object. An engine that links the library for an optional camera
// feed (Godot) loads, lists the cameras and reads their facing and sizes; one
// that insists on a picture sees a disabled camera.
//
// Objects are host pointers, so the guest sees small integer handles. Metadata
// entries and the tag list are copied into HLE data cells owned by the
// metadata object and freed with it, which is the platform's lifetime for
// those pointers. A camera id list is copied whole into one guest block.

#include <camera/NdkCameraError.h>
#include <camera/NdkCameraManager.h>
#include <camera/NdkCameraMetadata.h>
#include <camera/NdkCaptureRequest.h>

#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "armbat/guest_arena.h"
#include "armbat/handles.h"
#include "armbat/hle.h"
#include "armbat/jni_bridge.h"
#include "armbat/log.h"

namespace armbat {
namespace {

constexpr char kTag[] = "Armbat";

std::uint32_t Status(camera_status_t status) {
    return static_cast<std::uint32_t>(static_cast<std::int32_t>(status));
}

struct Metadata {
    ACameraMetadata* host = nullptr;
    std::uint32_t tags = 0;                              // getAllTags' copy
    std::unordered_map<std::uint32_t, std::uint32_t> entries;  // tag -> data cell
};

std::mutex g_mutex;
HleRegistry* g_registry = nullptr;
std::uint32_t g_next_handle = 0x0EE00001u;
std::unordered_map<std::uint32_t, ACameraManager*> g_managers;
std::unordered_map<std::uint32_t, std::shared_ptr<Metadata>> g_metadata;
std::unordered_map<std::uint32_t, ACameraOutputTarget*> g_targets;
std::unordered_map<std::uint32_t, ACaptureSessionOutput*> g_outputs;
std::unordered_map<std::uint32_t, ACaptureSessionOutputContainer*> g_containers;
// guest id list block -> its size in bytes
std::unordered_map<std::uint32_t, std::uint32_t> g_id_lists;

template <typename Value>
Value FindIn(std::unordered_map<std::uint32_t, Value>& table, std::uint32_t handle) {
    const std::lock_guard lock(g_mutex);
    const auto it = table.find(handle);
    return it != table.end() ? it->second : Value{};
}

template <typename Value>
std::uint32_t InsertIn(std::unordered_map<std::uint32_t, Value>& table, Value value) {
    const std::lock_guard lock(g_mutex);
    const std::uint32_t handle = g_next_handle++;
    table[handle] = std::move(value);
    return handle;
}

template <typename Value>
Value RemoveFrom(std::unordered_map<std::uint32_t, Value>& table, std::uint32_t handle) {
    const std::lock_guard lock(g_mutex);
    const auto it = table.find(handle);
    if (it == table.end()) {
        return Value{};
    }
    Value value = std::move(it->second);
    table.erase(it);
    return value;
}

// Writes `handle` (0 on failure) to the guest's out pointer.
void WriteHandle(HleCall& call, std::uint32_t out, std::uint32_t handle) {
    if (out != 0) {
        call.CopyOut(out, &handle, sizeof(handle));
    }
}

std::uint32_t AdoptMetadata(ACameraMetadata* host) {
    auto metadata = std::make_shared<Metadata>();
    metadata->host = host;
    return InsertIn(g_metadata, std::move(metadata));
}

void FreeMetadata(Metadata& metadata) {
    if (g_registry != nullptr) {
        if (metadata.tags != 0) {
            g_registry->ReleaseData(metadata.tags);
        }
        for (const auto& [tag, cell] : metadata.entries) {
            g_registry->ReleaseData(cell);
        }
    }
    ACameraMetadata_free(metadata.host);
}

std::size_t TypeSize(std::uint8_t type) {
    switch (type) {
        case ACAMERA_TYPE_BYTE:
            return 1;
        case ACAMERA_TYPE_INT32:
        case ACAMERA_TYPE_FLOAT:
            return 4;
        case ACAMERA_TYPE_INT64:
        case ACAMERA_TYPE_DOUBLE:
        case ACAMERA_TYPE_RATIONAL:
            return 8;
        default:
            return 0;
    }
}

// ACameraMetadata_const_entry as a 32-bit guest lays it out.
struct GuestEntry {
    std::uint32_t tag;
    std::uint8_t type;
    std::uint8_t pad[3];
    std::uint32_t count;
    std::uint32_t data;
};
static_assert(sizeof(GuestEntry) == 16, "the guest layout is 32-bit");

// ---- availability callbacks ------------------------------------------------------

struct Availability {
    std::uint32_t context = 0;
    std::uint32_t available = 0;
    std::uint32_t unavailable = 0;
    ACameraManager_AvailabilityCallbacks host{};
};

// Registrations are found by id from the host callback, so a callback the
// platform delivers after an unregister finds nothing and does nothing.
std::unordered_map<std::uintptr_t, std::shared_ptr<Availability>> g_availability;
std::uintptr_t g_next_availability = 1;

void RunAvailability(void* context, const char* camera_id, bool available) {
    std::shared_ptr<Availability> registration;
    {
        const std::lock_guard lock(g_mutex);
        const auto it = g_availability.find(reinterpret_cast<std::uintptr_t>(context));
        if (it != g_availability.end()) {
            registration = it->second;
        }
    }
    const std::uint32_t callback =
        registration != nullptr ? (available ? registration->available : registration->unavailable)
                                : 0;
    if (callback == 0 || g_registry == nullptr || camera_id == nullptr) {
        return;
    }
    const std::size_t length = std::strlen(camera_id) + 1;
    const std::uint32_t cell = g_registry->AllocateData(static_cast<std::uint32_t>(length));
    if (cell == 0) {
        return;
    }
    std::memcpy(g_registry->Arena().Ptr(cell), camera_id, length);
    JniBridge* bridge = CurrentJniBridge();
    std::uint32_t ignored = 0;
    if ((bridge == nullptr ||
         !bridge->CallGuest(callback, {registration->context, cell}, &ignored)) &&
        LogAllowed("camera-callback", 8)) {
        ARMBAT_LOG_WARN(kTag, "camera: availability callback 0x%08x could not run", callback);
    }
    g_registry->ReleaseData(cell);
}

void OnAvailable(void* context, const char* camera_id) { RunAvailability(context, camera_id, true); }
void OnUnavailable(void* context, const char* camera_id) {
    RunAvailability(context, camera_id, false);
}

// ---- manager ---------------------------------------------------------------------

void RegisterManager(HleRegistry& registry) {
    registry.Add("ACameraManager_create", [](HleCall& call) {
        ACameraManager* host = ACameraManager_create();
        call.Return(host != nullptr ? InsertIn(g_managers, host) : 0u);
    });
    registry.Add("ACameraManager_delete", [](HleCall& call) {
        if (ACameraManager* host = RemoveFrom(g_managers, call.Arg(0))) {
            ACameraManager_delete(host);
        }
    });
    // (manager, ACameraIdList** out). The guest list is {int32 numCameras;
    // const char** cameraIds} followed by the pointer array and the strings.
    registry.Add("ACameraManager_getCameraIdList", [&registry](HleCall& call) {
        ACameraManager* manager = FindIn(g_managers, call.Arg(0));
        if (manager == nullptr || call.Arg(1) == 0) {
            call.Return(Status(ACAMERA_ERROR_INVALID_PARAMETER));
            return;
        }
        ACameraIdList* list = nullptr;
        const camera_status_t status = ACameraManager_getCameraIdList(manager, &list);
        if (status != ACAMERA_OK || list == nullptr) {
            WriteHandle(call, call.Arg(1), 0);
            call.Return(Status(status != ACAMERA_OK ? status : ACAMERA_ERROR_UNKNOWN));
            return;
        }
        const std::uint32_t count = list->numCameras > 0 ? static_cast<std::uint32_t>(list->numCameras) : 0;
        std::uint32_t size = 8 + 4 * count;
        for (std::uint32_t index = 0; index < count; ++index) {
            size += static_cast<std::uint32_t>(std::strlen(list->cameraIds[index]) + 1);
        }
        const std::uint32_t block = registry.AllocateData(size);
        if (block == 0) {
            ACameraManager_deleteCameraIdList(list);
            WriteHandle(call, call.Arg(1), 0);
            call.Return(Status(ACAMERA_ERROR_NOT_ENOUGH_MEMORY));
            return;
        }
        auto* base = reinterpret_cast<std::uint8_t*>(registry.Arena().Ptr(block));
        const std::uint32_t header[2] = {count, block + 8};
        std::memcpy(base, header, sizeof(header));
        std::uint32_t text = 8 + 4 * count;
        for (std::uint32_t index = 0; index < count; ++index) {
            const std::uint32_t pointer = block + text;
            std::memcpy(base + 8 + 4 * index, &pointer, sizeof(pointer));
            const std::size_t length = std::strlen(list->cameraIds[index]) + 1;
            std::memcpy(base + text, list->cameraIds[index], length);
            text += static_cast<std::uint32_t>(length);
        }
        ACameraManager_deleteCameraIdList(list);
        {
            const std::lock_guard lock(g_mutex);
            g_id_lists[block] = size;
        }
        WriteHandle(call, call.Arg(1), block);
        call.Return(Status(ACAMERA_OK));
    });
    registry.Add("ACameraManager_deleteCameraIdList", [&registry](HleCall& call) {
        bool known = false;
        {
            const std::lock_guard lock(g_mutex);
            known = g_id_lists.erase(call.Arg(0)) != 0;
        }
        if (known) {
            registry.ReleaseData(call.Arg(0));
        }
    });
    // (manager, const char* cameraId, ACameraMetadata** out)
    registry.Add("ACameraManager_getCameraCharacteristics", [](HleCall& call) {
        ACameraManager* manager = FindIn(g_managers, call.Arg(0));
        std::string id;
        if (manager == nullptr || call.Arg(2) == 0 || call.Arg(1) == 0 ||
            !call.ReadCString(call.Arg(1), id, 256)) {
            call.Return(Status(ACAMERA_ERROR_INVALID_PARAMETER));
            return;
        }
        ACameraMetadata* host = nullptr;
        const camera_status_t status =
            ACameraManager_getCameraCharacteristics(manager, id.c_str(), &host);
        WriteHandle(call, call.Arg(2),
                    status == ACAMERA_OK && host != nullptr ? AdoptMetadata(host) : 0u);
        call.Return(Status(status));
    });
    // (manager, const ACameraManager_AvailabilityCallbacks* {context, onAvailable, onUnavailable})
    registry.Add("ACameraManager_registerAvailabilityCallback", [](HleCall& call) {
        ACameraManager* manager = FindIn(g_managers, call.Arg(0));
        std::uint32_t guest[3] = {};
        if (manager == nullptr || call.Arg(1) == 0 ||
            !call.CopyIn(call.Arg(1), guest, sizeof(guest)) || guest[1] == 0 || guest[2] == 0) {
            call.Return(Status(ACAMERA_ERROR_INVALID_PARAMETER));
            return;
        }
        auto registration = std::make_shared<Availability>();
        registration->context = guest[0];
        registration->available = guest[1];
        registration->unavailable = guest[2];
        {
            const std::lock_guard lock(g_mutex);
            for (const auto& [id, existing] : g_availability) {
                if (existing->context == guest[0] && existing->available == guest[1] &&
                    existing->unavailable == guest[2]) {
                    call.Return(Status(ACAMERA_OK));  // the platform keeps one copy too
                    return;
                }
            }
            const std::uintptr_t id = g_next_availability++;
            registration->host = {reinterpret_cast<void*>(id), OnAvailable, OnUnavailable};
            g_availability[id] = registration;
        }
        call.Return(Status(ACameraManager_registerAvailabilityCallback(manager, &registration->host)));
    });
    registry.Add("ACameraManager_unregisterAvailabilityCallback", [](HleCall& call) {
        ACameraManager* manager = FindIn(g_managers, call.Arg(0));
        std::uint32_t guest[3] = {};
        if (manager == nullptr || call.Arg(1) == 0 ||
            !call.CopyIn(call.Arg(1), guest, sizeof(guest))) {
            call.Return(Status(ACAMERA_ERROR_INVALID_PARAMETER));
            return;
        }
        std::shared_ptr<Availability> registration;
        {
            const std::lock_guard lock(g_mutex);
            for (auto it = g_availability.begin(); it != g_availability.end(); ++it) {
                if (it->second->context == guest[0] && it->second->available == guest[1] &&
                    it->second->unavailable == guest[2]) {
                    registration = it->second;
                    g_availability.erase(it);
                    break;
                }
            }
        }
        call.Return(registration != nullptr
                        ? Status(ACameraManager_unregisterAvailabilityCallback(
                              manager, &registration->host))
                        : Status(ACAMERA_OK));
    });
    // (manager, cameraId, ACameraDevice_StateCallbacks*, ACameraDevice** out)
    registry.Add("ACameraManager_openCamera", [](HleCall& call) {
        std::string id;
        call.ReadCString(call.Arg(1), id, 256);
        WriteHandle(call, call.Arg(3), 0);
        if (LogAllowed("camera-open", 4)) {
            ARMBAT_LOG_WARN(kTag,
                            "camera: open of camera \"%s\" refused: camera capture not bridged",
                            id.c_str());
        }
        call.Return(Status(ACAMERA_ERROR_CAMERA_DISABLED));
    });
}

// ---- metadata --------------------------------------------------------------------

void RegisterMetadata(HleRegistry& registry) {
    registry.Add("ACameraMetadata_copy", [](HleCall& call) {
        const auto source = FindIn(g_metadata, call.Arg(0));
        ACameraMetadata* copy = source != nullptr ? ACameraMetadata_copy(source->host) : nullptr;
        call.Return(copy != nullptr ? AdoptMetadata(copy) : 0u);
    });
    registry.Add("ACameraMetadata_free", [](HleCall& call) {
        if (const auto metadata = RemoveFrom(g_metadata, call.Arg(0))) {
            FreeMetadata(*metadata);
        }
    });
    // (metadata, int32_t* numEntries, const uint32_t** tags)
    registry.Add("ACameraMetadata_getAllTags", [&registry](HleCall& call) {
        const auto metadata = FindIn(g_metadata, call.Arg(0));
        if (metadata == nullptr || call.Arg(1) == 0 || call.Arg(2) == 0) {
            call.Return(Status(ACAMERA_ERROR_INVALID_PARAMETER));
            return;
        }
        std::int32_t count = 0;
        const std::uint32_t* tags = nullptr;
        const camera_status_t status = ACameraMetadata_getAllTags(metadata->host, &count, &tags);
        if (status != ACAMERA_OK) {
            call.Return(Status(status));
            return;
        }
        std::uint32_t cell = 0;
        {
            const std::lock_guard lock(g_mutex);
            if (metadata->tags == 0 && count > 0) {
                metadata->tags = registry.AllocateData(static_cast<std::uint32_t>(count) * 4);
                if (metadata->tags != 0) {
                    std::memcpy(registry.Arena().Ptr(metadata->tags), tags,
                                static_cast<std::size_t>(count) * 4);
                }
            }
            cell = metadata->tags;
        }
        if (count > 0 && cell == 0) {
            call.Return(Status(ACAMERA_ERROR_NOT_ENOUGH_MEMORY));
            return;
        }
        call.CopyOut(call.Arg(1), &count, sizeof(count));
        call.CopyOut(call.Arg(2), &cell, sizeof(cell));
        call.Return(Status(ACAMERA_OK));
    });
    // (metadata, uint32_t tag, ACameraMetadata_const_entry* out)
    registry.Add("ACameraMetadata_getConstEntry", [&registry](HleCall& call) {
        const auto metadata = FindIn(g_metadata, call.Arg(0));
        if (metadata == nullptr || call.Arg(2) == 0) {
            call.Return(Status(ACAMERA_ERROR_INVALID_PARAMETER));
            return;
        }
        ACameraMetadata_const_entry entry{};
        const camera_status_t status =
            ACameraMetadata_getConstEntry(metadata->host, call.Arg(1), &entry);
        if (status != ACAMERA_OK) {
            call.Return(Status(status));
            return;
        }
        const std::size_t bytes = TypeSize(entry.type) * entry.count;
        std::uint32_t cell = 0;
        if (bytes != 0 && entry.data.u8 != nullptr) {
            const std::lock_guard lock(g_mutex);
            const auto it = metadata->entries.find(entry.tag);
            if (it != metadata->entries.end()) {
                cell = it->second;  // characteristics never change under one object
            } else {
                cell = registry.AllocateData(static_cast<std::uint32_t>(bytes));
                if (cell != 0) {
                    std::memcpy(registry.Arena().Ptr(cell), entry.data.u8, bytes);
                    metadata->entries[entry.tag] = cell;
                }
            }
            if (cell == 0) {
                call.Return(Status(ACAMERA_ERROR_NOT_ENOUGH_MEMORY));
                return;
            }
        }
        GuestEntry out{};
        out.tag = entry.tag;
        out.type = entry.type;
        out.count = entry.count;
        out.data = cell;
        call.CopyOut(call.Arg(2), &out, sizeof(out));
        call.Return(Status(ACAMERA_OK));
    });
}

// ---- session outputs -------------------------------------------------------------

void RegisterOutputs(HleRegistry& registry) {
    // (ANativeWindow*, ACameraOutputTarget** out)
    registry.Add("ACameraOutputTarget_create", [](HleCall& call) {
        auto* window = static_cast<ANativeWindow*>(LookupHostHandle(call.Arg(0)));
        if (window == nullptr || call.Arg(1) == 0) {
            call.Return(Status(ACAMERA_ERROR_INVALID_PARAMETER));
            return;
        }
        ACameraOutputTarget* host = nullptr;
        const camera_status_t status = ACameraOutputTarget_create(window, &host);
        WriteHandle(call, call.Arg(1),
                    status == ACAMERA_OK && host != nullptr ? InsertIn(g_targets, host) : 0u);
        call.Return(Status(status));
    });
    registry.Add("ACameraOutputTarget_free", [](HleCall& call) {
        if (ACameraOutputTarget* host = RemoveFrom(g_targets, call.Arg(0))) {
            ACameraOutputTarget_free(host);
        }
    });
    registry.Add("ACaptureSessionOutput_create", [](HleCall& call) {
        auto* window = static_cast<ANativeWindow*>(LookupHostHandle(call.Arg(0)));
        if (window == nullptr || call.Arg(1) == 0) {
            call.Return(Status(ACAMERA_ERROR_INVALID_PARAMETER));
            return;
        }
        ACaptureSessionOutput* host = nullptr;
        const camera_status_t status = ACaptureSessionOutput_create(window, &host);
        WriteHandle(call, call.Arg(1),
                    status == ACAMERA_OK && host != nullptr ? InsertIn(g_outputs, host) : 0u);
        call.Return(Status(status));
    });
    registry.Add("ACaptureSessionOutput_free", [](HleCall& call) {
        if (ACaptureSessionOutput* host = RemoveFrom(g_outputs, call.Arg(0))) {
            ACaptureSessionOutput_free(host);
        }
    });
    registry.Add("ACaptureSessionOutputContainer_create", [](HleCall& call) {
        if (call.Arg(0) == 0) {
            call.Return(Status(ACAMERA_ERROR_INVALID_PARAMETER));
            return;
        }
        ACaptureSessionOutputContainer* host = nullptr;
        const camera_status_t status = ACaptureSessionOutputContainer_create(&host);
        WriteHandle(call, call.Arg(0),
                    status == ACAMERA_OK && host != nullptr ? InsertIn(g_containers, host) : 0u);
        call.Return(Status(status));
    });
    registry.Add("ACaptureSessionOutputContainer_free", [](HleCall& call) {
        if (ACaptureSessionOutputContainer* host = RemoveFrom(g_containers, call.Arg(0))) {
            ACaptureSessionOutputContainer_free(host);
        }
    });
    registry.Add("ACaptureSessionOutputContainer_add", [](HleCall& call) {
        ACaptureSessionOutputContainer* container = FindIn(g_containers, call.Arg(0));
        ACaptureSessionOutput* output = FindIn(g_outputs, call.Arg(1));
        call.Return(container != nullptr && output != nullptr
                        ? Status(ACaptureSessionOutputContainer_add(container, output))
                        : Status(ACAMERA_ERROR_INVALID_PARAMETER));
    });
    registry.Add("ACaptureSessionOutputContainer_remove", [](HleCall& call) {
        ACaptureSessionOutputContainer* container = FindIn(g_containers, call.Arg(0));
        ACaptureSessionOutput* output = FindIn(g_outputs, call.Arg(1));
        call.Return(container != nullptr && output != nullptr
                        ? Status(ACaptureSessionOutputContainer_remove(container, output))
                        : Status(ACAMERA_ERROR_INVALID_PARAMETER));
    });
}

// ---- device, session, request: never handed out ---------------------------------

void RegisterUnopened(HleRegistry& registry) {
    // Each of these takes a device, a session or a request first. None is ever
    // created (openCamera refuses), so every handle is invalid, and the
    // platform answers an invalid object this way.
    static constexpr const char* kStatusCalls[] = {
        "ACameraDevice_close",
        "ACameraDevice_createCaptureRequest",
        "ACameraDevice_createCaptureSession",
        "ACameraCaptureSession_getDevice",
        "ACameraCaptureSession_capture",
        "ACameraCaptureSession_setRepeatingRequest",
        "ACameraCaptureSession_stopRepeating",
        "ACameraCaptureSession_abortCaptures",
        "ACaptureRequest_getConstEntry",
        "ACaptureRequest_getAllTags",
        "ACaptureRequest_setEntry_u8",
        "ACaptureRequest_setEntry_i32",
        "ACaptureRequest_setEntry_float",
        "ACaptureRequest_setEntry_i64",
        "ACaptureRequest_setEntry_double",
        "ACaptureRequest_setEntry_rational",
        "ACaptureRequest_addTarget",
        "ACaptureRequest_removeTarget",
    };
    for (const char* name : kStatusCalls) {
        registry.Add(name, [](HleCall& call) { call.Return(Status(ACAMERA_ERROR_INVALID_PARAMETER)); });
    }
    registry.Add("ACameraDevice_getId", [](HleCall& call) { call.Return(0); });
    registry.Add("ACameraCaptureSession_close", [](HleCall&) {});
    registry.Add("ACaptureRequest_free", [](HleCall&) {});
}

}  // namespace

void RegisterCameraFunctions(HleRegistry& registry) {
    {
        const std::lock_guard lock(g_mutex);
        g_registry = &registry;
    }
    RegisterManager(registry);
    RegisterMetadata(registry);
    RegisterOutputs(registry);
    RegisterUnopened(registry);
}

}  // namespace armbat
