// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// Vulkan for 32-bit guests: the guest loads /system/lib/libvulkan.so, a shim
// whose every export traps into this file; each call is converted to the
// 64-bit ABI and handed to the device's own 64-bit loader (libvulkan.so in
// this process). The per-command thunks and struct converters are generated
// from the Khronos registry (tools/gen_vulkan_thunks.py -> vulkan_thunks.inc);
// what is written here by hand is what cannot be generated:
//
//   * dispatchable handles. VkInstance, VkPhysicalDevice, VkDevice, VkQueue
//     and VkCommandBuffer are host pointers; the guest gets a 32-bit slot
//     number instead, and each slot carries the dispatch table to call.
//     Non-dispatchable handles are 64-bit on both sides and pass through.
//   * mapped memory. A host pointer from vkMapMemory means nothing to the
//     guest, which can only reach its own 4 GiB window. Four ways to give it
//     the same bytes, chosen once per device and logged as
//     "vulkan: memory maps: <tier>":
//       placed  VK_EXT_map_memory_placed maps the allocation at an address we
//               choose inside the window (the approach of Wine's winevulkan).
//       host    (opt-in for now: THROWBACK32_VK_MAP=host) the allocation is
//               made of guest window pages, imported with
//               VK_EXT_external_memory_host: works for allocations that are
//               not dedicated, which drivers refuse to export as fds.
//       fd      (opt-in: THROWBACK32_VK_MAP=fd) the allocation is exported as
//               a dma-buf / opaque fd and that file is mapped MAP_SHARED into
//               the window: one set of pages, two views. Only for
//               a dedicated allocation of a buffer the bridge created for
//               export: the driver may only bind exported memory to
//               resources created for its handle type. Opt-in because nothing
//               promises it: a CPU mapping of a dma-buf is only coherent
//               between DMA_BUF_IOCTL_SYNC calls (linux/dma-buf.h), and
//               Vulkan defines no mmap of an opaque fd.
//       shadow  a copy in the window, written back on flush/unmap/submit and
//               refreshed on invalidate/wait: correct for well-behaved
//               applications, and racy for one that polls memory the GPU
//               writes without waiting. Coherent shadows are tracked by
//               page protection (shadow_pages.h): a submit copies out only
//               the pages the guest wrote, a wait only marks pages stale and
//               the guest's next touch of one refreshes it
//               (THROWBACK32_VK_DIRTY=0 or the debug.armbat.vkdirty switch
//               set to 0 compares every page instead). Only pages under a
//               resource the GPU can write (an image, or a buffer whose usage
//               allows writes) go stale; the rest change only by the guest
//               (the debug.armbat.vkgpuwrites switch set to "all" treats
//               every page as GPU-written). Its cost is logged every few
//               seconds ("vulkan: shadow sync ...").
//   * the loader's own entry points (vkGet*ProcAddr, enumeration, instance
//     and device creation), which answer from the bridged subset only: an
//     extension the bridge cannot convert is never offered.
//   * allocation callbacks. A guest VkAllocationCallbacks becomes a host one
//     whose functions run the guest's (see GuestAllocator below), so the
//     driver's host memory comes from the guest's allocator, as the spec has
//     it ("Host Memory": the implementation "will make callbacks to the
//     application using the most specific allocator").
//
// Off by default: VulkanBridgeEnabled() decides whether the shim is served at
// all, because an application that finds Vulkan picks it over GLES.
#define VK_NO_PROTOTYPES 1
#define VK_USE_PLATFORM_ANDROID_KHR 1
#include <vulkan/vulkan.h>

#include <algorithm>
#include <atomic>
#include <bit>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <dlfcn.h>
#include <unistd.h>

#include "armbat/a32_machine.h"
#include "armbat/frame_pacing.h"
#include "armbat/guest_arena.h"
#include "armbat/handles.h"
#include "armbat/hardware_buffer.h"
#include "armbat/hle.h"
#include "armbat/jni_bridge.h"
#include "armbat/log.h"
#include "shadow_pages.h"

// VK_EXT_map_memory_placed is newer than the NDK's headers (1.3.275).
#ifndef VK_EXT_map_memory_placed
#define VK_EXT_MAP_MEMORY_PLACED_EXTENSION_NAME "VK_EXT_map_memory_placed"
constexpr VkStructureType kStypeMapPlacedFeatures = static_cast<VkStructureType>(1000272000);
constexpr VkStructureType kStypeMapPlacedProperties = static_cast<VkStructureType>(1000272001);
constexpr VkStructureType kStypeMapPlacedInfo = static_cast<VkStructureType>(1000272002);
constexpr VkFlags kMemoryMapPlacedBit = 0x1;
constexpr VkFlags kMemoryUnmapReserveBit = 0x1;
struct VkPhysicalDeviceMapMemoryPlacedFeaturesEXT {
    VkStructureType sType;
    void* pNext;
    VkBool32 memoryMapPlaced;
    VkBool32 memoryMapRangePlaced;
    VkBool32 memoryUnmapReserve;
};
struct VkPhysicalDeviceMapMemoryPlacedPropertiesEXT {
    VkStructureType sType;
    void* pNext;
    VkDeviceSize minPlacedMemoryMapAlignment;
};
struct VkMemoryMapPlacedInfoEXT {
    VkStructureType sType;
    const void* pNext;
    void* pPlacedAddress;
};
#else
constexpr VkStructureType kStypeMapPlacedFeatures =
    VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAP_MEMORY_PLACED_FEATURES_EXT;
constexpr VkStructureType kStypeMapPlacedProperties =
    VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAP_MEMORY_PLACED_PROPERTIES_EXT;
constexpr VkStructureType kStypeMapPlacedInfo = VK_STRUCTURE_TYPE_MEMORY_MAP_PLACED_INFO_EXT;
constexpr VkFlags kMemoryMapPlacedBit = VK_MEMORY_MAP_PLACED_BIT_EXT;
constexpr VkFlags kMemoryUnmapReserveBit = VK_MEMORY_UNMAP_RESERVE_BIT_EXT;
#endif

namespace armbat {
namespace {

constexpr const char* kTag = "Armbat";
// What the guest is told it runs on: the newest version whose structs the
// generated converters know (the registry the build vendors).
constexpr std::uint32_t kMaxApi = VK_MAKE_API_VERSION(0, 1, 3, VK_HEADER_VERSION);

HleRegistry* g_registry = nullptr;

// ---- small helpers the generated code uses ----------------------------------

template <class T>
T Ld(const std::byte* p) {
    T value;
    std::memcpy(&value, p, sizeof(T));
    return value;
}

template <class T>
void St(std::byte* p, T value) {
    std::memcpy(p, &value, sizeof(T));
}

std::uint32_t Clamp32(std::size_t value) {
    return value > 0xffffffffu ? 0xffffffffu : static_cast<std::uint32_t>(value);
}

std::uint64_t Arg64(HleCall& call, std::size_t word) {
    return call.Arg(word) | (static_cast<std::uint64_t>(call.Arg(word + 1)) << 32);
}

template <class T>
T FromU64(std::uint64_t value) {
    if constexpr (std::is_pointer_v<T>) {
        return reinterpret_cast<T>(static_cast<std::uintptr_t>(value));
    } else {
        return static_cast<T>(value);
    }
}

void LogOnce(const char* what, std::string_view name) {
    static std::mutex mutex;
    static std::unordered_set<std::string> seen;
    std::string key = std::string(what) + ":" + std::string(name);
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (seen.size() > 512 || !seen.insert(key).second) {
            return;
        }
    }
    ARMBAT_LOG_WARN(kTag, "vulkan: %s %.*s", what, static_cast<int>(name.size()), name.data());
}

void VkMissing(const char* name, std::uint32_t handle) {
    (void)handle;
    LogOnce("call on an unknown handle or without a driver entry:", name);
}

void VkFault(const char* name) { LogOnce("unreadable guest argument, call refused:", name); }

static const char* VkStructName(std::uint32_t type);  // generated, vulkan_thunks.inc

// A pNext struct the bridge does not convert is left out of the host chain;
// the guest's copy keeps what the guest put there. For a struct of an
// extension the bridge does not offer (PPSSPP chains
// VkPhysicalDeviceExternalMemoryHostPropertiesEXT into every
// vkGetPhysicalDeviceProperties2) that is what a driver without the extension
// does, so the log says so instead of reporting a gap.
void VkUnknownSType(VkStructureType type) {
    const auto value = static_cast<std::uint32_t>(type);
    if (const char* name = VkStructName(value)) {
        LogOnce("pNext struct of an extension the bridge does not offer, ignored as a driver without it would:",
                std::string(name) + ", sType " + std::to_string(value));
    } else {
        LogOnce("pNext struct of a type the registry does not know, skipped: sType", std::to_string(value));
    }
}

void* VkGuestWindow(std::uint32_t handle) { return LookupHostHandle(handle); }
// A guest AHardwareBuffer* is a handle to the platform's buffer
// (guest_hardware_buffer.cpp); null for one the guest never got.
AHardwareBuffer* VkGuestHardwareBuffer(std::uint32_t handle) { return HostHardwareBuffer(handle); }

// ---- dispatchable handles -----------------------------------------------------

struct InstanceTable;
struct DeviceTable;
struct DeviceState;
struct InstanceState;

enum class Kind : std::uint8_t { kInstance, kPhysicalDevice, kDevice, kQueue, kCommandBuffer };

struct VkObj {
    void* host = nullptr;
    Kind kind = Kind::kInstance;
    std::uint32_t guest = 0;
    InstanceTable* it = nullptr;
    DeviceTable* dt = nullptr;
    InstanceState* inst = nullptr;
    DeviceState* dev = nullptr;
    VkCommandPool pool = VK_NULL_HANDLE;
};

// Guest value of slot i: 16 * (i + 1). Small, aligned, never 0, and a value
// the guest made up fails the lookup instead of reaching the driver.
constexpr std::size_t kSlots = 1u << 16;
std::atomic<VkObj*> g_slots[kSlots];
std::mutex g_slot_mutex;
std::vector<std::uint32_t> g_free_slots;
std::uint32_t g_next_slot = 0;
std::unordered_map<void*, VkObj*> g_by_host;

std::uint32_t NewObj(VkObj* object) {
    std::lock_guard<std::mutex> lock(g_slot_mutex);
    std::uint32_t index;
    if (!g_free_slots.empty()) {
        index = g_free_slots.back();
        g_free_slots.pop_back();
    } else if (g_next_slot < kSlots) {
        index = g_next_slot++;
    } else {
        ARMBAT_LOG_ERROR(kTag, "vulkan: out of dispatchable handle slots");
        return 0;
    }
    object->guest = 16 * (index + 1);
    g_slots[index].store(object, std::memory_order_release);
    g_by_host[object->host] = object;
    return object->guest;
}

VkObj* ObjFromGuest(std::uint32_t guest) {
    if (guest == 0 || (guest & 15) != 0 || guest / 16 > kSlots) {
        return nullptr;
    }
    return g_slots[guest / 16 - 1].load(std::memory_order_acquire);
}

void DropObj(VkObj* object) {
    if (object == nullptr) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(g_slot_mutex);
        const std::uint32_t index = object->guest / 16 - 1;
        if (object->guest != 0 && index < kSlots && g_slots[index].load() == object) {
            g_slots[index].store(nullptr, std::memory_order_release);
            g_free_slots.push_back(index);
        }
        auto it = g_by_host.find(object->host);
        if (it != g_by_host.end() && it->second == object) {
            g_by_host.erase(it);
        }
    }
    delete object;
}

std::uint32_t GuestOf(const void* host) {
    if (host == nullptr) {
        return 0;
    }
    std::lock_guard<std::mutex> lock(g_slot_mutex);
    auto it = g_by_host.find(const_cast<void*>(host));
    return it == g_by_host.end() ? 0 : it->second->guest;
}

// ---- per-call conversion context ----------------------------------------------

// Host copies of converted structs live until the call returns: one bump
// arena per thread, reset by each call (thunks never nest).
class Scratch {
public:
    void* Get(std::size_t bytes) {
        bytes = (bytes + 15) & ~static_cast<std::size_t>(15);
        if (bytes > kChunk / 4) {
            big_.push_back(std::make_unique<std::byte[]>(bytes));
            std::memset(big_.back().get(), 0, bytes);
            return big_.back().get();
        }
        if (chunk_ == chunks_.size() || used_ + bytes > kChunk) {
            if (chunk_ < chunks_.size() && used_ + bytes > kChunk) {
                ++chunk_;
            }
            if (chunk_ == chunks_.size()) {
                chunks_.push_back(std::make_unique<std::byte[]>(kChunk));
            }
            used_ = 0;
        }
        std::byte* p = chunks_[chunk_].get() + used_;
        used_ += bytes;
        std::memset(p, 0, bytes);
        return p;
    }
    void Reset() {
        chunk_ = 0;
        used_ = 0;
        big_.clear();
    }

private:
    static constexpr std::size_t kChunk = 256 * 1024;
    std::vector<std::unique_ptr<std::byte[]>> chunks_;
    std::vector<std::unique_ptr<std::byte[]>> big_;
    std::size_t chunk_ = 0;
    std::size_t used_ = 0;
};

thread_local Scratch t_scratch;

class Cx {
public:
    explicit Cx(HleCall& call) : call_(call) { t_scratch.Reset(); }

    bool bad = false;
    bool loose = false;

    HleCall& Call() { return call_; }

    const std::byte* G(std::uint32_t guest, std::size_t bytes) { return GW(guest, bytes); }

    std::byte* GW(std::uint32_t guest, std::size_t bytes) {
        if (guest == 0) {
            return nullptr;
        }
        std::byte* p = call_.Mapped(guest, bytes);
        if (p == nullptr) {
            Fail();
        }
        return p;
    }

    // A guest buffer the host reads or writes in place (same layout).
    void* Ptr(std::uint32_t guest, std::size_t bytes) {
        if (guest == 0) {
            return nullptr;
        }
        if (bytes == 0) {
            // Nothing will be read through it; any value is legal.
            return call_.Mapped(guest, 1);
        }
        std::byte* p = call_.Mapped(guest, bytes);
        if (p == nullptr) {
            Fail();
        }
        return p;
    }

    const char* Str(std::uint32_t guest) {
        if (guest == 0) {
            return nullptr;
        }
        std::uint64_t length = 0;
        if (!call_.CStringLength(guest, length)) {
            Fail();
            return nullptr;
        }
        return reinterpret_cast<const char*>(call_.Mapped(guest, length + 1));
    }

    const char* const* StrArray(std::uint32_t guest, std::size_t count) {
        if (guest == 0 || count == 0) {
            return nullptr;
        }
        const std::byte* words = G(guest, 4 * count);
        if (words == nullptr) {
            return nullptr;
        }
        auto* out = Alloc<const char*>(count);
        for (std::size_t i = 0; i < count; ++i) {
            out[i] = Str(Ld<std::uint32_t>(words + 4 * i));
        }
        return out;
    }

    template <class T>
    T Disp(std::uint32_t guest) {
        if (guest == 0) {
            return nullptr;
        }
        VkObj* object = ObjFromGuest(guest);
        if (object == nullptr) {
            Fail();
            return nullptr;
        }
        return reinterpret_cast<T>(object->host);
    }

    template <class T>
    T* DispArray(std::uint32_t guest, std::size_t count) {
        if (guest == 0 || count == 0) {
            return nullptr;
        }
        const std::byte* words = G(guest, 4 * count);
        if (words == nullptr) {
            return nullptr;
        }
        T* out = Alloc<T>(count);
        for (std::size_t i = 0; i < count; ++i) {
            out[i] = Disp<T>(Ld<std::uint32_t>(words + 4 * i));
        }
        return out;
    }

    std::uint32_t GuestDisp(const void* host) { return GuestOf(host); }

    template <class T>
    T* StructArray(std::uint32_t guest, std::size_t count, std::uint32_t guest_size,
                   void (*in)(Cx&, std::uint32_t, T*)) {
        if (guest == 0 || count == 0) {
            return nullptr;
        }
        if (G(guest, count * guest_size) == nullptr) {
            return nullptr;
        }
        T* out = Alloc<T>(count);
        for (std::size_t i = 0; i < count; ++i) {
            in(*this, guest + static_cast<std::uint32_t>(i * guest_size), &out[i]);
        }
        return out;
    }

    std::uint64_t ObjectHandle(VkObjectType type, std::uint64_t value) {
        switch (type) {
        case VK_OBJECT_TYPE_INSTANCE:
        case VK_OBJECT_TYPE_PHYSICAL_DEVICE:
        case VK_OBJECT_TYPE_DEVICE:
        case VK_OBJECT_TYPE_QUEUE:
        case VK_OBJECT_TYPE_COMMAND_BUFFER:
            return reinterpret_cast<std::uintptr_t>(Disp<void*>(static_cast<std::uint32_t>(value)));
        default:
            return value;
        }
    }

    VkObj* Obj(std::uint32_t guest) { return ObjFromGuest(guest); }

    template <class T>
    T* Alloc(std::size_t count) {
        return static_cast<T*>(t_scratch.Get(sizeof(T) * count));
    }

    // Bounds the work a cyclic or garbage pNext chain can cause.
    bool Step() {
        if (--budget_ > 0) {
            return true;
        }
        Fail();
        return false;
    }

private:
    void Fail() {
        if (!loose) {
            bad = true;
        }
    }

    HleCall& call_;
    int budget_ = 4096;
};

// Members the registry marks noautovalidity may hold garbage when another
// member says they are ignored; a fault converting one is not the call's.
class Loose {
public:
    explicit Loose(Cx& c) : c_(c), bad_(c.bad), loose_(c.loose) { c_.loose = true; }
    ~Loose() {
        c_.bad = bad_;
        c_.loose = loose_;
    }

private:
    Cx& c_;
    bool bad_;
    bool loose_;
};

void VkFixProperties(VkPhysicalDevice, VkPhysicalDeviceProperties* properties) {
    if (properties != nullptr && properties->apiVersion > kMaxApi) {
        properties->apiVersion = kMaxApi;
    }
}

void VkBeforeQueue(VkObj* object);
void VkAfterWait(VkObj* object);
bool VkChainExternalBuffer(VkObj* device, VkBufferCreateInfo* info, VkExternalMemoryBufferCreateInfo* external);
void VkNoteBuffer(VkObj* device, const VkBuffer* buffer, bool exportable, const VkBufferCreateInfo* info);
void VkForgetBuffer(VkObj* device, VkBuffer buffer);
void VkNoteBufferBind(VkObj* device, VkBuffer buffer, VkDeviceMemory memory, VkDeviceSize offset);
void VkNoteImageBind(VkObj* device, VkImage image, VkDeviceMemory memory, VkDeviceSize offset, const void* chain);
void VkNoteSparseBind(VkObj* queue, std::uint32_t count, const VkBindSparseInfo* infos);

// ---- guest allocation callbacks -------------------------------------------------
//
// The driver gets a host VkAllocationCallbacks whose functions call the guest's
// on the calling thread (JniBridge::CallGuest: nested on the machine of a guest
// thread, which is where every Vulkan command runs, or on a lent context for a
// thread of the driver's own). The guest answers with window addresses, which
// are host memory like any other to the driver. When no guest context can take
// the call, the block is the host's own (posix_memalign), freed and resized the
// same way: a pointer outside the window is one of those. One host structure
// per distinct set of guest functions and user data, kept for the process,
// so a vkDestroy* gets the same structure as the vkCreate* it matches.
// The switch debug.armbat.vkalloc set to "off" hands the driver NULL instead.
struct GuestAllocator {
    std::uint32_t user = 0;
    std::uint32_t allocation = 0;
    std::uint32_t reallocation = 0;
    std::uint32_t release = 0;
    std::uint32_t internal_allocation = 0;
    std::uint32_t internal_free = 0;
    VkAllocationCallbacks host{};
};

struct GuestAllocators {
    std::mutex mutex;
    std::vector<std::unique_ptr<GuestAllocator>> list;
    std::unordered_map<void*, std::size_t> host_blocks;  // host fallback blocks and their sizes
    std::atomic<bool> said_fallback{false};
};

GuestAllocators& Allocators() {
    static GuestAllocators* allocators = new GuestAllocators();
    return *allocators;
}

bool InWindow(const void* pointer) {
    const std::byte* p = static_cast<const std::byte*>(pointer);
    const GuestArena& arena = g_registry->Arena();
    return p >= arena.Base() && p < arena.Base() + arena.Size();
}

std::uint32_t WindowAddress(const void* pointer) {
    return static_cast<std::uint32_t>(static_cast<const std::byte*>(pointer) -
                                      g_registry->Arena().Base());
}

// Runs a guest callback. A nested run leaves its result in the caller's r0 and
// r1, where the thunk that made the host call still reads its arguments from,
// so both are put back.
bool CallGuestAllocator(std::uint32_t function, const std::vector<std::uint32_t>& args,
                        std::uint32_t* result) {
    JniBridge* bridge = CurrentJniBridge();
    if (bridge == nullptr || function == 0) {
        return false;
    }
    A32Machine* machine = CurrentGuestMachine();
    const std::uint32_t r0 = machine != nullptr ? machine->Reg(0) : 0;
    const std::uint32_t r1 = machine != nullptr ? machine->Reg(1) : 0;
    const bool ran = bridge->CallGuest(function, args, result);
    if (machine != nullptr) {
        machine->SetReg(0, r0);
        machine->SetReg(1, r1);
    }
    return ran;
}

void* HostBlock(std::size_t size, std::size_t alignment) {
    GuestAllocators& all = Allocators();
    if (!all.said_fallback.exchange(true)) {
        ARMBAT_LOG_WARN("Armbat", "vulkan: no guest context for an allocation callback on tid %d; "
                                  "the host allocates instead", ::gettid());
    }
    void* block = nullptr;
    if (::posix_memalign(&block, std::max(alignment, sizeof(void*)), size == 0 ? 1 : size) != 0) {
        return nullptr;
    }
    const std::lock_guard lock(all.mutex);
    all.host_blocks[block] = size;
    return block;
}

VKAPI_ATTR void* VKAPI_CALL GuestAllocation(void* user, std::size_t size, std::size_t alignment,
                                            VkSystemAllocationScope scope) {
    const GuestAllocator* a = static_cast<const GuestAllocator*>(user);
    if (size > 0xFFFFFFFFu || alignment > 0xFFFFFFFFu) {
        return nullptr;
    }
    std::uint32_t address = 0;
    if (!CallGuestAllocator(a->allocation,
                            {a->user, static_cast<std::uint32_t>(size),
                             static_cast<std::uint32_t>(alignment),
                             static_cast<std::uint32_t>(scope)},
                            &address)) {
        return HostBlock(size, alignment);
    }
    return address != 0 ? g_registry->Arena().Ptr(address) : nullptr;
}

VKAPI_ATTR void VKAPI_CALL GuestFree(void* user, void* memory) {
    if (memory == nullptr) {
        return;
    }
    if (!InWindow(memory)) {
        GuestAllocators& all = Allocators();
        {
            const std::lock_guard lock(all.mutex);
            all.host_blocks.erase(memory);
        }
        std::free(memory);
        return;
    }
    const GuestAllocator* a = static_cast<const GuestAllocator*>(user);
    std::uint32_t ignored = 0;
    if (!CallGuestAllocator(a->release, {a->user, WindowAddress(memory)}, &ignored)) {
        LogOnce("guest allocator: no context to free a block, kept", "");
    }
}

VKAPI_ATTR void* VKAPI_CALL GuestReallocation(void* user, void* original, std::size_t size,
                                              std::size_t alignment,
                                              VkSystemAllocationScope scope) {
    if (original == nullptr) {
        return GuestAllocation(user, size, alignment, scope);
    }
    if (size == 0) {
        GuestFree(user, original);
        return nullptr;
    }
    if (size > 0xFFFFFFFFu || alignment > 0xFFFFFFFFu) {
        return nullptr;
    }
    if (!InWindow(original)) {
        // A host fallback block stays on the host.
        GuestAllocators& all = Allocators();
        std::size_t old_size = 0;
        {
            const std::lock_guard lock(all.mutex);
            const auto found = all.host_blocks.find(original);
            old_size = found != all.host_blocks.end() ? found->second : 0;
        }
        void* block = HostBlock(size, alignment);
        if (block == nullptr) {
            return nullptr;
        }
        std::memcpy(block, original, std::min(old_size, size));
        GuestFree(user, original);
        return block;
    }
    const GuestAllocator* a = static_cast<const GuestAllocator*>(user);
    std::uint32_t address = 0;
    if (!CallGuestAllocator(a->reallocation,
                            {a->user, WindowAddress(original), static_cast<std::uint32_t>(size),
                             static_cast<std::uint32_t>(alignment),
                             static_cast<std::uint32_t>(scope)},
                            &address)) {
        return nullptr;  // the original stays valid, as after any failed reallocation
    }
    return address != 0 ? g_registry->Arena().Ptr(address) : nullptr;
}

VKAPI_ATTR void VKAPI_CALL GuestInternalAllocation(void* user, std::size_t size,
                                                   VkInternalAllocationType type,
                                                   VkSystemAllocationScope scope) {
    const GuestAllocator* a = static_cast<const GuestAllocator*>(user);
    std::uint32_t ignored = 0;
    CallGuestAllocator(a->internal_allocation,
                       {a->user, static_cast<std::uint32_t>(std::min<std::size_t>(size, 0xFFFFFFFFu)),
                        static_cast<std::uint32_t>(type), static_cast<std::uint32_t>(scope)},
                       &ignored);
}

VKAPI_ATTR void VKAPI_CALL GuestInternalFree(void* user, std::size_t size,
                                             VkInternalAllocationType type,
                                             VkSystemAllocationScope scope) {
    const GuestAllocator* a = static_cast<const GuestAllocator*>(user);
    std::uint32_t ignored = 0;
    CallGuestAllocator(a->internal_free,
                       {a->user, static_cast<std::uint32_t>(std::min<std::size_t>(size, 0xFFFFFFFFu)),
                        static_cast<std::uint32_t>(type), static_cast<std::uint32_t>(scope)},
                       &ignored);
}

bool GuestAllocatorsOn() {
    static const bool on = [] {
        const bool enabled = LogSwitch("debug.armbat.vkalloc") != "off";
        if (!enabled) {
            ARMBAT_LOG_INFO("Armbat", "vulkan: guest allocation callbacks off (debug.armbat.vkalloc)");
        }
        return enabled;
    }();
    return on;
}

// The host allocator for a guest pAllocator: NULL for NULL, or for a structure
// that cannot be read or lacks a required function (the call is invalid; the
// driver would jump through it).
const VkAllocationCallbacks* HostAllocator(std::uint32_t guest) {
    if (guest == 0 || !GuestAllocatorsOn() || !g_registry->Arena().IsMapped(guest, 24)) {
        return nullptr;
    }
    GuestAllocator key;
    std::uint32_t words[6];
    std::memcpy(words, g_registry->Arena().Ptr(guest), sizeof(words));
    key.user = words[0];
    key.allocation = words[1];
    key.reallocation = words[2];
    key.release = words[3];
    key.internal_allocation = words[4];
    key.internal_free = words[5];
    if (key.allocation == 0 || key.reallocation == 0 || key.release == 0) {
        LogOnce("guest allocator without allocation, reallocation or free functions, not used",
                "");
        return nullptr;
    }
    GuestAllocators& all = Allocators();
    const std::lock_guard lock(all.mutex);
    for (const auto& known : all.list) {
        if (known->user == key.user && known->allocation == key.allocation &&
            known->reallocation == key.reallocation && known->release == key.release &&
            known->internal_allocation == key.internal_allocation &&
            known->internal_free == key.internal_free) {
            return &known->host;
        }
    }
    auto made = std::make_unique<GuestAllocator>(key);
    made->host.pUserData = made.get();
    made->host.pfnAllocation = GuestAllocation;
    made->host.pfnReallocation = GuestReallocation;
    made->host.pfnFree = GuestFree;
    const bool notify = key.internal_allocation != 0 && key.internal_free != 0;
    made->host.pfnInternalAllocation = notify ? GuestInternalAllocation : nullptr;
    made->host.pfnInternalFree = notify ? GuestInternalFree : nullptr;
    ARMBAT_LOG_INFO("Armbat",
                    "vulkan: guest allocator %zu: user 0x%08x alloc 0x%08x realloc 0x%08x free "
                    "0x%08x%s",
                    all.list.size() + 1, key.user, key.allocation, key.reallocation, key.release,
                    notify ? " (+ internal notifications)" : "");
    all.list.push_back(std::move(made));
    return &all.list.back()->host;
}


#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-function"
#pragma clang diagnostic ignored "-Wunused-variable"
#pragma clang diagnostic ignored "-Wunused-parameter"
#include "vulkan_thunks.inc"
#pragma clang diagnostic pop

// ---- loader, instance and device state ----------------------------------------

struct Loader {
    void* library = nullptr;
    PFN_vkGetInstanceProcAddr gipa = nullptr;
    GlobalTable global;
};

Loader& HostLoader() {
    static Loader* loader = [] {
        auto* l = new Loader;
        l->library = ::dlopen("libvulkan.so", RTLD_NOW | RTLD_LOCAL);
        if (l->library == nullptr) {
            ARMBAT_LOG_ERROR(kTag, "vulkan: cannot load the host libvulkan.so: %s", ::dlerror());
            return l;
        }
        l->gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(
            ::dlsym(l->library, "vkGetInstanceProcAddr"));
        if (l->gipa != nullptr) {
            LoadGlobalTable(l->gipa, &l->global);
            l->global.vkEnumerateInstanceVersion = reinterpret_cast<PFN_vkEnumerateInstanceVersion>(
                l->gipa(nullptr, "vkEnumerateInstanceVersion"));
        }
        return l;
    }();
    return *loader;
}

struct InstanceState {
    VkInstance host = VK_NULL_HANDLE;
    InstanceTable it;
    std::uint32_t api = VK_API_VERSION_1_0;
    std::vector<VkObj*> physical;
};

enum class MapTier { kPlaced, kHost, kFd, kShadow };

const char* TierName(MapTier tier) {
    switch (tier) {
    case MapTier::kPlaced: return "placed";
    case MapTier::kHost: return "host";
    case MapTier::kFd: return "fd";
    case MapTier::kShadow: return "shadow";
    }
    return "?";
}

struct Mem {
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkDeviceSize size = 0;
    bool host_visible = false;
    bool coherent = false;
    VkMemoryPropertyFlags flags = 0;
    bool exported = false;
    MapTier tier = MapTier::kShadow;
    // The guest window range this allocation owns once mapped (host tier:
    // from allocation, since the pages are the allocation).
    std::uint32_t reserve = 0;
    std::uint32_t reserve_length = 0;
    std::uint32_t guest = 0;        // guest address of byte 0
    void* host = nullptr;           // shadow: the driver's mapping
    std::unique_ptr<std::byte[]> snapshot;  // shadow, coherent, untracked: last synced bytes
    int track = -1;                 // shadow, coherent: shadow_pages slot, -1 none
    bool active = false;            // shadow: the guest has it mapped
    // Host-visible: one byte per host page, 1 where a resource the GPU can
    // write is or was bound. Only those pages are refreshed after waits.
    std::vector<std::uint8_t> gpu_pages;
    std::size_t gpu_marked = 0;     // pages set in gpu_pages
    bool gpu_all = false;           // imported: written from outside, every page
};

struct DeviceState {
    VkDevice host = VK_NULL_HANDLE;
    VkPhysicalDevice physical = VK_NULL_HANDLE;
    InstanceState* inst = nullptr;
    DeviceTable dt;
    VkPhysicalDeviceMemoryProperties memory_properties{};
    MapTier tier = MapTier::kShadow;
    VkDeviceSize placed_alignment = 0;
    VkExternalMemoryHandleTypeFlagBits export_type =
        static_cast<VkExternalMemoryHandleTypeFlagBits>(0);
    bool alias_checked = false;
    bool alias_ok = false;
    // VK_EXT_external_memory_host: enabled on the device whenever the driver
    // has it, so the probe can answer even when another tier is in use.
    bool host_import = false;
    VkDeviceSize host_import_alignment = 0;
    PFN_vkGetMemoryFdKHR get_memory_fd = nullptr;
    PFN_vkGetMemoryHostPointerPropertiesEXT host_pointer_properties = nullptr;
    PFN_vkMapMemory2KHR map2 = nullptr;
    PFN_vkUnmapMemory2KHR unmap2 = nullptr;
    std::mutex mutex;
    std::unordered_map<std::uint64_t, std::unique_ptr<Mem>> memories;
    std::atomic<int> active_shadows{0};
    // fd tier: buffers created for export (VkExternalMemoryBufferCreateInfo
    // with export_type), and which (flags, usage) the driver can export.
    // Only a dedicated allocation of one of these buffers is exported.
    std::unordered_set<std::uint64_t> export_buffers;
    std::unordered_map<std::uint64_t, bool> export_usage;
    // Every live buffer: its size and whether its usage lets the GPU write it
    // (binding it marks Mem::gpu_pages).
    struct BufferInfo {
        VkDeviceSize size = 0;
        bool gpu_writes = true;
        VkBufferUsageFlags usage = 0;
    };
    std::unordered_map<std::uint64_t, BufferInfo> buffers;
    // Shadow sync cost since the last "vulkan: shadow sync" line; under mutex.
    struct ShadowStats {
        std::uint64_t submits = 0;
        std::uint64_t waits = 0;
        std::uint64_t maps = 0;          // maps that copied the whole allocation in
        std::uint64_t compared = 0;      // guest bytes checked against the snapshot
        std::uint64_t driver_read = 0;   // driver-mapping bytes checked after waits
        std::uint64_t pushed = 0;        // bytes copied guest -> driver
        std::uint64_t pulled = 0;        // bytes copied driver -> guest
        std::uint64_t ns = 0;
        std::uint64_t wait_ns = 0;       // the part of ns spent after waits
        std::chrono::steady_clock::time_point since{};
    } shadow_stats;
    std::unordered_map<void*, VkObj*> queues;
    std::unordered_map<std::uint64_t, std::vector<VkObj*>> pools;
};

std::uint64_t Key(VkDeviceMemory memory) {
    return static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(memory));
}

std::size_t HostPage() {
    static const std::size_t page = static_cast<std::size_t>(::sysconf(_SC_PAGESIZE));
    return page;
}

std::byte* GuestPtr(std::uint32_t guest) {
    return reinterpret_cast<std::byte*>(g_registry->Arena().Ptr(guest));
}

const VkCommandInfo* FindCommand(std::string_view name) {
    static const auto* table = [] {
        auto* map = new std::unordered_map<std::string_view, const VkCommandInfo*>;
        for (const VkCommandInfo& info : kVkCommands) {
            (*map)[info.name] = &info;
        }
        return map;
    }();
    auto it = table->find(name);
    return it == table->end() ? nullptr : it->second;
}

bool ExtensionBridged(std::string_view name, int level) {
    for (const VkExtensionInfo& info : kVkExtensions) {
        if (info.level == level && name == info.name) {
            return true;
        }
    }
    return false;
}

// Writes a Vulkan "count + array" answer: the count alone when the array is
// null, otherwise as many elements as fit and VK_INCOMPLETE if some did not.
template <class Write>
VkResult WriteList(Cx& c, std::uint32_t g_count, std::uint32_t g_items, std::uint32_t total,
                   std::uint32_t element_size, Write write) {
    std::byte* count = c.GW(g_count, 4);
    if (count == nullptr) {
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    if (g_items == 0) {
        St<std::uint32_t>(count, total);
        return VK_SUCCESS;
    }
    const std::uint32_t room = std::min(Ld<std::uint32_t>(count), total);
    std::byte* items = c.GW(g_items, static_cast<std::size_t>(room) * element_size);
    if (room != 0 && items == nullptr) {
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    for (std::uint32_t i = 0; i < room; ++i) {
        write(i, items + static_cast<std::size_t>(i) * element_size);
    }
    St<std::uint32_t>(count, room);
    return room < total ? VK_INCOMPLETE : VK_SUCCESS;
}

void ReturnResult(HleCall& call, VkResult result) {
    call.Return(static_cast<std::uint32_t>(result));
}

std::vector<VkExtensionProperties> HostInstanceExtensions() {
    Loader& loader = HostLoader();
    std::vector<VkExtensionProperties> list;
    auto enumerate = loader.global.vkEnumerateInstanceExtensionProperties;
    std::uint32_t count = 0;
    if (enumerate == nullptr || enumerate(nullptr, &count, nullptr) < 0) {
        return list;
    }
    list.resize(count);
    if (enumerate(nullptr, &count, list.data()) < 0) {
        list.clear();
    }
    list.resize(count);
    return list;
}

std::vector<VkExtensionProperties> HostDeviceExtensions(InstanceState* inst,
                                                        VkPhysicalDevice physical) {
    std::vector<VkExtensionProperties> list;
    auto enumerate = inst->it.vkEnumerateDeviceExtensionProperties;
    std::uint32_t count = 0;
    if (enumerate == nullptr || enumerate(physical, nullptr, &count, nullptr) < 0) {
        return list;
    }
    list.resize(count);
    if (enumerate(physical, nullptr, &count, list.data()) < 0) {
        list.clear();
    }
    list.resize(count);
    return list;
}

bool HasExtension(const std::vector<VkExtensionProperties>& list, std::string_view name) {
    for (const VkExtensionProperties& e : list) {
        if (name == e.extensionName) {
            return true;
        }
    }
    return false;
}

// ---- global commands ------------------------------------------------------------

void C_vkGetInstanceProcAddr(HleCall& call) {
    Cx c(call);
    const std::uint32_t g_instance = call.Arg(vkarg::vkGetInstanceProcAddr_instance);
    const char* name = c.Str(call.Arg(vkarg::vkGetInstanceProcAddr_pName));
    if (name == nullptr || g_registry == nullptr) {
        call.Return(0);
        return;
    }
    const VkCommandInfo* info = FindCommand(name);
    std::uint32_t answer = 0;
    if (info != nullptr) {
        if (info->level == 0 || std::strcmp(name, "vkGetInstanceProcAddr") == 0) {
            answer = g_registry->Resolve(name);
        } else if (VkObj* o = ObjFromGuest(g_instance); o != nullptr && o->inst != nullptr) {
            Loader& loader = HostLoader();
            if (loader.gipa != nullptr && loader.gipa(o->inst->host, name) != nullptr) {
                answer = g_registry->Resolve(name);
            }
        }
    }
    if (answer == 0) {
        LogOnce("vkGetInstanceProcAddr: not offered:", name);
    }
    call.Return(answer);
}

void C_vkGetDeviceProcAddr(HleCall& call) {
    Cx c(call);
    VkObj* o = c.Obj(call.Arg(vkarg::vkGetDeviceProcAddr_device));
    const char* name = c.Str(call.Arg(vkarg::vkGetDeviceProcAddr_pName));
    if (name == nullptr || o == nullptr || o->dt == nullptr || g_registry == nullptr) {
        call.Return(0);
        return;
    }
    std::uint32_t answer = 0;
    const VkCommandInfo* info = FindCommand(name);
    if (std::strcmp(name, "vkGetDeviceProcAddr") == 0) {
        answer = g_registry->Resolve(name);
    } else if (info != nullptr && info->level == 2 && DeviceTableEntry(o->dt, name) != nullptr) {
        answer = g_registry->Resolve(name);
    }
    if (answer == 0) {
        LogOnce("vkGetDeviceProcAddr: not offered:", name);
    }
    call.Return(answer);
}

void C_vkEnumerateInstanceVersion(HleCall& call) {
    Cx c(call);
    std::byte* out = c.GW(call.Arg(vkarg::vkEnumerateInstanceVersion_pApiVersion), 4);
    if (out == nullptr) {
        ReturnResult(call, VK_ERROR_INITIALIZATION_FAILED);
        return;
    }
    Loader& loader = HostLoader();
    std::uint32_t version = VK_API_VERSION_1_0;
    if (loader.global.vkEnumerateInstanceVersion != nullptr) {
        loader.global.vkEnumerateInstanceVersion(&version);
    }
    St<std::uint32_t>(out, std::min(version, kMaxApi));
    ReturnResult(call, VK_SUCCESS);
}

void C_vkEnumerateInstanceExtensionProperties(HleCall& call) {
    Cx c(call);
    if (call.Arg(vkarg::vkEnumerateInstanceExtensionProperties_pLayerName) != 0) {
        ReturnResult(call, VK_ERROR_LAYER_NOT_PRESENT);
        return;
    }
    std::vector<VkExtensionProperties> offered;
    for (const VkExtensionProperties& e : HostInstanceExtensions()) {
        if (ExtensionBridged(e.extensionName, 1)) {
            offered.push_back(e);
        }
    }
    ReturnResult(call, WriteList(c, call.Arg(vkarg::vkEnumerateInstanceExtensionProperties_pPropertyCount),
                                 call.Arg(vkarg::vkEnumerateInstanceExtensionProperties_pProperties),
                                 static_cast<std::uint32_t>(offered.size()),
                                 sizeof(VkExtensionProperties),
                                 [&](std::uint32_t i, std::byte* p) {
                                     std::memcpy(p, &offered[i], sizeof(VkExtensionProperties));
                                 }));
}

void C_vkEnumerateInstanceLayerProperties(HleCall& call) {
    Cx c(call);
    ReturnResult(call, WriteList(c, call.Arg(vkarg::vkEnumerateInstanceLayerProperties_pPropertyCount),
                                 call.Arg(vkarg::vkEnumerateInstanceLayerProperties_pProperties), 0,
                                 sizeof(VkLayerProperties), [](std::uint32_t, std::byte*) {}));
}

void C_vkEnumerateDeviceLayerProperties(HleCall& call) {
    Cx c(call);
    ReturnResult(call, WriteList(c, call.Arg(vkarg::vkEnumerateDeviceLayerProperties_pPropertyCount),
                                 call.Arg(vkarg::vkEnumerateDeviceLayerProperties_pProperties), 0,
                                 sizeof(VkLayerProperties), [](std::uint32_t, std::byte*) {}));
}

void C_vkEnumerateDeviceExtensionProperties(HleCall& call) {
    Cx c(call);
    VkObj* o = c.Obj(call.Arg(vkarg::vkEnumerateDeviceExtensionProperties_physicalDevice));
    if (o == nullptr || o->kind != Kind::kPhysicalDevice) {
        ReturnResult(call, VK_ERROR_INITIALIZATION_FAILED);
        return;
    }
    if (call.Arg(vkarg::vkEnumerateDeviceExtensionProperties_pLayerName) != 0) {
        ReturnResult(call, VK_ERROR_LAYER_NOT_PRESENT);
        return;
    }
    std::vector<VkExtensionProperties> offered;
    for (const VkExtensionProperties& e :
         HostDeviceExtensions(o->inst, reinterpret_cast<VkPhysicalDevice>(o->host))) {
        if (ExtensionBridged(e.extensionName, 2)) {
            offered.push_back(e);
        }
    }
    ReturnResult(call, WriteList(c, call.Arg(vkarg::vkEnumerateDeviceExtensionProperties_pPropertyCount),
                                 call.Arg(vkarg::vkEnumerateDeviceExtensionProperties_pProperties),
                                 static_cast<std::uint32_t>(offered.size()),
                                 sizeof(VkExtensionProperties),
                                 [&](std::uint32_t i, std::byte* p) {
                                     std::memcpy(p, &offered[i], sizeof(VkExtensionProperties));
                                 }));
}

// ---- instance -------------------------------------------------------------------

void C_vkCreateInstance(HleCall& call) {
    Cx c(call);
    Loader& loader = HostLoader();
    if (loader.global.vkCreateInstance == nullptr) {
        ReturnResult(call, VK_ERROR_INITIALIZATION_FAILED);
        return;
    }
    VkInstanceCreateInfo* info = c.StructArray<VkInstanceCreateInfo>(
        call.Arg(vkarg::vkCreateInstance_pCreateInfo), 1, kGs_VkInstanceCreateInfo,
        In_VkInstanceCreateInfo);
    std::byte* out = c.GW(call.Arg(vkarg::vkCreateInstance_pInstance), 4);
    if (c.bad || info == nullptr || out == nullptr) {
        ReturnResult(call, VK_ERROR_INITIALIZATION_FAILED);
        return;
    }
    if (info->enabledLayerCount != 0) {
        ARMBAT_LOG_WARN(kTag, "vulkan: vkCreateInstance asked for %u layer(s); none are offered",
                        info->enabledLayerCount);
        ReturnResult(call, VK_ERROR_LAYER_NOT_PRESENT);
        return;
    }
    std::string names;
    for (std::uint32_t i = 0; i < info->enabledExtensionCount; ++i) {
        const char* name = info->ppEnabledExtensionNames[i];
        if (name == nullptr || !ExtensionBridged(name, 1)) {
            ARMBAT_LOG_WARN(kTag, "vulkan: vkCreateInstance: extension %s is not bridged",
                            name != nullptr ? name : "(null)");
            ReturnResult(call, VK_ERROR_EXTENSION_NOT_PRESENT);
            return;
        }
        names += std::string(names.empty() ? "" : " ") + name;
    }
    // The bridge's own memory paths use 1.1 instance calls
    // (vkGetPhysicalDeviceExternalBufferProperties, ...Features2): ask for at
    // least 1.1 when the host has it. What the guest sees stays its own.
    std::uint32_t host_version = VK_API_VERSION_1_0;
    if (loader.global.vkEnumerateInstanceVersion != nullptr) {
        loader.global.vkEnumerateInstanceVersion(&host_version);
    }
    VkApplicationInfo app{};
    if (info->pApplicationInfo != nullptr) {
        app = *info->pApplicationInfo;
    } else {
        app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    }
    std::uint32_t wanted = std::max<std::uint32_t>(app.apiVersion, VK_API_VERSION_1_0);
    if (host_version >= VK_API_VERSION_1_1) {
        wanted = std::max<std::uint32_t>(wanted, VK_API_VERSION_1_1);
    }
    app.apiVersion = std::min(wanted, kMaxApi);
    info->pApplicationInfo = &app;

    VkInstance instance = VK_NULL_HANDLE;
    const VkResult result = loader.global.vkCreateInstance(
        info, HostAllocator(call.Arg(vkarg::vkCreateInstance_pAllocator)), &instance);
    ARMBAT_LOG_INFO(kTag, "vulkan: vkCreateInstance api %u.%u (host loader %u.%u.%u) extensions [%s]: %d",
                    VK_API_VERSION_MAJOR(app.apiVersion), VK_API_VERSION_MINOR(app.apiVersion),
                    VK_API_VERSION_MAJOR(host_version), VK_API_VERSION_MINOR(host_version),
                    VK_API_VERSION_PATCH(host_version), names.c_str(), static_cast<int>(result));
    if (result != VK_SUCCESS) {
        ReturnResult(call, result);
        return;
    }
    auto* state = new InstanceState;
    state->host = instance;
    state->api = app.apiVersion;
    LoadInstanceTable(loader.gipa, instance, &state->it);
    auto* object = new VkObj;
    object->host = instance;
    object->kind = Kind::kInstance;
    object->it = &state->it;
    object->inst = state;
    const std::uint32_t guest = NewObj(object);
    // Physical devices get their guest handles now, so a struct that returns
    // one (VkPhysicalDeviceGroupProperties) always finds it.
    std::uint32_t count = 0;
    if (state->it.vkEnumeratePhysicalDevices != nullptr &&
        state->it.vkEnumeratePhysicalDevices(instance, &count, nullptr) >= 0) {
        std::vector<VkPhysicalDevice> devices(count);
        state->it.vkEnumeratePhysicalDevices(instance, &count, devices.data());
        for (std::uint32_t i = 0; i < count; ++i) {
            auto* pd = new VkObj;
            pd->host = devices[i];
            pd->kind = Kind::kPhysicalDevice;
            pd->it = &state->it;
            pd->inst = state;
            NewObj(pd);
            state->physical.push_back(pd);
        }
    }
    St<std::uint32_t>(out, guest);
    ReturnResult(call, VK_SUCCESS);
}

void C_vkDestroyInstance(HleCall& call) {
    Cx c(call);
    VkObj* o = c.Obj(call.Arg(vkarg::vkDestroyInstance_instance));
    if (o == nullptr || o->kind != Kind::kInstance) {
        return;
    }
    InstanceState* state = o->inst;
    if (state->it.vkDestroyInstance != nullptr) {
        state->it.vkDestroyInstance(state->host,
                                    HostAllocator(call.Arg(vkarg::vkDestroyInstance_pAllocator)));
    }
    for (VkObj* pd : state->physical) {
        DropObj(pd);
    }
    DropObj(o);
    delete state;
}

void C_vkEnumeratePhysicalDevices(HleCall& call) {
    Cx c(call);
    VkObj* o = c.Obj(call.Arg(vkarg::vkEnumeratePhysicalDevices_instance));
    if (o == nullptr || o->kind != Kind::kInstance) {
        ReturnResult(call, VK_ERROR_INITIALIZATION_FAILED);
        return;
    }
    const auto& list = o->inst->physical;
    ReturnResult(call, WriteList(c, call.Arg(vkarg::vkEnumeratePhysicalDevices_pPhysicalDeviceCount),
                                 call.Arg(vkarg::vkEnumeratePhysicalDevices_pPhysicalDevices),
                                 static_cast<std::uint32_t>(list.size()), 4,
                                 [&](std::uint32_t i, std::byte* p) {
                                     St<std::uint32_t>(p, list[i]->guest);
                                 }));
}

// ---- device -----------------------------------------------------------------------

MapTier ForcedTier(MapTier best, bool host_ok, bool fd_ok) {
    std::string value;
    if (const char* env = std::getenv("THROWBACK32_VK_MAP")) {
        value = env;
    } else {
        value = LogSwitch("debug.armbat.vkmap");
    }
    if (value == "shadow") {
        return MapTier::kShadow;
    }
    if (value == "host" && host_ok) {
        return MapTier::kHost;
    }
    if (value == "fd" && fd_ok) {
        return MapTier::kFd;
    }
    return best;
}

// Chooses how this device's memory reaches the guest window, and adds the
// extensions and features that needs. Never fails: shadow always works.
void ChooseTier(DeviceState* dev, const std::vector<VkExtensionProperties>& host_ext,
                std::vector<const char*>* extensions, VkPhysicalDeviceMapMemoryPlacedFeaturesEXT* placed,
                bool* chain_placed, std::string* why) {
    InstanceTable& it = dev->inst->it;
    const bool has_features2 = it.vkGetPhysicalDeviceFeatures2 != nullptr &&
                               it.vkGetPhysicalDeviceProperties2 != nullptr;
    auto add = [extensions](const char* name) {
        for (const char* existing : *extensions) {
            if (std::strcmp(existing, name) == 0) {
                return;
            }
        }
        extensions->push_back(name);
    };
    MapTier best = MapTier::kShadow;
    if (has_features2 && HasExtension(host_ext, VK_EXT_MAP_MEMORY_PLACED_EXTENSION_NAME) &&
        HasExtension(host_ext, VK_KHR_MAP_MEMORY_2_EXTENSION_NAME)) {
        VkPhysicalDeviceMapMemoryPlacedFeaturesEXT features{};
        features.sType = kStypeMapPlacedFeatures;
        VkPhysicalDeviceFeatures2 f2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &features, {}};
        it.vkGetPhysicalDeviceFeatures2(dev->physical, &f2);
        VkPhysicalDeviceMapMemoryPlacedPropertiesEXT props{};
        props.sType = kStypeMapPlacedProperties;
        VkPhysicalDeviceProperties2 p2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &props, {}};
        it.vkGetPhysicalDeviceProperties2(dev->physical, &p2);
        if (features.memoryMapPlaced && features.memoryUnmapReserve) {
            best = MapTier::kPlaced;
            dev->placed_alignment = props.minPlacedMemoryMapAlignment;
        } else {
            *why += "placed extension without memoryMapPlaced+memoryUnmapReserve; ";
        }
    } else {
        *why += "no VK_EXT_map_memory_placed; ";
    }
    // Exported fds only on request (THROWBACK32_VK_MAP=fd) until a phone run
    // proves the GPU sees the guest's writes; the log says when the driver
    // could.
    bool fd_ok = false;
    if (it.vkGetPhysicalDeviceExternalBufferProperties != nullptr &&
        HasExtension(host_ext, VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME)) {
        const bool dma_buf = HasExtension(host_ext, VK_EXT_EXTERNAL_MEMORY_DMA_BUF_EXTENSION_NAME);
        for (const auto type : {VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT,
                                VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT}) {
            if (type == VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT && !dma_buf) {
                continue;
            }
            VkPhysicalDeviceExternalBufferInfo query{};
            query.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_BUFFER_INFO;
            query.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
                          VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                          VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT;
            query.handleType = type;
            VkExternalBufferProperties answer{};
            answer.sType = VK_STRUCTURE_TYPE_EXTERNAL_BUFFER_PROPERTIES;
            it.vkGetPhysicalDeviceExternalBufferProperties(dev->physical, &query, &answer);
            const VkExternalMemoryFeatureFlags flags =
                answer.externalMemoryProperties.externalMemoryFeatures;
            // Dedicated-only export (Adreno's opaque fd) would need every
            // buffer created for export, and the driver then demands a
            // dedicated allocation for each: see VkChainExternalBuffer.
            if ((flags & VK_EXTERNAL_MEMORY_FEATURE_EXPORTABLE_BIT) != 0 &&
                (flags & VK_EXTERNAL_MEMORY_FEATURE_DEDICATED_ONLY_BIT) == 0) {
                fd_ok = true;
                dev->export_type = type;
                break;
            }
            if ((flags & VK_EXTERNAL_MEMORY_FEATURE_EXPORTABLE_BIT) != 0) {
                *why += type == VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT
                            ? "dma-buf export is dedicated-only; "
                            : "opaque fd export is dedicated-only; ";
            }
        }
        *why += fd_ok ? "fd export possible, on request only; " : "no fd export for pooled buffers; ";
    } else {
        *why += "no VK_KHR_external_memory_fd; ";
    }
    // Host pointer import: the driver uses guest window pages as the memory.
    // Enabled whenever offered so the device probe can report it; the tier
    // only on request (THROWBACK32_VK_MAP=host) until a phone run proves it.
    if (has_features2 && HasExtension(host_ext, VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME)) {
        VkPhysicalDeviceExternalMemoryHostPropertiesEXT props{};
        props.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_MEMORY_HOST_PROPERTIES_EXT;
        VkPhysicalDeviceProperties2 p2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &props, {}};
        it.vkGetPhysicalDeviceProperties2(dev->physical, &p2);
        dev->host_import = props.minImportedHostPointerAlignment != 0 &&
                           std::has_single_bit(props.minImportedHostPointerAlignment);
        dev->host_import_alignment =
            std::max<VkDeviceSize>(props.minImportedHostPointerAlignment, HostPage());
    }
    if (dev->host_import) {
        if (HasExtension(host_ext, VK_KHR_EXTERNAL_MEMORY_EXTENSION_NAME)) {
            add(VK_KHR_EXTERNAL_MEMORY_EXTENSION_NAME);
        }
        add(VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME);
    }
    dev->tier = ForcedTier(best, dev->host_import, fd_ok);
    if (dev->tier != best) {
        *why += std::string("forced from ") + TierName(best) + "; ";
    }
    if (dev->tier == MapTier::kPlaced) {
        add(VK_KHR_MAP_MEMORY_2_EXTENSION_NAME);
        add(VK_EXT_MAP_MEMORY_PLACED_EXTENSION_NAME);
        placed->sType = kStypeMapPlacedFeatures;
        placed->memoryMapPlaced = VK_TRUE;
        placed->memoryUnmapReserve = VK_TRUE;
        *chain_placed = true;
    } else if (dev->tier == MapTier::kFd) {
        if (HasExtension(host_ext, VK_KHR_EXTERNAL_MEMORY_EXTENSION_NAME)) {
            add(VK_KHR_EXTERNAL_MEMORY_EXTENSION_NAME);
        }
        add(VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME);
        if (dev->export_type == VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT) {
            add(VK_EXT_EXTERNAL_MEMORY_DMA_BUF_EXTENSION_NAME);
        }
    }
}

// One line per device: which ways exist to put driver memory and guest window
// pages together, so a log answers "can this driver avoid shadow maps for
// allocations that are not dedicated?". Buffer handle types: E exportable,
// I importable, D dedicated only; "host pointer" is the memory types a page of
// the guest window can be imported as.
void LogImportOptions(DeviceState* dev, const std::vector<VkExtensionProperties>& host_ext) {
    InstanceTable& it = dev->inst->it;
    std::string line;
    if (it.vkGetPhysicalDeviceExternalBufferProperties != nullptr) {
        const struct {
            VkExternalMemoryHandleTypeFlagBits type;
            const char* name;
            const char* extension;
        } kinds[] = {
            {VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT, "opaque-fd", VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME},
            {VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT, "dma-buf", VK_EXT_EXTERNAL_MEMORY_DMA_BUF_EXTENSION_NAME},
            {VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT, "host-allocation",
             VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME},
            {VK_EXTERNAL_MEMORY_HANDLE_TYPE_ANDROID_HARDWARE_BUFFER_BIT_ANDROID, "ahb",
             VK_ANDROID_EXTERNAL_MEMORY_ANDROID_HARDWARE_BUFFER_EXTENSION_NAME},
        };
        for (const auto& kind : kinds) {
            line += kind.name;
            if (!HasExtension(host_ext, kind.extension)) {
                line += " -; ";
                continue;
            }
            VkPhysicalDeviceExternalBufferInfo query{};
            query.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_BUFFER_INFO;
            query.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
                          VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
            query.handleType = kind.type;
            VkExternalBufferProperties answer{};
            answer.sType = VK_STRUCTURE_TYPE_EXTERNAL_BUFFER_PROPERTIES;
            it.vkGetPhysicalDeviceExternalBufferProperties(dev->physical, &query, &answer);
            const VkExternalMemoryFeatureFlags flags = answer.externalMemoryProperties.externalMemoryFeatures;
            line += ' ';
            line += (flags & VK_EXTERNAL_MEMORY_FEATURE_EXPORTABLE_BIT) != 0 ? 'E' : '.';
            line += (flags & VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT) != 0 ? 'I' : '.';
            line += (flags & VK_EXTERNAL_MEMORY_FEATURE_DEDICATED_ONLY_BIT) != 0 ? 'D' : '.';
            line += "; ";
        }
    }
    line += "host pointer ";
    if (!dev->host_import) {
        line += "-";
    } else {
        const auto length = static_cast<std::uint32_t>(dev->host_import_alignment * 2);
        const std::uint32_t reserve = AllocateGuestAnonymous(length);
        if (reserve == 0) {
            line += "? (no window space)";
        } else {
            const std::uint64_t align = dev->host_import_alignment;
            const auto guest = static_cast<std::uint32_t>((reserve + align - 1) / align * align);
            VkMemoryHostPointerPropertiesEXT props{};
            props.sType = VK_STRUCTURE_TYPE_MEMORY_HOST_POINTER_PROPERTIES_EXT;
            const VkResult result = dev->host_pointer_properties(
                dev->host, VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT, GuestPtr(guest), &props);
            char text[96];
            std::snprintf(text, sizeof text, "types 0x%x (result %d, alignment %llu)", props.memoryTypeBits,
                          static_cast<int>(result), static_cast<unsigned long long>(align));
            line += text;
            ReleaseGuestAnonymous(reserve, length);
        }
    }
    std::string types;
    for (std::uint32_t i = 0; i < dev->memory_properties.memoryTypeCount; ++i) {
        char text[32];
        std::snprintf(text, sizeof text, "%s%u:0x%x", types.empty() ? "" : " ", i,
                      dev->memory_properties.memoryTypes[i].propertyFlags);
        types += text;
    }
    ARMBAT_LOG_INFO(kTag, "vulkan: memory import options: %s; memory types [%s]", line.c_str(), types.c_str());
}

void C_vkCreateDevice(HleCall& call) {
    Cx c(call);
    VkObj* po = c.Obj(call.Arg(vkarg::vkCreateDevice_physicalDevice));
    if (po == nullptr || po->kind != Kind::kPhysicalDevice) {
        ReturnResult(call, VK_ERROR_INITIALIZATION_FAILED);
        return;
    }
    VkDeviceCreateInfo* info = c.StructArray<VkDeviceCreateInfo>(
        call.Arg(vkarg::vkCreateDevice_pCreateInfo), 1, kGs_VkDeviceCreateInfo, In_VkDeviceCreateInfo);
    std::byte* out = c.GW(call.Arg(vkarg::vkCreateDevice_pDevice), 4);
    if (c.bad || info == nullptr || out == nullptr) {
        ReturnResult(call, VK_ERROR_INITIALIZATION_FAILED);
        return;
    }
    InstanceState* inst = po->inst;
    const auto physical = reinterpret_cast<VkPhysicalDevice>(po->host);
    std::vector<const char*> extensions;
    std::string names;
    for (std::uint32_t i = 0; i < info->enabledExtensionCount; ++i) {
        const char* name = info->ppEnabledExtensionNames[i];
        if (name == nullptr || !ExtensionBridged(name, 2)) {
            ARMBAT_LOG_WARN(kTag, "vulkan: vkCreateDevice: extension %s is not bridged",
                            name != nullptr ? name : "(null)");
            ReturnResult(call, VK_ERROR_EXTENSION_NOT_PRESENT);
            return;
        }
        extensions.push_back(name);
        names += std::string(names.empty() ? "" : " ") + name;
    }
    auto* dev = new DeviceState;
    dev->physical = physical;
    dev->inst = inst;
    const std::vector<VkExtensionProperties> host_ext = HostDeviceExtensions(inst, physical);
    VkPhysicalDeviceMapMemoryPlacedFeaturesEXT placed{};
    bool chain_placed = false;
    std::string why;
    const std::size_t asked = extensions.size();
    ChooseTier(dev, host_ext, &extensions, &placed, &chain_placed, &why);
    if (chain_placed) {
        placed.pNext = const_cast<void*>(info->pNext);
        info->pNext = &placed;
    }
    info->enabledLayerCount = 0;
    info->ppEnabledLayerNames = nullptr;
    info->enabledExtensionCount = static_cast<std::uint32_t>(extensions.size());
    info->ppEnabledExtensionNames = extensions.empty() ? nullptr : extensions.data();

    VkDevice device = VK_NULL_HANDLE;
    const VkAllocationCallbacks* const allocator =
        HostAllocator(call.Arg(vkarg::vkCreateDevice_pAllocator));
    VkResult result = inst->it.vkCreateDevice(physical, info, allocator, &device);
    if (result != VK_SUCCESS && (dev->tier != MapTier::kShadow || dev->host_import)) {
        // The extra extensions are the bridge's, not the guest's: never let
        // them cost the guest its device.
        ARMBAT_LOG_WARN(kTag, "vulkan: vkCreateDevice with the %s memory path failed (%d); retrying "
                              "with shadow maps", TierName(dev->tier), static_cast<int>(result));
        extensions.resize(asked);
        if (chain_placed) {
            info->pNext = placed.pNext;
        }
        info->enabledExtensionCount = static_cast<std::uint32_t>(extensions.size());
        info->ppEnabledExtensionNames = extensions.empty() ? nullptr : extensions.data();
        dev->tier = MapTier::kShadow;
        dev->host_import = false;
        why += "device creation with it failed; ";
        result = inst->it.vkCreateDevice(physical, info, allocator, &device);
    }
    VkPhysicalDeviceProperties properties{};
    inst->it.vkGetPhysicalDeviceProperties(physical, &properties);
    ARMBAT_LOG_INFO(kTag, "vulkan: vkCreateDevice on %s (api %u.%u.%u, driver 0x%x) extensions [%s]: %d",
                    properties.deviceName, VK_API_VERSION_MAJOR(properties.apiVersion),
                    VK_API_VERSION_MINOR(properties.apiVersion),
                    VK_API_VERSION_PATCH(properties.apiVersion), properties.driverVersion,
                    names.c_str(), static_cast<int>(result));
    if (result != VK_SUCCESS) {
        delete dev;
        ReturnResult(call, result);
        return;
    }
    dev->host = device;
    LoadDeviceTable(inst->it.vkGetDeviceProcAddr, device, &dev->dt);
    inst->it.vkGetPhysicalDeviceMemoryProperties(physical, &dev->memory_properties);
    if (dev->tier == MapTier::kPlaced) {
        dev->map2 = reinterpret_cast<PFN_vkMapMemory2KHR>(
            inst->it.vkGetDeviceProcAddr(device, "vkMapMemory2KHR"));
        dev->unmap2 = reinterpret_cast<PFN_vkUnmapMemory2KHR>(
            inst->it.vkGetDeviceProcAddr(device, "vkUnmapMemory2KHR"));
        if (dev->map2 == nullptr || dev->unmap2 == nullptr) {
            dev->tier = MapTier::kShadow;
            why += "vkMapMemory2KHR missing; ";
        }
    } else if (dev->tier == MapTier::kFd) {
        dev->get_memory_fd = reinterpret_cast<PFN_vkGetMemoryFdKHR>(
            inst->it.vkGetDeviceProcAddr(device, "vkGetMemoryFdKHR"));
        if (dev->get_memory_fd == nullptr) {
            dev->tier = MapTier::kShadow;
            why += "vkGetMemoryFdKHR missing; ";
        }
    }
    if (dev->host_import) {
        dev->host_pointer_properties = reinterpret_cast<PFN_vkGetMemoryHostPointerPropertiesEXT>(
            inst->it.vkGetDeviceProcAddr(device, "vkGetMemoryHostPointerPropertiesEXT"));
        dev->host_import = dev->host_pointer_properties != nullptr;
    }
    if (dev->tier == MapTier::kHost && !dev->host_import) {
        dev->tier = MapTier::kShadow;
        why += "vkGetMemoryHostPointerPropertiesEXT missing; ";
    }
    LogImportOptions(dev, host_ext);
    ARMBAT_LOG_INFO(kTag, "vulkan: memory maps: %s (%s%s)", TierName(dev->tier),
                    why.empty() ? "best available" : why.c_str(),
                    dev->tier == MapTier::kFd
                        ? (dev->export_type == VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT
                               ? " dma-buf"
                               : " opaque fd")
                        : "");
    auto* object = new VkObj;
    object->host = device;
    object->kind = Kind::kDevice;
    object->dt = &dev->dt;
    object->inst = inst;
    object->dev = dev;
    St<std::uint32_t>(out, NewObj(object));
    ReturnResult(call, VK_SUCCESS);
}

void ReleaseMapping(DeviceState* dev, Mem* mem);

void C_vkDestroyDevice(HleCall& call) {
    Cx c(call);
    VkObj* o = c.Obj(call.Arg(vkarg::vkDestroyDevice_device));
    if (o == nullptr || o->kind != Kind::kDevice) {
        return;
    }
    DeviceState* dev = o->dev;
    // Host tier pages are the driver's memory: they go back to the window only
    // once the device (and every allocation still in it) is gone.
    std::vector<std::pair<std::uint32_t, std::uint32_t>> host_pages;
    {
        std::lock_guard<std::mutex> lock(dev->mutex);
        for (auto& [key, mem] : dev->memories) {
            if (mem->tier == MapTier::kHost) {
                host_pages.emplace_back(mem->reserve, mem->reserve_length);
            } else {
                ReleaseMapping(dev, mem.get());
            }
        }
        dev->memories.clear();
    }
    if (dev->dt.vkDestroyDevice != nullptr) {
        dev->dt.vkDestroyDevice(dev->host,
                                HostAllocator(call.Arg(vkarg::vkDestroyDevice_pAllocator)));
    }
    for (const auto& [reserve, length] : host_pages) {
        ReleaseGuestAnonymous(reserve, length);
    }
    for (auto& [host, queue] : dev->queues) {
        DropObj(queue);
    }
    for (auto& [pool, buffers] : dev->pools) {
        for (VkObj* buffer : buffers) {
            DropObj(buffer);
        }
    }
    DropObj(o);
    delete dev;
}

VkObj* QueueObject(VkObj* device_object, VkQueue queue) {
    DeviceState* dev = device_object->dev;
    std::lock_guard<std::mutex> lock(dev->mutex);
    auto it = dev->queues.find(queue);
    if (it != dev->queues.end()) {
        return it->second;
    }
    auto* object = new VkObj;
    object->host = queue;
    object->kind = Kind::kQueue;
    object->dt = &dev->dt;
    object->inst = dev->inst;
    object->dev = dev;
    NewObj(object);
    dev->queues[queue] = object;
    return object;
}

void C_vkGetDeviceQueue(HleCall& call) {
    Cx c(call);
    VkObj* o = c.Obj(call.Arg(vkarg::vkGetDeviceQueue_device));
    std::byte* out = c.GW(call.Arg(vkarg::vkGetDeviceQueue_pQueue), 4);
    if (o == nullptr || o->kind != Kind::kDevice || out == nullptr) {
        return;
    }
    VkQueue queue = VK_NULL_HANDLE;
    o->dt->vkGetDeviceQueue(o->dev->host, call.Arg(vkarg::vkGetDeviceQueue_queueFamilyIndex),
                            call.Arg(vkarg::vkGetDeviceQueue_queueIndex), &queue);
    St<std::uint32_t>(out, queue == VK_NULL_HANDLE ? 0 : QueueObject(o, queue)->guest);
}

void C_vkGetDeviceQueue2(HleCall& call) {
    Cx c(call);
    VkObj* o = c.Obj(call.Arg(vkarg::vkGetDeviceQueue2_device));
    VkDeviceQueueInfo2* info = c.StructArray<VkDeviceQueueInfo2>(
        call.Arg(vkarg::vkGetDeviceQueue2_pQueueInfo), 1, kGs_VkDeviceQueueInfo2, In_VkDeviceQueueInfo2);
    std::byte* out = c.GW(call.Arg(vkarg::vkGetDeviceQueue2_pQueue), 4);
    if (o == nullptr || o->kind != Kind::kDevice || out == nullptr || info == nullptr || c.bad ||
        o->dt->vkGetDeviceQueue2 == nullptr) {
        return;
    }
    VkQueue queue = VK_NULL_HANDLE;
    o->dt->vkGetDeviceQueue2(o->dev->host, info, &queue);
    St<std::uint32_t>(out, queue == VK_NULL_HANDLE ? 0 : QueueObject(o, queue)->guest);
}

// ---- command buffers ------------------------------------------------------------

void C_vkAllocateCommandBuffers(HleCall& call) {
    Cx c(call);
    VkObj* o = c.Obj(call.Arg(vkarg::vkAllocateCommandBuffers_device));
    VkCommandBufferAllocateInfo* info = c.StructArray<VkCommandBufferAllocateInfo>(
        call.Arg(vkarg::vkAllocateCommandBuffers_pAllocateInfo), 1, kGs_VkCommandBufferAllocateInfo,
        In_VkCommandBufferAllocateInfo);
    if (o == nullptr || o->kind != Kind::kDevice || info == nullptr || c.bad) {
        ReturnResult(call, VK_ERROR_INITIALIZATION_FAILED);
        return;
    }
    const std::uint32_t count = info->commandBufferCount;
    std::byte* out = c.GW(call.Arg(vkarg::vkAllocateCommandBuffers_pCommandBuffers), 4 * count);
    if (count != 0 && out == nullptr) {
        ReturnResult(call, VK_ERROR_INITIALIZATION_FAILED);
        return;
    }
    std::vector<VkCommandBuffer> buffers(count);
    const VkResult result = o->dt->vkAllocateCommandBuffers(o->dev->host, info, buffers.data());
    if (result != VK_SUCCESS) {
        ReturnResult(call, result);
        return;
    }
    DeviceState* dev = o->dev;
    std::lock_guard<std::mutex> lock(dev->mutex);
    auto& list = dev->pools[static_cast<std::uint64_t>(
        reinterpret_cast<std::uintptr_t>(info->commandPool))];
    for (std::uint32_t i = 0; i < count; ++i) {
        auto* object = new VkObj;
        object->host = buffers[i];
        object->kind = Kind::kCommandBuffer;
        object->dt = &dev->dt;
        object->inst = dev->inst;
        object->dev = dev;
        object->pool = info->commandPool;
        St<std::uint32_t>(out + 4 * i, NewObj(object));
        list.push_back(object);
    }
    ReturnResult(call, VK_SUCCESS);
}

void ForgetCommandBuffer(DeviceState* dev, VkObj* object) {
    auto it = dev->pools.find(static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(object->pool)));
    if (it != dev->pools.end()) {
        auto& list = it->second;
        list.erase(std::remove(list.begin(), list.end(), object), list.end());
    }
    DropObj(object);
}

void C_vkFreeCommandBuffers(HleCall& call) {
    Cx c(call);
    VkObj* o = c.Obj(call.Arg(vkarg::vkFreeCommandBuffers_device));
    const auto pool = FromU64<VkCommandPool>(Arg64(call, vkarg::vkFreeCommandBuffers_commandPool));
    const std::uint32_t count = call.Arg(vkarg::vkFreeCommandBuffers_commandBufferCount);
    const std::byte* words = c.G(call.Arg(vkarg::vkFreeCommandBuffers_pCommandBuffers), 4 * count);
    if (o == nullptr || o->kind != Kind::kDevice || (count != 0 && words == nullptr)) {
        return;
    }
    std::vector<VkCommandBuffer> host;
    std::vector<VkObj*> objects;
    for (std::uint32_t i = 0; i < count; ++i) {
        VkObj* buffer = ObjFromGuest(Ld<std::uint32_t>(words + 4 * i));
        if (buffer != nullptr && buffer->kind == Kind::kCommandBuffer) {
            host.push_back(reinterpret_cast<VkCommandBuffer>(buffer->host));
            objects.push_back(buffer);
        }
    }
    o->dt->vkFreeCommandBuffers(o->dev->host, pool, static_cast<std::uint32_t>(host.size()), host.data());
    std::lock_guard<std::mutex> lock(o->dev->mutex);
    for (VkObj* buffer : objects) {
        ForgetCommandBuffer(o->dev, buffer);
    }
}

void C_vkDestroyCommandPool(HleCall& call) {
    Cx c(call);
    VkObj* o = c.Obj(call.Arg(vkarg::vkDestroyCommandPool_device));
    const auto pool = FromU64<VkCommandPool>(Arg64(call, vkarg::vkDestroyCommandPool_commandPool));
    if (o == nullptr || o->kind != Kind::kDevice) {
        return;
    }
    o->dt->vkDestroyCommandPool(o->dev->host, pool,
                                HostAllocator(call.Arg(vkarg::vkDestroyCommandPool_pAllocator)));
    std::lock_guard<std::mutex> lock(o->dev->mutex);
    auto it = o->dev->pools.find(static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(pool)));
    if (it != o->dev->pools.end()) {
        for (VkObj* buffer : it->second) {
            DropObj(buffer);
        }
        o->dev->pools.erase(it);
    }
}

// ---- memory ---------------------------------------------------------------------

std::uint64_t PageUp(std::uint64_t value) {
    const std::uint64_t page = HostPage();
    return (value + page - 1) / page * page;
}

bool ChainHas(const void* chain, VkStructureType type) {
    for (auto* s = static_cast<const VkBaseInStructure*>(chain); s != nullptr; s = s->pNext) {
        if (s->sType == type) {
            return true;
        }
    }
    return false;
}

std::uint64_t BufferKey(VkBuffer buffer) {
    return static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(buffer));
}

// fd tier: whether this allocation may be exported. Exported memory may only
// be bound to a resource created for the handle type
// (VUID-vkBindBufferMemory-memory-02726); Adreno 830 dereferences a null
// pointer inside vkAllocateMemory when a dedicated buffer was not (run 90).
// So only a dedicated allocation of a buffer VkChainExternalBuffer created
// for export qualifies, and nothing the guest already exports or imports.
bool ExportableDedicated(DeviceState* dev, const void* chain) {
    const VkMemoryDedicatedAllocateInfo* dedicated = nullptr;
    for (auto* s = static_cast<const VkBaseInStructure*>(chain); s != nullptr; s = s->pNext) {
        switch (s->sType) {
        case VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO:
            dedicated = reinterpret_cast<const VkMemoryDedicatedAllocateInfo*>(s);
            break;
        case VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO:
        case VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR:
        case VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT:
        case VK_STRUCTURE_TYPE_IMPORT_ANDROID_HARDWARE_BUFFER_INFO_ANDROID:
            return false;
        default:
            break;
        }
    }
    if (dedicated == nullptr || dedicated->image != VK_NULL_HANDLE || dedicated->buffer == VK_NULL_HANDLE) {
        return false;
    }
    std::lock_guard<std::mutex> lock(dev->mutex);
    return dev->export_buffers.count(BufferKey(dedicated->buffer)) != 0;
}

// Host tier: makes the allocation out of fresh guest window pages, aligned as
// the driver asks, by chaining an import of them into *info. Returns the guest
// address (0: not possible, *info untouched); *reserve/*reserve_length are the
// window range to give back once the driver has freed the memory.
std::uint32_t PrepareHostImport(DeviceState* dev, VkMemoryAllocateInfo* info,
                                VkImportMemoryHostPointerInfoEXT* import_info, std::uint32_t* reserve,
                                std::uint32_t* reserve_length) {
    const std::uint64_t align = dev->host_import_alignment;
    const std::uint64_t length = (info->allocationSize + align - 1) / align * align;
    if (length == 0 || length + align >= 0xc0000000ull || info->memoryTypeIndex >= 32) {
        return 0;
    }
    const auto total = static_cast<std::uint32_t>(length + align);
    const std::uint32_t base = AllocateGuestAnonymous(total);
    if (base == 0) {
        return 0;
    }
    const auto guest = static_cast<std::uint32_t>((base + align - 1) / align * align);
    VkMemoryHostPointerPropertiesEXT props{};
    props.sType = VK_STRUCTURE_TYPE_MEMORY_HOST_POINTER_PROPERTIES_EXT;
    if (dev->host_pointer_properties(dev->host, VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT,
                                     GuestPtr(guest), &props) != VK_SUCCESS ||
        (props.memoryTypeBits & (1u << info->memoryTypeIndex)) == 0) {
        LogOnce("host import refused for this memory type, this allocation uses a shadow:",
                "vkGetMemoryHostPointerPropertiesEXT");
        ReleaseGuestAnonymous(base, total);
        return 0;
    }
    import_info->sType = VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT;
    import_info->pNext = info->pNext;
    import_info->handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT;
    import_info->pHostPointer = GuestPtr(guest);
    info->pNext = import_info;
    info->allocationSize = length;
    *reserve = base;
    *reserve_length = total;
    return guest;
}

void C_vkAllocateMemory(HleCall& call) {
    Cx c(call);
    VkObj* o = c.Obj(call.Arg(vkarg::vkAllocateMemory_device));
    VkMemoryAllocateInfo* info = c.StructArray<VkMemoryAllocateInfo>(
        call.Arg(vkarg::vkAllocateMemory_pAllocateInfo), 1, kGs_VkMemoryAllocateInfo,
        In_VkMemoryAllocateInfo);
    std::byte* out = c.GW(call.Arg(vkarg::vkAllocateMemory_pMemory), 8);
    if (o == nullptr || o->kind != Kind::kDevice || info == nullptr || out == nullptr || c.bad) {
        ReturnResult(call, VK_ERROR_INITIALIZATION_FAILED);
        return;
    }
    // A guest handle that names no buffer (never handed out, or released)
    // comes through the chain as null; the driver must not see that.
    for (auto* s = static_cast<const VkBaseInStructure*>(info->pNext); s != nullptr; s = s->pNext) {
        if (s->sType == VK_STRUCTURE_TYPE_IMPORT_ANDROID_HARDWARE_BUFFER_INFO_ANDROID &&
            reinterpret_cast<const VkImportAndroidHardwareBufferInfoANDROID*>(s)->buffer == nullptr) {
            ReturnResult(call, VK_ERROR_INVALID_EXTERNAL_HANDLE);
            return;
        }
    }
    DeviceState* dev = o->dev;
    const auto& types = dev->memory_properties;
    VkMemoryPropertyFlags flags = 0;
    if (info->memoryTypeIndex < types.memoryTypeCount) {
        flags = types.memoryTypes[info->memoryTypeIndex].propertyFlags;
    }
    const bool visible = (flags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) != 0;
    // The host and fd tiers never call vkMapMemory, so the driver has no
    // mapping a flush could name (VUID-VkMappedMemoryRange-memory-00684):
    // memory that needs flushes keeps a shadow.
    const bool coherent = (flags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) != 0;
    bool exported = false;
    VkExportMemoryAllocateInfo export_info{};
    export_info.sType = VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO;
    if (visible && coherent && dev->tier == MapTier::kFd && !(dev->alias_checked && !dev->alias_ok) &&
        ExportableDedicated(dev, info->pNext)) {
        export_info.pNext = info->pNext;
        export_info.handleTypes = dev->export_type;
        info->pNext = &export_info;
        exported = true;
    }
    const VkDeviceSize asked = info->allocationSize;
    const void* guest_chain = info->pNext;
    // A placed map of the whole allocation needs its size to be a multiple of
    // the driver's alignment (VUID-VkMemoryMapInfo-flags-09651). A dedicated or
    // imported allocation has a size of its own and keeps a shadow instead.
    bool placeable = true;
    if (visible && dev->tier == MapTier::kPlaced && dev->placed_alignment > 1 &&
        asked % dev->placed_alignment != 0) {
        placeable = !ChainHas(guest_chain, VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO) &&
                    !ChainHas(guest_chain, VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR) &&
                    !ChainHas(guest_chain, VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT) &&
                    !ChainHas(guest_chain, VK_STRUCTURE_TYPE_IMPORT_ANDROID_HARDWARE_BUFFER_INFO_ANDROID);
        if (placeable) {
            info->allocationSize = (asked / dev->placed_alignment + 1) * dev->placed_alignment;
        }
    }
    VkImportMemoryHostPointerInfoEXT import_info{};
    std::uint32_t host_reserve = 0;
    std::uint32_t host_reserve_length = 0;
    std::uint32_t host_guest = 0;
    // A dedicated allocation must be exactly its resource's size, which the
    // import's alignment can break, and images are never created for import:
    // those keep a shadow.
    if (visible && coherent && dev->tier == MapTier::kHost && !exported &&
        !ChainHas(guest_chain, VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO) &&
        !ChainHas(guest_chain, VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO) &&
        !ChainHas(guest_chain, VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR) &&
        !ChainHas(guest_chain, VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT) &&
        !ChainHas(guest_chain, VK_STRUCTURE_TYPE_IMPORT_ANDROID_HARDWARE_BUFFER_INFO_ANDROID)) {
        host_guest = PrepareHostImport(dev, info, &import_info, &host_reserve, &host_reserve_length);
    }
    VkDeviceMemory memory = VK_NULL_HANDLE;
    const VkAllocationCallbacks* const allocator =
        HostAllocator(call.Arg(vkarg::vkAllocateMemory_pAllocator));
    VkResult result = dev->dt.vkAllocateMemory(dev->host, info, allocator, &memory);
    if (result != VK_SUCCESS && host_guest != 0) {
        LogOnce("host import failed, this allocation uses a shadow:", "vkAllocateMemory");
        info->pNext = guest_chain;
        info->allocationSize = asked;
        ReleaseGuestAnonymous(host_reserve, host_reserve_length);
        host_guest = 0;
        result = dev->dt.vkAllocateMemory(dev->host, info, allocator, &memory);
    }
    if (result != VK_SUCCESS && exported) {
        info->pNext = export_info.pNext;
        exported = false;
        result = dev->dt.vkAllocateMemory(dev->host, info, allocator, &memory);
    }
    if (result != VK_SUCCESS) {
        ReturnResult(call, result);
        return;
    }
    auto mem = std::make_unique<Mem>();
    mem->memory = memory;
    mem->size = asked;
    mem->host_visible = visible;
    mem->coherent = coherent;
    mem->flags = flags;
    mem->exported = exported;
    mem->gpu_all = ChainHas(guest_chain, VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR) ||
                   ChainHas(guest_chain, VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT) ||
                   ChainHas(guest_chain, VK_STRUCTURE_TYPE_IMPORT_ANDROID_HARDWARE_BUFFER_INFO_ANDROID);
    if (host_guest != 0) {
        mem->tier = MapTier::kHost;
        mem->reserve = host_reserve;
        mem->reserve_length = host_reserve_length;
        mem->guest = host_guest;
    } else if ((dev->tier == MapTier::kFd && !exported) || dev->tier == MapTier::kHost || !placeable) {
        mem->tier = MapTier::kShadow;
    } else {
        mem->tier = dev->tier;
    }
    {
        std::lock_guard<std::mutex> lock(dev->mutex);
        dev->memories[Key(memory)] = std::move(mem);
    }
    St<std::uint64_t>(out, Key(memory));
    ReturnResult(call, VK_SUCCESS);
}

// Called with dev->mutex held. Gives the guest window range back and drops the
// driver's mapping; the allocation itself stays. Host tier pages are the
// allocation, so they stay until the driver has freed it.
void ReleaseMapping(DeviceState* dev, Mem* mem) {
    if (mem->reserve == 0 || mem->tier == MapTier::kHost) {
        return;
    }
    switch (mem->tier) {
    case MapTier::kPlaced: {
        VkMemoryUnmapInfoKHR unmap{};
        unmap.sType = VK_STRUCTURE_TYPE_MEMORY_UNMAP_INFO_KHR;
        unmap.flags = kMemoryUnmapReserveBit;
        unmap.memory = mem->memory;
        dev->unmap2(dev->host, &unmap);
        break;
    }
    case MapTier::kHost:
    case MapTier::kFd:
        break;
    case MapTier::kShadow:
        shadow_pages::Untrack(mem->track);
        mem->track = -1;
        dev->dt.vkUnmapMemory(dev->host, mem->memory);
        if (mem->active) {
            dev->active_shadows.fetch_sub(1, std::memory_order_relaxed);
        }
        break;
    }
    ReleaseGuestAnonymous(mem->reserve, mem->reserve_length);
    mem->reserve = 0;
    mem->reserve_length = 0;
    mem->guest = 0;
    mem->host = nullptr;
    mem->snapshot.reset();
    mem->active = false;
}

void C_vkFreeMemory(HleCall& call) {
    Cx c(call);
    VkObj* o = c.Obj(call.Arg(vkarg::vkFreeMemory_device));
    const auto memory = FromU64<VkDeviceMemory>(Arg64(call, vkarg::vkFreeMemory_memory));
    if (o == nullptr || o->kind != Kind::kDevice || memory == VK_NULL_HANDLE) {
        return;
    }
    DeviceState* dev = o->dev;
    std::uint32_t host_reserve = 0;
    std::uint32_t host_reserve_length = 0;
    {
        std::lock_guard<std::mutex> lock(dev->mutex);
        auto it = dev->memories.find(Key(memory));
        if (it != dev->memories.end()) {
            if (it->second->tier == MapTier::kHost) {
                host_reserve = it->second->reserve;
                host_reserve_length = it->second->reserve_length;
            }
            ReleaseMapping(dev, it->second.get());
            dev->memories.erase(it);
        }
    }
    dev->dt.vkFreeMemory(dev->host, memory, HostAllocator(call.Arg(vkarg::vkFreeMemory_pAllocator)));
    if (host_reserve != 0) {
        ReleaseGuestAnonymous(host_reserve, host_reserve_length);
    }
}

// Shadow pages: guest copy, last synced copy, driver's copy. Push and Pull
// return the bytes they copied.
std::uint64_t Push(Mem* mem, std::uint64_t offset, std::uint64_t length) {
    length = std::min(length, mem->size - std::min(offset, mem->size));
    std::memcpy(static_cast<std::byte*>(mem->host) + offset, GuestPtr(mem->guest) + offset, length);
    if (mem->snapshot) {
        std::memcpy(mem->snapshot.get() + offset, GuestPtr(mem->guest) + offset, length);
    }
    return length;
}

std::uint64_t Pull(Mem* mem, std::uint64_t offset, std::uint64_t length) {
    length = std::min(length, mem->size - std::min(offset, mem->size));
    std::memcpy(GuestPtr(mem->guest) + offset, static_cast<std::byte*>(mem->host) + offset, length);
    if (mem->snapshot) {
        std::memcpy(mem->snapshot.get() + offset, GuestPtr(mem->guest) + offset, length);
    }
    return length;
}

// Coherent shadows are tracked by page protection unless the
// debug.armbat.vkdirty switch (THROWBACK32_VK_DIRTY) is 0.
bool DirtyTracking() {
    static const bool on = [] {
        std::string value;
        if (const char* env = std::getenv("THROWBACK32_VK_DIRTY")) {
            value = env;
        } else {
            value = LogSwitch("debug.armbat.vkdirty");
        }
        return value.empty() || value[0] != '0';
    }();
    return on;
}

// The debug.armbat.vkgpuwrites switch set to "all": every page of every
// shadow is refreshed after waits, as if the GPU wrote all memory.
bool GpuWritesAll() {
    static const bool all = LogSwitch("debug.armbat.vkgpuwrites") == "all";
    return all;
}

// Whether the GPU (or anything outside the guest) may write the page holding
// `offset`: otherwise the driver's copy changes only by pushes.
bool GpuWritten(const Mem* mem, std::uint64_t offset) {
    if (mem->gpu_all || GpuWritesAll()) {
        return true;
    }
    const auto page = static_cast<std::size_t>(offset / HostPage());
    return page < mem->gpu_pages.size() && mem->gpu_pages[page] != 0;
}

// Coherent shadow memory without page tracking, page by page: what the guest
// changed since the last sync goes to the driver; otherwise what the GPU
// changed comes back.
void SyncCoherent(Mem* mem, bool pull, DeviceState::ShadowStats* stats) {
    constexpr std::uint64_t kPage = 4096;
    std::byte* guest = GuestPtr(mem->guest);
    auto* host = static_cast<std::byte*>(mem->host);
    std::byte* snap = mem->snapshot.get();
    for (std::uint64_t at = 0; at < mem->size; at += kPage) {
        const std::size_t n = static_cast<std::size_t>(std::min(kPage, mem->size - at));
        stats->compared += n;
        if (std::memcmp(guest + at, snap + at, n) != 0) {
            std::memcpy(host + at, guest + at, n);
            std::memcpy(snap + at, guest + at, n);
            stats->pushed += n;
        } else if (pull && GpuWritten(mem, at)) {
            stats->driver_read += n;
            if (std::memcmp(host + at, snap + at, n) != 0) {
                std::memcpy(guest + at, host + at, n);
                std::memcpy(snap + at, host + at, n);
                stats->pulled += n;
            }
        }
    }
}

// Called with dev->mutex held: one "vulkan: shadow sync" line every 5 s while
// shadows are in use, so a log shows what the slow path costs. Tracked pages
// are counted where they fault, on whatever thread touched them.
void ReportShadowStats(DeviceState* dev, std::chrono::steady_clock::time_point now) {
    auto& s = dev->shadow_stats;
    if (s.since == std::chrono::steady_clock::time_point{}) {
        s.since = now;
        shadow_pages::TakeCounters();
        return;
    }
    const double seconds = std::chrono::duration<double>(now - s.since).count();
    if (seconds < 5.0) {
        return;
    }
    const shadow_pages::Counters faults = shadow_pages::TakeCounters();
    const double ns = static_cast<double>(s.ns + faults.fault_ns);
    constexpr double kMiB = 1024.0 * 1024.0;
    // Mapped shadow memory and how much of it the GPU may write.
    double shadow_bytes = 0;
    double gpu_bytes = 0;
    for (const auto& [key, mem] : dev->memories) {
        if (mem->tier != MapTier::kShadow || mem->reserve == 0) {
            continue;
        }
        shadow_bytes += static_cast<double>(mem->size);
        gpu_bytes += mem->gpu_all || GpuWritesAll()
                         ? static_cast<double>(mem->size)
                         : static_cast<double>(std::min<std::uint64_t>(mem->gpu_marked * HostPage(), mem->size));
    }
    ARMBAT_LOG_INFO(kTag,
                    "vulkan: shadow sync, last %.1f s: %llu submits, %llu waits, %llu full-copy maps; "
                    "%.1f MiB compared, %.1f MiB of driver memory read, %.1f MiB pushed, %.1f MiB "
                    "pulled; %llu write faults (+%llu pages ahead), %llu stale-page reads (+%llu "
                    "ahead); waits made %llu pages stale, found %llu unchanged and kept %llu; %.1f of "
                    "%.1f MiB mapped is GPU-writable; %.1f ms in syncs and faults (%.1f%% of the "
                    "time: faults %.1f, submits %.1f, waits %.1f ms; %llu mprotects); page tracking %s",
                    seconds, static_cast<unsigned long long>(s.submits),
                    static_cast<unsigned long long>(s.waits), static_cast<unsigned long long>(s.maps),
                    s.compared / kMiB, s.driver_read / kMiB, s.pushed / kMiB,
                    (s.pulled + faults.pulled) / kMiB, static_cast<unsigned long long>(faults.write_faults),
                    static_cast<unsigned long long>(faults.write_ahead),
                    static_cast<unsigned long long>(faults.stale_reads),
                    static_cast<unsigned long long>(faults.read_ahead),
                    static_cast<unsigned long long>(faults.expired), static_cast<unsigned long long>(faults.verified),
                    static_cast<unsigned long long>(faults.kept), gpu_bytes / kMiB, shadow_bytes / kMiB,
                    ns / 1e6, ns / 1e7 / seconds, static_cast<double>(faults.fault_ns) / 1e6,
                    static_cast<double>(s.ns - s.wait_ns) / 1e6, static_cast<double>(s.wait_ns) / 1e6,
                    static_cast<unsigned long long>(faults.protects),
                    DirtyTracking() ? "on" : "off");
    s = DeviceState::ShadowStats{};
    s.since = now;
}

// Called with dev->mutex held. Submit (pull false): what the guest wrote goes
// to the driver. Wait (pull true): what the GPU may have written comes back,
// at once for an untracked shadow, on the guest's next touch for a tracked one.
void SyncShadow(Mem* mem, bool pull, DeviceState::ShadowStats* stats) {
    if (mem->track >= 0) {
        if (pull) {
            shadow_pages::Expire(mem->track);
        } else {
            stats->pushed += shadow_pages::Push(mem->track);
        }
    } else if (mem->snapshot) {
        SyncCoherent(mem, pull, stats);
    }
}

void SyncShadows(DeviceState* dev, bool pull) {
    if (dev == nullptr || dev->active_shadows.load(std::memory_order_relaxed) == 0) {
        return;
    }
    std::lock_guard<std::mutex> lock(dev->mutex);
    const auto start = std::chrono::steady_clock::now();
    auto& stats = dev->shadow_stats;
    for (auto& [key, mem] : dev->memories) {
        if (mem->tier == MapTier::kShadow && mem->active && mem->coherent) {
            SyncShadow(mem.get(), pull, &stats);
        }
    }
    const auto end = std::chrono::steady_clock::now();
    (pull ? stats.waits : stats.submits) += 1;
    const auto ns = static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(end - start).count());
    stats.ns += ns;
    if (pull) {
        stats.wait_ns += ns;
    }
    ReportShadowStats(dev, end);
}

void VkBeforeQueue(VkObj* object) { SyncShadows(object->dev, false); }
void VkAfterWait(VkObj* object) { SyncShadows(object->dev, true); }

// A buffer may only be bound to imported or exported memory if it was created
// for that handle type (VUID-vkBindBufferMemory-memory-02985 and -02726).
// Host tier: any buffer may end up in a host-tier allocation, so every one is
// created for host allocations. fd tier: a buffer is created for export_type
// when the driver can export its (flags, usage) without requiring a dedicated
// allocation; VkNoteBuffer records it, and only a dedicated allocation of such
// a buffer is exported. Where export is dedicated-only (Adreno), creating
// every buffer for export would make the driver demand a dedicated
// allocation for each (VkMemoryDedicatedRequirements), which changes how the
// application allocates: those buffers stay plain and their memory is a
// shadow. Returns whether the buffer is being created for export_type.
bool VkChainExternalBuffer(VkObj* device, VkBufferCreateInfo* info, VkExternalMemoryBufferCreateInfo* external) {
    DeviceState* dev = device->dev;
    if (dev == nullptr || info == nullptr ||
        ChainHas(info->pNext, VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO)) {
        return false;
    }
    if (dev->tier == MapTier::kHost) {
        external->sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO;
        external->pNext = info->pNext;
        external->handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT;
        info->pNext = external;
        return false;
    }
    if (dev->tier != MapTier::kFd || (dev->alias_checked && !dev->alias_ok) ||
        (info->flags & VK_BUFFER_CREATE_SPARSE_BINDING_BIT) != 0) {
        return false;
    }
    const std::uint64_t key = (static_cast<std::uint64_t>(info->flags) << 32) | info->usage;
    bool exportable = false;
    {
        std::lock_guard<std::mutex> lock(dev->mutex);
        auto it = dev->export_usage.find(key);
        if (it != dev->export_usage.end()) {
            exportable = it->second;
        } else {
            VkPhysicalDeviceExternalBufferInfo query{};
            query.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_BUFFER_INFO;
            query.flags = info->flags;
            query.usage = info->usage;
            query.handleType = dev->export_type;
            VkExternalBufferProperties answer{};
            answer.sType = VK_STRUCTURE_TYPE_EXTERNAL_BUFFER_PROPERTIES;
            dev->inst->it.vkGetPhysicalDeviceExternalBufferProperties(dev->physical, &query, &answer);
            const VkExternalMemoryFeatureFlags features = answer.externalMemoryProperties.externalMemoryFeatures;
            exportable = (features & VK_EXTERNAL_MEMORY_FEATURE_EXPORTABLE_BIT) != 0 &&
                         (features & VK_EXTERNAL_MEMORY_FEATURE_DEDICATED_ONLY_BIT) == 0;
            dev->export_usage.emplace(key, exportable);
        }
    }
    if (!exportable) {
        return false;
    }
    external->sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO;
    external->pNext = info->pNext;
    external->handleTypes = dev->export_type;
    info->pNext = external;
    return true;
}

// Whether the GPU may write a buffer: any usage but the read-only ones
// (transfer source, uniform, vertex, index, indirect, uniform texel and
// conditional-rendering data). A usage-flags-2 chain is taken as writable.
bool BufferGpuWrites(const VkBufferCreateInfo* info) {
    constexpr VkBufferUsageFlags kReadOnly =
        VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT |
        VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT |
        VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT |
        VK_BUFFER_USAGE_CONDITIONAL_RENDERING_BIT_EXT;
    return (info->usage & ~kReadOnly) != 0 ||
           ChainHas(info->pNext, VK_STRUCTURE_TYPE_BUFFER_USAGE_FLAGS_2_CREATE_INFO_KHR);
}

void VkNoteBuffer(VkObj* device, const VkBuffer* buffer, bool exportable, const VkBufferCreateInfo* info) {
    if (buffer == nullptr || *buffer == VK_NULL_HANDLE || device->dev == nullptr) {
        return;
    }
    std::lock_guard<std::mutex> lock(device->dev->mutex);
    if (exportable) {
        device->dev->export_buffers.insert(BufferKey(*buffer));
    }
    if (info != nullptr) {
        device->dev->buffers[BufferKey(*buffer)] =
            DeviceState::BufferInfo{info->size, BufferGpuWrites(info), info->usage};
    }
}

void VkForgetBuffer(VkObj* device, VkBuffer buffer) {
    if (buffer == VK_NULL_HANDLE || device->dev == nullptr) {
        return;
    }
    std::lock_guard<std::mutex> lock(device->dev->mutex);
    device->dev->export_buffers.erase(BufferKey(buffer));
    device->dev->buffers.erase(BufferKey(buffer));
}

// Called with dev->mutex held: the GPU may write [offset, offset + length) of
// a host-visible allocation from now on. `what` names the binding for the
// log ("buffer", "image", "sparse"; usage for a buffer the bridge saw made):
// the first marks are logged, as every GPU-writable page a guest touches
// after a wait costs a fault or a compare.
void MarkGpuWritable(DeviceState* dev, VkDeviceMemory memory, VkDeviceSize offset, VkDeviceSize length,
                     const char* what, std::uint64_t usage = 0) {
    auto it = dev->memories.find(Key(memory));
    if (it == dev->memories.end() || !it->second->host_visible || offset >= it->second->size) {
        return;
    }
    Mem* mem = it->second.get();
    length = std::min(length, mem->size - offset);
    if (length == 0) {
        return;
    }
    const std::uint64_t page = HostPage();
    if (mem->gpu_pages.empty()) {
        mem->gpu_pages.assign(static_cast<std::size_t>((mem->size + page - 1) / page), 0);
    }
    const auto first = static_cast<std::size_t>(offset / page);
    const auto end = static_cast<std::size_t>((offset + length + page - 1) / page);
    std::size_t marked = 0;
    for (std::size_t p = first; p < end && p < mem->gpu_pages.size(); ++p) {
        if (mem->gpu_pages[p] == 0) {
            mem->gpu_pages[p] = 1;
            ++mem->gpu_marked;
            ++marked;
        }
    }
    static std::atomic<int> logged{0};
    if (marked != 0 && logged.fetch_add(1, std::memory_order_relaxed) < 48) {
        ARMBAT_LOG_INFO(kTag,
                        "vulkan: GPU-writable: %s (usage 0x%llx) at +0x%llx, %llu bytes, of a %llu-byte "
                        "host-visible allocation: %zu new pages, %zu marked in it",
                        what, static_cast<unsigned long long>(usage), static_cast<unsigned long long>(offset),
                        static_cast<unsigned long long>(length), static_cast<unsigned long long>(mem->size),
                        marked, mem->gpu_marked);
    }
    if (mem->track >= 0) {
        shadow_pages::MarkGpuWritable(mem->track, static_cast<std::size_t>(offset),
                                      static_cast<std::size_t>(length));
    }
}

// A buffer bound to host-visible memory: its range is GPU-writable when its
// usage allows writes (or the bridge never saw it created).
void VkNoteBufferBind(VkObj* device, VkBuffer buffer, VkDeviceMemory memory, VkDeviceSize offset) {
    DeviceState* dev = device->dev;
    if (dev == nullptr || memory == VK_NULL_HANDLE) {
        return;
    }
    std::lock_guard<std::mutex> lock(dev->mutex);
    VkDeviceSize length = VK_WHOLE_SIZE;
    auto it = dev->buffers.find(BufferKey(buffer));
    if (it != dev->buffers.end()) {
        if (!it->second.gpu_writes) {
            return;
        }
        length = it->second.size;
    }
    MarkGpuWritable(dev, memory, offset, length, it != dev->buffers.end() ? "buffer" : "unknown buffer",
                    it != dev->buffers.end() ? it->second.usage : 0);
}

// Any image may be rendered or copied into: its whole range (the rest of the
// allocation for one plane of a disjoint image) is GPU-writable.
void VkNoteImageBind(VkObj* device, VkImage image, VkDeviceMemory memory, VkDeviceSize offset, const void* chain) {
    DeviceState* dev = device->dev;
    if (dev == nullptr || memory == VK_NULL_HANDLE) {
        return;
    }
    std::lock_guard<std::mutex> lock(dev->mutex);
    auto it = dev->memories.find(Key(memory));
    if (it == dev->memories.end() || !it->second->host_visible) {
        return;
    }
    VkDeviceSize length = VK_WHOLE_SIZE;
    if (!ChainHas(chain, VK_STRUCTURE_TYPE_BIND_IMAGE_PLANE_MEMORY_INFO)) {
        VkMemoryRequirements requirements{};
        dev->dt.vkGetImageMemoryRequirements(dev->host, image, &requirements);
        if (requirements.size != 0) {
            length = requirements.size;
        }
    }
    MarkGpuWritable(dev, memory, offset, length, "image");
}

// Sparse binds: every bound range is GPU-writable.
void VkNoteSparseBind(VkObj* queue, std::uint32_t count, const VkBindSparseInfo* infos) {
    DeviceState* dev = queue->dev;
    if (dev == nullptr || infos == nullptr) {
        return;
    }
    std::lock_guard<std::mutex> lock(dev->mutex);
    auto mark = [dev](const VkSparseMemoryBind* binds, std::uint32_t n) {
        for (std::uint32_t i = 0; binds != nullptr && i < n; ++i) {
            if (binds[i].memory != VK_NULL_HANDLE) {
                MarkGpuWritable(dev, binds[i].memory, binds[i].memoryOffset, binds[i].size, "sparse bind");
            }
        }
    };
    for (std::uint32_t i = 0; i < count; ++i) {
        const VkBindSparseInfo& info = infos[i];
        for (std::uint32_t j = 0; info.pBufferBinds != nullptr && j < info.bufferBindCount; ++j) {
            mark(info.pBufferBinds[j].pBinds, info.pBufferBinds[j].bindCount);
        }
        for (std::uint32_t j = 0; info.pImageOpaqueBinds != nullptr && j < info.imageOpaqueBindCount; ++j) {
            mark(info.pImageOpaqueBinds[j].pBinds, info.pImageOpaqueBinds[j].bindCount);
        }
        for (std::uint32_t j = 0; info.pImageBinds != nullptr && j < info.imageBindCount; ++j) {
            const VkSparseImageMemoryBindInfo& image = info.pImageBinds[j];
            for (std::uint32_t k = 0; image.pBinds != nullptr && k < image.bindCount; ++k) {
                if (image.pBinds[k].memory != VK_NULL_HANDLE) {
                    MarkGpuWritable(dev, image.pBinds[k].memory, image.pBinds[k].memoryOffset, VK_WHOLE_SIZE,
                                    "sparse image bind");
                }
            }
        }
    }
}

// fd tier, once per device: a byte written through the guest's view has to be
// read back through the driver's own mapping, or the two are not one memory.
bool CheckAlias(DeviceState* dev, Mem* mem, std::byte* guest_view) {
    void* host = nullptr;
    if (dev->dt.vkMapMemory(dev->host, mem->memory, 0, VK_WHOLE_SIZE, 0, &host) != VK_SUCCESS) {
        return false;
    }
    const std::size_t n = static_cast<std::size_t>(std::min<VkDeviceSize>(mem->size, 64));
    std::byte saved[64];
    std::memcpy(saved, guest_view, n);
    bool ok = true;
    for (int round = 0; round < 2 && ok; ++round) {
        for (std::size_t i = 0; i < n; ++i) {
            guest_view[i] = static_cast<std::byte>(0xa5 ^ (i * 7) ^ (round * 0xff));
        }
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        if (!mem->coherent) {
            VkMappedMemoryRange range{VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE, nullptr, mem->memory, 0,
                                      VK_WHOLE_SIZE};
            dev->dt.vkInvalidateMappedMemoryRanges(dev->host, 1, &range);
        }
        ok = std::memcmp(host, guest_view, n) == 0;
    }
    std::memcpy(guest_view, saved, n);
    dev->dt.vkUnmapMemory(dev->host, mem->memory);
    return ok;
}

// Maps the whole allocation into the guest window, once; later maps reuse it.
// Called with dev->mutex held. Returns false when the memory cannot be mapped.
bool EstablishMapping(DeviceState* dev, Mem* mem) {
    if (mem->reserve != 0) {
        return true;
    }
    const std::uint64_t length = PageUp(mem->size);
    if (length == 0 || length >= 0xc0000000ull) {
        return false;
    }
    if (mem->tier == MapTier::kPlaced) {
        const std::uint64_t align = std::max<std::uint64_t>(dev->placed_alignment, HostPage());
        const std::uint64_t reserve_length = (length + align - 1) / align * align + align;
        const std::uint32_t reserve = AllocateGuestAnonymous(static_cast<std::uint32_t>(reserve_length));
        if (reserve != 0) {
            const std::uint32_t guest = static_cast<std::uint32_t>((reserve + align - 1) / align * align);
            VkMemoryMapPlacedInfoEXT placed{kStypeMapPlacedInfo, nullptr, GuestPtr(guest)};
            VkMemoryMapInfoKHR info{VK_STRUCTURE_TYPE_MEMORY_MAP_INFO_KHR, &placed, kMemoryMapPlacedBit,
                                    mem->memory, 0, VK_WHOLE_SIZE};
            void* where = nullptr;
            if (dev->map2(dev->host, &info, &where) == VK_SUCCESS && where == GuestPtr(guest)) {
                mem->reserve = reserve;
                mem->reserve_length = static_cast<std::uint32_t>(reserve_length);
                mem->guest = guest;
                return true;
            }
            LogOnce("placed map failed, this allocation uses a shadow:", "vkMapMemory2KHR");
            ReleaseGuestAnonymous(reserve, static_cast<std::uint32_t>(reserve_length));
        }
        mem->tier = MapTier::kShadow;
    }
    if (mem->tier == MapTier::kFd) {
        VkMemoryGetFdInfoKHR get{VK_STRUCTURE_TYPE_MEMORY_GET_FD_INFO_KHR, nullptr, mem->memory,
                                 dev->export_type};
        int fd = -1;
        std::uint32_t guest = 0;
        if (dev->get_memory_fd(dev->host, &get, &fd) == VK_SUCCESS && fd >= 0) {
            guest = MapGuestSharedFd(fd, static_cast<std::uint32_t>(length));
            ::close(fd);
        }
        if (guest != 0 && !dev->alias_checked) {
            dev->alias_checked = true;
            dev->alias_ok = CheckAlias(dev, mem, GuestPtr(guest));
            ARMBAT_LOG_INFO(kTag, "vulkan: fd memory map alias check: %s (memory flags 0x%x, handle type 0x%x)",
                            dev->alias_ok ? "one memory for the CPU" : "two copies; using shadow maps",
                            mem->flags, dev->export_type);
        }
        if (guest != 0 && dev->alias_ok) {
            mem->reserve = guest;
            mem->reserve_length = static_cast<std::uint32_t>(length);
            mem->guest = guest;
            return true;
        }
        if (guest != 0) {
            ReleaseGuestAnonymous(guest, static_cast<std::uint32_t>(length));
        } else {
            LogOnce("fd map failed, this allocation uses a shadow:", "vkGetMemoryFdKHR/mmap");
        }
        mem->tier = MapTier::kShadow;
    }
    // Shadow.
    void* host = nullptr;
    if (dev->dt.vkMapMemory(dev->host, mem->memory, 0, VK_WHOLE_SIZE, 0, &host) != VK_SUCCESS) {
        return false;
    }
    const std::uint32_t guest = AllocateGuestAnonymous(static_cast<std::uint32_t>(length));
    if (guest == 0) {
        dev->dt.vkUnmapMemory(dev->host, mem->memory);
        return false;
    }
    mem->reserve = guest;
    mem->reserve_length = static_cast<std::uint32_t>(length);
    mem->guest = guest;
    mem->host = host;
    if (mem->coherent) {
        if (DirtyTracking()) {
            // GPU marks from binds made before the map; nullptr: every page.
            if (mem->gpu_pages.empty()) {
                mem->gpu_pages.assign(static_cast<std::size_t>((mem->size + HostPage() - 1) / HostPage()), 0);
            }
            const std::uint8_t* gpu = mem->gpu_all || GpuWritesAll() ? nullptr : mem->gpu_pages.data();
            mem->track = shadow_pages::Track(GuestPtr(guest), static_cast<std::byte*>(host),
                                             static_cast<std::size_t>(mem->size), gpu);
            if (mem->track < 0) {
                LogOnce("page tracking not possible, this allocation compares pages:", "shadow_pages::Track");
            }
        }
        if (mem->track < 0) {
            mem->snapshot = std::make_unique<std::byte[]>(static_cast<std::size_t>(mem->size));
        }
    }
    return true;
}

void C_vkMapMemory(HleCall& call) {
    Cx c(call);
    VkObj* o = c.Obj(call.Arg(vkarg::vkMapMemory_device));
    const auto memory = FromU64<VkDeviceMemory>(Arg64(call, vkarg::vkMapMemory_memory));
    const std::uint64_t offset = Arg64(call, vkarg::vkMapMemory_offset);
    std::byte* out = c.GW(call.Arg(vkarg::vkMapMemory_ppData), 4);
    if (o == nullptr || o->kind != Kind::kDevice || out == nullptr) {
        ReturnResult(call, VK_ERROR_INITIALIZATION_FAILED);
        return;
    }
    DeviceState* dev = o->dev;
    std::lock_guard<std::mutex> lock(dev->mutex);
    auto it = dev->memories.find(Key(memory));
    if (it == dev->memories.end() || !it->second->host_visible || offset >= it->second->size) {
        ReturnResult(call, VK_ERROR_MEMORY_MAP_FAILED);
        return;
    }
    Mem* mem = it->second.get();
    if (!EstablishMapping(dev, mem)) {
        ARMBAT_LOG_WARN(kTag, "vulkan: vkMapMemory of %llu bytes failed (window full?)",
                        static_cast<unsigned long long>(mem->size));
        ReturnResult(call, VK_ERROR_MEMORY_MAP_FAILED);
        return;
    }
    if (mem->tier == MapTier::kShadow && !mem->active) {
        if (mem->track >= 0) {
            // The GPU may have written it since the last unmap: every page
            // the guest has not changed is refreshed on its next touch.
            shadow_pages::Expire(mem->track);
        } else {
            // Every untracked shadow map that was not already active copies
            // the whole allocation in: a guest that maps and unmaps per use
            // pays it each time.
            dev->shadow_stats.pulled += Pull(mem, 0, mem->size);
            dev->shadow_stats.maps += 1;
        }
        mem->active = true;
        dev->active_shadows.fetch_add(1, std::memory_order_relaxed);
        ReportShadowStats(dev, std::chrono::steady_clock::now());
    }
    static std::atomic<bool> logged{false};
    if (!logged.exchange(true)) {
        ARMBAT_LOG_INFO(kTag, "vulkan: first vkMapMemory: %s, %llu bytes at guest 0x%08x",
                        TierName(mem->tier), static_cast<unsigned long long>(mem->size), mem->guest);
    }
    St<std::uint32_t>(out, mem->guest + static_cast<std::uint32_t>(offset));
    ReturnResult(call, VK_SUCCESS);
}

void C_vkUnmapMemory(HleCall& call) {
    Cx c(call);
    VkObj* o = c.Obj(call.Arg(vkarg::vkUnmapMemory_device));
    const auto memory = FromU64<VkDeviceMemory>(Arg64(call, vkarg::vkUnmapMemory_memory));
    if (o == nullptr || o->kind != Kind::kDevice) {
        return;
    }
    DeviceState* dev = o->dev;
    std::lock_guard<std::mutex> lock(dev->mutex);
    auto it = dev->memories.find(Key(memory));
    if (it == dev->memories.end()) {
        return;
    }
    Mem* mem = it->second.get();
    // The mapping stays until vkFreeMemory: the guest window range is the
    // allocation's for its life, and a later map is free.
    if (mem->tier == MapTier::kShadow && mem->active) {
        if (mem->coherent) {
            SyncShadow(mem, false, &dev->shadow_stats);
        }
        mem->active = false;
        dev->active_shadows.fetch_sub(1, std::memory_order_relaxed);
    }
}

void FlushOrInvalidate(HleCall& call, bool flush) {
    Cx c(call);
    VkObj* o = c.Obj(call.Arg(0));
    const std::uint32_t count = call.Arg(1);
    VkMappedMemoryRange* ranges = c.StructArray<VkMappedMemoryRange>(
        call.Arg(2), count, kGs_VkMappedMemoryRange, In_VkMappedMemoryRange);
    if (o == nullptr || o->kind != Kind::kDevice || c.bad) {
        ReturnResult(call, VK_ERROR_INITIALIZATION_FAILED);
        return;
    }
    DeviceState* dev = o->dev;
    std::lock_guard<std::mutex> lock(dev->mutex);
    auto each_shadow = [&](auto&& action) {
        for (std::uint32_t i = 0; i < count; ++i) {
            auto it = dev->memories.find(Key(ranges[i].memory));
            if (it == dev->memories.end() || it->second->tier != MapTier::kShadow ||
                it->second->reserve == 0) {
                continue;
            }
            Mem* mem = it->second.get();
            const std::uint64_t offset = std::min(ranges[i].offset, mem->size);
            const std::uint64_t length =
                ranges[i].size == VK_WHOLE_SIZE ? mem->size - offset : ranges[i].size;
            action(mem, offset, length);
        }
    };
    // Only memory the driver itself has mapped goes to it. Host and fd tier
    // memory is coherent and mapped behind the driver's back.
    std::vector<VkMappedMemoryRange> mapped;
    mapped.reserve(count);
    for (std::uint32_t i = 0; i < count; ++i) {
        auto it = dev->memories.find(Key(ranges[i].memory));
        if (it != dev->memories.end() && it->second->reserve != 0 &&
            it->second->tier != MapTier::kHost && it->second->tier != MapTier::kFd) {
            // The driver's memory may be larger than the guest asked for: a
            // range up to the guest's end goes up to the driver's.
            if (ranges[i].size != VK_WHOLE_SIZE &&
                ranges[i].offset + ranges[i].size == it->second->size) {
                ranges[i].size = VK_WHOLE_SIZE;
            }
            mapped.push_back(ranges[i]);
        }
    }
    const auto mapped_count = static_cast<std::uint32_t>(mapped.size());
    VkResult result = VK_SUCCESS;
    if (flush) {
        each_shadow([dev](Mem* mem, std::uint64_t offset, std::uint64_t length) {
            if (mem->coherent) {
                // Only what the guest wrote: the rest may be the GPU's.
                SyncShadow(mem, false, &dev->shadow_stats);
            } else {
                dev->shadow_stats.pushed += Push(mem, offset, length);
            }
        });
        if (mapped_count != 0) {
            result = dev->dt.vkFlushMappedMemoryRanges(dev->host, mapped_count, mapped.data());
        }
    } else {
        if (mapped_count != 0) {
            result = dev->dt.vkInvalidateMappedMemoryRanges(dev->host, mapped_count, mapped.data());
        }
        each_shadow([dev](Mem* mem, std::uint64_t offset, std::uint64_t length) {
            if (mem->coherent) {
                // What the guest wrote since the last submit has to stay.
                SyncShadow(mem, true, &dev->shadow_stats);
            } else {
                dev->shadow_stats.pulled += Pull(mem, offset, length);
            }
        });
    }
    ReturnResult(call, result);
}

void C_vkFlushMappedMemoryRanges(HleCall& call) { FlushOrInvalidate(call, true); }
void C_vkInvalidateMappedMemoryRanges(HleCall& call) { FlushOrInvalidate(call, false); }

static_assert(vkarg::vkFlushMappedMemoryRanges_pMemoryRanges == 2);
static_assert(vkarg::vkInvalidateMappedMemoryRanges_pMemoryRanges == 2);

// ---- VK_ANDROID_external_memory_android_hardware_buffer ---------------------------
// The guest's AHardwareBuffer* is a handle (VkGuestHardwareBuffer); imports
// (VkImportAndroidHardwareBufferInfoANDROID) are converted in the chain.

void C_vkGetAndroidHardwareBufferPropertiesANDROID(HleCall& call) {
    Cx c(call);
    VkObj* o = c.Obj(call.Arg(vkarg::vkGetAndroidHardwareBufferPropertiesANDROID_device));
    const std::uint32_t g_props = call.Arg(vkarg::vkGetAndroidHardwareBufferPropertiesANDROID_pProperties);
    VkAndroidHardwareBufferPropertiesANDROID* props = c.StructArray<VkAndroidHardwareBufferPropertiesANDROID>(
        g_props, 1, kGs_VkAndroidHardwareBufferPropertiesANDROID, In_VkAndroidHardwareBufferPropertiesANDROID);
    if (o == nullptr || o->kind != Kind::kDevice || props == nullptr || c.bad ||
        o->dt->vkGetAndroidHardwareBufferPropertiesANDROID == nullptr) {
        ReturnResult(call, VK_ERROR_INITIALIZATION_FAILED);
        return;
    }
    const AHardwareBuffer* buffer =
        VkGuestHardwareBuffer(call.Arg(vkarg::vkGetAndroidHardwareBufferPropertiesANDROID_buffer));
    if (buffer == nullptr) {
        ReturnResult(call, VK_ERROR_INVALID_EXTERNAL_HANDLE);
        return;
    }
    const VkResult result = o->dt->vkGetAndroidHardwareBufferPropertiesANDROID(o->dev->host, buffer, props);
    if (result == VK_SUCCESS) {
        Out_VkAndroidHardwareBufferPropertiesANDROID(c, props, g_props);
    }
    ReturnResult(call, result);
}

// The driver's buffer comes with a reference the application owns, so the
// guest gets a handle it releases with AHardwareBuffer_release.
void C_vkGetMemoryAndroidHardwareBufferANDROID(HleCall& call) {
    Cx c(call);
    VkObj* o = c.Obj(call.Arg(vkarg::vkGetMemoryAndroidHardwareBufferANDROID_device));
    VkMemoryGetAndroidHardwareBufferInfoANDROID* info = c.StructArray<VkMemoryGetAndroidHardwareBufferInfoANDROID>(
        call.Arg(vkarg::vkGetMemoryAndroidHardwareBufferANDROID_pInfo), 1,
        kGs_VkMemoryGetAndroidHardwareBufferInfoANDROID, In_VkMemoryGetAndroidHardwareBufferInfoANDROID);
    std::byte* out = c.GW(call.Arg(vkarg::vkGetMemoryAndroidHardwareBufferANDROID_pBuffer), 4);
    if (o == nullptr || o->kind != Kind::kDevice || info == nullptr || out == nullptr || c.bad ||
        o->dt->vkGetMemoryAndroidHardwareBufferANDROID == nullptr) {
        ReturnResult(call, VK_ERROR_INITIALIZATION_FAILED);
        return;
    }
    AHardwareBuffer* buffer = nullptr;
    const VkResult result = o->dt->vkGetMemoryAndroidHardwareBufferANDROID(o->dev->host, info, &buffer);
    if (result == VK_SUCCESS) {
        St<std::uint32_t>(out, AdoptHostHardwareBuffer(buffer));
    }
    ReturnResult(call, result);
}

struct Custom {
    const char* name;
    void (*thunk)(HleCall&);
};

const Custom kCustom[] = {
    {"vkGetInstanceProcAddr", C_vkGetInstanceProcAddr},
    {"vkGetDeviceProcAddr", C_vkGetDeviceProcAddr},
    {"vkEnumerateInstanceVersion", C_vkEnumerateInstanceVersion},
    {"vkEnumerateInstanceExtensionProperties", C_vkEnumerateInstanceExtensionProperties},
    {"vkEnumerateInstanceLayerProperties", C_vkEnumerateInstanceLayerProperties},
    {"vkEnumerateDeviceExtensionProperties", C_vkEnumerateDeviceExtensionProperties},
    {"vkEnumerateDeviceLayerProperties", C_vkEnumerateDeviceLayerProperties},
    {"vkCreateInstance", C_vkCreateInstance},
    {"vkDestroyInstance", C_vkDestroyInstance},
    {"vkEnumeratePhysicalDevices", C_vkEnumeratePhysicalDevices},
    {"vkCreateDevice", C_vkCreateDevice},
    {"vkDestroyDevice", C_vkDestroyDevice},
    {"vkGetDeviceQueue", C_vkGetDeviceQueue},
    {"vkGetDeviceQueue2", C_vkGetDeviceQueue2},
    {"vkAllocateCommandBuffers", C_vkAllocateCommandBuffers},
    {"vkFreeCommandBuffers", C_vkFreeCommandBuffers},
    {"vkDestroyCommandPool", C_vkDestroyCommandPool},
    {"vkAllocateMemory", C_vkAllocateMemory},
    {"vkFreeMemory", C_vkFreeMemory},
    {"vkMapMemory", C_vkMapMemory},
    {"vkUnmapMemory", C_vkUnmapMemory},
    {"vkFlushMappedMemoryRanges", C_vkFlushMappedMemoryRanges},
    {"vkInvalidateMappedMemoryRanges", C_vkInvalidateMappedMemoryRanges},
    {"vkGetAndroidHardwareBufferPropertiesANDROID", C_vkGetAndroidHardwareBufferPropertiesANDROID},
    {"vkGetMemoryAndroidHardwareBufferANDROID", C_vkGetMemoryAndroidHardwareBufferANDROID},
};

}  // namespace

bool VulkanBridgeEnabled() {
    static const bool enabled = [] {
        std::string value;
        if (const char* env = std::getenv("THROWBACK32_VULKAN")) {
            value = env;
        } else {
            value = LogSwitch("debug.armbat.vulkan");
        }
        const bool on = !value.empty() && value[0] != '0';
        ARMBAT_LOG_INFO(kTag, "vulkan: bridge %s", on ? "on (libvulkan.so is served)" : "off");
        return on;
    }();
    return enabled;
}

void RegisterVulkanFunctions(HleRegistry& registry) {
    g_registry = &registry;
    for (const VkCommandInfo& info : kVkCommands) {
        void (*thunk)(HleCall&) = info.thunk;
        if (thunk == nullptr) {
            for (const Custom& custom : kCustom) {
                if (std::strcmp(custom.name, info.name) == 0) {
                    thunk = custom.thunk;
                    break;
                }
            }
        }
        if (thunk == nullptr) {
            ARMBAT_LOG_ERROR(kTag, "vulkan: %s has no implementation", info.name);
            continue;
        }
        if (std::strcmp(info.name, "vkQueuePresentKHR") == 0) {
            registry.Add(info.name, [thunk](HleCall& call) {
                // One frame a present; the queue stands for the window it feeds.
                pacing::BeforePresent(reinterpret_cast<const void*>(std::uintptr_t{call.Arg(0)}));
                thunk(call);
            });
            continue;
        }
        registry.Add(info.name, thunk);
    }
}

}  // namespace armbat
