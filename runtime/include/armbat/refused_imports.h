// Throwback32 file, GPL-3.0-or-later; see LICENSE.
#pragma once

#include <cstddef>
#include <cstdint>

namespace armbat {

// The container refuses some newer Android calls (src/hle/guest_api_errors.cpp).
// An application that asks for one first, with dlsym, dlopen or a weak import,
// has to find nothing, and takes its path for an older phone. A library that
// imports one strongly cannot load without it. So the guest's libraries export
// them only under hidden names (the first letter is an underscore,
// tools/gen_platform_shims.py), and this turns the strong imports of a library
// into those names in the guest's own copy: the file stays as it is.
//
// Call it for every private file mapping: `bytes` are the `length` bytes the
// guest now has of the file `fd` (`path`) from `offset` on.
void RedirectRefusedImports(int fd, const char* path, std::uint64_t offset, std::byte* bytes,
                            std::size_t length);

}  // namespace armbat
