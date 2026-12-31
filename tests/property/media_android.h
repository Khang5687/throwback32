// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// guest_android.cpp in a property test: the file itself, with a platform the
// test makes up. The platform's functions are found by name in Platform(), and
// the looper's wait goes through FakePoll, so no test ever sleeps.
#pragma once

#include "media_ndk.h"

#include <android/looper.h>
#include <android/sensor.h>
#include <dlfcn.h>
#include <poll.h>

#include <cerrno>
#include <functional>
#include <string>

#include "armbat/guest_newer_api.h"
#include "armbat/hardware_buffer.h"
#include "media_guest.h"
#include "media_jni.h"
#include "media_platform.h"

namespace media {

// Waits. With nothing ready a wait of some length asks `later` to make the next
// thing happen; when nothing ever will, a wait without an end is `stuck`.
struct Waits {
    std::function<bool(int timeout)> later;
    bool stuck = false;
};
inline Waits& Waiting() {
    static Waits waits;
    return waits;
}

}  // namespace media

inline int FakePoll(struct pollfd* fds, nfds_t count, int timeout) {
    media::Waits& waits = media::Waiting();
    for (;;) {
        const int ready = poll(fds, count, 0);
        if (ready != 0 || timeout == 0) return ready;
        if (waits.later && waits.later(timeout)) continue;
        if (timeout > 0) return 0;
        waits.stuck = true;
        errno = EINTR;
        return -1;
    }
}

#define JniBridge FakeJniBridge
#define CurrentJniBridge FakeCurrentJniBridge
#define dlopen FakeDlopen
#define dlsym FakeDlsym
#define poll FakePoll
// The host library has stand-ins of these names (runtime/host/host_platform.cpp).
#define SetGuestApk MediaSetGuestApk
#define SetGuestHeap MediaSetGuestHeap
#define SetGuestKernel MediaSetGuestKernel
#define SetGuestMemory MediaSetGuestMemory
#define SetGuestNetworkLookup MediaSetGuestNetworkLookup
#define AllocateGuestAnonymous MediaAllocateGuestAnonymous
#define ReleaseGuestAnonymous MediaReleaseGuestAnonymous
#define ReleaseHostWindow MediaReleaseHostWindow
#define OpenGuestFile MediaOpenGuestFile
#define RegisterAndroidFunctions MediaRegisterAndroidFunctions
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunknown-pragmas"
#include "guest_android.cpp"
#pragma GCC diagnostic pop
#undef JniBridge
#undef CurrentJniBridge
#undef dlopen
#undef dlsym
#undef poll
#undef SetGuestApk
#undef SetGuestHeap
#undef SetGuestKernel
#undef SetGuestMemory
#undef SetGuestNetworkLookup
#undef AllocateGuestAnonymous
#undef ReleaseGuestAnonymous
#undef ReleaseHostWindow
#undef OpenGuestFile
#undef RegisterAndroidFunctions

// Files of the device build that these tests do not need.
namespace armbat {
void RegisterOpenslesFunctions(HleRegistry&) {}
void RegisterVulkanFunctions(HleRegistry&) {}
void RegisterHardwareBufferFunctions(HleRegistry&) {}
void RegisterNewerApiFunctions(HleRegistry&) {}
AHardwareBuffer* HostHardwareBuffer(std::uint32_t) { return nullptr; }
}  // namespace armbat

// The platform's own looper, for a test that has none (media_looper.cpp does).
#ifndef MEDIA_OWN_LOOPER
extern "C" {
ALooper* ALooper_prepare(int) { return nullptr; }
void ALooper_acquire(ALooper*) {}
int ALooper_addFd(ALooper*, int, int, int, ALooper_callbackFunc, void*) { return -1; }
int ALooper_pollOnce(int, int*, int*, void**) { return ALOOPER_POLL_TIMEOUT; }
}
#endif
