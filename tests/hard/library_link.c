// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// The shape of Unity 4's libmain.so: it opens the engine through the path the
// game's Java side hands it, <data folder>/lib/<library>.
// tests/property/library_order.cpp packs and calls it.
#include <dlfcn.h>
#include <stdint.h>

uint32_t link_open(const char* path) { return (uint32_t)(uintptr_t)dlopen(path, RTLD_NOW); }
