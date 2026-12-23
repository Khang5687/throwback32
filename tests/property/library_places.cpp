// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// `tb32-prop-library_places <cache-directory>`
//
// Every start of the guest puts Android's libraries at the same addresses:
// code translated by an earlier start fits only those. Android 7's linker
// shuffles the libraries of one load, so libc.so lay at one of two places by
// chance, and about half of the starts did not get their code image
// (LoadInListedOrder in runtime/src/bionic/bionic_boot.cpp).
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <map>
#include <string>

#include <sys/wait.h>
#include <unistd.h>

#include "armbat/guest_container.h"
#include "armbat/guest_modules.h"
#include "property.h"

namespace {

namespace fs = std::filesystem;

std::string Places() {
    std::map<std::string, std::uint32_t> places;
    for (const armbat::GuestModule& module : armbat::GuestModules()) {
        const std::string name = fs::path(module.path).filename().string();
        const auto [entry, first] = places.try_emplace(name, module.base);
        if (!first && module.base < entry->second) {
            entry->second = module.base;
        }
    }
    std::string text;
    for (const auto& [name, base] : places) {
        char line[32];
        std::snprintf(line, sizeof(line), " at %08x\n", base);
        text += name + line;
    }
    return text;
}

// The libraries and their places in a process of its own, a line each.
std::string PlacesOfOneStart(const std::string& cache) {
    int ends[2];
    if (::pipe(ends) != 0) {
        return "no pipe";
    }
    std::fflush(stdout);
    const pid_t child = ::fork();
    if (child == 0) {
        armbat::GuestContainer container;
        std::string error;
        const bool started = container.Start(&error) && container.Boot(cache, &error);
        const std::string text = started ? Places() : "did not start: " + error;
        const bool sent = ::write(ends[1], text.data(), text.size()) == static_cast<ssize_t>(text.size());
        ::_exit(sent ? 0 : 1);
    }
    ::close(ends[1]);
    std::string text;
    char buffer[4096];
    for (ssize_t count; (count = ::read(ends[0], buffer, sizeof(buffer))) > 0;) {
        text.append(buffer, static_cast<std::size_t>(count));
    }
    ::close(ends[0]);
    ::waitpid(child, nullptr, 0);
    return text;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: tb32-prop-library_places <cache-directory>\n");
        return 2;
    }
    const fs::path cache = fs::absolute(argv[1]) / "library-places/app/cache";
    fs::create_directories(cache);
    std::string first;
    // A coin decided before: twelve starts all fall on one side in 1 of 2,048 runs.
    prop::Check("every start has its libraries at the same places", 12,
                [&](prop::Random&) -> std::string {
        const std::string places = PlacesOfOneStart(cache.string());
        if (places.find("libc.so at ") == std::string::npos) {
            return "no libc.so in: " + places;
        }
        if (first.empty()) {
            first = places;
        }
        return places == first ? "" : "first start:\n" + first + "this one:\n" + places;
    });
    return prop::Finish();
}
