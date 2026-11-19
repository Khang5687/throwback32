// Throwback32 file, GPL-3.0-or-later; see LICENSE.
// Host build only: glibc has no fdsan; owner tags are kept in a table
// (runtime/host/host_android.cpp) so the runtime's tagging runs as on a device.
#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum android_fdsan_owner_type {
    ANDROID_FDSAN_OWNER_TYPE_GENERIC_00 = 0,
};

uint64_t android_fdsan_create_owner_tag(enum android_fdsan_owner_type type, uint64_t tag);
void android_fdsan_exchange_owner_tag(int fd, uint64_t expected_tag, uint64_t new_tag);
uint64_t android_fdsan_get_owner_tag(int fd);

#ifdef __cplusplus
}
#endif
