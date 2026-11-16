// Throwback32 file, GPL-3; see COPYING.
//
// NdkMedia (extractor, codec, format) for 32-bit guests. The guest links the
// libmediandk shim generated from the NDK's API-24 stub library; every call
// traps here by name and is forwarded to the platform's own 64-bit
// libmediandk. Unity's VideoPlayer is the user: it demuxes with
// AMediaExtractor, decodes with AMediaCodec into the Surface of a Java
// SurfaceTexture, and draws that texture.
//
// Media objects are host pointers, so the guest sees small integer handles.
//
// Memory crosses the boundary in three ways:
// - A buffer the guest owns (readSampleData's destination, setBuffer's data)
//   is arena memory, which the host reads and writes in place.
// - A codec's own input and output buffers live in the host process, where the
//   guest cannot address them. Each buffer index gets a guest shadow in the
//   guest's mmap window: getInputBuffer hands out the shadow and
//   queueInputBuffer copies the queued range into the codec's buffer;
//   getOutputBuffer copies the decoded bytes into the shadow first. A codec
//   that renders to a surface has no output buffers, so video frames never
//   cross: they go from the decoder to the SurfaceTexture on the host.
// - Strings and blobs a format answers (getString, getBuffer, toString) are
//   copied into HLE data cells owned by that format, freed with it.
//
// The surface handed to configure is the guest's ANativeWindow handle from
// ANativeWindow_fromSurface; the host window behind it is looked up. No crypto
// object is ever handed out (AMediaCrypto_new answers null, as on a device
// without the scheme), so protected content is not decoded.
//
// AImageReader and AImage (camera feeds, CPU reads of a surface) are the
// platform's too. A reader's window is a host window handle, as any other
// window the guest holds. An image plane is host memory, so getPlaneData
// copies the plane into a guest shadow owned by the image and freed with it.
// The image listener runs the guest's callback on the platform's callback
// thread through the JNI bridge.

#include <android/native_window.h>
#include <media/NdkImage.h>
#include <media/NdkImageReader.h>
#include <media/NdkMediaCodec.h>
#include <media/NdkMediaCrypto.h>
#include <media/NdkMediaError.h>
#include <media/NdkMediaExtractor.h>
#include <media/NdkMediaFormat.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "armbat/guest_arena.h"
#include "armbat/handles.h"
#include "armbat/hle.h"
#include "armbat/jni_bridge.h"
#include "armbat/log.h"

namespace armbat {
namespace {

constexpr std::size_t kMaxText = 4096;
constexpr unsigned kLogBudget = 12;

std::uint32_t Status(media_status_t status) {
    return static_cast<std::uint32_t>(static_cast<std::int32_t>(status));
}

std::int64_t Join64(std::uint32_t low, std::uint32_t high) {
    return static_cast<std::int64_t>((static_cast<std::uint64_t>(high) << 32) | low);
}

void Return64(HleCall& call, std::int64_t value) {
    const auto bits = static_cast<std::uint64_t>(value);
    call.ReturnPair(static_cast<std::uint32_t>(bits), static_cast<std::uint32_t>(bits >> 32));
}

// A string or blob a format answered, copied into guest memory. It stays valid
// until the same key is asked again with a different value, or the format is
// deleted, which is the platform's own lifetime for these pointers.
struct Cell {
    std::uint32_t address = 0;
    std::string bytes;
};

struct Format {
    AMediaFormat* host = nullptr;
    std::unordered_map<std::string, Cell> cells;
};

// One codec buffer index's guest copy. `valid` is how many bytes of the
// output buffer the last dequeueOutputBuffer said hold data (offset + size).
struct Shadow {
    std::uint32_t address = 0;
    std::uint32_t size = 0;
    std::uint32_t valid = 0;
};

struct Codec {
    AMediaCodec* host = nullptr;
    std::string name;
    std::mutex mutex;  // the shadows: a decoder is fed and drained from two threads
    std::unordered_map<std::size_t, Shadow> inputs;
    std::unordered_map<std::size_t, Shadow> outputs;
    std::uint64_t queued = 0;
    std::uint64_t dequeued = 0;
    std::uint64_t rendered = 0;
};

struct Extractor {
    AMediaExtractor* host = nullptr;
};

std::mutex g_mutex;
std::unordered_map<std::uint32_t, std::shared_ptr<Extractor>> g_extractors;
std::unordered_map<std::uint32_t, std::shared_ptr<Codec>> g_codecs;
std::unordered_map<std::uint32_t, std::shared_ptr<Format>> g_formats;
std::uint32_t g_next_handle = 0x0ED00001u;
HleRegistry* g_registry = nullptr;

template <typename Object>
std::shared_ptr<Object> Find(std::unordered_map<std::uint32_t, std::shared_ptr<Object>>& table,
                             std::uint32_t handle) {
    const std::lock_guard lock(g_mutex);
    const auto it = table.find(handle);
    return it != table.end() ? it->second : nullptr;
}

template <typename Object>
std::uint32_t Insert(std::unordered_map<std::uint32_t, std::shared_ptr<Object>>& table,
                     std::shared_ptr<Object> object) {
    const std::lock_guard lock(g_mutex);
    const std::uint32_t handle = g_next_handle++;
    table[handle] = std::move(object);
    return handle;
}

template <typename Object>
std::shared_ptr<Object> Remove(std::unordered_map<std::uint32_t, std::shared_ptr<Object>>& table,
                               std::uint32_t handle) {
    const std::lock_guard lock(g_mutex);
    const auto it = table.find(handle);
    if (it == table.end()) {
        return nullptr;
    }
    auto object = std::move(it->second);
    table.erase(it);
    return object;
}

// A format the platform created (a track format, an output format) becomes
// the guest's to delete, exactly as on a device.
std::uint32_t AdoptFormat(AMediaFormat* host) {
    if (host == nullptr) {
        return 0;
    }
    auto format = std::make_shared<Format>();
    format->host = host;
    return Insert(g_formats, std::move(format));
}

void ReleaseCells(Format& format) {
    const std::lock_guard lock(g_mutex);
    for (auto& [key, cell] : format.cells) {
        if (g_registry != nullptr) {
            g_registry->ReleaseData(cell.address);
        }
    }
    format.cells.clear();
}

// The guest address of `bytes` held under `key` in `format`; the same address
// again while the value is unchanged.
std::uint32_t CellFor(Format& format, const std::string& key, const void* data, std::size_t size,
                      bool terminate) {
    HleRegistry* registry = nullptr;
    {
        const std::lock_guard lock(g_mutex);
        registry = g_registry;
    }
    if (registry == nullptr) {
        return 0;
    }
    std::string bytes(static_cast<const char*>(data), size);
    if (terminate) {
        bytes.push_back('\0');
    }
    const std::lock_guard lock(g_mutex);
    Cell& cell = format.cells[key];
    if (cell.address != 0 && cell.bytes == bytes) {
        return cell.address;
    }
    registry->ReleaseData(cell.address);
    cell.address = registry->AllocateData(static_cast<std::uint32_t>(std::max<std::size_t>(bytes.size(), 1)));
    cell.bytes = std::move(bytes);
    if (cell.address != 0 && !cell.bytes.empty()) {
        std::memcpy(registry->Arena().Ptr(cell.address), cell.bytes.data(), cell.bytes.size());
    }
    return cell.address;
}

// Grows the guest shadow of one codec buffer to `size` bytes. The caller holds
// the codec's mutex.
bool EnsureShadow(Shadow& shadow, std::size_t size) {
    if (size > UINT32_MAX) {
        return false;
    }
    if (shadow.address != 0 && shadow.size >= size) {
        return true;
    }
    if (shadow.address != 0) {
        ReleaseGuestAnonymous(shadow.address, shadow.size);
    }
    shadow.size = static_cast<std::uint32_t>(std::max<std::size_t>(size, 1));
    shadow.address = AllocateGuestAnonymous(shadow.size);
    if (shadow.address == 0) {
        shadow.size = 0;
        return false;
    }
    return true;
}

void ReleaseShadows(Codec& codec) {
    const std::lock_guard lock(codec.mutex);
    for (auto* table : {&codec.inputs, &codec.outputs}) {
        for (auto& [index, shadow] : *table) {
            if (shadow.address != 0) {
                ReleaseGuestAnonymous(shadow.address, shadow.size);
            }
        }
        table->clear();
    }
}

bool ReadText(HleCall& call, std::uint32_t address, std::string& out) {
    return address != 0 && call.ReadCString(address, out, kMaxText);
}

void LogFailure(const char* what, std::int64_t status) {
    if (LogAllowed("media-fail", kLogBudget)) {
        ARMBAT_LOG_WARN("Armbat", "media: %s failed %lld", what, static_cast<long long>(status));
    }
}

// ---- extractor ---------------------------------------------------------------

void RegisterExtractor(HleRegistry& registry) {
    registry.Add("AMediaExtractor_new", [](HleCall& call) {
        AMediaExtractor* host = AMediaExtractor_new();
        if (host == nullptr) {
            LogFailure("AMediaExtractor_new", 0);
            call.Return(0);
            return;
        }
        auto extractor = std::make_shared<Extractor>();
        extractor->host = host;
        call.Return(Insert(g_extractors, std::move(extractor)));
    });
    registry.Add("AMediaExtractor_delete", [](HleCall& call) {
        const auto extractor = Remove(g_extractors, call.Arg(0));
        call.Return(extractor != nullptr ? Status(AMediaExtractor_delete(extractor->host))
                                         : Status(AMEDIA_ERROR_INVALID_OBJECT));
    });
    // Guest descriptors are host descriptors (guest_kernel.h), so the number
    // goes through unchanged. The offset is r2:r3, the length the first two
    // stacked words.
    registry.Add("AMediaExtractor_setDataSourceFd", [](HleCall& call) {
        const auto extractor = Find(g_extractors, call.Arg(0));
        if (extractor == nullptr) {
            call.Return(Status(AMEDIA_ERROR_INVALID_OBJECT));
            return;
        }
        const int fd = static_cast<int>(call.Arg(1));
        const std::int64_t offset = Join64(call.Arg(2), call.Arg(3));
        const std::int64_t length = Join64(call.Arg(4), call.Arg(5));
        const media_status_t status = AMediaExtractor_setDataSourceFd(extractor->host, fd, offset, length);
        if (LogAllowed("media-source", kLogBudget)) {
            ARMBAT_LOG_INFO("Armbat", "media: extractor 0x%08x source fd %d offset %lld length %lld -> %d",
                            call.Arg(0), fd, static_cast<long long>(offset),
                            static_cast<long long>(length), static_cast<int>(status));
        }
        call.Return(Status(status));
    });
    // A path or URL. The guest sees the host filesystem except /system, and a
    // media file never lives there, so the name goes through unchanged.
    registry.Add("AMediaExtractor_setDataSource", [](HleCall& call) {
        const auto extractor = Find(g_extractors, call.Arg(0));
        std::string location;
        if (extractor == nullptr || !ReadText(call, call.Arg(1), location)) {
            call.Return(Status(extractor == nullptr ? AMEDIA_ERROR_INVALID_OBJECT
                                                    : AMEDIA_ERROR_INVALID_PARAMETER));
            return;
        }
        const media_status_t status = AMediaExtractor_setDataSource(extractor->host, location.c_str());
        if (LogAllowed("media-source", kLogBudget)) {
            ARMBAT_LOG_INFO("Armbat", "media: extractor 0x%08x source %s -> %d", call.Arg(0),
                            location.c_str(), static_cast<int>(status));
        }
        call.Return(Status(status));
    });
    registry.Add("AMediaExtractor_getTrackCount", [](HleCall& call) {
        const auto extractor = Find(g_extractors, call.Arg(0));
        call.Return(extractor != nullptr
                        ? static_cast<std::uint32_t>(AMediaExtractor_getTrackCount(extractor->host))
                        : 0);
    });
    registry.Add("AMediaExtractor_getTrackFormat", [](HleCall& call) {
        const auto extractor = Find(g_extractors, call.Arg(0));
        call.Return(extractor != nullptr
                        ? AdoptFormat(AMediaExtractor_getTrackFormat(extractor->host, call.Arg(1)))
                        : 0);
    });
    for (const bool select : {true, false}) {
        registry.Add(select ? "AMediaExtractor_selectTrack" : "AMediaExtractor_unselectTrack",
                     [select](HleCall& call) {
                         const auto extractor = Find(g_extractors, call.Arg(0));
                         if (extractor == nullptr) {
                             call.Return(Status(AMEDIA_ERROR_INVALID_OBJECT));
                             return;
                         }
                         call.Return(Status(select ? AMediaExtractor_selectTrack(extractor->host, call.Arg(1))
                                                   : AMediaExtractor_unselectTrack(extractor->host, call.Arg(1))));
                     });
    }
    // The destination is the guest's own buffer: arena memory the extractor
    // writes in place.
    registry.Add("AMediaExtractor_readSampleData", [](HleCall& call) {
        const auto extractor = Find(g_extractors, call.Arg(0));
        const std::uint32_t capacity = call.Arg(2);
        std::byte* buffer = call.Mapped(call.Arg(1), capacity);
        if (extractor == nullptr || buffer == nullptr) {
            LogFailure("AMediaExtractor_readSampleData (bad buffer or handle)", -1);
            call.Return(static_cast<std::uint32_t>(-1));
            return;
        }
        const ssize_t read = AMediaExtractor_readSampleData(
            extractor->host, reinterpret_cast<std::uint8_t*>(buffer), capacity);
        call.Return(static_cast<std::uint32_t>(static_cast<std::int32_t>(read)));
    });
    registry.Add("AMediaExtractor_getSampleFlags", [](HleCall& call) {
        const auto extractor = Find(g_extractors, call.Arg(0));
        call.Return(extractor != nullptr ? AMediaExtractor_getSampleFlags(extractor->host) : 0);
    });
    registry.Add("AMediaExtractor_getSampleTrackIndex", [](HleCall& call) {
        const auto extractor = Find(g_extractors, call.Arg(0));
        call.Return(static_cast<std::uint32_t>(
            extractor != nullptr ? AMediaExtractor_getSampleTrackIndex(extractor->host) : -1));
    });
    registry.Add("AMediaExtractor_getSampleTime", [](HleCall& call) {
        const auto extractor = Find(g_extractors, call.Arg(0));
        Return64(call, extractor != nullptr ? AMediaExtractor_getSampleTime(extractor->host) : -1);
    });
    registry.Add("AMediaExtractor_advance", [](HleCall& call) {
        const auto extractor = Find(g_extractors, call.Arg(0));
        call.Return(extractor != nullptr && AMediaExtractor_advance(extractor->host) ? 1 : 0);
    });
    // The position is r2:r3; the mode is the first stacked word.
    registry.Add("AMediaExtractor_seekTo", [](HleCall& call) {
        const auto extractor = Find(g_extractors, call.Arg(0));
        if (extractor == nullptr) {
            call.Return(Status(AMEDIA_ERROR_INVALID_OBJECT));
            return;
        }
        call.Return(Status(AMediaExtractor_seekTo(extractor->host, Join64(call.Arg(2), call.Arg(3)),
                                                  static_cast<SeekMode>(call.Arg(4)))));
    });
    // Protected content is not supported: no DRM init data, no per-sample crypto.
    registry.Add("AMediaExtractor_getPsshInfo", [](HleCall& call) { call.Return(0); });
    registry.Add("AMediaExtractor_getSampleCryptoInfo", [](HleCall& call) { call.Return(0); });
}

// ---- format --------------------------------------------------------------------

void RegisterFormat(HleRegistry& registry) {
    registry.Add("AMediaFormat_new", [](HleCall& call) { call.Return(AdoptFormat(AMediaFormat_new())); });
    registry.Add("AMediaFormat_delete", [](HleCall& call) {
        const auto format = Remove(g_formats, call.Arg(0));
        if (format == nullptr) {
            call.Return(Status(AMEDIA_ERROR_INVALID_OBJECT));
            return;
        }
        ReleaseCells(*format);
        call.Return(Status(AMediaFormat_delete(format->host)));
    });
    registry.Add("AMediaFormat_toString", [](HleCall& call) {
        const auto format = Find(g_formats, call.Arg(0));
        const char* text = format != nullptr ? AMediaFormat_toString(format->host) : nullptr;
        call.Return(text != nullptr ? CellFor(*format, "\x01toString", text, std::strlen(text), true) : 0);
    });

    // Getters: (format, name, out*) -> bool. The value is written only when the
    // key exists, as on a device.
    registry.Add("AMediaFormat_getInt32", [](HleCall& call) {
        const auto format = Find(g_formats, call.Arg(0));
        std::string name;
        std::int32_t value = 0;
        const bool found = format != nullptr && ReadText(call, call.Arg(1), name) &&
                           AMediaFormat_getInt32(format->host, name.c_str(), &value);
        call.Return(found && call.CopyOut(call.Arg(2), &value, sizeof(value)) ? 1 : 0);
    });
    registry.Add("AMediaFormat_getInt64", [](HleCall& call) {
        const auto format = Find(g_formats, call.Arg(0));
        std::string name;
        std::int64_t value = 0;
        const bool found = format != nullptr && ReadText(call, call.Arg(1), name) &&
                           AMediaFormat_getInt64(format->host, name.c_str(), &value);
        call.Return(found && call.CopyOut(call.Arg(2), &value, sizeof(value)) ? 1 : 0);
    });
    registry.Add("AMediaFormat_getFloat", [](HleCall& call) {
        const auto format = Find(g_formats, call.Arg(0));
        std::string name;
        float value = 0;
        const bool found = format != nullptr && ReadText(call, call.Arg(1), name) &&
                           AMediaFormat_getFloat(format->host, name.c_str(), &value);
        call.Return(found && call.CopyOut(call.Arg(2), &value, sizeof(value)) ? 1 : 0);
    });
    // size_t is 32 bits in the guest.
    registry.Add("AMediaFormat_getSize", [](HleCall& call) {
        const auto format = Find(g_formats, call.Arg(0));
        std::string name;
        std::size_t value = 0;
        const bool found = format != nullptr && ReadText(call, call.Arg(1), name) &&
                           AMediaFormat_getSize(format->host, name.c_str(), &value) && value <= UINT32_MAX;
        const auto narrow = static_cast<std::uint32_t>(value);
        call.Return(found && call.CopyOut(call.Arg(2), &narrow, sizeof(narrow)) ? 1 : 0);
    });
    registry.Add("AMediaFormat_getString", [](HleCall& call) {
        const auto format = Find(g_formats, call.Arg(0));
        std::string name;
        const char* text = nullptr;
        if (format == nullptr || !ReadText(call, call.Arg(1), name) ||
            !AMediaFormat_getString(format->host, name.c_str(), &text) || text == nullptr) {
            call.Return(0);
            return;
        }
        const std::uint32_t cell = CellFor(*format, "s:" + name, text, std::strlen(text), true);
        call.Return(cell != 0 && call.CopyOut(call.Arg(2), &cell, sizeof(cell)) ? 1 : 0);
    });
    // (format, name, void** data, size_t* size): codec-specific data such as
    // csd-0, a few dozen bytes.
    registry.Add("AMediaFormat_getBuffer", [](HleCall& call) {
        const auto format = Find(g_formats, call.Arg(0));
        std::string name;
        void* data = nullptr;
        std::size_t size = 0;
        if (format == nullptr || !ReadText(call, call.Arg(1), name) ||
            !AMediaFormat_getBuffer(format->host, name.c_str(), &data, &size) || size > UINT32_MAX) {
            call.Return(0);
            return;
        }
        const std::uint32_t cell = data != nullptr ? CellFor(*format, "b:" + name, data, size, false) : 0;
        const auto narrow = static_cast<std::uint32_t>(size);
        const bool ok = (data == nullptr || cell != 0) && call.CopyOut(call.Arg(2), &cell, sizeof(cell)) &&
                        call.CopyOut(call.Arg(3), &narrow, sizeof(narrow));
        call.Return(ok ? 1 : 0);
    });

    // Setters: (format, name, value).
    registry.Add("AMediaFormat_setInt32", [](HleCall& call) {
        const auto format = Find(g_formats, call.Arg(0));
        std::string name;
        if (format != nullptr && ReadText(call, call.Arg(1), name)) {
            AMediaFormat_setInt32(format->host, name.c_str(), static_cast<std::int32_t>(call.Arg(2)));
        }
    });
    // An int64 value is r2:r3.
    registry.Add("AMediaFormat_setInt64", [](HleCall& call) {
        const auto format = Find(g_formats, call.Arg(0));
        std::string name;
        if (format != nullptr && ReadText(call, call.Arg(1), name)) {
            AMediaFormat_setInt64(format->host, name.c_str(), Join64(call.Arg(2), call.Arg(3)));
        }
    });
    // armeabi-v7a passes floats in core registers (softfp).
    registry.Add("AMediaFormat_setFloat", [](HleCall& call) {
        const auto format = Find(g_formats, call.Arg(0));
        std::string name;
        if (format != nullptr && ReadText(call, call.Arg(1), name)) {
            const std::uint32_t bits = call.Arg(2);
            float value = 0;
            std::memcpy(&value, &bits, sizeof(value));
            AMediaFormat_setFloat(format->host, name.c_str(), value);
        }
    });
    registry.Add("AMediaFormat_setString", [](HleCall& call) {
        const auto format = Find(g_formats, call.Arg(0));
        std::string name;
        std::string value;
        if (format != nullptr && ReadText(call, call.Arg(1), name) && ReadText(call, call.Arg(2), value)) {
            AMediaFormat_setString(format->host, name.c_str(), value.c_str());
        }
    });
    registry.Add("AMediaFormat_setBuffer", [](HleCall& call) {
        const auto format = Find(g_formats, call.Arg(0));
        std::string name;
        const std::uint32_t size = call.Arg(3);
        std::byte* data = call.Mapped(call.Arg(2), size);
        if (format != nullptr && data != nullptr && ReadText(call, call.Arg(1), name)) {
            AMediaFormat_setBuffer(format->host, name.c_str(), data, size);
        }
    });
}

// ---- codec ---------------------------------------------------------------------

std::uint32_t AdoptCodec(AMediaCodec* host, const char* how, const std::string& what) {
    if (LogAllowed("media-codec", kLogBudget)) {
        ARMBAT_LOG_INFO("Armbat", "media: %s(%s) -> %s", how, what.c_str(), host != nullptr ? "codec" : "null");
    }
    if (host == nullptr) {
        return 0;
    }
    auto codec = std::make_shared<Codec>();
    codec->host = host;
    codec->name = what;
    return Insert(g_codecs, std::move(codec));
}

void RegisterCodec(HleRegistry& registry) {
    for (const char* how : {"AMediaCodec_createDecoderByType", "AMediaCodec_createEncoderByType",
                            "AMediaCodec_createCodecByName"}) {
        registry.Add(how, [how](HleCall& call) {
            std::string what;
            if (!ReadText(call, call.Arg(0), what)) {
                call.Return(0);
                return;
            }
            AMediaCodec* host = nullptr;
            if (std::strcmp(how, "AMediaCodec_createDecoderByType") == 0) {
                host = AMediaCodec_createDecoderByType(what.c_str());
            } else if (std::strcmp(how, "AMediaCodec_createEncoderByType") == 0) {
                host = AMediaCodec_createEncoderByType(what.c_str());
            } else {
                host = AMediaCodec_createCodecByName(what.c_str());
            }
            call.Return(AdoptCodec(host, how, what));
        });
    }
    registry.Add("AMediaCodec_delete", [](HleCall& call) {
        const auto codec = Remove(g_codecs, call.Arg(0));
        if (codec == nullptr) {
            call.Return(Status(AMEDIA_ERROR_INVALID_OBJECT));
            return;
        }
        const media_status_t status = AMediaCodec_delete(codec->host);
        ReleaseShadows(*codec);
        if (LogAllowed("media-codec", kLogBudget)) {
            ARMBAT_LOG_INFO("Armbat", "media: %s deleted after %llu inputs, %llu outputs, %llu rendered",
                            codec->name.c_str(), static_cast<unsigned long long>(codec->queued),
                            static_cast<unsigned long long>(codec->dequeued),
                            static_cast<unsigned long long>(codec->rendered));
        }
        call.Return(Status(status));
    });
    // (codec, format, surface, crypto, flags). The surface is the guest's
    // ANativeWindow handle; crypto is always null here (see the top).
    registry.Add("AMediaCodec_configure", [](HleCall& call) {
        const auto codec = Find(g_codecs, call.Arg(0));
        const auto format = Find(g_formats, call.Arg(1));
        if (codec == nullptr || format == nullptr) {
            call.Return(Status(codec == nullptr ? AMEDIA_ERROR_INVALID_OBJECT : AMEDIA_ERROR_INVALID_PARAMETER));
            return;
        }
        ANativeWindow* window = nullptr;
        if (call.Arg(2) != 0) {
            window = static_cast<ANativeWindow*>(LookupHostHandle(call.Arg(2)));
            if (window == nullptr) {
                ARMBAT_LOG_WARN("Armbat", "media: %s configure: window handle 0x%08x has no host window",
                                codec->name.c_str(), call.Arg(2));
                call.Return(Status(AMEDIA_ERROR_INVALID_PARAMETER));
                return;
            }
        }
        const media_status_t status = AMediaCodec_configure(codec->host, format->host, window, nullptr, call.Arg(4));
        if (LogAllowed("media-codec", kLogBudget)) {
            const char* text = AMediaFormat_toString(format->host);
            ARMBAT_LOG_INFO("Armbat", "media: %s configure window 0x%08x flags %u -> %d: %s", codec->name.c_str(),
                            call.Arg(2), call.Arg(4), static_cast<int>(status), text != nullptr ? text : "");
        }
        call.Return(Status(status));
    });
    for (const char* name : {"AMediaCodec_start", "AMediaCodec_stop", "AMediaCodec_flush"}) {
        registry.Add(name, [name](HleCall& call) {
            const auto codec = Find(g_codecs, call.Arg(0));
            if (codec == nullptr) {
                call.Return(Status(AMEDIA_ERROR_INVALID_OBJECT));
                return;
            }
            media_status_t status = AMEDIA_OK;
            if (std::strcmp(name, "AMediaCodec_start") == 0) {
                status = AMediaCodec_start(codec->host);
            } else if (std::strcmp(name, "AMediaCodec_stop") == 0) {
                status = AMediaCodec_stop(codec->host);
            } else {
                status = AMediaCodec_flush(codec->host);
            }
            if (status != AMEDIA_OK) {
                LogFailure(name, status);
            }
            call.Return(Status(status));
        });
    }
    // The timeout is r2:r3.
    registry.Add("AMediaCodec_dequeueInputBuffer", [](HleCall& call) {
        const auto codec = Find(g_codecs, call.Arg(0));
        const ssize_t index = codec != nullptr
                                  ? AMediaCodec_dequeueInputBuffer(codec->host, Join64(call.Arg(2), call.Arg(3)))
                                  : AMEDIA_ERROR_INVALID_OBJECT;
        call.Return(static_cast<std::uint32_t>(static_cast<std::int32_t>(index)));
    });
    // (codec, index, size_t* out_size) -> the guest shadow of that input buffer.
    registry.Add("AMediaCodec_getInputBuffer", [](HleCall& call) {
        const auto codec = Find(g_codecs, call.Arg(0));
        std::size_t size = 0;
        std::uint8_t* host = codec != nullptr ? AMediaCodec_getInputBuffer(codec->host, call.Arg(1), &size) : nullptr;
        if (host == nullptr) {
            call.Return(0);
            return;
        }
        std::uint32_t address = 0;
        {
            const std::lock_guard lock(codec->mutex);
            Shadow& shadow = codec->inputs[call.Arg(1)];
            if (EnsureShadow(shadow, size)) {
                address = shadow.address;
            }
        }
        if (address == 0) {
            LogFailure("AMediaCodec_getInputBuffer (no guest memory)", static_cast<std::int64_t>(size));
            call.Return(0);
            return;
        }
        const auto narrow = static_cast<std::uint32_t>(size);
        if (call.Arg(2) != 0) {
            call.CopyOut(call.Arg(2), &narrow, sizeof(narrow));
        }
        call.Return(address);
    });
    // (codec, index, off_t offset, size_t size, uint64_t time, uint32_t flags):
    // the time is the first two stacked words, the flags the third. The queued
    // range of the shadow is copied into the codec's own buffer first.
    registry.Add("AMediaCodec_queueInputBuffer", [](HleCall& call) {
        const auto codec = Find(g_codecs, call.Arg(0));
        if (codec == nullptr) {
            call.Return(Status(AMEDIA_ERROR_INVALID_OBJECT));
            return;
        }
        const std::size_t index = call.Arg(1);
        const std::uint32_t offset = call.Arg(2);
        const std::uint32_t size = call.Arg(3);
        const auto time = static_cast<std::uint64_t>(Join64(call.Arg(4), call.Arg(5)));
        const std::uint32_t flags = call.Arg(6);
        if (size != 0) {
            std::size_t capacity = 0;
            std::uint8_t* host = AMediaCodec_getInputBuffer(codec->host, index, &capacity);
            const std::lock_guard lock(codec->mutex);
            const auto shadow = codec->inputs.find(index);
            const bool fits = static_cast<std::uint64_t>(offset) + size <= capacity &&
                              shadow != codec->inputs.end() &&
                              static_cast<std::uint64_t>(offset) + size <= shadow->second.size;
            std::byte* source = fits ? call.Mapped(shadow->second.address + offset, size) : nullptr;
            if (host == nullptr || source == nullptr) {
                LogFailure("AMediaCodec_queueInputBuffer (range outside the buffer)", size);
                call.Return(Status(AMEDIA_ERROR_INVALID_PARAMETER));
                return;
            }
            std::memcpy(host + offset, source, size);
        }
        const media_status_t status = AMediaCodec_queueInputBuffer(codec->host, index, offset, size, time, flags);
        if (++codec->queued == 1 && LogAllowed("media-codec", kLogBudget)) {
            ARMBAT_LOG_INFO("Armbat", "media: %s first input %u bytes at %llu us -> %d", codec->name.c_str(), size,
                            static_cast<unsigned long long>(time), static_cast<int>(status));
        }
        call.Return(Status(status));
    });
    // (codec, AMediaCodecBufferInfo* info, int64_t timeout): the timeout is
    // r2:r3. The info struct is laid out the same in both ABIs (int32, int32,
    // int64 at 8, uint32 at 16; 24 bytes).
    static_assert(sizeof(AMediaCodecBufferInfo) == 24 && offsetof(AMediaCodecBufferInfo, presentationTimeUs) == 8 &&
                  offsetof(AMediaCodecBufferInfo, flags) == 16);
    registry.Add("AMediaCodec_dequeueOutputBuffer", [](HleCall& call) {
        const auto codec = Find(g_codecs, call.Arg(0));
        if (codec == nullptr) {
            call.Return(Status(AMEDIA_ERROR_INVALID_OBJECT));
            return;
        }
        AMediaCodecBufferInfo info{};
        const ssize_t index = AMediaCodec_dequeueOutputBuffer(codec->host, &info, Join64(call.Arg(2), call.Arg(3)));
        if (index >= 0) {
            call.CopyOut(call.Arg(1), &info, sizeof(info));
            const std::lock_guard lock(codec->mutex);
            codec->outputs[static_cast<std::size_t>(index)].valid =
                static_cast<std::uint32_t>(std::max<std::int64_t>(0, static_cast<std::int64_t>(info.offset) + info.size));
            if (++codec->dequeued == 1 && LogAllowed("media-codec", kLogBudget)) {
                ARMBAT_LOG_INFO("Armbat", "media: %s first output %d bytes at %lld us flags %u", codec->name.c_str(),
                                info.size, static_cast<long long>(info.presentationTimeUs), info.flags);
            }
        } else if (index == AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED && LogAllowed("media-format", kLogBudget)) {
            AMediaFormat* format = AMediaCodec_getOutputFormat(codec->host);
            const char* text = format != nullptr ? AMediaFormat_toString(format) : nullptr;
            ARMBAT_LOG_INFO("Armbat", "media: %s output format %s", codec->name.c_str(), text != nullptr ? text : "?");
            if (format != nullptr) {
                AMediaFormat_delete(format);
            }
        } else if (index < 0 && index != AMEDIACODEC_INFO_TRY_AGAIN_LATER &&
                   index != AMEDIACODEC_INFO_OUTPUT_BUFFERS_CHANGED) {
            LogFailure("AMediaCodec_dequeueOutputBuffer", index);
        }
        call.Return(static_cast<std::uint32_t>(static_cast<std::int32_t>(index)));
    });
    // (codec, window): moves a surface-mode decoder to another window without
    // a reconfigure. The window is the guest's handle, looked up as in
    // configure.
    registry.Add("AMediaCodec_setOutputSurface", [](HleCall& call) {
        const auto codec = Find(g_codecs, call.Arg(0));
        if (codec == nullptr) {
            call.Return(Status(AMEDIA_ERROR_INVALID_OBJECT));
            return;
        }
        auto* window = static_cast<ANativeWindow*>(LookupHostHandle(call.Arg(1)));
        if (window == nullptr) {
            ARMBAT_LOG_WARN("Armbat", "media: %s setOutputSurface: window handle 0x%08x has no host window",
                            codec->name.c_str(), call.Arg(1));
            call.Return(Status(AMEDIA_ERROR_INVALID_PARAMETER));
            return;
        }
        const media_status_t status = AMediaCodec_setOutputSurface(codec->host, window);
        if (LogAllowed("media-codec", kLogBudget)) {
            ARMBAT_LOG_INFO("Armbat", "media: %s setOutputSurface 0x%08x -> %d", codec->name.c_str(), call.Arg(1),
                            static_cast<int>(status));
        }
        call.Return(Status(status));
    });
    // Protected content needs a crypto object, and none is handed out.
    registry.Add("AMediaCodec_queueSecureInputBuffer", [](HleCall& call) {
        LogFailure("AMediaCodec_queueSecureInputBuffer (no crypto in this container)", AMEDIA_ERROR_UNSUPPORTED);
        call.Return(Status(AMEDIA_ERROR_UNSUPPORTED));
    });
    registry.Add("AMediaCodec_getOutputFormat", [](HleCall& call) {
        const auto codec = Find(g_codecs, call.Arg(0));
        call.Return(codec != nullptr ? AdoptFormat(AMediaCodec_getOutputFormat(codec->host)) : 0);
    });
    // (codec, index, size_t* out_size). A codec that renders to a surface has
    // no output buffer and answers null; otherwise the decoded bytes are copied
    // into the guest shadow of that index.
    registry.Add("AMediaCodec_getOutputBuffer", [](HleCall& call) {
        const auto codec = Find(g_codecs, call.Arg(0));
        std::size_t size = 0;
        std::uint8_t* host = codec != nullptr ? AMediaCodec_getOutputBuffer(codec->host, call.Arg(1), &size) : nullptr;
        if (host == nullptr) {
            call.Return(0);
            return;
        }
        std::uint32_t address = 0;
        {
            const std::lock_guard lock(codec->mutex);
            Shadow& shadow = codec->outputs[call.Arg(1)];
            if (EnsureShadow(shadow, size)) {
                const std::size_t valid = shadow.valid != 0 ? std::min<std::size_t>(shadow.valid, size) : size;
                std::byte* target = call.Mapped(shadow.address, valid);
                if (target != nullptr) {
                    std::memcpy(target, host, valid);
                    address = shadow.address;
                }
            }
        }
        if (address == 0) {
            LogFailure("AMediaCodec_getOutputBuffer (no guest memory)", static_cast<std::int64_t>(size));
            call.Return(0);
            return;
        }
        const auto narrow = static_cast<std::uint32_t>(size);
        if (call.Arg(2) != 0) {
            call.CopyOut(call.Arg(2), &narrow, sizeof(narrow));
        }
        call.Return(address);
    });
    registry.Add("AMediaCodec_releaseOutputBuffer", [](HleCall& call) {
        const auto codec = Find(g_codecs, call.Arg(0));
        if (codec == nullptr) {
            call.Return(Status(AMEDIA_ERROR_INVALID_OBJECT));
            return;
        }
        const bool render = (call.Arg(2) & 0xff) != 0;
        const media_status_t status = AMediaCodec_releaseOutputBuffer(codec->host, call.Arg(1), render);
        if (render && status == AMEDIA_OK && ++codec->rendered == 1 && LogAllowed("media-codec", kLogBudget)) {
            ARMBAT_LOG_INFO("Armbat", "media: %s first frame rendered to its surface", codec->name.c_str());
        }
        if (status != AMEDIA_OK) {
            LogFailure("AMediaCodec_releaseOutputBuffer", status);
        }
        call.Return(Status(status));
    });
    // The render time is r2:r3, in nanoseconds.
    registry.Add("AMediaCodec_releaseOutputBufferAtTime", [](HleCall& call) {
        const auto codec = Find(g_codecs, call.Arg(0));
        if (codec == nullptr) {
            call.Return(Status(AMEDIA_ERROR_INVALID_OBJECT));
            return;
        }
        const media_status_t status =
            AMediaCodec_releaseOutputBufferAtTime(codec->host, call.Arg(1), Join64(call.Arg(2), call.Arg(3)));
        if (status == AMEDIA_OK) {
            ++codec->rendered;
        }
        call.Return(Status(status));
    });
}

// No crypto scheme is offered (see the top): the answers a device without the
// scheme gives, named so they do not log as unimplemented.
//
// Throwback32: DRM (AMediaDrm) follows the same rule. Without a scheme there
// is no drm object: createByUUID answers null, and a call on a drm finds none,
// which the platform answers with AMEDIA_ERROR_INVALID_OBJECT. A drm session
// would only make keys for a crypto object, and protected samples need one.
//
// A codec crypto info is plain data (subsample sizes, key, iv, pattern), so it
// is the platform's own object; queueSecureInputBuffer still refuses it.
struct CryptoInfo {
    AMediaCodecCryptoInfo* host = nullptr;
};
std::unordered_map<std::uint32_t, std::shared_ptr<CryptoInfo>> g_crypto_infos;

void RegisterCrypto(HleRegistry& registry) {
    registry.Add("AMediaCrypto_isCryptoSchemeSupported", [](HleCall& call) { call.Return(0); });
    registry.Add("AMediaCrypto_requiresSecureDecoderComponent", [](HleCall& call) { call.Return(0); });
    registry.Add("AMediaCrypto_new", [](HleCall& call) { call.Return(0); });
    registry.Add("AMediaCrypto_delete", [](HleCall&) {});

    registry.Add("AMediaDrm_isCryptoSchemeSupported", [](HleCall& call) { call.Return(0); });
    registry.Add("AMediaDrm_createByUUID", [](HleCall& call) { call.Return(0); });
    registry.Add("AMediaDrm_release", [](HleCall&) {});
    for (const char* name :
         {"AMediaDrm_setOnEventListener", "AMediaDrm_openSession", "AMediaDrm_closeSession",
          "AMediaDrm_getKeyRequest", "AMediaDrm_provideKeyResponse", "AMediaDrm_restoreKeys",
          "AMediaDrm_removeKeys", "AMediaDrm_queryKeyStatus", "AMediaDrm_getProvisionRequest",
          "AMediaDrm_provideProvisionResponse", "AMediaDrm_getSecureStops",
          "AMediaDrm_releaseSecureStops", "AMediaDrm_getPropertyString",
          "AMediaDrm_getPropertyByteArray", "AMediaDrm_setPropertyString",
          "AMediaDrm_setPropertyByteArray", "AMediaDrm_encrypt", "AMediaDrm_decrypt",
          "AMediaDrm_sign", "AMediaDrm_verify"}) {
        registry.Add(name, [](HleCall& call) { call.Return(Status(AMEDIA_ERROR_INVALID_OBJECT)); });
    }

    registry.Add("AMediaCodecCryptoInfo_new", [](HleCall& call) {
        const auto count = static_cast<std::int32_t>(call.Arg(0));
        std::uint8_t key[16];
        std::uint8_t iv[16];
        if (count < 0 || count > 65536 || !call.CopyIn(call.Arg(1), key, sizeof(key)) ||
            !call.CopyIn(call.Arg(2), iv, sizeof(iv))) {
            call.Return(0);
            return;
        }
        // The size arrays are size_t: 32 bits each in the guest.
        std::vector<std::uint32_t> clear32(static_cast<std::size_t>(count));
        std::vector<std::uint32_t> encrypted32(static_cast<std::size_t>(count));
        const std::size_t bytes = clear32.size() * sizeof(std::uint32_t);
        if (count > 0 && (!call.CopyIn(call.Arg(4), clear32.data(), bytes) ||
                          !call.CopyIn(call.Arg(5), encrypted32.data(), bytes))) {
            call.Return(0);
            return;
        }
        std::vector<std::size_t> clear(clear32.begin(), clear32.end());
        std::vector<std::size_t> encrypted(encrypted32.begin(), encrypted32.end());
        AMediaCodecCryptoInfo* host =
            AMediaCodecCryptoInfo_new(count, key, iv, static_cast<cryptoinfo_mode_t>(call.Arg(3)),
                                      clear.data(), encrypted.data());
        if (host == nullptr) {
            call.Return(0);
            return;
        }
        auto info = std::make_shared<CryptoInfo>();
        info->host = host;
        call.Return(Insert(g_crypto_infos, std::move(info)));
    });
    registry.Add("AMediaCodecCryptoInfo_delete", [](HleCall& call) {
        const auto info = Remove(g_crypto_infos, call.Arg(0));
        call.Return(Status(info != nullptr ? AMediaCodecCryptoInfo_delete(info->host)
                                           : AMEDIA_ERROR_INVALID_OBJECT));
    });
    registry.Add("AMediaCodecCryptoInfo_setPattern", [](HleCall& call) {
        const auto info = Find(g_crypto_infos, call.Arg(0));
        cryptoinfo_pattern_t pattern{};
        if (info != nullptr && call.CopyIn(call.Arg(1), &pattern, sizeof(pattern))) {
            AMediaCodecCryptoInfo_setPattern(info->host, &pattern);
        }
    });
}

// ---- image reader ------------------------------------------------------------

struct ImageReader {
    AImageReader* host = nullptr;
    std::uint32_t window = 0;  // host handle of the reader's window, made once
    std::uint32_t listener_context = 0;
    std::uint32_t listener_callback = 0;
};

struct Image {
    AImage* host = nullptr;
    std::mutex mutex;
    std::unordered_map<int, Shadow> planes;
};

std::unordered_map<std::uint32_t, std::shared_ptr<ImageReader>> g_readers;
std::unordered_map<std::uint32_t, std::shared_ptr<Image>> g_images;

// The host listener's context is the guest handle, not the object, so a call
// that races AImageReader_delete finds nothing instead of freed memory.
void OnImageAvailable(void* context, AImageReader* /*host*/) {
    const auto handle = static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(context));
    const auto reader = Find(g_readers, handle);
    std::uint32_t callback = 0;
    std::uint32_t guest_context = 0;
    if (reader != nullptr) {
        const std::lock_guard lock(g_mutex);
        callback = reader->listener_callback;
        guest_context = reader->listener_context;
    }
    if (callback == 0) {
        return;
    }
    JniBridge* bridge = CurrentJniBridge();
    std::uint32_t ignored = 0;
    if ((bridge == nullptr || !bridge->CallGuest(callback, {guest_context, handle}, &ignored)) &&
        LogAllowed("image-listener", kLogBudget)) {
        ARMBAT_LOG_WARN("Armbat", "media: image listener 0x%08x could not run", callback);
    }
}

// (object, int32_t* out) getters.
template <typename Object, typename Host>
void AddInt32Getter(HleRegistry& registry, const char* name,
                    std::unordered_map<std::uint32_t, std::shared_ptr<Object>>& table,
                    media_status_t (*get)(const Host*, int32_t*)) {
    registry.Add(name, [&table, get](HleCall& call) {
        const auto object = Find(table, call.Arg(0));
        if (object == nullptr || call.Arg(1) == 0) {
            call.Return(Status(AMEDIA_ERROR_INVALID_PARAMETER));
            return;
        }
        std::int32_t value = 0;
        const media_status_t status = get(object->host, &value);
        if (status == AMEDIA_OK) {
            call.CopyOut(call.Arg(1), &value, sizeof(value));
        }
        call.Return(Status(status));
    });
}

void RegisterImageReader(HleRegistry& registry) {
    // (width, height, format, maxImages, AImageReader** out)
    registry.Add("AImageReader_new", [](HleCall& call) {
        const std::uint32_t out = call.Arg(4);
        if (out == 0) {
            call.Return(Status(AMEDIA_ERROR_INVALID_PARAMETER));
            return;
        }
        AImageReader* host = nullptr;
        const media_status_t status =
            AImageReader_new(static_cast<int32_t>(call.Arg(0)), static_cast<int32_t>(call.Arg(1)),
                             static_cast<int32_t>(call.Arg(2)), static_cast<int32_t>(call.Arg(3)),
                             &host);
        std::uint32_t handle = 0;
        if (status == AMEDIA_OK && host != nullptr) {
            auto reader = std::make_shared<ImageReader>();
            reader->host = host;
            handle = Insert(g_readers, std::move(reader));
        } else {
            LogFailure("AImageReader_new", status);
        }
        call.CopyOut(out, &handle, sizeof(handle));
        call.Return(Status(status));
    });
    registry.Add("AImageReader_delete", [](HleCall& call) {
        const auto reader = Remove(g_readers, call.Arg(0));
        if (reader != nullptr) {
            AImageReader_delete(reader->host);
        }
    });
    registry.Add("AImageReader_getWindow", [](HleCall& call) {
        const auto reader = Find(g_readers, call.Arg(0));
        if (reader == nullptr || call.Arg(1) == 0) {
            call.Return(Status(AMEDIA_ERROR_INVALID_PARAMETER));
            return;
        }
        ANativeWindow* window = nullptr;
        const media_status_t status = AImageReader_getWindow(reader->host, &window);
        std::uint32_t handle = 0;
        if (status == AMEDIA_OK && window != nullptr) {
            const std::lock_guard lock(g_mutex);
            if (reader->window == 0) {
                reader->window = RegisterHostHandle(window);
            }
            handle = reader->window;
        }
        call.CopyOut(call.Arg(1), &handle, sizeof(handle));
        call.Return(Status(status));
    });
    // (reader, AImageReader_ImageListener* {context, onImageAvailable}); null clears.
    registry.Add("AImageReader_setImageListener", [](HleCall& call) {
        const std::uint32_t handle = call.Arg(0);
        const auto reader = Find(g_readers, handle);
        if (reader == nullptr) {
            call.Return(Status(AMEDIA_ERROR_INVALID_PARAMETER));
            return;
        }
        std::uint32_t guest[2] = {};
        const bool set = call.Arg(1) != 0 && call.CopyIn(call.Arg(1), guest, sizeof(guest));
        {
            const std::lock_guard lock(g_mutex);
            reader->listener_context = set ? guest[0] : 0;
            reader->listener_callback = set ? guest[1] : 0;
        }
        AImageReader_ImageListener listener{
            reinterpret_cast<void*>(static_cast<std::uintptr_t>(handle)), OnImageAvailable};
        call.Return(Status(AImageReader_setImageListener(reader->host, set ? &listener : nullptr)));
    });
    const auto acquire = [&registry](const char* name,
                                     media_status_t (*take)(AImageReader*, AImage**)) {
        registry.Add(name, [take](HleCall& call) {
            const auto reader = Find(g_readers, call.Arg(0));
            if (reader == nullptr || call.Arg(1) == 0) {
                call.Return(Status(AMEDIA_ERROR_INVALID_PARAMETER));
                return;
            }
            AImage* host = nullptr;
            const media_status_t status = take(reader->host, &host);
            std::uint32_t handle = 0;
            if (status == AMEDIA_OK && host != nullptr) {
                auto image = std::make_shared<Image>();
                image->host = host;
                handle = Insert(g_images, std::move(image));
            }
            call.CopyOut(call.Arg(1), &handle, sizeof(handle));
            call.Return(Status(status));
        });
    };
    acquire("AImageReader_acquireNextImage", AImageReader_acquireNextImage);
    acquire("AImageReader_acquireLatestImage", AImageReader_acquireLatestImage);
    AddInt32Getter(registry, "AImageReader_getWidth", g_readers, AImageReader_getWidth);
    AddInt32Getter(registry, "AImageReader_getHeight", g_readers, AImageReader_getHeight);
    AddInt32Getter(registry, "AImageReader_getFormat", g_readers, AImageReader_getFormat);
    AddInt32Getter(registry, "AImageReader_getMaxImages", g_readers, AImageReader_getMaxImages);

    registry.Add("AImage_delete", [](HleCall& call) {
        const auto image = Remove(g_images, call.Arg(0));
        if (image == nullptr) {
            return;
        }
        AImage_delete(image->host);
        const std::lock_guard lock(image->mutex);
        for (auto& [plane, shadow] : image->planes) {
            if (shadow.address != 0) {
                ReleaseGuestAnonymous(shadow.address, shadow.size);
            }
        }
        image->planes.clear();
    });
    AddInt32Getter(registry, "AImage_getWidth", g_images, AImage_getWidth);
    AddInt32Getter(registry, "AImage_getHeight", g_images, AImage_getHeight);
    AddInt32Getter(registry, "AImage_getFormat", g_images, AImage_getFormat);
    AddInt32Getter(registry, "AImage_getNumberOfPlanes", g_images, AImage_getNumberOfPlanes);
    registry.Add("AImage_getTimestamp", [](HleCall& call) {
        const auto image = Find(g_images, call.Arg(0));
        if (image == nullptr || call.Arg(1) == 0) {
            call.Return(Status(AMEDIA_ERROR_INVALID_PARAMETER));
            return;
        }
        std::int64_t value = 0;
        const media_status_t status = AImage_getTimestamp(image->host, &value);
        if (status == AMEDIA_OK) {
            call.CopyOut(call.Arg(1), &value, sizeof(value));
        }
        call.Return(Status(status));
    });
    registry.Add("AImage_getCropRect", [](HleCall& call) {
        const auto image = Find(g_images, call.Arg(0));
        if (image == nullptr || call.Arg(1) == 0) {
            call.Return(Status(AMEDIA_ERROR_INVALID_PARAMETER));
            return;
        }
        AImageCropRect rect{};
        const media_status_t status = AImage_getCropRect(image->host, &rect);
        if (status == AMEDIA_OK) {
            call.CopyOut(call.Arg(1), &rect, sizeof(rect));  // four int32_t on both sides
        }
        call.Return(Status(status));
    });
    // (image, planeIdx, int32_t* out)
    const auto plane_getter = [&registry](const char* name,
                                          media_status_t (*get)(const AImage*, int, int32_t*)) {
        registry.Add(name, [get](HleCall& call) {
            const auto image = Find(g_images, call.Arg(0));
            if (image == nullptr || call.Arg(2) == 0) {
                call.Return(Status(AMEDIA_ERROR_INVALID_PARAMETER));
                return;
            }
            std::int32_t value = 0;
            const media_status_t status =
                get(image->host, static_cast<int>(call.Arg(1)), &value);
            if (status == AMEDIA_OK) {
                call.CopyOut(call.Arg(2), &value, sizeof(value));
            }
            call.Return(Status(status));
        });
    };
    plane_getter("AImage_getPlanePixelStride", AImage_getPlanePixelStride);
    plane_getter("AImage_getPlaneRowStride", AImage_getPlaneRowStride);
    // (image, planeIdx, uint8_t** data, int* dataLength)
    registry.Add("AImage_getPlaneData", [&registry](HleCall& call) {
        const auto image = Find(g_images, call.Arg(0));
        if (image == nullptr || call.Arg(2) == 0 || call.Arg(3) == 0) {
            call.Return(Status(AMEDIA_ERROR_INVALID_PARAMETER));
            return;
        }
        const int plane = static_cast<int>(call.Arg(1));
        std::uint8_t* data = nullptr;
        int length = 0;
        const media_status_t status = AImage_getPlaneData(image->host, plane, &data, &length);
        if (status != AMEDIA_OK || data == nullptr || length < 0) {
            call.Return(Status(status != AMEDIA_OK ? status : AMEDIA_ERROR_UNKNOWN));
            return;
        }
        std::uint32_t address = 0;
        {
            const std::lock_guard lock(image->mutex);
            Shadow& shadow = image->planes[plane];
            if (EnsureShadow(shadow, static_cast<std::size_t>(length))) {
                std::memcpy(registry.Arena().Ptr(shadow.address), data,
                            static_cast<std::size_t>(length));
                address = shadow.address;
            }
        }
        if (address == 0) {
            LogFailure("AImage_getPlaneData shadow", length);
            call.Return(Status(AMEDIA_ERROR_UNKNOWN));
            return;
        }
        const std::int32_t guest_length = length;
        call.CopyOut(call.Arg(2), &address, sizeof(address));
        call.CopyOut(call.Arg(3), &guest_length, sizeof(guest_length));
        call.Return(Status(AMEDIA_OK));
    });
}

}  // namespace

void RegisterMediandkFunctions(HleRegistry& registry) {
    {
        const std::lock_guard lock(g_mutex);
        g_registry = &registry;
    }
    RegisterExtractor(registry);
    RegisterFormat(registry);
    RegisterCodec(registry);
    RegisterCrypto(registry);
    RegisterImageReader(registry);
}

}  // namespace armbat
