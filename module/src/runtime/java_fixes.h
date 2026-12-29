// Throwback32 file, GPL-3.0-or-later; see LICENSE.
// The per-game fixes that have to be made in Java, for the root module (../fixes/java).
#pragma once

#include <jni.h>

#include <cstddef>
#include <string>

namespace tb32 {

// Installs the fixes `package` is listed for (the table in java_fixes.cpp), and for a game that plays `offline`
// (../../ksu/offline.sh) the answers of a phone without a network (OfflineNetwork.java); returns at once for any
// other package, before anything of ours reaches its Java side. `dex` is the compiled ../fixes/java. Call it once,
// on the thread that binds the app, before the app's code runs. A fix that cannot be installed is logged and
// left out: the game then runs as it would without it. `fps` is the game's 60 fps switch, 0 when never touched:
// else it is set in the game's file in `files_dir`, its external files (FpsLimit.java).
void InstallJavaFixes(JavaVM* vm, const std::string& package, const void* dex, std::size_t dex_size,
                      const std::string& files_dir, int fps, bool offline);

// The windows of an app that draws with OpenGL or Vulkan itself, from now on. Each asks the panel for `rate`, or for
// the default 60 when the panel does not have it or it is 0 (FrameRates.java): a 120 Hz panel runs a game that steps
// its world once per frame at double speed. And an engine that missed its surface is told of it again
// (GuestSurfaces.java). And a window the game opened on a thread of its own does not hold the main thread when the game
// is left (ThreadWindows.java). `window_surfaces` says how many EGL window surfaces the guest made so far.
// `frames_shown` says how many frames it showed: a mark in its files tells the Throwback32 app when 60 fps is too much
// for this phone (SlowGame.java). Null for a game without that switch on.
void InstallGameWindows(JavaVM* vm, float rate, jint (*window_surfaces)(JNIEnv*, jclass),
                        jint (*frames_shown)(JNIEnv*, jclass), const void* dex, std::size_t dex_size);

// StorageNote.java, for storage_access.cpp: whether to ask root for old-style storage, and the note afterwards,
// with `saved` when the refused file or folder could be made after all. False, or nothing, when Java fails.
bool MayAskForStorage(JavaVM* vm, const void* dex, std::size_t dex_size);
void ShowStorageNote(JavaVM* vm, bool saved, const void* dex, std::size_t dex_size);

}  // namespace tb32
