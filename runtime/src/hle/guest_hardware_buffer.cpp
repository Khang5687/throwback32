// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// AHardwareBuffer for 32-bit guests. The buffer is the platform's own (gralloc
// memory the GPU, the camera and the codecs share); the guest holds a handle.
// One host buffer has one handle while the guest can see it, so a buffer the
// guest meets twice (allocated, then seen again through an AImage) is the
// same pointer both times, as on a device.
//
// CPU access goes through a shadow in the guest's mmap window: lock copies the
// locked rows in, and the last unlock writes them back when the lock asked for
// CPU writes, before the platform unlocks. Rows outside the lock's rect are
// neither read nor written, which is the rect's promise in the NDK docs. A
// locked buffer keeps its shadow, so a buffer locked every frame keeps one
// guest address.
//
// Descriptors (fences, the socket of send/recvHandle) are host descriptors in
// the guest, so they pass through unchanged.

#include "armbat/hardware_buffer.h"

#include <android/hardware_buffer.h>
#include <android/log.h>
#include <android/rect.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <unordered_map>
#include <vector>

#include "armbat/guest_arena.h"
#include "armbat/hle.h"
#include "armbat/log.h"

namespace armbat {
namespace {

static_assert(sizeof(AHardwareBuffer_Desc) == 40, "AHardwareBuffer_Desc is 40 bytes on arm32 too");
static_assert(sizeof(ARect) == 16, "ARect is four int32_t");

constexpr std::uint64_t kCpuReadMask = AHARDWAREBUFFER_USAGE_CPU_READ_MASK;
constexpr std::uint64_t kCpuWriteMask = AHARDWAREBUFFER_USAGE_CPU_WRITE_MASK;
constexpr int kInvalidOperation = -38;  // android::INVALID_OPERATION (-ENOSYS)
constexpr std::uint32_t kGuestPlaneSize = 12;   // data, pixelStride, rowStride
constexpr std::uint32_t kGuestPlanesSize = 52;  // planeCount + four planes
constexpr std::uint32_t kHandleStep = 0x10;
// The YUV formats of the platform's vndk/hardware_buffer.h the NDK header
// leaves out (AOSP frameworks/native, the same values as HAL_PIXEL_FORMAT_*).
constexpr std::uint32_t kFormatYv12 = 0x32315659;
constexpr std::uint32_t kFormatY8 = 0x20203859;
constexpr std::uint32_t kFormatY16 = 0x20363159;
constexpr std::uint32_t kFormatYCbCr422Sp = 0x10;
constexpr std::uint32_t kFormatYCrCb420Sp = 0x11;
constexpr std::uint32_t kFormatYCbCr422I = 0x14;

// A byte range of the locked span: its offset from the span's start, which is
// the same in host memory and in the shadow.
struct Segment {
    std::size_t offset = 0;
    std::size_t length = 0;
};

struct GuestPlane {
    std::uint32_t data = 0;
    std::uint32_t pixel_stride = 0;
    std::uint32_t row_stride = 0;
};

struct Buffer {
    AHardwareBuffer* host = nullptr;
    std::uint32_t refs = 0;  // guest references, each one a platform reference
    bool borrowed = false;   // the container's platform reference for an AImage
    int locks = 0;
    std::uint64_t lock_usage = 0;
    std::uint32_t shadow = 0;
    std::uint32_t shadow_size = 0;
    std::byte* host_start = nullptr;  // the span's start while locked
    std::vector<Segment> segments;
    std::uint32_t plane_count = 0;
    GuestPlane planes[4];
};

std::mutex g_mutex;
std::unordered_map<std::uint32_t, Buffer> g_buffers;
std::unordered_map<const AHardwareBuffer*, std::uint32_t> g_handles;
std::uint32_t g_next_handle = kHandleStep;

std::uint64_t Join64(std::uint32_t low, std::uint32_t high) {
    return (static_cast<std::uint64_t>(high) << 32) | low;
}

Buffer* Find(std::uint32_t handle) {
    const auto found = g_buffers.find(handle);
    return found != g_buffers.end() ? &found->second : nullptr;
}

// The handle for a host buffer, made when the guest first sees it.
std::uint32_t Track(AHardwareBuffer* host) {
    const auto known = g_handles.find(host);
    if (known != g_handles.end()) {
        return known->second;
    }
    const std::uint32_t handle = g_next_handle;
    g_next_handle += kHandleStep;
    if (g_next_handle == 0) {
        g_next_handle = kHandleStep;
    }
    Buffer& buffer = g_buffers[handle];
    buffer.host = host;
    g_handles[host] = handle;
    return handle;
}

// A buffer nobody in the guest holds goes, with its shadow.
void DropIfUnused(std::uint32_t handle) {
    Buffer* buffer = Find(handle);
    if (buffer == nullptr || buffer->refs != 0 || buffer->borrowed) {
        return;
    }
    if (buffer->shadow != 0) {
        ReleaseGuestAnonymous(buffer->shadow, buffer->shadow_size);
    }
    g_handles.erase(buffer->host);
    g_buffers.erase(handle);
}

bool IsYuv(std::uint32_t format) {
    switch (format) {
        case AHARDWAREBUFFER_FORMAT_Y8Cb8Cr8_420:
        case kFormatYv12:
        case kFormatY8:
        case kFormatY16:
        case kFormatYCbCr422Sp:
        case kFormatYCrCb420Sp:
        case kFormatYCbCr422I:
            return true;
        default:
            return false;
    }
}

// Bytes per pixel of the single-plane formats, for a platform whose mapper
// does not report it (lockAndGetInfo answers INVALID_OPERATION). 0: unknown.
std::uint32_t BytesPerPixel(std::uint32_t format) {
    switch (format) {
        case AHARDWAREBUFFER_FORMAT_BLOB:
        case AHARDWAREBUFFER_FORMAT_R8_UNORM:
        case AHARDWAREBUFFER_FORMAT_S8_UINT:
            return 1;
        case AHARDWAREBUFFER_FORMAT_R5G6B5_UNORM:
        case AHARDWAREBUFFER_FORMAT_D16_UNORM:
            return 2;
        case AHARDWAREBUFFER_FORMAT_R8G8B8_UNORM:
        case AHARDWAREBUFFER_FORMAT_D24_UNORM:
            return 3;
        case AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM:
        case AHARDWAREBUFFER_FORMAT_R8G8B8X8_UNORM:
        case AHARDWAREBUFFER_FORMAT_R10G10B10A2_UNORM:
        case AHARDWAREBUFFER_FORMAT_D24_UNORM_S8_UINT:
        case AHARDWAREBUFFER_FORMAT_D32_FLOAT:
            return 4;
        case AHARDWAREBUFFER_FORMAT_R16G16B16A16_FLOAT:
            return 8;
        default:
            return 0;
    }
}

// The rows [first, last) of a plane whose rows start `row_stride` apart and
// hold `extent` bytes each, as segments of a span starting at `start`.
void AddRows(std::vector<Segment>* segments, const std::byte* start, const std::byte* plane,
             std::size_t row_stride, std::size_t extent, std::uint32_t first,
             std::uint32_t last) {
    if (first >= last || extent == 0) {
        return;
    }
    const std::size_t base = static_cast<std::size_t>(plane - start);
    if (extent >= row_stride) {
        segments->push_back({base + first * row_stride, (last - first - 1) * row_stride + extent});
        return;
    }
    for (std::uint32_t row = first; row < last; ++row) {
        segments->push_back({base + row * row_stride, extent});
    }
}

struct Rows {
    std::uint32_t top = 0;
    std::uint32_t bottom = 0;
};

// The rect's rows, clipped to the buffer; every row without a rect.
bool ReadRows(HleCall& call, std::uint32_t rect_address, std::uint32_t height, Rows* rows) {
    rows->top = 0;
    rows->bottom = height;
    if (rect_address == 0) {
        return true;
    }
    ARect rect{};
    if (!call.CopyIn(rect_address, &rect, sizeof(rect))) {
        return false;
    }
    rows->top = static_cast<std::uint32_t>(std::clamp<std::int32_t>(rect.top, 0, height));
    rows->bottom = static_cast<std::uint32_t>(std::clamp<std::int32_t>(rect.bottom, 0, height));
    return true;
}

void CopySegments(const Buffer& buffer, std::byte* shadow, bool to_guest) {
    for (const Segment& segment : buffer.segments) {
        if (to_guest) {
            std::memcpy(shadow + segment.offset, buffer.host_start + segment.offset, segment.length);
        } else {
            std::memcpy(buffer.host_start + segment.offset, shadow + segment.offset, segment.length);
        }
    }
}

// Ways in: lock, lockAndGetInfo (strict: no table when the mapper does not
// say), lockPlanes.
enum class LockKind { kPlain, kInfo, kPlanes };

// Locks the platform buffer and lays its span out in the shadow. Returns the
// platform's status; on success the guest planes are filled in.
int LockHost(HleCall& call, Buffer& buffer, LockKind kind, std::uint64_t usage, int fence,
             std::uint32_t rect_address) {
    AHardwareBuffer_Desc desc{};
    AHardwareBuffer_describe(buffer.host, &desc);
    // Others may lock the buffer for reading meanwhile and name other rows, so
    // a lock for reading brings every row.
    if ((usage & kCpuWriteMask) == 0) {
        rect_address = 0;
    }
    ARect rect{};
    const ARect* host_rect = nullptr;
    if (rect_address != 0) {
        if (!call.CopyIn(rect_address, &rect, sizeof(rect))) {
            return -EFAULT;
        }
        host_rect = &rect;
    }
    Rows rows;
    ReadRows(call, rect_address, desc.format == AHARDWAREBUFFER_FORMAT_BLOB ? 1 : desc.height,
             &rows);

    std::vector<Segment> segments;
    std::byte* start = nullptr;
    std::size_t span = 0;
    std::uint32_t plane_count = 0;
    struct HostPlane {
        std::byte* data;
        std::uint32_t pixel_stride;
        std::uint32_t row_stride;
    } planes[4] = {};

    if (IsYuv(desc.format)) {
        if (kind != LockKind::kPlanes) {
            // A device locks a YUV buffer as one pointer only when its mapper
            // can; ask the platform, then lay it out by planes.
            void* address = nullptr;
            const int status = AHardwareBuffer_lock(buffer.host, usage, fence, host_rect, &address);
            if (status != 0) {
                return status;
            }
            AHardwareBuffer_unlock(buffer.host, nullptr);
            fence = -1;
        }
        AHardwareBuffer_Planes host_planes{};
        const int status =
            AHardwareBuffer_lockPlanes(buffer.host, usage, fence, host_rect, &host_planes);
        if (status != 0) {
            return status;
        }
        plane_count = std::min<std::uint32_t>(host_planes.planeCount, 4);
        const bool full_height_chroma =
            desc.format == kFormatYCbCr422Sp || desc.format == kFormatYCbCr422I;
        const std::uint32_t sample = desc.format == kFormatY16 ? 2 : 1;
        std::byte* end = nullptr;
        struct Extent {
            std::uint32_t width, first, last;
        } extents[4] = {};
        for (std::uint32_t index = 0; index < plane_count; ++index) {
            const AHardwareBuffer_Plane& plane = host_planes.planes[index];
            planes[index] = {static_cast<std::byte*>(plane.data), plane.pixelStride,
                             plane.rowStride};
            const bool chroma = index > 0;
            const std::uint32_t height =
                chroma && !full_height_chroma ? (desc.height + 1) / 2 : desc.height;
            const std::uint32_t width = chroma ? (desc.width + 1) / 2 : desc.width;
            const std::uint32_t first = chroma && !full_height_chroma ? rows.top / 2 : rows.top;
            const std::uint32_t last =
                chroma && !full_height_chroma ? (rows.bottom + 1) / 2 : rows.bottom;
            extents[index] = {width, first, last};
            if (planes[index].data == nullptr || height == 0) {
                continue;
            }
            const std::size_t extent = std::min<std::size_t>(
                plane.rowStride, chroma ? plane.pixelStride * (width - 1) + sample
                                        : static_cast<std::size_t>(width) * sample);
            std::byte* plane_end = planes[index].data +
                                   static_cast<std::size_t>(height - 1) * plane.rowStride + extent;
            start = start == nullptr ? planes[index].data : std::min(start, planes[index].data);
            end = std::max(end, plane_end);
        }
        if (start == nullptr) {
            AHardwareBuffer_unlock(buffer.host, nullptr);
            return -EINVAL;
        }
        span = static_cast<std::size_t>(end - start);
        for (std::uint32_t index = 0; index < plane_count; ++index) {
            if (planes[index].data == nullptr) {
                continue;
            }
            const std::uint32_t width = extents[index].width;
            const std::size_t extent = std::min<std::size_t>(
                planes[index].row_stride,
                index > 0 ? planes[index].pixel_stride * (width - 1) + sample
                          : static_cast<std::size_t>(width) * sample);
            AddRows(&segments, start, planes[index].data, planes[index].row_stride, extent,
                    extents[index].first, extents[index].last);
        }
    } else {
        void* address = nullptr;
        std::int32_t bytes_per_pixel = -1;
        std::int32_t bytes_per_stride = -1;
        int status = AHardwareBuffer_lockAndGetInfo(buffer.host, usage, fence, host_rect, &address,
                                                    &bytes_per_pixel, &bytes_per_stride);
        if (status == kInvalidOperation && kind != LockKind::kInfo && desc.layers <= 1) {
            // A mapper that cannot say the layout (lockAndGetInfo unlocked
            // again and kept no fence); the format says it.
            bytes_per_pixel = static_cast<std::int32_t>(BytesPerPixel(desc.format));
            bytes_per_stride = static_cast<std::int32_t>(desc.stride) * bytes_per_pixel;
            status = bytes_per_pixel > 0
                         ? AHardwareBuffer_lock(buffer.host, usage, -1, host_rect, &address)
                         : -EINVAL;
        }
        if (status != 0) {
            return status;
        }
        if (address == nullptr || bytes_per_pixel <= 0 || bytes_per_stride <= 0) {
            AHardwareBuffer_unlock(buffer.host, nullptr);
            return -EINVAL;
        }
        start = static_cast<std::byte*>(address);
        const bool blob = desc.format == AHARDWAREBUFFER_FORMAT_BLOB;
        const std::size_t extent =
            blob ? desc.width
                 : std::min<std::size_t>(bytes_per_stride,
                                         static_cast<std::size_t>(desc.width) * bytes_per_pixel);
        const std::uint32_t height = blob ? 1 : desc.height;
        span = static_cast<std::size_t>(height - 1) * bytes_per_stride + extent;
        plane_count = 1;
        planes[0] = {start, static_cast<std::uint32_t>(bytes_per_pixel),
                     static_cast<std::uint32_t>(bytes_per_stride)};
        AddRows(&segments, start, start, blob ? extent : bytes_per_stride, extent, rows.top,
                rows.bottom);
    }

    if (span > 0xFFFFFFFFu - 0x10000u) {
        AHardwareBuffer_unlock(buffer.host, nullptr);
        return -ENOMEM;
    }
    const auto size = static_cast<std::uint32_t>(span);
    if (buffer.shadow == 0 || buffer.shadow_size < size) {
        if (buffer.shadow != 0) {
            ReleaseGuestAnonymous(buffer.shadow, buffer.shadow_size);
        }
        buffer.shadow = AllocateGuestAnonymous(size);
        buffer.shadow_size = buffer.shadow != 0 ? size : 0;
    }
    std::byte* shadow = buffer.shadow != 0 ? call.Mapped(buffer.shadow, size) : nullptr;
    if (shadow == nullptr) {
        AHardwareBuffer_unlock(buffer.host, nullptr);
        return -ENOMEM;
    }
    buffer.host_start = start;
    buffer.segments = std::move(segments);
    buffer.plane_count = plane_count;
    for (std::uint32_t index = 0; index < 4; ++index) {
        buffer.planes[index] =
            index < plane_count && planes[index].data != nullptr
                ? GuestPlane{buffer.shadow + static_cast<std::uint32_t>(planes[index].data - start),
                             planes[index].pixel_stride, planes[index].row_stride}
                : GuestPlane{};
    }
    // Always in, even for a write-only lock: unlock writes whole rows back, and
    // the bytes of those rows the guest leaves alone must stay what they were.
    CopySegments(buffer, shadow, true);
    return 0;
}

// lock, lockAndGetInfo and lockPlanes: (buffer, uint64 usage in r2:r3,
// fence, rect, out...) with the last three on the stack.
int Lock(HleCall& call, LockKind kind) {
    const std::lock_guard lock(g_mutex);
    Buffer* buffer = Find(call.Arg(0));
    if (buffer == nullptr) {
        return -EINVAL;
    }
    const std::uint64_t usage = Join64(call.Arg(2), call.Arg(3));
    const int fence = static_cast<int>(call.Arg(4));
    const std::uint32_t rect = call.Arg(5);
    if ((usage & ~(kCpuReadMask | kCpuWriteMask)) != 0) {
        return -EINVAL;  // the platform's own check, before it takes the fence
    }
    if (buffer->locks > 0) {
        // Another lock of a locked buffer: the platform decides, and the
        // guest sees the shadow it already has.
        void* address = nullptr;
        const int status = AHardwareBuffer_lock(buffer->host, usage, fence, nullptr, &address);
        if (status != 0) {
            return status;
        }
    } else {
        const int status = LockHost(call, *buffer, kind, usage, fence, rect);
        if (status != 0) {
            return status;
        }
        buffer->lock_usage = 0;
    }
    ++buffer->locks;
    buffer->lock_usage |= usage;

    switch (kind) {
        case LockKind::kPlain:
        case LockKind::kInfo: {
            if (call.Arg(6) != 0) {
                call.CopyOut(call.Arg(6), &buffer->planes[0].data, sizeof(std::uint32_t));
            }
            if (kind == LockKind::kInfo) {
                const std::int32_t info[2] = {static_cast<std::int32_t>(buffer->planes[0].pixel_stride),
                                              static_cast<std::int32_t>(buffer->planes[0].row_stride)};
                if (call.Arg(7) != 0) {
                    call.CopyOut(call.Arg(7), &info[0], sizeof(info[0]));
                }
                if (call.Arg(8) != 0) {
                    call.CopyOut(call.Arg(8), &info[1], sizeof(info[1]));
                }
            }
            break;
        }
        case LockKind::kPlanes: {
            std::uint32_t out[kGuestPlanesSize / 4] = {};
            out[0] = buffer->plane_count;
            for (std::uint32_t index = 0; index < 4; ++index) {
                out[1 + 3 * index] = buffer->planes[index].data;
                out[2 + 3 * index] = buffer->planes[index].pixel_stride;
                out[3 + 3 * index] = buffer->planes[index].row_stride;
            }
            static_assert(sizeof(out) == 4 + 4 * kGuestPlaneSize);
            if (call.Arg(6) != 0) {
                call.CopyOut(call.Arg(6), out, sizeof(out));
            }
            break;
        }
    }
    return 0;
}

int Unlock(HleCall& call) {
    const std::lock_guard lock(g_mutex);
    Buffer* buffer = Find(call.Arg(0));
    if (buffer == nullptr) {
        return -EINVAL;
    }
    if (buffer->locks == 1 && (buffer->lock_usage & kCpuWriteMask) != 0 && buffer->shadow != 0) {
        if (std::byte* shadow = call.Mapped(buffer->shadow, buffer->shadow_size)) {
            CopySegments(*buffer, shadow, false);
        }
    }
    std::int32_t fence = -1;
    const int status =
        AHardwareBuffer_unlock(buffer->host, call.Arg(1) != 0 ? &fence : nullptr);
    if (status == 0 && buffer->locks > 0) {
        --buffer->locks;
        if (buffer->locks == 0) {
            buffer->host_start = nullptr;
            buffer->segments.clear();
        }
    }
    if (call.Arg(1) != 0) {
        call.CopyOut(call.Arg(1), &fence, sizeof(fence));
    }
    return status;
}

}  // namespace

AHardwareBuffer* HostHardwareBuffer(std::uint32_t handle) {
    const std::lock_guard lock(g_mutex);
    const Buffer* buffer = Find(handle);
    return buffer != nullptr ? buffer->host : nullptr;
}

std::uint32_t BorrowHostHardwareBuffer(AHardwareBuffer* host, bool* first) {
    *first = false;
    if (host == nullptr) {
        return 0;
    }
    const std::lock_guard lock(g_mutex);
    const std::uint32_t handle = Track(host);
    Buffer& buffer = g_buffers[handle];
    if (!buffer.borrowed) {
        AHardwareBuffer_acquire(host);
        buffer.borrowed = true;
        *first = true;
    }
    return handle;
}

std::uint32_t AdoptHostHardwareBuffer(AHardwareBuffer* host) {
    if (host == nullptr) {
        return 0;
    }
    const std::lock_guard lock(g_mutex);
    const std::uint32_t handle = Track(host);
    ++g_buffers[handle].refs;
    return handle;
}

void ReturnBorrowedHardwareBuffer(std::uint32_t handle) {
    const std::lock_guard lock(g_mutex);
    Buffer* buffer = Find(handle);
    if (buffer == nullptr || !buffer->borrowed) {
        return;
    }
    buffer->borrowed = false;
    AHardwareBuffer* host = buffer->host;
    DropIfUnused(handle);
    AHardwareBuffer_release(host);
}

std::uint32_t FindHardwareBufferHandle(const AHardwareBuffer* host) {
    const std::lock_guard lock(g_mutex);
    const auto found = g_handles.find(host);
    return found != g_handles.end() ? found->second : 0;
}

void RegisterHardwareBufferFunctions(HleRegistry& registry) {
    // (const AHardwareBuffer_Desc*, AHardwareBuffer** out): the platform
    // allocates; the guest gets the one reference allocate gives.
    registry.Add("AHardwareBuffer_allocate", [](HleCall& call) {
        AHardwareBuffer_Desc desc{};
        if (call.Arg(0) == 0 || call.Arg(1) == 0 || !call.CopyIn(call.Arg(0), &desc, sizeof(desc))) {
            call.Return(static_cast<std::uint32_t>(-EINVAL));
            return;
        }
        AHardwareBuffer* host = nullptr;
        const int status = AHardwareBuffer_allocate(&desc, &host);
        if (status != 0 || host == nullptr) {
            call.Return(static_cast<std::uint32_t>(status != 0 ? status : -ENOMEM));
            return;
        }
        std::uint32_t handle = 0;
        {
            const std::lock_guard lock(g_mutex);
            handle = Track(host);
            ++g_buffers[handle].refs;
        }
        call.CopyOut(call.Arg(1), &handle, sizeof(handle));
        call.Return(0);
    });
    registry.Add("AHardwareBuffer_isSupported", [](HleCall& call) {
        AHardwareBuffer_Desc desc{};
        if (call.Arg(0) == 0 || !call.CopyIn(call.Arg(0), &desc, sizeof(desc))) {
            call.Return(0);
            return;
        }
        call.Return(static_cast<std::uint32_t>(AHardwareBuffer_isSupported(&desc)));
    });
    registry.Add("AHardwareBuffer_acquire", [](HleCall& call) {
        const std::lock_guard lock(g_mutex);
        if (Buffer* buffer = Find(call.Arg(0))) {
            AHardwareBuffer_acquire(buffer->host);
            ++buffer->refs;
        }
    });
    // A release the guest never took (an AImage's buffer it did not acquire)
    // would free the reader's buffer under it on a device; here it is logged
    // and dropped.
    registry.Add("AHardwareBuffer_release", [](HleCall& call) {
        const std::lock_guard lock(g_mutex);
        Buffer* buffer = Find(call.Arg(0));
        if (buffer == nullptr) {
            return;
        }
        if (buffer->refs == 0) {
            static std::atomic<bool> reported{false};
            if (!reported.exchange(true)) {
                ARMBAT_LOG_WARN("Armbat", "AHardwareBuffer_release: 0x%08x holds no guest reference",
                                call.Arg(0));
            }
            return;
        }
        AHardwareBuffer* host = buffer->host;
        --buffer->refs;
        DropIfUnused(call.Arg(0));
        AHardwareBuffer_release(host);
    });
    registry.Add("AHardwareBuffer_describe", [](HleCall& call) {
        AHardwareBuffer_Desc desc{};
        if (AHardwareBuffer* host = HostHardwareBuffer(call.Arg(0))) {
            AHardwareBuffer_describe(host, &desc);
        }
        if (call.Arg(1) != 0) {
            call.CopyOut(call.Arg(1), &desc, sizeof(desc));
        }
    });
    registry.Add("AHardwareBuffer_lock", [](HleCall& call) {
        call.Return(static_cast<std::uint32_t>(Lock(call, LockKind::kPlain)));
    });
    registry.Add("AHardwareBuffer_lockAndGetInfo", [](HleCall& call) {
        call.Return(static_cast<std::uint32_t>(Lock(call, LockKind::kInfo)));
    });
    registry.Add("AHardwareBuffer_lockPlanes", [](HleCall& call) {
        call.Return(static_cast<std::uint32_t>(Lock(call, LockKind::kPlanes)));
    });
    registry.Add("AHardwareBuffer_unlock", [](HleCall& call) {
        call.Return(static_cast<std::uint32_t>(Unlock(call)));
    });
    registry.Add("AHardwareBuffer_sendHandleToUnixSocket", [](HleCall& call) {
        AHardwareBuffer* host = HostHardwareBuffer(call.Arg(0));
        call.Return(static_cast<std::uint32_t>(
            host != nullptr
                ? AHardwareBuffer_sendHandleToUnixSocket(host, static_cast<int>(call.Arg(1)))
                : -EINVAL));
    });
    // (buffer, uint64_t* outId): the platform's id, unique across processes.
    registry.Add("AHardwareBuffer_getId", [](HleCall& call) {
        AHardwareBuffer* host = HostHardwareBuffer(call.Arg(0));
        std::uint64_t id = 0;
        if (host == nullptr || call.Arg(1) == 0) {
            call.Return(static_cast<std::uint32_t>(-EINVAL));
            return;
        }
        const int status = AHardwareBuffer_getId(host, &id);
        if (status == 0) {
            call.CopyOut(call.Arg(1), &id, sizeof(id));
        }
        call.Return(static_cast<std::uint32_t>(status));
    });
    // (int socketFd, AHardwareBuffer** out): a buffer from another process,
    // with the one reference the platform gives.
    registry.Add("AHardwareBuffer_recvHandleFromUnixSocket", [](HleCall& call) {
        if (call.Arg(1) == 0) {
            call.Return(static_cast<std::uint32_t>(-EINVAL));
            return;
        }
        AHardwareBuffer* host = nullptr;
        const int status =
            AHardwareBuffer_recvHandleFromUnixSocket(static_cast<int>(call.Arg(0)), &host);
        if (status != 0 || host == nullptr) {
            call.Return(static_cast<std::uint32_t>(status != 0 ? status : -EINVAL));
            return;
        }
        const std::uint32_t handle = AdoptHostHardwareBuffer(host);
        call.CopyOut(call.Arg(1), &handle, sizeof(handle));
        call.Return(0);
    });
}

}  // namespace armbat
