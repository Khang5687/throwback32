// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// Frame pacing: a guest sees the frame rate it was started with (60 Hz unless
// the user picked another), whatever the phone's panel does.
//
// The guest's engine counts refreshes. On a panel that is faster than the
// guest's rate it either shows too many frames (one per refresh: 90 or 120 a
// second, a game that steps its world per frame runs too fast) or, when it
// aims at 60 itself, too few: Swappy and Unity wait for the first refresh at
// or after 16.7 ms, which on a 90 Hz panel is every second one, 45 a second.
// Asking the platform for a 60 Hz panel is only a wish, so while the panel is
// faster than the guest's rate the runtime keeps the clock itself:
//
// - the choreographer ticks the guest asks for (AChoreographer, and Java's
//   Choreographer called through JNI) come from a timer at the guest's rate;
// - the refresh rate the guest reads there and from Display is the guest's;
// - a frame waits before eglSwapBuffers until the guest's rate allows it.
//
// While the panel obeys (or is slower) all of it is out of the way: ticks and
// rate are the platform's own. The one thing left is a gate that holds a guest
// running well over its rate, for a platform that reports a rate its panel does
// not keep.
//
// When exactly: runtime/src/hle/frame_pacing_rules.h.
#pragma once

#include <jni.h>

#include <cstdint>
#include <functional>

namespace armbat::pacing {

inline constexpr float kDefaultRate = 60.0f;

// The rate the guest is to see, from the next frame on. The switch
// debug.armbat.frame_pacing set to 0 turns all of this off.
void SetGuestRate(float rate);
std::int64_t GuestPeriod();

// Whether the panel is faster than the guest's rate right now. The first call
// starts the thread that follows the panel.
bool PanelOutruns();

// What the guest is told where the platform says this: never a faster panel
// than its own rate.
std::int64_t ReportedPeriod(std::int64_t panel_period);
float ReportedRate(float panel_rate);

// `target` is the surface, window or queue a frame goes to. BeforePresent waits
// until its next frame may be shown.
void BeforePresent(const void* target);

// The frames that went through BeforePresent so far, paced or not (SlowGame.java). It wraps.
std::uint32_t FramesShown();

void NoteSwapInterval(const void* target, int interval);
void ForgetTarget(const void* target);

// Runs `work` with the frame time at the guest's next refresh after `delay_ms`,
// on the looper thread of `choreographer` (an AChoreographer* that
// AdoptChoreographer saw on that thread). False when it cannot; the platform's
// choreographer is right there then.
using TickWork = std::function<void(std::int64_t frame_time)>;
void AdoptChoreographer(const void* choreographer);
bool PostTick(const void* choreographer, std::int64_t delay_ms, TickWork work);

// The same for Java's Choreographer, called on its own thread through JNI.
bool PostJavaFrame(JNIEnv* env, jobject choreographer, jobject callback, std::int64_t delay_ms);
void RemoveJavaFrame(JNIEnv* env, jobject callback);

// Java's GL (GLSurfaceView) swaps without passing the guest's EGL: its frames
// wait in BeforePresent from here on. Later calls do nothing.
void PaceJavaSwaps(JNIEnv* env);

}  // namespace armbat::pacing
