// Throwback32: host halves of the fast-call shims (runtime/guest/fastmem.c,
// runtime/guest/fastmath.c). GPL-3, see COPYING.
//
// The guest shims sit in the global symbol group, so an application's calls to
// memcpy, sinf and friends reach them before bionic's own copies. A shim traps
// here by name (SVC 0xFFFE, name in r12) and the host does the work on the
// arena's memory directly.
//
// Memory functions answer "not handled" (0 in the flag register) whenever the
// host cannot reproduce the guest function exactly: a range that is not
// mapped, or memcpy with overlapping ranges, whose result on ARMv7 bionic is
// whatever its copy order gives. The shim then calls bionic's own function, so
// faults and odd cases behave as they did before.

#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>

#include "armbat/hle.h"

namespace armbat {
namespace {

bool Overlaps(std::uint32_t a, std::uint32_t b, std::uint32_t length) {
    const std::uint64_t left = a;
    const std::uint64_t right = b;
    return left < right + length && right < left + length;
}

float FloatArg(HleCall& call, std::size_t index) {
    return std::bit_cast<float>(call.Arg(index));
}

double DoubleArg(HleCall& call, std::size_t index) {
    const std::uint64_t bits =
        (static_cast<std::uint64_t>(call.Arg(index + 1)) << 32) | call.Arg(index);
    return std::bit_cast<double>(bits);
}

void ReturnFloat(HleCall& call, float value) {
    call.Return(std::bit_cast<std::uint32_t>(value));
}

void ReturnDouble(HleCall& call, double value) {
    const std::uint64_t bits = std::bit_cast<std::uint64_t>(value);
    call.ReturnPair(static_cast<std::uint32_t>(bits), static_cast<std::uint32_t>(bits >> 32));
}

// memcmp as bionic's ARMv7 assembly answers it: the difference of the first
// pair of bytes that differ, as unsigned bytes.
int CompareBytes(const unsigned char* left, const unsigned char* right, std::size_t length) {
    constexpr std::size_t kChunk = 64;
    std::size_t offset = 0;
    while (offset < length) {
        const std::size_t take = length - offset < kChunk ? length - offset : kChunk;
        if (std::memcmp(left + offset, right + offset, take) != 0) {
            for (std::size_t i = offset; i < offset + take; ++i) {
                if (left[i] != right[i]) {
                    return static_cast<int>(left[i]) - static_cast<int>(right[i]);
                }
            }
        }
        offset += take;
    }
    return 0;
}

}  // namespace

void RegisterFastCalls(HleRegistry& registry) {
    // (destination, source, length) -> r0 = 1 when done, 0 = "call bionic".
    registry.Add("tb32_memcpy", [](HleCall& call) {
        const std::uint32_t destination = call.Arg(0);
        const std::uint32_t source = call.Arg(1);
        const std::uint32_t length = call.Arg(2);
        std::byte* const to = call.Mapped(destination, length);
        std::byte* const from = call.Mapped(source, length);
        if (to == nullptr || from == nullptr || Overlaps(destination, source, length)) {
            call.Return(0);
            return;
        }
        std::memcpy(to, from, length);
        call.Return(1);
    });
    registry.Add("tb32_memmove", [](HleCall& call) {
        const std::uint32_t length = call.Arg(2);
        std::byte* const to = call.Mapped(call.Arg(0), length);
        std::byte* const from = call.Mapped(call.Arg(1), length);
        if (to == nullptr || from == nullptr) {
            call.Return(0);
            return;
        }
        std::memmove(to, from, length);
        call.Return(1);
    });
    // (destination, byte, length) -> r0 = handled.
    registry.Add("tb32_memset", [](HleCall& call) {
        const std::uint32_t length = call.Arg(2);
        std::byte* const to = call.Mapped(call.Arg(0), length);
        if (to == nullptr) {
            call.Return(0);
            return;
        }
        std::memset(to, static_cast<unsigned char>(call.Arg(1)), length);
        call.Return(1);
    });
    // (left, right, length) -> r0 = result, r1 = handled.
    registry.Add("tb32_memcmp", [](HleCall& call) {
        const std::uint32_t length = call.Arg(2);
        const std::byte* const left = call.Mapped(call.Arg(0), length);
        const std::byte* const right = call.Mapped(call.Arg(1), length);
        if (left == nullptr || right == nullptr) {
            call.ReturnPair(0, 0);
            return;
        }
        const int result = CompareBytes(reinterpret_cast<const unsigned char*>(left),
                                        reinterpret_cast<const unsigned char*>(right), length);
        call.ReturnPair(static_cast<std::uint32_t>(result), 1);
    });
    // (string) -> r0 = length, r1 = handled.
    registry.Add("tb32_strlen", [](HleCall& call) {
        std::uint64_t length = 0;
        if (!call.CStringLength(call.Arg(0), length)) {
            call.ReturnPair(0, 0);
            return;
        }
        call.ReturnPair(static_cast<std::uint32_t>(length), 1);
    });

    // libm, softfp: a float in r0, a double in r0:r1 (second one in r2:r3).
    registry.Add("tb32_sinf", [](HleCall& call) { ReturnFloat(call, ::sinf(FloatArg(call, 0))); });
    registry.Add("tb32_cosf", [](HleCall& call) { ReturnFloat(call, ::cosf(FloatArg(call, 0))); });
    registry.Add("tb32_sqrtf", [](HleCall& call) { ReturnFloat(call, ::sqrtf(FloatArg(call, 0))); });
    registry.Add("tb32_powf", [](HleCall& call) {
        ReturnFloat(call, ::powf(FloatArg(call, 0), FloatArg(call, 1)));
    });
    registry.Add("tb32_atan2f", [](HleCall& call) {
        ReturnFloat(call, ::atan2f(FloatArg(call, 0), FloatArg(call, 1)));
    });
    registry.Add("tb32_sin", [](HleCall& call) { ReturnDouble(call, ::sin(DoubleArg(call, 0))); });
    registry.Add("tb32_cos", [](HleCall& call) { ReturnDouble(call, ::cos(DoubleArg(call, 0))); });
    registry.Add("tb32_sqrt", [](HleCall& call) { ReturnDouble(call, ::sqrt(DoubleArg(call, 0))); });
    registry.Add("tb32_pow", [](HleCall& call) {
        ReturnDouble(call, ::pow(DoubleArg(call, 0), DoubleArg(call, 2)));
    });
    registry.Add("tb32_atan2", [](HleCall& call) {
        ReturnDouble(call, ::atan2(DoubleArg(call, 0), DoubleArg(call, 2)));
    });
}

}  // namespace armbat
