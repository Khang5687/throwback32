// Modified for Throwback32: the x86_64 host build compiles the same loops with SSE2 (_mm_adds_epi16 is VQADD.S16).
// Native arm64 counterparts of the guest benchmarks.
//
// Compiled with the same -O2 and -fno-vectorize as the guest source so the only
// difference is the ISA: this measures JIT overhead, not auto-vectorization.

#if defined(__aarch64__)
#include <arm_neon.h>
#else
#include <emmintrin.h>
#endif

typedef unsigned int u32;
typedef short s16;

unsigned native_fib(unsigned n) {
    unsigned a = 0;
    unsigned b = 1;
    while (n-- != 0) {
        const unsigned next = a + b;
        a = b;
        b = next;
    }
    return a;
}

unsigned native_bench_int(unsigned iterations) {
    u32 acc = 1;
    for (u32 i = 0; i < iterations; ++i) {
        acc = acc * 1664525u + 1013904223u;
        acc ^= acc >> 13;
    }
    return acc;
}

void native_bench_neon(s16* dst, const s16* a, const s16* b, u32 count, u32 repeat) {
    for (u32 r = 0; r < repeat; ++r) {
        for (u32 i = 0; i + 8 <= count; i += 8) {
#if defined(__aarch64__)
            const int16x8_t va = vld1q_s16(a + i);
            const int16x8_t vb = vld1q_s16(b + i);
            vst1q_s16(dst + i, vqaddq_s16(va, vb));
#else
            const __m128i va = _mm_loadu_si128((const __m128i*)(a + i));
            const __m128i vb = _mm_loadu_si128((const __m128i*)(b + i));
            _mm_storeu_si128((__m128i*)(dst + i), _mm_adds_epi16(va, vb));
#endif
        }
    }
}

unsigned native_bench_mem(u32* dst, const u32* src, u32 count, u32 repeat) {
    u32 sum = 0;
    for (u32 r = 0; r < repeat; ++r) {
        for (u32 i = 0; i < count; ++i) {
            const u32 value = src[i] + r;
            dst[i] = value;
            sum += value;
        }
    }
    return sum;
}

void native_bench_neon_reg(unsigned iterations) {
    short tmp[8];
#if defined(__aarch64__)
    int16x8_t acc = vdupq_n_s16(1);
    int16x8_t step = vdupq_n_s16(3);
    const int16x8_t one = vdupq_n_s16(1);
    for (unsigned i = 0; i < iterations; ++i) {
        acc = vqaddq_s16(acc, step);
        step = vaddq_s16(step, one);
    }
    vst1q_s16(tmp, acc);
#else
    __m128i acc = _mm_set1_epi16(1);
    __m128i step = _mm_set1_epi16(3);
    const __m128i one = _mm_set1_epi16(1);
    for (unsigned i = 0; i < iterations; ++i) {
        acc = _mm_adds_epi16(acc, step);
        step = _mm_add_epi16(step, one);
    }
    _mm_storeu_si128((__m128i*)tmp, acc);
#endif
}

