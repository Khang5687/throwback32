// Throwback32 file, GPL-3.0-or-later; see LICENSE.
// The platform's list of this process's windows, for ThreadWindows.java, in the app and in the root module.
#pragma once

#include <jni.h>

// The types of PlatformWindows' values, for the signature of a method that takes them first.
#define ARMBAT_PLATFORM_WINDOWS_TYPES                                    \
    "Ljava/lang/Object;Ljava/util/List;Ljava/util/List;Ljava/util/List;" \
    "Ljava/lang/reflect/Field;Ljava/lang/reflect/Method;"

namespace armbat {

// The first arguments of ThreadWindows' constructor, in its order.
struct PlatformWindows {
    static constexpr int kCount = 6;
    jobject values[kCount];
};

// Fills `windows` with local references. Null when all are there; else the name of the one that is not, with the
// exception pending.
//
// Call it on a thread without a Java frame. ART takes the caller of a JNI lookup from the first Java frame on the
// stack and trusts a thread that has none (GetJniAccessContext, art/runtime/jni/jni_internal.cc). An app that targets
// a current SDK is refused two of them (max-target-o). The Field and the Method may be used on any thread after that:
// ART checks the lookup and not the use.
const char* FindPlatformWindows(JNIEnv* env, PlatformWindows& windows);

}  // namespace armbat
