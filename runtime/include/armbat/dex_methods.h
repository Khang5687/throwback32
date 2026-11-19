// Throwback32 file, GPL-3.0-or-later; see LICENSE.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace armbat {

// The JNI signatures ("(JI)V") of the native methods called `name` in the class
// `descriptor` ("Lcom/sun/jna/Native;"), read from the bytes of one dex file.
// Empty when this dex does not define the class or the method.
//
// The JNI bridge asks Class.getDeclaredMethods first. ART resolves every
// parameter and return type of every method there, so a class that names a
// type the platform lacks (JNA's Native names java.awt.Component) throws as a
// whole. On a device its natives still bind: RegisterNatives and the lazy
// lookup compare signature strings and never load the types. The dex holds
// exactly those strings.
std::vector<std::string> DexNativeSignatures(const std::vector<std::uint8_t>& dex,
                                             const std::string& descriptor,
                                             const std::string& name);

}  // namespace armbat
