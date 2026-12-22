// Modified for Throwback32: the suite's machine runs NEON under the standard FPSCR; checks 64-bit VQADD/VQSUB lanes; VADDHN/VSUBHN checked at their real lane width; Thumb CMP T2 with two low registers runs as a CMP; neon.pinned holds single ASIMD encodings to reference results; the absent-coprocessor trap's expected error is cleared so jit.error reports only unexpected ones; checks the A32 unprivileged loads/stores and the CPS / STM-user-registers forms in User mode; checks that UQADD8 leaves FPSCR.QC alone and that MRS in Thumb state reads T as zero; checks that VCVT to 16-bit fixed point sets FPSCR.IXC when it drops a fraction. The host fills the unaligned buffer with memcpy (a misaligned uint32_t store is undefined in C++; UBSan flagged it).
// Also: call.stack_args_below_sp (a call's stack arguments leave the caller's frame alone) and call.nested_at_safe_point (a call made at a safe point between slices nests and keeps the suspended run's registers).
// Also: jit.fault_at_page_edge (an access over the edge of the mapped pages faults at the first byte past it).
#include "armbat/selftest.h"

#include <chrono>
#include <csignal>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "armbat/a32_machine.h"
#include "armbat/detail/report.h"
#include "armbat/guest_arena.h"
#include "armbat/version.h"
#include "guest_blob.h"

extern "C" {
unsigned native_fib(unsigned n);
unsigned native_bench_int(unsigned iterations);
void native_bench_neon(short* dst, const short* a, const short* b, unsigned count, unsigned repeat);
unsigned native_bench_mem(unsigned* dst, const unsigned* src, unsigned count, unsigned repeat);
void native_bench_neon_reg(unsigned iterations);
}

namespace armbat {
namespace {

constexpr std::uint32_t kCodeAddr = 0x00001000;
constexpr std::uint32_t kCodeSize = 0x00010000;
constexpr std::uint32_t kStackAddr = 0x00100000;
constexpr std::uint32_t kStackSize = 0x00040000;
constexpr std::uint32_t kBufferA = 0x00200000;
constexpr std::uint32_t kBufferB = 0x00300000;
constexpr std::uint32_t kBufferC = 0x00400000;
constexpr std::uint32_t kBufferSize = 0x00100000;

std::uint32_t GuestSym(std::uint32_t offset) {
    return generated::kGuestLoadAddress + offset;
}

using detail::Format;
using detail::Reporter;

template <typename Fn>
double MeasureNs(Fn&& fn, int runs = 3) {
    double best = 1e30;
    for (int i = 0; i < runs; ++i) {
        const auto start = std::chrono::steady_clock::now();
        fn();
        const auto end = std::chrono::steady_clock::now();
        const double ns = std::chrono::duration<double, std::nano>(end - start).count();
        if (ns < best) {
            best = ns;
        }
    }
    return best;
}

}  // namespace

SuiteReport RunJitSelftest() {
    Reporter report;
    std::string header = std::string("armbat ") + VersionString() + " JIT selftest\n";

    GuestArena arena;
    if (!arena.Ok()) {
        report.Fail("arena.reserve",
                    Format("4 GiB PROT_NONE reservation failed: %s", arena.Error() ? arena.Error() : "?"));
        SuiteReport result;
        result.text = report.Text(header);
        result.failures = report.Failures();
        return result;
    }
    report.Pass("arena.reserve", Format("4 GiB reserved at %p", static_cast<void*>(arena.Base())));

    const bool mapped = arena.Map(kCodeAddr, kCodeSize) && arena.Map(kStackAddr, kStackSize) &&
                        arena.Map(kBufferA, kBufferSize) && arena.Map(kBufferB, kBufferSize) &&
                        arena.Map(kBufferC, kBufferSize);
    report.Check("arena.map", mapped, "code, stack and three 1 MiB buffers");
    if (!mapped) {
        SuiteReport result;
        result.text = report.Text(header);
        result.failures = report.Failures();
        return result;
    }

    // The suite checks ARMv7 semantics bit for bit, including Advanced SIMD's
    // flush to zero (neon.vadd_f32_ftz), so its machine keeps the standard
    // FPSCR for NEON; the container's default (neon_guest_fpcr) trades that away.
    A32Machine::Config strict_config;
    strict_config.neon_guest_fpcr = false;
    A32Machine machine(arena, strict_config);
    const std::uint32_t sp = kStackAddr + kStackSize - 64;
    machine.SetSp(sp);

    const bool code_loaded = machine.LoadCode(kCodeAddr, generated::kGuestBlob, generated::kGuestBlobSize);
    report.Check("jit.load", code_loaded,
                 Format("%u bytes at 0x%08x", generated::kGuestBlobSize, kCodeAddr));

    // --- Integer -------------------------------------------------------------
    const std::uint32_t add = machine.Call(GuestSym(generated::sym::add), {2, 3});
    report.Check("jit.add", add == 5, Format("add(2,3)=%u, halt=%s", add, machine.LastHaltReasonName().c_str()));
    if (!machine.LastError().empty()) {
        report.Fail("jit.add.error", machine.LastError());
    }

    const std::uint32_t fib20 = machine.Call(GuestSym(generated::sym::fib), {20});
    report.Check("jit.fib20", fib20 == 6765, Format("fib(20)=%u", fib20));

    const std::uint32_t fib30 = machine.Call(GuestSym(generated::sym::fib), {30});
    report.Check("jit.fib30", fib30 == 832040, Format("fib(30)=%u", fib30));

    // Thumb `cmp r0, r1` encoded T2 (0x4508), as clang's -O0 atomics emit it.
    const std::uint32_t cmp_equal = machine.Call(GuestSym(generated::sym::thumb_cmp_t2_low), {7, 7});
    const std::uint32_t cmp_differ = machine.Call(GuestSym(generated::sym::thumb_cmp_t2_low), {7, 9});
    report.Check("jit.thumb_cmp_t2_low", cmp_equal == 1 && cmp_differ == 0,
                 Format("cmp(7,7)=%u cmp(7,9)=%u, halt=%s", cmp_equal, cmp_differ,
                        machine.LastHaltReasonName().c_str()));
    // An MRC for a coprocessor the machine does not install (p7) is an
    // undefined instruction the guest can take as SIGILL; it used to stop the
    // emulator in an assertion. With no handler here the call ends on the trap
    // (exception 0, UndefinedInstruction), and the machine keeps working.
    const std::uint32_t coproc = machine.Call(GuestSym(generated::sym::coproc_absent), {});
    const std::string coproc_error = machine.LastError();
    const std::uint32_t after_coproc = machine.Call(GuestSym(generated::sym::add), {4, 5});
    report.Check("jit.coproc_absent_undef",
                 coproc != 1 && coproc_error.find("guest exception 0 ") != std::string::npos &&
                     after_coproc == 9,
                 Format("result=%u error=\"%s\" add(4,5) after=%u", coproc, coproc_error.c_str(),
                        after_coproc));
    // The trap's error is the expected one; jit.error at the end is for others.
    machine.ClearError();

    // --- Host calls into the guest ------------------------------------------
    // sum8(a..h): four arguments in r0-r3, four on the stack at sp. Its own
    // machine, with a return trap, at the end of the code area.
    {
        const std::uint32_t trap = kCodeAddr + kCodeSize - 4;
        const std::uint32_t sum8 = kCodeAddr + kCodeSize - 0x40;
        static constexpr std::uint32_t kSum8[] = {
            0xE0800001u,  // add r0, r0, r1
            0xE0800002u,  // add r0, r0, r2
            0xE0800003u,  // add r0, r0, r3
            0xE59D1000u,  // ldr r1, [sp]
            0xE0800001u,  // add r0, r0, r1
            0xE59D1004u,  // ldr r1, [sp, #4]
            0xE0800001u,  // add r0, r0, r1
            0xE59D1008u,  // ldr r1, [sp, #8]
            0xE0800001u,  // add r0, r0, r1
            0xE59D100Cu,  // ldr r1, [sp, #12]
            0xE0800001u,  // add r0, r0, r1
            0xE12FFF1Eu,  // bx lr
        };
        static constexpr std::uint32_t kHalt = 0xEFFFFFFFu;  // svc #0xffffff
        A32Machine calls(arena, strict_config);
        const bool room = generated::kGuestBlobSize <= kCodeSize - 0x40 &&
                          calls.LoadCode(sum8, kSum8, sizeof(kSum8)) &&
                          calls.LoadCode(trap, &kHalt, sizeof(kHalt));
        const std::uint32_t call_sp = kStackAddr + kStackSize / 2;
        calls.SetSp(call_sp);
        calls.SetReturnTrap(trap);
        // The caller's frame: the words at its sp and up.
        const auto plant = [&] {
            for (std::uint32_t i = 0; i < 4; ++i) {
                const std::uint32_t word = 0xCAFE0000u + i;
                std::memcpy(arena.Ptr(call_sp + 4 * i), &word, sizeof(word));
            }
        };
        const auto intact = [&] {
            for (std::uint32_t i = 0; i < 4; ++i) {
                std::uint32_t word = 0;
                std::memcpy(&word, arena.Ptr(call_sp + 4 * i), sizeof(word));
                if (word != 0xCAFE0000u + i) {
                    return false;
                }
            }
            return true;
        };
        const std::vector<std::uint32_t> eight{1, 2, 3, 4, 5, 6, 7, 8};

        plant();
        const std::uint32_t sum = room ? calls.CallFunction(sum8, eight) : 0;
        report.Check("call.stack_args_below_sp", room && sum == 36 && intact(),
                     Format("sum8=%u caller frame %s, error=\"%s\"", sum,
                            intact() ? "intact" : "overwritten", calls.LastError().c_str()));

        // A signal handler runs at a safe point between slices, where the
        // outer run is suspended (its Jit is not inside Run). A guest call made
        // from that handler (its svc: JNI, a callback) has to nest on the
        // handler's level, or it reuses the suspended run's registers and stack.
        const std::uint32_t handler = kCodeAddr + kCodeSize - 0x10;
        static constexpr std::uint32_t kHandler[] = {
            0xEF000001u,  // svc #1: the host calls sum8
            0xEF000002u,  // svc #2: the handler's sigreturn
        };
        const bool handler_loaded = room && calls.LoadCode(handler, kHandler, sizeof(kHandler));
        bool sigreturned = false;
        bool executing = false;
        std::uint32_t inner = 0;
        calls.AddSvcHandler([&](std::uint32_t svc, A32Machine& machine) {
            if (svc == 1) {
                executing = machine.Executing();
                inner = executing ? machine.CallNested(sum8, eight)
                                  : machine.CallFunction(sum8, eight);
                return true;
            }
            if (svc == 2) {
                sigreturned = machine.EndGuestContext();
                return true;
            }
            return false;
        });
        A32Machine::ContextEnd ended = A32Machine::ContextEnd::kStopped;
        calls.SetSafePointHandler([&](A32Machine& machine) {
            machine.TakePendingSignal();
            A32Machine::GuestContext context = machine.SaveContext();
            // The handler's sp sits inside its stack range, below the top.
            const std::uint32_t handler_top = call_sp - 0x4000;
            const std::uint32_t handler_sp = handler_top - 64;
            context.regs[13] = handler_sp;
            context.regs[15] = handler;
            context.cpsr = 0x10;  // User mode, ARM state
            ended = machine.RunGuestContext(context, handler_top - 0x4000, handler_top);
        });
        plant();
        calls.RequestSignal(SIGUSR1);
        const std::uint32_t fib =
            handler_loaded ? calls.CallFunction(GuestSym(generated::sym::fib), {20}) : 0;
        calls.SetSafePointHandler({});
        report.Check("call.nested_at_safe_point",
                     handler_loaded && sigreturned && ended == A32Machine::ContextEnd::kReturned &&
                         executing && inner == 36 && fib == 6765 && intact(),
                     Format("handler %s, Executing()=%d sum8=%u fib(20)=%u caller frame %s, "
                            "error=\"%s\"",
                            ended == A32Machine::ContextEnd::kReturned ? "returned" : "did not return",
                            executing ? 1 : 0, inner, fib, intact() ? "intact" : "overwritten",
                            calls.LastError().c_str()));
    }

    // An access over the end of the last mapped page faults at the first byte
    // past it, not at its own address.
    {
        struct EdgeCase {
            const char* name;
            std::uint32_t word;
            std::uint32_t before;  // how far below the edge r0 points
            const char* error;
        };
        static constexpr EdgeCase kEdges[] = {
            {"vstr d0", 0xED800B00u, 4, "write of 4 bytes to unmapped guest address 0x00500000"},
            {"vldr d0", 0xED900B00u, 4, "read of 4 bytes from unmapped guest address 0x00500000"},
            {"strd r2, r3", 0xE1C020F0u, 4, "write of 4 bytes to unmapped guest address 0x00500000"},
            {"ldr r1", 0xE5901000u, 2, "read of 2 bytes from unmapped guest address 0x00500000"},
            {"ldr r1 past it", 0xE5901000u, 0, "read of 4 bytes from unmapped guest address 0x00500000"},
        };
        static_assert(kBufferC + kBufferSize == 0x00500000u);
        const std::uint32_t at = kCodeAddr + kCodeSize - 0x60;
        A32Machine edge(arena, strict_config);
        edge.SetSp(sp);
        std::string wrong;
        for (const EdgeCase& test : kEdges) {
            const std::uint32_t code[] = {test.word, 0xE12FFF1Eu};  // bx lr
            if (generated::kGuestBlobSize > kCodeSize - 0x60 || !edge.LoadCode(at, code, sizeof(code))) {
                wrong = "no room for the code";
                break;
            }
            edge.ClearError();
            edge.Call(at, {kBufferC + kBufferSize - test.before});
            if (edge.LastError().find(test.error) == std::string::npos) {
                wrong += Format("%s: \"%s\"; ", test.name, edge.LastError().c_str());
            }
        }
        report.Check("jit.fault_at_page_edge", wrong.empty(), wrong.empty() ? "five accesses" : wrong);
    }

    // LDRT, LDRBT, LDRSHT, STRT, STRBT and a register-offset LDRT (Dynarmic
    // patch 0017): in User mode each is the plain post-indexed access. They
    // used to be undefined instructions.
    {
        auto* buf = reinterpret_cast<std::uint32_t*>(arena.Ptr(kBufferA));
        buf[0] = 0x11223344u;
        buf[1] = 0x8899AABBu;
        buf[2] = 0;
        buf[3] = 0xCCDDEEFFu;
        const std::uint32_t a = 0x11223344u;  // ldrt from buf[0], stored to buf[2] by strt
        const std::uint32_t b = 0xBBu;        // ldrbt from byte 4, stored to byte 12 by strbt
        const std::uint32_t c = 0xFFFF8899u;  // ldrsht from byte 6
        const std::uint32_t want = a ^ (b << 8) ^ c ^ (a >> 4) ^ a ^ 0xCCDDEEBBu;
        const std::uint32_t got = machine.Call(GuestSym(generated::sym::unpriv_ldst), {kBufferA});
        report.Check("jit.unpriv_ldst", got == want && buf[2] == a && buf[3] == 0xCCDDEEBBu,
                     Format("got=0x%08x want=0x%08x buf[2]=0x%08x buf[3]=0x%08x error=\"%s\"", got, want,
                            buf[2], buf[3], machine.LastError().c_str()));
    }
    // CPS in User mode does nothing; STM with user registers is UNPREDICTABLE
    // there and must trap (exception 1) like any undefined word, not abort
    // the emulator as it did (Dynarmic patch 0018).
    {
        const std::uint32_t cps = machine.Call(GuestSym(generated::sym::system_cps), {});
        const std::string cps_error = machine.LastError();
        machine.ClearError();
        const std::uint32_t stm = machine.Call(GuestSym(generated::sym::system_stm_usr), {});
        const std::string stm_error = machine.LastError();
        machine.ClearError();
        const std::uint32_t after = machine.Call(GuestSym(generated::sym::add), {4, 5});
        report.Check("jit.system_forms",
                     cps == 1 && cps_error.empty() && stm != 1 &&
                         stm_error.find("guest exception 1 ") != std::string::npos && after == 9,
                     Format("cps=%u (\"%s\") stm=%u error=\"%s\" add(4,5) after=%u", cps, cps_error.c_str(), stm,
                            stm_error.c_str(), after));
    }
    // UQADD8 saturating two lanes leaves FPSCR.QC clear (Dynarmic patch 0019:
    // the host's UQADD set it through the shared FPSR).
    {
        auto* out = reinterpret_cast<std::uint32_t*>(arena.Ptr(kBufferA));
        out[0] = out[1] = 0;
        const std::uint32_t qc = machine.Call(GuestSym(generated::sym::packed_sat_qc), {kBufferA, 0xF0102030u, 0x20F01000u});
        report.Check("jit.packed_sat_qc", qc == 0 && out[0] == 0xFFFF3030u && (out[1] & (1u << 27)) == 0,
                     Format("qc=%u sum=0x%08x fpscr=0x%08x error=\"%s\"", qc, out[0], out[1],
                            machine.LastError().c_str()));
    }
    // MRS APSR in Thumb state reads the execution state bits (IT, J, T) as
    // zero (Dynarmic patch 0020); T used to read as 1.
    {
        const std::uint32_t bits = machine.Call(GuestSym(generated::sym::thumb_mrs_apsr), {});
        report.Check("jit.thumb_mrs_apsr", bits == 0,
                     Format("execution state bits=0x%08x error=\"%s\"", bits, machine.LastError().c_str()));
    }
    // VCVT.S16.F32 #1 sets FPSCR.IXC when it drops a fraction the host's
    // wider conversion kept (Dynarmic patch 0021); an exact value leaves it
    // clear. Results are sign-extended to 32 bits.
    {
        struct Case {
            std::uint32_t bits, result, ixc;
        };
        constexpr Case kCases[] = {{0x3F400000u, 1u, 1u}, {0xBF400000u, 0xFFFFFFFFu, 1u}, {0x40000000u, 4u, 0u}};
        auto* out = reinterpret_cast<std::uint32_t*>(arena.Ptr(kBufferA));
        bool ok = true;
        std::string detail;
        for (const Case& c : kCases) {
            out[0] = out[1] = 0xDEADBEEFu;
            const std::uint32_t ixc = machine.Call(GuestSym(generated::sym::vcvt_s16_inexact), {kBufferA, c.bits});
            ok = ok && ixc == c.ixc && out[0] == c.result;
            detail += Format("0x%08x->0x%08x ixc=%u fpscr=0x%08x; ", c.bits, out[0], ixc, out[1]);
        }
        report.Check("jit.vcvt_s16_inexact", ok, detail + Format("error=\"%s\"", machine.LastError().c_str()));
    }

    // --- Scalar memory -------------------------------------------------------
    constexpr std::uint32_t kWords = 16384;
    auto* words = reinterpret_cast<std::uint32_t*>(arena.Ptr(kBufferA));
    std::uint32_t host_sum = 0;
    for (std::uint32_t i = 0; i < kWords; ++i) {
        words[i] = i * 2654435761u;
        host_sum += words[i];
    }

    const std::uint32_t guest_sum = machine.Call(GuestSym(generated::sym::mem_sum), {kBufferA, kWords});
    report.Check("mem.sum_aligned", guest_sum == host_sum,
                 Format("guest=%u host=%u", guest_sum, host_sum));

    // Unaligned base: ARMv7 permits unaligned LDR, so the sum must be identical.
    std::byte* const unaligned = arena.Ptr(kBufferA + 0x1001);
    std::uint32_t unaligned_host = 0;
    for (std::uint32_t i = 0; i < kWords; ++i) {
        const std::uint32_t word = i ^ 0xA5A5A5A5u;
        std::memcpy(unaligned + 4 * i, &word, sizeof(word));
        unaligned_host += word;
    }
    const std::uint32_t unaligned_guest =
        machine.Call(GuestSym(generated::sym::mem_sum), {kBufferA + 0x1001, kWords});
    report.Check("mem.sum_unaligned", unaligned_guest == unaligned_host,
                 Format("guest=%u host=%u", unaligned_guest, unaligned_host));

    // --- NEON ----------------------------------------------------------------
    constexpr std::uint32_t kSamples = 8192;
    auto* src_a = reinterpret_cast<std::int16_t*>(arena.Ptr(kBufferA));
    auto* src_b = reinterpret_cast<std::int16_t*>(arena.Ptr(kBufferB));
    auto* dst = reinterpret_cast<std::int16_t*>(arena.Ptr(kBufferC));
    for (std::uint32_t i = 0; i < kSamples; ++i) {
        src_a[i] = static_cast<std::int16_t>((i * 37) % 20000 - 10000);
        src_b[i] = static_cast<std::int16_t>(32767 - static_cast<int>(i % 3));
    }
    std::memset(dst, 0, kSamples * sizeof(std::int16_t));

    const std::uint32_t neon_halt = machine.Call(GuestSym(generated::sym::neon_vadd_i16), {kBufferC, kBufferA, kBufferB, kSamples});
    (void)neon_halt;
    bool neon_ok = true;
    for (std::uint32_t i = 0; i < kSamples; ++i) {
        const int expected = src_a[i] + src_b[i];
        if (dst[i] != static_cast<std::int16_t>(static_cast<std::uint16_t>(expected))) {
            neon_ok = false;
            report.Fail("neon.vadd_i16", Format("lane %u: got %d want %d", i, dst[i], expected));
            break;
        }
    }
    if (neon_ok) {
        report.Pass("neon.vadd_i16", Format("%u lanes", kSamples));
    }

    // Saturating add must clamp, not wrap.
    std::memset(dst, 0, kSamples * sizeof(std::int16_t));
    machine.Call(GuestSym(generated::sym::neon_qadd_i16), {kBufferC, kBufferA, kBufferB, kSamples});
    bool sat_ok = true;
    for (std::uint32_t i = 0; i < kSamples && sat_ok; ++i) {
        int expected = static_cast<int>(src_a[i]) + static_cast<int>(src_b[i]);
        if (expected > 32767) {
            expected = 32767;
        } else if (expected < -32768) {
            expected = -32768;
        }
        if (dst[i] != static_cast<std::int16_t>(expected)) {
            sat_ok = false;
            report.Fail("neon.qadd_i16", Format("lane %u: got %d want %d", i, dst[i], expected));
        }
    }
    if (sat_ok && neon_ok) {
        report.Pass("neon.qadd_i16", Format("%u lanes saturated", kSamples));
    }

    // 64-bit saturating add/sub (VQADD/VQSUB .U64/.S64). The pairs cross both
    // unsigned bounds and both signed bounds, so a wrapping or 32-bit result fails.
    {
        constexpr std::uint32_t kLanes = 8;
        constexpr std::uint64_t kA[kLanes] = {5, 0xfffffffffffffff0ull, 0x8000000000000003ull, 0x7fffffffffffffffull,
                                              0, 0x8000000000000000ull, 123456789, 0x7ffffffffffffff0ull};
        constexpr std::uint64_t kB[kLanes] = {10, 0x20, 0x7ffffffffffffff0ull, 1,
                                              0x8000000000000000ull, 1, 987654321, 0x20};
        auto* qa = reinterpret_cast<std::uint64_t*>(arena.Ptr(kBufferA));
        auto* qb = reinterpret_cast<std::uint64_t*>(arena.Ptr(kBufferB));
        auto* qd = reinterpret_cast<std::uint64_t*>(arena.Ptr(kBufferC));
        std::memcpy(qa, kA, sizeof(kA));
        std::memcpy(qb, kB, sizeof(kB));
        std::memset(qd, 0xa5, 4 * sizeof(kA));
        machine.Call(GuestSym(generated::sym::neon_qaddsub_64), {kBufferC, kBufferA, kBufferB, kLanes});
        const auto clamp_signed = [](__int128 value) {
            constexpr __int128 kMax = INT64_MAX;
            constexpr __int128 kMin = INT64_MIN;
            return static_cast<std::uint64_t>(static_cast<std::int64_t>(value > kMax ? kMax : value < kMin ? kMin : value));
        };
        const char* const kOps[4] = {"qsub.u64", "qadd.u64", "qsub.s64", "qadd.s64"};
        bool q64_ok = true;
        for (std::uint32_t op = 0; op < 4 && q64_ok; ++op) {
            for (std::uint32_t i = 0; i < kLanes && q64_ok; ++i) {
                const std::uint64_t a = kA[i];
                const std::uint64_t b = kB[i];
                const auto sa = static_cast<__int128>(static_cast<std::int64_t>(a));
                const auto sb = static_cast<__int128>(static_cast<std::int64_t>(b));
                std::uint64_t want = 0;
                switch (op) {
                case 0: want = a < b ? 0 : a - b; break;
                case 1: want = a + b < a ? UINT64_MAX : a + b; break;
                case 2: want = clamp_signed(sa - sb); break;
                default: want = clamp_signed(sa + sb); break;
                }
                const std::uint64_t got = qd[op * kLanes + i];
                if (got != want) {
                    q64_ok = false;
                    report.Fail("neon.qaddsub_64", Format("%s lane %u: got 0x%016llx want 0x%016llx", kOps[op], i,
                                                          static_cast<unsigned long long>(got),
                                                          static_cast<unsigned long long>(want)));
                }
            }
        }
        if (q64_ok) {
            report.Pass("neon.qaddsub_64", Format("%u lanes x 4 ops", kLanes));
        }
    }

    // Single ASIMD encodings the fork used to lack or misdecode (VQRSHL,
    // VQDMULL, VQDMLAL/VQDMLSL, VMULL.P64) or round wrongly (VRECPS/VRSQRTS:
    // product and difference rounded apart, not fused), pinned to results that
    // Unicorn and qemu-arm 8.2 both give for the same word and inputs
    // (tests/difftest). The saturating cases saturate at least one lane, so
    // FPSCR.QC is part of the answer; the float cases hold an inf * 0 lane.
    {
        struct Pin {
            const char* name;
            std::uint8_t in[48];  // q0, q1, q2 (accumulator)
            std::uint8_t want[16];  // q2 after
            std::uint32_t want_fpscr;
        };
        static constexpr Pin kPins[] = {
            {"vqrshl.s16",
             {0xff, 0x7f, 0x00, 0x40, 0x00, 0x80, 0x34, 0x12, 0xfd, 0xff, 0xff, 0x00, 0x01, 0x00, 0xff, 0xff,
              0x01, 0x00, 0x01, 0x00, 0x01, 0x00, 0xfc, 0xff, 0xff, 0xff, 0x08, 0x00, 0x0f, 0x00, 0xf0, 0xff},
             {0xff, 0x7f, 0xff, 0x7f, 0x00, 0x80, 0x23, 0x01, 0xff, 0xff, 0xff, 0x7f, 0xff, 0x7f, 0x00, 0x00},
             0x08000000},
            {"vqrshl.u8",
             {0xff, 0x80, 0x7f, 0x01, 0x10, 0xf0, 0x55, 0x03, 0x81, 0x40, 0xff, 0x00, 0x07, 0x09, 0xc0, 0x02,
              0x01, 0xff, 0xf9, 0x07, 0xfc, 0xfb, 0xf8, 0xfe, 0x80, 0x01, 0x7f, 0x08, 0xfd, 0xff, 0x01, 0x06},
             {0xff, 0x40, 0x01, 0x80, 0x01, 0x08, 0x00, 0x01, 0x00, 0x80, 0xff, 0x00, 0x01, 0x05, 0xff, 0x80},
             0x08000000},
            {"vqrshl.s64",
             {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x40, 0x89, 0x67, 0x45, 0x23, 0x01, 0x00, 0x00, 0x00,
              0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xfd, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff},
             {0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x7f, 0xf1, 0xac, 0x68, 0x24, 0x00, 0x00, 0x00, 0x00},
             0x08000000},
            {"vqdmull.s16",
             {0x00, 0x80, 0x00, 0x40, 0xfd, 0xff, 0xff, 0x7f, 0, 0, 0, 0, 0, 0, 0, 0,
              0x00, 0x80, 0x02, 0x00, 0x34, 0x12, 0xff, 0x7f, 0, 0, 0, 0, 0, 0, 0, 0},
             {0xff, 0xff, 0xff, 0x7f, 0x00, 0x00, 0x01, 0x00, 0xc8, 0x92, 0xff, 0xff, 0x02, 0x00, 0xfe, 0x7f},
             0x08000000},
            {"vqdmlal.s32",
             {0xff, 0xff, 0xff, 0x7f, 0x00, 0x00, 0x00, 0x80, 0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
              0xff, 0xff, 0xff, 0x7f, 0x00, 0x00, 0x00, 0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
              0xf0, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x7f, 0x05, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
             {0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x7f, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x7f},
             0x08000000},
            {"vqdmlsl.s16.scalar",
             {0x00, 0x80, 0x00, 0x10, 0xff, 0x7f, 0xfb, 0xff, 0, 0, 0, 0, 0, 0, 0, 0,
              0x11, 0x11, 0x00, 0x80, 0x22, 0x22, 0x33, 0x33, 0, 0, 0, 0, 0, 0, 0, 0,
              0x10, 0x00, 0x00, 0x80, 0x00, 0x00, 0x00, 0x10, 0x00, 0x00, 0x00, 0x00, 0xff, 0xff, 0xff, 0xff},
             {0x00, 0x00, 0x00, 0x80, 0x00, 0x00, 0x00, 0x20, 0x00, 0x00, 0xff, 0x7f, 0xff, 0xff, 0xfa, 0xff},
             0x08000000},
            {"vmull.p64",
             {0x98, 0xba, 0xdc, 0xfe, 0x21, 0x43, 0x65, 0x87, 0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x11,
              0x0f, 0x0f, 0x0f, 0x0f, 0xf0, 0xf0, 0xf0, 0xf0, 0x22, 0x22, 0x22, 0x22, 0x22, 0x22, 0x22, 0x22},
             {0x08, 0xf9, 0x0b, 0x05, 0x67, 0x56, 0x9b, 0xd5, 0x18, 0xd6, 0xe4, 0x55, 0x88, 0x86, 0x8b, 0x7a},
             0},
            {"vmull.p8",
             {0xff, 0x80, 0x53, 0xca, 0x01, 0x00, 0x11, 0xe5, 0, 0, 0, 0, 0, 0, 0, 0,
              0xff, 0x02, 0xca, 0x53, 0x77, 0x99, 0x11, 0x3c, 0, 0, 0, 0, 0, 0, 0, 0},
             {0x55, 0x55, 0x00, 0x01, 0x7e, 0x3f, 0x7e, 0x3f, 0x77, 0x00, 0x00, 0x00, 0x01, 0x01, 0x4c, 0x16},
             0},
            {"vrecps.f32",
             {0x28, 0x86, 0xd2, 0x36, 0x00, 0x00, 0x80, 0x7f, 0x01, 0x00, 0x00, 0x00, 0x1c, 0x56, 0x1e, 0x4a,
              0x46, 0x2b, 0xd6, 0x48, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x80, 0xff, 0xa0, 0x14, 0xa5, 0xbf},
             {0xf0, 0x7e, 0x40, 0xbf, 0x00, 0x00, 0x00, 0x40, 0x00, 0x00, 0x00, 0x40, 0x8b, 0x34, 0x4c, 0x4a},
             0x00000090},
            {"vrsqrts.f32",
             {0xec, 0x2b, 0xf3, 0x47, 0x00, 0x00, 0x00, 0x80, 0x01, 0x00, 0x00, 0x80, 0x45, 0x23, 0xc1, 0x7f,
              0x49, 0xef, 0xe7, 0xb8, 0x00, 0x00, 0x80, 0xff, 0x00, 0x00, 0x80, 0x7f, 0x00, 0x00, 0x80, 0x3f},
             {0xf6, 0x27, 0x06, 0x41, 0x00, 0x00, 0xc0, 0x3f, 0x00, 0x00, 0xc0, 0x3f, 0x00, 0x00, 0xc0, 0x7f},
             0x00000090},
        };
        auto* io = reinterpret_cast<std::uint8_t*>(arena.Ptr(kBufferA));
        std::uint32_t pinned = 0;
        for (std::uint32_t op = 0; op < std::size(kPins); ++op) {
            const Pin& pin = kPins[op];
            std::memset(io, 0xa5, 52);
            std::memcpy(io, pin.in, sizeof(pin.in));
            machine.Call(GuestSym(generated::sym::neon_pinned), {kBufferA, op});
            std::uint32_t fpscr = 0;
            std::memcpy(&fpscr, io + 48, sizeof(fpscr));
            const bool lanes_ok = std::memcmp(io + 32, pin.want, sizeof(pin.want)) == 0;
            const bool qc_ok = (fpscr & (1u << 27)) == (pin.want_fpscr & (1u << 27));
            if (lanes_ok && qc_ok) {
                ++pinned;
                continue;
            }
            std::string got;
            for (std::uint32_t i = 0; i < 16; ++i) {
                got += Format("%02x", io[32 + i]);
            }
            report.Fail("neon.pinned", Format("%s: q2=%s FPSCR=0x%08x (QC want %u)", pin.name, got.c_str(), fpscr,
                                              (pin.want_fpscr >> 27) & 1u));
        }
        if (pinned == std::size(kPins)) {
            report.Pass("neon.pinned", Format("%u encodings match the reference", pinned));
        }
    }

    // Narrowing add/sub (VADDHN/VRADDHN/VSUBHN.I16): each 16-bit lane of a is
    // added to (or has subtracted) the same lane of b at 16 bits, and the high
    // byte lands in an 8-bit lane of the D result: eight inputs, eight bytes.
    // Values straddle zero and the rounding midpoint so that a missing shift or
    // round constant cannot pass, and neither can a wrong lane width (the fork
    // once read .I16 as .I32 and .I32 as .I64).
    for (std::uint32_t i = 0; i < kSamples; ++i) {
        src_a[i] = static_cast<std::int16_t>((i % 2) ? 32767 : -32768);
        src_b[i] = static_cast<std::int16_t>((i % 5) * 9000 - 18000 + (i % 3) * 0x80);
    }
    const auto* dst_bytes = reinterpret_cast<const std::uint8_t*>(dst);
    const struct {
        const char* name;
        std::uint32_t entry;
        bool subtract;
        bool round;
    } narrow_cases[] = {
        {"neon.addhn_i16", GuestSym(generated::sym::neon_addhn_i16), false, false},
        {"neon.raddhn_i16", GuestSym(generated::sym::neon_raddhn_i16), false, true},
        {"neon.subhn_i16", GuestSym(generated::sym::neon_subhn_i16), true, false},
    };
    for (const auto& narrow : narrow_cases) {
        std::memset(dst, 0, kSamples * sizeof(std::int16_t));
        machine.Call(narrow.entry, {kBufferC, kBufferA, kBufferB, kSamples});
        bool narrow_ok = true;
        for (std::uint32_t i = 0; i < kSamples && narrow_ok; ++i) {
            const auto n = static_cast<std::uint16_t>(src_a[i]);
            const auto m = static_cast<std::uint16_t>(src_b[i]);
            std::uint16_t sum = static_cast<std::uint16_t>(narrow.subtract ? n - m : n + m);
            if (narrow.round) {
                sum = static_cast<std::uint16_t>(sum + 0x80u);
            }
            const auto want = static_cast<std::uint8_t>(sum >> 8);
            if (dst_bytes[i] != want) {
                narrow_ok = false;
                report.Fail(narrow.name, Format("lane %u: got 0x%02x want 0x%02x", i, dst_bytes[i], want));
            }
        }
        if (narrow_ok) {
            report.Pass(narrow.name, Format("%u lanes", kSamples));
        }
    }

    // FPSCR read-back: the guest must see the sticky QC flag it just set.
    for (std::uint32_t i = 0; i < 8; ++i) {
        src_a[i] = 32767;
        src_b[i] = 32767;
    }
    const std::uint32_t fpscr = machine.Call(GuestSym(generated::sym::read_fpscr_after_qadd),
                                             {kBufferA, kBufferB, 8});
    report.Check("fpsr.qc_sticky", (fpscr & (1u << 27)) != 0, Format("FPSCR=0x%08x", fpscr));

    const std::uint32_t cleared = machine.Call(GuestSym(generated::sym::fpscr_clear_after_saturation),
                                               {kBufferA, kBufferB});
    report.Check("fpsr.clear", (cleared & (1u << 27)) == 0, Format("FPSCR=0x%08x", cleared));

    // Float add, including denormals and infinities, compared bit-for-bit.
    // The host FPCR decides denormal handling unless the JIT masks it, so report
    // it explicitly; a guest must see ARMv7 defaults (FZ=0), not the host mode.
    std::uint64_t fpcr = 0;
#if defined(__aarch64__)
    __asm__ volatile("mrs %0, fpcr" : "=r"(fpcr));
#endif
    const bool host_fz = (fpcr & (1ull << 24)) != 0;
    report.Pass("host.fpcr", Format("FPCR=0x%llx FZ=%d", static_cast<unsigned long long>(fpcr), host_fz ? 1 : 0));
    if (host_fz) {
        const std::uint64_t relaxed = fpcr & ~(1ull << 24);
        __asm__ volatile("msr fpcr, %0" ::"r"(relaxed));
    }
    auto* fa = reinterpret_cast<float*>(arena.Ptr(kBufferA));
    auto* fb = reinterpret_cast<float*>(arena.Ptr(kBufferB));
    auto* fdst = reinterpret_cast<float*>(arena.Ptr(kBufferC));
    // ARMv7 Advanced SIMD always flushes denormals, regardless of FPSCR.FZ.
    const auto asimd = [](float value) {
        return std::fabs(value) < 1.17549435e-38f ? 0.0f : value;
    };
    std::vector<float> expected_neon(kSamples);
    for (std::uint32_t i = 0; i < kSamples; ++i) {
        fa[i] = static_cast<float>(i) * 0.125f;
        fb[i] = -(static_cast<float>(i) * 0.0625f);
        expected_neon[i] = asimd(asimd(fa[i]) + asimd(fb[i]));
    }
    fa[0] = 1e-40f;  // denormal input: ASIMD flushes it to zero
    fb[0] = 1e-40f;
    expected_neon[0] = 0.0f;
    fa[1] = 3.402823466e+38f;
    fb[1] = 3.402823466e+38f;
    expected_neon[1] = fa[1] + fb[1];  // +inf

    std::memset(fdst, 0, kSamples * sizeof(float));
    machine.Call(GuestSym(generated::sym::neon_vadd_f32), {kBufferC, kBufferA, kBufferB, kSamples});
    bool float_ok = true;
    for (std::uint32_t i = 0; i < kSamples && float_ok; ++i) {
        if (std::memcmp(&fdst[i], &expected_neon[i], sizeof(float)) != 0) {
            float_ok = false;
            report.Fail("neon.vadd_f32_ftz",
                        Format("lane %u: got %g want %g", i, fdst[i], expected_neon[i]));
        }
    }
    if (float_ok) {
        report.Pass("neon.vadd_f32_ftz", Format("%u lanes, denormals flushed", kSamples));
    }

    // Scalar VFP honours FPSCR.FZ; the reset value is 0, so denormals survive.
    std::vector<float> expected_vfp(kSamples);
    for (std::uint32_t i = 0; i < kSamples; ++i) {
        expected_vfp[i] = fa[i] + fb[i];
    }
    std::memset(fdst, 0, kSamples * sizeof(float));
    machine.Call(GuestSym(generated::sym::vfp_add_f32), {kBufferC, kBufferA, kBufferB, kSamples});
    bool vfp_ok = true;
    for (std::uint32_t i = 0; i < kSamples && vfp_ok; ++i) {
        if (std::memcmp(&fdst[i], &expected_vfp[i], sizeof(float)) != 0) {
            vfp_ok = false;
            report.Fail("vfp.vadd_f32_denormal",
                        Format("lane %u: got %g want %g", i, fdst[i], expected_vfp[i]));
        }
    }
    if (vfp_ok) {
        report.Pass("vfp.vadd_f32_denormal", Format("%u lanes bit-exact", kSamples));
    }
    if (host_fz) {
        __asm__ volatile("msr fpcr, %0" ::"r"(fpcr));
    }

    // --- Benchmarks ----------------------------------------------------------
    constexpr std::uint32_t kIntIterations = 2000000;
    const std::uint32_t guest_int_warm = machine.Call(GuestSym(generated::sym::bench_int), {kIntIterations});
    const std::uint32_t native_int = native_bench_int(kIntIterations);
    report.Check("bench.int_correct", guest_int_warm == native_int,
                 Format("guest=%u native=%u", guest_int_warm, native_int));

    machine.ResetStats();
    const double guest_int_ns = MeasureNs([&] {
        machine.Call(GuestSym(generated::sym::bench_int), {kIntIterations});
    });
    const std::uint64_t guest_int_ticks = machine.RetiredTicks();
    const double native_int_ns = MeasureNs([&] {
        volatile unsigned sink = native_bench_int(kIntIterations);
        (void)sink;
    });

    const double guest_ns_per_iter = guest_int_ns / kIntIterations;
    const double native_ns_per_iter = native_int_ns / kIntIterations;
    report.Pass("bench.int",
                Format("guest %.3f ns/iter, native %.3f ns/iter, ratio %.2fx, %.2f GIPS",
                       guest_ns_per_iter, native_ns_per_iter,
                       guest_ns_per_iter / native_ns_per_iter,
                       guest_int_ticks / guest_int_ns));

    // Cold translation cost: a fresh block for fib(200000) is compiled once.
    machine.ClearCache();
    const auto cold_start = std::chrono::steady_clock::now();
    machine.Call(GuestSym(generated::sym::fib), {200000});
    const auto cold_end = std::chrono::steady_clock::now();
    const double cold_ms = std::chrono::duration<double, std::milli>(cold_end - cold_start).count();
    report.Pass("bench.cold_fib", Format("%.3f ms including translation of %u bytes",
                                         cold_ms, generated::kGuestBlobSize));

    // NEON throughput
    constexpr std::uint32_t kNeonCount = 65536;
    constexpr std::uint32_t kNeonRepeat = 200;
    auto* neon_a = reinterpret_cast<std::int16_t*>(arena.Ptr(kBufferA));
    auto* neon_b = reinterpret_cast<std::int16_t*>(arena.Ptr(kBufferB));
    auto* neon_dst = reinterpret_cast<std::int16_t*>(arena.Ptr(kBufferC));
    for (std::uint32_t i = 0; i < kNeonCount; ++i) {
        neon_a[i] = static_cast<std::int16_t>(i % 1000);
        neon_b[i] = static_cast<std::int16_t>((i * 7) % 1000);
    }

    const double guest_neon_ns = MeasureNs([&] {
        machine.Call(GuestSym(generated::sym::bench_neon), {kBufferC, kBufferA, kBufferB, kNeonCount, kNeonRepeat});
    });
    const double native_neon_ns = MeasureNs([&] {
        native_bench_neon(neon_dst, neon_a, neon_b, kNeonCount, kNeonRepeat);
    });
    const double neon_items = static_cast<double>(kNeonCount) * kNeonRepeat;
    report.Pass("bench.neon",
                Format("%.2f Gop/s guest, %.2f Gop/s native, ratio %.2fx",
                        neon_items / guest_neon_ns, neon_items / native_neon_ns,
                        guest_neon_ns / native_neon_ns));

    // Register-only NEON, to separate ALU throughput from vector load/store cost.
    constexpr std::uint32_t kNeonRegIters = 1000000;
    machine.Call(GuestSym(generated::sym::bench_neon_reg), {kNeonRegIters});
    const double guest_neon_reg_ns = MeasureNs([&] {
        machine.Call(GuestSym(generated::sym::bench_neon_reg), {kNeonRegIters});
    });
    report.Pass("bench.neon_reg",
                Format("guest %.3f ns/iter for %u vops (native loop is optimised away)",
                       guest_neon_reg_ns / kNeonRegIters, 2u));

    // Same loop with a 9x larger vector body: flat ns/iter means dispatch-bound.
    constexpr std::uint32_t kNeonHeavyIters = 500000;
    machine.Call(GuestSym(generated::sym::bench_neon_heavy), {kNeonHeavyIters});
    const double guest_heavy_ns = MeasureNs([&] {
        machine.Call(GuestSym(generated::sym::bench_neon_heavy), {kNeonHeavyIters});
    });
    report.Pass("bench.neon_heavy",
                Format("guest %.3f ns/iter, %.2f ns per vector op (9 vops/iter)",
                       guest_heavy_ns / kNeonHeavyIters,
                       guest_heavy_ns / kNeonHeavyIters / 9.0));

    constexpr std::uint32_t kVfpIters = 1000000;
    machine.Call(GuestSym(generated::sym::bench_vfp_reg), {kVfpIters});
    const double guest_vfp_ns = MeasureNs([&] {
        machine.Call(GuestSym(generated::sym::bench_vfp_reg), {kVfpIters});
    });
    report.Pass("bench.vfp_reg",
                Format("guest %.3f ns/iter (4 scalar VFP ops/iter)", guest_vfp_ns / kVfpIters));

    // Does block linking explain the FP gap? If the FP loop is dispatch-bound,
    // disabling linking leaves it unchanged while the integer loop collapses.
    for (const bool linking : {true, false}) {
        A32Machine::Config link_config;
        link_config.block_linking = linking;
        A32Machine link_probe(arena, link_config);
        link_probe.SetSp(sp);
        if (!link_probe.LoadCode(kCodeAddr, generated::kGuestBlob, generated::kGuestBlobSize)) {
            report.Fail("bench.linking", "probe could not load code");
            continue;
        }
        constexpr std::uint32_t kLinkIters = 500000;
        link_probe.Call(GuestSym(generated::sym::bench_int), {kLinkIters});
        const double int_ns = MeasureNs([&] {
            link_probe.Call(GuestSym(generated::sym::bench_int), {kLinkIters});
        });
        link_probe.Call(GuestSym(generated::sym::bench_vfp_reg), {kLinkIters});
        const double vfp_ns = MeasureNs([&] {
            link_probe.Call(GuestSym(generated::sym::bench_vfp_reg), {kLinkIters});
        });
        report.Pass("bench.linking",
                    Format("block_linking=%d: int %.3f ns/iter, vfp %.3f ns/iter",
                           linking ? 1 : 0, int_ns / kLinkIters, vfp_ns / kLinkIters));
    }

    // Memory throughput
    constexpr std::uint32_t kMemWords = 262144;
    constexpr std::uint32_t kMemRepeat = 8;
    auto* mem_src = reinterpret_cast<std::uint32_t*>(arena.Ptr(kBufferA));
    auto* mem_dst = reinterpret_cast<std::uint32_t*>(arena.Ptr(kBufferC));
    for (std::uint32_t i = 0; i < kMemWords; ++i) {
        mem_src[i] = i;
    }

    const double guest_mem_ns = MeasureNs([&] {
        machine.Call(GuestSym(generated::sym::bench_mem), {kBufferC, kBufferA, kMemWords, kMemRepeat});
    });
    const std::uint64_t mem_callback_reads = machine.CallbackReads();
    const std::uint64_t mem_callback_writes = machine.CallbackWrites();
    const double native_mem_ns = MeasureNs([&] {
        native_bench_mem(mem_dst, mem_src, kMemWords, kMemRepeat);
    });
    const double mem_bytes = static_cast<double>(kMemWords) * kMemRepeat * 8.0;
    report.Pass("bench.mem",
                Format("%.1f GiB/s guest, %.1f GiB/s native, host callbacks r=%llu w=%llu",
                        mem_bytes / guest_mem_ns, mem_bytes / native_mem_ns,
                        static_cast<unsigned long long>(mem_callback_reads),
                        static_cast<unsigned long long>(mem_callback_writes)));

    // Configuration matrix: quantifies what fastmem and cycle counting cost.
    struct Variant {
        bool fastmem;
        bool ticks;
    };
    const Variant variants[] = {{true, true}, {true, false}, {false, true}, {false, false}};
    constexpr std::uint32_t kProbeWords = 65536;
    constexpr std::uint32_t kProbeRepeat = 4;
    for (const Variant& variant : variants) {
        A32Machine::Config config;
        config.fastmem = variant.fastmem;
        config.cycle_counting = variant.ticks;
        A32Machine probe(arena, config);
        probe.SetSp(sp);
        if (!probe.LoadCode(kCodeAddr, generated::kGuestBlob, generated::kGuestBlobSize)) {
            report.Fail("bench.matrix", "probe could not load code");
            continue;
        }
        probe.Call(GuestSym(generated::sym::bench_mem), {kBufferC, kBufferA, kProbeWords, kProbeRepeat});
        probe.ResetStats();
        const double ns = MeasureNs([&] {
            probe.Call(GuestSym(generated::sym::bench_mem), {kBufferC, kBufferA, kProbeWords, kProbeRepeat});
        });
        const double gib = static_cast<double>(kProbeWords) * kProbeRepeat * 8.0 / ns;
        report.Pass("bench.matrix",
                    Format("fastmem=%d cycle_counting=%d: %.1f GiB/s, callbacks r=%llu w=%llu",
                           variant.fastmem ? 1 : 0, variant.ticks ? 1 : 0, gib,
                           static_cast<unsigned long long>(probe.CallbackReads()),
                           static_cast<unsigned long long>(probe.CallbackWrites())));
    }

    if (!machine.LastError().empty()) {
        report.Fail("jit.error", machine.LastError());
    }

    SuiteReport result;
    result.text = report.Text(header);
    result.failures = report.Failures();
    return result;
}

}  // namespace armbat

