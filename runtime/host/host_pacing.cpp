// Throwback32 file, GPL-3.0-or-later; see LICENSE.
// Host build only (ARMBAT_HOST_BUILD): frame_pacing.cpp without a panel, so
// there is nothing to pace. A file of its own: the property tests build
// guest_android, guest_platform and guest_vulkan themselves and link this one,
// but not host_platform.cpp, which stands in for those files.
#include "armbat/frame_pacing.h"

namespace armbat::pacing {

void SetGuestRate(float) {}
std::int64_t GuestPeriod() { return static_cast<std::int64_t>(1e9 / kDefaultRate); }
bool PanelOutruns() { return false; }
std::int64_t ReportedPeriod(std::int64_t panel_period) { return panel_period; }
float ReportedRate(float panel_rate) { return panel_rate; }
void BeforePresent(const void*) {}
std::uint32_t FramesShown() { return 0; }
void NoteSwapInterval(const void*, int) {}
void ForgetTarget(const void*) {}
void AdoptChoreographer(const void*) {}
bool PostTick(const void*, std::int64_t, TickWork) { return false; }
bool PostJavaFrame(JNIEnv*, jobject, jobject, std::int64_t) { return false; }
void RemoveJavaFrame(JNIEnv*, jobject) {}
void PaceJavaSwaps(JNIEnv*) {}

}  // namespace armbat::pacing
