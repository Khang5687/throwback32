// Throwback32 file, GPL-3.0-or-later; see LICENSE.
// Prints what the runtime reads as the user's choice for a game (../../src/runtime/choice.h) on the fake phone, whose
// props are the files stub.sh writes. Usage: choice <name> <package>
#include <cstdio>
#include <cstring>

#include "../../src/runtime/choice.h"

extern "C" int __system_property_get(const char* name, char* value) {
    std::FILE* file = std::fopen((std::string("/data/props/") + name).c_str(), "r");
    if (file == nullptr) {
        return 0;
    }
    if (std::fgets(value, PROP_VALUE_MAX, file) != nullptr) {
        value[std::strcspn(value, "\n")] = 0;
    }
    std::fclose(file);
    return static_cast<int>(std::strlen(value));
}

int main(int argc, char** argv) {
    if (argc != 3) {
        return 2;
    }
    std::puts(tb32::Choice(argv[1], argv[2]).c_str());
    return 0;
}
