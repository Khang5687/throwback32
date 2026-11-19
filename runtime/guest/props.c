// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// System properties for the guest, answered by the host.
//
// The guest's libc is Android 7's. Its property code opens /property_contexts
// before anything else, and an Android 8+ phone keeps that file elsewhere, so
// there the guest's own __system_property_get answers every name with "". It
// also lacks __system_property_read_callback (API 26), which newer libraries
// import (Swappy's libswappywrapper.so does not load without it).
//
// This library is mapped into the global symbol group before the application,
// so the application's property calls land here. Each call asks the host
// through one private trap, and the host's own bionic answers: the values a
// normal app on this phone reads, read-only. The ABI properties are the one
// exception, answered as the 32-bit device the guest runs on (see the host side,
// guest_kernel.cpp).
//
// A prop_info here has bionic's layout (serial, 92 value bytes, then the name),
// so a prop_info the guest's libc hands out (its foreach) works with these
// functions too: they only read the name at offset 96 and ask the host.

#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define TB32_PROP_VALUE_MAX 92
#define TB32_PROP_NAME_MAX 32
#define TB32_LONG_VALUE_MAX 4096

// Armbat's private syscall range (see guest_kernel.cpp).
#define ARMBAT_SVC_PROPERTY (0x0f0000u + 0x102u)
#define TB32_PROPERTY_GET 0   // the value __system_property_get gives (< 92 bytes)
#define TB32_PROPERTY_FULL 1  // the whole value, as read_callback gives it

typedef struct prop_info {
    uint32_t serial;
    char value[TB32_PROP_VALUE_MAX];
    char name[];
} prop_info;

typedef struct prop_node {
    struct prop_node* next;
    prop_info info;  // last: the name follows it
} prop_node;

// The answer the host writes: the serial, then the value and its NUL.
typedef struct {
    uint32_t serial;
    char value[TB32_LONG_VALUE_MAX];
} prop_answer;

#if defined(__arm__)
static long armbat_property(const char* name, void* answer, unsigned long capacity,
                            unsigned long mode) {
    register long r0 __asm__("r0") = (long)name;
    register long r1 __asm__("r1") = (long)answer;
    register long r2 __asm__("r2") = (long)capacity;
    register long r3 __asm__("r3") = (long)mode;
    register long r7 __asm__("r7") = (long)ARMBAT_SVC_PROPERTY;
    __asm__ volatile("svc #0" : "+r"(r0) : "r"(r1), "r"(r2), "r"(r3), "r"(r7) : "memory");
    return r0;
}
#else
static long armbat_property(const char* name, void* answer, unsigned long capacity,
                            unsigned long mode) {
    (void)name;
    (void)answer;
    (void)capacity;
    (void)mode;
    return -1;
}
#endif

// The value's length, or -1 when the host has no such property.
static long ask(const char* name, prop_answer* answer, unsigned long mode) {
    const long length = armbat_property(name, answer, sizeof(*answer), mode);
    if (length < 0) {
        answer->serial = 0;
        answer->value[0] = '\0';
        return -1;
    }
    return length;
}

static pthread_mutex_t found_lock = PTHREAD_MUTEX_INITIALIZER;
static prop_node* found;

// The same prop_info for the same name, as bionic gives: callers keep it.
__attribute__((visibility("default"))) const prop_info* __system_property_find(const char* name) {
    if (name == NULL) {
        return NULL;
    }
    pthread_mutex_lock(&found_lock);
    for (prop_node* node = found; node != NULL; node = node->next) {
        if (strcmp(node->info.name, name) == 0) {
            pthread_mutex_unlock(&found_lock);
            return &node->info;
        }
    }
    pthread_mutex_unlock(&found_lock);

    prop_answer answer;
    if (ask(name, &answer, TB32_PROPERTY_GET) < 0) {
        return NULL;  // not cached: a property may appear later
    }
    const size_t name_size = strlen(name) + 1;
    prop_node* node = malloc(sizeof(prop_node) + name_size);
    if (node == NULL) {
        return NULL;
    }
    node->info.serial = answer.serial;
    memcpy(node->info.value, answer.value, TB32_PROP_VALUE_MAX);
    node->info.value[TB32_PROP_VALUE_MAX - 1] = '\0';
    memcpy(node->info.name, name, name_size);

    pthread_mutex_lock(&found_lock);
    for (prop_node* other = found; other != NULL; other = other->next) {
        if (strcmp(other->info.name, name) == 0) {  // another thread was first
            pthread_mutex_unlock(&found_lock);
            free(node);
            return &other->info;
        }
    }
    node->next = found;
    found = node;
    pthread_mutex_unlock(&found_lock);
    return &node->info;
}

__attribute__((visibility("default"))) int __system_property_get(const char* name, char* value) {
    prop_answer answer;
    const long length = name != NULL ? ask(name, &answer, TB32_PROPERTY_GET) : -1;
    if (length < 0) {
        value[0] = '\0';
        return 0;
    }
    memcpy(value, answer.value, (size_t)length + 1);
    return (int)length;
}

__attribute__((visibility("default"))) int __system_property_read(const prop_info* pi, char* name,
                                                                  char* value) {
    prop_answer answer;
    const long length = ask(pi->name, &answer, TB32_PROPERTY_GET);
    if (name != NULL) {
        strncpy(name, pi->name, TB32_PROP_NAME_MAX - 1);
        name[TB32_PROP_NAME_MAX - 1] = '\0';
    }
    if (length < 0) {
        value[0] = '\0';
        return 0;
    }
    memcpy(value, answer.value, (size_t)length + 1);
    return (int)length;
}

__attribute__((visibility("default"))) void __system_property_read_callback(
    const prop_info* pi,
    void (*callback)(void* cookie, const char* name, const char* value, uint32_t serial),
    void* cookie) {
    prop_answer answer;
    ask(pi->name, &answer, TB32_PROPERTY_FULL);
    callback(cookie, pi->name, answer.value, answer.serial);
}

__attribute__((visibility("default"))) uint32_t __system_property_serial(const prop_info* pi) {
    prop_answer answer;
    ask(pi->name, &answer, TB32_PROPERTY_GET);
    return answer.serial;
}
