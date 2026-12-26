// Throwback32 file, GPL-3.0-or-later; see LICENSE.
// What the user picked for one game in the Throwback32 app. The module's scripts keep it with root's own files and set
// it as a property at each boot (../../ksu/choice.sh, offline.sh): only root or the shell can change it.
#pragma once

#include <string>

#include <sys/system_properties.h>

namespace tb32 {

// The choice `name` for `package`; empty when there is none.
inline std::string Choice(const std::string& name, const std::string& package) {
    char value[PROP_VALUE_MAX] = {};
    __system_property_get(("debug.armbat." + name + "." + package).c_str(), value);
    return value;
}

}  // namespace tb32
