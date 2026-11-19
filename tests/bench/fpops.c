// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// Throwback32 floating-point operation test: one kind of operation per loop,
// so a slow instruction shows up alone. A plain integer loop comes first as the
// baseline. Built three ways from this one source, like cpubench.c.
//
// No arguments. Always exits 0. Output, one line per test:
//   "<name> <seconds>s (<result>)"
// The result is printed so the compiler cannot drop the loop; it is also what
// bench.sh compares between native and translated runs.

#include <stdint.h>
#include <stdio.h>
#include <time.h>

#define STEPS 40000000u

static double now_seconds(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

#define NOINLINE __attribute__((noinline))

NOINLINE static uint32_t t_int(void) {
    uint32_t a = 0;
    for (uint32_t i = 0; i < STEPS; i++) a += (i ^ 0x55u) * 5u;
    return a;
}
NOINLINE static double t_dadd(void) {
    double a = 0.0;
    for (uint32_t i = 0; i < STEPS; i++) a += 0.375;
    return a;
}
NOINLINE static double t_dmul(void) {
    double a = 1.0;
    for (uint32_t i = 0; i < STEPS; i++) a *= 1.0000002;
    return a;
}
NOINLINE static double t_ddiv(void) {
    double a = 1e250;
    for (uint32_t i = 0; i < STEPS; i++) a /= 1.0000002;
    return a;
}
NOINLINE static double t_dcvt(void) {
    double a = 0.0;
    for (uint32_t i = 0; i < STEPS; i++) a += (double)(int32_t)i;
    return a;
}
NOINLINE static float t_fadd(void) {
    float a = 0.0f;
    for (uint32_t i = 0; i < STEPS; i++) a += 0.5f;
    return a;
}
NOINLINE static float t_fmul(void) {
    float a = 1.0f;
    for (uint32_t i = 0; i < STEPS; i++) a *= 1.0000002f;
    return a;
}
NOINLINE static float t_fdiv(void) {
    float a = 1e25f;
    for (uint32_t i = 0; i < STEPS; i++) a /= 1.0000002f;
    return a;
}
// Float to int: the float is rebuilt from the loop counter each step so the
// conversion cannot be hoisted out of the loop.
NOINLINE static uint32_t t_f2i(void) {
    uint32_t a = 0;
    for (uint32_t i = 0; i < STEPS; i++) a += (uint32_t)(int32_t)((float)(i & 1023u) * 2.25f);
    return a;
}

#define RUN(NAME, CALL, FMT, VALUE)                                        \
    do {                                                                   \
        double t0 = now_seconds();                                         \
        __typeof__(CALL) r = (CALL);                                       \
        double t1 = now_seconds();                                         \
        printf("%s %.3fs (" FMT ")\n", NAME, t1 - t0, VALUE);              \
    } while (0)

int main(void) {
    RUN("int_baseline", t_int(), "%u", r);
    RUN("double_add", t_dadd(), "%.9g", r);
    RUN("double_mul", t_dmul(), "%.9g", r);
    RUN("double_div", t_ddiv(), "%.9g", r);
    RUN("double_convert", t_dcvt(), "%.9g", r);
    RUN("float_add", t_fadd(), "%.9g", (double)r);
    RUN("float_mul", t_fmul(), "%.9g", (double)r);
    RUN("float_div", t_fdiv(), "%.9g", (double)r);
    RUN("float_to_int", t_f2i(), "%u", r);
    return 0;
}
