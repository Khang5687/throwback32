// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// tb32-vkclear: the Vulkan bridge's end-to-end test. One ARMv7 library, two
// ways in:
//
//   main()                    headless, under throwback32-run: instance,
//                             device, a cleared 64x64 image read back through
//                             mapped memory, guest writes copied by the GPU,
//                             a remap that must keep its contents, a textured
//                             draw (render pass, pipeline, pipeline cache,
//                             descriptor sets written directly and by update
//                             template, specialization and push constants)
//                             checked pixel by pixel, and a timed streaming
//                             bench of mapped memory (non-dedicated and
//                             dedicated allocations), and an AHardwareBuffer
//                             imported as an image's memory, cleared by the
//                             GPU, read back through its CPU lock and
//                             exported again.
//   ANativeActivity_onCreate  the same checks, then a swapchain on the
//                             activity's window cleared and presented for 300
//                             frames.
//
// Every check prints one "VK <what> PASS|FAIL" line (stdout and logcat tag
// tb32vk); the last line is "VK DONE fails=N". The memory path the bridge
// picked (placed, host, fd or shadow) is in the runtime's own log ("vulkan:
// memory maps: ..."), and so is what the shadow path cost ("vulkan: shadow
// sync ...").
#define VK_NO_PROTOTYPES 1
#define VK_USE_PLATFORM_ANDROID_KHR 1
#include <vulkan/vulkan.h>

#include <android/hardware_buffer.h>
#include <android/log.h>
#include <android/native_activity.h>
#include <android/native_window.h>
#include <dlfcn.h>
#include <pthread.h>
#include <stdarg.h>
#include <stddef.h>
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
    X(vkGetSwapchainImagesKHR) X(vkAcquireNextImageKHR) X(vkQueuePresentKHR)               \
    X(vkCreateImageView) X(vkDestroyImageView) X(vkCreateSampler) X(vkDestroySampler)      \
    X(vkCreateShaderModule) X(vkDestroyShaderModule) X(vkCreateRenderPass)                 \
    X(vkDestroyRenderPass) X(vkCreateFramebuffer) X(vkDestroyFramebuffer)                  \
    X(vkCreateDescriptorSetLayout) X(vkDestroyDescriptorSetLayout)                         \
    X(vkCreatePipelineLayout) X(vkDestroyPipelineLayout) X(vkCreateDescriptorPool)         \
    X(vkDestroyDescriptorPool) X(vkAllocateDescriptorSets) X(vkUpdateDescriptorSets)       \
    X(vkCreateDescriptorUpdateTemplate) X(vkDestroyDescriptorUpdateTemplate)               \
    X(vkUpdateDescriptorSetWithTemplate) X(vkCreatePipelineCache)                          \
    X(vkDestroyPipelineCache) X(vkGetPipelineCacheData) X(vkCreateGraphicsPipelines)       \
    X(vkDestroyPipeline) X(vkCmdCopyBufferToImage) X(vkCmdBeginRenderPass)                 \
    X(vkCmdEndRenderPass) X(vkCmdBindPipeline) X(vkCmdBindDescriptorSets)                  \
    X(vkCmdBindVertexBuffers) X(vkCmdBindIndexBuffer) X(vkCmdPushConstants)                \
    X(vkCmdSetViewport) X(vkCmdSetScissor) X(vkCmdDrawIndexed)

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
    uint32_t api;  // the version the instance asked for
    VkDevice device;
    VkQueue queue;
    VkCommandPool pool;
    VkCommandBuffer cmd;
    VkFence fence;
    int swapchain_ext;
    int ahb_ext;  // VK_ANDROID_external_memory_android_hardware_buffer enabled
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
    c->api = app.apiVersion;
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
    c->ahb_ext = c->api >= VK_API_VERSION_1_1 && properties.apiVersion >= VK_API_VERSION_1_1 &&
                 has_extension(extensions, count,
                               VK_ANDROID_EXTERNAL_MEMORY_ANDROID_HARDWARE_BUFFER_EXTENSION_NAME) &&
                 has_extension(extensions, count, VK_EXT_QUEUE_FAMILY_FOREIGN_EXTENSION_NAME);
    say("VK device extensions offered: %u (swapchain %s, ahb %s)", count,
        c->swapchain_ext ? "yes" : "no", c->ahb_ext ? "yes" : "no");
    free(extensions);
    if (windowed && !check(c->swapchain_ext, "device offers VK_KHR_swapchain")) {
        return 0;
    }

    const float priority = 1.0f;
    VkDeviceQueueCreateInfo queue = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    queue.queueFamilyIndex = c->family;
    queue.queueCount = 1;
    queue.pQueuePriorities = &priority;
    const char* device_extensions[3];
    uint32_t enabled = 0;
    if (windowed) {
        device_extensions[enabled++] = VK_KHR_SWAPCHAIN_EXTENSION_NAME;
    }
    if (c->ahb_ext) {
        device_extensions[enabled++] = VK_ANDROID_EXTERNAL_MEMORY_ANDROID_HARDWARE_BUFFER_EXTENSION_NAME;
        device_extensions[enabled++] = VK_EXT_QUEUE_FAMILY_FOREIGN_EXTENSION_NAME;
    }
    VkDeviceCreateInfo dci = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    dci.queueCreateInfoCount = 1;
    dci.pQueueCreateInfos = &queue;
    dci.enabledExtensionCount = enabled;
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

// A host-visible buffer, mapped for its life. usage is added to the transfer
// bits; dedicated gives it its own allocation (VkMemoryDedicatedAllocateInfo).
static int make_buffer(struct Ctx* c, VkDeviceSize size, VkBufferUsageFlags usage, int dedicated,
                       struct Buffer* b, const char* what) {
    memset(b, 0, sizeof *b);
    b->size = size;
    VkBufferCreateInfo bci = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bci.size = size;
    bci.usage = usage | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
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
    VkMemoryDedicatedAllocateInfo own = {VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO};
    own.buffer = b->buffer;
    VkMemoryAllocateInfo mai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    mai.pNext = dedicated ? &own : NULL;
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
        !make_buffer(c, size, 0, 0, &a, "readback buffer") ||
        !make_buffer(c, size, 0, 0, &b, "copy buffer")) {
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

// glslc -O --target-env=vulkan1.0 -mfmt=c of:
//   #version 450
//   layout(location = 0) in vec2 pos;
//   layout(location = 1) in vec2 uv;
//   layout(location = 0) out vec2 v_uv;
//   void main() {
//       v_uv = uv;
//       gl_Position = vec4(pos, 0.0, 1.0);
//   }
static const uint32_t kDrawVert[] = {
    0x07230203, 0x00010000, 0x000d000a, 0x0000001f, 0x00000000, 0x00020011, 0x00000001,
    0x0006000b, 0x00000001, 0x4c534c47, 0x6474732e, 0x3035342e, 0x00000000, 0x0003000e,
    0x00000000, 0x00000001, 0x0009000f, 0x00000000, 0x00000004, 0x6e69616d, 0x00000000,
    0x00000009, 0x0000000b, 0x00000013, 0x00000016, 0x00040047, 0x00000009, 0x0000001e,
    0x00000000, 0x00040047, 0x0000000b, 0x0000001e, 0x00000001, 0x00050048, 0x00000011,
    0x00000000, 0x0000000b, 0x00000000, 0x00050048, 0x00000011, 0x00000001, 0x0000000b,
    0x00000001, 0x00050048, 0x00000011, 0x00000002, 0x0000000b, 0x00000003, 0x00050048,
    0x00000011, 0x00000003, 0x0000000b, 0x00000004, 0x00030047, 0x00000011, 0x00000002,
    0x00040047, 0x00000016, 0x0000001e, 0x00000000, 0x00020013, 0x00000002, 0x00030021,
    0x00000003, 0x00000002, 0x00030016, 0x00000006, 0x00000020, 0x00040017, 0x00000007,
    0x00000006, 0x00000002, 0x00040020, 0x00000008, 0x00000003, 0x00000007, 0x0004003b,
    0x00000008, 0x00000009, 0x00000003, 0x00040020, 0x0000000a, 0x00000001, 0x00000007,
    0x0004003b, 0x0000000a, 0x0000000b, 0x00000001, 0x00040017, 0x0000000d, 0x00000006,
    0x00000004, 0x00040015, 0x0000000e, 0x00000020, 0x00000000, 0x0004002b, 0x0000000e,
    0x0000000f, 0x00000001, 0x0004001c, 0x00000010, 0x00000006, 0x0000000f, 0x0006001e,
    0x00000011, 0x0000000d, 0x00000006, 0x00000010, 0x00000010, 0x00040020, 0x00000012,
    0x00000003, 0x00000011, 0x0004003b, 0x00000012, 0x00000013, 0x00000003, 0x00040015,
    0x00000014, 0x00000020, 0x00000001, 0x0004002b, 0x00000014, 0x00000015, 0x00000000,
    0x0004003b, 0x0000000a, 0x00000016, 0x00000001, 0x0004002b, 0x00000006, 0x00000018,
    0x00000000, 0x0004002b, 0x00000006, 0x00000019, 0x3f800000, 0x00040020, 0x0000001d,
    0x00000003, 0x0000000d, 0x00050036, 0x00000002, 0x00000004, 0x00000000, 0x00000003,
    0x000200f8, 0x00000005, 0x0004003d, 0x00000007, 0x0000000c, 0x0000000b, 0x0003003e,
    0x00000009, 0x0000000c, 0x0004003d, 0x00000007, 0x00000017, 0x00000016, 0x00050051,
    0x00000006, 0x0000001a, 0x00000017, 0x00000000, 0x00050051, 0x00000006, 0x0000001b,
    0x00000017, 0x00000001, 0x00070050, 0x0000000d, 0x0000001c, 0x0000001a, 0x0000001b,
    0x00000018, 0x00000019, 0x00050041, 0x0000001d, 0x0000001e, 0x00000013, 0x00000015,
    0x0003003e, 0x0000001e, 0x0000001c, 0x000100fd, 0x00010038};

// glslc -O --target-env=vulkan1.0 -mfmt=c of:
//   #version 450
//   layout(constant_id = 0) const float kBlue = 1.0;
//   layout(set = 0, binding = 0) uniform Tint { vec4 tint; } u;
//   layout(set = 0, binding = 1) uniform sampler2D tex;
//   layout(push_constant) uniform Push { float alpha; } p;
//   layout(location = 0) in vec2 v_uv;
//   layout(location = 0) out vec4 o;
//   void main() {
//       vec4 c = texture(tex, v_uv) * u.tint;
//       c.b *= kBlue;
//       c.a = p.alpha;
//       o = c;
//   }
static const uint32_t kDrawFrag[] = {
    0x07230203, 0x00010000, 0x000d000a, 0x00000035, 0x00000000, 0x00020011, 0x00000001,
    0x0006000b, 0x00000001, 0x4c534c47, 0x6474732e, 0x3035342e, 0x00000000, 0x0003000e,
    0x00000000, 0x00000001, 0x0007000f, 0x00000004, 0x00000004, 0x6e69616d, 0x00000000,
    0x00000011, 0x0000002e, 0x00030010, 0x00000004, 0x00000007, 0x00040047, 0x0000000d,
    0x00000022, 0x00000000, 0x00040047, 0x0000000d, 0x00000021, 0x00000001, 0x00040047,
    0x00000011, 0x0000001e, 0x00000000, 0x00050048, 0x00000014, 0x00000000, 0x00000023,
    0x00000000, 0x00030047, 0x00000014, 0x00000002, 0x00040047, 0x00000016, 0x00000022,
    0x00000000, 0x00040047, 0x00000016, 0x00000021, 0x00000000, 0x00040047, 0x0000001d,
    0x00000001, 0x00000000, 0x00050048, 0x00000025, 0x00000000, 0x00000023, 0x00000000,
    0x00030047, 0x00000025, 0x00000002, 0x00040047, 0x0000002e, 0x0000001e, 0x00000000,
    0x00020013, 0x00000002, 0x00030021, 0x00000003, 0x00000002, 0x00030016, 0x00000006,
    0x00000020, 0x00040017, 0x00000007, 0x00000006, 0x00000004, 0x00090019, 0x0000000a,
    0x00000006, 0x00000001, 0x00000000, 0x00000000, 0x00000000, 0x00000001, 0x00000000,
    0x0003001b, 0x0000000b, 0x0000000a, 0x00040020, 0x0000000c, 0x00000000, 0x0000000b,
    0x0004003b, 0x0000000c, 0x0000000d, 0x00000000, 0x00040017, 0x0000000f, 0x00000006,
    0x00000002, 0x00040020, 0x00000010, 0x00000001, 0x0000000f, 0x0004003b, 0x00000010,
    0x00000011, 0x00000001, 0x0003001e, 0x00000014, 0x00000007, 0x00040020, 0x00000015,
    0x00000002, 0x00000014, 0x0004003b, 0x00000015, 0x00000016, 0x00000002, 0x00040015,
    0x00000017, 0x00000020, 0x00000001, 0x0004002b, 0x00000017, 0x00000018, 0x00000000,
    0x00040020, 0x00000019, 0x00000002, 0x00000007, 0x00040032, 0x00000006, 0x0000001d,
    0x3f800000, 0x0003001e, 0x00000025, 0x00000006, 0x00040020, 0x00000026, 0x00000009,
    0x00000025, 0x0004003b, 0x00000026, 0x00000027, 0x00000009, 0x00040020, 0x00000028,
    0x00000009, 0x00000006, 0x00040020, 0x0000002d, 0x00000003, 0x00000007, 0x0004003b,
    0x0000002d, 0x0000002e, 0x00000003, 0x00050036, 0x00000002, 0x00000004, 0x00000000,
    0x00000003, 0x000200f8, 0x00000005, 0x0004003d, 0x0000000b, 0x0000000e, 0x0000000d,
    0x0004003d, 0x0000000f, 0x00000012, 0x00000011, 0x00050057, 0x00000007, 0x00000013,
    0x0000000e, 0x00000012, 0x00050041, 0x00000019, 0x0000001a, 0x00000016, 0x00000018,
    0x0004003d, 0x00000007, 0x0000001b, 0x0000001a, 0x00050085, 0x00000007, 0x0000001c,
    0x00000013, 0x0000001b, 0x00050051, 0x00000006, 0x00000022, 0x0000001c, 0x00000002,
    0x00050085, 0x00000006, 0x00000023, 0x00000022, 0x0000001d, 0x00060052, 0x00000007,
    0x00000032, 0x00000023, 0x0000001c, 0x00000002, 0x00050041, 0x00000028, 0x00000029,
    0x00000027, 0x00000018, 0x0004003d, 0x00000006, 0x0000002a, 0x00000029, 0x00060052,
    0x00000007, 0x00000034, 0x0000002a, 0x00000032, 0x00000003, 0x0003003e, 0x0000002e,
    0x00000034, 0x000100fd, 0x00010038};

// A 2D RGBA8 image in device memory with a view of it.
static int make_image(struct Ctx* c, uint32_t w, uint32_t h, VkImageUsageFlags usage, VkImage* image,
                      VkDeviceMemory* memory, VkImageView* view, const char* what) {
    VkImageCreateInfo ici = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ici.imageType = VK_IMAGE_TYPE_2D;
    ici.format = VK_FORMAT_R8G8B8A8_UNORM;
    ici.extent.width = w;
    ici.extent.height = h;
    ici.extent.depth = 1;
    ici.mipLevels = 1;
    ici.arrayLayers = 1;
    ici.samples = VK_SAMPLE_COUNT_1_BIT;
    ici.tiling = VK_IMAGE_TILING_OPTIMAL;
    ici.usage = usage;
    ici.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (!vk_ok(vkCreateImage(c->device, &ici, NULL, image), what)) {
        return 0;
    }
    VkMemoryRequirements req;
    vkGetImageMemoryRequirements(c->device, *image, &req);
    int type = find_memory(c, req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (type < 0) {
        type = find_memory(c, req.memoryTypeBits, 0);
    }
    VkMemoryAllocateInfo mai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    mai.allocationSize = req.size;
    mai.memoryTypeIndex = (uint32_t)type;
    if (!vk_ok(vkAllocateMemory(c->device, &mai, NULL, memory), what) ||
        !vk_ok(vkBindImageMemory(c->device, *image, *memory, 0), what)) {
        return 0;
    }
    VkImageViewCreateInfo vci = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vci.image = *image;
    vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vci.format = VK_FORMAT_R8G8B8A8_UNORM;
    vci.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    vci.subresourceRange.levelCount = 1;
    vci.subresourceRange.layerCount = 1;
    return vk_ok(vkCreateImageView(c->device, &vci, NULL, view), what);
}

static VkPipeline make_pipeline(struct Ctx* c, VkPipelineCache cache, VkShaderModule vs, VkShaderModule fs,
                                VkPipelineLayout layout, VkRenderPass pass) {
    // kBlue through a specialization constant: VkSpecializationInfo holds
    // size_t fields, 4 bytes in the guest and 8 in the driver.
    const float blue = 0.5f;
    VkSpecializationMapEntry entry = {0, 0, sizeof blue};
    VkSpecializationInfo special = {1, &entry, sizeof blue, &blue};
    VkPipelineShaderStageCreateInfo stages[2] = {{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO},
                                                 {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO}};
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = vs;
    stages[0].pName = "main";
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = fs;
    stages[1].pName = "main";
    stages[1].pSpecializationInfo = &special;
    VkVertexInputBindingDescription binding = {0, 16, VK_VERTEX_INPUT_RATE_VERTEX};
    VkVertexInputAttributeDescription attributes[2] = {{0, 0, VK_FORMAT_R32G32_SFLOAT, 0},
                                                       {1, 0, VK_FORMAT_R32G32_SFLOAT, 8}};
    VkPipelineVertexInputStateCreateInfo input = {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    input.vertexBindingDescriptionCount = 1;
    input.pVertexBindingDescriptions = &binding;
    input.vertexAttributeDescriptionCount = 2;
    input.pVertexAttributeDescriptions = attributes;
    VkPipelineInputAssemblyStateCreateInfo assembly = {
        VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo viewport = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    viewport.viewportCount = 1;
    viewport.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo raster = {
        VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    raster.polygonMode = VK_POLYGON_MODE_FILL;
    raster.cullMode = VK_CULL_MODE_NONE;
    raster.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    raster.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo multisample = {
        VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineColorBlendAttachmentState blend_attachment = {0};
    blend_attachment.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                                      VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    VkPipelineColorBlendStateCreateInfo blend = {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    blend.attachmentCount = 1;
    blend.pAttachments = &blend_attachment;
    const VkDynamicState dynamic_states[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dynamic = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dynamic.dynamicStateCount = 2;
    dynamic.pDynamicStates = dynamic_states;
    VkGraphicsPipelineCreateInfo info = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    info.stageCount = 2;
    info.pStages = stages;
    info.pVertexInputState = &input;
    info.pInputAssemblyState = &assembly;
    info.pViewportState = &viewport;
    info.pRasterizationState = &raster;
    info.pMultisampleState = &multisample;
    info.pColorBlendState = &blend;
    info.pDynamicState = &dynamic;
    info.layout = layout;
    info.renderPass = pass;
    VkPipeline pipeline = VK_NULL_HANDLE;
    if (!vk_ok(vkCreateGraphicsPipelines(c->device, cache, 1, &info, NULL, &pipeline),
               "vkCreateGraphicsPipelines")) {
        return VK_NULL_HANDLE;
    }
    return pipeline;
}

// A textured, indexed draw into a 64x64 target, read back and checked pixel by
// pixel. The 4x4 checker texture (T0 magenta-ish, T1 green) is uploaded with
// vkCmdCopyBufferToImage and sampled NEAREST, so pixel (x, y) shows texel
// ((x / 16 + y / 16) & 1). The left half uses descriptor set A (tint 1,1,1,1,
// written by vkUpdateDescriptorSets), the right half set B (tint 0,1,1,1,
// written by an update template); the specialization constant halves blue
// and the push constant sets alpha to 0.6 (153).
static void run_draw(struct Ctx* c) {
    enum { W = 64, H = 64, T = 4 };
    static const uint8_t kTexel[2][4] = {{255, 0, 200, 255}, {0, 255, 100, 255}};
    static const uint8_t kWant[2][2][4] = {
        {{255, 0, 100, 153}, {0, 255, 50, 153}},  // left: tint (1,1,1,1)
        {{0, 0, 100, 153}, {0, 255, 50, 153}},    // right: tint (0,1,1,1)
    };
    VkImage target = VK_NULL_HANDLE, texture = VK_NULL_HANDLE;
    VkDeviceMemory target_memory = VK_NULL_HANDLE, texture_memory = VK_NULL_HANDLE;
    VkImageView target_view = VK_NULL_HANDLE, texture_view = VK_NULL_HANDLE;
    VkSampler sampler = VK_NULL_HANDLE;
    VkRenderPass pass = VK_NULL_HANDLE;
    VkFramebuffer framebuffer = VK_NULL_HANDLE;
    VkShaderModule vs = VK_NULL_HANDLE, fs = VK_NULL_HANDLE;
    VkDescriptorSetLayout set_layout = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    VkDescriptorPool descriptor_pool = VK_NULL_HANDLE;
    VkDescriptorUpdateTemplate update_template = VK_NULL_HANDLE;
    VkPipelineCache cache = VK_NULL_HANDLE, warm_cache = VK_NULL_HANDLE;
    VkPipeline pipeline = VK_NULL_HANDLE;
    struct Buffer staging = {0}, geometry = {0}, tint_a = {0}, tint_b = {0}, readback = {0};
    void* cache_data = NULL;

    if (!make_image(c, W, H, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                    &target, &target_memory, &target_view, "draw target") ||
        !make_image(c, T, T, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, &texture,
                    &texture_memory, &texture_view, "texture") ||
        !make_buffer(c, T * T * 4, 0, 0, &staging, "texture staging") ||
        !make_buffer(c, 4 * 16 + 6 * 2, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT,
                     0, &geometry, "geometry") ||
        !make_buffer(c, 16, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, 0, &tint_a, "tint A") ||
        !make_buffer(c, 16, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, 0, &tint_b, "tint B") ||
        !make_buffer(c, W * H * 4, 0, 0, &readback, "draw readback")) {
        goto out;
    }
    for (int ty = 0; ty < T; ++ty) {
        for (int tx = 0; tx < T; ++tx) {
            memcpy(staging.mapped + (ty * T + tx) * 4, kTexel[(tx + ty) & 1], 4);
        }
    }
    // Full-screen quad: Vulkan clip space has y down, so (-1,-1) is the top left.
    const float vertices[4][4] = {{-1, -1, 0, 0}, {1, -1, 1, 0}, {1, 1, 1, 1}, {-1, 1, 0, 1}};
    const uint16_t indices[6] = {0, 1, 2, 2, 3, 0};
    memcpy(geometry.mapped, vertices, sizeof vertices);
    memcpy(geometry.mapped + sizeof vertices, indices, sizeof indices);
    const float white[4] = {1, 1, 1, 1}, cyan[4] = {0, 1, 1, 1};
    memcpy(tint_a.mapped, white, sizeof white);
    memcpy(tint_b.mapped, cyan, sizeof cyan);
    memset(readback.mapped, 0, W * H * 4);
    sync_range(c, &staging, 1);
    sync_range(c, &geometry, 1);
    sync_range(c, &tint_a, 1);
    sync_range(c, &tint_b, 1);
    sync_range(c, &readback, 1);

    VkSamplerCreateInfo sci = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    sci.magFilter = VK_FILTER_NEAREST;
    sci.minFilter = VK_FILTER_NEAREST;
    sci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    sci.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sci.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    if (!vk_ok(vkCreateSampler(c->device, &sci, NULL, &sampler), "vkCreateSampler")) {
        goto out;
    }

    VkAttachmentDescription attachment = {0};
    attachment.format = VK_FORMAT_R8G8B8A8_UNORM;
    attachment.samples = VK_SAMPLE_COUNT_1_BIT;
    attachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    attachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    attachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    attachment.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    attachment.finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    VkAttachmentReference color_ref = {0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkSubpassDescription subpass = {0};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 1;
    subpass.pColorAttachments = &color_ref;
    VkSubpassDependency after = {0};
    after.srcSubpass = 0;
    after.dstSubpass = VK_SUBPASS_EXTERNAL;
    after.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    after.dstStageMask = VK_PIPELINE_STAGE_TRANSFER_BIT;
    after.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    after.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    VkRenderPassCreateInfo rpi = {VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    rpi.attachmentCount = 1;
    rpi.pAttachments = &attachment;
    rpi.subpassCount = 1;
    rpi.pSubpasses = &subpass;
    rpi.dependencyCount = 1;
    rpi.pDependencies = &after;
    if (!vk_ok(vkCreateRenderPass(c->device, &rpi, NULL, &pass), "vkCreateRenderPass")) {
        goto out;
    }
    VkFramebufferCreateInfo fci = {VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    fci.renderPass = pass;
    fci.attachmentCount = 1;
    fci.pAttachments = &target_view;
    fci.width = W;
    fci.height = H;
    fci.layers = 1;
    if (!vk_ok(vkCreateFramebuffer(c->device, &fci, NULL, &framebuffer), "vkCreateFramebuffer")) {
        goto out;
    }

    VkShaderModuleCreateInfo smi = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    smi.codeSize = sizeof kDrawVert;
    smi.pCode = kDrawVert;
    if (!vk_ok(vkCreateShaderModule(c->device, &smi, NULL, &vs), "vkCreateShaderModule (vertex)")) {
        goto out;
    }
    smi.codeSize = sizeof kDrawFrag;
    smi.pCode = kDrawFrag;
    if (!vk_ok(vkCreateShaderModule(c->device, &smi, NULL, &fs), "vkCreateShaderModule (fragment)")) {
        goto out;
    }

    VkDescriptorSetLayoutBinding bindings[2] = {
        {0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL},
        {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL},
    };
    VkDescriptorSetLayoutCreateInfo dli = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    dli.bindingCount = 2;
    dli.pBindings = bindings;
    if (!vk_ok(vkCreateDescriptorSetLayout(c->device, &dli, NULL, &set_layout),
               "vkCreateDescriptorSetLayout")) {
        goto out;
    }
    VkPushConstantRange push = {VK_SHADER_STAGE_FRAGMENT_BIT, 0, 4};
    VkPipelineLayoutCreateInfo pli = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pli.setLayoutCount = 1;
    pli.pSetLayouts = &set_layout;
    pli.pushConstantRangeCount = 1;
    pli.pPushConstantRanges = &push;
    if (!vk_ok(vkCreatePipelineLayout(c->device, &pli, NULL, &layout), "vkCreatePipelineLayout")) {
        goto out;
    }
    VkDescriptorPoolSize sizes[2] = {{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 2},
                                     {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 2}};
    VkDescriptorPoolCreateInfo dpi = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    dpi.maxSets = 2;
    dpi.poolSizeCount = 2;
    dpi.pPoolSizes = sizes;
    if (!vk_ok(vkCreateDescriptorPool(c->device, &dpi, NULL, &descriptor_pool), "vkCreateDescriptorPool")) {
        goto out;
    }
    VkDescriptorSet sets[2] = {VK_NULL_HANDLE, VK_NULL_HANDLE};
    const VkDescriptorSetLayout set_layouts[2] = {set_layout, set_layout};
    VkDescriptorSetAllocateInfo dai = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    dai.descriptorPool = descriptor_pool;
    dai.descriptorSetCount = 2;
    dai.pSetLayouts = set_layouts;
    if (!vk_ok(vkAllocateDescriptorSets(c->device, &dai, sets), "vkAllocateDescriptorSets")) {
        goto out;
    }
    VkDescriptorImageInfo image_info = {sampler, texture_view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkDescriptorBufferInfo buffer_a = {tint_a.buffer, 0, 16};
    VkWriteDescriptorSet writes[2] = {{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET},
                                      {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET}};
    writes[0].dstSet = sets[0];
    writes[0].dstBinding = 0;
    writes[0].descriptorCount = 1;
    writes[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    writes[0].pBufferInfo = &buffer_a;
    writes[1].dstSet = sets[0];
    writes[1].dstBinding = 1;
    writes[1].descriptorCount = 1;
    writes[1].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    writes[1].pImageInfo = &image_info;
    vkUpdateDescriptorSets(c->device, 2, writes, 0, NULL);
    // Set B through an update template: the driver reads the guest's own
    // struct, so its layout (offsets, 64-bit handles) must match.
    struct {
        VkDescriptorBufferInfo tint;
        VkDescriptorImageInfo image;
    } template_data = {{tint_b.buffer, 0, 16}, image_info};
    if (c->api >= VK_API_VERSION_1_1 && vkCreateDescriptorUpdateTemplate != NULL) {
        VkDescriptorUpdateTemplateEntry entries[2] = {
            {0, 0, 1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, offsetof(__typeof__(template_data), tint),
             sizeof(VkDescriptorBufferInfo)},
            {1, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, offsetof(__typeof__(template_data), image),
             sizeof(VkDescriptorImageInfo)},
        };
        VkDescriptorUpdateTemplateCreateInfo tci = {VK_STRUCTURE_TYPE_DESCRIPTOR_UPDATE_TEMPLATE_CREATE_INFO};
        tci.descriptorUpdateEntryCount = 2;
        tci.pDescriptorUpdateEntries = entries;
        tci.templateType = VK_DESCRIPTOR_UPDATE_TEMPLATE_TYPE_DESCRIPTOR_SET;
        tci.descriptorSetLayout = set_layout;
        if (!vk_ok(vkCreateDescriptorUpdateTemplate(c->device, &tci, NULL, &update_template),
                   "vkCreateDescriptorUpdateTemplate")) {
            goto out;
        }
        vkUpdateDescriptorSetWithTemplate(c->device, sets[1], update_template, &template_data);
    } else {
        say("VK no Vulkan 1.1: set B written with vkUpdateDescriptorSets instead of a template");
        VkDescriptorBufferInfo buffer_b = template_data.tint;
        writes[0].dstSet = sets[1];
        writes[0].pBufferInfo = &buffer_b;
        writes[1].dstSet = sets[1];
        vkUpdateDescriptorSets(c->device, 2, writes, 0, NULL);
    }

    // Pipeline cache round trip: build once into an empty cache, read its
    // data back, seed a second cache with it and build the pipeline used.
    VkPipelineCacheCreateInfo cci = {VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
    if (!vk_ok(vkCreatePipelineCache(c->device, &cci, NULL, &cache), "vkCreatePipelineCache")) {
        goto out;
    }
    pipeline = make_pipeline(c, cache, vs, fs, layout, pass);
    if (pipeline == VK_NULL_HANDLE) {
        goto out;
    }
    vkDestroyPipeline(c->device, pipeline, NULL);
    pipeline = VK_NULL_HANDLE;
    size_t cache_size = 0;
    if (!vk_ok(vkGetPipelineCacheData(c->device, cache, &cache_size, NULL), "vkGetPipelineCacheData size")) {
        goto out;
    }
    cache_data = malloc(cache_size ? cache_size : 1);
    size_t got = cache_size;
    if (!vk_ok(vkGetPipelineCacheData(c->device, cache, &got, cache_data), "vkGetPipelineCacheData")) {
        goto out;
    }
    uint32_t header[2] = {0, 0};
    if (got >= sizeof header) {
        memcpy(header, cache_data, sizeof header);
    }
    say("VK pipeline cache: %zu bytes, header length %u version %u", got, header[0], header[1]);
    check(got == cache_size && got >= 32 && header[0] >= 32 &&
              header[1] == VK_PIPELINE_CACHE_HEADER_VERSION_ONE,
          "pipeline cache data round trip");
    cci.initialDataSize = got;
    cci.pInitialData = cache_data;
    if (!vk_ok(vkCreatePipelineCache(c->device, &cci, NULL, &warm_cache), "vkCreatePipelineCache (seeded)")) {
        goto out;
    }
    pipeline = make_pipeline(c, warm_cache, vs, fs, layout, pass);
    if (pipeline == VK_NULL_HANDLE) {
        goto out;
    }

    begin(c);
    image_barrier(c->cmd, texture, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0,
                  VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                  VK_PIPELINE_STAGE_TRANSFER_BIT);
    VkBufferImageCopy upload = {0};
    upload.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    upload.imageSubresource.layerCount = 1;
    upload.imageExtent.width = T;
    upload.imageExtent.height = T;
    upload.imageExtent.depth = 1;
    vkCmdCopyBufferToImage(c->cmd, staging.buffer, texture, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &upload);
    image_barrier(c->cmd, texture, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                  VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT,
                  VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                  VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
    VkClearValue clear = {{{0, 0, 0, 0}}};
    VkRenderPassBeginInfo rbi = {VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    rbi.renderPass = pass;
    rbi.framebuffer = framebuffer;
    rbi.renderArea.extent.width = W;
    rbi.renderArea.extent.height = H;
    rbi.clearValueCount = 1;
    rbi.pClearValues = &clear;
    vkCmdBeginRenderPass(c->cmd, &rbi, VK_SUBPASS_CONTENTS_INLINE);
    vkCmdBindPipeline(c->cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    const VkDeviceSize vertex_offset = 0;
    vkCmdBindVertexBuffers(c->cmd, 0, 1, &geometry.buffer, &vertex_offset);
    vkCmdBindIndexBuffer(c->cmd, geometry.buffer, sizeof vertices, VK_INDEX_TYPE_UINT16);
    const float alpha = 0.6f;
    vkCmdPushConstants(c->cmd, layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof alpha, &alpha);
    VkViewport view = {0, 0, W, H, 0, 1};
    vkCmdSetViewport(c->cmd, 0, 1, &view);
    for (int half = 0; half < 2; ++half) {
        VkRect2D scissor = {{half * (W / 2), 0}, {W / 2, H}};
        vkCmdSetScissor(c->cmd, 0, 1, &scissor);
        vkCmdBindDescriptorSets(c->cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 1, &sets[half], 0, NULL);
        vkCmdDrawIndexed(c->cmd, 6, 1, 0, 0, 0);
    }
    vkCmdEndRenderPass(c->cmd);
    VkBufferImageCopy region = {0};
    region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    region.imageSubresource.layerCount = 1;
    region.imageExtent.width = W;
    region.imageExtent.height = H;
    region.imageExtent.depth = 1;
    vkCmdCopyImageToBuffer(c->cmd, target, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback.buffer, 1, &region);
    host_read_barrier(c->cmd);
    if (!submit_and_wait(c, "draw submit")) {
        goto out;
    }
    sync_range(c, &readback, 0);
    int bad = -1;
    for (int y = 0; y < H && bad < 0; ++y) {
        for (int x = 0; x < W; ++x) {
            const uint8_t* want = kWant[x >= W / 2][((x / 16) + (y / 16)) & 1];
            const uint8_t* p = readback.mapped + (y * W + x) * 4;
            int ok = 1;
            for (int k = 0; k < 4; ++k) {
                ok &= abs((int)p[k] - (int)want[k]) <= 1;
            }
            if (!ok) {
                say("VK draw pixel (%d,%d) = (%u,%u,%u,%u), want (%u,%u,%u,%u)", x, y, p[0], p[1], p[2], p[3],
                    want[0], want[1], want[2], want[3]);
                bad = y * W + x;
                break;
            }
        }
    }
    check(bad < 0, "textured draw (descriptors, template, spec + push constants)");

out:
    if (c->device != VK_NULL_HANDLE) {
        vkDeviceWaitIdle(c->device);
    }
    free(cache_data);
    if (pipeline != VK_NULL_HANDLE) vkDestroyPipeline(c->device, pipeline, NULL);
    if (warm_cache != VK_NULL_HANDLE) vkDestroyPipelineCache(c->device, warm_cache, NULL);
    if (cache != VK_NULL_HANDLE) vkDestroyPipelineCache(c->device, cache, NULL);
    if (update_template != VK_NULL_HANDLE) vkDestroyDescriptorUpdateTemplate(c->device, update_template, NULL);
    if (descriptor_pool != VK_NULL_HANDLE) vkDestroyDescriptorPool(c->device, descriptor_pool, NULL);
    if (layout != VK_NULL_HANDLE) vkDestroyPipelineLayout(c->device, layout, NULL);
    if (set_layout != VK_NULL_HANDLE) vkDestroyDescriptorSetLayout(c->device, set_layout, NULL);
    if (fs != VK_NULL_HANDLE) vkDestroyShaderModule(c->device, fs, NULL);
    if (vs != VK_NULL_HANDLE) vkDestroyShaderModule(c->device, vs, NULL);
    if (framebuffer != VK_NULL_HANDLE) vkDestroyFramebuffer(c->device, framebuffer, NULL);
    if (pass != VK_NULL_HANDLE) vkDestroyRenderPass(c->device, pass, NULL);
    if (sampler != VK_NULL_HANDLE) vkDestroySampler(c->device, sampler, NULL);
    if (texture_view != VK_NULL_HANDLE) vkDestroyImageView(c->device, texture_view, NULL);
    if (target_view != VK_NULL_HANDLE) vkDestroyImageView(c->device, target_view, NULL);
    if (texture != VK_NULL_HANDLE) vkDestroyImage(c->device, texture, NULL);
    if (target != VK_NULL_HANDLE) vkDestroyImage(c->device, target, NULL);
    if (texture_memory != VK_NULL_HANDLE) vkFreeMemory(c->device, texture_memory, NULL);
    if (target_memory != VK_NULL_HANDLE) vkFreeMemory(c->device, target_memory, NULL);
    drop_buffer(c, &staging);
    drop_buffer(c, &geometry);
    drop_buffer(c, &tint_a);
    drop_buffer(c, &tint_b);
    drop_buffer(c, &readback);
}

// What mapped memory costs, timed. A 16 MiB coherent buffer stays mapped (as
// PPSSPP's push pools and VMA do); each round the guest writes a 256 KiB
// slice, the GPU copies the slice to a second buffer, and the guest checks the
// copy. Untracked shadow maps compare all 16 MiB at each submit and wait, and
// read all of it back from the driver after each wait; tracked shadows copy
// only the slice's pages each way; placed, host and fd maps add nothing.
// dedicated: VkMemoryDedicatedAllocateInfo, the only allocations the fd tier
// exports.
static void run_bench(struct Ctx* c, int dedicated) {
    enum { kSize = 16 << 20, kSlice = 256 << 10, kRounds = 64 };
    const char* kind = dedicated ? "dedicated" : "pooled";
    char what[96];
    struct Buffer source = {0}, copy = {0};
    snprintf(what, sizeof what, "bench source (%s)", kind);
    if (!make_buffer(c, kSize, 0, dedicated, &source, what)) {
        goto out;
    }
    snprintf(what, sizeof what, "bench copy (%s)", kind);
    if (!make_buffer(c, kSlice, 0, dedicated, &copy, what)) {
        goto out;
    }
    int bad = -1;
    const double start = now_seconds();
    int round = 0;
    for (; round < kRounds && bad < 0; ++round) {
        const uint32_t offset = (uint32_t)((round * (uint64_t)kSlice) % kSize);
        uint32_t* words = (uint32_t*)(source.mapped + offset);
        for (uint32_t i = 0; i < kSlice / 4; ++i) {
            words[i] = (uint32_t)round * 0x9e3779b9u ^ i;
        }
        sync_range(c, &source, 1);
        begin(c);
        VkBufferCopy region = {offset, 0, kSlice};
        vkCmdCopyBuffer(c->cmd, source.buffer, copy.buffer, 1, &region);
        host_read_barrier(c->cmd);
        if (!submit_and_wait(c, "bench submit")) {
            goto out;
        }
        sync_range(c, &copy, 0);
        if (memcmp(copy.mapped, source.mapped + offset, kSlice) != 0) {
            bad = round;
        }
    }
    const double ms = (now_seconds() - start) * 1000.0 / round;
    say("VK bench %s: %.2f ms per round (%d rounds: write 256 KiB of a mapped 16 MiB buffer, GPU copy, "
        "check)",
        kind, ms, round);
    snprintf(what, sizeof what, "bench %s copies match", kind);
    check(bad < 0, what);
out:
    drop_buffer(c, &source);
    drop_buffer(c, &copy);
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

// --- guest allocation callbacks -------------------------------------------------
// The driver's host memory for objects made with an allocator comes from that
// allocator, and everything it took is given back by the matching destroys.
// Every block is recorded, so a free or reallocation of a pointer this
// allocator never returned (a host pointer, or a window address converted
// wrongly) counts as a stray.
#define TRACKED 4096
#define LOAD_INSTANCE_FROM(name) name = (PFN_##name)vkGetInstanceProcAddr(instance, #name);
#define LOAD_DEVICE_FROM(name) name = (PFN_##name)vkGetDeviceProcAddr(device, #name);
struct Tracker {
    pthread_mutex_t lock;
    void* blocks[TRACKED];
    size_t sizes[TRACKED];
    int allocations, frees, reallocations, live, strays, misaligned, full;
};

static int tracked_slot(struct Tracker* t, const void* p) {
    for (int i = 0; i < TRACKED; ++i) {
        if (t->blocks[i] == p) {
            return i;
        }
    }
    return -1;
}

static void* tracked_new(struct Tracker* t, size_t size, size_t alignment) {
    void* p = NULL;
    if (posix_memalign(&p, alignment < sizeof(void*) ? sizeof(void*) : alignment,
                       size ? size : 1) != 0) {
        return NULL;
    }
    if (alignment != 0 && ((uintptr_t)p & (alignment - 1)) != 0) {
        t->misaligned++;
    }
    const int slot = tracked_slot(t, NULL);
    if (slot < 0) {
        t->full++;
        return p;
    }
    t->blocks[slot] = p;
    t->sizes[slot] = size;
    t->live++;
    return p;
}

static void tracked_drop(struct Tracker* t, void* p) {
    const int slot = tracked_slot(t, p);
    if (slot < 0) {
        t->strays++;
        return;
    }
    t->blocks[slot] = NULL;
    t->live--;
    free(p);
}

static void* VKAPI_PTR tracked_allocation(void* user, size_t size, size_t alignment,
                                          VkSystemAllocationScope scope) {
    (void)scope;
    struct Tracker* t = user;
    pthread_mutex_lock(&t->lock);
    t->allocations++;
    void* p = tracked_new(t, size, alignment);
    pthread_mutex_unlock(&t->lock);
    return p;
}

static void* VKAPI_PTR tracked_reallocation(void* user, void* original, size_t size,
                                            size_t alignment, VkSystemAllocationScope scope) {
    (void)scope;
    struct Tracker* t = user;
    pthread_mutex_lock(&t->lock);
    t->reallocations++;
    void* p = NULL;
    if (original == NULL) {
        p = tracked_new(t, size, alignment);
    } else if (size == 0) {
        tracked_drop(t, original);
    } else {
        const int slot = tracked_slot(t, original);
        if (slot < 0) {
            t->strays++;
        } else if ((p = tracked_new(t, size, alignment)) != NULL) {
            memcpy(p, original, t->sizes[slot] < size ? t->sizes[slot] : size);
            tracked_drop(t, original);
        }
    }
    pthread_mutex_unlock(&t->lock);
    return p;
}

static void VKAPI_PTR tracked_free(void* user, void* memory) {
    struct Tracker* t = user;
    if (memory == NULL) {
        return;
    }
    pthread_mutex_lock(&t->lock);
    t->frees++;
    tracked_drop(t, memory);
    pthread_mutex_unlock(&t->lock);
}

static void run_allocator(void) {
    static struct Tracker t;
    memset(&t, 0, sizeof t);
    pthread_mutex_init(&t.lock, NULL);
    const VkAllocationCallbacks callbacks = {&t, tracked_allocation, tracked_reallocation,
                                             tracked_free, NULL, NULL};

    VkApplicationInfo app = {VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.pApplicationName = "tb32-vkclear allocator";
    app.apiVersion = VK_API_VERSION_1_0;
    VkInstanceCreateInfo ici = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ici.pApplicationInfo = &app;
    VkInstance instance = VK_NULL_HANDLE;
    if (!vk_ok(vkCreateInstance(&ici, &callbacks, &instance), "allocator vkCreateInstance")) {
        return;
    }
    VK_INSTANCE(LOAD_INSTANCE_FROM)
    VkPhysicalDevice physical = VK_NULL_HANDLE;
    uint32_t devices = 1;
    vkEnumeratePhysicalDevices(instance, &devices, &physical);
    uint32_t families = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &families, NULL);
    VkQueueFamilyProperties family_list[16];
    families = families > 16 ? 16 : families;
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &families, family_list);
    uint32_t family = 0;
    for (uint32_t i = 0; i < families; ++i) {
        if (family_list[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) {
            family = i;
            break;
        }
    }
    VkPhysicalDeviceMemoryProperties memory_types;
    vkGetPhysicalDeviceMemoryProperties(physical, &memory_types);

    const float priority = 1.0f;
    VkDeviceQueueCreateInfo queue = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    queue.queueFamilyIndex = family;
    queue.queueCount = 1;
    queue.pQueuePriorities = &priority;
    VkDeviceCreateInfo dci = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    dci.queueCreateInfoCount = 1;
    dci.pQueueCreateInfos = &queue;
    VkDevice device = VK_NULL_HANDLE;
    if (vk_ok(vkCreateDevice(physical, &dci, &callbacks, &device), "allocator vkCreateDevice")) {
        VK_DEVICE(LOAD_DEVICE_FROM)
        VkCommandPoolCreateInfo pci = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        pci.queueFamilyIndex = family;
        VkCommandPool pool = VK_NULL_HANDLE;
        if (vk_ok(vkCreateCommandPool(device, &pci, &callbacks, &pool), "allocator command pool")) {
            VkCommandBufferAllocateInfo cai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
            cai.commandPool = pool;
            cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
            cai.commandBufferCount = 1;
            VkCommandBuffer cmd = VK_NULL_HANDLE;
            if (vk_ok(vkAllocateCommandBuffers(device, &cai, &cmd), "allocator command buffer")) {
                VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
                vkBeginCommandBuffer(cmd, &bi);
                vkEndCommandBuffer(cmd);
            }
            vkDestroyCommandPool(device, pool, &callbacks);
        }
        VkSamplerCreateInfo sci = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        VkSampler sampler = VK_NULL_HANDLE;
        if (vk_ok(vkCreateSampler(device, &sci, &callbacks, &sampler), "allocator sampler")) {
            vkDestroySampler(device, sampler, &callbacks);
        }
        VkFenceCreateInfo fci = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        VkFence fence = VK_NULL_HANDLE;
        if (vk_ok(vkCreateFence(device, &fci, &callbacks, &fence), "allocator fence")) {
            vkDestroyFence(device, fence, &callbacks);
        }
        VkMemoryAllocateInfo mai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        mai.allocationSize = 65536;
        mai.memoryTypeIndex = 0;
        for (uint32_t i = 0; i < memory_types.memoryTypeCount; ++i) {
            if (memory_types.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) {
                mai.memoryTypeIndex = i;
                break;
            }
        }
        VkDeviceMemory memory = VK_NULL_HANDLE;
        if (vk_ok(vkAllocateMemory(device, &mai, &callbacks, &memory), "allocator memory")) {
            vkFreeMemory(device, memory, &callbacks);
        }
        vkDestroyDevice(device, &callbacks);
    }
    vkDestroyInstance(instance, &callbacks);
    say("VK allocator: %d allocations, %d reallocations, %d frees, %d live, %d strays, "
        "%d misaligned, %d untracked",
        t.allocations, t.reallocations, t.frees, t.live, t.strays, t.misaligned, t.full);
    check(t.allocations > 0, "allocator used by the driver");
    check(t.live == 0 && t.full == 0, "allocator blocks all returned");
    check(t.strays == 0, "allocator frees only its own blocks");
}

// --- AHardwareBuffer through Vulkan ---------------------------------------------
// VK_ANDROID_external_memory_android_hardware_buffer: a buffer from
// AHardwareBuffer_allocate is queried, imported as an image's memory, cleared
// by the GPU and read back through AHardwareBuffer_lock; exporting the memory
// must give the same buffer back.
typedef int (*AhbAllocate)(const AHardwareBuffer_Desc*, AHardwareBuffer**);
typedef void (*AhbRelease)(AHardwareBuffer*);
typedef void (*AhbDescribe)(const AHardwareBuffer*, AHardwareBuffer_Desc*);
typedef int (*AhbLock)(AHardwareBuffer*, uint64_t, int32_t, const ARect*, void**);
typedef int (*AhbUnlock)(AHardwareBuffer*, int32_t*);

static void run_ahb(struct Ctx* c) {
    if (!check(c->ahb_ext, "device offers VK_ANDROID_external_memory_android_hardware_buffer")) {
        return;
    }
    void* android = dlopen("libandroid.so", RTLD_NOW | RTLD_LOCAL);
    const AhbAllocate allocate = android ? (AhbAllocate)dlsym(android, "AHardwareBuffer_allocate") : NULL;
    const AhbRelease release = android ? (AhbRelease)dlsym(android, "AHardwareBuffer_release") : NULL;
    const AhbDescribe describe = android ? (AhbDescribe)dlsym(android, "AHardwareBuffer_describe") : NULL;
    const AhbLock lock = android ? (AhbLock)dlsym(android, "AHardwareBuffer_lock") : NULL;
    const AhbUnlock unlock = android ? (AhbUnlock)dlsym(android, "AHardwareBuffer_unlock") : NULL;
    PFN_vkGetAndroidHardwareBufferPropertiesANDROID get_properties =
        (PFN_vkGetAndroidHardwareBufferPropertiesANDROID)vkGetDeviceProcAddr(
            c->device, "vkGetAndroidHardwareBufferPropertiesANDROID");
    PFN_vkGetMemoryAndroidHardwareBufferANDROID get_buffer =
        (PFN_vkGetMemoryAndroidHardwareBufferANDROID)vkGetDeviceProcAddr(
            c->device, "vkGetMemoryAndroidHardwareBufferANDROID");
    if (!check(allocate && release && describe && lock && unlock && get_properties && get_buffer,
               "ahb entry points")) {
        return;
    }

    const uint32_t size = 64;
    AHardwareBuffer_Desc desc = {0};
    desc.width = size;
    desc.height = size;
    desc.layers = 1;
    desc.format = AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM;
    desc.usage = AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE | AHARDWAREBUFFER_USAGE_GPU_COLOR_OUTPUT |
                 AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN;
    AHardwareBuffer* buffer = NULL;
    if (!check(allocate(&desc, &buffer) == 0 && buffer != NULL, "ahb allocate")) {
        return;
    }

    VkAndroidHardwareBufferFormatPropertiesANDROID format = {
        VK_STRUCTURE_TYPE_ANDROID_HARDWARE_BUFFER_FORMAT_PROPERTIES_ANDROID};
    VkAndroidHardwareBufferPropertiesANDROID properties = {
        VK_STRUCTURE_TYPE_ANDROID_HARDWARE_BUFFER_PROPERTIES_ANDROID, &format};
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    if (!vk_ok(get_properties(c->device, buffer, &properties), "vkGetAndroidHardwareBufferPropertiesANDROID")) {
        goto out;
    }
    say("VK ahb allocationSize %llu memoryTypeBits 0x%x format %d", (unsigned long long)properties.allocationSize,
        properties.memoryTypeBits, (int)format.format);
    if (!check(properties.allocationSize > 0 && properties.memoryTypeBits != 0 &&
                   format.format == VK_FORMAT_R8G8B8A8_UNORM,
               "ahb properties")) {
        goto out;
    }

    VkExternalMemoryImageCreateInfo external = {VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO};
    external.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_ANDROID_HARDWARE_BUFFER_BIT_ANDROID;
    VkImageCreateInfo ici = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, &external};
    ici.imageType = VK_IMAGE_TYPE_2D;
    ici.format = VK_FORMAT_R8G8B8A8_UNORM;
    ici.extent.width = size;
    ici.extent.height = size;
    ici.extent.depth = 1;
    ici.mipLevels = 1;
    ici.arrayLayers = 1;
    ici.samples = VK_SAMPLE_COUNT_1_BIT;
    ici.tiling = VK_IMAGE_TILING_OPTIMAL;
    ici.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (!vk_ok(vkCreateImage(c->device, &ici, NULL, &image), "ahb vkCreateImage")) {
        goto out;
    }
    VkMemoryDedicatedAllocateInfo dedicated = {VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO};
    dedicated.image = image;
    VkImportAndroidHardwareBufferInfoANDROID import = {
        VK_STRUCTURE_TYPE_IMPORT_ANDROID_HARDWARE_BUFFER_INFO_ANDROID, &dedicated};
    import.buffer = buffer;
    VkMemoryAllocateInfo mai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &import};
    mai.allocationSize = properties.allocationSize;
    mai.memoryTypeIndex = (uint32_t)__builtin_ctz(properties.memoryTypeBits);
    if (!vk_ok(vkAllocateMemory(c->device, &mai, NULL, &memory), "ahb import vkAllocateMemory") ||
        !vk_ok(vkBindImageMemory(c->device, image, memory, 0), "ahb vkBindImageMemory")) {
        goto out;
    }
    check(1, "ahb import");

    begin(c);
    image_barrier(c->cmd, image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0,
                  VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                  VK_PIPELINE_STAGE_TRANSFER_BIT);
    VkClearColorValue color = {{0.2f, 0.4f, 0.6f, 1.0f}};
    VkImageSubresourceRange range = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdClearColorImage(c->cmd, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &color, 1, &range);
    // Hand the image to the buffer's other users (the CPU lock below).
    VkImageMemoryBarrier release_barrier = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    release_barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    release_barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    release_barrier.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    release_barrier.srcQueueFamilyIndex = c->family;
    release_barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_FOREIGN_EXT;
    release_barrier.image = image;
    release_barrier.subresourceRange = range;
    vkCmdPipelineBarrier(c->cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0,
                         NULL, 0, NULL, 1, &release_barrier);
    if (!submit_and_wait(c, "ahb clear")) {
        goto out;
    }
    AHardwareBuffer_Desc seen;
    describe(buffer, &seen);
    void* pixels = NULL;
    if (check(lock(buffer, AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN, -1, NULL, &pixels) == 0 && pixels != NULL,
              "ahb lock after GPU clear")) {
        const uint8_t want[4] = {51, 102, 153, 255};
        int bad = 0;
        for (uint32_t y = 0; y < size; y += size - 1) {
            for (uint32_t x = 0; x < size; x += size - 1) {
                const uint8_t* p = (const uint8_t*)pixels + ((size_t)y * seen.stride + x) * 4;
                for (int k = 0; k < 4; ++k) {
                    bad |= abs((int)p[k] - (int)want[k]) > 1;
                }
            }
        }
        const uint8_t* p0 = (const uint8_t*)pixels;
        say("VK ahb pixel 0,0 = %u %u %u %u", p0[0], p0[1], p0[2], p0[3]);
        unlock(buffer, NULL);
        check(!bad, "ahb GPU clear seen by the CPU");
    }

    VkMemoryGetAndroidHardwareBufferInfoANDROID get = {
        VK_STRUCTURE_TYPE_MEMORY_GET_ANDROID_HARDWARE_BUFFER_INFO_ANDROID};
    get.memory = memory;
    AHardwareBuffer* exported = NULL;
    if (vk_ok(get_buffer(c->device, &get, &exported), "vkGetMemoryAndroidHardwareBufferANDROID")) {
        check(exported == buffer, "ahb export gives the imported buffer");
        if (exported != NULL) {
            release(exported);
        }
    }

    // A handle no AHardwareBuffer call gave out: the import must be refused
    // before it reaches the driver.
    VkImportAndroidHardwareBufferInfoANDROID bogus = {VK_STRUCTURE_TYPE_IMPORT_ANDROID_HARDWARE_BUFFER_INFO_ANDROID};
    bogus.buffer = (AHardwareBuffer*)(uintptr_t)0x7ff0;
    VkMemoryAllocateInfo bogus_mai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &bogus};
    bogus_mai.allocationSize = properties.allocationSize;
    bogus_mai.memoryTypeIndex = mai.memoryTypeIndex;
    VkDeviceMemory bogus_memory = VK_NULL_HANDLE;
    const VkResult bogus_result = vkAllocateMemory(c->device, &bogus_mai, NULL, &bogus_memory);
    if (bogus_result == VK_SUCCESS) {
        vkFreeMemory(c->device, bogus_memory, NULL);
    }
    say("VK ahb unknown handle import: VkResult %d", (int)bogus_result);
    check(bogus_result == VK_ERROR_INVALID_EXTERNAL_HANDLE, "ahb import of an unknown handle refused");

out:
    if (image != VK_NULL_HANDLE) {
        vkDestroyImage(c->device, image, NULL);
    }
    if (memory != VK_NULL_HANDLE) {
        vkFreeMemory(c->device, memory, NULL);
    }
    release(buffer);
}

static void run_all(ANativeWindow* window) {
    struct Ctx c;
    memset(&c, 0, sizeof c);
    g_fails = 0;
    say("VK tb32-vkclear start (%s)", window ? "windowed" : "headless");
    if (open_vulkan(&c, window != NULL)) {
        run_offscreen(&c);
        run_draw(&c);
        run_ahb(&c);
        run_bench(&c, 0);
        if (c.api >= VK_API_VERSION_1_1) {
            run_bench(&c, 1);
        }
        if (window != NULL) {
            run_window(&c, window);
        }
    }
    const int opened = c.device != VK_NULL_HANDLE;
    close_vulkan(&c);
    if (opened) {
        run_allocator();
    }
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
