// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// The guest's printf (runtime/src/hle/hle_format.h) writes what the host's
// does for the same flags, width, precision and value.
#include "property.h"

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "hle_format.h"

namespace {

std::string OneInteger(prop::Random& random) {
    std::string flags = "%";
    for (const char flag : {'-', '+', ' ', '#', '0'}) {
        if (random.Chance(25)) {
            flags += flag;
        }
    }
    // A width or precision written as `*` is an argument, and may be negative.
    std::vector<std::uint32_t> words;
    if (random.Chance(25)) {
        flags += "*";
        words.push_back(static_cast<std::uint32_t>(random.Range(-24, 24)));
    } else if (random.Chance(50)) {
        flags += std::to_string(random.Below(24));
    }
    const std::size_t width_words = words.size();
    if (random.Chance(20)) {
        flags += ".*";
        words.push_back(static_cast<std::uint32_t>(random.Range(-16, 16)));
    } else if (random.Chance(40)) {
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
    const std::string host = flags + (wide ? "ll" : "") + kind;
    const auto print = [&](auto... stars) {
        if (wide) {
            std::snprintf(want, sizeof want, host.c_str(), stars..., static_cast<unsigned long long>(value));
        } else {
            std::snprintf(want, sizeof want, host.c_str(), stars..., low);
        }
    };
    if (words.empty()) {
        print();
    } else if (words.size() == 1) {
        print(static_cast<int>(words[0]));
    } else {
        print(static_cast<int>(words[0]), static_cast<int>(words[1]));
    }
    std::string stars;
    for (std::size_t i = 0; i < words.size(); ++i) {
        stars += (i < width_words ? ", width " : ", precision ") + std::to_string(static_cast<int>(words[i]));
    }
    words.push_back(low);
    std::size_t read = 0;
    armbat::detail::ArgumentReader arguments;
    arguments.next32 = [&] { return words[read++]; };
    arguments.next64 = [&] { return value; };
    arguments.read_string = [](std::uint32_t, std::string&) { return false; };
    arguments.read_wide = arguments.read_string;
    const std::string got = armbat::detail::RenderFormat(arguments, "[" + guest + "]");
    const std::string expected = "[" + std::string(want) + "]";
    return got == expected ? "" : guest + stars + " gave " + got + ", the host " + expected;
}

}  // namespace

int main() {
    prop::Check("printf of one integer", 20000, OneInteger);
    return prop::Finish();
}
