// Throwback32 file, GPL-3.0-or-later; see LICENSE.
// Host build only: the NDK's own <jni.h> (plain C, no bionic macros), so the
// JNI bridge sees exactly the table layout it has on the device. CMake passes
// its path as ARMBAT_NDK_JNI_H.
#pragma once

#include ARMBAT_NDK_JNI_H
