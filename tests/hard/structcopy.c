// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// The ARM run-time ABI's memory helpers. A compiler turns a struct copy or an
// array's clearing into __aeabi_memcpy4, __aeabi_memclr8 and the like, not into
// memcpy or memset, and memset's helper takes the length before the byte. Each
// one has to move exactly its bytes, at every length and offset around the
// lengths where the work changes hands; and under Throwback32 each has to be
// the fast library's, or the struct copies of a library that imports these
// names run bionic's own code (a tenth of the time VLC's scan spent on the
// largest system font). The same program is the native reference. Exit status:
// the failure count.
#include <dlfcn.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

typedef void copy_fn(void*, const void*, size_t);
typedef void set_fn(void*, size_t, int);
typedef void clear_fn(void*, size_t);

enum { kSize = 8192 };

static unsigned char from[kSize], to[kSize], want[kSize];
static int failures;

static void check(const char* name, int ok, const char* detail) {
    printf("%s %s %s\n", ok ? "PASS" : "FAIL", name, detail);
    failures += !ok;
}

static void fresh(void) {
    for (int i = 0; i < kSize; ++i) {
        from[i] = (unsigned char)(i * 7 + (i >> 8) + 1);
        want[i] = to[i] = (unsigned char)(i * 13 + 5);
    }
}

// One helper at one length and alignment, against a byte loop's answer.
static int right(int kind, void* helper, size_t length, unsigned align) {
    enum { kAt = 64 };
    unsigned char* const target = to + kAt + align;
    unsigned char* const answer = want + kAt + align;
    fresh();
    switch (kind) {
        case 0:
            for (size_t i = 0; i < length; ++i) answer[i] = from[kAt + align + i];
            ((copy_fn*)helper)(target, from + kAt + align, length);
            break;
        case 1: {
            // Overlapping, once up and once down.
            for (size_t i = 0; i < length; ++i) answer[i] = (unsigned char)((kAt + align + i + 8) * 13 + 5);
            ((copy_fn*)helper)(target, target + 8, length);
            if (memcmp(to, want, kSize) != 0) return 0;
            fresh();
            for (size_t i = 0; i < length; ++i) answer[i + 8] = (unsigned char)((kAt + align + i) * 13 + 5);
            ((copy_fn*)helper)(target + 8, target, length);
            break;
        }
        case 2:
            for (size_t i = 0; i < length; ++i) answer[i] = 0xA5;
            ((set_fn*)helper)(target, length, 0x1A5);  // only the low byte counts
            break;
        default:
            for (size_t i = 0; i < length; ++i) answer[i] = 0;
            ((clear_fn*)helper)(target, length);
            break;
    }
    return memcmp(to, want, kSize) == 0;
}

int main(void) {
    static const struct {
        const char* name;
        int kind;
        unsigned align;
    } kHelpers[] = {
        {"__aeabi_memcpy", 0, 1},
        {"__aeabi_memcpy4", 0, 4},
        {"__aeabi_memcpy8", 0, 8},
        {"__aeabi_memmove", 1, 1},
        {"__aeabi_memmove4", 1, 4},
        {"__aeabi_memmove8", 1, 8},
        {"__aeabi_memset", 2, 1},
        {"__aeabi_memset4", 2, 4},
        {"__aeabi_memset8", 2, 8},
        {"__aeabi_memclr", 3, 1},
        {"__aeabi_memclr4", 3, 4},
        {"__aeabi_memclr8", 3, 8},
    };
    static const size_t kLengths[] = {0,   1,   3,   4,   7,    8,    15,   16,   31,   32,   63,   64,   65,  127,
                                      128, 129, 511, 512, 1023, 1024, 1025, 2047, 2048, 2049, 3868, 4096, 8000};
    // Loaded only where our runtime is: a real 32-bit phone has no such library.
    void* const fast = dlopen("libthrowback32_mem.so", RTLD_NOW | RTLD_NOLOAD);
    for (size_t h = 0; h < sizeof(kHelpers) / sizeof(kHelpers[0]); ++h) {
        char detail[160] = "";
        // By name: today's NDK links its own copies into a library that calls
        // these, and only a library that imports them meets ours.
        void* const helper = dlsym(fast != NULL ? fast : RTLD_DEFAULT, kHelpers[h].name);
        int ok = helper != NULL;
        for (size_t i = 0; ok && i < sizeof(kLengths) / sizeof(kLengths[0]); ++i) {
            for (unsigned a = 0; ok && a < 16; a += kHelpers[h].align) {
                ok = right(kHelpers[h].kind, helper, kLengths[i], a);
                if (!ok) snprintf(detail, sizeof(detail), "[length %zu offset %u]", kLengths[i], a);
            }
        }
        check(kHelpers[h].name, ok, detail);
        if (fast != NULL) {
            Dl_info where = {0};
            dladdr(helper, &where);
            snprintf(detail, sizeof(detail), "%s [%s]", kHelpers[h].name, where.dli_fname ? where.dli_fname : "?");
            check("fast", where.dli_fname != NULL && strstr(where.dli_fname, "libthrowback32_mem.so") != NULL, detail);
        }
    }
    printf("failures=%d\n", failures);
    return failures;
}
