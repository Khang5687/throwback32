// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// Property tests: a rule that must hold for any input, tried on many made-up
// ones. tests/property/README.md says how to write one and which bug each
// guards against.
//
//   prop::Check("name", 2000, [](prop::Random& random) -> std::string {
//       ... make an input from `random`, run the code ...
//       return ok ? "" : "what broke, with the input";
//   });
//   return prop::Finish();
//
// A case is its seed: the same seed is the same input on every machine and
// compiler. A failure prints it; TB32_PROP_SEEDS=<first>[:<count>] runs those
// seeds instead of 1 to `cases`.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <utility>
#include <vector>

namespace prop {

class Random {
public:
    explicit Random(std::uint64_t seed) : state_(seed * 0x5851F42D4C957F2Dull + 1) {}

    // SplitMix64. Two calls in one expression run in any order: put them in
    // two statements, or a seed means two inputs on two compilers.
    std::uint64_t Next() {
        std::uint64_t z = (state_ += 0x9E3779B97F4A7C15ull);
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
        return z ^ (z >> 31);
    }
    // 0 to n - 1.
    std::uint32_t Below(std::uint32_t n) { return static_cast<std::uint32_t>((Next() >> 32) * n >> 32); }
    // low to high, both included.
    std::int64_t Range(std::int64_t low, std::int64_t high) {
        const std::uint64_t span = static_cast<std::uint64_t>(high) - static_cast<std::uint64_t>(low) + 1;
        return static_cast<std::int64_t>(static_cast<std::uint64_t>(low) + (span == 0 ? Next() : Next() % span));
    }
    bool Chance(std::uint32_t percent) { return Below(100) < percent; }
    template <typename T>
    const T& Pick(const std::vector<T>& from) {
        return from[Below(static_cast<std::uint32_t>(from.size()))];
    }
    // Any word, but often one at an edge: small, a power of two or beside one,
    // or the negative of one.
    std::uint32_t Word() {
        const std::uint32_t kind = Below(4);
        const std::uint32_t shift = Below(32);
        const std::uint32_t near = Below(3);
        const auto any = static_cast<std::uint32_t>(Next());
        const std::uint32_t edge = (1u << shift) + near - 1;
        return kind == 0 ? any : kind == 1 ? edge : kind == 2 ? 0u - edge : any % 16;
    }

private:
    std::uint64_t state_;
};

inline int g_failures = 0;

// Runs `body(random)` for seeds 1 to `cases`; it returns what broke, or "".
// Stops a property at its third failure. One case means the body may run only
// once in a process (it starts the container, or deletes its files), so
// TB32_PROP_SEEDS cannot ask for more there.
template <typename Body>
void Check(const char* name, std::uint64_t cases, Body&& body) {
    std::uint64_t first = 1;
    std::uint64_t count = cases;
    if (const char* const seeds = std::getenv("TB32_PROP_SEEDS"); seeds != nullptr && *seeds != '\0') {
        char* rest = nullptr;
        first = std::strtoull(seeds, &rest, 10);
        count = *rest == ':' && cases > 1 ? std::strtoull(rest + 1, nullptr, 10) : 1;
    }
    int failed = 0;
    for (std::uint64_t seed = first; seed < first + count && failed < 3; ++seed) {
        Random random(seed);
        const std::string broke = body(random);
        if (!broke.empty()) {
            std::printf("FAIL %s, seed %llu: %s\n", name, static_cast<unsigned long long>(seed), broke.c_str());
            ++failed;
        }
    }
    if (failed == 0) {
        std::printf("PASS %s, %llu cases\n", name, static_cast<unsigned long long>(count));
    }
    std::fflush(stdout);
    g_failures += failed;
}

// The shortest list of steps found that still breaks: `breaks(steps)` replays
// them from the start. For a test that is a list of calls against a model.
template <typename Step, typename Breaks>
std::vector<Step> Shrink(std::vector<Step> steps, Breaks&& breaks) {
    for (std::size_t chunk = steps.size() / 2; chunk > 0; chunk /= 2) {
        for (std::size_t at = 0; at + chunk <= steps.size();) {
            const auto from = steps.begin() + static_cast<std::ptrdiff_t>(at);
            std::vector<Step> fewer(steps.begin(), from);
            fewer.insert(fewer.end(), from + static_cast<std::ptrdiff_t>(chunk), steps.end());
            if (breaks(fewer)) {
                steps = std::move(fewer);
            } else {
                at += chunk;
            }
        }
    }
    return steps;
}

inline int Finish() { return g_failures == 0 ? 0 : 1; }

}  // namespace prop
