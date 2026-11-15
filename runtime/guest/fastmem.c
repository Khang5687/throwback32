// Throwback32: memcpy, memmove, memset, memcmp and strlen done by the host.
// GPL-3, see COPYING.
//
// The library is marked global (-z global) and opened before the application's
// libraries, so their imports of these names bind here instead of to bionic.
// Short calls go straight to bionic's own function (a trap costs more than a
// short copy); long ones trap to runtime/src/hle/fast_calls.cpp. When the host
// answers "not handled" (unmapped memory, overlapping memcpy) bionic's function
// runs, so faults and corner cases are the ones the guest always had.
//
// Built in ARM state with -fno-builtin: the trap needs a 24-bit SVC immediate,
// and the fallback loops must not be turned back into calls to these names.

#include <dlfcn.h>
#include <stddef.h>

// Calls shorter than this many bytes stay in the guest.
#define TB32_MIN_BYTES 256u
// strlen looks at this many bytes in the guest before it asks the host.
#define TB32_STRLEN_PREFIX 64u

typedef void* (*copy_fn)(void*, const void*, size_t);
typedef void* (*set_fn)(void*, int, size_t);
typedef int (*compare_fn)(const void*, const void*, size_t);
typedef size_t (*length_fn)(const char*);

static copy_fn bionic_memcpy;
static copy_fn bionic_memmove;
static set_fn bionic_memset;
static compare_fn bionic_memcmp;
static length_fn bionic_strlen;

// SVC 0xFFFE: "run the HLE function whose name r12 points at". r0..r3 carry
// the arguments in and the answer out.
static unsigned long long tb32_trap(const char* name, unsigned a0, unsigned a1, unsigned a2) {
#if defined(__arm__)
    register unsigned r0 __asm__("r0") = a0;
    register unsigned r1 __asm__("r1") = a1;
    register unsigned r2 __asm__("r2") = a2;
    register unsigned r3 __asm__("r3") = 0;
    register const char* r12 __asm__("r12") = name;
    __asm__ volatile("svc #0xfffe"
                     : "+r"(r0), "+r"(r1), "+r"(r2), "+r"(r3), "+r"(r12)
                     :
                     : "memory", "cc");
    return ((unsigned long long)r1 << 32) | r0;
#else
    (void)name;
    (void)a0;
    (void)a1;
    (void)a2;
    return 0;
#endif
}

__attribute__((constructor)) static void tb32_fastmem_init(void) {
    void* libc = dlopen("libc.so", RTLD_NOW);
    if (libc == NULL) {
        return;
    }
    bionic_memcpy = (copy_fn)dlsym(libc, "memcpy");
    bionic_memmove = (copy_fn)dlsym(libc, "memmove");
    bionic_memset = (set_fn)dlsym(libc, "memset");
    bionic_memcmp = (compare_fn)dlsym(libc, "memcmp");
    bionic_strlen = (length_fn)dlsym(libc, "strlen");
}

// Byte loops for the moment before the constructor ran; nothing else uses them.
static void* plain_copy(void* destination, const void* source, size_t length) {
    unsigned char* to = (unsigned char*)destination;
    const unsigned char* from = (const unsigned char*)source;
    if (to < from) {
        for (size_t i = 0; i < length; ++i) to[i] = from[i];
    } else {
        for (size_t i = length; i > 0; --i) to[i - 1] = from[i - 1];
    }
    return destination;
}

void* memcpy(void* destination, const void* source, size_t length) {
    if (length >= TB32_MIN_BYTES &&
        (unsigned)tb32_trap("tb32_memcpy", (unsigned)destination, (unsigned)source, length) != 0) {
        return destination;
    }
    return bionic_memcpy != NULL ? bionic_memcpy(destination, source, length)
                                 : plain_copy(destination, source, length);
}

void* memmove(void* destination, const void* source, size_t length) {
    if (length >= TB32_MIN_BYTES &&
        (unsigned)tb32_trap("tb32_memmove", (unsigned)destination, (unsigned)source, length) != 0) {
        return destination;
    }
    return bionic_memmove != NULL ? bionic_memmove(destination, source, length)
                                  : plain_copy(destination, source, length);
}

void* memset(void* destination, int value, size_t length) {
    if (length >= TB32_MIN_BYTES &&
        (unsigned)tb32_trap("tb32_memset", (unsigned)destination, (unsigned)value, length) != 0) {
        return destination;
    }
    if (bionic_memset != NULL) {
        return bionic_memset(destination, value, length);
    }
    unsigned char* to = (unsigned char*)destination;
    for (size_t i = 0; i < length; ++i) to[i] = (unsigned char)value;
    return destination;
}

int memcmp(const void* left, const void* right, size_t length) {
    if (length >= TB32_MIN_BYTES) {
        const unsigned long long answer =
            tb32_trap("tb32_memcmp", (unsigned)left, (unsigned)right, length);
        if ((unsigned)(answer >> 32) != 0) {
            return (int)(unsigned)answer;
        }
    }
    if (bionic_memcmp != NULL) {
        return bionic_memcmp(left, right, length);
    }
    const unsigned char* a = (const unsigned char*)left;
    const unsigned char* b = (const unsigned char*)right;
    for (size_t i = 0; i < length; ++i) {
        if (a[i] != b[i]) return (int)a[i] - (int)b[i];
    }
    return 0;
}

// Aligned words of a string; may_alias because the bytes are chars.
typedef unsigned __attribute__((may_alias)) string_word;

size_t strlen(const char* text) {
    // Most strings are short: find the terminator here when it is close. Bytes
    // up to the first word boundary, then whole aligned words (an aligned word
    // never crosses a page, so reading past the terminator inside it is safe).
    const unsigned char* cursor = (const unsigned char*)text;
    while (((unsigned)cursor & 3u) != 0) {
        if (*cursor == '\0') return (size_t)(cursor - (const unsigned char*)text);
        ++cursor;
    }
    const string_word* word = (const string_word*)cursor;
    const string_word* const prefix_end = word + TB32_STRLEN_PREFIX / 4u;
    for (; word < prefix_end; ++word) {
        const unsigned value = *word;
        if (((value - 0x01010101u) & ~value & 0x80808080u) != 0) {
            const unsigned char* byte = (const unsigned char*)word;
            while (*byte != '\0') ++byte;
            return (size_t)(byte - (const unsigned char*)text);
        }
    }
    const size_t scanned = (size_t)((const char*)word - text);
    const unsigned long long answer = tb32_trap("tb32_strlen", (unsigned)word, 0, 0);
    if ((unsigned)(answer >> 32) != 0) {
        return scanned + (unsigned)answer;
    }
    if (bionic_strlen != NULL) {
        return bionic_strlen(text);
    }
    size_t i = scanned;
    while (text[i] != '\0') ++i;
    return i;
}
