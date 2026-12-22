// Throwback32 file, GPL-3.0-or-later; see LICENSE.
// Host build only (ARMBAT_HOST_BUILD): stand-ins for what the rest of the
// runtime calls in the HLE files the host build leaves out (guest_android,
// guest_opensles, guest_mediandk, guest_camera, guest_platform, frame_pacing,
// guest_vulkan, guest_gles3; see runtime/CMakeLists.txt). The forwarder registrations add
// nothing, so a guest import of libandroid, OpenSL ES, NdkMedia, camera,
// Vulkan or the GLES 3 core finds no entry. The guest-memory plumbing is the
// real thing, as guest_android.cpp has it: guest_gles.cpp still uses it.
#include "armbat/frame_pacing.h"
#include "armbat/guest_memory.h"
#include "armbat/hle.h"

namespace armbat {
namespace {

GuestMemory* g_memory = nullptr;

}  // namespace

void SetGuestApk(GuestApk*) {}
void SetGuestHeap(GuestHeap*) {}
void SetGuestKernel(GuestKernel*) {}
void SetGuestMemory(GuestMemory* memory) { g_memory = memory; }
void SetGuestNetworkLookup(std::uint32_t) {}

std::uint32_t AllocateGuestAnonymous(std::uint32_t length) {
    return g_memory != nullptr && length != 0 ? g_memory->Anonymous(length) : 0;
}

void ReleaseGuestAnonymous(std::uint32_t address, std::uint32_t length) {
    if (g_memory != nullptr && address != 0) {
        g_memory->ReleaseAnonymous(address, length);
    }
}

// No platform window ever reaches the host build.
void ReleaseHostWindow(void*) {}

// The OpenSL ES callback thread is not built, so nothing runs guest calls.
void SetGuestCallRunner(GuestCallRunner) {}
void StopGuestCallThread() {}

bool VulkanBridgeEnabled() { return false; }

void RegisterAndroidFunctions(HleRegistry&) {}
void RegisterGlesCoreForwarders(HleRegistry&) {}
void RegisterMediandkFunctions(HleRegistry&) {}
void RegisterCameraFunctions(HleRegistry&) {}
void RegisterPlatformFunctions(HleRegistry&) {}

// No panel, so nothing to pace.
namespace pacing {
void SetGuestRate(float) {}
bool PanelOutruns() { return false; }
float ReportedRate(float panel_rate) { return panel_rate; }
bool PostJavaFrame(JNIEnv*, jobject, jobject, std::int64_t) { return false; }
void RemoveJavaFrame(JNIEnv*, jobject) {}
void PaceJavaSwaps(JNIEnv*) {}
}  // namespace pacing

}  // namespace armbat
