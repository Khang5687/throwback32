// Throwback32 speed test: NEON (Advanced SIMD) single-precision float kernels.
// GPL-3.0-or-later, see LICENSE.
//
// Built for ARMv7 (run by Throwback32 or the platform's translator) and for
// arm64 (the native baseline) from the same intrinsics. It measures the cost of
// the FPCR switch the arm64 backend makes around every AArch32 vector float op
// (THROWBACK32_NEON_GUEST_FPCR=1 removes it).
//
// The "normal" kernels never produce a denormal, a NaN or an infinity, so the
// checksum is the same whichever FPCR the ops run under. "denormal" does: on
// ARMv7 NEON flushes denormals to zero (the standard FPSCR), so its checksum
// is expected to differ from the arm64 native run, and to change when
// THROWBACK32_NEON_GUEST_FPCR=1 runs the op under the guest's FPSCR instead.
//
// Output: "neonf <kernel> <seconds>s (<checksum>)", parsed by bench.sh.

#include <arm_neon.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#define LANES 4096
#define ROUNDS 60000

static float a[LANES] __attribute__((aligned(16)));
static float b[LANES] __attribute__((aligned(16)));
static float c[LANES] __attribute__((aligned(16)));
static float out[LANES] __attribute__((aligned(16)));
static volatile uint32_t sink;

static double now(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

static uint32_t hash_floats(const float* values, unsigned count) {
    uint32_t hash = 2166136261u;
    for (unsigned i = 0; i < count; ++i) {
        uint32_t bits;
        memcpy(&bits, &values[i], sizeof(bits));
        hash = (hash ^ bits) * 16777619u;
    }
    return hash;
}

static void fill(float scale) {
    uint32_t state = 0x9e3779b9u;
    for (unsigned i = 0; i < LANES; ++i) {
        state = state * 1664525u + 1013904223u;
        a[i] = scale * (1.0f + (float)(state >> 9) / 8388608.0f);
        state = state * 1664525u + 1013904223u;
        b[i] = 0.5f + (float)(state >> 9) / 8388608.0f;
        state = state * 1664525u + 1013904223u;
        c[i] = scale * (0.25f + (float)(state >> 9) / 16777216.0f);
    }
}

// out = a * b + c * k, k changing every round. Mul and add stay separate on
// both ISAs (no fused multiply-add), so the result bits match.
static void kernel_muladd(void) {
    for (unsigned round = 0; round < ROUNDS; ++round) {
        const float32x4_t k = vdupq_n_f32(1.0f + (float)round * 1e-4f);
        for (unsigned i = 0; i < LANES; i += 4) {
            const float32x4_t va = vld1q_f32(&a[i]);
            const float32x4_t vb = vld1q_f32(&b[i]);
            const float32x4_t vc = vld1q_f32(&c[i]);
            vst1q_f32(&out[i], vaddq_f32(vmulq_f32(va, vb), vmulq_f32(vc, k)));
        }
        sink ^= (uint32_t)out[round & (LANES - 1)];
    }
}

// Clamp and convert: max, min, float->int->float, sub, abs.
static void kernel_clamp(void) {
    const float32x4_t low = vdupq_n_f32(0.75f);
    const float32x4_t high = vdupq_n_f32(1.5f);
    for (unsigned round = 0; round < ROUNDS; ++round) {
        const float32x4_t shift = vdupq_n_f32((float)(round & 63) * 0.01f);
        for (unsigned i = 0; i < LANES; i += 4) {
            float32x4_t v = vsubq_f32(vld1q_f32(&a[i]), shift);
            v = vminq_f32(vmaxq_f32(v, low), high);
            const float32x4_t whole = vcvtq_f32_s32(vcvtq_s32_f32(vmulq_f32(v, vdupq_n_f32(64.0f))));
            vst1q_f32(&out[i], vabsq_f32(vsubq_f32(v, vmulq_f32(whole, vdupq_n_f32(1.0f / 64.0f)))));
        }
        sink ^= (uint32_t)(out[round & (LANES - 1)] * 1e6f);
    }
}

static void report(const char* kernel, double seconds) {
    printf("neonf %s %.6fs (%08x)\n", kernel, seconds, hash_floats(out, LANES));
}

int main(int argc, char** argv) {
    (void)argc;
    (void)argv;
    double start;

    fill(1.0f);
    start = now();
    kernel_muladd();
    report("muladd", now() - start);

    start = now();
    kernel_clamp();
    report("clamp", now() - start);

    // a ~ 1e-38: a * b lands in the denormal range.
    fill(1e-38f);
    start = now();
    kernel_muladd();
    report("denormal", now() - start);

    fflush(stdout);
    return 0;
}
