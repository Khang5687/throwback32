// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// AAudio for 32-bit guests. The guest dlopens libaaudio.so and gets the shim
// the build generates from the NDK's API-28 stub library; every call traps
// here by name and is forwarded to the platform's own 64-bit libaaudio.
//
// AAudio objects are host pointers, so the guest sees small integer handles.
// PCM needs no copy for the blocking calls: the guest's buffer is arena
// memory, which is host memory the driver can read directly.
//
// A guest data callback cannot run on the platform's real-time audio thread
// (that thread holds no guest context and must never wait on the JIT). A
// stream with a data callback is therefore opened in blocking mode on the
// host, and one container thread per started stream plays the platform's
// part: it calls the guest callback for one burst into a guest buffer, then
// writes that burst to the host stream, which paces the loop at the device
// rate. The error callback is accepted and never called.

#include <android/log.h>

#include "armbat/log.h"

#include <dlfcn.h>

#include <atomic>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "armbat/guest_arena.h"
#include "armbat/hle.h"

namespace armbat {
namespace {

constexpr std::int32_t kOk = 0;
constexpr std::int32_t kErrorBadHandle = -892;     // AAUDIO_ERROR_INVALID_HANDLE
constexpr std::int32_t kErrorIllegalArgument = -898;  // AAUDIO_ERROR_ILLEGAL_ARGUMENT
constexpr std::int32_t kErrorUnavailable = -889;   // AAUDIO_ERROR_UNAVAILABLE
constexpr std::int32_t kErrorNoMemory = -887;      // AAUDIO_ERROR_NO_FREE_HANDLES
constexpr std::int32_t kCallbackStop = 1;          // AAUDIO_CALLBACK_RESULT_STOP

void* Aaudio(const char* name) {
    static void* library = ::dlopen("libaaudio.so", RTLD_NOW | RTLD_LOCAL);
    return library != nullptr ? ::dlsym(library, name) : nullptr;
}

template <typename Function>
Function Fn(const char* name) {
    return reinterpret_cast<Function>(Aaudio(name));
}

std::int64_t Join64(std::uint32_t low, std::uint32_t high) {
    return static_cast<std::int64_t>((static_cast<std::uint64_t>(high) << 32) | low);
}

std::uint32_t BytesPerSample(std::int32_t format) {
    switch (format) {
        case 1: return 2;  // PCM_I16
        case 2: return 4;  // PCM_FLOAT
        case 3: return 3;  // PCM_I24_PACKED
        case 4: return 4;  // PCM_I32
        default: return 0;
    }
}

struct Builder {
    void* host = nullptr;
    std::uint32_t data_callback = 0;
    std::uint32_t data_user = 0;
    std::uint32_t error_callback = 0;
};

struct Stream {
    void* host = nullptr;
    std::uint32_t handle = 0;
    std::uint32_t data_callback = 0;
    std::uint32_t data_user = 0;
    std::uint32_t frame_bytes = 0;
    std::uint32_t burst_frames = 0;
    std::uint32_t buffer = 0;  // guest buffer the callback fills, one burst
    std::atomic<bool> running{false};
    std::thread pump;
};

std::mutex g_mutex;
std::unordered_map<std::uint32_t, std::unique_ptr<Builder>> g_builders;
std::unordered_map<std::uint32_t, std::shared_ptr<Stream>> g_streams;
std::uint32_t g_next_handle = 0x0AA00001u;
GuestCallResultRunner g_runner;
HleRegistry* g_registry = nullptr;

Builder* FindBuilder(std::uint32_t handle) {
    const std::lock_guard lock(g_mutex);
    const auto it = g_builders.find(handle);
    return it != g_builders.end() ? it->second.get() : nullptr;
}

std::shared_ptr<Stream> FindStream(std::uint32_t handle) {
    const std::lock_guard lock(g_mutex);
    const auto it = g_streams.find(handle);
    return it != g_streams.end() ? it->second : nullptr;
}

void WriteGuestU32(HleCall& call, std::uint32_t address, std::uint32_t value) {
    if (address != 0) {
        call.CopyOut(address, &value, sizeof(value));
    }
}

// The pump of one callback stream. Output: one guest callback per burst, then a
// blocking write of that burst. Input: a blocking read of one burst, then the
// callback that gets it. It leaves when the stream is stopped or the guest
// answers STOP.
void Pump(std::shared_ptr<Stream> stream) {
    using Write = std::int32_t (*)(void*, const void*, std::int32_t, std::int64_t);
    static const auto write = Fn<Write>("AAudioStream_write");
    using Read = std::int32_t (*)(void*, void*, std::int32_t, std::int64_t);
    static const auto read = Fn<Read>("AAudioStream_read");
    using Direction = std::int32_t (*)(void*);
    static const auto direction = Fn<Direction>("AAudioStream_getDirection");
    constexpr std::int32_t kDirectionInput = 1;  // AAUDIO_DIRECTION_INPUT
    GuestCallResultRunner runner;
    HleRegistry* registry = nullptr;
    {
        const std::lock_guard lock(g_mutex);
        runner = g_runner;
        registry = g_registry;
    }
    const bool input = direction != nullptr && direction(stream->host) == kDirectionInput;
    if (!runner || registry == nullptr || (input ? read == nullptr : write == nullptr)) {
        ARMBAT_LOG_WARN("Armbat", "aaudio: stream 0x%08x has no way to run its callback",
                        stream->handle);
        return;
    }
    const std::uint32_t frames = stream->burst_frames;
    void* bytes = registry->Arena().Ptr(stream->buffer);
    unsigned rounds = 0;
    while (stream->running.load(std::memory_order_acquire)) {
        std::uint32_t got = 0;
        while (input && got < frames && stream->running.load(std::memory_order_acquire)) {
            const std::int32_t count =
                read(stream->host, static_cast<std::uint8_t*>(bytes) + got * stream->frame_bytes,
                     static_cast<std::int32_t>(frames - got), 1000000000LL);
            if (count < 0) {
                ARMBAT_LOG_WARN("Armbat", "aaudio: 0x%08x read failed %d", stream->handle, count);
                stream->running.store(false, std::memory_order_release);
                return;
            }
            got += static_cast<std::uint32_t>(count);
        }
        if (input && got < frames) {
            break;  // stopped while it waited for the device
        }
        std::uint32_t result = 0;
        if (!runner(stream->data_callback,
                    {stream->handle, stream->data_user, stream->buffer, frames}, &result)) {
            ARMBAT_LOG_WARN("Armbat", "aaudio: data callback of 0x%08x did not run",
                            stream->handle);
            break;
        }
        if (static_cast<std::int32_t>(result) == kCallbackStop) {
            ARMBAT_LOG_INFO("Armbat", "aaudio: 0x%08x callback asked to stop", stream->handle);
            break;
        }
        if (input) {
            continue;
        }
        const std::int32_t written =
            write(stream->host, bytes, static_cast<std::int32_t>(frames), 1000000000LL);
        if (written < 0) {
            ARMBAT_LOG_WARN("Armbat", "aaudio: 0x%08x write failed %d", stream->handle, written);
            break;
        }
        if (++rounds == 1) {
            ARMBAT_LOG_INFO("Armbat", "aaudio: 0x%08x first callback burst of %u frames",
                            stream->handle, frames);
        }
    }
    stream->running.store(false, std::memory_order_release);
}

// Ends a stream's pump. A guest that stops its stream from inside its own
// callback is on the pump thread: that thread is told to leave and detached
// instead of joined.
void StopPump(Stream& stream) {
    stream.running.store(false, std::memory_order_release);
    if (!stream.pump.joinable()) {
        return;
    }
    if (stream.pump.get_id() == std::this_thread::get_id()) {
        stream.pump.detach();
    } else {
        stream.pump.join();
    }
}

void AddBuilderSetter(HleRegistry& registry, const char* name) {
    registry.Add(name, [name](HleCall& call) {
        using Setter = void (*)(void*, std::int32_t);
        const auto function = Fn<Setter>(name);
        Builder* builder = FindBuilder(call.Arg(0));
        if (function != nullptr && builder != nullptr) {
            function(builder->host, static_cast<std::int32_t>(call.Arg(1)));
        }
    });
}

void AddStreamGetter(HleRegistry& registry, const char* name) {
    registry.Add(name, [name](HleCall& call) {
        using Getter = std::int32_t (*)(void*);
        const auto function = Fn<Getter>(name);
        const auto stream = FindStream(call.Arg(0));
        call.Return(function != nullptr && stream != nullptr
                        ? static_cast<std::uint32_t>(function(stream->host))
                        : static_cast<std::uint32_t>(kErrorBadHandle));
    });
}

void AddStreamGetter64(HleRegistry& registry, const char* name) {
    registry.Add(name, [name](HleCall& call) {
        using Getter = std::int64_t (*)(void*);
        const auto function = Fn<Getter>(name);
        const auto stream = FindStream(call.Arg(0));
        const std::int64_t value =
            function != nullptr && stream != nullptr ? function(stream->host) : kErrorBadHandle;
        const auto bits = static_cast<std::uint64_t>(value);
        call.ReturnPair(static_cast<std::uint32_t>(bits), static_cast<std::uint32_t>(bits >> 32));
    });
}

// A host string answered to the guest: copied once into a guest cell per value.
std::uint32_t TextCell(HleRegistry& registry, std::unordered_map<std::int32_t, std::uint32_t>& cells,
                       std::int32_t value, const char* text) {
    const std::lock_guard lock(g_mutex);
    const auto it = cells.find(value);
    if (it != cells.end()) {
        return it->second;
    }
    const std::string copy = text != nullptr ? text : "AAUDIO_UNKNOWN";
    const std::uint32_t cell = registry.AllocateData(static_cast<std::uint32_t>(copy.size() + 1));
    if (cell != 0) {
        std::memcpy(registry.Arena().Ptr(cell), copy.c_str(), copy.size() + 1);
        cells[value] = cell;
    }
    return cell;
}

}  // namespace

void SetGuestCallResultRunner(GuestCallResultRunner runner) {
    const std::lock_guard lock(g_mutex);
    g_runner = std::move(runner);
}

void StopAaudioStreams() {
    using Close = std::int32_t (*)(void*);
    static const auto close = Fn<Close>("AAudioStream_close");
    std::unordered_map<std::uint32_t, std::shared_ptr<Stream>> streams;
    {
        const std::lock_guard lock(g_mutex);
        streams.swap(g_streams);
        g_registry = nullptr;
    }
    for (auto& [handle, stream] : streams) {
        StopPump(*stream);
        if (close != nullptr) {
            close(stream->host);
        }
    }
}

void RegisterAaudioFunctions(HleRegistry& registry) {
    {
        const std::lock_guard lock(g_mutex);
        g_registry = &registry;
    }

    registry.Add("AAudio_createStreamBuilder", [](HleCall& call) {
        using Create = std::int32_t (*)(void**);
        static const auto create = Fn<Create>("AAudio_createStreamBuilder");
        if (create == nullptr) {
            ARMBAT_LOG_WARN("Armbat", "aaudio: platform libaaudio missing");
            call.Return(static_cast<std::uint32_t>(kErrorUnavailable));
            return;
        }
        void* host = nullptr;
        const std::int32_t result = create(&host);
        if (result != kOk || host == nullptr) {
            call.Return(static_cast<std::uint32_t>(result != kOk ? result : kErrorNoMemory));
            return;
        }
        std::uint32_t handle = 0;
        {
            const std::lock_guard lock(g_mutex);
            handle = g_next_handle++;
            auto builder = std::make_unique<Builder>();
            builder->host = host;
            g_builders[handle] = std::move(builder);
        }
        WriteGuestU32(call, call.Arg(0), handle);
        call.Return(kOk);
    });
    for (const char* name :
         {"AAudioStreamBuilder_setDeviceId", "AAudioStreamBuilder_setSampleRate",
          "AAudioStreamBuilder_setChannelCount", "AAudioStreamBuilder_setSamplesPerFrame",
          "AAudioStreamBuilder_setFormat", "AAudioStreamBuilder_setSharingMode",
          "AAudioStreamBuilder_setDirection", "AAudioStreamBuilder_setBufferCapacityInFrames",
          "AAudioStreamBuilder_setPerformanceMode", "AAudioStreamBuilder_setUsage",
          "AAudioStreamBuilder_setContentType", "AAudioStreamBuilder_setInputPreset",
          "AAudioStreamBuilder_setSessionId", "AAudioStreamBuilder_setFramesPerDataCallback"}) {
        AddBuilderSetter(registry, name);
    }
    registry.Add("AAudioStreamBuilder_setDataCallback", [](HleCall& call) {
        Builder* builder = FindBuilder(call.Arg(0));
        if (builder != nullptr) {
            builder->data_callback = call.Arg(1);
            builder->data_user = call.Arg(2);
        }
    });
    registry.Add("AAudioStreamBuilder_setErrorCallback", [](HleCall& call) {
        Builder* builder = FindBuilder(call.Arg(0));
        if (builder != nullptr) {
            builder->error_callback = call.Arg(1);
        }
    });
    registry.Add("AAudioStreamBuilder_openStream", [&registry](HleCall& call) {
        using Open = std::int32_t (*)(void*, void**);
        using Getter = std::int32_t (*)(void*);
        static const auto open = Fn<Open>("AAudioStreamBuilder_openStream");
        static const auto channels = Fn<Getter>("AAudioStream_getChannelCount");
        static const auto format = Fn<Getter>("AAudioStream_getFormat");
        static const auto burst = Fn<Getter>("AAudioStream_getFramesPerBurst");
        static const auto per_callback = Fn<Getter>("AAudioStream_getFramesPerDataCallback");
        static const auto rate = Fn<Getter>("AAudioStream_getSampleRate");
        Builder* builder = FindBuilder(call.Arg(0));
        if (open == nullptr || builder == nullptr) {
            call.Return(static_cast<std::uint32_t>(kErrorBadHandle));
            return;
        }
        void* host = nullptr;
        const std::int32_t result = open(builder->host, &host);
        if (result != kOk || host == nullptr) {
            ARMBAT_LOG_WARN("Armbat", "aaudio: openStream failed %d", result);
            call.Return(static_cast<std::uint32_t>(result != kOk ? result : kErrorUnavailable));
            return;
        }
        auto stream = std::make_shared<Stream>();
        stream->host = host;
        stream->data_callback = builder->data_callback;
        stream->data_user = builder->data_user;
        const std::int32_t channel_count = channels != nullptr ? channels(host) : 0;
        const std::int32_t sample_format = format != nullptr ? format(host) : 0;
        stream->frame_bytes =
            static_cast<std::uint32_t>(channel_count > 0 ? channel_count : 0) *
            BytesPerSample(sample_format);
        if (stream->data_callback != 0) {
            std::int32_t frames = per_callback != nullptr ? per_callback(host) : 0;
            if (frames <= 0 && burst != nullptr) {
                frames = burst(host);
            }
            stream->burst_frames = static_cast<std::uint32_t>(frames > 0 ? frames : 192);
            stream->buffer = stream->frame_bytes != 0
                                 ? registry.AllocateData(stream->burst_frames * stream->frame_bytes)
                                 : 0;
            if (stream->buffer == 0) {
                ARMBAT_LOG_WARN("Armbat", "aaudio: no guest buffer for format %d x %d",
                                sample_format, channel_count);
            }
        }
        {
            const std::lock_guard lock(g_mutex);
            stream->handle = g_next_handle++;
            g_streams[stream->handle] = stream;
        }
        ARMBAT_LOG_INFO("Armbat",
                        "aaudio: stream 0x%08x open: %d Hz, %d ch, format %d, %s",
                        stream->handle, rate != nullptr ? rate(host) : 0, channel_count,
                        sample_format, stream->data_callback != 0 ? "callback" : "blocking");
        WriteGuestU32(call, call.Arg(1), stream->handle);
        call.Return(kOk);
    });
    registry.Add("AAudioStreamBuilder_delete", [](HleCall& call) {
        using Delete = std::int32_t (*)(void*);
        static const auto destroy = Fn<Delete>("AAudioStreamBuilder_delete");
        std::unique_ptr<Builder> builder;
        {
            const std::lock_guard lock(g_mutex);
            const auto it = g_builders.find(call.Arg(0));
            if (it != g_builders.end()) {
                builder = std::move(it->second);
                g_builders.erase(it);
            }
        }
        if (builder == nullptr || destroy == nullptr) {
            call.Return(static_cast<std::uint32_t>(kErrorBadHandle));
            return;
        }
        call.Return(static_cast<std::uint32_t>(destroy(builder->host)));
    });

    registry.Add("AAudioStream_requestStart", [](HleCall& call) {
        using Request = std::int32_t (*)(void*);
        static const auto start = Fn<Request>("AAudioStream_requestStart");
        const auto stream = FindStream(call.Arg(0));
        if (start == nullptr || stream == nullptr) {
            call.Return(static_cast<std::uint32_t>(kErrorBadHandle));
            return;
        }
        const std::int32_t result = start(stream->host);
        if (result == kOk && stream->data_callback != 0 && stream->buffer != 0 &&
            !stream->running.load(std::memory_order_acquire)) {
            if (stream->pump.joinable()) {
                stream->pump.join();
            }
            stream->running.store(true, std::memory_order_release);
            stream->pump = std::thread(Pump, stream);
        }
        call.Return(static_cast<std::uint32_t>(result));
    });
    for (const char* name :
         {"AAudioStream_requestPause", "AAudioStream_requestFlush", "AAudioStream_requestStop"}) {
        registry.Add(name, [name](HleCall& call) {
            using Request = std::int32_t (*)(void*);
            const auto function = Fn<Request>(name);
            const auto stream = FindStream(call.Arg(0));
            if (function == nullptr || stream == nullptr) {
                call.Return(static_cast<std::uint32_t>(kErrorBadHandle));
                return;
            }
            if (std::strcmp(name, "AAudioStream_requestFlush") != 0) {
                StopPump(*stream);
            }
            call.Return(static_cast<std::uint32_t>(function(stream->host)));
        });
    }
    registry.Add("AAudioStream_close", [](HleCall& call) {
        using Close = std::int32_t (*)(void*);
        static const auto close = Fn<Close>("AAudioStream_close");
        std::shared_ptr<Stream> stream;
        {
            const std::lock_guard lock(g_mutex);
            const auto it = g_streams.find(call.Arg(0));
            if (it != g_streams.end()) {
                stream = it->second;
                g_streams.erase(it);
            }
        }
        if (stream == nullptr || close == nullptr) {
            call.Return(static_cast<std::uint32_t>(kErrorBadHandle));
            return;
        }
        StopPump(*stream);
        call.Return(static_cast<std::uint32_t>(close(stream->host)));
        // The guest buffer stays allocated: a detached pump may still be on
        // its way out of a callback that reads it.
    });

    // write/read: (stream, buffer, frames, int64 timeout). The 64-bit timeout
    // does not fit in r3 under the AAPCS and goes to the stack.
    for (const char* name : {"AAudioStream_write", "AAudioStream_read"}) {
        registry.Add(name, [name](HleCall& call) {
            using Transfer = std::int32_t (*)(void*, void*, std::int32_t, std::int64_t);
            const auto function = Fn<Transfer>(name);
            const auto stream = FindStream(call.Arg(0));
            const auto frames = static_cast<std::int32_t>(call.Arg(2));
            if (function == nullptr || stream == nullptr) {
                call.Return(static_cast<std::uint32_t>(kErrorBadHandle));
                return;
            }
            if (frames < 0 || stream->frame_bytes == 0) {
                call.Return(static_cast<std::uint32_t>(kErrorIllegalArgument));
                return;
            }
            if (frames == 0) {
                call.Return(0);
                return;
            }
            std::byte* bytes =
                call.Mapped(call.Arg(1), static_cast<std::size_t>(frames) * stream->frame_bytes);
            if (bytes == nullptr) {
                call.Return(static_cast<std::uint32_t>(kErrorIllegalArgument));
                return;
            }
            const std::int64_t timeout = Join64(call.Arg(4), call.Arg(5));
            call.Return(static_cast<std::uint32_t>(function(stream->host, bytes, frames, timeout)));
        });
    }
    registry.Add("AAudioStream_waitForStateChange", [](HleCall& call) {
        using Wait = std::int32_t (*)(void*, std::int32_t, std::int32_t*, std::int64_t);
        static const auto wait = Fn<Wait>("AAudioStream_waitForStateChange");
        const auto stream = FindStream(call.Arg(0));
        if (wait == nullptr || stream == nullptr) {
            call.Return(static_cast<std::uint32_t>(kErrorBadHandle));
            return;
        }
        std::int32_t next = 0;
        const std::int32_t result = wait(stream->host, static_cast<std::int32_t>(call.Arg(1)),
                                         &next, Join64(call.Arg(4), call.Arg(5)));
        WriteGuestU32(call, call.Arg(2), static_cast<std::uint32_t>(next));
        call.Return(static_cast<std::uint32_t>(result));
    });
    registry.Add("AAudioStream_setBufferSizeInFrames", [](HleCall& call) {
        using Set = std::int32_t (*)(void*, std::int32_t);
        static const auto set = Fn<Set>("AAudioStream_setBufferSizeInFrames");
        const auto stream = FindStream(call.Arg(0));
        call.Return(set != nullptr && stream != nullptr
                        ? static_cast<std::uint32_t>(
                              set(stream->host, static_cast<std::int32_t>(call.Arg(1))))
                        : static_cast<std::uint32_t>(kErrorBadHandle));
    });
    registry.Add("AAudioStream_getTimestamp", [](HleCall& call) {
        using Timestamp = std::int32_t (*)(void*, std::int32_t, std::int64_t*, std::int64_t*);
        static const auto timestamp = Fn<Timestamp>("AAudioStream_getTimestamp");
        const auto stream = FindStream(call.Arg(0));
        if (timestamp == nullptr || stream == nullptr) {
            call.Return(static_cast<std::uint32_t>(kErrorBadHandle));
            return;
        }
        std::int64_t position = 0;
        std::int64_t nanos = 0;
        const std::int32_t result =
            timestamp(stream->host, static_cast<std::int32_t>(call.Arg(1)), &position, &nanos);
        // A failed call leaves both outputs as the guest has them.
        if (result == 0 && call.Arg(2) != 0) {
            call.CopyOut(call.Arg(2), &position, sizeof(position));
        }
        if (result == 0 && call.Arg(3) != 0) {
            call.CopyOut(call.Arg(3), &nanos, sizeof(nanos));
        }
        call.Return(static_cast<std::uint32_t>(result));
    });
    for (const char* name :
         {"AAudioStream_getState", "AAudioStream_getBufferSizeInFrames",
          "AAudioStream_getFramesPerBurst", "AAudioStream_getBufferCapacityInFrames",
          "AAudioStream_getFramesPerDataCallback", "AAudioStream_getXRunCount",
          "AAudioStream_getSampleRate", "AAudioStream_getChannelCount",
          "AAudioStream_getSamplesPerFrame", "AAudioStream_getDeviceId",
          "AAudioStream_getFormat", "AAudioStream_getSharingMode",
          "AAudioStream_getPerformanceMode", "AAudioStream_getDirection",
          "AAudioStream_getUsage", "AAudioStream_getContentType", "AAudioStream_getInputPreset",
          "AAudioStream_getSessionId"}) {
        AddStreamGetter(registry, name);
    }
    for (const char* name : {"AAudioStream_getFramesWritten", "AAudioStream_getFramesRead"}) {
        AddStreamGetter64(registry, name);
    }
    // Whether the stream runs on the low-latency MMAP path. The answer only
    // tunes buffer sizes in the engines that ask; the shared path is the
    // conservative one, so the guest is told it is not on MMAP.
    registry.Add("AAudioStream_isMMapUsed", [](HleCall& call) { call.Return(0); });
    // The process-wide MMAP policy (API 26), the platform's own: the streams the
    // container opens for the guest are this process's streams.
    registry.Add("AAudio_getMMapPolicy", [](HleCall& call) {
        using Get = std::int32_t (*)();
        static const auto get = Fn<Get>("AAudio_getMMapPolicy");
        call.Return(static_cast<std::uint32_t>(get != nullptr ? get() : 0));  // AAUDIO_UNSPECIFIED
    });
    registry.Add("AAudio_setMMapPolicy", [](HleCall& call) {
        using Set = std::int32_t (*)(std::int32_t);
        static const auto set = Fn<Set>("AAudio_setMMapPolicy");
        call.Return(static_cast<std::uint32_t>(
            set != nullptr ? set(static_cast<std::int32_t>(call.Arg(0))) : kErrorUnavailable));
    });
    static std::unordered_map<std::int32_t, std::uint32_t> result_texts;
    static std::unordered_map<std::int32_t, std::uint32_t> state_texts;
    registry.Add("AAudio_convertResultToText", [&registry](HleCall& call) {
        using Text = const char* (*)(std::int32_t);
        static const auto text = Fn<Text>("AAudio_convertResultToText");
        const auto value = static_cast<std::int32_t>(call.Arg(0));
        call.Return(TextCell(registry, result_texts, value, text != nullptr ? text(value) : nullptr));
    });
    registry.Add("AAudio_convertStreamStateToText", [&registry](HleCall& call) {
        using Text = const char* (*)(std::int32_t);
        static const auto text = Fn<Text>("AAudio_convertStreamStateToText");
        const auto value = static_cast<std::int32_t>(call.Arg(0));
        call.Return(TextCell(registry, state_texts, value, text != nullptr ? text(value) : nullptr));
    });
}

}  // namespace armbat
