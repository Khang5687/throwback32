// Throwback32 file, GPL-3.0-or-later; see LICENSE.
#include <jni.h>

#include <mutex>
#include <string>

#include "armbat/linked_files.h"
#include "armbat/log.h"

// LinkedFiles.kt: links of `records` are files of `folder` from now on, for
// the guest and for this process's Java code.
extern "C" JNIEXPORT void JNICALL
Java_dev_armbat_LinkedFiles_use(JNIEnv* env, jobject /*self*/, jstring folder, jstring records) {
    const char* const folder_chars = env->GetStringUTFChars(folder, nullptr);
    const char* const records_chars = env->GetStringUTFChars(records, nullptr);
    if (folder_chars != nullptr && records_chars != nullptr) {
        static std::once_flag hooked;
        std::call_once(hooked, [] {
            ARMBAT_LOG_INFO("Armbat", "linked files: %d calls of Android's Java libraries changed",
                            armbat::linked_files::HookPlatform());
        });
        armbat::linked_files::Use(folder_chars, records_chars);
    }
    if (folder_chars != nullptr) {
        env->ReleaseStringUTFChars(folder, folder_chars);
    }
    if (records_chars != nullptr) {
        env->ReleaseStringUTFChars(records, records_chars);
    }
}
