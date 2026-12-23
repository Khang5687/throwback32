// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// guest_vulkan.cpp puts a 64-bit driver's memory in front of a 32-bit guest.
// The driver here is made up and strict: it keeps the rules of the Vulkan
// specification a real driver may crash on, and it has two copies of memory
// that is not coherent. The guest is a list of made-up calls, and a model of
// two byte arrays says what each side has to see.
#include "property.h"

#if !__has_include(<vulkan/vulkan.h>)

int main() {
    std::printf("SKIP no Vulkan headers\n");
    return 0;
}

#else

#include <dlfcn.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// The host library has a stand-in of this name.
#define VulkanBridgeEnabled VulkanBridgeEnabledForTest
#include "guest_vulkan.cpp"
#undef VulkanBridgeEnabled

#include "armbat/a32_machine.h"
#include "armbat/guest_arena.h"
#include "armbat/guest_memory.h"

namespace {

constexpr std::uint64_t kAtom = 64;  // nonCoherentAtomSize
constexpr std::uint64_t kPage = 4096;

std::uint64_t Up(std::uint64_t value, std::uint64_t to) { return (value + to - 1) / to * to; }

std::string Number(std::uint64_t value) { return std::to_string(value); }

// ---- the driver -------------------------------------------------------------------

struct Block {
    std::uint64_t size = 0;
    std::uint32_t type = 0;
    std::uint8_t* cpu = nullptr;  // what a mapping shows
    std::uint8_t* gpu = nullptr;  // what the GPU sees: the same bytes when coherent
    std::uint64_t length = 0;     // bytes of address space behind cpu
    int fd = -1;
    bool mapped = false;
    void* placed = nullptr;
    std::uint32_t exported = 0;
    bool imported = false;
    const void* hardware_buffer = nullptr;
};

struct HostBuffer {
    std::uint64_t size = 0;
    std::uint32_t usage = 0;
    std::uint32_t handles = 0;
    std::uint8_t* own = nullptr;  // from the application's allocator
    const VkAllocationCallbacks* allocator = nullptr;
    Block* block = nullptr;
    std::uint64_t offset = 0;
};

struct Job {
    Block* block;
    std::uint64_t offset;
    std::vector<std::uint8_t> bytes;
};

struct Driver {
    // What this phone's driver can do.
    std::set<std::string> extensions;
    bool can_place = false;
    std::uint64_t place = kPage;
    std::uint64_t import = kPage;
    std::uint32_t import_types = 0;
    std::map<std::uint32_t, std::uint32_t> external;  // handle type: feature flags
    std::uint32_t odd_usage = 0;                      // usages it cannot export
    std::vector<VkMemoryPropertyFlags> types;
    bool refuses_extras = false;  // a device with an extension the guest did not ask for
    bool place_fails = false;
    bool import_fails = false;
    bool two_copies = false;  // an exported descriptor that is not the memory

    // What is alive.
    std::set<Block*> blocks;
    std::set<HostBuffer*> buffers;
    std::set<std::string> enabled;
    bool place_enabled = false;
    std::vector<Job> jobs;
    std::vector<std::uint32_t> chain;  // sTypes of the last vkAllocateMemory, the guest's own
    int allocations = 0;
    std::string broke;  // the first rule the bridge broke
};
Driver* d = nullptr;
int g_library;
int g_instance;
int g_physical;
int g_device;
int g_queue;

void Broke(const std::string& what) {
    if (d->broke.empty()) {
        d->broke = "the driver was given " + what;
    }
}

template <typename To, typename From>
To* As(From* from) {
    return reinterpret_cast<To*>(from);
}

// The first struct of a type in a chain.
template <typename T>
const T* Find(const void* chain, VkStructureType type) {
    for (auto* s = static_cast<const VkBaseInStructure*>(chain); s != nullptr; s = s->pNext) {
        if (s->sType == type) {
            return As<const T>(s);
        }
    }
    return nullptr;
}

VkResult D_EnumerateInstanceExtensions(const char*, std::uint32_t* count, VkExtensionProperties*) {
    *count = 0;
    return VK_SUCCESS;
}

VkResult D_EnumerateInstanceVersion(std::uint32_t* version) {
    *version = VK_API_VERSION_1_3;
    return VK_SUCCESS;
}

VkResult D_CreateInstance(const VkInstanceCreateInfo*, const VkAllocationCallbacks*, VkInstance* out) {
    *out = As<VkInstance_T>(&g_instance);
    return VK_SUCCESS;
}

void D_DestroyInstance(VkInstance, const VkAllocationCallbacks*) {}

VkResult D_EnumeratePhysicalDevices(VkInstance, std::uint32_t* count, VkPhysicalDevice* out) {
    if (out != nullptr) {
        out[0] = As<VkPhysicalDevice_T>(&g_physical);
    }
    *count = 1;
    return VK_SUCCESS;
}

VkResult D_EnumerateDeviceExtensions(VkPhysicalDevice, const char*, std::uint32_t* count, VkExtensionProperties* out) {
    std::uint32_t i = 0;
    for (const std::string& name : d->extensions) {
        if (out != nullptr) {
            std::snprintf(out[i].extensionName, sizeof out[i].extensionName, "%s", name.c_str());
        }
        ++i;
    }
    *count = i;
    return VK_SUCCESS;
}

void D_Features2(VkPhysicalDevice, VkPhysicalDeviceFeatures2* out) {
    for (auto* s = static_cast<VkBaseOutStructure*>(out->pNext); s != nullptr; s = s->pNext) {
        if (s->sType == kStypeMapPlacedFeatures) {
            auto* const placed = As<VkPhysicalDeviceMapMemoryPlacedFeaturesEXT>(s);
            placed->memoryMapPlaced = d->can_place ? VK_TRUE : VK_FALSE;
            placed->memoryUnmapReserve = placed->memoryMapPlaced;
        }
    }
}

void D_Properties2(VkPhysicalDevice, VkPhysicalDeviceProperties2* out) {
    for (auto* s = static_cast<VkBaseOutStructure*>(out->pNext); s != nullptr; s = s->pNext) {
        if (s->sType == kStypeMapPlacedProperties) {
            As<VkPhysicalDeviceMapMemoryPlacedPropertiesEXT>(s)->minPlacedMemoryMapAlignment = d->place;
        } else if (s->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_MEMORY_HOST_PROPERTIES_EXT) {
            As<VkPhysicalDeviceExternalMemoryHostPropertiesEXT>(s)->minImportedHostPointerAlignment = d->import;
        }
    }
}

void D_Properties(VkPhysicalDevice, VkPhysicalDeviceProperties* out) {
    *out = {};
    out->apiVersion = VK_API_VERSION_1_3;
    out->limits.nonCoherentAtomSize = kAtom;
}

void D_MemoryProperties(VkPhysicalDevice, VkPhysicalDeviceMemoryProperties* out) {
    *out = {};
    out->memoryHeapCount = 1;
    for (const VkMemoryPropertyFlags flags : d->types) {
        out->memoryTypes[out->memoryTypeCount++].propertyFlags = flags;
    }
}

std::uint32_t ExternalFeatures(std::uint32_t handle, std::uint32_t usage) {
    const auto at = d->external.find(handle);
    return at == d->external.end() || (usage & d->odd_usage) != 0 ? 0 : at->second;
}

void D_ExternalBuffer(VkPhysicalDevice, const VkPhysicalDeviceExternalBufferInfo* info, VkExternalBufferProperties* out) {
    out->externalMemoryProperties = {};
    out->externalMemoryProperties.externalMemoryFeatures = ExternalFeatures(info->handleType, info->usage);
}

VkResult D_CreateDevice(VkPhysicalDevice, const VkDeviceCreateInfo* info, const VkAllocationCallbacks*, VkDevice* out) {
    d->enabled.clear();
    for (std::uint32_t i = 0; i < info->enabledExtensionCount; ++i) {
        const std::string name = info->ppEnabledExtensionNames[i];
        if (d->extensions.count(name) == 0) {
            Broke("the extension " + name + " it does not have");
        }
        d->enabled.insert(name);
    }
    const auto* const placed = Find<VkPhysicalDeviceMapMemoryPlacedFeaturesEXT>(info->pNext, kStypeMapPlacedFeatures);
    d->place_enabled = placed != nullptr && placed->memoryMapPlaced && placed->memoryUnmapReserve;
    if (d->refuses_extras && info->enabledExtensionCount != 0) {
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    *out = As<VkDevice_T>(&g_device);
    return VK_SUCCESS;
}

void D_DestroyDevice(VkDevice, const VkAllocationCallbacks*) {}

void D_GetDeviceQueue(VkDevice, std::uint32_t, std::uint32_t, VkQueue* out) { *out = As<VkQueue_T>(&g_queue); }

bool Coherent(std::uint32_t type) { return (d->types[type] & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) != 0; }

VkResult D_AllocateMemory(VkDevice, const VkMemoryAllocateInfo* info, const VkAllocationCallbacks*, VkDeviceMemory* out) {
    ++d->allocations;
    d->chain.clear();
    auto block = std::make_unique<Block>();
    block->size = info->allocationSize;
    block->type = info->memoryTypeIndex;
    const void* pointer = nullptr;
    const HostBuffer* dedicated = nullptr;
    for (auto* s = static_cast<const VkBaseInStructure*>(info->pNext); s != nullptr; s = s->pNext) {
        switch (static_cast<std::uint32_t>(s->sType)) {
        case VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO:
            block->exported = As<const VkExportMemoryAllocateInfo>(s)->handleTypes;
            break;
        case VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT:
            pointer = As<const VkImportMemoryHostPointerInfoEXT>(s)->pHostPointer;
            break;
        case VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO:
            dedicated = As<const HostBuffer>(As<const VkMemoryDedicatedAllocateInfo>(s)->buffer);
            d->chain.push_back(s->sType);
            break;
        case VK_STRUCTURE_TYPE_IMPORT_ANDROID_HARDWARE_BUFFER_INFO_ANDROID:
            block->hardware_buffer = As<const VkImportAndroidHardwareBufferInfoANDROID>(s)->buffer;
            d->chain.push_back(s->sType);
            break;
        case VK_STRUCTURE_TYPE_MEMORY_PRIORITY_ALLOCATE_INFO_EXT:
            if (As<const VkMemoryPriorityAllocateInfoEXT>(s)->priority != 0.25f) {
                Broke("another memory priority than the guest's");
            }
            d->chain.push_back(s->sType);
            break;
        case VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO:
            if (As<const VkMemoryAllocateFlagsInfo>(s)->flags != 1 || As<const VkMemoryAllocateFlagsInfo>(s)->deviceMask != 5) {
                Broke("other memory flags than the guest's");
            }
            d->chain.push_back(s->sType);
            break;
        default:
            Broke("a struct of type " + Number(s->sType) + " it does not know");
        }
    }
    if (dedicated != nullptr && info->allocationSize != Up(dedicated->size, kAtom)) {
        Broke("a dedicated allocation of " + Number(info->allocationSize) + " bytes for a buffer that needs " + Number(Up(dedicated->size, kAtom)));
    }
    if (block->exported != 0) {
        const std::uint32_t usage = dedicated != nullptr ? dedicated->usage : 0;
        if ((ExternalFeatures(block->exported, usage) & VK_EXTERNAL_MEMORY_FEATURE_EXPORTABLE_BIT) == 0) {
            Broke("memory to export that it cannot export");
        }
        if (dedicated != nullptr && (dedicated->handles & block->exported) == 0) {
            Broke("memory to export for a buffer that was not made for it");
        }
        if (!Coherent(block->type)) {
            Broke("memory to export that needs flushes, which nothing maps");
        }
    }
    const auto bytes = Up(std::max<std::uint64_t>(info->allocationSize, 1), kPage);
    if (pointer != nullptr) {
        if (d->import_fails) {
            return VK_ERROR_INVALID_EXTERNAL_HANDLE;
        }
        if (reinterpret_cast<std::uintptr_t>(pointer) % d->import != 0 || info->allocationSize % d->import != 0) {
            Broke("host memory that is not aligned to " + Number(d->import));
        }
        if ((d->import_types >> info->memoryTypeIndex & 1) == 0) {
            Broke("host memory for a type that cannot hold it");
        }
        if (!Coherent(block->type)) {
            Broke("host memory that needs flushes, which nothing maps");
        }
        block->imported = true;
        block->cpu = static_cast<std::uint8_t*>(const_cast<void*>(pointer));
        block->gpu = block->cpu;
    } else {
        block->fd = memfd_create("vk", MFD_CLOEXEC);
        block->length = bytes;
        void* const map = ftruncate(block->fd, static_cast<off_t>(bytes)) == 0
                              ? mmap(nullptr, bytes, PROT_READ | PROT_WRITE, MAP_SHARED, block->fd, 0)
                              : MAP_FAILED;
        if (map == MAP_FAILED) {
            close(block->fd);
            return VK_ERROR_OUT_OF_HOST_MEMORY;
        }
        block->cpu = static_cast<std::uint8_t*>(map);
        block->gpu = Coherent(block->type) ? block->cpu : new std::uint8_t[bytes]();
        std::memset(block->cpu, 0xcd, info->allocationSize);
    }
    *out = As<VkDeviceMemory_T>(block.get());
    d->blocks.insert(block.release());
    return VK_SUCCESS;
}

void DropPlaced(Block* block) {
    if (block->placed != nullptr) {
        mmap(block->placed, Up(block->size, kPage), PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED | MAP_NORESERVE, -1, 0);
        block->placed = nullptr;
    }
}

Block* Alive(VkDeviceMemory memory, const char* call) {
    auto* const block = As<Block>(memory);
    if (d->blocks.count(block) == 0) {
        Broke(std::string(call) + " of memory that is not there");
        return nullptr;
    }
    return block;
}

void D_FreeMemory(VkDevice, VkDeviceMemory memory, const VkAllocationCallbacks*) {
    Block* const block = Alive(memory, "vkFreeMemory");
    if (block == nullptr) {
        return;
    }
    if (block->imported) {
        // Until now the pages are the driver's to use.
        *static_cast<volatile std::uint8_t*>(block->gpu) = 1;
    }
    DropPlaced(block);
    if (block->gpu != block->cpu) {
        delete[] block->gpu;
    }
    if (block->fd >= 0) {
        munmap(block->cpu, block->length);
        close(block->fd);
    }
    d->blocks.erase(block);
    delete block;
}

VkResult D_MapMemory(VkDevice, VkDeviceMemory memory, VkDeviceSize offset, VkDeviceSize size, VkMemoryMapFlags, void** out) {
    Block* const block = Alive(memory, "vkMapMemory");
    if (block == nullptr) {
        return VK_ERROR_MEMORY_MAP_FAILED;
    }
    if (block->mapped) {
        Broke("vkMapMemory of memory that is mapped");
    }
    if ((d->types[block->type] & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) == 0) {
        Broke("vkMapMemory of memory the CPU cannot see");
    }
    if (offset >= block->size || (size != VK_WHOLE_SIZE && offset + size > block->size)) {
        Broke("vkMapMemory past the end of the memory");
    }
    block->mapped = true;
    *out = block->cpu + offset;
    return VK_SUCCESS;
}

void D_UnmapMemory(VkDevice, VkDeviceMemory memory) {
    if (Block* const block = Alive(memory, "vkUnmapMemory"); block != nullptr) {
        if (!block->mapped || block->placed != nullptr) {
            Broke("vkUnmapMemory of memory that is not mapped");
        }
        block->mapped = false;
    }
}

VkResult D_MapMemory2(VkDevice, const VkMemoryMapInfoKHR* info, void** out) {
    Block* const block = Alive(info->memory, "vkMapMemory2KHR");
    const auto* const place = Find<VkMemoryMapPlacedInfoEXT>(info->pNext, kStypeMapPlacedInfo);
    if (block == nullptr || place == nullptr) {
        return VK_ERROR_MEMORY_MAP_FAILED;
    }
    if (!d->place_enabled) {
        Broke("a placed map without the feature");
    }
    if (block->mapped) {
        Broke("vkMapMemory2KHR of memory that is mapped");
    }
    if (reinterpret_cast<std::uintptr_t>(place->pPlacedAddress) % d->place != 0) {
        Broke("a placed map at an address that is not aligned to " + Number(d->place));
    }
    if (info->size == VK_WHOLE_SIZE ? block->size % d->place != 0 : info->size % d->place != 0) {
        Broke("a placed map of " + Number(block->size) + " bytes, not a multiple of " + Number(d->place));
    }
    if (d->place_fails ||
        mmap(place->pPlacedAddress, Up(block->size, kPage), PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, block->fd, 0) == MAP_FAILED) {
        return VK_ERROR_MEMORY_MAP_FAILED;
    }
    block->placed = place->pPlacedAddress;
    block->mapped = true;
    *out = block->placed;
    return VK_SUCCESS;
}

VkResult D_UnmapMemory2(VkDevice, const VkMemoryUnmapInfoKHR* info) {
    if (Block* const block = Alive(info->memory, "vkUnmapMemory2KHR"); block != nullptr) {
        if (!block->mapped) {
            Broke("vkUnmapMemory2KHR of memory that is not mapped");
        }
        DropPlaced(block);
        block->mapped = false;
    }
    return VK_SUCCESS;
}

VkResult Ranges(const char* call, std::uint32_t count, const VkMappedMemoryRange* ranges, bool flush) {
    if (count == 0) {
        Broke(std::string(call) + " of no memory");
    }
    for (std::uint32_t i = 0; i < count; ++i) {
        const VkMappedMemoryRange& range = ranges[i];
        Block* const block = Alive(range.memory, call);
        if (block == nullptr) {
            continue;
        }
        if (!block->mapped) {
            Broke(std::string(call) + " of memory it has not mapped");
            continue;
        }
        const std::uint64_t size = range.size == VK_WHOLE_SIZE ? block->size - range.offset : range.size;
        if (range.offset % kAtom != 0 || range.offset + size > block->size || (size % kAtom != 0 && range.offset + size != block->size)) {
            Broke(std::string(call) + " of " + Number(size) + " bytes at " + Number(range.offset) + " of " + Number(block->size) + ", neither a multiple of " +
                  Number(kAtom) + " nor up to the end");
            continue;
        }
        if (block->gpu != block->cpu) {
            std::memcpy((flush ? block->gpu : block->cpu) + range.offset, (flush ? block->cpu : block->gpu) + range.offset, size);
        }
    }
    return VK_SUCCESS;
}

VkResult D_Flush(VkDevice, std::uint32_t count, const VkMappedMemoryRange* ranges) {
    return Ranges("vkFlushMappedMemoryRanges", count, ranges, true);
}

VkResult D_Invalidate(VkDevice, std::uint32_t count, const VkMappedMemoryRange* ranges) {
    return Ranges("vkInvalidateMappedMemoryRanges", count, ranges, false);
}

VkResult D_GetMemoryFd(VkDevice, const VkMemoryGetFdInfoKHR* info, int* out) {
    Block* const block = Alive(info->memory, "vkGetMemoryFdKHR");
    if (block == nullptr) {
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    if (block->exported == 0 || block->exported != static_cast<std::uint32_t>(info->handleType)) {
        Broke("vkGetMemoryFdKHR of memory that is not exported");
    }
    if (d->two_copies) {
        *out = memfd_create("copy", MFD_CLOEXEC);
        return ftruncate(*out, static_cast<off_t>(block->length)) == 0 ? VK_SUCCESS : VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    *out = dup(block->fd);
    return VK_SUCCESS;
}

VkResult D_HostPointer(VkDevice, VkExternalMemoryHandleTypeFlagBits, const void*, VkMemoryHostPointerPropertiesEXT* out) {
    out->memoryTypeBits = d->import_types;
    return VK_SUCCESS;
}

// The driver keeps something of its own in memory from the application's
// allocator, and lets it grow.
VkResult D_CreateBuffer(VkDevice, const VkBufferCreateInfo* info, const VkAllocationCallbacks* allocator, VkBuffer* out) {
    auto* const buffer = new HostBuffer;
    buffer->size = info->size;
    buffer->usage = info->usage;
    if (const auto* const external = Find<VkExternalMemoryBufferCreateInfo>(info->pNext, VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO)) {
        buffer->handles = external->handleTypes;
        const std::uint32_t features = ExternalFeatures(external->handleTypes, info->usage);
        const bool host = external->handleTypes == VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT;
        if (!host && ((features & VK_EXTERNAL_MEMORY_FEATURE_EXPORTABLE_BIT) == 0 || (features & VK_EXTERNAL_MEMORY_FEATURE_DEDICATED_ONLY_BIT) != 0)) {
            Broke("a buffer to export that needs memory of its own");
        }
    }
    if (allocator != nullptr) {
        buffer->allocator = allocator;
        auto* const small = static_cast<std::uint8_t*>(
            allocator->pfnAllocation(allocator->pUserData, 24, 64, VK_SYSTEM_ALLOCATION_SCOPE_OBJECT));
        if (small == nullptr || reinterpret_cast<std::uintptr_t>(small) % 64 != 0) {
            Broke("no memory from the application's allocator, or unaligned");
        } else {
            for (std::uint8_t i = 0; i < 24; ++i) {
                small[i] = i;
            }
            buffer->own = static_cast<std::uint8_t*>(
                allocator->pfnReallocation(allocator->pUserData, small, 4096, 64, VK_SYSTEM_ALLOCATION_SCOPE_OBJECT));
            for (std::uint8_t i = 0; buffer->own != nullptr && i < 24; ++i) {
                if (buffer->own[i] != i) {
                    Broke("a grown block without its old bytes");
                }
            }
        }
    }
    d->buffers.insert(buffer);
    *out = As<VkBuffer_T>(buffer);
    return VK_SUCCESS;
}

void D_DestroyBuffer(VkDevice, VkBuffer handle, const VkAllocationCallbacks* allocator) {
    auto* const buffer = As<HostBuffer>(handle);
    if (d->buffers.erase(buffer) == 0) {
        Broke("vkDestroyBuffer of a buffer that is not there");
        return;
    }
    if (allocator != buffer->allocator) {
        Broke("another allocator at vkDestroyBuffer than at vkCreateBuffer");
    }
    if (allocator != nullptr) {
        allocator->pfnFree(allocator->pUserData, buffer->own);
    }
    delete buffer;
}

VkResult D_BindBuffer(VkDevice, VkBuffer handle, VkDeviceMemory memory, VkDeviceSize offset) {
    auto* const buffer = As<HostBuffer>(handle);
    Block* const block = Alive(memory, "vkBindBufferMemory");
    if (block == nullptr || d->buffers.count(buffer) == 0) {
        Broke("vkBindBufferMemory of a buffer that is not there");
        return VK_ERROR_UNKNOWN;
    }
    if (block->exported != 0 && (buffer->handles & block->exported) == 0) {
        Broke("exported memory for a buffer that was not made for it");
    }
    if (block->imported && (buffer->handles & VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT) == 0) {
        Broke("imported memory for a buffer that was not made for it");
    }
    buffer->block = block;
    buffer->offset = offset;
    return VK_SUCCESS;
}

VkResult D_BindBuffer2(VkDevice device, std::uint32_t count, const VkBindBufferMemoryInfo* infos) {
    for (std::uint32_t i = 0; i < count; ++i) {
        D_BindBuffer(device, infos[i].buffer, infos[i].memory, infos[i].memoryOffset);
    }
    return VK_SUCCESS;
}

// The GPU gets to its writes some time before a wait is over.
void Finish() {
    for (const Job& job : d->jobs) {
        std::memcpy(job.block->gpu + job.offset, job.bytes.data(), job.bytes.size());
    }
    d->jobs.clear();
}

VkResult D_Submit(VkQueue, std::uint32_t, const VkSubmitInfo*, VkFence) { return VK_SUCCESS; }
VkResult D_WaitForFences(VkDevice, std::uint32_t, const VkFence*, VkBool32, std::uint64_t) { return Finish(), VK_SUCCESS; }
VkResult D_FenceStatus(VkDevice, VkFence) { return Finish(), VK_SUCCESS; }
VkResult D_QueueWaitIdle(VkQueue) { return Finish(), VK_SUCCESS; }
VkResult D_DeviceWaitIdle(VkDevice) { return Finish(), VK_SUCCESS; }
VkResult D_WaitSemaphores(VkDevice, const VkSemaphoreWaitInfo*, std::uint64_t) { return Finish(), VK_SUCCESS; }
VkResult D_SemaphoreValue(VkDevice, VkSemaphore, std::uint64_t* value) { return Finish(), *value = 1, VK_SUCCESS; }
VkResult D_EventStatus(VkDevice, VkEvent) { return Finish(), VK_EVENT_SET; }
VkResult D_QueryResults(VkDevice, VkQueryPool, std::uint32_t, std::uint32_t, std::size_t, void*, VkDeviceSize, VkQueryResultFlags) {
    return Finish(), VK_SUCCESS;
}

PFN_vkVoidFunction Lookup(const char* wanted) {
    static const std::map<std::string_view, PFN_vkVoidFunction> functions = [] {
        std::map<std::string_view, PFN_vkVoidFunction> all;
        const auto add = [&all](const char* name, auto* function) { all[name] = reinterpret_cast<PFN_vkVoidFunction>(function); };
        add("vkEnumerateInstanceExtensionProperties", D_EnumerateInstanceExtensions);
        add("vkEnumerateInstanceVersion", D_EnumerateInstanceVersion);
        add("vkCreateInstance", D_CreateInstance);
        add("vkDestroyInstance", D_DestroyInstance);
        add("vkEnumeratePhysicalDevices", D_EnumeratePhysicalDevices);
        add("vkEnumerateDeviceExtensionProperties", D_EnumerateDeviceExtensions);
        add("vkGetPhysicalDeviceFeatures2", D_Features2);
        add("vkGetPhysicalDeviceProperties2", D_Properties2);
        add("vkGetPhysicalDeviceProperties", D_Properties);
        add("vkGetPhysicalDeviceMemoryProperties", D_MemoryProperties);
        add("vkGetPhysicalDeviceExternalBufferProperties", D_ExternalBuffer);
        add("vkCreateDevice", D_CreateDevice);
        add("vkDestroyDevice", D_DestroyDevice);
        add("vkGetDeviceQueue", D_GetDeviceQueue);
        add("vkAllocateMemory", D_AllocateMemory);
        add("vkFreeMemory", D_FreeMemory);
        add("vkMapMemory", D_MapMemory);
        add("vkUnmapMemory", D_UnmapMemory);
        add("vkMapMemory2KHR", D_MapMemory2);
        add("vkUnmapMemory2KHR", D_UnmapMemory2);
        add("vkFlushMappedMemoryRanges", D_Flush);
        add("vkInvalidateMappedMemoryRanges", D_Invalidate);
        add("vkGetMemoryFdKHR", D_GetMemoryFd);
        add("vkGetMemoryHostPointerPropertiesEXT", D_HostPointer);
        add("vkCreateBuffer", D_CreateBuffer);
        add("vkDestroyBuffer", D_DestroyBuffer);
        add("vkBindBufferMemory", D_BindBuffer);
        add("vkBindBufferMemory2", D_BindBuffer2);
        add("vkQueueSubmit", D_Submit);
        add("vkWaitForFences", D_WaitForFences);
        add("vkGetFenceStatus", D_FenceStatus);
        add("vkQueueWaitIdle", D_QueueWaitIdle);
        add("vkDeviceWaitIdle", D_DeviceWaitIdle);
        add("vkWaitSemaphores", D_WaitSemaphores);
        add("vkGetSemaphoreCounterValue", D_SemaphoreValue);
        add("vkGetEventStatus", D_EventStatus);
        add("vkGetQueryPoolResults", D_QueryResults);
        return all;
    }();
    const auto at = functions.find(wanted);
    return at == functions.end() ? nullptr : at->second;
}

PFN_vkVoidFunction D_GetDeviceProcAddr(VkDevice, const char* name) { return Lookup(name); }

PFN_vkVoidFunction D_GetInstanceProcAddr(VkInstance, const char* name) {
    return std::string_view(name) == "vkGetDeviceProcAddr" ? reinterpret_cast<PFN_vkVoidFunction>(&D_GetDeviceProcAddr) : Lookup(name);
}

}  // namespace

// The bridge opens the platform's libvulkan: it is this file's. Hidden: only
// this program's own calls come here. ThreadSanitizer looks up the libc
// functions with dlsym before it can run instrumented code like this.
extern "C" [[gnu::visibility("hidden")]] void* dlopen(const char* name, int flags) noexcept {
    if (name != nullptr && std::string_view(name) == "libvulkan.so") {
        return &g_library;
    }
    using Open = void* (*)(const char*, int);
    static const auto next = reinterpret_cast<Open>(dlvsym(RTLD_NEXT, "dlopen", "GLIBC_2.34"));
    static const auto older = reinterpret_cast<Open>(dlvsym(RTLD_NEXT, "dlopen", "GLIBC_2.2.5"));
    return (next != nullptr ? next : older)(name, flags);
}

extern "C" [[gnu::visibility("hidden")]] void* dlsym(void* library, const char* name) noexcept {
    if (library == &g_library) {
        return reinterpret_cast<void*>(&D_GetInstanceProcAddr);
    }
    using Find_ = void* (*)(void*, const char*);
    static const auto next = reinterpret_cast<Find_>(dlvsym(RTLD_NEXT, "dlsym", "GLIBC_2.34"));
    static const auto older = reinterpret_cast<Find_>(dlvsym(RTLD_NEXT, "dlsym", "GLIBC_2.2.5"));
    return (next != nullptr ? next : older)(library, name);
}

// What the parts of the runtime the host library leaves out would do.
namespace {
armbat::GuestMemory* g_guest_memory = nullptr;
int g_known_buffer;
constexpr std::uint32_t kKnownBuffer = 0x12340;
}  // namespace

namespace armbat {

std::uint32_t MapGuestSharedFd(int fd, std::uint32_t length) {
    std::int32_t error = 0;
    return g_guest_memory->Map(0, length, 0x01, fd, 0, &error, 3);
}

AHardwareBuffer* HostHardwareBuffer(std::uint32_t handle) {
    return handle == kKnownBuffer ? reinterpret_cast<AHardwareBuffer*>(&g_known_buffer) : nullptr;
}

std::uint32_t AdoptHostHardwareBuffer(AHardwareBuffer*) { return kKnownBuffer; }

}  // namespace armbat

namespace {

// ---- the guest -------------------------------------------------------------------

constexpr std::uint32_t kStubs = 0x00e00000;
constexpr std::uint32_t kTrap = 0x00f00000;
constexpr std::uint32_t kStack = 0x00800000;
constexpr std::uint32_t kStackSize = 0x00040000;
constexpr std::uint32_t kData = 0x03000000;
constexpr std::uint32_t kDataSize = 0x00010000;

class Guest {
public:
    Guest() : arena_(0x0a000000), machine_(arena_), registry_(machine_, arena_, kStubs),
              memory_(arena_, 0x05000000, 0x09000000, 0x04000000, 0x04100000) {
        const std::uint32_t halt = 0xefffffffu;
        std::string error;
        bool ok = arena_.Ok() && arena_.Map(kTrap, 0x1000) && arena_.Map(kStack, kStackSize) && arena_.Map(kData, kDataSize);
        if (ok) {
            std::memcpy(arena_.Ptr(kTrap), &halt, 4);
            machine_.SetReturnTrap(kTrap);
            g_guest_memory = &memory_;
            armbat::SetGuestMemory(&memory_);
            armbat::RegisterVulkanFunctions(registry_);
            ok = registry_.Prepare(&error);
        }
        if (!ok) {
            std::printf("FAIL no guest: %s\n", error.c_str());
            std::exit(1);
        }
    }

    std::uint32_t Call(const char* name, const std::vector<std::uint32_t>& words) {
        machine_.SetSp(kStack + kStackSize - 128);
        return machine_.CallFunction(registry_.Resolve(name), words);
    }
    std::uint8_t* At(std::uint32_t address) { return reinterpret_cast<std::uint8_t*>(arena_.Base()) + address; }

    // A struct for the next call, eight-byte aligned; its address.
    std::uint32_t Struct(const std::vector<std::uint32_t>& words) {
        const std::uint32_t at = next_;
        std::memcpy(At(at), words.data(), words.size() * 4);
        next_ += static_cast<std::uint32_t>((words.size() * 4 + 15) / 8 * 8);
        return at;
    }
    void Reuse() { next_ = kData; }
    std::uint64_t Long(std::uint32_t address) {
        std::uint64_t value = 0;
        std::memcpy(&value, At(address), 8);
        return value;
    }
    std::uint32_t Word(std::uint32_t address) { return static_cast<std::uint32_t>(Long(address)); }

private:
    armbat::GuestArena arena_;
    armbat::A32Machine machine_;
    armbat::HleRegistry registry_;
    armbat::GuestMemory memory_;
    std::uint32_t next_ = kData;
};
Guest* guest = nullptr;

std::uint32_t Low(std::uint64_t value) { return static_cast<std::uint32_t>(value); }
std::uint32_t High(std::uint64_t value) { return static_cast<std::uint32_t>(value >> 32); }

// ---- the model -------------------------------------------------------------------

// Vulkan's two views of memory, byte by byte; -1 where the specification says
// nothing. Coherent memory uses `cpu` for both.
struct Memory {
    std::uint64_t handle = 0;
    std::uint64_t size = 0;
    bool visible = false;
    bool coherent = false;
    bool dedicated = false;
    std::vector<std::int16_t> cpu;
    std::vector<std::int16_t> gpu;
    std::uint32_t address = 0;  // of the mapping; 0: not mapped
    std::uint64_t from = 0;     // the mapping's offset

    std::vector<std::int16_t>& Gpu() { return coherent ? cpu : gpu; }
};

struct BoundBuffer {
    std::uint64_t handle = 0;
    std::uint64_t size = 0;
    std::uint64_t offset = 0;
    std::size_t memory = 0;
    bool gpu_writes = false;
    std::uint32_t allocator = 0;  // whose allocator made it; 0: none

    // The same functions each time, in a struct at another place.
    std::uint32_t Allocator() const { return allocator == 0 ? 0 : guest->Struct({allocator, 0x1001, 0x1003, 0x1005, 0, 0}); }
};

struct Pending {
    std::size_t memory;
    std::uint64_t offset;
    std::vector<std::uint8_t> bytes;
    bool flushed = false;  // the guest flushed over it meanwhile: who wins is open
};

int g_shown[4];  // memory of each kind the guest got to see: placed, imported, exported, a copy

struct World {
    std::uint32_t instance = 0;
    std::uint32_t device = 0;
    std::uint32_t queue = 0;
    std::map<std::size_t, Memory> memories;
    std::vector<BoundBuffer> buffers;
    std::vector<Pending> pending;
    std::size_t next = 0;
    std::string log;

    bool Busy(std::size_t memory, std::uint64_t offset, std::uint64_t length) const {
        // The bridge follows writes by page: a page the GPU is writing is the
        // GPU's until the wait.
        return std::any_of(pending.begin(), pending.end(), [&](const Pending& p) {
            return p.memory == memory && offset / kPage <= (p.offset + p.bytes.size() - 1) / kPage && p.offset / kPage <= (offset + length - 1) / kPage;
        });
    }
};

void RandomDriver(prop::Random& random, World* world) {
    const auto offer = [&random](const char* name, std::uint32_t percent) {
        if (random.Chance(percent)) {
            d->extensions.insert(name);
        }
    };
    offer("VK_EXT_map_memory_placed", 60);
    offer("VK_KHR_map_memory2", 85);
    offer("VK_KHR_external_memory_fd", 75);
    offer("VK_EXT_external_memory_dma_buf", 60);
    offer("VK_KHR_external_memory", 60);
    offer("VK_EXT_external_memory_host", 60);
    d->can_place = random.Chance(80);
    d->place = kPage << random.Pick<int>({0, 0, 2, 4});
    d->import = kPage << random.Pick<int>({0, 0, 1, 4});
    d->types = {VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT};
    d->import_types = random.Below(8);
    for (const std::uint32_t handle : {VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT, VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT}) {
        const std::uint32_t kind = random.Below(4);
        d->external[handle] = kind == 0   ? 0
                              : kind == 1 ? VK_EXTERNAL_MEMORY_FEATURE_EXPORTABLE_BIT | VK_EXTERNAL_MEMORY_FEATURE_DEDICATED_ONLY_BIT
                                          : VK_EXTERNAL_MEMORY_FEATURE_EXPORTABLE_BIT;
    }
    d->odd_usage = random.Chance(25) ? VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT : 0;
    d->refuses_extras = random.Chance(8);
    d->place_fails = random.Chance(8);
    d->import_fails = random.Chance(8);
    d->two_copies = random.Chance(15);
    const std::string path = random.Pick<std::string>({"", "", "shadow", "host", "host", "fd", "fd"});
    setenv("THROWBACK32_VK_MAP", path.c_str(), 1);
    world->log = path.empty() ? "" : "memory path " + path + ":";
}

std::string OpenDevice(World* world) {
    guest->Reuse();
    const std::uint32_t out = guest->Struct({0, 0});
    std::uint32_t info = guest->Struct({VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, 0, 0, 0, 0, 0, 0, 0});
    std::uint32_t result = guest->Call("vkCreateInstance", {info, 0, out});
    world->instance = guest->Word(out);
    const std::uint32_t count = guest->Struct({1});
    guest->Call("vkEnumeratePhysicalDevices", {world->instance, count, out});
    const std::uint32_t physical = guest->Word(out);
    info = guest->Struct({VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, 0, 0, 0, 0, 0, 0, 0, 0, 0});
    result |= guest->Call("vkCreateDevice", {physical, info, 0, out});
    world->device = guest->Word(out);
    guest->Call("vkGetDeviceQueue", {world->device, 0, 0, out});
    world->queue = guest->Word(out);
    return result == 0 ? "" : "no device";
}

// Buffers and the memory they lie in.
std::string Allocate(prop::Random& random, World* world) {
    Memory memory;
    const std::size_t id = world->next++;
    memory.dedicated = random.Chance(40);
    const std::uint32_t type = random.Pick<std::uint32_t>({0, 1, 1, 1, 2, 2});
    memory.visible = type != 0;
    memory.coherent = type == 1;
    std::vector<BoundBuffer> buffers(memory.dedicated ? 1 : 1 + random.Below(3));
    const std::uint32_t out = guest->Struct({0, 0});
    for (BoundBuffer& buffer : buffers) {
        const std::uint32_t scale = random.Pick<std::uint32_t>({200, 5000, 20000});
        buffer.size = 1 + random.Below(scale);
        buffer.memory = id;
        buffer.gpu_writes = random.Chance(50);
        buffer.offset = Up(memory.size, random.Pick<std::uint64_t>({kAtom, kAtom, kPage}));
        memory.size = buffer.offset + Up(buffer.size, kAtom);
        std::uint32_t usage = random.Pick<std::uint32_t>({VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, VK_BUFFER_USAGE_INDEX_BUFFER_BIT, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
                                                          VK_BUFFER_USAGE_TRANSFER_SRC_BIT, VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT});
        if (buffer.gpu_writes) {
            usage |= random.Pick<std::uint32_t>({VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, VK_BUFFER_USAGE_STORAGE_TEXEL_BUFFER_BIT});
        }
        if (random.Chance(30)) {
            buffer.allocator = 1 + random.Below(3);
        }
        const std::uint32_t allocator = buffer.Allocator();
        const std::uint32_t info =
            guest->Struct({VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, 0, 0, 0, Low(buffer.size), High(buffer.size), usage, 0, 0, 0});
        if (guest->Call("vkCreateBuffer", {world->device, info, allocator, out}) != 0) {
            return "vkCreateBuffer failed";
        }
        buffer.handle = guest->Long(out);
    }
    if (!memory.dedicated && random.Chance(30)) {
        memory.size += random.Below(5000);  // room the buffers do not use
    }
    // The chain: the guest's structs keep their order, and one that no
    // extension the bridge offers has does not reach the driver.
    std::uint32_t chain = 0;
    std::vector<std::uint32_t> want;
    if (memory.dedicated) {
        chain = guest->Struct({VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO, chain, 0, 0, Low(buffers[0].handle), High(buffers[0].handle)});
        want.insert(want.begin(), VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO);
    }
    if (random.Chance(30)) {
        chain = guest->Struct({VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO, chain, 1, 5});
        want.insert(want.begin(), VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO);
    }
    if (random.Chance(30)) {
        chain = guest->Struct({0x7ffffff0u - random.Below(8), chain, 0xabababab, 0xabababab});
    }
    const std::uint32_t info =
        guest->Struct({VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, chain, Low(memory.size), High(memory.size), type, 0});
    world->log += " allocate#" + Number(id) + "(" + Number(memory.size) + (memory.dedicated ? " dedicated" : "") +
                  (!memory.visible ? " hidden" : memory.coherent ? " coherent" : " cached") + ")";
    if (guest->Call("vkAllocateMemory", {world->device, info, 0, out}) != 0) {
        return "vkAllocateMemory failed";
    }
    if (d->chain != want) {
        return "the driver got a chain of " + Number(d->chain.size()) + " structs, not the guest's " + Number(want.size());
    }
    memory.handle = guest->Long(out);
    memory.cpu.assign(memory.size, -1);
    memory.gpu.assign(memory.size, -1);
    for (const BoundBuffer& buffer : buffers) {
        if (random.Chance(50)) {
            guest->Call("vkBindBufferMemory", {world->device, 0xabababab, Low(buffer.handle), High(buffer.handle), Low(memory.handle), High(memory.handle),
                                               Low(buffer.offset), High(buffer.offset)});
        } else {
            const std::uint32_t bind = guest->Struct({VK_STRUCTURE_TYPE_BIND_BUFFER_MEMORY_INFO, 0, Low(buffer.handle), High(buffer.handle), Low(memory.handle),
                                                      High(memory.handle), Low(buffer.offset), High(buffer.offset)});
            guest->Call("vkBindBufferMemory2", {world->device, 1, bind});
        }
        const auto* const bound = reinterpret_cast<const HostBuffer*>(buffer.handle);
        if (bound->block != reinterpret_cast<const Block*>(memory.handle) || bound->offset != buffer.offset) {
            return "a buffer was bound elsewhere";
        }
        world->buffers.push_back(buffer);
    }
    world->memories[id] = std::move(memory);
    return "";
}

void Free(World* world, std::size_t id) {
    for (std::size_t i = world->buffers.size(); i-- > 0;) {
        const BoundBuffer& buffer = world->buffers[i];
        if (buffer.memory == id) {
            guest->Call("vkDestroyBuffer", {world->device, 0xabababab, Low(buffer.handle), High(buffer.handle), buffer.Allocator()});
            world->buffers.erase(world->buffers.begin() + static_cast<std::ptrdiff_t>(i));
        }
    }
    const std::uint64_t handle = world->memories[id].handle;
    guest->Call("vkFreeMemory", {world->device, 0xabababab, Low(handle), High(handle), 0});
    world->memories.erase(id);
}

std::string Map(prop::Random& random, World* world, Memory* memory) {
    memory->from = random.Chance(60) ? 0 : random.Below(static_cast<std::uint32_t>(memory->size / kAtom) + 1) * kAtom;
    if (memory->from >= memory->size) {
        memory->from = 0;
    }
    const std::uint32_t out = guest->Struct({0, 0});
    const std::uint32_t result =
        guest->Call("vkMapMemory", {world->device, 0xabababab, Low(memory->handle), High(memory->handle), Low(memory->from), 0, 0xffffffff, 0xffffffff, 0, out});
    if (result != 0) {
        return "vkMapMemory answered " + std::to_string(static_cast<std::int32_t>(result));
    }
    memory->address = guest->Word(out);
    const auto* const block = reinterpret_cast<const Block*>(memory->handle);
    ++g_shown[block->placed != nullptr ? 0 : block->imported ? 1 : block->exported != 0 && !block->mapped ? 2 : 3];
    return memory->address % kAtom == 0 ? "" : "a mapping at an odd address";
}

// What the guest reads through its mapping is what the CPU's view holds.
std::string Look(const Memory& memory, std::uint64_t offset, std::uint64_t length, const char* when) {
    const std::uint8_t* const bytes = guest->At(memory.address) + (offset - memory.from);
    for (std::uint64_t i = 0; i < length; ++i) {
        const std::int16_t want = memory.cpu[offset + i];
        if (want >= 0 && bytes[i] != want) {
            return "the guest reads " + Number(bytes[i]) + " at " + Number(offset + i) + " of " + Number(memory.size) + " " + when + ", not " +
                   Number(static_cast<std::uint64_t>(want));
        }
    }
    return "";
}

std::string FlushOrInvalidate(prop::Random& random, World* world, bool flush) {
    std::vector<std::uint32_t> words;
    std::uint32_t count = 0;
    for (auto& [id, memory] : world->memories) {
        if (random.Chance(30)) {
            continue;
        }
        if (memory.address == 0) {
            // Wrong of a guest: the driver never hears of it, and memory that
            // needs flushes may hold anything after it.
            if (random.Chance(15)) {
                for (std::uint64_t i = 0; i < memory.size && !memory.coherent; ++i) {
                    memory.cpu[i] = memory.gpu[i] = -1;
                }
                for (Pending& job : world->pending) {
                    job.flushed |= !memory.coherent && job.memory == id;
                }
                words.insert(words.end(), {VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE, 0, Low(memory.handle), High(memory.handle), 0, 0, 0xffffffff, 0xffffffff});
                ++count;
                world->log += (flush ? " flush-unmapped#" : " invalidate-unmapped#") + Number(id);
            }
            continue;
        }
        const std::uint64_t atoms = (memory.size - memory.from + kAtom - 1) / kAtom;
        const std::uint64_t first = random.Chance(50) ? 0 : random.Below(static_cast<std::uint32_t>(atoms));
        const std::uint64_t offset = memory.from + first * kAtom;
        const std::uint64_t end = random.Chance(50) ? memory.size : std::min(memory.size, offset + (1 + random.Below(static_cast<std::uint32_t>(atoms))) * kAtom);
        const std::uint64_t size = end == memory.size && random.Chance(50) ? VK_WHOLE_SIZE : end - offset;
        words.insert(words.end(), {VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE, 0, Low(memory.handle), High(memory.handle), Low(offset), High(offset), Low(size), High(size)});
        ++count;
        world->log += (flush ? " flush#" : " invalidate#") + Number(id) + "(" + Number(offset) + "-" + Number(end) + ")";
        for (std::uint64_t i = offset; i < end && !memory.coherent; ++i) {
            (flush ? memory.gpu : memory.cpu)[i] = (flush ? memory.cpu : memory.gpu)[i];
        }
        for (Pending& job : world->pending) {
            job.flushed |= flush && !memory.coherent && job.memory == id && job.offset < end && offset < job.offset + job.bytes.size();
        }
    }
    if (count == 0) {
        return "";
    }
    const std::uint32_t result = guest->Call(flush ? "vkFlushMappedMemoryRanges" : "vkInvalidateMappedMemoryRanges", {world->device, count, guest->Struct(words)});
    return result == 0 ? "" : "a flush or invalidate failed";
}

std::string Submit(prop::Random& random, World* world) {
    guest->Call("vkQueueSubmit", {world->queue, 0, 0, 0xabababab, 0, 0});
    world->log += " submit";
    for (auto& [id, memory] : world->memories) {
        const std::uint8_t* const bytes = reinterpret_cast<const Block*>(memory.handle)->gpu;
        for (std::uint64_t i = 0; memory.visible && i < memory.size; ++i) {
            const std::int16_t want = memory.Gpu()[i];
            if (want >= 0 && bytes[i] != want) {
                return "the GPU reads " + Number(bytes[i]) + " at " + Number(i) + " of #" + Number(id) + ", not " + Number(static_cast<std::uint64_t>(want));
            }
        }
    }
    for (const BoundBuffer& buffer : world->buffers) {
        Memory& memory = world->memories[buffer.memory];
        if (!buffer.gpu_writes || !memory.visible || random.Chance(50)) {
            continue;
        }
        const std::uint64_t from = random.Below(static_cast<std::uint32_t>(buffer.size));
        Pending job{buffer.memory, buffer.offset + from, {}, false};
        job.bytes.resize(1 + random.Below(static_cast<std::uint32_t>(buffer.size - from)));
        for (std::uint8_t& byte : job.bytes) {
            byte = static_cast<std::uint8_t>(random.Next());
        }
        std::fill_n(memory.Gpu().begin() + static_cast<std::ptrdiff_t>(job.offset), job.bytes.size(), std::int16_t{-1});
        std::fill_n(memory.cpu.begin() + static_cast<std::ptrdiff_t>(job.offset), job.bytes.size(), std::int16_t{-1});
        d->jobs.push_back({reinterpret_cast<Block*>(memory.handle), job.offset, job.bytes});
        world->log += " gpu-writes#" + Number(buffer.memory) + "(" + Number(job.offset) + "+" + Number(job.bytes.size()) + ")";
        world->pending.push_back(std::move(job));
    }
    if (random.Chance(50)) {
        Finish();  // a quick GPU
    }
    return "";
}

// Every call that tells the guest the GPU is done.
void Wait(prop::Random& random, World* world) {
    const std::uint32_t zeros = guest->Struct({0, 0, 0, 0});
    const std::uint32_t pad = 0xabababab;
    const std::string name = random.Pick<std::string>({"vkWaitForFences", "vkGetFenceStatus", "vkQueueWaitIdle", "vkDeviceWaitIdle", "vkWaitSemaphores",
                                                       "vkGetSemaphoreCounterValue", "vkGetEventStatus", "vkGetQueryPoolResults"});
    world->log += " " + name;
    if (name == "vkWaitForFences") {
        guest->Call(name.c_str(), {world->device, 1, zeros, 1, 0xffffffff, 0xffffffff});
    } else if (name == "vkGetFenceStatus" || name == "vkGetEventStatus") {
        guest->Call(name.c_str(), {world->device, pad, 0x10, 0});
    } else if (name == "vkQueueWaitIdle") {
        guest->Call(name.c_str(), {world->queue});
    } else if (name == "vkDeviceWaitIdle") {
        guest->Call(name.c_str(), {world->device});
    } else if (name == "vkWaitSemaphores") {
        const std::uint32_t info = guest->Struct({VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO, 0, 0, 0, 0, 0});
        guest->Call(name.c_str(), {world->device, info, 0xffffffff, 0xffffffff});
    } else if (name == "vkGetSemaphoreCounterValue") {
        guest->Call(name.c_str(), {world->device, pad, 0x10, 0, zeros});
    } else {
        guest->Call(name.c_str(), {world->device, pad, 0x10, 0, 0, 1, 8, zeros, 8, 0, 0});
    }
    for (const Pending& job : world->pending) {
        Memory& memory = world->memories[job.memory];
        const auto to = memory.Gpu().begin() + static_cast<std::ptrdiff_t>(job.offset);
        if (job.flushed) {
            std::fill_n(to, job.bytes.size(), std::int16_t{-1});
        } else {
            std::copy(job.bytes.begin(), job.bytes.end(), to);
        }
    }
    world->pending.clear();
}

// Guest and GPU see each other's writes as Vulkan promises, whatever way the
// bridge found to show the memory, and the driver is only given what the
// specification allows: a flush names mapped memory, a placed map and an
// import have the driver's alignment, only memory the driver can export and a
// buffer made for it is exported.
std::string MemoryCase(prop::Random& random) {
    Driver driver;
    d = &driver;
    World world;
    RandomDriver(random, &world);
    std::string broke = OpenDevice(&world);
    for (int step = 0; step < 40 && broke.empty() && driver.broke.empty(); ++step) {
        guest->Reuse();
        const std::uint32_t kind = random.Below(100);
        if (world.memories.empty() || (kind < 8 && world.memories.size() < 4)) {
            broke = Allocate(random, &world);
            continue;
        }
        if (kind >= 90) {
            Wait(random, &world);
            continue;
        }
        if (kind >= 75) {
            broke = Submit(random, &world);
            continue;
        }
        if (kind >= 65) {
            const bool flush = random.Chance(50);
            broke = FlushOrInvalidate(random, &world, flush);
            continue;
        }
        auto at = world.memories.begin();
        std::advance(at, random.Below(static_cast<std::uint32_t>(world.memories.size())));
        const std::size_t id = at->first;
        Memory& memory = at->second;
        if (kind < 11) {
            if (!world.Busy(id, 0, memory.size)) {
                world.log += " free#" + Number(id);
                Free(&world, id);
            }
            continue;
        }
        if (!memory.visible) {
            continue;
        }
        if (memory.address == 0) {
            world.log += " map#" + Number(id);
            broke = Map(random, &world, &memory);
            continue;
        }
        if (kind < 18) {
            world.log += " unmap#" + Number(id);
            guest->Call("vkUnmapMemory", {world.device, 0xabababab, Low(memory.handle), High(memory.handle)});
            memory.address = 0;
            for (std::uint64_t i = 0; i < memory.size && !memory.coherent; ++i) {
                if (memory.cpu[i] != memory.gpu[i]) {
                    memory.cpu[i] = -1;  // written and never flushed
                }
            }
            continue;
        }
        const std::uint64_t offset = memory.from + random.Below(static_cast<std::uint32_t>(memory.size - memory.from));
        const std::uint64_t length = 1 + random.Below(static_cast<std::uint32_t>(memory.size - offset));
        if (kind < 48 && !world.Busy(id, offset, length)) {
            world.log += " write#" + Number(id) + "(" + Number(offset) + "+" + Number(length) + ")";
            std::uint8_t* const bytes = guest->At(memory.address) + (offset - memory.from);
            for (std::uint64_t i = 0; i < length; ++i) {
                bytes[i] = static_cast<std::uint8_t>(random.Next());
                memory.cpu[offset + i] = bytes[i];
                memory.gpu[offset + i] = -1;
            }
        } else {
            world.log += " read#" + Number(id);
            broke = Look(memory, offset, length, "in a mapping");
        }
    }
    Finish();
    world.pending.clear();
    if (broke.empty()) {
        broke = driver.broke;
    }
    guest->Reuse();
    while (!world.memories.empty()) {
        Free(&world, world.memories.begin()->first);
    }
    guest->Call("vkDestroyDevice", {world.device, 0});
    guest->Call("vkDestroyInstance", {world.instance, 0});
    if (broke.empty() && driver.broke.empty() && (!driver.blocks.empty() || !driver.buffers.empty())) {
        broke = "something was not freed";
    }
    if (broke.empty()) {
        broke = driver.broke;
    }
    return broke.empty() ? "" : broke + "; " + world.log;
}

// A hardware buffer arrives as the platform's own; a handle that names none is
// refused, never passed on.
std::string HardwareBuffers(prop::Random& random) {
    Driver driver;
    d = &driver;
    World world;
    RandomDriver(random, &world);
    std::string broke = OpenDevice(&world);
    const bool known = random.Chance(50);
    std::uint32_t handle = random.Word();
    handle = known || handle == kKnownBuffer ? kKnownBuffer : handle;
    const std::uint32_t out = guest->Struct({0, 0});
    std::uint32_t chain = 0;
    if (random.Chance(50)) {
        chain = guest->Struct({VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO, 0, 1, 5});
    }
    chain = guest->Struct({static_cast<std::uint32_t>(VK_STRUCTURE_TYPE_IMPORT_ANDROID_HARDWARE_BUFFER_INFO_ANDROID), chain, handle});
    const std::uint32_t info = guest->Struct({VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, chain, 4096 + random.Below(100), 0, random.Below(3), 0});
    const std::uint32_t result = guest->Call("vkAllocateMemory", {world.device, info, 0, out});
    if (handle == kKnownBuffer) {
        const auto* const block = reinterpret_cast<const Block*>(guest->Long(out));
        if (result != 0 || block->hardware_buffer != &g_known_buffer) {
            broke = "a known hardware buffer did not reach the driver";
        }
    } else if (static_cast<VkResult>(static_cast<std::int32_t>(result)) != VK_ERROR_INVALID_EXTERNAL_HANDLE || driver.allocations != 0) {
        broke = "handle " + Number(handle) + " answered " + std::to_string(static_cast<std::int32_t>(result)) + " after " + Number(static_cast<std::uint64_t>(driver.allocations)) +
                " driver calls";
    }
    if (result == 0) {
        const std::uint64_t memory = guest->Long(out);
        guest->Call("vkFreeMemory", {world.device, 0, Low(memory), High(memory), 0});
    }
    guest->Call("vkDestroyDevice", {world.device, 0});
    guest->Call("vkDestroyInstance", {world.instance, 0});
    return broke.empty() ? driver.broke : broke;
}

}  // namespace

int main() {
    // How coherent copies are followed is decided once per process: page
    // protection here, comparing pages in the child.
    const pid_t child = fork();
    if (child == 0) {
        setenv("THROWBACK32_VK_DIRTY", "0", 1);
    }
    guest = new Guest();
    prop::Check(child == 0 ? "both sides see the memory, pages compared" : "both sides see the memory, pages protected", 700, MemoryCase);
    if (child == 0) {
        std::fflush(stdout);
        _exit(prop::Finish());
    }
    std::printf("mappings: %d placed, %d imported, %d exported, %d copies\n", g_shown[0], g_shown[1], g_shown[2], g_shown[3]);
    if (std::getenv("TB32_PROP_SEEDS") == nullptr && std::count(std::begin(g_shown), std::end(g_shown), 0) != 0) {
        std::printf("FAIL a kind of mapping was never tried\n");
        return 1;
    }
    prop::Check("a hardware buffer is the platform's or refused", 500, HardwareBuffers);
    int status = 0;
    waitpid(child, &status, 0);
    return status == 0 ? prop::Finish() : 1;
}

#endif
