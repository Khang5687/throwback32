// Throwback32: memcpy, memmove, memset (and the __aeabi_ names compilers give
// those three), memcmp and strlen, fast under the JIT.
// GPL-3.0-or-later, see LICENSE.
//
// The library is marked global (-z global) and opened before the application's
// libraries, so their imports of these names bind here instead of to bionic.
// Each call takes one of three paths by length:
//
//   - below the per-function TB32_*_TRAP length: done right here through NEON,
//     whose registers the JIT moves with one load or store each: q8 to q15 whole
//     (the compiler takes those first), the others in halves. bionic's own code
//     walks words or bytes and would cost a second call through a pointer;
//   - from that length: a trap to runtime/src/hle/fast_calls.cpp, which works
//     on the arena directly;
//   - bionic's own function, through the pointer the constructor found, where
//     neither will do (next paragraph).
//
// Results are the ones bionic's ARMv7 functions give: memcmp returns the
// difference of the first differing bytes, as theirs does. Where only bionic's
// own code knows the answer -- memcpy with overlapping ranges, whose result is
// its copy order -- or where the host answers "not handled" (unmapped memory),
// bionic's function runs. memcmp and strlen never read a page bionic's would
// not have read: a program may pass a length past the end of its memory when it
// knows that the bytes differ earlier.
//
// Built in ARM state with -fno-builtin: the trap needs a 24-bit SVC immediate,
// and the loops must not be turned back into calls to these names.

#include <arm_neon.h>
#include <dlfcn.h>
#include <stddef.h>
#include <stdint.h>

// Calls this long or longer go to the host.
#define TB32_MEMCPY_TRAP 2048u
#define TB32_MEMMOVE_TRAP 2048u
#define TB32_MEMSET_TRAP 2048u
#define TB32_MEMCMP_TRAP 512u
// memcmp from 16 bytes to this length stays here when both ranges are on one
// page each; the trap is for the ones that are not.
#define TB32_MEMCMP_BLOCKS 2048u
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

// Whether two ranges of `length` bytes, below 2^31, share one. The distance is
// |a - b|, in assembly because the compiler writes that with a conditional
// instruction: a translated block of its own.
static int overlaps(const void* a, const void* b, size_t length) {
    size_t distance;
    size_t flipped;
    __asm__(
        "sub %[distance], %[a], %[b]\n"
        "eor %[flipped], %[distance], %[distance], asr #31\n"
        "sub %[distance], %[flipped], %[distance], asr #31\n"
        : [distance] "=&r"(distance), [flipped] "=&r"(flipped)
        : [a] "r"(a), [b] "r"(b));
    return distance < length;
}

// Up to 64 bytes: all loaded, from both ends, before the first store, so the
// ranges may overlap. Few branches rather than few bytes: a taken branch ends a
// translated block.
static inline __attribute__((always_inline)) void copy_small(unsigned char* to, const unsigned char* from, size_t length) {
    if (length >= 32) {
        const uint8x16_t a = vld1q_u8(from);
        const uint8x16_t b = vld1q_u8(from + 16);
        const uint8x16_t c = vld1q_u8(from + length - 32);
        const uint8x16_t d = vld1q_u8(from + length - 16);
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
        const unsigned char c = (from + length)[-1];
        to[0] = a;
        to[length / 2] = b;
        (to + length)[-1] = c;
    }
}

// The next three are assembly for its registers: the compiler moves them about
// before a VST1 of four, and claims an alignment nobody promised.
#define TB32_BLOCK_REGISTERS                                                                  \
    "d16", "d17", "d18", "d19", "d20", "d21", "d22", "d23", "d24", "d25", "d26", "d27", "d28", \
        "d29", "d30", "d31", "cc", "memory"

// 65 to 128 bytes: also all loaded before the first store.
static inline __attribute__((always_inline)) void copy_middle(unsigned char* to, const unsigned char* from,
                                                              size_t length) {
    const unsigned char* from_last;
    __asm__ volatile(
        "sub    %[length], %[length], #64\n"
        "add    %[from_last], %[from], %[length]\n"
        "add    %[length], %[to], %[length]\n"  // the last 64 bytes of `to`
        "vld1.8 {d16-d19}, [%[from]]!\n"
        "vld1.8 {d20-d23}, [%[from]]\n"
        "vld1.8 {d24-d27}, [%[from_last]]!\n"
        "vld1.8 {d28-d31}, [%[from_last]]\n"
        "vst1.8 {d16-d19}, [%[to]]!\n"
        "vst1.8 {d20-d23}, [%[to]]\n"
        "vst1.8 {d24-d27}, [%[length]]!\n"
        "vst1.8 {d28-d31}, [%[length]]\n"
        : [to] "+r"(to), [from] "+r"(from), [length] "+r"(length), [from_last] "=&r"(from_last)
        :
        : TB32_BLOCK_REGISTERS);
}

// More than 128 bytes, front to back. The last 64 bytes are loaded first and
// stored last, and each group is loaded before the one ahead of it is stored,
// so this is also a correct memmove when the destination is below the source.
static inline __attribute__((always_inline)) void copy_up(unsigned char* to, const unsigned char* from,
                                                          size_t length) {
    const unsigned char* from_last;
    __asm__ volatile(
        "sub    %[length], %[length], #64\n"
        "add    %[from_last], %[from], %[length]\n"
        "add    %[length], %[to], %[length]\n"  // the last 64 bytes of `to`
        "vld1.8 {d16-d19}, [%[from_last]]!\n"
        "vld1.8 {d20-d23}, [%[from_last]]\n"
        "1:\n"
        "vld1.8 {d24-d27}, [%[from]]!\n"
        "vld1.8 {d28-d31}, [%[from]]!\n"
        "vst1.8 {d24-d27}, [%[to]]!\n"
        "vst1.8 {d28-d31}, [%[to]]!\n"
        "cmp    %[to], %[length]\n"
        "blo    1b\n"
        "vst1.8 {d16-d19}, [%[length]]!\n"
        "vst1.8 {d20-d23}, [%[length]]\n"
        : [to] "+r"(to), [from] "+r"(from), [length] "+r"(length), [from_last] "=&r"(from_last)
        :
        : TB32_BLOCK_REGISTERS);
}

// The same from the back: memmove when the destination is above the source. The
// first 64 bytes are loaded first and stored last.
static inline __attribute__((always_inline)) void copy_down(unsigned char* to, const unsigned char* from,
                                                            size_t length) {
    const unsigned char* from_block;
    __asm__ volatile(
        "sub    %[length], %[length], #64\n"
        "add    %[from_block], %[from], %[length]\n"
        "add    %[length], %[to], %[length]\n"  // the block of `to` that is next
        "vld1.8 {d16-d19}, [%[from]]!\n"
        "vld1.8 {d20-d23}, [%[from]]\n"
        "1:\n"
        "vld1.8 {d24-d27}, [%[from_block]]!\n"
        "vld1.8 {d28-d31}, [%[from_block]]\n"
        "sub    %[from_block], %[from_block], #96\n"
        "vst1.8 {d24-d27}, [%[length]]!\n"
        "vst1.8 {d28-d31}, [%[length]]\n"
        "sub    %[length], %[length], #96\n"
        "cmp    %[length], %[to]\n"
        "bhi    1b\n"
        "vst1.8 {d16-d19}, [%[to]]!\n"
        "vst1.8 {d20-d23}, [%[to]]\n"
        : [to] "+r"(to), [from] "+r"(from), [length] "+r"(length), [from_block] "=&r"(from_block)
        :
        : TB32_BLOCK_REGISTERS);
}

static inline __attribute__((always_inline)) void move_bytes(void* destination, const void* source, size_t length) {
    unsigned char* to = (unsigned char*)destination;
    const unsigned char* from = (const unsigned char*)source;
    if (length <= 64) {
        copy_small(to, from, length);
    } else if (length <= 128) {
        copy_middle(to, from, length);
    } else if ((uintptr_t)to - (uintptr_t)from < length) {
        copy_down(to, from, length);
    } else {
        copy_up(to, from, length);
    }
}

// The calls that need another function. Not inline: the registers they save
// would be saved in every short call too.
__attribute__((noinline)) static void* memcpy_far(void* destination, const void* source, size_t length) {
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

__attribute__((noinline)) static void* memmove_far(void* destination, const void* source, size_t length) {
    if ((unsigned)tb32_trap("tb32_memmove", (unsigned)destination, (unsigned)source, length) != 0) {
        return destination;
    }
    if (bionic_memmove != NULL) {
        return bionic_memmove(destination, source, length);
    }
    move_bytes(destination, source, length);
    return destination;
}

void* memcpy(void* destination, const void* source, size_t length) {
    if (length <= 64) {
        copy_small((unsigned char*)destination, (const unsigned char*)source, length);
        return destination;
    }
    if (length >= TB32_MEMCPY_TRAP || overlaps(destination, source, length)) {
        return memcpy_far(destination, source, length);
    }
    if (length <= 128) {
        copy_middle((unsigned char*)destination, (const unsigned char*)source, length);
    } else {
        copy_up((unsigned char*)destination, (const unsigned char*)source, length);
    }
    return destination;
}

void* memmove(void* destination, const void* source, size_t length) {
    if (length <= 64) {
        copy_small((unsigned char*)destination, (const unsigned char*)source, length);
        return destination;
    }
    if (length >= TB32_MEMMOVE_TRAP) {
        return memmove_far(destination, source, length);
    }
    move_bytes(destination, source, length);
    return destination;
}

static void fill(unsigned char* to, unsigned char value, size_t length) {
    if (length >= 16) {
        const uint8x16_t bytes = vdupq_n_u8(value);
        unsigned char* const last = to + length - 16;
        while (to + 16 < last) {
            vst1q_u8(to, bytes);
            vst1q_u8(to + 16, bytes);
            to += 32;
        }
        if (to < last) {
            vst1q_u8(to, bytes);
        }
        vst1q_u8(last, bytes);
    } else if (length >= 4) {
        // Two pairs of words that meet or overlap in the middle.
        const unsigned word = value * 0x01010101u;
        const size_t middle = (length >> 3) << 2;  // 4 from 8 bytes up
        *(any_word*)to = word;
        *(any_word*)(to + middle) = word;
        *(any_word*)(to + length - 4 - middle) = word;
        *(any_word*)(to + length - 4) = word;
    } else if (length != 0) {
        to[0] = value;
        to[length / 2] = value;
        to[length - 1] = value;
    }
}

void* memset(void* destination, int value, size_t length) {
    if (length < TB32_MEMSET_TRAP) {
        fill((unsigned char*)destination, (unsigned char)value, length);
        return destination;
    }
    if ((unsigned)tb32_trap("tb32_memset", (unsigned)destination, (unsigned)value, length) != 0) {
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

// Whether `length` bytes from `at` end on another page.
static int leaves_page(const void* at, size_t length) {
    return ((uintptr_t)at & 4095u) + length > 4096u;
}

// Four bits for each of the 16 bytes, all set where `equal` is set.
static uint64x1_t nibbles(uint8x16_t equal) {
    return vreinterpret_u64_u8(vshrn_n_u16(vreinterpretq_u16_u8(equal), 4));
}

// Whether any bit is set, in one word: a test of two halves costs the
// translated code a merge of the flags.
static int any_bit(uint64x1_t bits) {
    const uint32x2_t words = vreinterpret_u32_u64(bits);
    return vget_lane_u32(vpmax_u32(words, words), 0) != 0;
}

// The first of the 16 bytes whose four bits are set; at least one is.
static size_t first_byte(uint64x1_t bits) {
    const uint32x2_t words = vreinterpret_u32_u64(bits);
    const unsigned low = vget_lane_u32(words, 0);
    return low != 0 ? (size_t)__builtin_ctz(low) / 4u
                    : 8u + (size_t)__builtin_ctz(vget_lane_u32(words, 1)) / 4u;
}

// The answer for 16 bytes: 0, or the difference of the first pair that differs.
static int compare_16(const unsigned char* a, const unsigned char* b) {
    const uint64x1_t differ =
        vreinterpret_u64_u32(vmvn_u32(vreinterpret_u32_u64(nibbles(vceqq_u8(vld1q_u8(a), vld1q_u8(b))))));
    if (!any_bit(differ)) {
        return 0;
    }
    const size_t at = first_byte(differ);
    return (int)a[at] - (int)b[at];
}

static int differ_32(const unsigned char* a, const unsigned char* b) {
    const uint8x16_t bits = vorrq_u8(veorq_u8(vld1q_u8(a), vld1q_u8(b)),
                                     veorq_u8(vld1q_u8(a + 16), vld1q_u8(b + 16)));
    return any_bit(vreinterpret_u64_u8(vorr_u8(vget_low_u8(bits), vget_high_u8(bits))));
}

// 16 bytes or more, both ranges on one page each.
static int compare_blocks(const unsigned char* a, const unsigned char* b, size_t length) {
    size_t half = length - 16;  // where the second 16 bytes start
    if (length >= 32) {
        // Every whole 32 bytes, then the last 32, some of them a second time.
        const unsigned char* const last = a + length - 32;
        const unsigned char* const last_b = b + length - 32;
        half = 16;
        while (!differ_32(a, b)) {
            if (a == last) {
                return 0;
            }
            a += 32;
            b += 32;
            if (a > last) {
                a = last;
                b = last_b;
            }
        }
    }
    const int first = compare_16(a, b);
    return first != 0 ? first : compare_16(a + half, b + half);
}

int memcmp(const void* left, const void* right, size_t length) {
    if (length - 16 < TB32_MEMCMP_BLOCKS - 16 && !leaves_page(left, length) &&
        !leaves_page(right, length)) {
        return compare_blocks((const unsigned char*)left, (const unsigned char*)right, length);
    }
    if (length < 64) {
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

static uint64x1_t zero_bytes(const unsigned char* block) {
    return nibbles(vceqq_u8(vld1q_u8(block), vdupq_n_u8(0)));
}

size_t strlen(const char* text) {
    // Most strings are short: find the terminator here when it is close. Whole
    // aligned blocks: one never crosses a page, so the bytes in front of the
    // text and behind its terminator are safe to read.
    const size_t skip = (uintptr_t)text & 15u;
    const unsigned char* block = (const unsigned char*)text - skip;
    const unsigned char* const prefix_end = block + TB32_STRLEN_PREFIX;
    // A shift by a negative count is a shift to the right: past the front bytes.
    const uint64x1_t head =
        vshl_u64(zero_bytes(block), vreinterpret_s64_s32(vdup_n_s32(-(int)(skip * 4u))));
    if (any_bit(head)) {
        return first_byte(head);
    }
    block += 16;
    int found = 0;
    if (((uintptr_t)block & 16u) != 0) {
        found = any_bit(zero_bytes(block));
        block += found ? 0 : 16;
    }
    // 32 bytes at a time, on a boundary of 32: still one page.
    while (!found && block < prefix_end) {
        const uint8x16_t least = vminq_u8(vld1q_u8(block), vld1q_u8(block + 16));
        found = any_bit(nibbles(vceqq_u8(least, vdupq_n_u8(0))));
        block += found ? 0 : 32;
    }
    if (found) {
        uint64x1_t zeros = zero_bytes(block);
        if (!any_bit(zeros)) {
            block += 16;
            zeros = zero_bytes(block);
        }
        return (size_t)(block - (const unsigned char*)text) + first_byte(zeros);
    }
    const size_t scanned = (size_t)(block - (const unsigned char*)text);
    const unsigned long long answer = tb32_trap("tb32_strlen", (unsigned)block, 0, 0);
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
