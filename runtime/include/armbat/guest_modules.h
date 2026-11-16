// Modified for Throwback32: SetGuestPathTrace/LogGuestPathTrace let a fault report name the files the guest opened last; debug.armbat.probe code probes (NoteGuestFileMapping, ApplyGuestProbes, TakeGuestProbe).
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

// Diagnostic code probes, from the `debug.armbat.probe` switch:
// "<library file name>:<hex offset>,<hex offset>,..." (Thumb code only; at most
// about ten fit in a property value). A probe is armed when the guest maps
// offset 0 of a file with that name, which is the image base for bionic's
// linker and for an app's own linker alike, so a library mapped twice gets a
// probe in each copy. An armed probe fires once: the CPU logs the registers
// and then runs the real instruction. It answers "which branch did the guest
// take" without a debugger, on code the guest maps at a different base every run.
// The probes go away when any part of the mapping that armed them is unmapped
// (a loader's look at the ELF header).
void NoteGuestFileMapping(std::uint32_t base, std::uint32_t length, std::uint32_t file_offset,
                          const std::string& path);

// The 4-byte code word fetched at `address` (4-aligned) with every armed probe
// in it replaced by a Thumb BKPT. Costs one atomic load when none is armed.
std::uint32_t ApplyGuestProbes(std::uint32_t address, std::uint32_t word);

// For a BKPT at `pc`: 1 when it is an armed probe (now disarmed; `label` names
// it), 2 when it is a probe that already fired (a stale translation still held
// it), 0 when it is the guest's own breakpoint.
int TakeGuestProbe(std::uint32_t pc, std::string* label);

}  // namespace armbat
