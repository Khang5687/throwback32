// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// The platform's libraries as a test makes them up: what dlsym finds by name.
// A test defines dlopen and dlsym as the two functions below around the runtime
// file it includes.
#pragma once

#include <map>
#include <string>

namespace media {

inline std::map<std::string, void*>& Platform() {
    static std::map<std::string, void*> symbols;
    return symbols;
}
template <typename Function>
void Provide(const char* name, Function* function) {
    Platform()[name] = reinterpret_cast<void*>(function);
}

}  // namespace media

inline void* FakeDlopen(const char*, int) {
    static int library;
    return &library;
}
inline void* FakeDlsym(void*, const char* name) {
    const auto found = media::Platform().find(name);
    return found != media::Platform().end() ? found->second : nullptr;
}
