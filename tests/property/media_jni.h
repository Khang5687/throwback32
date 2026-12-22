// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// The part of JniBridge the platform calls use, with a Java side the test makes
// up. Null is a thread without one, as in a guest with no Java. A test defines
// JniBridge and CurrentJniBridge as these around the runtime file it includes.
#pragma once

#include <cstdint>
#include <functional>
#include <vector>

#include "armbat/jni_bridge.h"

namespace armbat {

struct FakeJniBridge {
    std::function<JNIEnv*()> environment = [] { return nullptr; };
    std::function<jobject(std::uint32_t)> resolve = [](std::uint32_t) { return nullptr; };
    std::function<std::uint32_t(std::uint32_t, const std::vector<std::uint32_t>&)> call;

    JNIEnv* HostEnvironment() const { return environment(); }
    jobject ResolveGuestObject(std::uint32_t handle) const { return resolve(handle); }
    std::uint32_t GuestObject(JNIEnv*, jobject) const { return 0; }
    bool CallGuest(std::uint32_t entry, const std::vector<std::uint32_t>& args, std::uint32_t* result) const {
        if (!call) return false;
        *result = call(entry, args);
        return true;
    }
};
inline FakeJniBridge*& FakeBridge() {
    static FakeJniBridge* bridge = nullptr;
    return bridge;
}
inline FakeJniBridge* FakeCurrentJniBridge() { return FakeBridge(); }

}  // namespace armbat
