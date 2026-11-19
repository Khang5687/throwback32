// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// Throwback32 CPU speed test: integer ALU, branchy memory access, a double
// precision loop with a data-dependent exit, and memory copy bandwidth. Built
// three ways from this one source (tests/CMakeLists.txt, runtime/CMakeLists.txt)
// so the ARMv7 run under Throwback32 can be compared with native arm64.
//
// No arguments. Always exits 0; this is a timing tool, not a pass/fail test.
// Output, one line per workload and a last "total" line:
//   "<name> <seconds>s (<result>)"
// tools/phone/bench.sh parses that format. Every result is printed so the
// compiler cannot remove the loop that produced it.

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static double now_seconds(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

static uint32_t rotl32(uint32_t v, unsigned n) { return (v << n) | (v >> (32u - n)); }

// Integer ALU: a multiply, rotate, xor, add chain on one 32-bit state.
static uint32_t work_alu(void) {
    uint32_t h = 0x9e3779b9u, acc = 0;
    for (uint32_t i = 0; i < 90000000u; i++) {
        h = rotl32(h * 0x85ebca6bu + i, 13) ^ (h >> 7);
        acc += h & 0xffu;
    }
    return acc ^ h;
}

// Pointer chase over a single-cycle permutation, with a branch on the data.
#define CHASE_N (1u << 20)
static uint32_t chase_next[CHASE_N];

static uint32_t work_chase(void) {
    uint32_t seed = 12345u;
    for (uint32_t i = 0; i < CHASE_N; i++) chase_next[i] = i;
    // Sattolo's shuffle gives one cycle through every slot.
    for (uint32_t i = CHASE_N - 1; i > 0; i--) {
        seed = seed * 1664525u + 1013904223u;
        uint32_t j = (seed >> 8) % i;
        uint32_t t = chase_next[i];
        chase_next[i] = chase_next[j];
        chase_next[j] = t;
    }
    uint32_t pos = 0, odd = 0, even = 0;
    for (uint32_t i = 0; i < 12000000u; i++) {
        pos = chase_next[pos];
        if (pos & 1u) odd += pos; else even ^= pos;
    }
    return odd + even;
}

// Heapsort of pseudo-random 32-bit values, then a checksum of the order.
#define SORT_N 600000u
static uint32_t sort_data[SORT_N];

static void sift_down(uint32_t* a, uint32_t start, uint32_t end) {
    uint32_t root = start;
    for (;;) {
        uint32_t child = 2 * root + 1;
        if (child >= end) return;
        if (child + 1 < end && a[child] < a[child + 1]) child++;
        if (a[root] >= a[child]) return;
        uint32_t t = a[root]; a[root] = a[child]; a[child] = t;
        root = child;
    }
}

static uint32_t work_sort(void) {
    uint32_t s = 2463534242u;
    for (uint32_t i = 0; i < SORT_N; i++) {
        s ^= s << 13; s ^= s >> 17; s ^= s << 5;
        sort_data[i] = s;
    }
    for (uint32_t i = SORT_N / 2; i-- > 0;) sift_down(sort_data, i, SORT_N);
    for (uint32_t end = SORT_N - 1; end > 0; end--) {
        uint32_t t = sort_data[0]; sort_data[0] = sort_data[end]; sort_data[end] = t;
        sift_down(sort_data, 0, end);
    }
    uint32_t sum = 0;
    for (uint32_t i = 0; i < SORT_N; i++) sum = sum * 31u + sort_data[i];
    return sum;
}

// Double precision escape-time iteration over a small grid: multiply, add and a
// compare that ends each point's loop at a different step.
static uint32_t work_escape(void) {
    uint32_t total = 0;
    for (int y = 0; y < 700; y++) {
        for (int x = 0; x < 700; x++) {
            double cr = -2.1 + 3.0 * (double)x / 700.0;
            double ci = -1.2 + 2.4 * (double)y / 700.0;
            double zr = 0.0, zi = 0.0;
            uint32_t n = 0;
            while (n < 150 && zr * zr + zi * zi < 4.0) {
                double t = zr * zr - zi * zi + cr;
                zi = 2.0 * zr * zi + ci;
                zr = t;
                n++;
            }
            total += n;
        }
    }
    return total;
}

// Copy bandwidth: move a 3 MiB block between two buffers at a moving offset.
#define COPY_BYTES (3u << 20)
static unsigned char copy_src[COPY_BYTES + 256];
static unsigned char copy_dst[COPY_BYTES + 256];

static uint32_t work_copy(void) {
    for (uint32_t i = 0; i < sizeof copy_src; i++) copy_src[i] = (unsigned char)(i * 7u + 3u);
    uint32_t sum = 0;
    for (uint32_t pass = 0; pass < 900u; pass++) {
        uint32_t off = (pass * 37u) & 0xffu;
        memcpy(copy_dst + (off & 0x3fu), copy_src + off, COPY_BYTES);
        sum += copy_dst[(pass * 4099u) % COPY_BYTES];
        copy_src[pass] ^= (unsigned char)sum;
    }
    return sum;
}

int main(void) {
    static const struct {
        const char* name;
        uint32_t (*fn)(void);
    } tests[] = {
        {"alu_chain", work_alu},
        {"pointer_chase", work_chase},
        {"heapsort", work_sort},
        {"double_escape", work_escape},
        {"memcpy_3MiB", work_copy},
    };
    double begin = now_seconds();
    for (unsigned i = 0; i < sizeof tests / sizeof tests[0]; i++) {
        double t0 = now_seconds();
        uint32_t r = tests[i].fn();
        double t1 = now_seconds();
        printf("%s %.3fs (%u)\n", tests[i].name, t1 - t0, r);
    }
    printf("total %.3fs\n", now_seconds() - begin);
    return 0;
}
