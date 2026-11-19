// Throwback32 file, GPL-3.0-or-later; see LICENSE.
#pragma once

#include <cstdint>

struct AHardwareBuffer;

namespace armbat {

class HleRegistry;

// A guest AHardwareBuffer* is a handle to the platform's buffer. Each host
// buffer has one handle while the guest can see it, so the same buffer always
// gives the guest the same pointer, as on a device.

// The platform buffer behind a guest handle; null for an unknown handle.
AHardwareBuffer* HostHardwareBuffer(std::uint32_t handle);

// The handle of a buffer the guest got without taking a reference (an
// AImage's buffer). The container holds one platform reference until
// ReturnBorrowedHardwareBuffer; *first is true when this call took it.
std::uint32_t BorrowHostHardwareBuffer(AHardwareBuffer* host, bool* first);
void ReturnBorrowedHardwareBuffer(std::uint32_t handle);

// The handle of a buffer that comes with a platform reference the guest now
// owns (vkGetMemoryAndroidHardwareBufferANDROID, a received buffer); the
// guest's AHardwareBuffer_release gives it back.
std::uint32_t AdoptHostHardwareBuffer(AHardwareBuffer* host);

// The handle the guest already knows for a host buffer, or 0.
std::uint32_t FindHardwareBufferHandle(const AHardwareBuffer* host);

// AHardwareBuffer_* (libandroid/libnativewindow, API 26 and 29).
void RegisterHardwareBufferFunctions(HleRegistry& registry);

}  // namespace armbat
