// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// The shape of a modded game (PvZ TV Touch): an engine without a Java_* name
// (TB32_ENGINE), which the game loads first, and the mod's own library
// (TB32_MOD), whose constructor looks for the engine to hook it.
// tests/property/library_order.cpp packs and loads them.
#include <dlfcn.h>
#include <jni.h>
#include <stddef.h>

#ifdef TB32_ENGINE

int engine_frame(void) { return 60; }

#else

static int g_found;

__attribute__((constructor)) static void hook(void) {
    g_found = dlopen("libtb32_engine.so", RTLD_NOW | RTLD_NOLOAD) != NULL;
}

JNIEXPORT jint JNICALL Java_dev_armbat_test_Mod_found(JNIEnv* env, jclass type) {
    (void)env;
    (void)type;
    return g_found;
}

#endif
