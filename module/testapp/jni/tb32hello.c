// Throwback32 file, GPL-3.0-or-later; see LICENSE.
// ARMv7 test library: one JNI method and a JNI_OnLoad, built for armeabi-v7a only.
#include <jni.h>
#include <stdio.h>

static int g_on_load = 0;

JNIEXPORT jint JNI_OnLoad(JavaVM* vm, void* reserved) {
    (void)vm;
    (void)reserved;
    g_on_load = 1;
    return JNI_VERSION_1_6;
}

JNIEXPORT jstring JNICALL Java_dev_throwback32_nbtest_MainActivity_hello(JNIEnv* env, jclass clazz, jint a,
                                                                         jint b) {
    (void)clazz;
    char text[96];
    snprintf(text, sizeof(text), "sum=%d arch=%d onload=%d ptr=%d", a + b, __ARM_ARCH, g_on_load,
             (int)sizeof(void*));
    return (*env)->NewStringUTF(env, text);
}
