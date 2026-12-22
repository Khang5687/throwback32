// Throwback32 file, GPL-3.0-or-later; see LICENSE.
// What the module changes on the Java side of a 32-bit app through JNI alone, without a dex of its own.
#pragma once

#include <jni.h>

namespace tb32 {

// Looks up the platform's fields and methods used below. Runs in the bridge's initialize, where the calling Java
// frame is the platform's own, so hidden ones answer; later the app's frame would be asked and refused. A lookup
// that fails turns off only what needs it.
void LearnPlatform(JNIEnv* env);

// VMRuntime.is64Bit(), which android.os.Process.is64Bit() asks, answers false to the app's own code and keeps
// answering true to the platform's: the app is a 32-bit app, the ART under it is not.
void AnswerIs64Bit(JNIEnv* env);

// Turns on hardware drawing in the windows of the activities that are starting. A game with
// hardwareAccelerated="false" (Unity's default) otherwise gets its video ads black: a WebView's video and a
// TextureView need a hardware-drawn window. Main thread only, and only before a window is shown; a call that comes
// at another time does nothing.
void AccelerateStartingActivities(JNIEnv* env);

}  // namespace tb32
