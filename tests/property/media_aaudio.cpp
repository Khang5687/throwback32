// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// AAudio (guest_aaudio.cpp) over a platform stream the test makes up: what the
// guest's data callback fills is what the device plays, what the device records
// is what the callback gets, and blocking calls hand over their arguments whole.
#include "media_guest.h"
#include "media_platform.h"

#include <dlfcn.h>

#include <condition_variable>
#include <cstdio>
#include <mutex>
#include <vector>

#include "property.h"

#define dlopen FakeDlopen
#define dlsym FakeDlsym
#include "guest_aaudio.cpp"
#undef dlopen
#undef dlsym

using media::Words;
using prop::Random;

namespace {

constexpr std::uint32_t kOut = media::Guest::kCells;
constexpr std::uint32_t kEnd = media::Guest::kCells + media::Guest::kCellBytes;  // nothing is mapped from here on
constexpr std::uint32_t kCallback = 0x00700001;
constexpr std::int32_t kInvalidState = -895;  // aaudio/AAudio.h: AAUDIO_ERROR_INVALID_STATE
constexpr std::int32_t kDisconnected = -899;  // AAUDIO_ERROR_DISCONNECTED

media::Guest* g_guest = nullptr;

// The platform's one stream, and the end of its callback loop: the test waits
// for that, never for a time.
struct Device {
    std::int32_t input = 0, channels = 2, format = 1, burst = 96, per_callback = 0;
    std::uint32_t frame_bytes = 4;  // of `format` and `channels`, by AAudio.h
    std::string sound;              // played, or recorded
    int transfers_left = 1 << 30;   // then the device is gone
    int closed = 0;
    std::vector<std::string> requests;
    std::int32_t answer = 0;
    // The last blocking call.
    void* buffer = nullptr;
    std::int32_t frames = 0;
    std::int64_t timeout = 0;
    std::uint32_t seed = 1;

    std::mutex mutex;
    std::condition_variable changed;
    bool ended = false;
};
Device* g_device = nullptr;
bool g_callback_stream = false;

void End() {
    const std::lock_guard lock(g_device->mutex);
    g_device->ended = true;
    g_device->changed.notify_all();
}

std::int32_t Transfer(void* stream, void* bytes, std::int32_t frames, std::int64_t timeout, bool read) {
    Device& device = *static_cast<Device*>(stream);
    device.buffer = bytes;
    device.frames = frames;
    device.timeout = timeout;
    if (!g_callback_stream) return device.answer;
    if (read != (device.input != 0)) {
        End();
        return kInvalidState;
    }
    if (device.transfers_left-- == 0) {
        End();
        return kDisconnected;
    }
    const std::size_t size = static_cast<std::size_t>(frames) * device.frame_bytes;
    if (read) {
        std::string recorded(size, '\0');
        for (char& byte : recorded) byte = static_cast<char>((device.seed = device.seed * 1103515245 + 12345) >> 16);
        std::memcpy(bytes, recorded.data(), size);
        device.sound += recorded;
    } else {
        device.sound.append(static_cast<const char*>(bytes), size);
    }
    return frames;
}

std::map<std::string, std::int32_t> g_settings;
template <int kIndex>
void Setting(void*, std::int32_t value);
constexpr const char* kSettings[] = {"DeviceId", "SampleRate", "ChannelCount", "Format", "SharingMode", "Direction", "BufferCapacityInFrames", "PerformanceMode"};
template <int kIndex>
void Setting(void*, std::int32_t value) {
    g_settings[kSettings[kIndex]] = value;
}
template <int kIndex>
void ProvideSettings() {
    if constexpr (kIndex < static_cast<int>(std::size(kSettings))) {
        media::Provide((std::string("AAudioStreamBuilder_set") + kSettings[kIndex]).c_str(), Setting<kIndex>);
        ProvideSettings<kIndex + 1>();
    }
}

void ProvidePlatform() {
    ProvideSettings<0>();
    media::Provide("AAudio_createStreamBuilder", +[](void** out) {
        *out = &g_settings;
        return 0;
    });
    media::Provide("AAudioStreamBuilder_delete", +[](void*) { return 0; });
    media::Provide("AAudioStreamBuilder_openStream", +[](void*, void** out) {
        *out = g_device;
        return 0;
    });
    media::Provide("AAudioStream_getChannelCount", +[](void* stream) { return static_cast<Device*>(stream)->channels; });
    media::Provide("AAudioStream_getFormat", +[](void* stream) { return static_cast<Device*>(stream)->format; });
    media::Provide("AAudioStream_getFramesPerBurst", +[](void* stream) { return static_cast<Device*>(stream)->burst; });
    media::Provide("AAudioStream_getFramesPerDataCallback", +[](void* stream) { return static_cast<Device*>(stream)->per_callback; });
    media::Provide("AAudioStream_getDirection", +[](void* stream) { return static_cast<Device*>(stream)->input; });
    media::Provide("AAudioStream_requestStart", +[](void* stream) {
        static_cast<Device*>(stream)->requests.push_back("start");
        return 0;
    });
    media::Provide("AAudioStream_requestStop", +[](void* stream) {
        static_cast<Device*>(stream)->requests.push_back("stop");
        return 0;
    });
    media::Provide("AAudioStream_close", +[](void* stream) {
        ++static_cast<Device*>(stream)->closed;
        return 0;
    });
    media::Provide("AAudioStream_write", +[](void* stream, const void* bytes, std::int32_t frames, std::int64_t timeout) {
        return Transfer(stream, const_cast<void*>(bytes), frames, timeout, false);
    });
    media::Provide("AAudioStream_read", +[](void* stream, void* bytes, std::int32_t frames, std::int64_t timeout) { return Transfer(stream, bytes, frames, timeout, true); });
    media::Provide("AAudioStream_waitForStateChange", +[](void* stream, std::int32_t from, std::int32_t* next, std::int64_t timeout) {
        Device& device = *static_cast<Device*>(stream);
        device.timeout = timeout;
        *next = from + 1;
        return device.answer;
    });
    media::Provide("AAudioStream_getTimestamp", +[](void* stream, std::int32_t clock, std::int64_t* position, std::int64_t* nanos) {
        Device& device = *static_cast<Device*>(stream);
        if (device.answer != 0) return device.answer;
        *position = 0x500000000ll + clock;
        *nanos = 0x600000000ll + clock;
        return 0;
    });
    media::Provide("AAudioStream_getFramesWritten", +[](void*) { return std::int64_t{0x123456789A}; });
}

std::uint32_t Call(const char* name, const std::vector<std::uint32_t>& args) { return g_guest->Call(name, args); }

// AAudio.h: 1 is 16 bit, 2 float, 3 packed 24 bit, 4 32 bit.
void NewDevice(Random& random, Device& device) {
    const std::uint32_t sample_bytes[] = {2, 4, 3, 4};
    device.format = 1 + static_cast<std::int32_t>(random.Below(4));
    device.channels = 1 + static_cast<std::int32_t>(random.Below(4));
    device.frame_bytes = sample_bytes[device.format - 1] * static_cast<std::uint32_t>(device.channels);
    device.burst = 1 + static_cast<std::int32_t>(random.Below(200));
    device.per_callback = random.Chance(40) ? 1 + static_cast<std::int32_t>(random.Below(300)) : 0;
    device.seed = static_cast<std::uint32_t>(random.Next());
    g_device = &device;
}

// A stream opened the guest's way; 0 when that failed.
std::uint32_t OpenStream(std::uint32_t callback, std::uint32_t user) {
    if (Call("AAudio_createStreamBuilder", {kOut}) != 0) return 0;
    const auto builder = g_guest->Get<std::uint32_t>(kOut);
    if (callback != 0) Call("AAudioStreamBuilder_setDataCallback", {builder, callback, user});
    const bool opened = Call("AAudioStreamBuilder_openStream", {builder, kOut}) == 0;
    Call("AAudioStreamBuilder_delete", {builder});
    return opened ? g_guest->Get<std::uint32_t>(kOut) : 0;
}

// A stream with a data callback, until the callback says stop or the device
// goes: no sound is lost, repeated or changed between the two.
std::string CallbackProperty(Random& random, bool input) {
    Device device;
    NewDevice(random, device);
    device.input = input ? 1 : 0;
    const std::uint32_t user = static_cast<std::uint32_t>(random.Next());
    const std::uint32_t frames = static_cast<std::uint32_t>(device.per_callback > 0 ? device.per_callback : device.burst);
    const int rounds = 1 + static_cast<int>(random.Below(6));
    if (random.Chance(40)) device.transfers_left = static_cast<int>(random.Below(6));
    g_callback_stream = true;
    std::string guest;
    std::string broke;
    int calls = 0;
    std::uint32_t handle = 0;
    armbat::SetGuestCallResultRunner([&](std::uint32_t callback, const std::vector<std::uint32_t>& args, std::uint32_t* result) {
        if (callback != kCallback || args.size() != 4 || args[0] != handle || args[1] != user || args[3] != frames) broke = "the callback got other arguments";
        *result = 0;
        const std::uint32_t bytes = frames * device.frame_bytes;
        char* buffer = reinterpret_cast<char*>(g_guest->Arena().Ptr(args[2]));
        const bool last = ++calls == rounds;
        if (input) {
            guest.append(buffer, bytes);
        } else if (!last) {
            for (std::uint32_t i = 0; i < bytes; ++i) buffer[i] = static_cast<char>((device.seed = device.seed * 1103515245 + 12345) >> 16);
            guest.append(buffer, bytes);
        }
        if (last) {
            *result = 1;  // AAUDIO_CALLBACK_RESULT_STOP
            End();
        }
        return true;
    });
    handle = OpenStream(kCallback, user);
    if (handle == 0) return "the stream did not open";
    if (Call("AAudioStream_requestStart", {handle}) != 0) broke = "the stream did not start";
    if (armbat::g_streams[handle]->buffer == 0) return "no buffer for " + std::to_string(device.channels) + " channels of format " + std::to_string(device.format);
    {
        std::unique_lock lock(device.mutex);
        device.changed.wait(lock, [&] { return device.ended; });
    }
    Call("AAudioStream_requestStop", {handle});
    Call("AAudioStream_close", {handle});
    armbat::SetGuestCallResultRunner(nullptr);
    if (!broke.empty()) return broke;
    if (device.closed != 1 || device.requests != std::vector<std::string>{"start", "stop"}) return "the device's stream was not started, stopped and closed once";
    // A burst the device no longer took was filled for nothing.
    const std::size_t bytes = static_cast<std::size_t>(frames) * device.frame_bytes;
    if (!input && device.transfers_left < 0 && guest.size() >= bytes) guest.resize(guest.size() - bytes);
    if (device.sound == guest) return "";
    return std::string(input ? "the device recorded " : "the guest filled ") + std::to_string(input ? device.sound.size() : guest.size()) + " bytes, " +
           (input ? "the guest got " : "the device played ") + std::to_string(input ? guest.size() : device.sound.size()) + " or others";
}

struct Rules {
    bool timestamp = false;  // outputs of a getTimestamp that failed
};

// Blocking calls and waits, with every argument where the ABI puts it: a 64-bit
// timeout after three words is on the stack.
std::string BlockingProperty(Random& random, const Rules& rules) {
    Device device;
    NewDevice(random, device);
    g_callback_stream = false;
    const std::uint32_t handle = OpenStream(0, 0);
    if (handle == 0) return "the stream did not open";
    std::string broke;
    const std::uint32_t count = 1 + random.Below(12);
    for (std::uint32_t step = 0; step < count && broke.empty(); ++step) {
        const std::int64_t timeout = random.Chance(30) ? random.Range(-1, 5) : static_cast<std::int64_t>(random.Next() >> random.Below(40));
        device.answer = random.Chance(30) ? kDisconnected : static_cast<std::int32_t>(random.Below(50));
        device.buffer = nullptr;
        switch (random.Below(4)) {
            case 0:
            case 1: {
                const std::uint32_t frames = 1 + random.Below(500);
                // The last buffer that fits in memory, or one byte past it.
                const std::uint32_t over = random.Chance(20) ? 1 : 0;
                const std::uint32_t buffer = random.Chance(50) || over != 0 ? kEnd - frames * device.frame_bytes + over : kOut + 64;
                const auto got = static_cast<std::int32_t>(Call(random.Chance(50) ? "AAudioStream_write" : "AAudioStream_read", Words().Add(handle).Add(buffer).Add(frames).Add64(timeout)));
                if (over != 0) {
                    if (got >= 0 || device.buffer != nullptr) broke = "a buffer that ends past the guest's memory was used";
                } else if (got != device.answer || device.buffer != g_guest->Arena().Ptr(buffer) || device.frames != static_cast<std::int32_t>(frames) || device.timeout != timeout) {
                    broke = "write or read of " + std::to_string(frames) + " frames for " + std::to_string(timeout) + " ns: the device got " + std::to_string(device.frames) + " and " +
                            std::to_string(device.timeout) + ", the guest " + std::to_string(got);
                }
                break;
            }
            case 2: {
                const auto got = static_cast<std::int32_t>(Call("AAudioStream_waitForStateChange", Words().Add(handle).Add(3).Add(kOut).Add64(timeout)));
                if (got != device.answer || device.timeout != timeout || g_guest->Get<std::int32_t>(kOut) != 4) broke = "waitForStateChange lost its time, state or answer";
                break;
            }
            default: {
                if (!rules.timestamp && device.answer > 0) device.answer = 0;
                if (rules.timestamp || device.answer == 0) {
                    g_guest->Put(kOut, std::int64_t{-7});
                    g_guest->Put(kOut + 8, std::int64_t{-8});
                    const auto got = static_cast<std::int32_t>(Call("AAudioStream_getTimestamp", {handle, 1, kOut, kOut + 8}));
                    const bool ok = device.answer == 0;
                    if (got != device.answer || g_guest->Get<std::int64_t>(kOut) != (ok ? 0x500000001ll : -7) || g_guest->Get<std::int64_t>(kOut + 8) != (ok ? 0x600000001ll : -8)) {
                        broke = ok ? "a wrong timestamp" : "getTimestamp failed and wrote its outputs";
                    }
                }
                if (g_guest->Call64("AAudioStream_getFramesWritten", {handle}) != 0x123456789A) broke = "getFramesWritten lost its upper half";
                break;
            }
        }
    }
    Call("AAudioStream_close", {handle});
    if (broke.empty() && (static_cast<std::int32_t>(Call("AAudioStream_getFormat", {handle})) >= 0 || static_cast<std::int32_t>(Call("AAudioStream_close", {handle})) >= 0 || device.closed != 1)) {
        broke = "a closed stream still answers";
    }
    return broke;
}

// Every setting reaches the platform's builder by its own name.
std::string SettingsProperty(Random& random) {
    g_settings.clear();
    if (Call("AAudio_createStreamBuilder", {kOut}) != 0) return "no builder";
    const auto builder = g_guest->Get<std::uint32_t>(kOut);
    std::map<std::string, std::int32_t> expected;
    for (std::uint32_t i = random.Below(12); i-- > 0;) {
        const char* const name = kSettings[random.Below(std::size(kSettings))];
        const auto value = static_cast<std::int32_t>(random.Next());
        Call((std::string("AAudioStreamBuilder_set") + name).c_str(), {builder, static_cast<std::uint32_t>(value)});
        expected[name] = value;
    }
    Call("AAudioStreamBuilder_delete", {builder});
    return g_settings == expected ? "" : "the platform's builder has other settings";
}

}  // namespace

int main() {
    ProvidePlatform();
    media::Guest guest;
    g_guest = &guest;
    armbat::RegisterAaudioFunctions(guest.Registry());
    if (!guest.Ready()) {
        std::puts("FAIL media_aaudio: no guest");
        return 1;
    }
    prop::Check("aaudio: the device plays what the callback fills", 500, [](Random& random) { return CallbackProperty(random, false); });
    prop::Check("aaudio: blocking calls hand over their arguments", 500, [](Random& random) { return BlockingProperty(random, {}); });
    prop::Check("aaudio: builder settings", 300, SettingsProperty);
    prop::Check("aaudio: the callback gets what the device records", 500, [](Random& random) { return CallbackProperty(random, true); });
    prop::Check("aaudio: a timestamp that is not there leaves the outputs alone", 500, [](Random& random) { return BlockingProperty(random, {.timestamp = true}); });
    return prop::Finish();
}
