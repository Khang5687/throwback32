// Throwback32 file, GPL-3.0-or-later; see LICENSE.
#include "host_java.h"

#include <android/log.h>
#include <unistd.h>

namespace tb32 {
namespace {

constexpr const char* kTag = "tb32nb";
#define HOST_LOG(...) __android_log_print(ANDROID_LOG_INFO, kTag, __VA_ARGS__)
#define HOST_WARN(...) __android_log_print(ANDROID_LOG_WARN, kTag, __VA_ARGS__)

constexpr jint kFlagHardwareAccelerated = 0x01000000;  // WindowManager.LayoutParams

// Classes are global references. Written once by LearnPlatform, before any app code runs.
struct Platform {
    jclass activity_thread = nullptr;
    jmethodID current_activity_thread = nullptr;
    // The app's class loader: activity_thread.mBoundApplication.info.mClassLoader.
    jfieldID bound_application = nullptr;
    jfieldID loaded_apk = nullptr;
    jfieldID class_loader = nullptr;
    // Who called: dalvik.system.VMStack.
    jclass stack = nullptr;
    jmethodID calling_loader = nullptr;
    jmethodID second_caller = nullptr;
    jmethodID loader_of_class = nullptr;
    // The activities that are running: activity_thread.mActivities.
    jfieldID activities = nullptr;
    jmethodID map_size = nullptr;
    jmethodID map_value = nullptr;
    jfieldID record_activity = nullptr;
    jmethodID get_window = nullptr;
    jmethodID add_flags = nullptr;
    jmethodID peek_decor = nullptr;
    jmethodID is_attached = nullptr;
    bool knows_callers = false;
    bool knows_windows = false;
};
Platform g_platform;

bool Threw(JNIEnv* env) {
    if (!env->ExceptionCheck()) {
        return false;
    }
    env->ExceptionClear();
    return true;
}

// Lookups that log what is missing and go on with null.
struct Lookup {
    JNIEnv* env;

    template <typename Id>
    Id Checked(Id id, const char* name) const {
        if (Threw(env) || id == nullptr) {
            HOST_WARN("platform: no %s here", name);
            return nullptr;
        }
        return id;
    }
    jclass Class(const char* name) const { return Checked(env->FindClass(name), name); }
    jfieldID Field(jclass type, const char* name, const char* signature) const {
        return type == nullptr ? nullptr : Checked(env->GetFieldID(type, name, signature), name);
    }
    jmethodID Method(jclass type, const char* name, const char* signature) const {
        return type == nullptr ? nullptr : Checked(env->GetMethodID(type, name, signature), name);
    }
    jmethodID Static(jclass type, const char* name, const char* signature) const {
        return type == nullptr ? nullptr : Checked(env->GetStaticMethodID(type, name, signature), name);
    }
};

jobject CurrentActivityThread(JNIEnv* env) {
    jobject thread = env->CallStaticObjectMethod(g_platform.activity_thread, g_platform.current_activity_thread);
    return Threw(env) ? nullptr : thread;
}

// Whether `loader` is the one the app's own classes come from. Only that loader counts: a Play services module or
// WebView has another one, and gets its 64-bit libraries by a true answer.
bool IsAppLoader(JNIEnv* env, jobject loader) {
    jobject thread = CurrentActivityThread(env);
    jobject bound = thread != nullptr ? env->GetObjectField(thread, g_platform.bound_application) : nullptr;
    jobject apk = bound != nullptr ? env->GetObjectField(bound, g_platform.loaded_apk) : nullptr;
    jobject own = apk != nullptr ? env->GetObjectField(apk, g_platform.class_loader) : nullptr;
    return own != nullptr && env->IsSameObject(own, loader);
}

jboolean Is64Bit(JNIEnv* env, jobject /*runtime*/) {
    if (env->PushLocalFrame(16) != JNI_OK) {
        Threw(env);
        return JNI_TRUE;
    }
    // The direct caller; for a platform one (Process.is64Bit(), a reflective call) the caller before it.
    jobject loader = env->CallStaticObjectMethod(g_platform.stack, g_platform.calling_loader);
    if (!Threw(env) && loader == nullptr) {
        jobject caller = env->CallStaticObjectMethod(g_platform.stack, g_platform.second_caller);
        if (!Threw(env) && caller != nullptr) {
            loader = env->CallObjectMethod(caller, g_platform.loader_of_class);
            if (Threw(env)) {
                loader = nullptr;
            }
        }
    }
    const bool app = loader != nullptr && IsAppLoader(env, loader);
    env->PopLocalFrame(nullptr);
    return app ? JNI_FALSE : JNI_TRUE;
}

}  // namespace

void LearnPlatform(JNIEnv* env) {
    if (env->PushLocalFrame(32) != JNI_OK) {
        Threw(env);
        return;
    }
    const Lookup find{env};
    Platform& p = g_platform;
    jclass thread = find.Class("android/app/ActivityThread");
    p.current_activity_thread = find.Static(thread, "currentActivityThread", "()Landroid/app/ActivityThread;");

    p.bound_application = find.Field(thread, "mBoundApplication", "Landroid/app/ActivityThread$AppBindData;");
    p.loaded_apk =
        find.Field(find.Class("android/app/ActivityThread$AppBindData"), "info", "Landroid/app/LoadedApk;");
    p.class_loader = find.Field(find.Class("android/app/LoadedApk"), "mClassLoader", "Ljava/lang/ClassLoader;");
    jclass stack = find.Class("dalvik/system/VMStack");
    p.calling_loader = find.Static(stack, "getCallingClassLoader", "()Ljava/lang/ClassLoader;");
    p.second_caller = find.Static(stack, "getStackClass2", "()Ljava/lang/Class;");
    p.loader_of_class =
        find.Method(find.Class("java/lang/Class"), "getClassLoader", "()Ljava/lang/ClassLoader;");

    p.activities = find.Field(thread, "mActivities", "Landroid/util/ArrayMap;");
    jclass map = find.Class("android/util/ArrayMap");
    p.map_size = find.Method(map, "size", "()I");
    p.map_value = find.Method(map, "valueAt", "(I)Ljava/lang/Object;");
    p.record_activity = find.Field(find.Class("android/app/ActivityThread$ActivityClientRecord"), "activity",
                                   "Landroid/app/Activity;");
    p.get_window = find.Method(find.Class("android/app/Activity"), "getWindow", "()Landroid/view/Window;");
    jclass window = find.Class("android/view/Window");
    p.add_flags = find.Method(window, "addFlags", "(I)V");
    p.peek_decor = find.Method(window, "peekDecorView", "()Landroid/view/View;");
    p.is_attached = find.Method(find.Class("android/view/View"), "isAttachedToWindow", "()Z");

    if (thread != nullptr && p.current_activity_thread != nullptr) {
        p.activity_thread = static_cast<jclass>(env->NewGlobalRef(thread));
        if (stack != nullptr) {
            p.stack = static_cast<jclass>(env->NewGlobalRef(stack));
        }
        p.knows_callers = p.bound_application != nullptr && p.loaded_apk != nullptr && p.class_loader != nullptr &&
                          p.calling_loader != nullptr && p.second_caller != nullptr && p.loader_of_class != nullptr;
        p.knows_windows = p.activities != nullptr && p.map_size != nullptr && p.map_value != nullptr &&
                          p.record_activity != nullptr && p.get_window != nullptr && p.add_flags != nullptr &&
                          p.peek_decor != nullptr && p.is_attached != nullptr;
    }
    env->PopLocalFrame(nullptr);
}

void AnswerIs64Bit(JNIEnv* env) {
    if (!g_platform.knows_callers) {
        return;
    }
    jclass runtime = env->FindClass("dalvik/system/VMRuntime");
    const JNINativeMethod method{"is64Bit", "()Z", reinterpret_cast<void*>(&Is64Bit)};
    if (runtime == nullptr || env->RegisterNatives(runtime, &method, 1) != JNI_OK) {
        HOST_WARN("is64Bit: the platform keeps its own answer");
    }
    Threw(env);
    if (runtime != nullptr) {
        env->DeleteLocalRef(runtime);
    }
}

void AccelerateStartingActivities(JNIEnv* env) {
    // The map and the windows belong to the main thread.
    if (!g_platform.knows_windows || ::gettid() != ::getpid() || env->PushLocalFrame(16) != JNI_OK) {
        Threw(env);
        return;
    }
    jobject thread = CurrentActivityThread(env);
    jobject activities = thread != nullptr ? env->GetObjectField(thread, g_platform.activities) : nullptr;
    const jint count = activities != nullptr ? env->CallIntMethod(activities, g_platform.map_size) : 0;
    for (jint index = 0; !Threw(env) && index < count; ++index) {
        if (env->PushLocalFrame(8) != JNI_OK) {
            break;
        }
        jobject record = env->CallObjectMethod(activities, g_platform.map_value, index);
        jobject activity =
            !Threw(env) && record != nullptr ? env->GetObjectField(record, g_platform.record_activity) : nullptr;
        jobject window = activity != nullptr ? env->CallObjectMethod(activity, g_platform.get_window) : nullptr;
        if (!Threw(env) && window != nullptr) {
            jobject decor = env->CallObjectMethod(window, g_platform.peek_decor);
            // A window on the screen keeps the drawing it was made with.
            const bool shown =
                !Threw(env) && decor != nullptr && env->CallBooleanMethod(decor, g_platform.is_attached);
            if (!Threw(env) && !shown) {
                env->CallVoidMethod(window, g_platform.add_flags, kFlagHardwareAccelerated);
                HOST_LOG("windows: hardware drawing on for a starting activity%s", Threw(env) ? " failed" : "");
            }
        }
        env->PopLocalFrame(nullptr);
    }
    env->PopLocalFrame(nullptr);
}

}  // namespace tb32
