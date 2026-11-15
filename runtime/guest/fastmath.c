// Throwback32: sinf, cosf, sqrtf, powf, atan2f and their double versions done
// by the host. GPL-3, see COPYING.
//
// Global library opened before the application's (see fastmem.c). Every call
// traps to runtime/src/hle/fast_calls.cpp, which runs the host's libm. That is
// only exact where the host libm returns the same bits as the guest's ARMv7
// libm; tests/speed/fastcalls.c counts the inputs where it does not, and the
// container leaves this library out unless THROWBACK32_FASTCALLS asks for it.
//
// softfp ABI: a float travels in r0, a double in r0:r1 (the second in r2:r3).
// Built in ARM state with -fno-builtin, like fastmem.c.

typedef union {
    float value;
    unsigned bits;
} float_bits;

typedef union {
    double value;
    unsigned long long bits;
} double_bits;

static unsigned long long tb32_trap(const char* name, unsigned a0, unsigned a1, unsigned a2,
                                    unsigned a3) {
#if defined(__arm__)
    register unsigned r0 __asm__("r0") = a0;
    register unsigned r1 __asm__("r1") = a1;
    register unsigned r2 __asm__("r2") = a2;
    register unsigned r3 __asm__("r3") = a3;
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
    (void)a3;
    return 0;
#endif
}

static float float_call(const char* name, float x, float y) {
    float_bits a = {x};
    float_bits b = {y};
    float_bits result;
    result.bits = (unsigned)tb32_trap(name, a.bits, b.bits, 0, 0);
    return result.value;
}

static double double_call(const char* name, double x, double y) {
    double_bits a = {x};
    double_bits b = {y};
    double_bits result;
    result.bits = tb32_trap(name, (unsigned)a.bits, (unsigned)(a.bits >> 32), (unsigned)b.bits,
                            (unsigned)(b.bits >> 32));
    return result.value;
}

float sinf(float x) { return float_call("tb32_sinf", x, 0.0f); }
float cosf(float x) { return float_call("tb32_cosf", x, 0.0f); }
float sqrtf(float x) { return float_call("tb32_sqrtf", x, 0.0f); }
float powf(float x, float y) { return float_call("tb32_powf", x, y); }
float atan2f(float y, float x) { return float_call("tb32_atan2f", y, x); }

double sin(double x) { return double_call("tb32_sin", x, 0.0); }
double cos(double x) { return double_call("tb32_cos", x, 0.0); }
double sqrt(double x) { return double_call("tb32_sqrt", x, 0.0); }
double pow(double x, double y) { return double_call("tb32_pow", x, y); }
double atan2(double y, double x) { return double_call("tb32_atan2", y, x); }
