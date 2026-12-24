// Throwback32 file, GPL-3.0-or-later; see LICENSE.
#include <jni.h>

#include <algorithm>
#include <iterator>
#include <thread>

#include "armbat/platform_windows.h"

// GuestNatives.threadWindows: a ThreadWindows (`type`) of this process that logs to `log`. What the lookup or the
// constructor throws is thrown here.
extern "C" JNIEXPORT jobject JNICALL
Java_dev_armbat_GuestNatives_threadWindows(JNIEnv* env, jobject /*self*/, jclass type, jobject log) {
    JavaVM* vm = nullptr;
    if (env->GetJavaVM(&vm) != JNI_OK) {
        return nullptr;
    }
    auto type_ref = static_cast<jclass>(env->NewGlobalRef(type));
    jobject log_ref = env->NewGlobalRef(log);
    jobject made = nullptr;
    jobject thrown = nullptr;
    // FindPlatformWindows wants a thread without a Java frame.
    std::thread worker([&] {
        JNIEnv* worker_env = nullptr;
        if (vm->AttachCurrentThreadAsDaemon(&worker_env, nullptr) != JNI_OK) {
            return;
        }
        if (worker_env->PushLocalFrame(16) == JNI_OK) {
            armbat::PlatformWindows windows{};
            if (armbat::FindPlatformWindows(worker_env, windows) == nullptr) {
                const jmethodID create = worker_env->GetMethodID(
                    type_ref, "<init>", "(" ARMBAT_PLATFORM_WINDOWS_TYPES "Ljava/util/function/Consumer;)V");
                if (create != nullptr) {
                    jvalue arguments[armbat::PlatformWindows::kCount + 1];
                    std::transform(std::begin(windows.values), std::end(windows.values), arguments, [](jobject value) {
                        return jvalue{.l = value};
                    });
                    arguments[armbat::PlatformWindows::kCount].l = log_ref;
                    jobject windows_object = worker_env->NewObjectA(type_ref, create, arguments);
                    if (!worker_env->ExceptionCheck()) {
                        made = worker_env->NewGlobalRef(windows_object);
                    }
                }
            }
            if (jthrowable error = worker_env->ExceptionOccurred(); error != nullptr) {
                worker_env->ExceptionClear();
                thrown = worker_env->NewGlobalRef(error);
            }
            worker_env->PopLocalFrame(nullptr);
        }
        vm->DetachCurrentThread();
    });
    worker.join();
    env->DeleteGlobalRef(log_ref);
    env->DeleteGlobalRef(type_ref);
    if (thrown != nullptr) {
        env->Throw(static_cast<jthrowable>(env->NewLocalRef(thrown)));
        env->DeleteGlobalRef(thrown);
        return nullptr;
    }
    jobject local = env->NewLocalRef(made);
    env->DeleteGlobalRef(made);
    return local;
}
