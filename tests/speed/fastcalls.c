// Throwback32 speed test: memcpy/memmove/memset/memcmp/strlen and a few libm
// functions, timed through the names an application imports. GPL-3.0-or-later,
// see LICENSE.
//
// Under Throwback32 those names may bind to the fast-call shims
// (runtime/guest/fastmem.c, fastmath.c). Every line also checks the result
// against the platform's own function, looked up in libc.so / libm.so with
// dlsym, so a shim that changes a single bit shows up as diff=N > 0.
//
// A static program (TB32_STATIC) has no libc.so to look in: the
// platform's own function is then the linked one, and only the times mean
// something. It is the native 32-bit baseline (tools/bench/calls_bench.py).
//
// Output: "<name words> <seconds>s (<check>)", the format tools/phone/bench.sh
// parses. The check is "diff=N" (and a checksum for the timed loops).

#include <dlfcn.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#ifdef TB32_STATIC
static void* static_symbol(const char* name) {
    static const struct {
        const char* name;
        void* function;
    } kLinked[] = {
        {"memcpy", (void*)memcpy}, {"memmove", (void*)memmove}, {"memset", (void*)memset},
        {"memcmp", (void*)memcmp}, {"strlen", (void*)strlen},   {"sinf", (void*)sinf},
        {"cosf", (void*)cosf},     {"sqrtf", (void*)sqrtf},     {"powf", (void*)powf},
        {"atan2f", (void*)atan2f}, {"sin", (void*)sin},         {"cos", (void*)cos},
        {"sqrt", (void*)sqrt},     {"pow", (void*)pow},         {"atan2", (void*)atan2},
    };
    for (unsigned i = 0; i < sizeof(kLinked) / sizeof(kLinked[0]); ++i) {
        if (strcmp(kLinked[i].name, name) == 0) return kLinked[i].function;
    }
    return NULL;
}
#define dlopen(name, flags) ((void*)(name))
#define dlsym(library, name) ((void)(library), static_symbol(name))
#define dlerror() "static"
#endif

#define BUFFER_BYTES (1u << 21)

static unsigned char source_buffer[BUFFER_BYTES + 64];
static unsigned char target_buffer[BUFFER_BYTES + 64];
static unsigned char check_a[16384 + 64];
static unsigned char check_b[16384 + 64];

// The imported names, through volatile pointers so the compiler cannot inline
// or constant-fold the calls under test.
static void* (*volatile f_memcpy)(void*, const void*, size_t) = memcpy;
static void* (*volatile f_memmove)(void*, const void*, size_t) = memmove;
static void* (*volatile f_memset)(void*, int, size_t) = memset;
static int (*volatile f_memcmp)(const void*, const void*, size_t) = memcmp;
static size_t (*volatile f_strlen)(const char*) = strlen;

static void* (*o_memcpy)(void*, const void*, size_t);
static void* (*o_memmove)(void*, const void*, size_t);
static void* (*o_memset)(void*, int, size_t);
static int (*o_memcmp)(const void*, const void*, size_t);
static size_t (*o_strlen)(const char*);

static double now(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

static uint32_t rng_state = 0x12345678u;
static uint32_t next_random(void) {
    rng_state = rng_state * 1664525u + 1013904223u;
    return rng_state;
}

static uint32_t hash_bytes(const unsigned char* bytes, size_t length) {
    uint32_t hash = 2166136261u;
    for (size_t i = 0; i < length; ++i) {
        hash = (hash ^ bytes[i]) * 16777619u;
    }
    return hash;
}

static unsigned iterations_for(size_t size) {
    const size_t total = 512u << 20;  // bytes moved per timed line
    size_t count = total / size;
    if (count < 64) count = 64;
    if (count > 8000000) count = 8000000;
    return (unsigned)count;
}

static const size_t kSizes[] = {16, 64, 256, 4096, 65536, 1u << 20};

static void time_memory(void) {
    for (unsigned s = 0; s < sizeof(kSizes) / sizeof(kSizes[0]); ++s) {
        const size_t size = kSizes[s];
        const unsigned count = iterations_for(size);
        double start = now();
        for (unsigned i = 0; i < count; ++i) {
            f_memcpy(target_buffer + (i & 7), source_buffer + 3, size);
        }
        printf("memcpy %u %.6fs (%08x)\n", (unsigned)size, now() - start,
               hash_bytes(target_buffer, size + 8));

        start = now();
        for (unsigned i = 0; i < count; ++i) {
            if (i & 1) {
                f_memmove(target_buffer + 1, target_buffer, size);
            } else {
                f_memmove(target_buffer, target_buffer + 1, size);
            }
        }
        printf("memmove %u %.6fs (%08x)\n", (unsigned)size, now() - start,
               hash_bytes(target_buffer, size + 8));

        start = now();
        for (unsigned i = 0; i < count; ++i) {
            f_memset(target_buffer + (i & 3), (int)(i & 0xff), size);
        }
        printf("memset %u %.6fs (%08x)\n", (unsigned)size, now() - start,
               hash_bytes(target_buffer, size + 8));

        memcpy(target_buffer, source_buffer, size);
        target_buffer[size - 1] ^= 0x5a;
        // Only the sign of memcmp is defined: ARMv7 bionic returns the byte
        // difference, arm64 bionic's __memcmp_aarch64 returns -1/0/1 from its
        // word path (cset/cneg). The sum of signs is the same on both; the
        // exact value is checked against the platform's own function by
        // check_memory.
        int compared = 0;
        start = now();
        for (unsigned i = 0; i < count; ++i) {
            const int order = f_memcmp(source_buffer, target_buffer, size);
            compared += (order > 0) - (order < 0);
        }
        printf("memcmp %u %.6fs (%d)\n", (unsigned)size, now() - start, compared);

        memset(target_buffer, 'a', size);
        target_buffer[size - 1] = '\0';
        size_t lengths = 0;
        start = now();
        for (unsigned i = 0; i < count; ++i) {
            lengths += f_strlen((const char*)target_buffer + (i & 3));
        }
        printf("strlen %u %.6fs (%u)\n", (unsigned)size, now() - start, (unsigned)lengths);
    }
}

// Random offsets, lengths around every threshold and overlapping ranges, run
// through the imported name and through the platform's function on twin
// buffers; any byte or return value that differs counts.
static void check_memory(void) {
    unsigned diff = 0;
    const double start = now();
    for (unsigned round = 0; round < 20000; ++round) {
        for (unsigned i = 0; i < sizeof(check_a); ++i) {
            check_a[i] = check_b[i] = (unsigned char)next_random();
        }
        const size_t length = next_random() % (round % 3 ? 300u : 6000u);
        const size_t from = next_random() % 64u;
        const size_t to = next_random() % 2048u;
        switch (round % 5) {
        case 0:
            f_memcpy(check_a + to + 2048, check_a + from, length);
            o_memcpy(check_b + to + 2048, check_b + from, length);
            break;
        case 1:
            f_memmove(check_a + to, check_a + from, length);
            o_memmove(check_b + to, check_b + from, length);
            break;
        case 2: {
            const int value = (int)next_random();
            f_memset(check_a + to, value, length);
            o_memset(check_b + to, value, length);
            break;
        }
        case 3: {
            const size_t span = length % 4096u;
            const size_t at = span == 0 ? 0 : next_random() % span;
            memcpy(check_a + 4096, check_a, span);
            if (span != 0 && (round & 8)) check_a[4096 + at] ^= (unsigned char)(1u + next_random() % 255u);
            memcpy(check_b, check_a, sizeof(check_a));
            const int fast = f_memcmp(check_a, check_a + 4096, span);
            const int platform = o_memcmp(check_b, check_b + 4096, span);
            if (fast != platform) ++diff;
            break;
        }
        default: {
            for (unsigned i = 0; i < 8192; ++i) {
                if (check_a[i] == 0) check_a[i] = 1;
            }
            check_a[from + length] = 0;
            memcpy(check_b, check_a, sizeof(check_a));
            if (f_strlen((const char*)check_a + from) != o_strlen((const char*)check_b + from)) ++diff;
            break;
        }
        }
        for (unsigned i = 0; i < sizeof(check_a); ++i) {
            if (check_a[i] != check_b[i]) {
                ++diff;
                break;
            }
        }
    }
    printf("check memory %.6fs (diff=%u)\n", now() - start, diff);
}

// The same functions on ranges that end where the memory ends: a byte read or
// written too far stops the program.
static void check_edges(void) {
    const size_t page = (size_t)sysconf(_SC_PAGESIZE);
    unsigned char* const pages = mmap(NULL, 4 * page, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (pages == MAP_FAILED || mprotect(pages + page, page, PROT_NONE) != 0 ||
        mprotect(pages + 3 * page, page, PROT_NONE) != 0) {
        printf("check edges 0.000000s (missing)\n");
        return;
    }
    unsigned char* const end = pages + page;
    unsigned char* const other_end = pages + 3 * page;
    unsigned diff = 0;
    const double start = now();
    for (size_t length = 0; length <= 1100; ++length) {
        unsigned char* const a = end - length;
        unsigned char* const b = other_end - length;
        const int value = (int)(length % 255u) + 1;
        f_memset(a, value, length);
        f_memcpy(b, a, length);
        diff += f_memcmp(a, b, length) != 0;
        for (size_t i = 0; i < length; ++i) diff += b[i] != value;
        if (length == 0) continue;
        const size_t at = next_random() % length;
        b[at] = 0;
        diff += f_memcmp(a, b, length) <= 0;
        diff += f_memcmp(b, a, length) >= 0;
        diff += f_strlen((const char*)b) != at;
        b[at] = (unsigned char)value;
        b[length - 1] = 0;
        diff += f_strlen((const char*)b) != length - 1;
        const size_t step = next_random() % length;
        f_memmove(b, b + step, length - step);
        diff += b[length - step - 1] != 0;
    }
    munmap(pages, 4 * page);
    printf("check edges %.6fs (diff=%u)\n", now() - start, diff);
}

typedef float (*float1)(float);
typedef float (*float2)(float, float);
typedef double (*double1)(double);
typedef double (*double2)(double, double);

static uint32_t float_bits(float value) {
    uint32_t bits;
    memcpy(&bits, &value, sizeof(bits));
    return bits;
}

static uint64_t double_bits(double value) {
    uint64_t bits;
    memcpy(&bits, &value, sizeof(bits));
    return bits;
}

static float float_from(uint32_t bits) {
    float value;
    memcpy(&value, &bits, sizeof(value));
    return value;
}

// Inputs: a spread over the useful range, huge and tiny values, and every
// special value, so argument reduction and the edge cases are covered.
static float pick_float(unsigned i, float range) {
    switch (i % 16) {
    case 0: return float_from(next_random());  // any bit pattern, NaNs included
    case 1: return (float)(next_random() % 2001u) * 1e-3f - 1.0f;
    case 2: return range * 1e4f * ((float)(next_random() >> 8) / 16777216.0f - 0.5f);
    case 3: {
        static const float special[] = {0.0f, -0.0f, 1.0f, -1.0f, 0.5f, 2.0f, 1e-40f, -1e-40f,
                                        3.4e38f, 1.0f / 0.0f, -1.0f / 0.0f};
        return special[(i / 16) % (sizeof(special) / sizeof(special[0]))];
    }
    default: return range * ((float)(next_random() >> 8) / 16777216.0f * 2.0f - 1.0f);
    }
}

#define MATH_INPUTS 1000000u

static float math_x[MATH_INPUTS];
static float math_y[MATH_INPUTS];

// `imported` is the address the program's own import of `name` resolved to,
// which is the binding an application's call gets.
static void run_float(const char* name, void* imported, void* libm, int arity, float range_x,
                      float range_y) {
    void* platform = dlsym(libm, name);
    if (imported == NULL || platform == NULL) {
        printf("math %s 0.000000s (missing)\n", name);
        return;
    }
    for (unsigned i = 0; i < MATH_INPUTS; ++i) {
        math_x[i] = pick_float(i, range_x);
        math_y[i] = pick_float(i + 7, range_y);
        if (range_y > 0 && arity == 2 && (i % 16) == 4) math_x[i] = (float)(next_random() % 1000u) * 0.01f;
    }
    unsigned diff = 0;
    unsigned nan_bits = 0;
    uint32_t sink = 0;
    double start = now();
    if (arity == 1) {
        const float1 f = (float1)imported;
        for (unsigned i = 0; i < MATH_INPUTS; ++i) sink ^= float_bits(f(math_x[i]));
    } else {
        const float2 f = (float2)imported;
        for (unsigned i = 0; i < MATH_INPUTS; ++i) sink ^= float_bits(f(math_x[i], math_y[i]));
    }
    const double elapsed = now() - start;
    int reported = 0;
    for (unsigned i = 0; i < MATH_INPUTS; ++i) {
        float a;
        float b;
        if (arity == 1) {
            a = ((float1)imported)(math_x[i]);
            b = ((float1)platform)(math_x[i]);
        } else {
            a = ((float2)imported)(math_x[i], math_y[i]);
            b = ((float2)platform)(math_x[i], math_y[i]);
        }
        if (float_bits(a) == float_bits(b)) continue;
        if (a != a && b != b) {
            ++nan_bits;
            continue;
        }
        ++diff;
        if (!reported) {
            reported = 1;
            fprintf(stderr, "first diff %s x=%a y=%a imported=%a platform=%a\n", name,
                    (double)math_x[i], (double)math_y[i], (double)a, (double)b);
        }
    }
    printf("math %s %.6fs (diff=%u,nanbits=%u)\n", name, elapsed, diff, nan_bits);
    (void)sink;
}

static void run_double(const char* name, void* imported, void* libm, int arity, double range_x,
                       double range_y) {
    void* platform = dlsym(libm, name);
    if (imported == NULL || platform == NULL) {
        printf("math %s 0.000000s (missing)\n", name);
        return;
    }
    for (unsigned i = 0; i < MATH_INPUTS; ++i) {
        math_x[i] = pick_float(i, (float)range_x);
        math_y[i] = pick_float(i + 7, (float)range_y);
        if (range_y > 0 && arity == 2 && (i % 16) == 4) math_x[i] = (float)(next_random() % 1000u) * 0.01f;
    }
    unsigned diff = 0;
    unsigned nan_bits = 0;
    uint64_t sink = 0;
    // A double input with low bits set, so the double path sees more than
    // float-representable values.
    double start = now();
    if (arity == 1) {
        const double1 f = (double1)imported;
        for (unsigned i = 0; i < MATH_INPUTS; ++i) sink ^= double_bits(f((double)math_x[i] * 1.0000001));
    } else {
        const double2 f = (double2)imported;
        for (unsigned i = 0; i < MATH_INPUTS; ++i) {
            sink ^= double_bits(f((double)math_x[i] * 1.0000001, (double)math_y[i]));
        }
    }
    const double elapsed = now() - start;
    int reported = 0;
    for (unsigned i = 0; i < MATH_INPUTS; ++i) {
        const double x = (double)math_x[i] * 1.0000001;
        const double y = (double)math_y[i];
        double a;
        double b;
        if (arity == 1) {
            a = ((double1)imported)(x);
            b = ((double1)platform)(x);
        } else {
            a = ((double2)imported)(x, y);
            b = ((double2)platform)(x, y);
        }
        if (double_bits(a) == double_bits(b)) continue;
        if (a != a && b != b) {
            ++nan_bits;
            continue;
        }
        ++diff;
        if (!reported) {
            reported = 1;
            fprintf(stderr, "first diff %s x=%a y=%a imported=%a platform=%a\n", name, x, y, a, b);
        }
    }
    printf("math %s %.6fs (diff=%u,nanbits=%u)\n", name, elapsed, diff, nan_bits);
    (void)sink;
}

// Stores run_sqrt_insn's timed results so the compiler cannot drop the loops.
static volatile uint64_t insn_sink;

// The VSQRT instruction itself, the way compiled code reaches it: Android
// builds have no math errno, so a sqrtf() the compiler can see becomes one
// VSQRT (FSQRT natively) with no libm call. This is the JIT's own speed for
// it; the math sqrtf/sqrt lines above time the imported functions.
static void run_sqrt_insn(void* libm) {
    const float1 platform_f = (float1)dlsym(libm, "sqrtf");
    const double1 platform_d = (double1)dlsym(libm, "sqrt");
    if (platform_f == NULL || platform_d == NULL) {
        printf("math sqrtf_insn 0.000000s (missing)\n");
        return;
    }
    for (unsigned i = 0; i < MATH_INPUTS; ++i) math_x[i] = pick_float(i, 1e6f);
    uint32_t sink_f = 0;
    double start = now();
    for (unsigned i = 0; i < MATH_INPUTS; ++i) sink_f ^= float_bits(__builtin_sqrtf(math_x[i]));
    double elapsed = now() - start;
    unsigned diff = 0;
    unsigned nan_bits = 0;
    for (unsigned i = 0; i < MATH_INPUTS; ++i) {
        const float a = __builtin_sqrtf(math_x[i]);
        const float b = platform_f(math_x[i]);
        if (float_bits(a) == float_bits(b)) continue;
        if (a != a && b != b) ++nan_bits; else ++diff;
    }
    printf("math sqrtf_insn %.6fs (diff=%u,nanbits=%u)\n", elapsed, diff, nan_bits);

    uint64_t sink_d = 0;
    start = now();
    for (unsigned i = 0; i < MATH_INPUTS; ++i) {
        sink_d ^= double_bits(__builtin_sqrt((double)math_x[i] * 1.0000001));
    }
    elapsed = now() - start;
    diff = 0;
    nan_bits = 0;
    for (unsigned i = 0; i < MATH_INPUTS; ++i) {
        const double x = (double)math_x[i] * 1.0000001;
        const double a = __builtin_sqrt(x);
        const double b = platform_d(x);
        if (double_bits(a) == double_bits(b)) continue;
        if (a != a && b != b) ++nan_bits; else ++diff;
    }
    printf("math sqrt_insn %.6fs (diff=%u,nanbits=%u)\n", elapsed, diff, nan_bits);
    insn_sink = sink_f ^ sink_d;
}

int main(int argc, char** argv) {
    (void)argc;
    (void)argv;
    void* libc = dlopen("libc.so", RTLD_NOW);
    void* libm = dlopen("libm.so", RTLD_NOW);
    if (libc == NULL || libm == NULL) {
        printf("cannot open libc.so/libm.so: %s\n", dlerror());
        return 1;
    }
    o_memcpy = (void* (*)(void*, const void*, size_t))dlsym(libc, "memcpy");
    o_memmove = (void* (*)(void*, const void*, size_t))dlsym(libc, "memmove");
    o_memset = (void* (*)(void*, int, size_t))dlsym(libc, "memset");
    o_memcmp = (int (*)(const void*, const void*, size_t))dlsym(libc, "memcmp");
    o_strlen = (size_t (*)(const char*))dlsym(libc, "strlen");
    if (!o_memcpy || !o_memmove || !o_memset || !o_memcmp || !o_strlen) {
        printf("libc.so lookups failed\n");
        return 1;
    }
    for (unsigned i = 0; i < sizeof(source_buffer); ++i) {
        source_buffer[i] = (unsigned char)next_random();
    }

    time_memory();
    check_memory();
    check_edges();

    run_float("sinf", (void*)sinf, libm, 1, 100.0f, 0.0f);
    run_float("cosf", (void*)cosf, libm, 1, 100.0f, 0.0f);
    run_float("sqrtf", (void*)sqrtf, libm, 1, 1e6f, 0.0f);
    run_float("powf", (void*)powf, libm, 2, 100.0f, 10.0f);
    run_float("atan2f", (void*)atan2f, libm, 2, 100.0f, 100.0f);
    run_double("sin", (void*)sin, libm, 1, 100.0, 0.0);
    run_double("cos", (void*)cos, libm, 1, 100.0, 0.0);
    run_double("sqrt", (void*)sqrt, libm, 1, 1e6, 0.0);
    run_double("pow", (void*)pow, libm, 2, 100.0, 10.0);
    run_double("atan2", (void*)atan2, libm, 2, 100.0, 100.0);
    run_sqrt_insn(libm);
    fflush(stdout);
    return 0;
}
