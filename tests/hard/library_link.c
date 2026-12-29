// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// The shape of Unity 4's libmain.so: it opens the engine through the path the
// game's Java side hands it, <data folder>/lib/<library>.
// tests/property/library_order.cpp packs and calls it. It is a native activity
// too, which keeps the folders it is given.
#include <android/native_activity.h>
#include <dlfcn.h>
#include <stdint.h>

uint32_t link_open(const char* path) { return (uint32_t)(uintptr_t)dlopen(path, RTLD_NOW); }

static ANativeActivity* g_activity;

void link_activity(ANativeActivity* activity, void* saved, size_t size) {
    (void)saved;
    (void)size;
    g_activity = activity;
}

const char* link_folder(int external) {
    return external ? g_activity->externalDataPath : g_activity->internalDataPath;
}
