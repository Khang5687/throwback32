// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// guest_hardware_buffer.cpp shows a 32-bit guest a copy of a platform buffer
// while it is locked. The platform here is made up: plain bytes with a stride,
// counted references and locks. The model is one byte array, which is what the
// guest and the platform both have to see.
#include "property.h"

#if !__has_include(<android/hardware_buffer.h>)

int main() {
    std::printf("SKIP no Android buffer headers\n");
    return 0;
}

#else

// Words of the NDK's compiler.
#ifndef __clang__
#define _Nonnull
#define _Nullable
#endif

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "guest_hardware_buffer.cpp"

#include "armbat/a32_machine.h"
#include "armbat/guest_arena.h"
#include "armbat/guest_memory.h"

// ---- the platform ----------------------------------------------------------------

struct AHardwareBuffer {
    AHardwareBuffer_Desc desc{};
    std::vector<std::uint8_t> bytes;
    // Of each plane: where it starts, the step from pixel to pixel and from row
    // to row, its size in pixels and the bytes of one pixel.
    struct Plane {
        std::uint32_t start, pixel, row, width, height, sample;
    };
    std::vector<Plane> planes;
    int refs = 1;
    int locks = 0;
};

namespace {
std::map<AHardwareBuffer*, std::unique_ptr<AHardwareBuffer>> g_alive;
bool g_says_layout = true;  // the mapper can answer lockAndGetInfo
int g_refuse = 0;           // the next lock fails with this
std::string g_broke;

AHardwareBuffer* Alive(const AHardwareBuffer* buffer, const char* call) {
    const auto found = g_alive.find(const_cast<AHardwareBuffer*>(buffer));
    if (found == g_alive.end()) {
        g_broke = std::string(call) + " of a buffer that is gone";
        return nullptr;
    }
    return found->first;
}

int LockIt(AHardwareBuffer* buffer, std::uint64_t usage) {
    if (Alive(buffer, "lock") == nullptr || (usage & ~0xffull) != 0) {
        return -22;
    }
    if (g_refuse != 0) {
        return g_refuse;
    }
    ++buffer->locks;
    return 0;
}
}  // namespace

extern "C" {
int AHardwareBuffer_allocate(const AHardwareBuffer_Desc*, AHardwareBuffer**) { return -12; }
void AHardwareBuffer_acquire(AHardwareBuffer* buffer) {
    if (Alive(buffer, "acquire") != nullptr) {
        ++buffer->refs;
    }
}
void AHardwareBuffer_release(AHardwareBuffer* buffer) {
    if (Alive(buffer, "release") != nullptr && --buffer->refs == 0) {
        g_alive.erase(buffer);
    }
}
void AHardwareBuffer_describe(const AHardwareBuffer* buffer, AHardwareBuffer_Desc* out) {
    if (Alive(buffer, "describe") != nullptr) {
        *out = buffer->desc;
    }
}
int AHardwareBuffer_lock(AHardwareBuffer* buffer, std::uint64_t usage, std::int32_t, const ARect*, void** out) {
    const int status = LockIt(buffer, usage);
    *out = status == 0 ? buffer->bytes.data() + buffer->planes[0].start : nullptr;
    return status;
}
int AHardwareBuffer_lockAndGetInfo(AHardwareBuffer* buffer, std::uint64_t usage, std::int32_t fence, const ARect* rect, void** out,
                                   std::int32_t* pixel, std::int32_t* row) {
    if (!g_says_layout) {
        return -38;
    }
    const int status = AHardwareBuffer_lock(buffer, usage, fence, rect, out);
    if (status == 0) {
        *pixel = static_cast<std::int32_t>(buffer->planes[0].pixel);
        *row = static_cast<std::int32_t>(buffer->planes[0].row);
    }
    return status;
}
int AHardwareBuffer_lockPlanes(AHardwareBuffer* buffer, std::uint64_t usage, std::int32_t, const ARect*, AHardwareBuffer_Planes* out) {
    const int status = LockIt(buffer, usage);
    *out = {};
    if (status == 0) {
        for (const AHardwareBuffer::Plane& plane : buffer->planes) {
            out->planes[out->planeCount++] = {buffer->bytes.data() + plane.start, plane.pixel, plane.row};
        }
    }
    return status;
}
int AHardwareBuffer_unlock(AHardwareBuffer* buffer, std::int32_t* fence) {
    if (fence != nullptr) {
        *fence = -1;
    }
    if (Alive(buffer, "unlock") == nullptr || buffer->locks == 0) {
        g_broke = "unlock of a buffer that is not locked";
        return -22;
    }
    --buffer->locks;
    return 0;
}
int AHardwareBuffer_isSupported(const AHardwareBuffer_Desc*) { return 1; }
int AHardwareBuffer_sendHandleToUnixSocket(const AHardwareBuffer*, int) { return -22; }
int AHardwareBuffer_recvHandleFromUnixSocket(int, AHardwareBuffer**) { return -22; }
int AHardwareBuffer_getId(const AHardwareBuffer* buffer, std::uint64_t* id) {
    *id = reinterpret_cast<std::uintptr_t>(buffer);
    return 0;
}
}

namespace {

constexpr std::uint32_t kStubs = 0x00e00000;
constexpr std::uint32_t kTrap = 0x00f00000;
constexpr std::uint32_t kStack = 0x00800000;
constexpr std::uint32_t kStackSize = 0x00040000;
constexpr std::uint32_t kData = 0x03000000;

class Guest {
public:
    Guest() : arena_(0x0a000000), machine_(arena_), registry_(machine_, arena_, kStubs),
              memory_(arena_, 0x05000000, 0x09000000, 0x04000000, 0x04100000) {
        const std::uint32_t halt = 0xefffffffu;
        std::string error;
        bool ok = arena_.Ok() && arena_.Map(kTrap, 0x1000) && arena_.Map(kStack, kStackSize) && arena_.Map(kData, 0x1000);
        if (ok) {
            std::memcpy(arena_.Ptr(kTrap), &halt, 4);
            machine_.SetReturnTrap(kTrap);
            armbat::SetGuestMemory(&memory_);
            armbat::RegisterHardwareBufferFunctions(registry_);
            ok = registry_.Prepare(&error);
        }
        if (!ok) {
            std::printf("FAIL no guest: %s\n", error.c_str());
            std::exit(1);
        }
    }
    int Call(const char* name, const std::vector<std::uint32_t>& words) {
        machine_.SetSp(kStack + kStackSize - 128);
        return static_cast<int>(machine_.CallFunction(registry_.Resolve(name), words));
    }
    std::uint8_t* At(std::uint32_t address) { return reinterpret_cast<std::uint8_t*>(arena_.Base()) + address; }
    std::uint32_t Word(std::uint32_t address) {
        std::uint32_t value = 0;
        std::memcpy(&value, At(address), 4);
        return value;
    }

private:
    armbat::GuestArena arena_;
    armbat::A32Machine machine_;
    armbat::HleRegistry registry_;
    armbat::GuestMemory memory_;
};
Guest* guest = nullptr;

struct Format {
    std::uint32_t id;
    std::uint32_t pixel;  // bytes; 0: three planes
};

AHardwareBuffer* NewBuffer(prop::Random& random) {
    auto made = std::make_unique<AHardwareBuffer>();
    AHardwareBuffer& b = *made;
    const std::vector<Format> formats = {{AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM, 4}, {AHARDWAREBUFFER_FORMAT_R8G8B8_UNORM, 3},
                                         {AHARDWAREBUFFER_FORMAT_R5G6B5_UNORM, 2},   {AHARDWAREBUFFER_FORMAT_R16G16B16A16_FLOAT, 8},
                                         {AHARDWAREBUFFER_FORMAT_BLOB, 1},           {AHARDWAREBUFFER_FORMAT_Y8Cb8Cr8_420, 0},
                                         {AHARDWAREBUFFER_FORMAT_Y8Cb8Cr8_420, 0}};
    const Format format = random.Pick(formats);
    const bool blob = format.id == AHARDWAREBUFFER_FORMAT_BLOB;
    b.desc.format = format.id;
    b.desc.layers = 1;
    b.desc.width = 1 + random.Below(blob ? 6000 : 40);
    b.desc.height = blob ? 1 : 1 + random.Below(random.Chance(20) ? 300 : 20);
    b.desc.stride = b.desc.width + (blob ? 0 : random.Below(2) * random.Below(24));
    b.desc.usage = 0x33;
    if (format.pixel != 0) {
        b.planes = {{0, format.pixel, b.desc.stride * format.pixel, b.desc.width, b.desc.height, format.pixel}};
        b.bytes.resize(static_cast<std::size_t>(b.desc.stride) * format.pixel * b.desc.height);
    } else {
        // Three planes in either order of the colours, or the colours side by side.
        const std::uint32_t luma = b.desc.stride * b.desc.height;
        const std::uint32_t wide = (b.desc.width + 1) / 2;
        const std::uint32_t high = (b.desc.height + 1) / 2;
        const std::uint32_t pixel = 1 + random.Below(2);
        const std::uint32_t row = (b.desc.stride + 1) / 2 * pixel + random.Below(8) * pixel;
        const std::uint32_t second = pixel == 2 ? 1 : row * high;
        const std::uint32_t swap = random.Below(2);
        b.planes = {{0, 1, b.desc.stride, b.desc.width, b.desc.height, 1},
                    {luma + swap * second, pixel, row, wide, high, 1},
                    {luma + (1 - swap) * second, pixel, row, wide, high, 1}};
        b.bytes.resize(luma + 2 * static_cast<std::size_t>(row) * high);
    }
    for (std::uint8_t& byte : b.bytes) {
        byte = static_cast<std::uint8_t>(random.Next());
    }
    AHardwareBuffer* const buffer = made.get();
    g_alive[buffer] = std::move(made);
    return buffer;
}

struct Lock_ {
    std::uint32_t top, bottom;
    bool writes;
};

// Any order of locks, reads, writes and unlocks: the guest reads the
// platform's bytes in the rows it locked, what it wrote is in the buffer after
// the last unlock, and no other byte changes. Every buffer is given back.
std::string LocksCopy(prop::Random& random) {
    g_broke.clear();
    g_says_layout = random.Chance(60);
    g_refuse = 0;
    AHardwareBuffer* const buffer = NewBuffer(random);
    const std::uint32_t handle = armbat::AdoptHostHardwareBuffer(buffer);
    std::vector<std::uint8_t> model = buffer->bytes;
    std::vector<Lock_> locks;
    std::vector<std::uint32_t> at(buffer->planes.size(), 0);  // the guest's address of each plane
    int refs = 1;
    std::string log = "format " + std::to_string(buffer->desc.format) + " " + std::to_string(buffer->desc.width) + "x" + std::to_string(buffer->desc.height) +
                      " stride " + std::to_string(buffer->desc.stride) + ":";
    for (int step = 0; step < 24; ++step) {
        const std::uint32_t kind = random.Below(10);
        // Two locks at once are for reading only; the NDK leaves the rest open.
        if (kind < 4 && (locks.empty() || (!locks.back().writes && locks.size() < 3))) {
            Lock_ lock{0, buffer->desc.height, locks.empty() && random.Chance(60)};
            const bool blob = buffer->desc.format == AHARDWAREBUFFER_FORMAT_BLOB;
            const bool rect = !blob && random.Chance(60);
            if (rect) {
                lock.top = random.Below(buffer->desc.height);
                lock.bottom = lock.top + 1 + random.Below(buffer->desc.height - lock.top);
                const std::uint32_t words[4] = {0, lock.top, buffer->desc.width, lock.bottom};
                std::memcpy(guest->At(kData), words, sizeof(words));
            }
            const bool yuv = buffer->planes.size() > 1;
            const std::uint32_t way = yuv ? 2 : random.Below(g_says_layout ? 3 : 1);
            const char* const names[] = {"AHardwareBuffer_lock", "AHardwareBuffer_lockAndGetInfo", "AHardwareBuffer_lockPlanes"};
            const std::uint32_t usage = !lock.writes ? 0x3 : random.Chance(50) ? 0x30 : 0x33;
            g_refuse = random.Chance(10) ? -5 : 0;
            log += std::string(" ") + names[way] + "(" + std::to_string(usage) + " rows " + std::to_string(lock.top) + "-" + std::to_string(lock.bottom) + ")";
            const int status = guest->Call(names[way], {handle, 0, usage, 0, 0xffffffffu, rect ? kData : 0, kData + 0x100, kData + 0x200, kData + 0x204});
            if (status != g_refuse) {
                return log + " gives " + std::to_string(status) + ", the platform " + std::to_string(g_refuse);
            }
            g_refuse = 0;
            if (status != 0) {
                continue;
            }
            for (std::size_t i = 0; i < at.size(); ++i) {
                const AHardwareBuffer::Plane& plane = buffer->planes[i];
                at[i] = guest->Word(kData + 0x100 + (way == 2 ? 4 + 12 * static_cast<std::uint32_t>(i) : 0));
                if (way == 2 && (guest->Word(kData + 0x100) != at.size() || guest->Word(kData + 0x108 + 12 * static_cast<std::uint32_t>(i)) != plane.pixel ||
                                 guest->Word(kData + 0x10c + 12 * static_cast<std::uint32_t>(i)) != plane.row)) {
                    return log + ": the layout of plane " + std::to_string(i) + " is wrong";
                }
            }
            if (way == 1 && (guest->Word(kData + 0x200) != buffer->planes[0].pixel || guest->Word(kData + 0x204) != buffer->planes[0].row)) {
                return log + ": the layout is wrong";
            }
            locks.push_back(lock);
        }
        if (!locks.empty() && kind < 8) {
            // A few pixels of the rows the last lock named.
            const Lock_ lock = locks.back();
            for (int n = 0; n < 12; ++n) {
                const std::uint32_t p = random.Below(static_cast<std::uint32_t>(at.size()));
                const AHardwareBuffer::Plane& plane = buffer->planes[p];
                const std::uint32_t first = p == 0 ? lock.top : lock.top / 2;
                const std::uint32_t last = p == 0 ? lock.bottom : (lock.bottom + 1) / 2;
                const std::uint32_t y = first + random.Below(last - first);
                const std::uint32_t x = random.Below(4) == 0 ? plane.width - 1 : random.Below(plane.width);
                const std::uint32_t offset = y * plane.row + x * plane.pixel + random.Below(plane.sample);
                std::uint8_t* const byte = guest->At(at[p] + offset);
                if (lock.writes && random.Chance(50)) {
                    *byte = static_cast<std::uint8_t>(random.Next());
                    model[plane.start + offset] = *byte;
                } else if (*byte != model[plane.start + offset]) {
                    return log + ": the guest reads " + std::to_string(*byte) + " at " + std::to_string(x) + "," + std::to_string(y) + " of plane " +
                           std::to_string(p) + ", not " + std::to_string(model[plane.start + offset]);
                }
            }
        } else if (!locks.empty()) {
            const int status = guest->Call("AHardwareBuffer_unlock", {handle, random.Chance(50) ? kData + 0x300 : 0});
            log += " unlock";
            locks.pop_back();
            if (status != 0 || (locks.empty() && buffer->bytes != model)) {
                const auto where = std::mismatch(model.begin(), model.end(), buffer->bytes.begin()).first - model.begin();
                return log + ": status " + std::to_string(status) + ", the buffer differs at " + std::to_string(where);
            }
        } else if (kind == 8) {
            // The camera or the GPU draws a new picture.
            for (int n = 0; n < 200; ++n) {
                const std::uint32_t i = random.Below(static_cast<std::uint32_t>(model.size()));
                model[i] = buffer->bytes[i] = static_cast<std::uint8_t>(random.Next());
            }
            log += " picture";
        } else if (random.Chance(50)) {
            guest->Call("AHardwareBuffer_acquire", {handle});
            ++refs;
        } else if (refs > 1) {
            guest->Call("AHardwareBuffer_release", {handle});
            --refs;
        }
        // A handle nobody gave out reaches no buffer.
        if (const int status = guest->Call("AHardwareBuffer_lock", {handle + 1 + random.Below(15), 0, 3, 0, 0xffffffffu, 0, kData + 0x100}); status != -22) {
            return log + ": an unknown handle gives " + std::to_string(status);
        }
        if (!g_broke.empty()) {
            return log + ": " + g_broke;
        }
    }
    for (; !locks.empty(); locks.pop_back()) {
        guest->Call("AHardwareBuffer_unlock", {handle, 0});
    }
    if (g_alive.count(buffer) == 0 || buffer->refs != refs || buffer->locks != 0) {
        return log + ": the platform's counts are off";
    }
    for (; refs > 0; --refs) {
        guest->Call("AHardwareBuffer_release", {handle});
    }
    // One too many, as an AImage's owner may do: it must reach nobody.
    guest->Call("AHardwareBuffer_release", {handle});
    return !g_broke.empty() ? log + ": " + g_broke : g_alive.count(buffer) != 0 ? log + ": the buffer was not given back" : "";
}

}  // namespace

int main() {
    guest = new Guest;
    prop::Check("a locked buffer is the platform's", 3000, LocksCopy);
    return prop::Finish();
}

#endif
