// Throwback32 file, GPL-3.0-or-later; see LICENSE.
#pragma once

namespace armbat {

class GuestKernel;
class HleRegistry;

// Error answers for the Android calls the container does not implement
// (guest_api_errors.cpp). Registered first: a real handler added later under
// the same name replaces its row.
void RegisterApiErrors(HleRegistry& registry);

// Calls past API 24 that go to the phone's own libraries, and libsync's
// (guest_newer_api.cpp). Android build only.
void RegisterNewerApiFunctions(HleRegistry& registry);

// The kernel SetGuestKernel named, or null while no container runs.
GuestKernel* CurrentGuestKernel();

}  // namespace armbat
