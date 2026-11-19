// Throwback32: sqrtf, sqrt and sqrtl as one VSQRT instruction. GPL-3.0-or-later,
// see LICENSE.
//
// The guest's libm is the Android 7 emulator image's generic ARMv7 build, whose
// sqrt and sqrtf are fdlibm's bit-by-bit software loops (no VSQRT): over a
// hundred guest instructions and a dozen branches per call, which made them
// 100x (sqrtf) and 246x (sqrt) native on the phone. The JIT turns VSQRT into
// a single FSQRT, so this global library (opened before the application's, see
// fastmem.c) answers the same names with it. There is no trap: the work stays
// guest code.
//
// Exact: both fdlibm and VSQRT return the correctly rounded root in the
// FPSCR's rounding mode, -0 for -0, a quieted copy of a NaN input, and the
// default NaN for a negative input or -inf. The one input where they part is a
// subnormal under FPSCR.FZ=1, which VSQRT flushes to zero and fdlibm's integer
// loop does not; subnormals therefore still go to libm's own function.
//
// softfp ABI: a float travels in r0, a double in r0:r1. Built in ARM state with
// -fno-builtin, like fastmem.c.

#include <dlfcn.h>

typedef float (*float_fn)(float);
typedef double (*double_fn)(double);

static float_fn bionic_sqrtf;
static double_fn bionic_sqrt;

__attribute__((constructor)) static void tb32_fastmath_init(void) {
    void* libm = dlopen("libm.so", RTLD_NOW);
    if (libm == NULL) {
        return;
    }
    bionic_sqrtf = (float_fn)dlsym(libm, "sqrtf");
    bionic_sqrt = (double_fn)dlsym(libm, "sqrt");
}

typedef union {
    float value;
    unsigned bits;
} float_bits;

typedef union {
    double value;
    unsigned long long bits;
} double_bits;

static float vsqrt_f32(float x) {
#if defined(__arm__)
    float result;
    __asm__("vsqrt.f32 %0, %1" : "=t"(result) : "t"(x));
    return result;
#else
    return x;
#endif
}

static double vsqrt_f64(double x) {
#if defined(__arm__)
    double result;
    __asm__("vsqrt.f64 %P0, %P1" : "=w"(result) : "w"(x));
    return result;
#else
    return x;
#endif
}

float sqrtf(float x) {
    const float_bits in = {x};
    if ((in.bits & 0x7f800000u) == 0 && (in.bits & 0x007fffffu) != 0 && bionic_sqrtf != NULL) {
        return bionic_sqrtf(x);
    }
    return vsqrt_f32(x);
}

double sqrt(double x) {
    const double_bits in = {x};
    if ((in.bits & 0x7ff0000000000000ull) == 0 && (in.bits & 0x000fffffffffffffull) != 0 &&
        bionic_sqrt != NULL) {
        return bionic_sqrt(x);
    }
    return vsqrt_f64(x);
}

// long double is double on ARMv7; bionic exports sqrtl as the same function.
long double sqrtl(long double x) {
    return sqrt((double)x);
}
