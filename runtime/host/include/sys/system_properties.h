// Throwback32 file, GPL-3.0-or-later; see LICENSE.
// Host build only: the property calls the runtime makes, with bionic's names
// and signatures. runtime/host/host_android.cpp answers them from a small
// fixed table of the properties a device would have.
#pragma once

#include <stdint.h>

#define PROP_VALUE_MAX 92
#define PROP_NAME_MAX 32

#ifdef __cplusplus
extern "C" {
#endif

typedef struct prop_info prop_info;

const prop_info* __system_property_find(const char* name);
void __system_property_read_callback(const prop_info* pi,
                                     void (*callback)(void* cookie, const char* name,
                                                      const char* value, uint32_t serial),
                                     void* cookie);
int __system_property_foreach(void (*callback)(const prop_info* pi, void* cookie), void* cookie);
int __system_property_get(const char* name, char* value);
uint32_t __system_property_serial(const prop_info* pi);

#ifdef __cplusplus
}
#endif
