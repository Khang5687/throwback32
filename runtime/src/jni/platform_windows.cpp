// Throwback32 file, GPL-3.0-or-later; see LICENSE.
#include "armbat/platform_windows.h"

namespace armbat {

const char* FindPlatformWindows(JNIEnv* env, PlatformWindows& windows) {
    jclass type = env->FindClass("android/view/WindowManagerGlobal");
    if (type == nullptr) {
        return "WindowManagerGlobal";
    }
    jclass root = env->FindClass("android/view/ViewRootImpl");
    if (root == nullptr) {
        return "ViewRootImpl";
    }
    const jmethodID get = env->GetStaticMethodID(type, "getInstance", "()Landroid/view/WindowManagerGlobal;");
    if (get == nullptr) {
        return "WindowManagerGlobal.getInstance";
    }
    jobject global = env->CallStaticObjectMethod(type, get);
    if (env->ExceptionCheck()) {
        return "the list of windows";
    }
    int count = 0;
    static constexpr const char* kFields[][2] = {{"mLock", "Ljava/lang/Object;"},
                                                 {"mViews", "Ljava/util/ArrayList;"},
                                                 {"mRoots", "Ljava/util/ArrayList;"},
                                                 {"mParams", "Ljava/util/ArrayList;"}};
    for (const auto& [name, signature] : kFields) {
        const jfieldID field = env->GetFieldID(type, name, signature);
        if (field == nullptr) {
            return name;
        }
        windows.values[count++] = env->GetObjectField(global, field);
    }
    const jfieldID handler = env->GetFieldID(root, "mHandler", "Landroid/view/ViewRootImpl$ViewRootHandler;");
    if (handler == nullptr) {
        return "ViewRootImpl.mHandler";
    }
    const jmethodID set_stopped = env->GetMethodID(root, "setWindowStopped", "(Z)V");
    if (set_stopped == nullptr) {
        return "ViewRootImpl.setWindowStopped";
    }
    windows.values[count++] = env->ToReflectedField(root, handler, JNI_FALSE);
    windows.values[count++] = env->ToReflectedMethod(root, set_stopped, JNI_FALSE);
    return env->ExceptionCheck() ? "ViewRootImpl's Field and Method" : nullptr;
}

}  // namespace armbat
