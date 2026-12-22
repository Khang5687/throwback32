// Throwback32: memcpy, memmove, memset (and the __aeabi_ names compilers give
// those three), memcmp and strlen, fast under the JIT.
// GPL-3.0-or-later, see LICENSE.
//
// The library is marked global (-z global) and opened before the application's
// libraries, so their imports of these names bind here instead of to bionic.
// Each call takes one of three paths by length:
//
//   - short (below TB32_INLINE_BYTES; memcpy below its trap length):
//     done right here with word loads and stores, or 32 bytes at a time through
//     NEON, whose D registers the JIT moves with one 64-bit load or store each.
//     Handing it on to bionic would cost a second call through a pointer, which
//     the phone measured at ~25% of a 16-64 byte call;
//   - middle: bionic's own function, through the pointer the constructor found;
//   - long (from the per-function TB32_*_TRAP length): a trap to
//     runtime/src/hle/fast_calls.cpp, which works on the arena directly. A
//     trap costs about as much as bionic's translated code moving a few hundred
//     bytes, so each threshold sits where the phone measured the trap to win.
//
// Results are the ones bionic's ARMv7 functions give: memcmp returns the
// difference of the first differing bytes, as theirs does. Where only bionic's
// own code knows the answer -- memcpy with overlapping ranges, whose result is
// its copy order -- or where the host answers "not handled" (unmapped memory),
// bionic's function runs.
//
// Built in ARM state with -fno-builtin: the trap needs a 24-bit SVC immediate,
// and the loops must not be turned back into calls to these names.

#include <arm_neon.h>
#include <dlfcn.h>
#include <stddef.h>
#include <stdint.h>

// Calls shorter than this many bytes are done here.
#define TB32_INLINE_BYTES 64u
// Calls this long or longer go to the host. Below them, bionic.
#define TB32_MEMCPY_TRAP 1024u
// bionic's ARMv7 memmove is ~4 ns a byte under the JIT (a byte loop), so this
// one never hands a call to it below the trap: shorter calls are done here.
#define TB32_MEMMOVE_TRAP 128u
#define TB32_MEMSET_TRAP 2048u
#define TB32_MEMCMP_TRAP 512u
// strlen looks at this many bytes in the guest before it asks the host.
#define TB32_STRLEN_PREFIX 512u

typedef void* (*copy_fn)(void*, const void*, size_t);
typedef void* (*set_fn)(void*, int, size_t);
typedef int (*compare_fn)(const void*, const void*, size_t);
typedef size_t (*length_fn)(const char*);

static copy_fn bionic_memcpy;
static copy_fn bionic_memmove;
static set_fn bionic_memset;
static compare_fn bionic_memcmp;
static length_fn bionic_strlen;

// A word at any address: ARMv7 user space allows unaligned LDR/STR, and the
// JIT maps them to plain host loads. may_alias because the bytes are anything.
typedef unsigned __attribute__((aligned(1), may_alias)) any_word;
// Aligned words of a string.
typedef unsigned __attribute__((may_alias)) string_word;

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

static int overlaps(const void* a, const void* b, size_t length) {
    const uintptr_t left = (uintptr_t)a;
    const uintptr_t right = (uintptr_t)b;
    return left - right < length || right - left < length;
}

// Front to back. Each group is read whole before it is written, so this is
// also a correct memmove when the destination is below the source.
static void copy_up(unsigned char* to, const unsigned char* from, size_t length) {
    while (length >= 16) {
        const unsigned a = *(const any_word*)from;
        const unsigned b = *(const any_word*)(from + 4);
        const unsigned c = *(const any_word*)(from + 8);
        const unsigned d = *(const any_word*)(from + 12);
        *(any_word*)to = a;
        *(any_word*)(to + 4) = b;
        *(any_word*)(to + 8) = c;
        *(any_word*)(to + 12) = d;
        to += 16;
        from += 16;
        length -= 16;
    }
    while (length >= 4) {
        *(any_word*)to = *(const any_word*)from;
        to += 4;
        from += 4;
        length -= 4;
    }
    while (length != 0) {
        *to++ = *from++;
        --length;
    }
}

// Back to front: memmove when the destination is above the source.
static void copy_down(unsigned char* to, const unsigned char* from, size_t length) {
    to += length;
    from += length;
    while (length >= 16) {
        to -= 16;
        from -= 16;
        const unsigned a = *(const any_word*)from;
        const unsigned b = *(const any_word*)(from + 4);
        const unsigned c = *(const any_word*)(from + 8);
        const unsigned d = *(const any_word*)(from + 12);
        *(any_word*)(to + 12) = d;
        *(any_word*)(to + 8) = c;
        *(any_word*)(to + 4) = b;
        *(any_word*)to = a;
        length -= 16;
    }
    while (length >= 4) {
        to -= 4;
        from -= 4;
        *(any_word*)to = *(const any_word*)from;
        length -= 4;
    }
    while (length != 0) {
        *--to = *--from;
        --length;
    }
}

static void move_bytes(void* destination, const void* source, size_t length) {
    unsigned char* to = (unsigned char*)destination;
    const unsigned char* from = (const unsigned char*)source;
    if ((uintptr_t)to - (uintptr_t)from < length) {
        copy_down(to, from, length);
    } else {
        copy_up(to, from, length);
    }
}

// memcpy below TB32_MEMCPY_TRAP. Few branches rather than few bytes: a
// taken branch ends a translated block. Up to 64 bytes are loaded whole, from
// both ends, before the first store. False when a longer copy overlaps.
static int copy_short(unsigned char* to, const unsigned char* from, size_t length) {
    if (length >= 32) {
        uint8x16_t a = vld1q_u8(from);
        uint8x16_t b = vld1q_u8(from + 16);
        const uint8x16_t c = vld1q_u8(from + length - 32);
        const uint8x16_t d = vld1q_u8(from + length - 16);
        if (length > 64) {
            if (overlaps(to, from, length)) {
                return 0;
            }
            unsigned char* const last = to + length - 32;
            do {
                vst1q_u8(to, a);
                vst1q_u8(to + 16, b);
                to += 32;
                from += 32;
                a = vld1q_u8(from);
                b = vld1q_u8(from + 16);
            } while (to + 32 < last);
            vst1q_u8(to, a);
            vst1q_u8(to + 16, b);
            vst1q_u8(last, c);
            vst1q_u8(last + 16, d);
            return 1;
        }
        vst1q_u8(to, a);
        vst1q_u8(to + 16, b);
        vst1q_u8(to + length - 32, c);
        vst1q_u8(to + length - 16, d);
    } else if (length >= 16) {
        const uint8x16_t a = vld1q_u8(from);
        const uint8x16_t b = vld1q_u8(from + length - 16);
        vst1q_u8(to, a);
        vst1q_u8(to + length - 16, b);
    } else if (length >= 8) {
        const uint8x8_t a = vld1_u8(from);
        const uint8x8_t b = vld1_u8(from + length - 8);
        vst1_u8(to, a);
        vst1_u8(to + length - 8, b);
    } else if (length >= 4) {
        const unsigned a = *(const any_word*)from;
        const unsigned b = *(const any_word*)(from + length - 4);
        *(any_word*)to = a;
        *(any_word*)(to + length - 4) = b;
    } else if (length != 0) {
        const unsigned char a = from[0];
        const unsigned char b = from[length / 2];
        const unsigned char c = from[length - 1];
        to[0] = a;
        to[length / 2] = b;
        to[length - 1] = c;
    }
    return 1;
}

void* memcpy(void* destination, const void* source, size_t length) {
    if (length < TB32_MEMCPY_TRAP &&
        copy_short((unsigned char*)destination, (const unsigned char*)source, length)) {
        return destination;
    }
    if (length >= TB32_MEMCPY_TRAP &&
        (unsigned)tb32_trap("tb32_memcpy", (unsigned)destination, (unsigned)source, length) != 0) {
        return destination;
    }
    if (bionic_memcpy != NULL) {
        return bionic_memcpy(destination, source, length);
    }
    move_bytes(destination, source, length);
    return destination;
}

void* memmove(void* destination, const void* source, size_t length) {
    if (length < TB32_MEMMOVE_TRAP) {
        move_bytes(destination, source, length);
        return destination;
    }
    if (length >= TB32_MEMMOVE_TRAP &&
        (unsigned)tb32_trap("tb32_memmove", (unsigned)destination, (unsigned)source, length) != 0) {
        return destination;
    }
    if (bionic_memmove != NULL) {
        return bionic_memmove(destination, source, length);
    }
    move_bytes(destination, source, length);
    return destination;
}

static void fill(unsigned char* to, unsigned char value, size_t length) {
    const unsigned word = value * 0x01010101u;
    while (length >= 16) {
        *(any_word*)to = word;
        *(any_word*)(to + 4) = word;
        *(any_word*)(to + 8) = word;
        *(any_word*)(to + 12) = word;
        to += 16;
        length -= 16;
    }
    while (length >= 4) {
        *(any_word*)to = word;
        to += 4;
        length -= 4;
    }
    while (length != 0) {
        *to++ = value;
        --length;
    }
}

void* memset(void* destination, int value, size_t length) {
    if (length < TB32_INLINE_BYTES) {
        fill((unsigned char*)destination, (unsigned char)value, length);
        return destination;
    }
    if (length >= TB32_MEMSET_TRAP &&
        (unsigned)tb32_trap("tb32_memset", (unsigned)destination, (unsigned)value, length) != 0) {
        return destination;
    }
    if (bionic_memset != NULL) {
        return bionic_memset(destination, value, length);
    }
    fill((unsigned char*)destination, (unsigned char)value, length);
    return destination;
}

// The ARM run-time ABI's names for the same work. A compiler writes a struct
// copy or an array's clearing as one of these, not as memcpy or memset, and a
// library that imports them (newer NDKs link in their own, which call memcpy)
// ran bionic's code each time: one 3868-byte struct copy was a tenth of the
// time VLC's scan spent on the largest system font. The 4 and 8 variants promise aligned pointers, which
// nothing here needs. memset takes the length second.
#define TB32_EABI(name, target) \
    void* name(void* to, const void* from, size_t length) __attribute__((alias(#target)))
TB32_EABI(__aeabi_memcpy, memcpy);
TB32_EABI(__aeabi_memcpy4, memcpy);
TB32_EABI(__aeabi_memcpy8, memcpy);
TB32_EABI(__aeabi_memmove, memmove);
TB32_EABI(__aeabi_memmove4, memmove);
TB32_EABI(__aeabi_memmove8, memmove);

void __aeabi_memset(void* destination, size_t length, int value) {
    memset(destination, value, length);
}
void __aeabi_memset4(void* destination, size_t length, int value)
    __attribute__((alias("__aeabi_memset")));
void __aeabi_memset8(void* destination, size_t length, int value)
    __attribute__((alias("__aeabi_memset")));

void __aeabi_memclr(void* destination, size_t length) {
    memset(destination, 0, length);
}
void __aeabi_memclr4(void* destination, size_t length) __attribute__((alias("__aeabi_memclr")));
void __aeabi_memclr8(void* destination, size_t length) __attribute__((alias("__aeabi_memclr")));

static int compare_bytes(const unsigned char* a, const unsigned char* b, size_t length) {
    while (length >= 4) {
        if (*(const any_word*)a != *(const any_word*)b) {
            break;
        }
        a += 4;
        b += 4;
        length -= 4;
    }
    for (size_t i = 0; i < length; ++i) {
        if (a[i] != b[i]) return (int)a[i] - (int)b[i];
    }
    return 0;
}

int memcmp(const void* left, const void* right, size_t length) {
    if (length < TB32_INLINE_BYTES) {
        return compare_bytes((const unsigned char*)left, (const unsigned char*)right, length);
    }
    if (length >= TB32_MEMCMP_TRAP) {
        const unsigned long long answer =
            tb32_trap("tb32_memcmp", (unsigned)left, (unsigned)right, length);
        if ((unsigned)(answer >> 32) != 0) {
            return (int)(unsigned)answer;
        }
    }
    if (bionic_memcmp != NULL) {
        return bionic_memcmp(left, right, length);
    }
    return compare_bytes((const unsigned char*)left, (const unsigned char*)right, length);
}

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
