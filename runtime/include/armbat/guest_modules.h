// Modified for Throwback32: SetGuestPathTrace/LogGuestPathTrace let a fault report name the files the guest opened last.
#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace armbat {

// One loaded image in the guest address space, as reported by the guest's own
// loader through mmap. Used to turn a bare guest address into
// "libc.so+0x17b44" in diagnostics: a container that prints bare addresses
// makes every guest fault look like a mystery.
struct GuestModule {
    std::uint32_t base = 0;
    std::uint32_t end = 0;
    std::string path;
};

void RegisterGuestModuleMapping(std::uint32_t base, std::uint32_t length, const std::string& path);

// Drops the mappings the range covers, so an image whose header was mapped and
// unmapped again is described against the segments that are actually loaded.
void UnregisterGuestMappings(std::uint32_t address, std::uint32_t length);

std::vector<GuestModule> GuestModules();

// "libc.so+0x17b44", or "0x20033b44" when no module covers the address.
std::string DescribeGuestAddress(std::uint32_t address);

// The image covering the address, or null when the address is not inside one.
bool IsGuestModuleAddress(std::uint32_t address);

// The guest's last path lookups with their results ("... = -2" for a missing
// file), from whatever the container registered. LogGuestPathTrace writes
// them as one error record per path, each starting with `heading`; nothing
// when no source is registered. A guest that faults on a file it failed to
// open is named by this list.
void SetGuestPathTrace(std::function<std::string()> source);
void LogGuestPathTrace(const char* heading);

}  // namespace armbat
