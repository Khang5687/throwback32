// Modified for Throwback32: AT_HWCAP, AT_HWCAP2 and the Features line report what the A32 JIT decodes: integer divide, VFPv4, 32 D registers, and the ARMv8 AES, PMULL, SHA1, SHA2 and CRC32 instructions (no LPAE).
// The core the JIT emulates, described in one place.
//
// Three places tell a guest what the CPU can do: the initial stack's AT_HWCAP,
// the getauxval HLE call, and /proc/cpuinfo. A library that reads one of them
// and gets a different answer than from another takes a code path the core does
// not implement, and the disagreement only shows up when that path runs -- an
// OpenSSL routine selected by AT_HWCAP2, or a NEON kernel selected by a missing
// "neon" token, faults thousands of instructions away from the cause.
#pragma once

#include <algorithm>
#include <cstdint>
#include <string>

namespace armbat {

// ARMv7-A with VFPv4 (32 D registers) and Advanced SIMD, plus the ARMv8 AArch32
// instructions the A32 frontend decodes in both ARM and Thumb: SDIV/UDIV, AESE/
// AESD/AESMC/AESIMC, VMULL.P64, SHA1C/P/M/H/SU0/SU1 (patches/dynarmic/0025),
// SHA256H/H2/SU0/SU1 and CRC32/CRC32C (Thumb CRC32 comes from
// patches/dynarmic/0003). SHA1 has to be there whenever SHA2 is: every core with
// the crypto extension has both, and code in the wild checks only the SHA2 bit
// before running SHA1 instructions (UC Browser's libunet does). Not reported:
// LPAE (LDRD/STRD are not promised to be single-copy atomic) and VFPv3D16,
// which contradicts VFPD32. An arm64 kernel reports this set (plus those two and
// evtstrm) to a 32-bit process, so a library that picks its code path by HWCAP
// takes a device's.
constexpr std::uint32_t kGuestHwcap = (1u << 0)   // SWP
                                      | (1u << 1)  // HALF
                                      | (1u << 2)  // THUMB
                                      | (1u << 4)  // FAST_MULT
                                      | (1u << 6)  // VFP
                                      | (1u << 7)  // EDSP
                                      | (1u << 11)  // THUMBEE
                                      | (1u << 12)  // NEON
                                      | (1u << 13)  // VFPv3
                                      | (1u << 15)  // TLS
                                      | (1u << 16)  // VFPv4
                                      | (1u << 17)  // IDIVA
                                      | (1u << 18)  // IDIVT
                                      | (1u << 19);  // VFPD32

constexpr std::uint32_t kGuestHwcap2 = (1u << 0)   // AES
                                       | (1u << 1)  // PMULL
                                       | (1u << 2)  // SHA1
                                       | (1u << 3)  // SHA2
                                       | (1u << 4);  // CRC32

// The same set in the vocabulary the kernel prints on the Features line. The
// order is the one an ARM kernel uses (HWCAP names, then HWCAP2 names), so a
// parser that looks for a token finds it wherever it looks in the list.
constexpr const char* kGuestCpuFeatures =
    "swp half thumb fastmult vfp edsp thumbee neon vfpv3 tls vfpv4 idiva idivt vfpd32 "
    "aes pmull sha1 sha2 crc32";

// Implementer 0x41, part 0xc09 (a Cortex-A9 id). cpufeatures matches on these
// to add optional features on top of the HWCAP; a Cortex-A9 adds none, so the
// Features line and AT_HWCAP/AT_HWCAP2 above are the whole answer.
inline std::string GuestCpuInfo(int cores) {
    // An emulated device with a hundred processors is not a device any
    // application was written for; the container's clone() has a fixed number
    // of thread slots anyway.
    cores = std::clamp(cores, 1, 8);
    std::string text;
    text.reserve(static_cast<std::size_t>(cores) * 192 + 96);
    for (int cpu = 0; cpu < cores; ++cpu) {
        text += "processor\t: " + std::to_string(cpu) + "\n";
        text += "Processor\t: ARMv7 Processor rev 0 (v7l)\n";
        text += "BogoMIPS\t: 38.40\n";
        text += "Features\t: ";
        text += kGuestCpuFeatures;
        text += "\nCPU implementer\t: 0x41\n";
        text += "CPU architecture: 7\n";
        text += "CPU variant\t: 0x0\n";
        text += "CPU part\t: 0xc09\n";
        text += "CPU revision\t: 0\n\n";
    }
    text += "Hardware\t: armbat\n";
    text += "Revision\t: 0000\n";
    text += "Serial\t\t: 0000000000000000\n";
    return text;
}

}  // namespace armbat
