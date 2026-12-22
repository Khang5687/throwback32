// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// The guest's printf (runtime/src/hle/hle_format.h) writes what the host's
// does for the same flags, width, precision and value.
#include "property.h"

#include <cstdint>
#include <cstdio>
#include <string>

#include "hle_format.h"

namespace {

std::string OneInteger(prop::Random& random) {
    std::string flags = "%";
    for (const char flag : {'-', '+', ' ', '#', '0'}) {
        if (random.Chance(25)) {
            flags += flag;
        }
    }
    if (random.Chance(50)) {
        flags += std::to_string(random.Below(24));
    }
    if (random.Chance(40)) {
        flags += "." + std::to_string(random.Below(16));
    }
    const char kind = "diuxXo"[random.Below(6)];
    const bool wide = random.Chance(40);
    const bool with_l = random.Chance(50);
    const std::uint32_t low = random.Word();
    const std::uint32_t high = random.Word();
    const std::uint64_t value = (static_cast<std::uint64_t>(high) << 32) | low;

    // The guest's long is 32 bits: its %ld takes one word, the host's two.
    const std::string guest = flags + (wide ? "ll" : with_l ? "l" : "") + kind;
    char want[128];
    if (wide) {
        std::snprintf(want, sizeof want, (flags + "ll" + kind).c_str(), static_cast<unsigned long long>(value));
    } else {
        std::snprintf(want, sizeof want, (flags + kind).c_str(), low);
    }
    armbat::detail::ArgumentReader arguments;
    arguments.next32 = [&] { return low; };
    arguments.next64 = [&] { return value; };
    arguments.read_string = [](std::uint32_t, std::string&) { return false; };
    arguments.read_wide = arguments.read_string;
    const std::string got = armbat::detail::RenderFormat(arguments, "[" + guest + "]");
    const std::string expected = "[" + std::string(want) + "]";
    return got == expected ? "" : guest + " gave " + got + ", the host " + expected;
}

}  // namespace

int main() {
    prop::Check("printf of one integer", 20000, OneInteger);
    return prop::Finish();
}
