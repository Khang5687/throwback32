// Throwback32 file, GPL-3; see COPYING.
//
// tb32-vkclear: the Vulkan bridge's end-to-end test. One ARMv7 library, two
// ways in:
//
//   main()                    headless, under throwback32-run: instance,
//                             device, a cleared 64x64 image read back through
//                             mapped memory, guest writes copied by the GPU,
//                             and a remap that must keep its contents.
//   ANativeActivity_onCreate  the same checks, then a swapchain on the
//                             activity's window cleared and presented for 300
//                             frames.
//
// Every check prints one "VK <what> PASS|FAIL" line (stdout and logcat tag
// tb32vk); the last line is "VK DONE fails=N". The memory path the bridge
// picked (placed, fd or shadow) is in the runtime's own log ("vulkan: memory
// maps: ...").
#define VK_NO_PROTOTYPES 1
#define VK_USE_PLATFORM_ANDROID_KHR 1
#include <vulkan/vulkan.h>

#include <android/log.h>
#include <android/native_activity.h>
#include <android/native_window.h>
#include <dlfcn.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static int g_fails;
static volatile int g_stop;

static void say(const char* format, ...) {
    char line[1024];
    va_list args;
    va_start(args, format);
    vsnprintf(line, sizeof line, format, args);
    va_end(args);
    printf("%s\n", line);
    fflush(stdout);
    __android_log_write(ANDROID_LOG_INFO, "tb32vk", line);
}

static int check(int ok, const char* what) {
    say("VK %s %s", what, ok ? "PASS" : "FAIL");
    if (!ok) {
        g_fails++;
    }
    return ok;
}

static int vk_ok(VkResult result, const char* what) {
    if (result == VK_SUCCESS) {
        return 1;
    }
    say("VK %s FAIL (VkResult %d)", what, (int)result);
    g_fails++;
    return 0;
}

#define VK_GLOBAL(X) \
    X(vkEnumerateInstanceVersion) X(vkEnumerateInstanceExtensionProperties) X(vkCreateInstance)
#define VK_INSTANCE(X)                                                                     \
    X(vkDestroyInstance) X(vkEnumeratePhysicalDevices) X(vkGetPhysicalDeviceProperties)   \
    X(vkGetPhysicalDeviceMemoryProperties) X(vkGetPhysicalDeviceQueueFamilyProperties)    \
    X(vkEnumerateDeviceExtensionProperties) X(vkCreateDevice) X(vkGetDeviceProcAddr)      \
    X(vkCreateAndroidSurfaceKHR) X(vkDestroySurfaceKHR)                                   \
    X(vkGetPhysicalDeviceSurfaceSupportKHR) X(vkGetPhysicalDeviceSurfaceCapabilitiesKHR)  \
    X(vkGetPhysicalDeviceSurfaceFormatsKHR)
#define VK_DEVICE(X)                                                                        \
    X(vkDestroyDevice) X(vkGetDeviceQueue) X(vkCreateImage) X(vkDestroyImage)              \
    X(vkGetImageMemoryRequirements) X(vkAllocateMemory) X(vkFreeMemory) X(vkBindImageMemory) \
    X(vkCreateBuffer) X(vkDestroyBuffer) X(vkGetBufferMemoryRequirements)                  \
    X(vkBindBufferMemory) X(vkMapMemory) X(vkUnmapMemory) X(vkFlushMappedMemoryRanges)     \
    X(vkInvalidateMappedMemoryRanges) X(vkCreateCommandPool) X(vkDestroyCommandPool)       \
    X(vkAllocateCommandBuffers) X(vkBeginCommandBuffer) X(vkEndCommandBuffer)              \
    X(vkCmdPipelineBarrier) X(vkCmdClearColorImage) X(vkCmdCopyImageToBuffer)              \
    X(vkCmdCopyBuffer) X(vkQueueSubmit) X(vkCreateFence) X(vkDestroyFence)                 \
    X(vkWaitForFences) X(vkResetFences) X(vkCreateSemaphore) X(vkDestroySemaphore)         \
    X(vkDeviceWaitIdle) X(vkCreateSwapchainKHR) X(vkDestroySwapchainKHR)                   \
    X(vkGetSwapchainImagesKHR) X(vkAcquireNextImageKHR) X(vkQueuePresentKHR)

#define DECLARE(name) static PFN_##name name;
VK_GLOBAL(DECLARE)
VK_INSTANCE(DECLARE)
VK_DEVICE(DECLARE)
static PFN_vkGetInstanceProcAddr vkGetInstanceProcAddr;

struct Ctx {
    VkInstance instance;
    VkPhysicalDevice physical;
    VkPhysicalDeviceMemoryProperties memory;
    uint32_t family;
    VkDevice device;
    VkQueue queue;
    VkCommandPool pool;
    VkCommandBuffer cmd;
    VkFence fence;
    int swapchain_ext;
};

static int has_extension(const VkExtensionProperties* list, uint32_t count, const char* name) {
    for (uint32_t i = 0; i < count; ++i) {
        if (strcmp(list[i].extensionName, name) == 0) {
            return 1;
        }
    }
    return 0;
}

static int open_vulkan(struct Ctx* c, int windowed) {
    void* loader = dlopen("libvulkan.so", RTLD_NOW | RTLD_LOCAL);
    if (!check(loader != NULL, "dlopen libvulkan.so")) {
        say("VK dlerror: %s", dlerror());
        return 0;
    }
    vkGetInstanceProcAddr = (PFN_vkGetInstanceProcAddr)dlsym(loader, "vkGetInstanceProcAddr");
    if (!check(vkGetInstanceProcAddr != NULL, "dlsym vkGetInstanceProcAddr")) {
        return 0;
    }
#define LOAD_GLOBAL(name) name = (PFN_##name)vkGetInstanceProcAddr(NULL, #name);
    VK_GLOBAL(LOAD_GLOBAL)
    if (!check(vkCreateInstance != NULL && vkEnumerateInstanceExtensionProperties != NULL,
               "global entry points")) {
        return 0;
    }

    uint32_t version = VK_API_VERSION_1_0;
    if (vkEnumerateInstanceVersion != NULL) {
        vkEnumerateInstanceVersion(&version);
    }
    say("VK instance version %u.%u.%u", VK_API_VERSION_MAJOR(version),
        VK_API_VERSION_MINOR(version), VK_API_VERSION_PATCH(version));

    uint32_t count = 0;
    vkEnumerateInstanceExtensionProperties(NULL, &count, NULL);
    VkExtensionProperties* extensions = calloc(count ? count : 1, sizeof *extensions);
    vkEnumerateInstanceExtensionProperties(NULL, &count, extensions);
    char names[900] = "";
    for (uint32_t i = 0; i < count; ++i) {
        if (strlen(names) + strlen(extensions[i].extensionName) + 2 < sizeof names) {
            strcat(names, i ? " " : "");
            strcat(names, extensions[i].extensionName);
        }
    }
    say("VK instance extensions (%u): %s", count, names);
    const int surface = has_extension(extensions, count, VK_KHR_SURFACE_EXTENSION_NAME) &&
                        has_extension(extensions, count, VK_KHR_ANDROID_SURFACE_EXTENSION_NAME);
    free(extensions);
    if (windowed && !check(surface, "instance offers VK_KHR_android_surface")) {
        return 0;
    }

    VkApplicationInfo app = {VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.pApplicationName = "tb32-vkclear";
    app.apiVersion = version >= VK_API_VERSION_1_1 ? VK_API_VERSION_1_1 : VK_API_VERSION_1_0;
    const char* instance_extensions[] = {VK_KHR_SURFACE_EXTENSION_NAME,
                                         VK_KHR_ANDROID_SURFACE_EXTENSION_NAME};
    VkInstanceCreateInfo ici = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ici.pApplicationInfo = &app;
    ici.enabledExtensionCount = windowed ? 2 : 0;
    ici.ppEnabledExtensionNames = instance_extensions;
    if (!vk_ok(vkCreateInstance(&ici, NULL, &c->instance), "vkCreateInstance")) {
        return 0;
    }
    check(1, "vkCreateInstance");
#define LOAD_INSTANCE(name) name = (PFN_##name)vkGetInstanceProcAddr(c->instance, #name);
    VK_INSTANCE(LOAD_INSTANCE)

    uint32_t devices = 1;
    VkResult result = vkEnumeratePhysicalDevices(c->instance, &devices, &c->physical);
    if (!check((result == VK_SUCCESS || result == VK_INCOMPLETE) && devices >= 1,
               "vkEnumeratePhysicalDevices")) {
        return 0;
    }
    VkPhysicalDeviceProperties properties;
    vkGetPhysicalDeviceProperties(c->physical, &properties);
    say("VK device %s api %u.%u.%u driver 0x%x vendor 0x%x", properties.deviceName,
        VK_API_VERSION_MAJOR(properties.apiVersion), VK_API_VERSION_MINOR(properties.apiVersion),
        VK_API_VERSION_PATCH(properties.apiVersion), properties.driverVersion,
        properties.vendorID);
    vkGetPhysicalDeviceMemoryProperties(c->physical, &c->memory);
    for (uint32_t i = 0; i < c->memory.memoryTypeCount; ++i) {
        say("VK memory type %u flags 0x%x heap %u", i, c->memory.memoryTypes[i].propertyFlags,
            c->memory.memoryTypes[i].heapIndex);
    }

    uint32_t families = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(c->physical, &families, NULL);
    VkQueueFamilyProperties family_list[16];
    if (families > 16) {
        families = 16;
    }
    vkGetPhysicalDeviceQueueFamilyProperties(c->physical, &families, family_list);
    c->family = UINT32_MAX;
    for (uint32_t i = 0; i < families; ++i) {
        if (family_list[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) {
            c->family = i;
            break;
        }
    }
    if (!check(c->family != UINT32_MAX, "graphics queue family")) {
        return 0;
    }

    count = 0;
    vkEnumerateDeviceExtensionProperties(c->physical, NULL, &count, NULL);
    extensions = calloc(count ? count : 1, sizeof *extensions);
    vkEnumerateDeviceExtensionProperties(c->physical, NULL, &count, extensions);
    c->swapchain_ext = has_extension(extensions, count, VK_KHR_SWAPCHAIN_EXTENSION_NAME);
    say("VK device extensions offered: %u (swapchain %s)", count, c->swapchain_ext ? "yes" : "no");
    free(extensions);
    if (windowed && !check(c->swapchain_ext, "device offers VK_KHR_swapchain")) {
        return 0;
    }

    const float priority = 1.0f;
    VkDeviceQueueCreateInfo queue = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    queue.queueFamilyIndex = c->family;
    queue.queueCount = 1;
    queue.pQueuePriorities = &priority;
    const char* device_extensions[] = {VK_KHR_SWAPCHAIN_EXTENSION_NAME};
    VkDeviceCreateInfo dci = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    dci.queueCreateInfoCount = 1;
    dci.pQueueCreateInfos = &queue;
    dci.enabledExtensionCount = windowed ? 1 : 0;
    dci.ppEnabledExtensionNames = device_extensions;
    if (!vk_ok(vkCreateDevice(c->physical, &dci, NULL, &c->device), "vkCreateDevice")) {
        return 0;
    }
    check(1, "vkCreateDevice");
#define LOAD_DEVICE(name) name = (PFN_##name)vkGetDeviceProcAddr(c->device, #name);
    VK_DEVICE(LOAD_DEVICE)
    if (!check(vkQueueSubmit != NULL && vkCmdClearColorImage != NULL && vkMapMemory != NULL,
               "vkGetDeviceProcAddr core entry points")) {
        return 0;
    }
    vkGetDeviceQueue(c->device, c->family, 0, &c->queue);

    VkCommandPoolCreateInfo pci = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pci.queueFamilyIndex = c->family;
    if (!vk_ok(vkCreateCommandPool(c->device, &pci, NULL, &c->pool), "vkCreateCommandPool")) {
        return 0;
    }
    VkCommandBufferAllocateInfo cai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    cai.commandPool = c->pool;
    cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cai.commandBufferCount = 1;
    if (!vk_ok(vkAllocateCommandBuffers(c->device, &cai, &c->cmd), "vkAllocateCommandBuffers")) {
        return 0;
    }
    VkFenceCreateInfo fci = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    return vk_ok(vkCreateFence(c->device, &fci, NULL, &c->fence), "vkCreateFence");
}

static void close_vulkan(struct Ctx* c) {
    if (c->device != VK_NULL_HANDLE) {
        vkDeviceWaitIdle(c->device);
        if (c->fence != VK_NULL_HANDLE) {
            vkDestroyFence(c->device, c->fence, NULL);
        }
        if (c->pool != VK_NULL_HANDLE) {
            vkDestroyCommandPool(c->device, c->pool, NULL);
        }
        vkDestroyDevice(c->device, NULL);
    }
    if (c->instance != VK_NULL_HANDLE) {
        vkDestroyInstance(c->instance, NULL);
    }
}

static int find_memory(const struct Ctx* c, uint32_t bits, VkMemoryPropertyFlags want) {
    for (uint32_t i = 0; i < c->memory.memoryTypeCount; ++i) {
        if ((bits & (1u << i)) && (c->memory.memoryTypes[i].propertyFlags & want) == want) {
            return (int)i;
        }
    }
    return -1;
}

static void begin(struct Ctx* c) {
    VkCommandBufferBeginInfo info = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    info.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(c->cmd, &info);
}

static int submit_and_wait(struct Ctx* c, const char* what) {
    vkEndCommandBuffer(c->cmd);
    VkSubmitInfo submit = {VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &c->cmd;
    if (!vk_ok(vkQueueSubmit(c->queue, 1, &submit, c->fence), what)) {
        return 0;
    }
    const int ok = vk_ok(vkWaitForFences(c->device, 1, &c->fence, VK_TRUE, 5000000000ull), what);
    vkResetFences(c->device, 1, &c->fence);
    return ok;
}

static void image_barrier(VkCommandBuffer cmd, VkImage image, VkImageLayout from,
                          VkImageLayout to, VkAccessFlags src_access, VkAccessFlags dst_access,
                          VkPipelineStageFlags src_stage, VkPipelineStageFlags dst_stage) {
    VkImageMemoryBarrier barrier = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    barrier.srcAccessMask = src_access;
    barrier.dstAccessMask = dst_access;
    barrier.oldLayout = from;
    barrier.newLayout = to;
    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = image;
    barrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    barrier.subresourceRange.levelCount = 1;
    barrier.subresourceRange.layerCount = 1;
    vkCmdPipelineBarrier(cmd, src_stage, dst_stage, 0, 0, NULL, 0, NULL, 1, &barrier);
}

static void host_read_barrier(VkCommandBuffer cmd) {
    VkMemoryBarrier barrier = {VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    barrier.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1,
                         &barrier, 0, NULL, 0, NULL);
}

struct Buffer {
    VkBuffer buffer;
    VkDeviceMemory memory;
    VkDeviceSize size;
    uint8_t* mapped;
    int coherent;
};

static int make_buffer(struct Ctx* c, VkDeviceSize size, struct Buffer* b, const char* what) {
    memset(b, 0, sizeof *b);
    b->size = size;
    VkBufferCreateInfo bci = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bci.size = size;
    bci.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (!vk_ok(vkCreateBuffer(c->device, &bci, NULL, &b->buffer), what)) {
        return 0;
    }
    VkMemoryRequirements req;
    vkGetBufferMemoryRequirements(c->device, b->buffer, &req);
    int type = find_memory(c, req.memoryTypeBits,
                           VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    b->coherent = type >= 0;
    if (type < 0) {
        type = find_memory(c, req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT);
    }
    if (!check(type >= 0, "host-visible memory type")) {
        return 0;
    }
    VkMemoryAllocateInfo mai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    mai.allocationSize = req.size;
    mai.memoryTypeIndex = (uint32_t)type;
    if (!vk_ok(vkAllocateMemory(c->device, &mai, NULL, &b->memory), what) ||
        !vk_ok(vkBindBufferMemory(c->device, b->buffer, b->memory, 0), what)) {
        return 0;
    }
    void* pointer = NULL;
    if (!vk_ok(vkMapMemory(c->device, b->memory, 0, VK_WHOLE_SIZE, 0, &pointer), what)) {
        return 0;
    }
    b->mapped = pointer;
    say("VK %s: %llu bytes, type %d (%s), mapped at %p", what, (unsigned long long)req.size, type,
        b->coherent ? "coherent" : "non-coherent", pointer);
    return pointer != NULL;
}

static void drop_buffer(struct Ctx* c, struct Buffer* b) {
    if (b->buffer != VK_NULL_HANDLE) {
        vkDestroyBuffer(c->device, b->buffer, NULL);
    }
    if (b->memory != VK_NULL_HANDLE) {
        vkFreeMemory(c->device, b->memory, NULL);
    }
}

static void sync_range(struct Ctx* c, struct Buffer* b, int to_device) {
    if (b->coherent) {
        return;
    }
    VkMappedMemoryRange range = {VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE};
    range.memory = b->memory;
    range.size = VK_WHOLE_SIZE;
    if (to_device) {
        vkFlushMappedMemoryRanges(c->device, 1, &range);
    } else {
        vkInvalidateMappedMemoryRanges(c->device, 1, &range);
    }
}

// Clear an image on the GPU, read it back through mapped memory; write a
// pattern from the guest, let the GPU copy it, read the copy; remap and check
// the contents survived the unmap.
static void run_offscreen(struct Ctx* c) {
    enum { W = 64, H = 64 };
    const VkDeviceSize size = W * H * 4;

    VkImageCreateInfo ici = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ici.imageType = VK_IMAGE_TYPE_2D;
    ici.format = VK_FORMAT_R8G8B8A8_UNORM;
    ici.extent.width = W;
    ici.extent.height = H;
    ici.extent.depth = 1;
    ici.mipLevels = 1;
    ici.arrayLayers = 1;
    ici.samples = VK_SAMPLE_COUNT_1_BIT;
    ici.tiling = VK_IMAGE_TILING_OPTIMAL;
    ici.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    ici.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory image_memory = VK_NULL_HANDLE;
    struct Buffer a = {0}, b = {0};
    if (!vk_ok(vkCreateImage(c->device, &ici, NULL, &image), "vkCreateImage")) {
        return;
    }
    VkMemoryRequirements req;
    vkGetImageMemoryRequirements(c->device, image, &req);
    int type = find_memory(c, req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (type < 0) {
        type = find_memory(c, req.memoryTypeBits, 0);
    }
    VkMemoryAllocateInfo mai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    mai.allocationSize = req.size;
    mai.memoryTypeIndex = (uint32_t)type;
    if (!vk_ok(vkAllocateMemory(c->device, &mai, NULL, &image_memory), "image memory") ||
        !vk_ok(vkBindImageMemory(c->device, image, image_memory, 0), "vkBindImageMemory") ||
        !make_buffer(c, size, &a, "readback buffer") || !make_buffer(c, size, &b, "copy buffer")) {
        goto out;
    }

    // 1. GPU clear -> image -> buffer -> guest pointer.
    memset(a.mapped, 0, size);
    sync_range(c, &a, 1);
    begin(c);
    image_barrier(c->cmd, image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0,
                  VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                  VK_PIPELINE_STAGE_TRANSFER_BIT);
    VkClearColorValue color = {{1.0f, 0.5f, 0.25f, 1.0f}};
    VkImageSubresourceRange whole = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdClearColorImage(c->cmd, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &color, 1, &whole);
    image_barrier(c->cmd, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                  VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT,
                  VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                  VK_PIPELINE_STAGE_TRANSFER_BIT);
    VkBufferImageCopy region = {0};
    region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    region.imageSubresource.layerCount = 1;
    region.imageExtent.width = W;
    region.imageExtent.height = H;
    region.imageExtent.depth = 1;
    vkCmdCopyImageToBuffer(c->cmd, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, a.buffer, 1,
                           &region);
    host_read_barrier(c->cmd);
    if (!submit_and_wait(c, "clear submit")) {
        goto out;
    }
    sync_range(c, &a, 0);
    int bad = -1;
    for (uint32_t i = 0; i < W * H; ++i) {
        const uint8_t* p = a.mapped + i * 4;
        // 0.5 * 255 = 127.5: either neighbour is a correct rounding.
        if (p[0] != 255 || (p[1] != 128 && p[1] != 127) || p[2] != 64 || p[3] != 255) {
            bad = (int)i;
            break;
        }
    }
    const uint8_t* first = a.mapped + (bad < 0 ? 0 : bad * 4);
    say("VK clear pixel %d = (%u,%u,%u,%u)", bad < 0 ? 0 : bad, first[0], first[1], first[2],
        first[3]);
    check(bad < 0, "clear readback (255,128,64,255)");

    // 2. Guest stores -> GPU copy -> second buffer -> guest pointer.
    for (uint32_t i = 0; i < size; ++i) {
        a.mapped[i] = (uint8_t)(i * 7 + 3);
    }
    memset(b.mapped, 0, size);
    sync_range(c, &a, 1);
    sync_range(c, &b, 1);
    begin(c);
    VkBufferCopy copy = {0, 0, size};
    vkCmdCopyBuffer(c->cmd, a.buffer, b.buffer, 1, &copy);
    host_read_barrier(c->cmd);
    if (!submit_and_wait(c, "copy submit")) {
        goto out;
    }
    sync_range(c, &b, 0);
    bad = -1;
    for (uint32_t i = 0; i < size; ++i) {
        if (b.mapped[i] != (uint8_t)(i * 7 + 3)) {
            bad = (int)i;
            break;
        }
    }
    if (bad >= 0) {
        say("VK copy byte %d = %u, want %u", bad, b.mapped[bad], (uint8_t)(bad * 7 + 3));
    }
    check(bad < 0, "guest write -> GPU copy -> guest read");

    // 3. Unmap and map again: the GPU's copy must still be there.
    vkUnmapMemory(c->device, b.memory);
    b.mapped = NULL;
    void* again = NULL;
    if (vk_ok(vkMapMemory(c->device, b.memory, 0, VK_WHOLE_SIZE, 0, &again), "remap")) {
        b.mapped = again;
        sync_range(c, &b, 0);
        bad = -1;
        for (uint32_t i = 0; i < size; ++i) {
            if (b.mapped[i] != (uint8_t)(i * 7 + 3)) {
                bad = (int)i;
                break;
            }
        }
        check(bad < 0, "remap keeps contents");
    }

out:
    drop_buffer(c, &a);
    drop_buffer(c, &b);
    if (image != VK_NULL_HANDLE) {
        vkDestroyImage(c->device, image, NULL);
    }
    if (image_memory != VK_NULL_HANDLE) {
        vkFreeMemory(c->device, image_memory, NULL);
    }
}

static double now_seconds(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}

// A swapchain on the activity's window, cleared to a moving colour and
// presented for 300 frames.
static void run_window(struct Ctx* c, ANativeWindow* window) {
    enum { kFrames = 300, kMaxImages = 8 };
    VkSurfaceKHR surface = VK_NULL_HANDLE;
    VkSwapchainKHR swapchain = VK_NULL_HANDLE;
    VkSemaphore acquired = VK_NULL_HANDLE;
    VkSemaphore rendered[kMaxImages] = {0};
    uint32_t image_count = 0;

    VkAndroidSurfaceCreateInfoKHR sci = {VK_STRUCTURE_TYPE_ANDROID_SURFACE_CREATE_INFO_KHR};
    sci.window = window;
    if (!vk_ok(vkCreateAndroidSurfaceKHR(c->instance, &sci, NULL, &surface),
               "vkCreateAndroidSurfaceKHR")) {
        return;
    }
    check(1, "vkCreateAndroidSurfaceKHR");
    VkBool32 supported = VK_FALSE;
    vkGetPhysicalDeviceSurfaceSupportKHR(c->physical, c->family, surface, &supported);
    if (!check(supported == VK_TRUE, "queue family presents to surface")) {
        goto out;
    }
    VkSurfaceCapabilitiesKHR caps;
    if (!vk_ok(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(c->physical, surface, &caps),
               "surface capabilities")) {
        goto out;
    }
    uint32_t format_count = 0;
    vkGetPhysicalDeviceSurfaceFormatsKHR(c->physical, surface, &format_count, NULL);
    VkSurfaceFormatKHR formats[32];
    if (format_count > 32) {
        format_count = 32;
    }
    vkGetPhysicalDeviceSurfaceFormatsKHR(c->physical, surface, &format_count, formats);
    if (!check(format_count > 0, "surface formats")) {
        goto out;
    }
    VkSurfaceFormatKHR format = formats[0];
    for (uint32_t i = 0; i < format_count; ++i) {
        if (formats[i].format == VK_FORMAT_R8G8B8A8_UNORM) {
            format = formats[i];
            break;
        }
    }
    VkExtent2D extent = caps.currentExtent;
    if (extent.width == UINT32_MAX) {
        extent.width = (uint32_t)ANativeWindow_getWidth(window);
        extent.height = (uint32_t)ANativeWindow_getHeight(window);
    }
    say("VK surface %ux%u format %d images %u..%u usage 0x%x transform 0x%x alpha 0x%x",
        extent.width, extent.height, (int)format.format, caps.minImageCount, caps.maxImageCount,
        caps.supportedUsageFlags, caps.currentTransform, caps.supportedCompositeAlpha);
    if (!check((caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT) != 0,
               "swapchain images take transfer writes")) {
        goto out;
    }
    VkCompositeAlphaFlagBitsKHR alpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    if (!(caps.supportedCompositeAlpha & alpha)) {
        alpha = (caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR)
                    ? VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR
                    : (VkCompositeAlphaFlagBitsKHR)(caps.supportedCompositeAlpha &
                                                    -caps.supportedCompositeAlpha);
    }
    uint32_t wanted = caps.minImageCount + 1;
    if (caps.maxImageCount != 0 && wanted > caps.maxImageCount) {
        wanted = caps.maxImageCount;
    }
    VkSwapchainCreateInfoKHR sw = {VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
    sw.surface = surface;
    sw.minImageCount = wanted;
    sw.imageFormat = format.format;
    sw.imageColorSpace = format.colorSpace;
    sw.imageExtent = extent;
    sw.imageArrayLayers = 1;
    sw.imageUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    sw.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    sw.preTransform = caps.currentTransform;
    sw.compositeAlpha = alpha;
    sw.presentMode = VK_PRESENT_MODE_FIFO_KHR;
    sw.clipped = VK_TRUE;
    if (!vk_ok(vkCreateSwapchainKHR(c->device, &sw, NULL, &swapchain), "vkCreateSwapchainKHR")) {
        goto out;
    }
    check(1, "vkCreateSwapchainKHR");
    VkImage images[kMaxImages];
    image_count = kMaxImages;
    VkResult listed = vkGetSwapchainImagesKHR(c->device, swapchain, &image_count, images);
    if (!check(listed == VK_SUCCESS || listed == VK_INCOMPLETE, "vkGetSwapchainImagesKHR")) {
        goto out;
    }
    say("VK swapchain images: %u", image_count);
    VkSemaphoreCreateInfo semi = {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    vkCreateSemaphore(c->device, &semi, NULL, &acquired);
    for (uint32_t i = 0; i < image_count; ++i) {
        vkCreateSemaphore(c->device, &semi, NULL, &rendered[i]);
    }

    int presented = 0;
    int suboptimal = 0;
    const double start = now_seconds();
    for (int frame = 0; frame < kFrames && !g_stop; ++frame) {
        uint32_t index = 0;
        VkResult got = vkAcquireNextImageKHR(c->device, swapchain, 1000000000ull, acquired,
                                             VK_NULL_HANDLE, &index);
        if (got == VK_SUBOPTIMAL_KHR) {
            suboptimal++;
        } else if (!vk_ok(got, "vkAcquireNextImageKHR")) {
            break;
        }
        begin(c);
        image_barrier(c->cmd, images[index], VK_IMAGE_LAYOUT_UNDEFINED,
                      VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, VK_ACCESS_TRANSFER_WRITE_BIT,
                      VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
        const float t = (float)frame / kFrames;
        VkClearColorValue color = {{t, 0.5f, 1.0f - t, 1.0f}};
        VkImageSubresourceRange whole = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCmdClearColorImage(c->cmd, images[index], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &color,
                             1, &whole);
        image_barrier(c->cmd, images[index], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                      VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_ACCESS_TRANSFER_WRITE_BIT, 0,
                      VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT);
        vkEndCommandBuffer(c->cmd);
        const VkPipelineStageFlags wait_stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
        VkSubmitInfo submit = {VK_STRUCTURE_TYPE_SUBMIT_INFO};
        submit.waitSemaphoreCount = 1;
        submit.pWaitSemaphores = &acquired;
        submit.pWaitDstStageMask = &wait_stage;
        submit.commandBufferCount = 1;
        submit.pCommandBuffers = &c->cmd;
        submit.signalSemaphoreCount = 1;
        submit.pSignalSemaphores = &rendered[index];
        if (!vk_ok(vkQueueSubmit(c->queue, 1, &submit, c->fence), "frame submit")) {
            break;
        }
        VkPresentInfoKHR present = {VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
        present.waitSemaphoreCount = 1;
        present.pWaitSemaphores = &rendered[index];
        present.swapchainCount = 1;
        present.pSwapchains = &swapchain;
        present.pImageIndices = &index;
        VkResult shown = vkQueuePresentKHR(c->queue, &present);
        vkWaitForFences(c->device, 1, &c->fence, VK_TRUE, 5000000000ull);
        vkResetFences(c->device, 1, &c->fence);
        if (shown == VK_SUBOPTIMAL_KHR) {
            suboptimal++;
        } else if (!vk_ok(shown, "vkQueuePresentKHR")) {
            break;
        }
        presented++;
    }
    const double seconds = now_seconds() - start;
    say("VK presented %d frames in %.2f s (%.1f fps), suboptimal %d", presented, seconds,
        seconds > 0 ? presented / seconds : 0.0, suboptimal);
    check(presented == kFrames, "swapchain present 300 frames");

out:
    if (c->device != VK_NULL_HANDLE) {
        vkDeviceWaitIdle(c->device);
        for (uint32_t i = 0; i < image_count && i < kMaxImages; ++i) {
            if (rendered[i] != VK_NULL_HANDLE) {
                vkDestroySemaphore(c->device, rendered[i], NULL);
            }
        }
        if (acquired != VK_NULL_HANDLE) {
            vkDestroySemaphore(c->device, acquired, NULL);
        }
        if (swapchain != VK_NULL_HANDLE) {
            vkDestroySwapchainKHR(c->device, swapchain, NULL);
        }
    }
    vkDestroySurfaceKHR(c->instance, surface, NULL);
}

static void run_all(ANativeWindow* window) {
    struct Ctx c;
    memset(&c, 0, sizeof c);
    g_fails = 0;
    say("VK tb32-vkclear start (%s)", window ? "windowed" : "headless");
    if (open_vulkan(&c, window != NULL)) {
        run_offscreen(&c);
        if (window != NULL) {
            run_window(&c, window);
        }
    }
    close_vulkan(&c);
    say("VK DONE fails=%d", g_fails);
}

int main(void) {
    run_all(NULL);
    return g_fails == 0 ? 0 : 1;
}

// --- NativeActivity entry -------------------------------------------------------
static pthread_t g_thread;
static int g_started;

static void* render_thread(void* window) {
    run_all((ANativeWindow*)window);
    return NULL;
}

static void on_window_created(ANativeActivity* activity, ANativeWindow* window) {
    (void)activity;
    if (g_started) {
        return;
    }
    g_started = 1;
    g_stop = 0;
    pthread_create(&g_thread, NULL, render_thread, window);
}

static void on_window_destroyed(ANativeActivity* activity, ANativeWindow* window) {
    (void)activity;
    (void)window;
    if (g_started) {
        g_stop = 1;
        pthread_join(g_thread, NULL);
    }
}

__attribute__((visibility("default"))) void ANativeActivity_onCreate(ANativeActivity* activity,
                                                                      void* saved, size_t size) {
    (void)saved;
    (void)size;
    activity->callbacks->onNativeWindowCreated = on_window_created;
    activity->callbacks->onNativeWindowDestroyed = on_window_destroyed;
}
