// Modified for Throwback32: adds neon_qaddsub_64 (64-bit VQADD/VQSUB lanes), neon_pinned (single ASIMD encodings pinned to reference results) and coproc_absent (an MRC for a coprocessor the machine does not install); corrects the VADDHN/VSUBHN lane comment; adds thumb_cmp_t2_low (Thumb CMP T2 with two low registers); adds unpriv_ldst (the A32 LDRT/STRT family) plus system_cps and system_stm_usr (CPS and STM with user registers, in User mode); adds packed_sat_qc (UQADD8 leaves FPSCR.QC alone) and thumb_mrs_apsr (MRS in Thumb state); adds vcvt_s16_inexact (VCVT to 16-bit fixed point sets FPSCR.IXC).
// Guest routines compiled as ARMv7 A32 and executed through the JIT.
//
// Contract: every exported function ends with SVC #0xFFFFFF after placing its
// result in r0. The host halts the JIT in CallSVC and reads r0. SVC #0 is
// reserved for the Linux syscall ABI (r7 = syscall number). No libc, no helper
// calls, no 64-bit division: the object must link with --no-undefined.
//
// Pointers below are 32-bit guest addresses; the host maps buffers inside the
// arena and passes their offsets.

#include <arm_neon.h>

typedef unsigned int u32;
typedef unsigned short u16;
typedef short s16;

#define GUEST_EXPORT __attribute__((noinline, used, visibility("default")))

static inline __attribute__((always_inline)) void guest_exit(u32 value) {
    __asm__ volatile("mov r0, %0\n\tsvc #0xFFFFFF" : : "r"(value) : "r0", "memory");
    __builtin_unreachable();
}

GUEST_EXPORT void add(u32 a, u32 b) {
    guest_exit(a + b);
}

// Iterative Fibonacci; exercises conditional execution and tight loops.
GUEST_EXPORT void fib(u32 n) {
    u32 a = 0;
    u32 b = 1;
    while (n-- != 0) {
        const u32 next = a + b;
        a = b;
        b = next;
    }
    guest_exit(a);
}

// Thumb `cmp r0, r1` in the T2 encoding (0x4508): two low registers make it
// UNPREDICTABLE on paper, but clang emits it (libc++'s -O0 atomic loops) and
// cores run it as a CMP. Returns 1 when a == b.
static __attribute__((target("thumb"), naked, noinline)) u32 thumb_cmp_t2_low_impl(u32 a, u32 b) {
    __asm__ volatile(
        "movs r2, #0\n\t"
        ".inst.n 0x4508\n\t"
        "it eq\n\t"
        "moveq r2, #1\n\t"
        "mov r0, r2\n\t"
        "bx lr\n\t");
}

GUEST_EXPORT void thumb_cmp_t2_low(u32 a, u32 b) {
    guest_exit(thumb_cmp_t2_low_impl(a, b));
}

// Scalar word loads; the host deliberately passes unaligned buffers too.
GUEST_EXPORT void mem_sum(const u32* words, u32 count) {
    u32 sum = 0;
    for (u32 i = 0; i < count; ++i) {
        sum += words[i];
    }
    guest_exit(sum);
}

GUEST_EXPORT void neon_vadd_i16(s16* dst, const s16* a, const s16* b, u32 count) {
    for (u32 i = 0; i + 8 <= count; i += 8) {
        const int16x8_t va = vld1q_s16(a + i);
        const int16x8_t vb = vld1q_s16(b + i);
        vst1q_s16(dst + i, vaddq_s16(va, vb));
    }
    guest_exit(0);
}

// Saturating add: fixes the ARMv7 semantics the host must reproduce.
GUEST_EXPORT void neon_qadd_i16(s16* dst, const s16* a, const s16* b, u32 count) {
    for (u32 i = 0; i + 8 <= count; i += 8) {
        const int16x8_t va = vld1q_s16(a + i);
        const int16x8_t vb = vld1q_s16(b + i);
        vst1q_s16(dst + i, vqaddq_s16(va, vb));
    }
    guest_exit(0);
}

// 64-bit saturating add/sub: ARMv7 allows .U64/.S64 lanes for VQADD/VQSUB, and
// Firefox's libxul runs VQSUB.U64. For each lane pair i, dst holds four
// blocks of count results: qsub.u64, qadd.u64, qsub.s64, qadd.s64.
GUEST_EXPORT void neon_qaddsub_64(uint64_t* dst, const uint64_t* a, const uint64_t* b, u32 count) {
    for (u32 i = 0; i + 2 <= count; i += 2) {
        const uint64x2_t ua = vld1q_u64(a + i);
        const uint64x2_t ub = vld1q_u64(b + i);
        const int64x2_t sa = vreinterpretq_s64_u64(ua);
        const int64x2_t sb = vreinterpretq_s64_u64(ub);
        vst1q_u64(dst + i, vqsubq_u64(ua, ub));
        vst1q_u64(dst + count + i, vqaddq_u64(ua, ub));
        vst1q_u64(dst + 2 * count + i, vreinterpretq_u64_s64(vqsubq_s64(sa, sb)));
        vst1q_u64(dst + 3 * count + i, vreinterpretq_u64_s64(vqaddq_s64(sa, sb)));
    }
    guest_exit(0);
}

// Narrowing add/sub (.I16): the high byte of each 16-bit sum, eight inputs to
// eight bytes (stored through an s16 pointer, four slots). The fork used to lack
// these encodings entirely, which halted a Unity worker thread mid-work.
GUEST_EXPORT void neon_addhn_i16(s16* dst, const s16* a, const s16* b, u32 count) {
    for (u32 i = 0; i + 8 <= count; i += 8) {
        vst1_s16(dst + i / 2, vaddhn_s16(vld1q_s16(a + i), vld1q_s16(b + i)));
    }
    guest_exit(0);
}

GUEST_EXPORT void neon_raddhn_i16(s16* dst, const s16* a, const s16* b, u32 count) {
    for (u32 i = 0; i + 8 <= count; i += 8) {
        vst1_s16(dst + i / 2, vraddhn_s16(vld1q_s16(a + i), vld1q_s16(b + i)));
    }
    guest_exit(0);
}

GUEST_EXPORT void neon_subhn_i16(s16* dst, const s16* a, const s16* b, u32 count) {
    for (u32 i = 0; i + 8 <= count; i += 8) {
        vst1_s16(dst + i / 2, vsubhn_s16(vld1q_s16(a + i), vld1q_s16(b + i)));
    }
    guest_exit(0);
}

// One ASIMD instruction, as a raw word so the assembler's architecture level
// does not matter (VMULL.P64 is a crypto-extension encoding). In: q0 =
// io[0..15], q1 = io[16..31], q2 = io[32..47], FPSCR = 0. Out: q2 in
// io[32..47], FPSCR in io[48..51]. The selftest holds the words' meaning and
// the reference results, in the same order as the cases here.
#define NEON_PIN(word)                                                              \
    __asm__ volatile("mov r1, #0\n\tvmsr fpscr, r1\n\t"                             \
                     "vld1.8 {d0-d3}, [%0]\n\t"                                     \
                     "add r1, %0, #32\n\tvld1.8 {d4-d5}, [r1]\n\t"                  \
                     ".inst " #word "\n\t"                                          \
                     "vst1.8 {d4-d5}, [r1]\n\tvmrs r2, fpscr\n\tstr r2, [%0, #48]" \
                     : : "r"(io) : "r1", "r2", "d0", "d1", "d2", "d3", "d4", "d5", "memory")

GUEST_EXPORT void neon_pinned(unsigned char* io, u32 op) {
    switch (op) {
    case 0: NEON_PIN(0xf2124550); break;  // vqrshl.s16 q2, q0, q1
    case 1: NEON_PIN(0xf3024550); break;  // vqrshl.u8 q2, q0, q1
    case 2: NEON_PIN(0xf2324550); break;  // vqrshl.s64 q2, q0, q1
    case 3: NEON_PIN(0xf2904d02); break;  // vqdmull.s16 q2, d0, d2
    case 4: NEON_PIN(0xf2a04902); break;  // vqdmlal.s32 q2, d0, d2
    case 5: NEON_PIN(0xf290474a); break;  // vqdmlsl.s16 q2, d0, d2[1]
    case 6: NEON_PIN(0xf2a04e02); break;  // vmull.p64 q2, d0, d2
    case 7: NEON_PIN(0xf2804e02); break;  // vmull.p8 q2, d0, d2
    case 8: NEON_PIN(0xf2004f52); break;  // vrecps.f32 q2, q0, q1
    case 9: NEON_PIN(0xf2204f52); break;  // vrsqrts.f32 q2, q0, q1
    default: break;
    }
    guest_exit(0);
}

GUEST_EXPORT void neon_vadd_f32(float* dst, const float* a, const float* b, u32 count) {
    for (u32 i = 0; i + 4 <= count; i += 4) {
        const float32x4_t va = vld1q_f32(a + i);
        const float32x4_t vb = vld1q_f32(b + i);
        vst1q_f32(dst + i, vaddq_f32(va, vb));
    }
    guest_exit(0);
}

// Scalar VFP add. Unlike Advanced SIMD, VFP honours FPSCR.FZ, so with the
// default FPSCR denormals survive; this is the case the JIT must not flush.
GUEST_EXPORT void vfp_add_f32(float* dst, const float* a, const float* b, u32 count) {
    for (u32 i = 0; i < count; ++i) {
        dst[i] = a[i] + b[i];
    }
    guest_exit(0);
}
// Integer throughput: LCG plus xor-shift, one dependent chain.
GUEST_EXPORT void bench_int(u32 iterations) {
    u32 acc = 1;
    for (u32 i = 0; i < iterations; ++i) {
        acc = acc * 1664525u + 1013904223u;
        acc ^= acc >> 13;
    }
    guest_exit(acc);
}

// NEON throughput with explicit dependency on the destination buffer.
GUEST_EXPORT void bench_neon(s16* dst, const s16* a, const s16* b, u32 count, u32 repeat) {
    for (u32 r = 0; r < repeat; ++r) {
        for (u32 i = 0; i + 8 <= count; i += 8) {
            const int16x8_t va = vld1q_s16(a + i);
            const int16x8_t vb = vld1q_s16(b + i);
            vst1q_s16(dst + i, vqaddq_s16(va, vb));
        }
    }
    guest_exit(0);
}

// Memory throughput over a flat buffer.
GUEST_EXPORT void bench_mem(u32* dst, const u32* src, u32 count, u32 repeat) {
    u32 sum = 0;
    for (u32 r = 0; r < repeat; ++r) {
        for (u32 i = 0; i < count; ++i) {
            const u32 value = src[i] + r;
            dst[i] = value;
            sum += value;
        }
    }
    guest_exit(sum);
}


// Register-only NEON: no memory traffic, isolates ALU throughput.
GUEST_EXPORT void bench_neon_reg(u32 iterations) {
    int16x8_t acc = vdupq_n_s16(1);
    int16x8_t step = vdupq_n_s16(3);
    const int16x8_t one = vdupq_n_s16(1);
    for (u32 i = 0; i < iterations; ++i) {
        acc = vqaddq_s16(acc, step);
        step = vaddq_s16(step, one);
    }
    s16 tmp[8];
    vst1q_s16(tmp, acc);
    guest_exit((u32)tmp[0]);
}


// Heavy register-only NEON body: if per-iteration cost stays flat while the
// body grows, the overhead is block dispatch, not the vector ops themselves.
GUEST_EXPORT void bench_neon_heavy(u32 iterations) {
    int16x8_t a0 = vdupq_n_s16(1), a1 = vdupq_n_s16(2), a2 = vdupq_n_s16(3), a3 = vdupq_n_s16(4);
    int16x8_t step = vdupq_n_s16(1);
    const int16x8_t one = vdupq_n_s16(1);
    for (u32 i = 0; i < iterations; ++i) {
        a0 = vqaddq_s16(a0, step);
        a1 = vqsubq_s16(a1, step);
        a2 = vqaddq_s16(a2, step);
        a3 = vqsubq_s16(a3, step);
        a0 = vqaddq_s16(a0, one);
        a1 = vqsubq_s16(a1, one);
        a2 = vqaddq_s16(a2, one);
        a3 = vqsubq_s16(a3, one);
        step = vaddq_s16(step, one);
    }
    s16 tmp[8];
    vst1q_s16(tmp, vqaddq_s16(vqaddq_s16(a0, a1), vqaddq_s16(a2, a3)));
    guest_exit((u32)tmp[0]);
}

// Scalar VFP loop with the same shape: separates "any FP state" from "NEON".
GUEST_EXPORT void bench_vfp_reg(u32 iterations) {
    float a0 = 1.0f, a1 = 2.0f, a2 = 3.0f, a3 = 4.0f;
    float step = 0.001f;
    for (u32 i = 0; i < iterations; ++i) {
        a0 += step;
        a1 -= step;
        a2 += step;
        a3 -= step;
        step *= 1.0000001f;
    }
    guest_exit((u32)(a0 + a1 + a2 + a3));
}

// Reads FPSCR back from the guest after a saturating add. QC (bit 27) must be
// set; this is what proves the FPSR handling is still correct after Armbat's
// block-entry MSR removal.
GUEST_EXPORT void read_fpscr_after_qadd(const s16* a, const s16* b, u32 count) {
    s16 tmp[8];
    for (u32 i = 0; i + 8 <= count; i += 8) {
        vst1q_s16(tmp, vqaddq_s16(vld1q_s16(a + i), vld1q_s16(b + i)));
    }
    u32 fpscr;
    __asm__ volatile("vmrs %0, fpscr" : "=r"(fpscr));
    guest_exit(fpscr);
}

// Saturates (sets QC), then clears FPSCR: the read-back must be zero, proving
// that no stale host flags are resurrected by the deferred spill.
GUEST_EXPORT void fpscr_clear_after_saturation(const s16* a, const s16* b) {
    s16 tmp[8];
    vst1q_s16(tmp, vqaddq_s16(vld1q_s16(a), vld1q_s16(b)));
    u32 zero = 0;
    __asm__ volatile("vmsr fpscr, %0" ::"r"(zero) : "memory");
    u32 fpscr;
    __asm__ volatile("vmrs %0, fpscr" : "=r"(fpscr));
    guest_exit(fpscr);
}

// MRC p7, 0, r0, c1, c0, 0. Coprocessor 7 is not installed, so the CPU must
// refuse the word as an undefined instruction (SIGILL for the guest) instead of
// stopping the emulator. Exits with 1 only if the word ran.
GUEST_EXPORT void coproc_absent(void) {
#if defined(__thumb__)
    __asm__ volatile(".inst.w 0xee110710" : : : "r0", "memory");
#else
    __asm__ volatile(".inst 0xee110710" : : : "r0", "memory");
#endif
    guest_exit(1);
}

// The A32 unprivileged loads and stores. In User mode each is the plain
// post-indexed access; the JIT used to refuse them as undefined. Walks buf
// with every form below and returns what it loaded, mixed with where the base
// register ended (0 when every writeback happened).
static __attribute__((target("arm"), noinline)) u32 unpriv_ldst_impl(u32* buf) {
    u32 p = (u32)buf;
    u32 a, b, c, d;
    const u32 k = 2;
    __asm__ volatile(
        "ldrt %[a], [%[p]], #4\n\t"           // a = buf[0]; p = byte 4
        "ldrbt %[b], [%[p]], #2\n\t"          // b = byte 4; p = byte 6
        "ldrsht %[c], [%[p]], #2\n\t"         // c = signed halfword at byte 6; p = byte 8
        "strt %[a], [%[p]], #4\n\t"           // buf[2] = a; p = byte 12
        "strbt %[b], [%[p]], #-12\n\t"        // byte 12 = b; p = byte 0
        "ldrt %[d], [%[p]], %[k], lsl #2\n\t" // d = buf[0]; p = byte 8
        : [p] "+r"(p), [a] "=&r"(a), [b] "=&r"(b), [c] "=&r"(c), [d] "=&r"(d)
        : [k] "r"(k)
        : "memory");
    return a ^ (b << 8) ^ c ^ (d >> 4) ^ buf[2] ^ buf[3] ^ (p - (u32)buf - 8);
}

GUEST_EXPORT void unpriv_ldst(u32* buf) {
    guest_exit(unpriv_ldst_impl(buf));
}

// CPS #0x13 does nothing in User mode, so this exits with 1.
GUEST_EXPORT void system_cps(void) {
    __asm__ volatile(".inst 0xf1020013" : : : "memory");
    guest_exit(1);
}

// STMIA r0, {r1}^ (user registers) is UNPREDICTABLE in User mode: the guest
// must get SIGILL; it used to abort the emulator. Exits with 1 only if it ran.
GUEST_EXPORT void system_stm_usr(void) {
    __asm__ volatile(".inst 0xe8c00002" : : : "memory");
    guest_exit(1);
}

// UQADD8 saturates two of its four lanes and must leave FPSCR.QC clear: the
// host's saturating instruction set QC (Dynarmic patch 0019). out[0] = sum,
// out[1] = FPSCR afterwards; exits with the QC bit.
GUEST_EXPORT void packed_sat_qc(u32* out, u32 a, u32 b) {
    u32 sum, fpscr;
    __asm__ volatile("mov r3, #0\n\tvmsr fpscr, r3\n\t"
                     "uqadd8 %0, %2, %3\n\t"
                     "vmrs %1, fpscr"
                     : "=&r"(sum), "=&r"(fpscr)
                     : "r"(a), "r"(b)
                     : "r3", "memory");
    out[0] = sum;
    out[1] = fpscr;
    guest_exit((fpscr >> 27) & 1);
}

// VCVT.S16.F32 with one fraction bit: 0.75 becomes 1 and drops a half, so
// FPSCR.IXC must be set. The host converted with 16 more fraction bits, where
// 0.75 is exact, and left IXC clear (Dynarmic patch 0021). out[0] = the result
// bits, out[1] = FPSCR afterwards; exits with the IXC bit.
GUEST_EXPORT void vcvt_s16_inexact(u32* out, u32 bits) {
    u32 result, fpscr;
    __asm__ volatile("mov r3, #0\n\tvmsr fpscr, r3\n\t"
                     "vmov s0, %2\n\t"
                     "vcvt.s16.f32 s0, s0, #1\n\t"
                     "vmov %0, s0\n\t"
                     "vmrs %1, fpscr"
                     : "=&r"(result), "=&r"(fpscr)
                     : "r"(bits)
                     : "r3", "s0", "memory");
    out[0] = result;
    out[1] = fpscr;
    guest_exit((fpscr >> 4) & 1);
}

// MRS APSR in Thumb state: the execution state bits (IT, J, T) read as zero
// (Dynarmic patch 0020); the T bit used to read as 1.
static __attribute__((target("thumb"), noinline)) u32 thumb_mrs_apsr_impl(void) {
    u32 value;
    __asm__ volatile("mrs %0, apsr" : "=r"(value));
    return value;
}

GUEST_EXPORT void thumb_mrs_apsr(void) {
    guest_exit(thumb_mrs_apsr_impl() & 0x0700FC20u);
}
