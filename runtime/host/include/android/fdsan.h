// Throwback32 file, GPL-3; see COPYING.
// Host build only: glibc has no fdsan, so no descriptor has an owner tag
// (runtime/host/host_android.cpp).
#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

uint64_t android_fdsan_get_owner_tag(int fd);

#ifdef __cplusplus
}
#endif
