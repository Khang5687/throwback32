// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// The library tb32-guest-file loads by path from a folder outside any
// archive, the way Facebook's SoLoader System.loads the libraries it unpacks
// from its superpack. It needs libtb32_sysload_dep.so, which sits next to it
// in that folder and nowhere else, so the load only works when the container
// resolves a DT_NEEDED name from the file's own folder.
//
// value() answers the dependency's 41 plus one once JNI_OnLoad has run: 41
// before the entry, 42 after it.
#include <jni.h>

int sysload_dep_value(void);

static int g_on_load_ran;

JNIEXPORT jint JNI_OnLoad(JavaVM* vm, void* reserved) {
    (void)vm;
    (void)reserved;
    g_on_load_ran = 1;
    return JNI_VERSION_1_6;
}

JNIEXPORT jint JNICALL Java_dev_armbat_test_SysLoad_value(JNIEnv* env, jclass type) {
    (void)env;
    (void)type;
    return sysload_dep_value() + g_on_load_ran;
}
