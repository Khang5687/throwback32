// Modified for Throwback32: GL_VERSION answers "OpenGL ES-CM 1.1" in an ES 1.x context; the first GL error of each function is logged and kept for the guest, and an incomplete draw framebuffer is described; vertex array objects (core and OES) are served, with the element-buffer binding kept per VAO; the rest of the ES 3.0 surface an engine resolves (buffer mapping through a guest shadow, indexed buffer bindings, queries, sync objects, transform feedback, instancing) is served; ES 3.0-3.2 indexed, indirect and base-vertex draws, integer attribute pointers, glReadnPixels, glReadBuffer and sync-object labels are served, the plain rest through guest_gles3.cpp; GL_MAJOR/MINOR, the GLSL version and GL_NUM_EXTENSIONS/glGetStringi agree with the ES 3.0 version string and the filtered extension list; entry points missing from libGLESv2.so come from eglGetProcAddress; unresolved GL names get a stub that raises GL_INVALID_OPERATION; the "gles2" debug switch makes the version answers ES 2.0. With a buffer bound to GL_PIXEL_UNPACK_BUFFER or GL_PIXEL_PACK_BUFFER, the pointer of a texture upload or glReadPixels is an offset into that buffer and goes to the driver unchanged (WebRender streams its glyph cache this way). GL_EXTENSIONS offers each driver extension gl.xml knows whose entry points all resolve (per ES 1 / ES 2+ context; "glext" switch "safe" for the old nine), the generated extension and ES 1.1 calls are registered, the version/extension-count overrides cover every glGet*, multi-value glGet counts follow the driver's format counts, map records go on glBufferData/glDeleteBuffers, more buffer targets map, glShaderSource takes up to 65536 strings, GL_COMPUTE_WORK_GROUP_SIZE writes three ints, and glGetVertexAttribPointerv uses the attribute's own buffer; glMultiDrawElementsEXT resolves each index pointer like glDrawElements, and glExtGetBufferPointervQCOM answers a mapped buffer's guest shadow.
// Also: GL_OES_mapbuffer (glMapBufferOES, glUnmapBufferOES, glGetBufferPointervOES) is served through the same guest shadow as glMapBufferRange.
// Also: PVRTC, ATC and S3TC textures the GPU has no format for are decoded to RGBA8 (texture_decode.h) and ETC1 goes up as ETC2 where the driver dropped it; a large texture rewritten every frame (camera, video) is sampled into the log three times; glShaderSource drops uniform initialisers and moves late #extension lines up in ES 1.00 shaders (shader_repair.h).
// Also: an Unreal Engine 3 game is offered only the kinds of compressed textures its data file holds (ue3_data.h).
// Also: the last 16 guest copies of mapped buffers that were given back are remembered for the crash report (DescribeReturnedGlBuffer).
#include <android/log.h>

#include "armbat/log.h"
#include <dlfcn.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

#include "armbat/a32_machine.h"
#include "armbat/guest_arena.h"
#include "armbat/hle.h"
#include "gles_ext.h"
#include "shader_repair.h"
#include "texture_decode.h"
#include "ue3_data.h"
#include "uniform_initialisers.h"

// GLES is forwarded to the host driver. The guest address space is the
// arena and the arena is ordinary host memory, so a guest pointer is already a
// pointer the driver can read and write. Everything else has to be marshalled:
//
//   * EGL objects are 64-bit host pointers and live in the shared handle table,
//     so only plain ints cross the boundary here;
//   * pointers the driver hands back (glGetString, glGetVertexAttribPointerv)
//     are host pointers and have to become guest addresses;
//   * the version string carries the driver's ES 3.x surface because loaders
//     such as glad parse it to decide which entry points to fetch; the ES 3.0
//     core this container serves is forwarded to the host driver, and anything
//     an engine resolves but never calls costs nothing;
//   * every way of asking says ES 3.0 -- the version string, GL_MAJOR/MINOR,
//     the GLSL version -- and both ways of listing extensions (GL_EXTENSIONS,
//     GL_NUM_EXTENSIONS with glGetStringi) give the same filtered list. An
//     engine that reads two of them and gets two answers picks a mix of paths
//     (Unity 2021 below).
//
// Every pointer that comes from the guest is range-checked against the arena
// with the size the driver is about to touch, so a bad guest pointer faults in
// the guest instead of taking the host process down.

namespace armbat {
namespace {

// A copy that was given back. `serial` is 0 while the rest is written, and a
// reader that finds it changed has read parts of two.
struct ReturnedBuffer {
    std::atomic<std::uint64_t> serial{0};
    std::atomic<std::uint32_t> address{0};
    std::atomic<std::uint32_t> length{0};
    std::atomic<std::uint32_t> buffer{0};
    std::atomic<std::int64_t> when_ms{0};
};
constexpr std::size_t kReturnedBuffers = 16;
ReturnedBuffer g_returned[kReturnedBuffers];
std::atomic<std::uint64_t> g_returned_count{0};

std::int64_t SteadyMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

}  // namespace

void NoteReturnedGlBuffer(std::uint32_t address, std::uint32_t length, std::uint32_t buffer) {
    const std::uint64_t serial = g_returned_count.fetch_add(1, std::memory_order_relaxed) + 1;
    ReturnedBuffer& slot = g_returned[serial % kReturnedBuffers];
    slot.serial.store(0, std::memory_order_relaxed);
    slot.address.store(address, std::memory_order_release);
    slot.length.store(length, std::memory_order_release);
    slot.buffer.store(buffer, std::memory_order_release);
    slot.when_ms.store(SteadyMs(), std::memory_order_release);
    slot.serial.store(serial, std::memory_order_release);
}

bool DescribeReturnedGlBuffer(std::uint32_t address, char* text, std::size_t size) {
    constexpr std::uint64_t kPage = 0x1000;  // the mapping was whole pages
    std::uint64_t newest = 0;
    for (const ReturnedBuffer& slot : g_returned) {
        const std::uint64_t serial = slot.serial.load(std::memory_order_acquire);
        const std::uint32_t start = slot.address.load(std::memory_order_acquire);
        const std::uint32_t length = slot.length.load(std::memory_order_acquire);
        const std::uint32_t buffer = slot.buffer.load(std::memory_order_acquire);
        const std::int64_t when = slot.when_ms.load(std::memory_order_acquire);
        // The same address goes out again and again: the last one to have it counts.
        if (serial <= newest || slot.serial.load(std::memory_order_relaxed) != serial || address < start ||
            address - start >= ((length + kPage - 1) & ~(kPage - 1))) {
            continue;
        }
        newest = serial;
        std::snprintf(text, size, "the copy of GL buffer %u (0x%08x+0x%x), unmapped %lld ms ago", buffer, start,
                      length, static_cast<long long>(SteadyMs() - when));
    }
    return newest != 0;
}

namespace {

constexpr bool kTraceGles = false;

// ES 3.1 and 3.2 entry points are not exported by every libGLESv2.so; the
// driver hands them out through eglGetProcAddress, which every ES 3.x core
// name is legal for (EGL 1.5 / EGL_KHR_get_all_proc_addresses).
void* GlSymbol(const char* name) {
    static void* library = dlopen("libGLESv2.so", RTLD_NOW | RTLD_LOCAL);
    void* symbol = library != nullptr ? ::dlsym(library, name) : nullptr;
    if (symbol != nullptr) {
        return symbol;
    }
    using GetProcAddress = void* (*)(const char*);
    static const auto get_proc_address = [] {
        void* egl = dlopen("libEGL.so", RTLD_NOW | RTLD_LOCAL);
        return egl != nullptr ? reinterpret_cast<GetProcAddress>(::dlsym(egl, "eglGetProcAddress"))
                              : nullptr;
    }();
    return get_proc_address != nullptr ? get_proc_address(name) : nullptr;
}

template <typename Function>
Function Gl(const char* name) {
    return reinterpret_cast<Function>(GlSymbol(name));
}

// GLES 1.x entry points live in a different host library than the ES2 ones, and
// the fixed-function calls below exist only there. The guest asks EGL for a 1.0
// context, so the driver state those calls touch is the state its draw uses.
void* Gl1Symbol(const char* name) {
    static void* library = dlopen("libGLESv1_CM.so", RTLD_NOW | RTLD_LOCAL);
    return library != nullptr ? ::dlsym(library, name) : nullptr;
}

template <typename Function>
Function Gl1(const char* name) {
    return reinterpret_cast<Function>(Gl1Symbol(name));
}

// The client API version of the context current on this thread: 1 for the
// fixed-function contexts old engines ask for, 2 or 3 otherwise, 0 when no
// context is current or EGL cannot say.
int CurrentClientVersion() {
    using GetCurrent = void* (*)();
    using QueryContext = unsigned int (*)(void*, void*, int, int*);
    static void* library = dlopen("libEGL.so", RTLD_NOW | RTLD_LOCAL);
    if (library == nullptr) {
        return 0;
    }
    static const auto get_display =
        reinterpret_cast<GetCurrent>(::dlsym(library, "eglGetCurrentDisplay"));
    static const auto get_context =
        reinterpret_cast<GetCurrent>(::dlsym(library, "eglGetCurrentContext"));
    static const auto query =
        reinterpret_cast<QueryContext>(::dlsym(library, "eglQueryContext"));
    if (get_display == nullptr || get_context == nullptr || query == nullptr) {
        return 0;
    }
    void* context = get_context();
    if (context == nullptr) {
        return 0;
    }
    int version = 0;
    constexpr int kContextClientVersion = 0x3098;
    return query(get_display(), context, kContextClientVersion, &version) != 0 ? version : 0;
}

// A GL error the probe below took from the driver on behalf of the guest. The
// guest's next glGetError on this thread answers it, so the probe does not hide
// an error from code that checks for one.
thread_local unsigned int pending_error = 0;

float FloatArg(HleCall& call, std::size_t index) {
    const std::uint32_t bits = call.Arg(index);
    float value = 0.0f;
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}

// A guest range the driver is about to read or write. `valid` is false when the
// guest passed a non-null address whose range is not mapped: that is a guest
// bug, and calling the driver with it would be a host crash, so the call is
// skipped. A null address is a legitimate GL null argument.
struct Buffer {
    void* bytes = nullptr;
    bool valid = true;
};

Buffer GuestBuffer(HleCall& call, std::uint32_t address, std::size_t length) {
    if (address == 0) {
        return Buffer{nullptr, true};
    }
    std::byte* bytes = call.Mapped(address, length);
    return Buffer{bytes, bytes != nullptr};
}

void RejectBuffer(const char* name, std::uint32_t address, std::size_t length) {
    static std::atomic<int> reported{0};
    if (reported.fetch_add(1) < 32) {
        ARMBAT_LOG_WARN("Armbat",
                            "gles: %s got unmapped guest range 0x%08x+%zu", name, address,
                            length);
    }
}

// An engine that reflects a program it could not build passes handle 0 to the
// query calls. The driver answers an invalid handle with an error and leaves the
// out-parameters alone; an engine that then trusts an uninitialized count
// enumerates for millions of iterations, which is indistinguishable from a hang.
// Answering "nothing" keeps the failure cheap, and the call site is worth naming
// once because it means a shader did not come back from the driver.
bool MissingObject(HleCall& call, std::uint32_t handle, const char* function) {
    if (handle != 0) {
        return false;
    }
    static std::mutex seen_mutex;
    static std::set<std::string> seen;
    const std::lock_guard lock(seen_mutex);
    if (seen.insert(function).second) {
        ARMBAT_LOG_WARN("Armbat",
                            "gles: %s called on handle 0 (lr=0x%08x)", function,
                            call.Machine().Reg(14));
    }
    return true;
}

bool CheckBuffer(const char* name, std::uint32_t address, const Buffer& buffer,
                 std::size_t length) {
    if (buffer.valid) {
        return true;
    }
    RejectBuffer(name, address, length);
    return false;
}

// Arrays of names are required when the count is non-zero: the driver writes
// count entries, so a null pointer there is a guest bug rather than GL null.
bool RequireArray(const char* name, std::uint32_t address, const Buffer& buffer,
                  std::size_t length, int count) {
    if (count > 0 && buffer.bytes == nullptr) {
        RejectBuffer(name, address, length);
        return false;
    }
    return CheckBuffer(name, address, buffer, length);
}

std::uint32_t GuestAddress(GuestArena& arena, const void* pointer) {
    const auto base = reinterpret_cast<std::uintptr_t>(arena.Base());
    const auto value = reinterpret_cast<std::uintptr_t>(pointer);
    if (value < base || value - base >= arena.Size()) {
        return 0;
    }
    return static_cast<std::uint32_t>(value - base);
}

// GLES 2.0 attribute list pointers are byte offsets into the bound buffer when
// one is bound and guest addresses otherwise.
void* OffsetOrPointer(HleCall& call, std::uint32_t address, std::uint32_t buffer,
                      std::size_t length, const char* name, bool* ok) {
    *ok = true;
    if (buffer != 0) {
        return reinterpret_cast<void*>(static_cast<std::uintptr_t>(address));
    }
    const Buffer range = GuestBuffer(call, address, length);
    *ok = CheckBuffer(name, address, range, length);
    return range.bytes;
}

// A fixed-function array argument (a matrix, a fog or material colour). Unlike a
// vertex array this is always guest memory and never a buffer offset, and the
// driver dereferences it immediately, so a null or unmapped range is refused
// instead of handed to the host.
template <typename Element, std::size_t Count>
const Element* ArrayArg(HleCall& call, std::uint32_t address, const char* name) {
    const std::size_t length = Count * sizeof(Element);
    const Buffer range = GuestBuffer(call, address, length);
    if (range.bytes == nullptr) {
        RejectBuffer(name, address, length);
        return nullptr;
    }
    return static_cast<const Element*>(range.bytes);
}

// Size of one pixel of a client texture / readback buffer, or 0 for a format
// the helper does not know (then the range check falls back to one byte).
std::size_t PixelSize(unsigned format, unsigned type) {
    const bool packed = type == 0x8363 ||  // GL_UNSIGNED_SHORT_5_6_5
                        type == 0x8033 ||  // GL_UNSIGNED_SHORT_4_4_4_4
                        type == 0x8034;    // GL_UNSIGNED_SHORT_5_5_5_1
    if (packed) {
        return 2;
    }
    std::size_t components = 0;
    switch (format) {
        case 0x1908:  // GL_RGBA
            components = 4;
            break;
        case 0x1907:  // GL_RGB
            components = 3;
            break;
        case 0x190a:  // GL_LUMINANCE_ALPHA
            components = 2;
            break;
        case 0x1909:  // GL_LUMINANCE
        case 0x1906:  // GL_ALPHA
            components = 1;
            break;
        default:
            return 0;
    }
    std::size_t element = 0;
    switch (type) {
        case 0x1401:  // GL_UNSIGNED_BYTE
            element = 1;
            break;
        case 0x1406:  // GL_FLOAT
            element = 4;
            break;
        case 0x8d61:  // GL_HALF_FLOAT_OES
            element = 2;
            break;
        default:
            return 0;
    }
    return components * element;
}

std::size_t ImageSize(unsigned width, unsigned height, unsigned format, unsigned type,
                      int alignment) {
    const std::size_t pixel = PixelSize(format, type);
    if (pixel == 0 || width == 0 || height == 0) {
        return 0;
    }
    const int align = alignment > 0 ? alignment : 1;
    const std::size_t row = (static_cast<std::size_t>(width) * pixel + align - 1) /
                            static_cast<std::size_t>(align) * static_cast<std::size_t>(align);
    // GL stops at the last pixel: the last row has no padding.
    return row * (height - 1) + static_cast<std::size_t>(width) * pixel;
}

std::size_t AddedTextureFormatCount();

// How many ints glGetIntegerv writes for this pname. Multi-value state is the
// exception; most queries write one value. The format lists are as long as the
// driver's count of them (Throwback32: a fixed 16 cut off a longer compressed
// list and missed the binary format lists).
std::size_t ValueCount(unsigned pname) {
    const auto driver_count = [](unsigned int count_pname) -> std::size_t {
        static const auto get = Gl<void (*)(unsigned int, int*)>("glGetIntegerv");
        int count = 0;
        if (get != nullptr) {
            get(count_pname, &count);
        }
        return count > 0 ? static_cast<std::size_t>(count) : 0;
    };
    switch (pname) {
        case 0x0ba6:  // GL_MODELVIEW_MATRIX (ES 1)
        case 0x0ba7:  // GL_PROJECTION_MATRIX
        case 0x0ba8:  // GL_TEXTURE_MATRIX
        case 0x898d:  // GL_MODELVIEW_MATRIX_FLOAT_AS_INT_BITS_OES
        case 0x898e:  // GL_PROJECTION_MATRIX_FLOAT_AS_INT_BITS_OES
        case 0x898f:  // GL_TEXTURE_MATRIX_FLOAT_AS_INT_BITS_OES
            return 16;
        case 0x92be:  // GL_PRIMITIVE_BOUNDING_BOX
            return 8;
        case 0x0ba2:  // GL_VIEWPORT
        case 0x0c10:  // GL_SCISSOR_BOX
        case 0x0c23:  // GL_COLOR_WRITEMASK
        case 0x0c22:  // GL_COLOR_CLEAR_VALUE
        case 0x8005:  // GL_BLEND_COLOR
        case 0x0b00:  // GL_CURRENT_COLOR (ES 1)
        case 0x0b03:  // GL_CURRENT_TEXTURE_COORDS
        case 0x0b53:  // GL_LIGHT_MODEL_AMBIENT
        case 0x0b66:  // GL_FOG_COLOR
            return 4;
        case 0x0b02:  // GL_CURRENT_NORMAL (ES 1)
        case 0x8129:  // GL_POINT_DISTANCE_ATTENUATION
            return 3;
        case 0x0b70:  // GL_DEPTH_RANGE
        case 0x0d3a:  // GL_MAX_VIEWPORT_DIMS
        case 0x846d:  // GL_ALIASED_POINT_SIZE_RANGE
        case 0x846e:  // GL_ALIASED_LINE_WIDTH_RANGE
        case 0x0b12:  // GL_SMOOTH_POINT_SIZE_RANGE (ES 1)
        case 0x0b22:  // GL_SMOOTH_LINE_WIDTH_RANGE
            return 2;
        case 0x86a3:  // GL_COMPRESSED_TEXTURE_FORMATS
            // GL_NUM_COMPRESSED_TEXTURE_FORMATS, and room for AppendTextureFormats.
            return std::max<std::size_t>(driver_count(0x86a2) + AddedTextureFormatCount(), 1);
        case 0x8df8:  // GL_SHADER_BINARY_FORMATS
            // GL_NUM_SHADER_BINARY_FORMATS
            return std::max<std::size_t>(driver_count(0x8df9), 1);
        case 0x87ff:  // GL_PROGRAM_BINARY_FORMATS
            // GL_NUM_PROGRAM_BINARY_FORMATS
            return std::max<std::size_t>(driver_count(0x87fe), 1);
        default:
            return 1;
    }
}

std::size_t IndexSize(unsigned type) {
    switch (type) {
        case 0x1401:  // GL_UNSIGNED_BYTE
            return 1;
        case 0x1403:  // GL_UNSIGNED_SHORT
            return 2;
        case 0x1405:  // GL_UNSIGNED_INT
            return 4;
        default:
            return 0;
    }
}

// Per-container GL state. The bindings drive the offset/pointer decision for the
// vertex and index calls, the string cache exists because the driver's strings
// live on the host and the guest needs a stable copy in its own address space.
// Keeping both here means a second container in the same process never sees the
// previous container's cells or bindings.
struct StringCell {
    std::uint32_t address = 0;
    std::string text;
};

struct GlesState {
    std::mutex mutex;
    std::unordered_map<unsigned int, StringCell> strings;
    std::unordered_map<unsigned long long, StringCell> indexed_strings;
    std::uint32_t array_buffer = 0;
    std::uint32_t element_buffer = 0;
    // GL_ELEMENT_ARRAY_BUFFER is vertex array state: binding a VAO brings back
    // the element buffer it holds, which decides whether glDrawElements reads
    // an offset or a guest pointer.
    std::uint32_t vertex_array = 0;
    std::unordered_map<std::uint32_t, std::uint32_t> vao_element_buffers;
    int unpack_alignment = 4;
    int pack_alignment = 4;
    // Throwback32: buffers the guest has mapped, by buffer name. The driver's
    // pointer is host memory outside the arena, so the guest is handed a
    // shadow in its mmap window and the bytes cross at map, flush and unmap.
    // A buffer deleted or respecified while mapped keeps its shadow until the
    // process ends (the guest may still hold the pointer), but its record goes:
    // the driver unmapped it, and a later unmap must not write through the old
    // host pointer.
    struct Mapping {
        std::uint8_t* host = nullptr;
        std::uint32_t guest = 0;
        std::uint32_t length = 0;
        unsigned int access = 0;
        unsigned int buffer = 0;
    };
    std::unordered_map<unsigned int, Mapping> mappings;
    // Start values RepairShaderSource took out of a shader, by shader name. A
    // link uses what was compiled, not a source replaced since. Only shaders
    // that had one are here.
    struct ShaderInitialisers {
        std::vector<UniformInitialiser> source;
        std::vector<UniformInitialiser> compiled;
    };
    std::unordered_map<unsigned int, ShaderInitialisers> shader_initialisers;
};

// glMapBufferRange access bits.
constexpr unsigned int kMapRead = 0x0001;
constexpr unsigned int kMapWrite = 0x0002;
constexpr unsigned int kMapInvalidateRange = 0x0004;
constexpr unsigned int kMapInvalidateBuffer = 0x0008;
constexpr unsigned int kMapFlushExplicit = 0x0010;
constexpr unsigned int kMapUnsynchronized = 0x0020;

// The buffer bound to a buffer target, which is the one a map or unmap on
// that target acts on. 0 for a target this table does not know.
unsigned int BoundBuffer(unsigned int target) {
    unsigned int query = 0;
    switch (target) {
        case 0x8892: query = 0x8894; break;  // GL_ARRAY_BUFFER
        case 0x8893: query = 0x8895; break;  // GL_ELEMENT_ARRAY_BUFFER
        case 0x88EB: query = 0x88ED; break;  // GL_PIXEL_PACK_BUFFER
        case 0x88EC: query = 0x88EF; break;  // GL_PIXEL_UNPACK_BUFFER
        case 0x8F36: query = 0x8F36; break;  // GL_COPY_READ_BUFFER
        case 0x8F37: query = 0x8F37; break;  // GL_COPY_WRITE_BUFFER
        case 0x8C8E: query = 0x8C8F; break;  // GL_TRANSFORM_FEEDBACK_BUFFER
        case 0x8A11: query = 0x8A28; break;  // GL_UNIFORM_BUFFER
        case 0x8F3F: query = 0x8F43; break;  // GL_DRAW_INDIRECT_BUFFER
        case 0x90EE: query = 0x90EF; break;  // GL_DISPATCH_INDIRECT_BUFFER
        case 0x90D2: query = 0x90D3; break;  // GL_SHADER_STORAGE_BUFFER
        case 0x92C0: query = 0x92C1; break;  // GL_ATOMIC_COUNTER_BUFFER
        case 0x8C2A: query = 0x8C2A; break;  // GL_TEXTURE_BUFFER
        default: return 0;
    }
    static const auto get = Gl<void (*)(unsigned int, int*)>("glGetIntegerv");
    int bound = 0;
    if (get != nullptr) {
        get(query, &bound);
    }
    return static_cast<unsigned int>(bound);
}

using UnmapFunction = unsigned char (*)(unsigned int);

// Hands the guest a shadow of a host buffer mapping (`size` bytes at `host`)
// and records it for flush and unmap. With `keep` the shadow starts as a copy,
// so the bytes the guest does not write go back unchanged. 0, with the host
// mapping undone, when the guest has no memory for it.
std::uint32_t ShadowMapping(HleCall& call, GlesState& state, unsigned int target,
                            std::uint8_t* host, std::uint32_t size, unsigned int access, bool keep,
                            UnmapFunction unmap, const char* name) {
    const std::uint32_t guest = AllocateGuestAnonymous(size);
    std::byte* shadow = guest != 0 ? call.Mapped(guest, size) : nullptr;
    if (shadow == nullptr) {
        unmap(target);
        ReleaseGuestAnonymous(guest, size);
        static std::atomic<int> reported{0};
        if (reported.fetch_add(1) < 8) {
            ARMBAT_LOG_WARN("Armbat", "gles: %s of %u bytes: no guest memory", name, size);
        }
        return 0;
    }
    if (keep) {
        std::memcpy(shadow, host, size);
    }
    const unsigned int buffer = BoundBuffer(target);
    const std::lock_guard lock(state.mutex);
    state.mappings[buffer] = GlesState::Mapping{host, guest, size, access, buffer};
    return guest;
}

// With a buffer bound to GL_PIXEL_UNPACK_BUFFER (uploads) or GL_PIXEL_PACK_BUFFER
// (glReadPixels), the pointer argument is a byte offset into that buffer, not a
// guest address, and the driver takes it as is. WebRender streams its glyph
// cache through an unpack buffer: read as guest addresses, its small offsets
// were unmapped, every upload was dropped, and pages drew without text.
constexpr unsigned int kPixelPackBuffer = 0x88EB;
constexpr unsigned int kPixelUnpackBuffer = 0x88EC;

// Only an ES 3 context has pixel buffers. Asking for the binding in another is
// an error the guest would then read from glGetError.
unsigned int BoundPixelBuffer(unsigned int target) {
    static const auto get = Gl<const unsigned char* (*)(unsigned int)>("glGetString");
    const unsigned char* version = get != nullptr ? get(0x1f02) : nullptr;
    const bool es3 = version != nullptr &&
                     std::strncmp(reinterpret_cast<const char*>(version), "OpenGL ES 3", 11) == 0;
    return es3 ? BoundBuffer(target) : 0;
}

Buffer PixelBuffer(HleCall& call, unsigned int target, std::uint32_t address,
                   std::size_t length) {
    if (BoundPixelBuffer(target) != 0) {
        return Buffer{reinterpret_cast<void*>(static_cast<std::uintptr_t>(address)), true};
    }
    return GuestBuffer(call, address, length);
}

// Sync objects are host pointers; the guest holds a small number instead.
// Unlike the shared handle table this one forgets a fence when it is deleted:
// an engine fences every frame.
struct SyncTable {
    std::mutex mutex;
    std::unordered_map<std::uint32_t, void*> objects;
    std::uint32_t next = 1;
};

SyncTable& Syncs() {
    static SyncTable* table = new SyncTable();
    return *table;
}

void* FindSync(std::uint32_t handle, bool take) {
    SyncTable& table = Syncs();
    const std::lock_guard lock(table.mutex);
    const auto found = table.objects.find(handle);
    if (found == table.objects.end()) {
        return nullptr;
    }
    void* sync = found->second;
    if (take) {
        table.objects.erase(found);
    }
    return sync;
}

// Copies `text` into a guest cell and returns its address. The cell is reused as
// long as the text does not change: the guest keeps the pointer, so it has to
// stay valid and identical between calls.
std::uint32_t StringCellAddress(HleRegistry& registry, StringCell& cell,
                                const std::string& text) {
    if (cell.address == 0 || cell.text != text) {
        if (cell.address != 0) {
            registry.ReleaseData(cell.address);
        }
        cell.text = text;
        cell.address = registry.AllocateData(static_cast<std::uint32_t>(text.size() + 1));
        if (cell.address == 0) {
            return 0;
        }
        std::memcpy(registry.Arena().Ptr(cell.address), text.c_str(), text.size() + 1);
    }
    return cell.address;
}

// ---- compressed textures the GPU has no format for ---------------------------
//
// Old games carry PVRTC, ATC or S3TC textures for the GPU they shipped for. A
// driver without the format refuses the upload with GL_INVALID_ENUM and the
// game draws black or white. The upload is decoded to RGBA8 instead
// (texture_decode.h); the texture is then an RGBA8 one for every later call.

void SetPendingError(unsigned int error) {
    if (pending_error == 0) {
        pending_error = error;
    }
}

bool DriverIsEs3() {
    // Only asked with an ES 2+ context current; without one nothing is kept.
    static std::atomic<int> known{-1};
    int es3 = known.load(std::memory_order_relaxed);
    if (es3 < 0) {
        static const auto get = Gl<const unsigned char* (*)(unsigned int)>("glGetString");
        const unsigned char* text = get != nullptr ? get(0x1f02) : nullptr;
        if (text == nullptr) {
            return false;
        }
        es3 = std::strncmp(reinterpret_cast<const char*>(text), "OpenGL ES 3", 11) == 0 ? 1 : 0;
        known.store(es3, std::memory_order_relaxed);
    }
    return es3 != 0;
}

// The compressed families (TextureFamily bits) the current context's driver
// takes itself. Everything while no context is current, so nothing is decoded
// on a guess.
unsigned int DriverTextureFamilies() {
    static std::atomic<int> known[2] = {-1, -1};
    const int slot = CurrentClientVersion() == 1 ? 1 : 0;
    const int cached = known[slot].load(std::memory_order_acquire);
    if (cached >= 0) {
        return static_cast<unsigned int>(cached);
    }
    static const auto get = Gl<const unsigned char* (*)(unsigned int)>("glGetString");
    const unsigned char* text = get != nullptr ? get(0x1f03) : nullptr;
    if (text == nullptr) {
        return ~0u;
    }
    const std::string list = " " + std::string(reinterpret_cast<const char*>(text)) + " ";
    const auto has = [&list](const char* name) {
        return list.find(" " + std::string(name) + " ") != std::string::npos;
    };
    unsigned int families = 0;
    if (has("GL_IMG_texture_compression_pvrtc")) families |= kTexturePvrtc;
    if (has("GL_EXT_pvrtc_sRGB")) families |= kTexturePvrtcSrgb;
    if (has("GL_AMD_compressed_ATC_texture") || has("GL_ATI_texture_compression_atitc")) {
        families |= kTextureAtc;
    }
    if (has("GL_EXT_texture_compression_s3tc") || has("GL_NV_texture_compression_s3tc")) {
        families |= kTextureDxt1 | kTextureS3tc;
    }
    if (has("GL_EXT_texture_compression_dxt1")) families |= kTextureDxt1;
    if (has("GL_EXT_texture_compression_s3tc_srgb") || has("GL_NV_sRGB_formats")) {
        families |= kTextureS3tcSrgb;
    }
    if (has("GL_OES_compressed_ETC1_RGB8_texture")) families |= kTextureEtc1;
    if (known[slot].exchange(static_cast<int>(families), std::memory_order_acq_rel) < 0) {
        ARMBAT_LOG_INFO("Armbat", "gles: ES %d driver takes PVRTC %d, ATC %d, S3TC %d, ETC1 %d",
                        slot == 1 ? 1 : 2, (families & kTexturePvrtc) != 0,
                        (families & kTextureAtc) != 0, (families & kTextureS3tc) != 0,
                        (families & kTextureEtc1) != 0);
    }
    return families;
}

std::string& GameDataFolder() {
    static std::string& folder = *new std::string;
    return folder;
}

// The families an Unreal Engine 3 game's data files hold (ue3_data.h), 0 for
// any other game. Read once, at the first question about extensions.
unsigned int GameDataFamilies() {
    static const unsigned int families = [] {
        const unsigned int found = Ue3DataFolderFamilies(GameDataFolder());
        if (found != 0) {
            ARMBAT_LOG_INFO("Armbat", "gles: Unreal Engine 3 data with PVRTC %d, ATC %d, S3TC %d, ETC1 %d textures: "
                            "no other kind is offered",
                            (found & kTexturePvrtc) != 0, (found & kTextureAtc) != 0,
                            (found & kTextureS3tc) != 0, (found & kTextureEtc1) != 0);
        }
        return found;
    }();
    return families;
}

// The families the guest is told about on top of the driver's. ETC1 whenever it
// can go up as ETC2, which costs nothing. The decoded ones when an Unreal
// Engine 3 game's data holds nothing the GPU has, or on request (the "gltex"
// log switch: "all", or any of "pvrtc", "atc", "s3tc"): a game that picks its
// assets by extension would otherwise leave ETC1 or ASTC, which the
// GPU has, for textures that take 4 to 16 times the memory once decoded.
unsigned int AddedTextureFamilies() {
    if (CurrentClientVersion() == 1) {
        return 0;
    }
    static const unsigned int asked = [] {
        const std::string value = LogSwitch("debug.armbat.gltex");
        const bool all = value.find("all") != std::string::npos;
        unsigned int families = 0;
        if (all || value.find("pvrtc") != std::string::npos) families |= kTexturePvrtc;
        if (all || value.find("atc") != std::string::npos) families |= kTextureAtc;
        if (all || value.find("s3tc") != std::string::npos) families |= kTextureDxt1 | kTextureS3tc;
        if (families != 0) {
            ARMBAT_LOG_INFO("Armbat", "gles: offering decoded texture formats: %s (debug switch)",
                            value.c_str());
        }
        return families;
    }();
    const unsigned int driver = DriverTextureFamilies();
    unsigned int added = asked | (DriverIsEs3() ? kTextureEtc1 : 0u);
    // DXT1 alone does not serve a file of S3TC textures.
    if ((GameDataFamilies() & (driver | added) & ~kTextureDxt1) == 0) {
        added |= GameDataFamilies();
    }
    return added & ~driver;
}

// What glGet* adds to the driver's GL_COMPRESSED_TEXTURE_FORMATS.
const std::vector<unsigned int>& AddedTextureFormats() {
    static std::mutex mutex;
    static std::unordered_map<unsigned int, std::vector<unsigned int>> lists;
    const unsigned int families = AddedTextureFamilies();
    const std::lock_guard lock(mutex);
    const auto [found, inserted] = lists.try_emplace(families);
    if (inserted) {
        for (const CompressedFormat& format : kCompressedFormats) {
            if ((families & format.family) != 0) {
                found->second.push_back(format.gl);
            }
        }
        if ((families & kTextureEtc1) != 0) {
            found->second.push_back(0x8d64);  // GL_ETC1_RGB8_OES
        }
    }
    return found->second;
}

std::size_t AddedTextureFormatCount() {
    return AddedTextureFormats().size();
}

// The driver's own length of that list; 0 when it cannot say.
std::size_t DriverTextureFormatCount() {
    static const auto get = Gl<void (*)(unsigned int, int*)>("glGetIntegerv");
    int count = 0;
    if (get != nullptr) {
        get(0x86a2, &count);  // GL_NUM_COMPRESSED_TEXTURE_FORMATS
    }
    return count > 0 ? static_cast<std::size_t>(count) : 0;
}

// After a glGet* of `pname` wrote the driver's values to `out`.
template <typename Value>
void AppendTextureFormats(unsigned int pname, Value* out) {
    if (pname != 0x86a3) {  // GL_COMPRESSED_TEXTURE_FORMATS
        return;
    }
    const std::vector<unsigned int>& added = AddedTextureFormats();
    if (added.empty()) {
        return;
    }
    out += DriverTextureFormatCount();
    for (const unsigned int format : added) {
        *out++ = static_cast<Value>(format);
    }
}

// The format to decode here because the driver lacks it, or null.
const CompressedFormat* DecodedFormat(unsigned int internal_format) {
    const CompressedFormat* format = FindCompressedFormat(internal_format);
    return format != nullptr && (DriverTextureFamilies() & format->family) == 0 ? format : nullptr;
}

// GL_ETC1_RGB8_OES where the driver dropped it: ETC2 decodes every ETC1 block to
// the same texels, and ES 3.0 has ETC2 in its core.
unsigned int Etc1OrEtc2(unsigned int internal_format) {
    const bool substitute = internal_format == 0x8d64 && CurrentClientVersion() != 1 &&
                            (DriverTextureFamilies() & kTextureEtc1) == 0 && DriverIsEs3();
    return substitute ? 0x9274 : internal_format;  // GL_COMPRESSED_RGB8_ETC2
}

// The sized format a decoded texture is stored in.
unsigned int DecodedStorage(const CompressedFormat& format) {
    return format.srgb ? 0x8c43 : 0x8058;  // GL_SRGB8_ALPHA8 : GL_RGBA8
}

struct CompressedUpload {
    const char* function;
    unsigned int target;
    int level;
    int x = 0;
    int y = 0;
    int z = 0;
    int width;
    int height;
    int depth = 1;
    int border = 0;
    int size;
    std::uint32_t data;
    bool sub;     // glCompressedTexSubImage*
    bool volume;  // the 3D forms
};

// Unpack state applies to the RGBA8 upload and not to the compressed one it
// stands for, so it goes to its defaults for the call and back afterwards.
class DefaultUnpackState {
public:
    explicit DefaultUnpackState(unsigned int buffer) : buffer_(buffer) {
        static const auto get = Gl<void (*)(unsigned int, int*)>("glGetIntegerv");
        const std::size_t count = CurrentClientVersion() != 1 && DriverIsEs3() ? kCount : 1;
        for (std::size_t i = 0; i < count; ++i) {
            values_[i] = kDefaults[i].value;
            get(kDefaults[i].pname, &values_[i]);
            if (values_[i] != kDefaults[i].value) {
                Store(kDefaults[i].pname, kDefaults[i].value);
            }
        }
        if (buffer_ != 0) {
            Bind(0);
        }
    }
    ~DefaultUnpackState() {
        for (std::size_t i = 0; i < kCount; ++i) {
            if (values_[i] != kDefaults[i].value) {
                Store(kDefaults[i].pname, values_[i]);
            }
        }
        if (buffer_ != 0) {
            Bind(buffer_);
        }
    }
    DefaultUnpackState(const DefaultUnpackState&) = delete;
    DefaultUnpackState& operator=(const DefaultUnpackState&) = delete;

private:
    struct Parameter {
        unsigned int pname;
        int value;
    };
    static constexpr std::size_t kCount = 6;
    static constexpr Parameter kDefaults[kCount] = {
        {0x0cf5, 4},  // GL_UNPACK_ALIGNMENT; the rest is ES 3.0
        {0x0cf2, 0},  // GL_UNPACK_ROW_LENGTH
        {0x0cf3, 0},  // GL_UNPACK_SKIP_ROWS
        {0x0cf4, 0},  // GL_UNPACK_SKIP_PIXELS
        {0x806d, 0},  // GL_UNPACK_SKIP_IMAGES
        {0x806e, 0},  // GL_UNPACK_IMAGE_HEIGHT
    };
    static void Store(unsigned int pname, int value) {
        static const auto store = Gl<void (*)(unsigned int, int)>("glPixelStorei");
        store(pname, value);
    }
    static void Bind(unsigned int buffer) {
        static const auto bind = Gl<void (*)(unsigned int, unsigned int)>("glBindBuffer");
        bind(kPixelUnpackBuffer, buffer);
    }
    int values_[kCount] = {4, 0, 0, 0, 0, 0};
    unsigned int buffer_;
};

// Reads the compressed image (guest memory, or the bound unpack buffer) and
// uploads it as RGBA8. Raises what the driver would for a bad size.
void UploadDecoded(HleCall& call, const CompressedFormat& format, const CompressedUpload& u) {
    constexpr unsigned int kRgba = 0x1908;
    constexpr unsigned int kUnsignedByte = 0x1401;
    if (u.width < 0 || u.height < 0 || u.depth < 0 || u.border != 0 || u.size < 0) {
        SetPendingError(0x0501);  // GL_INVALID_VALUE
        return;
    }
    const std::size_t texels =
        static_cast<std::size_t>(u.width) * static_cast<std::size_t>(u.height);
    const std::size_t slice = CompressedImageSize(format.codec, static_cast<std::uint32_t>(u.width),
                                                  static_cast<std::uint32_t>(u.height));
    const std::size_t slices = static_cast<std::size_t>(u.depth);
    // Sides a GPU can have, so the product below stays far from overflow.
    const bool sane = u.width <= 16384 && u.height <= 16384 && u.depth <= 2048;
    if (!sane || slice * slices != static_cast<std::size_t>(u.size) ||
        (slice == 0 && texels * slices != 0)) {
        SetPendingError(0x0501);
        ARMBAT_LOG_WARN("Armbat", "gles: %s of %s %dx%dx%d with %d bytes refused", u.function,
                        format.name, u.width, u.height, u.depth, u.size);
        return;
    }
    const std::size_t size = static_cast<std::size_t>(u.size);
    const unsigned int buffer = BoundPixelBuffer(kPixelUnpackBuffer);
    static const auto map = Gl<void* (*)(unsigned int, std::ptrdiff_t, std::ptrdiff_t, unsigned int)>(
        "glMapBufferRange");
    static const auto unmap = Gl<UnmapFunction>("glUnmapBuffer");
    const std::uint8_t* data = nullptr;
    if (buffer != 0 && size != 0) {
        data = map != nullptr && unmap != nullptr
                   ? static_cast<const std::uint8_t*>(
                         map(kPixelUnpackBuffer, static_cast<std::ptrdiff_t>(u.data),
                             static_cast<std::ptrdiff_t>(size), kMapRead))
                   : nullptr;
        if (data == nullptr) {
            return;  // the driver has raised the error
        }
    } else if (size != 0) {
        const Buffer range = GuestBuffer(call, u.data, size);
        if (!CheckBuffer(u.function, u.data, range, size)) {
            return;
        }
        data = static_cast<const std::uint8_t*>(range.bytes);
    }
    const auto start = std::chrono::steady_clock::now();
    std::unique_ptr<std::uint8_t[]> rgba;
    if (data != nullptr) {
        rgba.reset(new std::uint8_t[texels * slices * 4]);
        for (std::size_t z = 0; z < slices; ++z) {
            DecodeCompressedImage(format, data + z * slice, static_cast<std::uint32_t>(u.width),
                                  static_cast<std::uint32_t>(u.height),
                                  rgba.get() + z * texels * 4);
        }
    }
    const auto took = std::chrono::steady_clock::now() - start;
    if (buffer != 0 && size != 0) {
        unmap(kPixelUnpackBuffer);
    }
    {
        const DefaultUnpackState defaults(buffer);
        // Unsized for the 2D form, which ES 1 and ES 2 contexts take too.
        const int internal = static_cast<int>(format.srgb || u.volume ? DecodedStorage(format) : kRgba);
        if (u.volume && u.sub) {
            static const auto upload =
                Gl<void (*)(unsigned int, int, int, int, int, int, int, int, unsigned int,
                            unsigned int, const void*)>("glTexSubImage3D");
            upload(u.target, u.level, u.x, u.y, u.z, u.width, u.height, u.depth, kRgba,
                   kUnsignedByte, rgba.get());
        } else if (u.volume) {
            static const auto upload =
                Gl<void (*)(unsigned int, int, int, int, int, int, int, unsigned int, unsigned int,
                            const void*)>("glTexImage3D");
            upload(u.target, u.level, internal, u.width, u.height, u.depth, 0, kRgba,
                   kUnsignedByte, rgba.get());
        } else if (u.sub) {
            static const auto upload = Gl<void (*)(unsigned int, int, int, int, int, int,
                                                   unsigned int, unsigned int, const void*)>(
                "glTexSubImage2D");
            upload(u.target, u.level, u.x, u.y, u.width, u.height, kRgba, kUnsignedByte,
                   rgba.get());
        } else {
            static const auto upload = Gl<void (*)(unsigned int, int, int, int, int, int,
                                                   unsigned int, unsigned int, const void*)>(
                "glTexImage2D");
            upload(u.target, u.level, internal, u.width, u.height, 0, kRgba, kUnsignedByte,
                   rgba.get());
        }
    }
    // Running totals at 1, 2, 4, 8, ... images: what the missing format costs.
    static std::atomic<std::uint64_t> images{0};
    static std::atomic<std::uint64_t> bytes{0};
    static std::atomic<std::uint64_t> micros{0};
    const std::uint64_t count = images.fetch_add(1, std::memory_order_relaxed) + 1;
    const std::uint64_t total =
        bytes.fetch_add(texels * slices * 4, std::memory_order_relaxed) + texels * slices * 4;
    const std::uint64_t us =
        static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::microseconds>(took).count());
    const std::uint64_t spent = micros.fetch_add(us, std::memory_order_relaxed) + us;
    if ((count & (count - 1)) == 0) {
        ARMBAT_LOG_INFO("Armbat",
                        "gles: %s is not in this GPU, decoded %dx%d; %llu images so far, "
                        "%.1f MB as RGBA8, %.1f ms",
                        format.name, u.width, u.height, static_cast<unsigned long long>(count),
                        static_cast<double>(total) / 1048576.0, static_cast<double>(spent) / 1000.0);
    }
}

// A large image sent into textures again and again is a camera or video
// picture. Its 30th, 300th and 3000th upload is sampled into the log: an
// all-zero picture (no frame was ever converted), a dark one (a covered lens)
// and a good one that is drawn wrong all look the same on the screen.
void ProbeStreamUpload(const void* pixels, int width, int height, unsigned int format,
                       unsigned int type, std::size_t length) {
    constexpr std::size_t kSmallest = 320 * 240 * 2;
    if (length < kSmallest || pixels == nullptr) {
        return;
    }
    static std::mutex mutex;
    static std::unordered_map<std::uint64_t, unsigned int> uploads;
    const std::uint64_t key = (static_cast<std::uint64_t>(static_cast<unsigned int>(width)) << 48) ^
                              (static_cast<std::uint64_t>(static_cast<unsigned int>(height)) << 32) ^
                              (static_cast<std::uint64_t>(format) << 16) ^ type;
    unsigned int count = 0;
    {
        const std::lock_guard lock(mutex);
        if (uploads.size() >= 64 && uploads.find(key) == uploads.end()) {
            return;
        }
        count = ++uploads[key];
    }
    if (count != 30 && count != 300 && count != 3000) {
        return;
    }
    // 1024 pixels spread over the picture, byte by byte of a pixel.
    const std::size_t pixel = PixelSize(format, type);
    const std::size_t channels = std::min<std::size_t>(pixel, 4);
    const auto* bytes = static_cast<const std::uint8_t*>(pixels);
    const std::size_t step = length / pixel / 1024;
    unsigned int low[4] = {255, 255, 255, 255};
    unsigned int high[4] = {};
    unsigned int sum[4] = {};
    for (std::size_t i = 0; i < 1024; ++i) {
        const std::uint8_t* at = bytes + i * step * pixel;
        for (std::size_t channel = 0; channel < channels; ++channel) {
            low[channel] = std::min<unsigned int>(low[channel], at[channel]);
            high[channel] = std::max<unsigned int>(high[channel], at[channel]);
            sum[channel] += at[channel];
        }
    }
    std::string text;
    for (std::size_t channel = 0; channel < channels; ++channel) {
        char part[40];
        std::snprintf(part, sizeof(part), " %u/%u/%u", low[channel], sum[channel] / 1024,
                      high[channel]);
        text += part;
    }
    ARMBAT_LOG_INFO("Armbat", "gles: stream upload %u, %dx%d format 0x%04x type 0x%04x, min/mean/max:%s",
                    count, width, height, format, type, text.c_str());
}

// Records what a shader's new source starts its uniforms at, and names each
// uniform whose value is lost: not a plain constant, or not the same in every
// #if branch.
void KeepShaderInitialisers(GlesState& state, unsigned int shader,
                            std::vector<UniformInitialiser> values) {
    static std::mutex seen_mutex;
    static std::set<std::string> seen;
    std::erase_if(values, [shader](const UniformInitialiser& value) {
        if (value.type != nullptr) {
            return false;
        }
        const std::lock_guard lock(seen_mutex);
        if (seen.insert(value.name).second) {
            ARMBAT_LOG_WARN("Armbat",
                            "gles: shader %u: no start value worked out for uniform %s, it "
                            "starts at 0",
                            shader, value.name.c_str());
        }
        return true;
    });
    const std::lock_guard lock(state.mutex);
    const auto found = state.shader_initialisers.find(shader);
    if (found != state.shader_initialisers.end()) {
        found->second.source = std::move(values);
    } else if (!values.empty()) {
        state.shader_initialisers[shader].source = std::move(values);
    }
}

// The values the shaders of `program` were compiled with, before its link. The
// driver is asked for the shaders: it still lists one that was deleted after
// it was attached.
std::vector<UniformInitialiser> ProgramInitialisers(GlesState& state, unsigned int program) {
    std::vector<UniformInitialiser> values;
    const std::lock_guard lock(state.mutex);
    if (state.shader_initialisers.empty()) {
        return values;
    }
    static const auto is_program = Gl<unsigned char (*)(unsigned int)>("glIsProgram");
    static const auto get_attached =
        Gl<void (*)(unsigned int, int, int*, unsigned int*)>("glGetAttachedShaders");
    if (is_program(program) == 0) {
        return values;
    }
    unsigned int shaders[8] = {};
    int attached = 0;
    get_attached(program, 8, &attached, shaders);
    std::vector<std::string> conflicts;
    for (int i = 0; i < attached; ++i) {
        const auto found = state.shader_initialisers.find(shaders[i]);
        if (found != state.shader_initialisers.end()) {
            MergeUniformInitialisers(found->second.compiled, values, conflicts);
        }
    }
    for (const std::string& name : conflicts) {
        ARMBAT_LOG_WARN("Armbat",
                        "gles: program %u: its shaders start uniform %s at different values, the "
                        "first one is used",
                        program, name.c_str());
    }
    return values;
}

void SetProgramInitialisers(unsigned int program, const std::vector<UniformInitialiser>& values) {
    int set = 0;
    const UniformInitialiserResult result =
        SetUniformInitialisers(program, values, GlSymbol, set);
    static std::atomic<int> reported{0};
    if (result == UniformInitialiserResult::kNotLinked ||
        reported.fetch_add(1, std::memory_order_relaxed) >= 16) {
        return;
    }
    if (result == UniformInitialiserResult::kProgramPinned) {
        ARMBAT_LOG_WARN("Armbat",
                        "gles: program %u: uniform start values not set, the current program can "
                        "not be switched",
                        program);
        return;
    }
    ARMBAT_LOG_INFO("Armbat", "gles: program %u: %d of %zu uniform start values set (first: %s)",
                    program, set, values.size(), values.front().name.c_str());
}

// Extensions are filtered down to the ones whose advertised surface is fully
// supported. The list must not be empty, though -- engines probe it to pick
// internal formats for their off-screen targets. Without packed_depth_stencil
// Unity builds a depth-only renderbuffer, attaches it at the stencil point and
// keeps drawing into an incomplete framebuffer: every draw then fails with
// GL_INVALID_FRAMEBUFFER_OPERATION and the window presents pure black while all
// the call counters look healthy.
//
// Throwback32: a driver extension is offered when gl.xml knows it for the
// context's API (gles1 for an ES 1 context, gles2 otherwise) and every entry
// point it adds resolves in the HLE table (gles_ext.h); one gl.xml does not
// know is hidden, as are the ones in kDenied. kSafe is the hand-picked list
// this filter used to be, and stays in whatever the registry says. The
// "glext" switch set to "safe" (log switches file) brings back that list
// alone, to tell a regression from the wider list apart.
bool GlExtensionsSafeOnly() {
    static const bool safe = [] {
        const bool on = LogSwitch("debug.armbat.glext") == "safe";
        if (on) {
            ARMBAT_LOG_INFO("Armbat", "gles: extension list limited to the safe nine (debug switch)");
        }
        return on;
    }();
    return safe;
}

std::string FilterExtensions(const HleRegistry& registry, bool es1, const std::string& driver) {
    static const char* const kSafe[] = {
        "GL_OES_framebuffer_object",
        "GL_OES_packed_depth_stencil",
        "GL_OES_depth24",
        "GL_OES_stencil8",
        "GL_OES_stencil4",
        "GL_OES_rgb8_rgba8",
        "GL_OES_fbo_render_mipmap",
        "GL_OES_standard_derivatives",
        "GL_EXT_texture_format_BGRA8888",
    };
    // Served, and still not offered: buffer storage hands out persistent maps
    // the shadow copy cannot keep coherent; the memory/semaphore objects and
    // external buffers import host file descriptors and client pointers.
    static const char* const kDenied[] = {
        "GL_EXT_buffer_storage",   "GL_EXT_memory_object", "GL_EXT_memory_object_fd",
        "GL_EXT_semaphore",        "GL_EXT_semaphore_fd",  "GL_EXT_external_buffer",
    };
    const auto listed = [](const char* const* begin, const char* const* end,
                           const std::string& name) {
        for (const char* const* entry = begin; entry != end; ++entry) {
            if (name == *entry) {
                return true;
            }
        }
        return false;
    };
    // The kinds an Unreal Engine 3 game would pick before the one it has.
    static constexpr struct {
        unsigned int family;
        const char* name;
    } kPicked[] = {
        {kTexturePvrtc, "GL_IMG_texture_compression_pvrtc"},
        {kTextureAtc, "GL_AMD_compressed_ATC_texture"},
        {kTextureAtc, "GL_ATI_texture_compression_atitc"},
        {kTextureS3tc, "GL_EXT_texture_compression_s3tc"},
        {kTextureS3tc, "GL_NV_texture_compression_s3tc"},
        {kTextureDxt1, "GL_EXT_texture_compression_dxt1"},
    };
    const unsigned int data = es1 ? 0 : GameDataFamilies();
    const auto missing = [data](const std::string& name) {
        return data != 0 && std::any_of(std::begin(kPicked), std::end(kPicked), [&](const auto& kind) {
            return (kind.family & data) == 0 && name == kind.name;
        });
    };
    const ExtensionApi api = es1 ? ExtensionApi::kGles1 : ExtensionApi::kGles2;
    std::string out;
    std::string dropped;
    std::size_t start = 0;
    while (start < driver.size()) {
        std::size_t end = driver.find(' ', start);
        if (end == std::string::npos) {
            end = driver.size();
        }
        const std::string name = driver.substr(start, end - start);
        start = end + 1;
        if (name.empty()) {
            continue;
        }
        bool keep = listed(std::begin(kSafe), std::end(kSafe), name);
        if (!keep && !GlExtensionsSafeOnly() &&
            !listed(std::begin(kDenied), std::end(kDenied), name)) {
            bool known = false;
            keep = ExtensionServed(registry, api, name, &known) && known && !missing(name);
        }
        std::string& list = keep ? out : dropped;
        if (!list.empty()) {
            list += ' ';
        }
        list += name;
    }
    // Formats this layer takes in the driver's place (AddedTextureFamilies).
    const unsigned int added = es1 || GlExtensionsSafeOnly() ? 0 : AddedTextureFamilies();
    static constexpr struct {
        unsigned int family;
        const char* names;
    } kAdded[] = {
        {kTexturePvrtc, "GL_IMG_texture_compression_pvrtc"},
        {kTextureAtc, "GL_AMD_compressed_ATC_texture GL_ATI_texture_compression_atitc"},
        {kTextureS3tc, "GL_EXT_texture_compression_s3tc"},
        {kTextureDxt1, "GL_EXT_texture_compression_dxt1"},
        {kTextureEtc1, "GL_OES_compressed_ETC1_RGB8_texture"},
    };
    for (const auto& entry : kAdded) {
        if ((added & entry.family) != 0) {
            out += out.empty() ? "" : " ";
            out += entry.names;
        }
    }
    static std::atomic<bool> reported[2] = {false, false};
    if (!dropped.empty() && !reported[es1 ? 1 : 0].exchange(true)) {
        ARMBAT_LOG_INFO("Armbat", "gles: ES %d extensions not offered to the guest: %s",
                        es1 ? 1 : 2, dropped.c_str());
    }
    return out;
}

// The filtered list one name at a time, for the ES 3.0 enumeration
// (GL_NUM_EXTENSIONS, then glGetStringi). Unity 2021 lists extensions that way;
// a count of 0 there hid GL_OES_packed_depth_stencil from it, and Stack Ball
// then drew every frame into an incomplete framebuffer (see above). The
// driver's list needs a current context, so the first call that has one
// fills it in; ES 1 and ES 2+ contexts each get their own list.
const std::vector<std::string>& ExtensionNames(const HleRegistry& registry) {
    static std::mutex mutex;
    static std::vector<std::string> names[2];
    static bool ready[2] = {false, false};
    const int slot = CurrentClientVersion() == 1 ? 1 : 0;
    const std::lock_guard lock(mutex);
    if (ready[slot]) {
        return names[slot];
    }
    static const auto get_string = Gl<const unsigned char* (*)(unsigned int)>("glGetString");
    const unsigned char* text = get_string != nullptr ? get_string(0x1f03) : nullptr;
    if (text == nullptr) {
        return names[slot];
    }
    const std::string list =
        FilterExtensions(registry, slot == 1, reinterpret_cast<const char*>(text));
    std::size_t start = 0;
    while (start < list.size()) {
        std::size_t end = list.find(' ', start);
        if (end == std::string::npos) {
            end = list.size();
        }
        if (end > start) {
            names[slot].push_back(list.substr(start, end - start));
        }
        start = end + 1;
    }
    ready[slot] = true;
    return names[slot];
}

// What the draw framebuffer was when the driver refused a call with
// GL_INVALID_FRAMEBUFFER_OPERATION: its name, its status, and what sits at
// each attachment point. Framebuffer 0 is the window, which is only undefined
// when the context is current without a surface.
void LogIncompleteFramebuffer(const std::string& function_name) {
    static const auto get_integer = Gl<void (*)(unsigned int, int*)>("glGetIntegerv");
    static const auto check = Gl<unsigned int (*)(unsigned int)>("glCheckFramebufferStatus");
    static const auto attachment = Gl<void (*)(unsigned int, unsigned int, unsigned int, int*)>(
        "glGetFramebufferAttachmentParameteriv");
    static const auto get_error = Gl<unsigned int (*)(void)>("glGetError");
    if (get_integer == nullptr || check == nullptr || attachment == nullptr ||
        get_error == nullptr) {
        return;
    }
    constexpr unsigned int kDrawFramebuffer = 0x8ca9;
    int binding = 0;
    get_integer(0x8ca6, &binding);  // GL_DRAW_FRAMEBUFFER_BINDING
    const unsigned int status = check(kDrawFramebuffer);
    std::string points;
    if (binding != 0) {
        static const struct {
            unsigned int point;
            const char* name;
        } kPoints[] = {{0x8ce0, "color0"}, {0x8d00, "depth"}, {0x8d20, "stencil"}};
        for (const auto& point : kPoints) {
            int type = 0;
            attachment(kDrawFramebuffer, point.point, 0x8cd0, &type);  // OBJECT_TYPE
            char text[160];
            if (type == 0) {
                std::snprintf(text, sizeof(text), " %s=none", point.name);
            } else {
                int object = 0;
                int red = 0;
                int depth = 0;
                int stencil = 0;
                attachment(kDrawFramebuffer, point.point, 0x8cd1, &object);   // OBJECT_NAME
                attachment(kDrawFramebuffer, point.point, 0x8212, &red);      // RED_SIZE
                attachment(kDrawFramebuffer, point.point, 0x8216, &depth);    // DEPTH_SIZE
                attachment(kDrawFramebuffer, point.point, 0x8217, &stencil);  // STENCIL_SIZE
                std::snprintf(text, sizeof(text), " %s=%s %d (r%d d%d s%d)", point.name,
                              type == 0x8d41 ? "renderbuffer" : "texture", object, red, depth,
                              stencil);
            }
            points += text;
        }
    }
    // The queries above raise nothing on a framebuffer that exists; whatever
    // they did raise is not the guest's to read.
    for (int i = 0; i < 8 && get_error() != 0; ++i) {
    }
    ARMBAT_LOG_WARN("Armbat", "gles: draw framebuffer %d incomplete (status 0x%04x) after %s:%s",
                    binding, status, function_name.c_str(),
                    binding == 0 ? " the window; is a surface current?" : points.c_str());
}

}  // namespace

bool GlesLimitedToEs2() {
    static const bool limited = [] {
        const std::string value = LogSwitch("debug.armbat.gles2");
        const bool on = !value.empty() && value[0] != '0';
        if (on) {
            ARMBAT_LOG_INFO("Armbat", "gles: limited to OpenGL ES 2.0 (debug switch)");
        }
        return on;
    }();
    return limited;
}

// Throwback32: shared by glGetIntegerv, glGetInteger64v, glGetFloatv and
// glGetBooleanv, which used to disagree (only the first answered 3.0). An ES 1
// context has none of these pnames; the driver refuses them there.
bool GlesOverrideValue(const HleRegistry& registry, unsigned int pname, std::int64_t* value) {
    if (CurrentClientVersion() == 1) {
        return false;
    }
    switch (pname) {
        case 0x821b:  // GL_MAJOR_VERSION
            *value = GlesLimitedToEs2() ? 2 : 3;
            return true;
        case 0x821c:  // GL_MINOR_VERSION
            *value = 0;
            return true;
        case 0x821d:  // GL_NUM_EXTENSIONS
            *value = GlesLimitedToEs2() ? 0 : static_cast<std::int64_t>(ExtensionNames(registry).size());
            return true;
        case 0x86a2:  // GL_NUM_COMPRESSED_TEXTURE_FORMATS
            if (AddedTextureFormats().empty()) {
                return false;
            }
            *value = static_cast<std::int64_t>(DriverTextureFormatCount() +
                                               AddedTextureFormats().size());
            return true;
        default:
            return false;
    }
}

void SetGameDataFolder(const std::string& folder) { GameDataFolder() = folder; }

void RegisterGlesFunctions(HleRegistry& registry) {
    auto state = std::make_shared<GlesState>();

    // ---- strings and errors ------------------------------------------------

    registry.Add("glGetString", [&registry, state](HleCall& call) {
        static const auto function = Gl<const unsigned char* (*)(unsigned int)>("glGetString");
        if (function == nullptr) {
            call.Return(0);
            return;
        }
        const unsigned int name = call.Arg(0);
        const unsigned char* text = function(name);
        if (text == nullptr) {
            call.Return(0);
            return;
        }
        std::string value(reinterpret_cast<const char*>(text));
        unsigned int key = name;
        // The version string tells loaders what to resolve; the extension list
        // stays filtered to the subset this container implements, including
        // the OES framebuffer entry points registered below.
        if (name == 0x1f02) {  // GL_VERSION
            // Which GPU a log comes from: the guest's own answers never say it.
            static std::once_flag driver;
            std::call_once(driver, [&] {
                const auto* gpu = function(0x1f01);  // GL_RENDERER
                ARMBAT_LOG_INFO("Armbat", "gles: driver %s, %s",
                                gpu != nullptr ? reinterpret_cast<const char*>(gpu) : "?",
                                value.c_str());
            });
            if (CurrentClientVersion() == 1) {
                // A fixed-function context. Engines of that age parse the
                // version for "1.0"/"1.1"/"2.0": cocos2d-x 1.x
                // (CCConfiguration::getGlesVersion) found none of them in the
                // ES 3.0 string below, answered 0, and every CCRenderTexture
                // then failed to initialise -- Tiny Wings drew a black scene.
                // The ES-CM 1.1 form is what such a context always reported.
                value = "OpenGL ES-CM 1.1";
                key |= 0x10000000u;
            } else {
                // Loaders such as glad parse this string to decide which entry
                // points to fetch. The host driver is ES 3.x even for the ES 2.0
                // context the guest asks for, and engines built against that
                // driver call the ES 3.0 surface unconditionally (Minecraft's
                // screenshot path does exactly that with glReadBuffer). Reporting
                // 2.0 here left those pointers null and the guest jumped to
                // address zero. 3.0 rather than the driver's 3.2 keeps the loader
                // to the core ES 3.0 list this container serves.
                value = GlesLimitedToEs2() ? "OpenGL ES 2.0 (Armbat)" : "OpenGL ES 3.0 (Armbat)";
            }
        } else if (name == 0x8b8c) {  // GL_SHADING_LANGUAGE_VERSION
            // The language of the ES 3.0 the version string promises. An ES 1
            // context has no shading language; the driver's answer stands.
            if (CurrentClientVersion() != 1) {
                value = GlesLimitedToEs2() ? "OpenGL ES GLSL ES 1.00" : "OpenGL ES GLSL ES 3.00";
            }
        } else if (name == 0x1f03) {  // GL_EXTENSIONS
            value = FilterExtensions(registry, CurrentClientVersion() == 1, value);
        }
        if (CurrentClientVersion() == 1) {
            key |= 0x10000000u;
        }
        const std::lock_guard lock(state->mutex);
        // One cell per answer: a guest keeps the pointer, so an ES 1 and an
        // ES 2 context in one process must not rewrite each other's string.
        const std::uint32_t cell = StringCellAddress(registry, state->strings[key], value);
        if (kTraceGles || name == 0x1f02) {
            static std::atomic<int> reported{0};
            if (!kTraceGles && reported.fetch_add(1) >= 4) {
                call.Return(cell);
                return;
            }
            ARMBAT_LOG_INFO("Armbat", "glGetString(0x%x): %s", name,
                                value.substr(0, 120).c_str());
        }
        call.Return(cell);
    });
    registry.Add("glGetStringi", [&registry, state](HleCall& call) {
        static const auto function =
            Gl<const unsigned char* (*)(unsigned int, unsigned int)>("glGetStringi");
        if (function == nullptr) {
            call.Return(0);
            return;
        }
        const unsigned int name = call.Arg(0);
        const unsigned int index = call.Arg(1);
        std::string value;
        if (name == 0x1f03) {  // GL_EXTENSIONS: the filtered list GL_EXTENSIONS gives
            const std::vector<std::string>& names = ExtensionNames(registry);
            if (index >= names.size()) {
                if (pending_error == 0) {
                    pending_error = 0x0501;  // GL_INVALID_VALUE
                }
                call.Return(0);
                return;
            }
            value = names[index];
        } else {
            const unsigned char* text = function(name, index);
            if (text == nullptr) {
                call.Return(0);
                return;
            }
            value = reinterpret_cast<const char*>(text);
        }
        const unsigned long long key = (static_cast<unsigned long long>(name) << 32) | index;
        const std::lock_guard lock(state->mutex);
        const std::uint32_t cell =
            StringCellAddress(registry, state->indexed_strings[key], value);
        call.Return(cell);
    });
    registry.Add("glGetError", [](HleCall& call) {
        static const auto function = Gl<unsigned int (*)(void)>("glGetError");
        if (pending_error != 0) {
            call.Return(pending_error);
            pending_error = 0;
            return;
        }
        call.Return(function != nullptr ? function() : 0);
    });
    // What eglGetProcAddress hands out for a gl* name this layer does not
    // serve. A null there is a call through address 0 the moment an engine
    // skips its own check; this records GL_INVALID_OPERATION, which the guest's
    // next glGetError reports, and names each calling site once. The name was
    // logged when eglGetProcAddress resolved it.
    registry.Add(kUnresolvedGlName, [](HleCall& call) {
        if (pending_error == 0) {
            pending_error = 0x0502;  // GL_INVALID_OPERATION
        }
        const std::uint32_t caller = call.Machine().Reg(14);
        static std::mutex seen_mutex;
        static std::set<std::uint32_t> seen;
        {
            const std::lock_guard lock(seen_mutex);
            if (seen.size() >= 64 || !seen.insert(caller).second) {
                call.Return(0);
                return;
            }
        }
        ARMBAT_LOG_WARN("Armbat", "gles: unresolved GL function called from 0x%08x", caller);
        call.Return(0);
    });
    // The first GL error each function raises, named in the log: a call the
    // driver refuses otherwise only shows as a missing picture. The registry
    // runs this after the first calls of every gl* import (see
    // HleRegistry::SetGlCallProbe), so the cost stops once an engine is past
    // its setup. The guest's glGetError reads the first error still pending;
    // later ones are only logged, which the driver's single flag per error
    // would mostly have folded into the first anyway.
    registry.SetGlCallProbe([](const std::string& function_name, std::uint32_t count) {
        static const auto get_error = Gl<unsigned int (*)(void)>("glGetError");
        if (get_error == nullptr) {
            return;
        }
        const unsigned int error = get_error();
        if (error == 0) {
            return;
        }
        if (pending_error == 0) {
            pending_error = error;
        }
        static std::mutex seen_mutex;
        static std::set<std::string> seen;
        {
            const std::lock_guard lock(seen_mutex);
            if (seen.size() >= 256 || !seen.insert(function_name).second) {
                return;
            }
        }
        ARMBAT_LOG_WARN("Armbat", "gles: first error 0x%04x after %s (call %u)", error,
                            function_name.c_str(), count);
        if (error == 0x0506) {  // GL_INVALID_FRAMEBUFFER_OPERATION
            LogIncompleteFramebuffer(function_name);
        }
    });
    registry.Add("glGetIntegerv", [&registry](HleCall& call) {
        static const auto function = Gl<void (*)(unsigned int, int*)>("glGetIntegerv");
        if (function == nullptr) {
            return;
        }
        int* out = reinterpret_cast<int*>(call.Mapped(call.Arg(1), ValueCount(call.Arg(0)) *
                                                                sizeof(int)));
        if (out == nullptr) {
            RejectBuffer("glGetIntegerv", call.Arg(1), ValueCount(call.Arg(0)) * sizeof(int));
            return;
        }
        std::int64_t value = 0;
        if (GlesOverrideValue(registry, call.Arg(0), &value)) {
            *out = static_cast<int>(value);
            return;
        }
        function(call.Arg(0), out);
        AppendTextureFormats(call.Arg(0), out);
    });
    registry.Add("glGetInteger64v", [&registry](HleCall& call) {
        static const auto function =
            Gl<void (*)(unsigned int, std::int64_t*)>("glGetInteger64v");
        if (function == nullptr) {
            return;
        }
        const std::size_t length = ValueCount(call.Arg(0)) * sizeof(std::int64_t);
        auto* out = reinterpret_cast<std::int64_t*>(call.Mapped(call.Arg(1), length));
        if (out == nullptr) {
            RejectBuffer("glGetInteger64v", call.Arg(1), length);
            return;
        }
        std::int64_t value = 0;
        if (GlesOverrideValue(registry, call.Arg(0), &value)) {
            *out = value;
            return;
        }
        function(call.Arg(0), out);
        AppendTextureFormats(call.Arg(0), out);
    });
    registry.Add("glGetFloatv", [&registry](HleCall& call) {
        static const auto function = Gl<void (*)(unsigned int, float*)>("glGetFloatv");
        if (function == nullptr) {
            return;
        }
        const std::size_t length = ValueCount(call.Arg(0)) * sizeof(float);
        float* out = reinterpret_cast<float*>(call.Mapped(call.Arg(1), length));
        if (out == nullptr) {
            RejectBuffer("glGetFloatv", call.Arg(1), length);
            return;
        }
        std::int64_t value = 0;
        if (GlesOverrideValue(registry, call.Arg(0), &value)) {
            *out = static_cast<float>(value);
            return;
        }
        function(call.Arg(0), out);
        AppendTextureFormats(call.Arg(0), out);
    });
    registry.Add("glGetBooleanv", [&registry](HleCall& call) {
        static const auto function =
            Gl<void (*)(unsigned int, unsigned char*)>("glGetBooleanv");
        if (function == nullptr) {
            return;
        }
        const std::size_t length = ValueCount(call.Arg(0));
        unsigned char* out = reinterpret_cast<unsigned char*>(call.Mapped(call.Arg(1), length));
        if (out == nullptr) {
            RejectBuffer("glGetBooleanv", call.Arg(1), length);
            return;
        }
        std::int64_t value = 0;
        if (GlesOverrideValue(registry, call.Arg(0), &value)) {
            *out = value != 0 ? 1 : 0;
            return;
        }
        function(call.Arg(0), out);
        AppendTextureFormats(call.Arg(0), out);
    });
    registry.Add("glGetShaderPrecisionFormat", [](HleCall& call) {
        static const auto function =
            Gl<void (*)(unsigned int, unsigned int, int*, int*)>("glGetShaderPrecisionFormat");
        if (function == nullptr) {
            return;
        }
        int* range = call.Arg(2) != 0 ? reinterpret_cast<int*>(call.Mapped(call.Arg(2), 8)) : nullptr;
        int* precision =
            call.Arg(3) != 0 ? reinterpret_cast<int*>(call.Mapped(call.Arg(3), 4)) : nullptr;
        if ((call.Arg(2) != 0 && range == nullptr) ||
            (call.Arg(3) != 0 && precision == nullptr)) {
            RejectBuffer("glGetShaderPrecisionFormat", call.Arg(2), 8);
            return;
        }
        function(call.Arg(0), call.Arg(1), range, precision);
    });

    // ---- state -------------------------------------------------------------

    registry.Add("glEnable", [](HleCall& call) {
        static const auto function = Gl<void (*)(unsigned int)>("glEnable");
        if (function != nullptr) function(call.Arg(0));
    });
    registry.Add("glDisable", [](HleCall& call) {
        static const auto function = Gl<void (*)(unsigned int)>("glDisable");
        if (function != nullptr) function(call.Arg(0));
    });
    registry.Add("glIsEnabled", [](HleCall& call) {
        static const auto function = Gl<unsigned char (*)(unsigned int)>("glIsEnabled");
        call.Return(function != nullptr ? function(call.Arg(0)) : 0);
    });
    registry.Add("glClear", [](HleCall& call) {
        static const auto function = Gl<void (*)(unsigned int)>("glClear");
        if (function != nullptr) function(call.Arg(0));
    });
    registry.Add("glClearColor", [](HleCall& call) {
        static const auto function = Gl<void (*)(float, float, float, float)>("glClearColor");
        if (function != nullptr) {
            function(FloatArg(call, 0), FloatArg(call, 1), FloatArg(call, 2), FloatArg(call, 3));
        }
    });
    registry.Add("glClearDepthf", [](HleCall& call) {
        static const auto function = Gl<void (*)(float)>("glClearDepthf");
        if (function != nullptr) function(FloatArg(call, 0));
    });
    registry.Add("glClearStencil", [](HleCall& call) {
        static const auto function = Gl<void (*)(int)>("glClearStencil");
        if (function != nullptr) function(static_cast<int>(call.Arg(0)));
    });
    registry.Add("glDepthFunc", [](HleCall& call) {
        static const auto function = Gl<void (*)(unsigned int)>("glDepthFunc");
        if (function != nullptr) function(call.Arg(0));
    });
    registry.Add("glDepthMask", [](HleCall& call) {
        static const auto function = Gl<void (*)(unsigned char)>("glDepthMask");
        if (function != nullptr) function(static_cast<unsigned char>(call.Arg(0)));
    });
    registry.Add("glDepthRangef", [](HleCall& call) {
        static const auto function = Gl<void (*)(float, float)>("glDepthRangef");
        if (function != nullptr) function(FloatArg(call, 0), FloatArg(call, 1));
    });
    registry.Add("glColorMask", [](HleCall& call) {
        static const auto function =
            Gl<void (*)(unsigned char, unsigned char, unsigned char, unsigned char)>("glColorMask");
        if (function != nullptr) {
            function(static_cast<unsigned char>(call.Arg(0)),
                     static_cast<unsigned char>(call.Arg(1)),
                     static_cast<unsigned char>(call.Arg(2)),
                     static_cast<unsigned char>(call.Arg(3)));
        }
    });
    registry.Add("glViewport", [](HleCall& call) {
        static const auto function = Gl<void (*)(int, int, int, int)>("glViewport");
        if (function != nullptr) {
            function(static_cast<int>(call.Arg(0)), static_cast<int>(call.Arg(1)),
                     static_cast<int>(call.Arg(2)), static_cast<int>(call.Arg(3)));
        }
    });
    registry.Add("glScissor", [](HleCall& call) {
        static const auto function = Gl<void (*)(int, int, int, int)>("glScissor");
        if (function != nullptr) {
            function(static_cast<int>(call.Arg(0)), static_cast<int>(call.Arg(1)),
                     static_cast<int>(call.Arg(2)), static_cast<int>(call.Arg(3)));
        }
    });
    registry.Add("glBlendFunc", [](HleCall& call) {
        static const auto function = Gl<void (*)(unsigned int, unsigned int)>("glBlendFunc");
        if (function != nullptr) function(call.Arg(0), call.Arg(1));
    });
    registry.Add("glBlendFuncSeparate", [](HleCall& call) {
        static const auto function =
            Gl<void (*)(unsigned int, unsigned int, unsigned int, unsigned int)>(
                "glBlendFuncSeparate");
        if (function != nullptr) {
            function(call.Arg(0), call.Arg(1), call.Arg(2), call.Arg(3));
        }
    });
    registry.Add("glBlendEquation", [](HleCall& call) {
        static const auto function = Gl<void (*)(unsigned int)>("glBlendEquation");
        if (function != nullptr) function(call.Arg(0));
    });
    registry.Add("glBlendEquationSeparate", [](HleCall& call) {
        static const auto function =
            Gl<void (*)(unsigned int, unsigned int)>("glBlendEquationSeparate");
        if (function != nullptr) function(call.Arg(0), call.Arg(1));
    });
    registry.Add("glBlendColor", [](HleCall& call) {
        static const auto function = Gl<void (*)(float, float, float, float)>("glBlendColor");
        if (function != nullptr) {
            function(FloatArg(call, 0), FloatArg(call, 1), FloatArg(call, 2), FloatArg(call, 3));
        }
    });
    registry.Add("glCullFace", [](HleCall& call) {
        static const auto function = Gl<void (*)(unsigned int)>("glCullFace");
        if (function != nullptr) function(call.Arg(0));
    });
    registry.Add("glFrontFace", [](HleCall& call) {
        static const auto function = Gl<void (*)(unsigned int)>("glFrontFace");
        if (function != nullptr) function(call.Arg(0));
    });
    registry.Add("glLineWidth", [](HleCall& call) {
        static const auto function = Gl<void (*)(float)>("glLineWidth");
        if (function != nullptr) function(FloatArg(call, 0));
    });
    registry.Add("glPolygonOffset", [](HleCall& call) {
        static const auto function = Gl<void (*)(float, float)>("glPolygonOffset");
        if (function != nullptr) function(FloatArg(call, 0), FloatArg(call, 1));
    });
    registry.Add("glHint", [](HleCall& call) {
        static const auto function = Gl<void (*)(unsigned int, unsigned int)>("glHint");
        if (function != nullptr) function(call.Arg(0), call.Arg(1));
    });
    registry.Add("glPixelStorei", [state](HleCall& call) {
        static const auto function = Gl<void (*)(unsigned int, int)>("glPixelStorei");
        if (function != nullptr) {
            function(call.Arg(0), static_cast<int>(call.Arg(1)));
        }
        const std::lock_guard lock(state->mutex);
        if (call.Arg(0) == 0x0cf5) {  // GL_UNPACK_ALIGNMENT
            state->unpack_alignment = static_cast<int>(call.Arg(1));
        } else if (call.Arg(0) == 0x0d05) {  // GL_PACK_ALIGNMENT
            state->pack_alignment = static_cast<int>(call.Arg(1));
        }
    });
    // The ES 3.0 call that picks the colour buffer glReadPixels reads.
    registry.Add("glReadBuffer", [](HleCall& call) {
        static const auto function = Gl<void (*)(unsigned int)>("glReadBuffer");
        if (function != nullptr) function(call.Arg(0));
    });

    registry.Add("glSampleCoverage", [](HleCall& call) {
        static const auto function = Gl<void (*)(float, unsigned char)>("glSampleCoverage");
        if (function != nullptr) {
            function(FloatArg(call, 0), static_cast<unsigned char>(call.Arg(1)));
        }
    });
    registry.Add("glStencilFunc", [](HleCall& call) {
        static const auto function =
            Gl<void (*)(unsigned int, int, unsigned int)>("glStencilFunc");
        if (function != nullptr) {
            function(call.Arg(0), static_cast<int>(call.Arg(1)), call.Arg(2));
        }
    });
    registry.Add("glStencilFuncSeparate", [](HleCall& call) {
        static const auto function =
            Gl<void (*)(unsigned int, unsigned int, int, unsigned int)>("glStencilFuncSeparate");
        if (function != nullptr) {
            function(call.Arg(0), call.Arg(1), static_cast<int>(call.Arg(2)), call.Arg(3));
        }
    });
    registry.Add("glStencilMask", [](HleCall& call) {
        static const auto function = Gl<void (*)(unsigned int)>("glStencilMask");
        if (function != nullptr) function(call.Arg(0));
    });
    registry.Add("glStencilMaskSeparate", [](HleCall& call) {
        static const auto function =
            Gl<void (*)(unsigned int, unsigned int)>("glStencilMaskSeparate");
        if (function != nullptr) function(call.Arg(0), call.Arg(1));
    });
    registry.Add("glStencilOp", [](HleCall& call) {
        static const auto function =
            Gl<void (*)(unsigned int, unsigned int, unsigned int)>("glStencilOp");
        if (function != nullptr) function(call.Arg(0), call.Arg(1), call.Arg(2));
    });
    registry.Add("glStencilOpSeparate", [](HleCall& call) {
        static const auto function =
            Gl<void (*)(unsigned int, unsigned int, unsigned int, unsigned int)>(
                "glStencilOpSeparate");
        if (function != nullptr) {
            function(call.Arg(0), call.Arg(1), call.Arg(2), call.Arg(3));
        }
    });

    registry.Add("glGenBuffers", [](HleCall& call) {
        static const auto function = Gl<void (*)(int, unsigned int*)>("glGenBuffers");
        if (function == nullptr) {
            return;
        }
        const int count = static_cast<int>(call.Arg(0));
        if (count < 0 || count > 65536) {
            return;
        }
        const std::size_t length = static_cast<std::size_t>(count) * sizeof(unsigned int);
        const Buffer out = GuestBuffer(call, call.Arg(1), length);
        if (!RequireArray("glGenBuffers", call.Arg(1), out, length, count)) {
            return;
        }
        function(count, static_cast<unsigned int*>(out.bytes));
    });
    registry.Add("glDeleteBuffers", [state](HleCall& call) {
        static const auto function = Gl<void (*)(int, const unsigned int*)>("glDeleteBuffers");
        if (function == nullptr) {
            return;
        }
        const int count = static_cast<int>(call.Arg(0));
        if (count < 0 || count > 65536) {
            return;
        }
        const std::size_t length = static_cast<std::size_t>(count) * sizeof(unsigned int);
        const Buffer names = GuestBuffer(call, call.Arg(1), length);
        if (!RequireArray("glDeleteBuffers", call.Arg(1), names, length, count)) {
            return;
        }
        if (names.bytes != nullptr) {
            // Deleting a bound buffer unbinds it; the offset/pointer decision for
            // later vertex calls depends on knowing that.
            const auto* values = reinterpret_cast<const unsigned int*>(names.bytes);
            const std::lock_guard lock(state->mutex);
            for (int i = 0; i < count; ++i) {
                if (values[i] == state->array_buffer) state->array_buffer = 0;
                if (values[i] == state->element_buffer) state->element_buffer = 0;
                if (values[i] != 0) state->mappings.erase(values[i]);
            }
        }
        function(count, static_cast<const unsigned int*>(names.bytes));
    });
    registry.Add("glBindBuffer", [state](HleCall& call) {
        static const auto function =
            Gl<void (*)(unsigned int, unsigned int)>("glBindBuffer");
        const unsigned int target = call.Arg(0);
        const unsigned int buffer = call.Arg(1);
        {
            const std::lock_guard lock(state->mutex);
            if (target == 0x8892) {  // GL_ARRAY_BUFFER
                state->array_buffer = buffer;
            } else if (target == 0x8893) {  // GL_ELEMENT_ARRAY_BUFFER
                state->element_buffer = buffer;
            }
        }
        if (function != nullptr) function(target, buffer);
    });
    // Vertex array objects (ES 3.0 core and GL_OES_vertex_array_object). An
    // engine that finds ES 3 sets its attributes up once per VAO and later only
    // binds it; unserved, every VAO aliases the default one and each draw reads
    // the last attribute setup, so most of the scene draws as nothing.
    for (const char* name : {"glGenVertexArrays", "glGenVertexArraysOES"}) {
        registry.Add(name, [name](HleCall& call) {
            static const auto function = Gl<void (*)(int, unsigned int*)>("glGenVertexArrays");
            if (function == nullptr) {
                return;
            }
            const int count = static_cast<int>(call.Arg(0));
            if (count < 0 || count > 65536) {
                return;
            }
            const std::size_t length = static_cast<std::size_t>(count) * sizeof(unsigned int);
            const Buffer out = GuestBuffer(call, call.Arg(1), length);
            if (!RequireArray(name, call.Arg(1), out, length, count)) {
                return;
            }
            function(count, static_cast<unsigned int*>(out.bytes));
        });
    }
    for (const char* name : {"glDeleteVertexArrays", "glDeleteVertexArraysOES"}) {
        registry.Add(name, [name, state](HleCall& call) {
            static const auto function =
                Gl<void (*)(int, const unsigned int*)>("glDeleteVertexArrays");
            if (function == nullptr) {
                return;
            }
            const int count = static_cast<int>(call.Arg(0));
            if (count < 0 || count > 65536) {
                return;
            }
            const std::size_t length = static_cast<std::size_t>(count) * sizeof(unsigned int);
            const Buffer names = GuestBuffer(call, call.Arg(1), length);
            if (!RequireArray(name, call.Arg(1), names, length, count)) {
                return;
            }
            if (names.bytes != nullptr) {
                // Deleting the bound VAO binds the default one again.
                const auto* values = reinterpret_cast<const unsigned int*>(names.bytes);
                const std::lock_guard lock(state->mutex);
                for (int i = 0; i < count; ++i) {
                    if (values[i] == 0) continue;
                    if (values[i] == state->vertex_array) {
                        state->vertex_array = 0;
                        state->element_buffer = state->vao_element_buffers[0];
                    }
                    state->vao_element_buffers.erase(values[i]);
                }
            }
            function(count, static_cast<const unsigned int*>(names.bytes));
        });
    }
    for (const char* name : {"glBindVertexArray", "glBindVertexArrayOES"}) {
        registry.Add(name, [state](HleCall& call) {
            static const auto function = Gl<void (*)(unsigned int)>("glBindVertexArray");
            if (function == nullptr) {
                return;
            }
            const unsigned int array = call.Arg(0);
            function(array);
            // A name that was never generated fails in the driver and changes
            // nothing; follow the driver's binding rather than the request.
            static const auto get = Gl<void (*)(unsigned int, int*)>("glGetIntegerv");
            int bound = static_cast<int>(array);
            if (get != nullptr) {
                get(0x85B5, &bound);  // GL_VERTEX_ARRAY_BINDING
            }
            const std::lock_guard lock(state->mutex);
            state->vao_element_buffers[state->vertex_array] = state->element_buffer;
            state->vertex_array = static_cast<std::uint32_t>(bound);
            const auto found = state->vao_element_buffers.find(state->vertex_array);
            state->element_buffer =
                found != state->vao_element_buffers.end() ? found->second : 0;
        });
    }
    for (const char* name : {"glIsVertexArray", "glIsVertexArrayOES"}) {
        registry.Add(name, [](HleCall& call) {
            static const auto function = Gl<unsigned char (*)(unsigned int)>("glIsVertexArray");
            call.Return(function != nullptr ? function(call.Arg(0)) : 0);
        });
    }
    registry.Add("glBufferData", [state](HleCall& call) {
        static const auto function =
            Gl<void (*)(unsigned int, std::ptrdiff_t, const void*, unsigned int)>("glBufferData");
        if (function == nullptr) {
            return;
        }
        const std::ptrdiff_t size = static_cast<std::int32_t>(call.Arg(1));
        if (size < 0) {
            return;
        }
        // `data` is a pointer to the new contents (or null), never an offset.
        const Buffer data = GuestBuffer(call, call.Arg(2), static_cast<std::size_t>(size));
        if (!CheckBuffer("glBufferData", call.Arg(2), data, static_cast<std::size_t>(size))) {
            return;
        }
        function(call.Arg(0), size, data.bytes, call.Arg(3));
        // New storage unmaps the buffer (see GlesState::Mapping).
        bool mapped = false;
        {
            const std::lock_guard lock(state->mutex);
            mapped = !state->mappings.empty();
        }
        if (mapped) {
            const unsigned int buffer = BoundBuffer(call.Arg(0));
            const std::lock_guard lock(state->mutex);
            state->mappings.erase(buffer);
        }
    });
    registry.Add("glBufferSubData", [](HleCall& call) {
        static const auto function =
            Gl<void (*)(unsigned int, std::ptrdiff_t, std::ptrdiff_t, const void*)>(
                "glBufferSubData");
        if (function == nullptr) {
            return;
        }
        const std::ptrdiff_t offset = static_cast<std::int32_t>(call.Arg(1));
        const std::ptrdiff_t size = static_cast<std::int32_t>(call.Arg(2));
        if (offset < 0 || size < 0) {
            return;
        }
        const Buffer data = GuestBuffer(call, call.Arg(3), static_cast<std::size_t>(size));
        if (!CheckBuffer("glBufferSubData", call.Arg(3), data, static_cast<std::size_t>(size))) {
            return;
        }
        function(call.Arg(0), offset, size, data.bytes);
    });
    registry.Add("glGetBufferParameteriv", [](HleCall& call) {
        static const auto function =
            Gl<void (*)(unsigned int, unsigned int, int*)>("glGetBufferParameteriv");
        if (function == nullptr) {
            return;
        }
        int* out = reinterpret_cast<int*>(call.Mapped(call.Arg(2), sizeof(int)));
        if (out == nullptr) {
            RejectBuffer("glGetBufferParameteriv", call.Arg(2), sizeof(int));
            return;
        }
        function(call.Arg(0), call.Arg(1), out);
    });

    // ---- GL_OES_framebuffer_object (GLES 1.x extension) -------------------
    // These names must go through libGLESv1_CM.so: the guest can be running an
    // ES 1.x context, where the OES extension is the API and the GLES 2.0 core
    // entry points are not a valid substitute. Keep the same guest-buffer
    // checks as the core handlers above before passing pointers to the driver.
    registry.Add("glGenFramebuffersOES", [](HleCall& call) {
        static const auto function =
            Gl1<void (*)(int, unsigned int*)>("glGenFramebuffersOES");
        if (function == nullptr) {
            return;
        }
        const int count = static_cast<int>(call.Arg(0));
        if (count < 0 || count > 65536) {
            return;
        }
        const std::size_t length = static_cast<std::size_t>(count) * sizeof(unsigned int);
        const Buffer out = GuestBuffer(call, call.Arg(1), length);
        if (!RequireArray("glGenFramebuffersOES", call.Arg(1), out, length, count)) {
            return;
        }
        function(count, static_cast<unsigned int*>(out.bytes));
    });
    registry.Add("glDeleteFramebuffersOES", [](HleCall& call) {
        static const auto function =
            Gl1<void (*)(int, const unsigned int*)>("glDeleteFramebuffersOES");
        if (function == nullptr) {
            return;
        }
        const int count = static_cast<int>(call.Arg(0));
        if (count < 0 || count > 65536) {
            return;
        }
        const std::size_t length = static_cast<std::size_t>(count) * sizeof(unsigned int);
        const Buffer names = GuestBuffer(call, call.Arg(1), length);
        if (!RequireArray("glDeleteFramebuffersOES", call.Arg(1), names, length, count)) {
            return;
        }
        function(count, static_cast<const unsigned int*>(names.bytes));
    });
    registry.Add("glBindFramebufferOES", [](HleCall& call) {
        static const auto function =
            Gl1<void (*)(unsigned int, unsigned int)>("glBindFramebufferOES");
        if (function != nullptr) function(call.Arg(0), call.Arg(1));
	});
    registry.Add("glIsFramebufferOES", [](HleCall& call) {
        static const auto function = Gl1<unsigned char (*)(unsigned int)>("glIsFramebufferOES");
        call.Return(function != nullptr ? function(call.Arg(0)) : 0);
    });
    registry.Add("glCheckFramebufferStatusOES", [](HleCall& call) {
        static const auto function =
            Gl1<unsigned int (*)(unsigned int)>("glCheckFramebufferStatusOES");
        call.Return(function != nullptr ? function(call.Arg(0)) : 0);
    });
    registry.Add("glFramebufferTexture2DOES", [](HleCall& call) {
        static const auto function =
            Gl1<void (*)(unsigned int, unsigned int, unsigned int, unsigned int, int)>(
                "glFramebufferTexture2DOES");
        if (function != nullptr) {
            function(call.Arg(0), call.Arg(1), call.Arg(2), call.Arg(3),
                     static_cast<int>(call.Arg(4)));
        }
    });
    registry.Add("glFramebufferRenderbufferOES", [](HleCall& call) {
        static const auto function =
            Gl1<void (*)(unsigned int, unsigned int, unsigned int, unsigned int)>(
                "glFramebufferRenderbufferOES");
        if (function != nullptr) {
            function(call.Arg(0), call.Arg(1), call.Arg(2), call.Arg(3));
        }
    });
    registry.Add("glGenRenderbuffersOES", [](HleCall& call) {
        static const auto function =
            Gl1<void (*)(int, unsigned int*)>("glGenRenderbuffersOES");
        if (function == nullptr) {
            return;
        }
        const int count = static_cast<int>(call.Arg(0));
        if (count < 0 || count > 65536) {
            return;
        }
        const std::size_t length = static_cast<std::size_t>(count) * sizeof(unsigned int);
        const Buffer out = GuestBuffer(call, call.Arg(1), length);
        if (!RequireArray("glGenRenderbuffersOES", call.Arg(1), out, length, count)) {
            return;
        }
        function(count, static_cast<unsigned int*>(out.bytes));
    });
    registry.Add("glDeleteRenderbuffersOES", [](HleCall& call) {
        static const auto function =
            Gl1<void (*)(int, const unsigned int*)>("glDeleteRenderbuffersOES");
        if (function == nullptr) {
            return;
        }
        const int count = static_cast<int>(call.Arg(0));
        if (count < 0 || count > 65536) {
            return;
        }
        const std::size_t length = static_cast<std::size_t>(count) * sizeof(unsigned int);
        const Buffer names = GuestBuffer(call, call.Arg(1), length);
        if (!RequireArray("glDeleteRenderbuffersOES", call.Arg(1), names, length, count)) {
            return;
        }
        function(count, static_cast<const unsigned int*>(names.bytes));
    });
    registry.Add("glBindRenderbufferOES", [](HleCall& call) {
        static const auto function =
            Gl1<void (*)(unsigned int, unsigned int)>("glBindRenderbufferOES");
        if (function != nullptr) function(call.Arg(0), call.Arg(1));
    });
    registry.Add("glIsRenderbufferOES", [](HleCall& call) {
        static const auto function =
            Gl1<unsigned char (*)(unsigned int)>("glIsRenderbufferOES");
        call.Return(function != nullptr ? function(call.Arg(0)) : 0);
    });
    registry.Add("glRenderbufferStorageOES", [](HleCall& call) {
        static const auto function =
            Gl1<void (*)(unsigned int, unsigned int, int, int)>("glRenderbufferStorageOES");
        if (function != nullptr) {
            function(call.Arg(0), call.Arg(1), static_cast<int>(call.Arg(2)),
                     static_cast<int>(call.Arg(3)));
        }
    });
    registry.Add("glGetFramebufferAttachmentParameterivOES", [](HleCall& call) {
        static const auto function =
            Gl1<void (*)(unsigned int, unsigned int, unsigned int, int*)>(
                "glGetFramebufferAttachmentParameterivOES");
        if (function == nullptr) {
            return;
        }
        int* out = reinterpret_cast<int*>(call.Mapped(call.Arg(3), sizeof(int)));
        if (out == nullptr) {
            RejectBuffer("glGetFramebufferAttachmentParameterivOES", call.Arg(3), sizeof(int));
            return;
        }
        function(call.Arg(0), call.Arg(1), call.Arg(2), out);
    });
    registry.Add("glGetRenderbufferParameterivOES", [](HleCall& call) {
        static const auto function =
            Gl1<void (*)(unsigned int, unsigned int, int*)>("glGetRenderbufferParameterivOES");
        if (function == nullptr) {
            return;
        }
        int* out = reinterpret_cast<int*>(call.Mapped(call.Arg(2), sizeof(int)));
        if (out == nullptr) {
            RejectBuffer("glGetRenderbufferParameterivOES", call.Arg(2), sizeof(int));
            return;
        }
        function(call.Arg(0), call.Arg(1), out);
    });

    registry.Add("glIsBuffer", [](HleCall& call) {
        static const auto function = Gl<unsigned char (*)(unsigned int)>("glIsBuffer");
        call.Return(function != nullptr ? function(call.Arg(0)) : 0);
    });

    // ---- shaders and programs ---------------------------------------------

    registry.Add("glCreateShader", [state](HleCall& call) {
        static const auto function = Gl<unsigned int (*)(unsigned int)>("glCreateShader");
        const unsigned int shader = function != nullptr ? function(call.Arg(0)) : 0;
        {
            // A deleted shader's record stays, since a program may still hold
            // the shader. It ends here, when the driver gives its name out again.
            const std::lock_guard lock(state->mutex);
            state->shader_initialisers.erase(shader);
        }
        call.Return(shader);
    });
    registry.Add("glCreateProgram", [](HleCall& call) {
        static const auto function = Gl<unsigned int (*)(void)>("glCreateProgram");
        const unsigned int program = function != nullptr ? function() : 0;
        static std::atomic<unsigned> seen{0};
        if (seen.fetch_add(1, std::memory_order_relaxed) < 8) {
            ARMBAT_LOG_DEBUG("Armbat", "gles: createProgram -> %u", program);
        }
        if (program == 0) {
            static const auto get_error = Gl<unsigned int (*)(void)>("glGetError");
            ARMBAT_LOG_WARN("Armbat", "gles: createProgram failed, error=0x%x",
                                get_error != nullptr ? get_error() : 0);
        }
        call.Return(program);
    });
    registry.Add("glShaderSource", [state](HleCall& call) {
        static const auto function =
            Gl<void (*)(unsigned int, int, const char* const*, const int*)>("glShaderSource");
        if (function == nullptr) {
            return;
        }
        const int count = static_cast<int>(call.Arg(1));
        // Throwback32: a cap of 64 strings dropped any longer source list whole;
        // the bound only keeps a bad count from allocating.
        if (count <= 0 || count > 65536) {
            return;
        }
        std::vector<std::uint32_t> pointers(static_cast<std::size_t>(count), 0);
        const std::size_t pointer_bytes = pointers.size() * sizeof(std::uint32_t);
        if (!call.CopyIn(call.Arg(2), pointers.data(), pointer_bytes)) {
            RejectBuffer("glShaderSource", call.Arg(2), pointer_bytes);
            return;
        }
        std::vector<int> lengths(static_cast<std::size_t>(count), -1);
        if (call.Arg(3) != 0 &&
            !call.CopyIn(call.Arg(3), lengths.data(), lengths.size() * sizeof(int))) {
            RejectBuffer("glShaderSource", call.Arg(3), lengths.size() * sizeof(int));
            return;
        }
        // The sources are copied so the driver never scans guest memory looking
        // for a terminator it was not promised.
        std::vector<std::string> copies(static_cast<std::size_t>(count));
        std::vector<const char*> strings(static_cast<std::size_t>(count), nullptr);
        std::vector<int> sizes(static_cast<std::size_t>(count), 0);
        for (int i = 0; i < count; ++i) {
            if (pointers[static_cast<std::size_t>(i)] == 0) {
                continue;
            }
            if (lengths[static_cast<std::size_t>(i)] < 0) {
                std::string text;
                if (!call.ReadCString(pointers[static_cast<std::size_t>(i)], text, 1u << 20)) {
                    RejectBuffer("glShaderSource", pointers[static_cast<std::size_t>(i)], 1);
                    return;
                }
                copies[static_cast<std::size_t>(i)] = std::move(text);
            } else {
                const std::size_t length =
                    static_cast<std::size_t>(lengths[static_cast<std::size_t>(i)]);
                const std::byte* source =
                    call.Mapped(pointers[static_cast<std::size_t>(i)], length);
                if (source == nullptr) {
                    RejectBuffer("glShaderSource", pointers[static_cast<std::size_t>(i)], length);
                    return;
                }
                copies[static_cast<std::size_t>(i)].assign(
                    reinterpret_cast<const char*>(source), length);
            }
            strings[static_cast<std::size_t>(i)] = copies[static_cast<std::size_t>(i)].data();
            sizes[static_cast<std::size_t>(i)] =
                static_cast<int>(copies[static_cast<std::size_t>(i)].size());
        }
        std::string whole;
        for (const std::string& copy : copies) {
            whole += copy;
        }
        ShaderRepair repair = RepairShaderSource(whole);
        KeepShaderInitialisers(*state, call.Arg(0), std::move(repair.initialisers));
        if (repair.changed) {
            static std::atomic<int> reported{0};
            if (reported.fetch_add(1, std::memory_order_relaxed) < 8) {
                ARMBAT_LOG_INFO("Armbat",
                                "gles: shader %u repaired (uniform initialiser or late #extension)",
                                call.Arg(0));
            }
            const char* text = whole.data();
            const int size = static_cast<int>(whole.size());
            function(call.Arg(0), 1, &text, &size);
            return;
        }
        function(call.Arg(0), count, strings.data(), sizes.data());
    });
    registry.Add("glCompileShader", [state](HleCall& call) {
        static const auto function = Gl<void (*)(unsigned int)>("glCompileShader");
        if (function != nullptr) function(call.Arg(0));
        const std::lock_guard lock(state->mutex);
        const auto found = state->shader_initialisers.find(call.Arg(0));
        if (found != state->shader_initialisers.end()) {
            found->second.compiled = found->second.source;
        }
    });
    registry.Add("glReleaseShaderCompiler", [](HleCall&) {
        static const auto function = Gl<void (*)(void)>("glReleaseShaderCompiler");
        if (function != nullptr) function();
    });
    registry.Add("glShaderBinary", [](HleCall& call) {
        static const auto function =
            Gl<void (*)(int, const unsigned int*, unsigned int, const void*, int)>("glShaderBinary");
        if (function == nullptr) {
            return;
        }
        const int count = static_cast<int>(call.Arg(0));
        const int binary_length = static_cast<int>(call.Arg(4));
        if (count < 0 || count > 4096 || binary_length < 0) {
            return;
        }
        const std::size_t names_length = static_cast<std::size_t>(count) * sizeof(unsigned int);
        const Buffer names = GuestBuffer(call, call.Arg(1), names_length);
        const Buffer binary =
            GuestBuffer(call, call.Arg(3), static_cast<std::size_t>(binary_length));
        if (!RequireArray("glShaderBinary", call.Arg(1), names, names_length, count) ||
            !CheckBuffer("glShaderBinary", call.Arg(3), binary,
                         static_cast<std::size_t>(binary_length))) {
            return;
        }
        function(count, static_cast<const unsigned int*>(names.bytes), call.Arg(2), binary.bytes,
                 binary_length);
    });
    registry.Add("glAttachShader", [](HleCall& call) {
        static const auto function =
            Gl<void (*)(unsigned int, unsigned int)>("glAttachShader");
        if (function != nullptr) function(call.Arg(0), call.Arg(1));
    });
    registry.Add("glDetachShader", [](HleCall& call) {
        static const auto function =
            Gl<void (*)(unsigned int, unsigned int)>("glDetachShader");
        if (function != nullptr) function(call.Arg(0), call.Arg(1));
    });
    registry.Add("glLinkProgram", [state](HleCall& call) {
        static const auto function = Gl<void (*)(unsigned int)>("glLinkProgram");
        if (function == nullptr) return;
        const std::vector<UniformInitialiser> values = ProgramInitialisers(*state, call.Arg(0));
        function(call.Arg(0));
        if (!values.empty()) {
            SetProgramInitialisers(call.Arg(0), values);
        }
    });
    registry.Add("glValidateProgram", [](HleCall& call) {
        static const auto function = Gl<void (*)(unsigned int)>("glValidateProgram");
        if (function != nullptr) function(call.Arg(0));
    });
    registry.Add("glUseProgram", [](HleCall& call) {
        static const auto function = Gl<void (*)(unsigned int)>("glUseProgram");
        if (function != nullptr) function(call.Arg(0));
    });
    registry.Add("glDeleteShader", [](HleCall& call) {
        static const auto function = Gl<void (*)(unsigned int)>("glDeleteShader");
        if (function != nullptr) function(call.Arg(0));
    });
    registry.Add("glDeleteProgram", [](HleCall& call) {
        static const auto function = Gl<void (*)(unsigned int)>("glDeleteProgram");
        if (function != nullptr) function(call.Arg(0));
    });
    // A shader that fails to compile or link is deleted and the engine silently
    // drops the feature, so the reason has to be read out of the driver while
    // the object still exists.
    registry.Add("glGetShaderiv", [](HleCall& call) {
        static const auto function =
            Gl<void (*)(unsigned int, unsigned int, int*)>("glGetShaderiv");
        if (function == nullptr) {
            return;
        }
        int* out = reinterpret_cast<int*>(call.Mapped(call.Arg(2), sizeof(int)));
        if (out == nullptr) {
            RejectBuffer("glGetShaderiv", call.Arg(2), sizeof(int));
            return;
        }
        const unsigned int shader = call.Arg(0);
        const unsigned int name = call.Arg(1);
        if (MissingObject(call, shader, "glGetShaderiv")) {
            *out = 0;
            return;
        }
        function(shader, name, out);
        if (name != 0x8b81 /* GL_COMPILE_STATUS */ || *out != 0) {
            return;
        }
        static std::atomic<unsigned> reported{0};
        if (reported.fetch_add(1, std::memory_order_relaxed) >= 8) {
            return;
        }
        char log[1024] = {};
        int written = 0;
        static const auto info_log =
            Gl<void (*)(unsigned int, int, int*, char*)>("glGetShaderInfoLog");
        if (info_log != nullptr) {
            info_log(shader, static_cast<int>(sizeof(log)), &written, log);
        }
        ARMBAT_LOG_WARN("Armbat", "gles: shader %u failed: %s", shader, log);
        int length = 0;
        function(shader, 0x8b84 /* GL_INFO_LOG_LENGTH */, &length);
        int source_length = 0;
        function(shader, 0x8b88 /* GL_SHADER_SOURCE_LENGTH */, &source_length);
        if (source_length > 0 && source_length < (1 << 20)) {
            std::string source(static_cast<std::size_t>(source_length), '\0');
            int copied = 0;
            static const auto get_source =
                Gl<void (*)(unsigned int, int, int*, char*)>("glGetShaderSource");
            if (get_source != nullptr) {
                get_source(shader, source_length, &copied, source.data());
            }
            ARMBAT_LOG_WARN("Armbat",
                                "gles: shader %u source is %d chars, %s", shader, copied,
                                source.find("#include") == std::string::npos
                                    ? "no include directive reached the driver"
                                    : "include directives were not inlined");
            std::size_t start = 0;
            unsigned line_number = 1;
            while (start < source.size() && line_number <= 400) {
                std::size_t end = source.find('\n', start);
                if (end == std::string::npos) {
                    end = source.size();
                }
                const std::string line = source.substr(start, end - start);
                if (!line.empty()) {
                    ARMBAT_LOG_WARN("Armbat", "gles: %3u | %s",
                                        line_number, line.c_str());
                }
                start = end + 1;
                ++line_number;
            }
        }
    });
    registry.Add("glGetProgramiv", [](HleCall& call) {
        static const auto function =
            Gl<void (*)(unsigned int, unsigned int, int*)>("glGetProgramiv");
        if (function == nullptr) {
            return;
        }
        // GL_COMPUTE_WORK_GROUP_SIZE answers three ints, every other pname one.
        const std::size_t out_length = (call.Arg(1) == 0x8267 ? 3 : 1) * sizeof(int);
        int* out = reinterpret_cast<int*>(call.Mapped(call.Arg(2), out_length));
        if (out == nullptr) {
            RejectBuffer("glGetProgramiv", call.Arg(2), out_length);
            return;
        }
        const unsigned int program = call.Arg(0);
        const unsigned int name = call.Arg(1);
        if (MissingObject(call, program, "glGetProgramiv")) {
            *out = 0;
            return;
        }
        function(program, name, out);
        if (name == 0x8b86 /* GL_ACTIVE_UNIFORMS */ || name == 0x8b89 /* GL_ACTIVE_ATTRIBUTES */
            || program == 0) {
            static std::atomic<unsigned> counted{0};
            if (counted.fetch_add(1, std::memory_order_relaxed) < 24) {
                ARMBAT_LOG_DEBUG("Armbat",
                                    "gles: programiv program=%u name=0x%x -> %d", program, name, *out);
            }
        }
        if (name != 0x8b82 /* GL_LINK_STATUS */ || *out != 0) {
            return;
        }
        static std::atomic<unsigned> reported{0};
        if (reported.fetch_add(1, std::memory_order_relaxed) >= 8) {
            return;
        }
        char log[1024] = {};
        int written = 0;
        static const auto info_log =
            Gl<void (*)(unsigned int, int, int*, char*)>("glGetProgramInfoLog");
        if (info_log != nullptr) {
            info_log(program, static_cast<int>(sizeof(log)), &written, log);
        }
        ARMBAT_LOG_WARN("Armbat", "gles: program %u failed: %s", program, log);
        unsigned int shaders[8] = {};
        int attached = 0;
        static const auto get_attached =
            Gl<void (*)(unsigned int, int, int*, unsigned int*)>("glGetAttachedShaders");
        if (get_attached != nullptr) {
            get_attached(program, 8, &attached, shaders);
        }
        static const auto shader_info =
            Gl<void (*)(unsigned int, int, int*, char*)>("glGetShaderInfoLog");
        for (int i = 0; i < attached && i < 8; ++i) {
            char text[1024] = {};
            int size = 0;
            if (shader_info != nullptr) {
                shader_info(shaders[i], static_cast<int>(sizeof(text)), &size, text);
            }
            ARMBAT_LOG_WARN("Armbat", "gles: program %u shader %u: %s",
                                program, shaders[i], text);
        }
    });
    registry.Add("glGetShaderInfoLog", [](HleCall& call) {
        static const auto function =
            Gl<void (*)(unsigned int, int, int*, char*)>("glGetShaderInfoLog");
        if (function == nullptr) {
            return;
        }
        const int size = static_cast<int>(call.Arg(1));
        if (size < 0) {
            return;
        }
        int* length = call.Arg(2) != 0 ? reinterpret_cast<int*>(call.Mapped(call.Arg(2), sizeof(int)))
                                       : nullptr;
        const Buffer log = GuestBuffer(call, call.Arg(3), static_cast<std::size_t>(size));
        if ((call.Arg(2) != 0 && length == nullptr) ||
            !CheckBuffer("glGetShaderInfoLog", call.Arg(3), log, static_cast<std::size_t>(size))) {
            return;
        }
        function(call.Arg(0), size, length, static_cast<char*>(log.bytes));
    });
    registry.Add("glGetProgramInfoLog", [](HleCall& call) {
        static const auto function =
            Gl<void (*)(unsigned int, int, int*, char*)>("glGetProgramInfoLog");
        if (function == nullptr) {
            return;
        }
        const int size = static_cast<int>(call.Arg(1));
        if (size < 0) {
            return;
        }
        int* length = call.Arg(2) != 0 ? reinterpret_cast<int*>(call.Mapped(call.Arg(2), sizeof(int)))
                                       : nullptr;
        const Buffer log = GuestBuffer(call, call.Arg(3), static_cast<std::size_t>(size));
        if ((call.Arg(2) != 0 && length == nullptr) ||
            !CheckBuffer("glGetProgramInfoLog", call.Arg(3), log, static_cast<std::size_t>(size))) {
            return;
        }
        function(call.Arg(0), size, length, static_cast<char*>(log.bytes));
    });
    registry.Add("glGetShaderSource", [](HleCall& call) {
        static const auto function =
            Gl<void (*)(unsigned int, int, int*, char*)>("glGetShaderSource");
        if (function == nullptr) {
            return;
        }
        const int size = static_cast<int>(call.Arg(1));
        if (size < 0) {
            return;
        }
        int* length = call.Arg(2) != 0 ? reinterpret_cast<int*>(call.Mapped(call.Arg(2), sizeof(int)))
                                       : nullptr;
        const Buffer source = GuestBuffer(call, call.Arg(3), static_cast<std::size_t>(size));
        if ((call.Arg(2) != 0 && length == nullptr) ||
            !CheckBuffer("glGetShaderSource", call.Arg(3), source, static_cast<std::size_t>(size))) {
            return;
        }
        function(call.Arg(0), size, length, static_cast<char*>(source.bytes));
    });
    registry.Add("glGetAttachedShaders", [](HleCall& call) {
        static const auto function =
            Gl<void (*)(unsigned int, int, int*, unsigned int*)>("glGetAttachedShaders");
        if (function == nullptr) {
            return;
        }
        const int max_count = static_cast<int>(call.Arg(1));
        if (max_count < 0 || max_count > 65536) {
            return;
        }
        int* count = call.Arg(2) != 0 ? reinterpret_cast<int*>(call.Mapped(call.Arg(2), sizeof(int)))
                                      : nullptr;
        const std::size_t length =
            static_cast<std::size_t>(max_count) * sizeof(unsigned int);
        const Buffer shaders = GuestBuffer(call, call.Arg(3), length);
        if ((call.Arg(2) != 0 && count == nullptr) ||
            !RequireArray("glGetAttachedShaders", call.Arg(3), shaders, length, max_count)) {
            return;
        }
        function(call.Arg(0), max_count, count,
                 static_cast<unsigned int*>(shaders.bytes));
    });
    registry.Add("glGetAttribLocation", [](HleCall& call) {
        static const auto function =
            Gl<int (*)(unsigned int, const char*)>("glGetAttribLocation");
        if (function == nullptr) {
            call.Return(0xffffffffu);
            return;
        }
        std::string name;
        if (!call.ReadCString(call.Arg(1), name, 1024)) {
            call.Return(0xffffffffu);
            return;
        }
        call.Return(static_cast<std::uint32_t>(function(call.Arg(0), name.c_str())));
    });
    registry.Add("glGetUniformLocation", [](HleCall& call) {
        static const auto function =
            Gl<int (*)(unsigned int, const char*)>("glGetUniformLocation");
        if (function == nullptr) {
            call.Return(0xffffffffu);
            return;
        }
        std::string name;
        if (!call.ReadCString(call.Arg(1), name, 1024)) {
            call.Return(0xffffffffu);
            return;
        }
        if (MissingObject(call, call.Arg(0), "glGetUniformLocation")) {
            call.Return(0xffffffffu);
            return;
        }
        call.Return(static_cast<std::uint32_t>(function(call.Arg(0), name.c_str())));
    });
    registry.Add("glBindAttribLocation", [](HleCall& call) {
        static const auto function =
            Gl<void (*)(unsigned int, unsigned int, const char*)>("glBindAttribLocation");
        if (function == nullptr) {
            return;
        }
        std::string name;
        if (!call.ReadCString(call.Arg(2), name, 1024)) {
            return;
        }
        function(call.Arg(0), call.Arg(1), name.c_str());
    });
    registry.Add("glGetActiveAttrib", [](HleCall& call) {
        static const auto function =
            Gl<void (*)(unsigned int, unsigned int, int, int*, int*, unsigned int*, char*)>(
                "glGetActiveAttrib");
        if (function == nullptr) {
            return;
        }
        const int size = static_cast<int>(call.Arg(2));
        if (size < 0) {
            return;
        }
        int* length = call.Arg(3) != 0 ? reinterpret_cast<int*>(call.Mapped(call.Arg(3), sizeof(int)))
                                       : nullptr;
        int* components =
            call.Arg(4) != 0 ? reinterpret_cast<int*>(call.Mapped(call.Arg(4), sizeof(int))) : nullptr;
        unsigned int* type =
            call.Arg(5) != 0
                ? reinterpret_cast<unsigned int*>(call.Mapped(call.Arg(5), sizeof(unsigned int)))
                : nullptr;
        const Buffer name = GuestBuffer(call, call.Arg(6), static_cast<std::size_t>(size));
        if ((call.Arg(3) != 0 && length == nullptr) ||
            (call.Arg(4) != 0 && components == nullptr) ||
            (call.Arg(5) != 0 && type == nullptr) ||
            !CheckBuffer("glGetActiveAttrib", call.Arg(6), name, static_cast<std::size_t>(size))) {
            return;
        }
        if (MissingObject(call, call.Arg(0), "glGetActiveAttrib")) {
            if (length != nullptr) *length = 0;
            if (components != nullptr) *components = 0;
            if (type != nullptr) *type = 0;
            if (name.bytes != nullptr) static_cast<char*>(name.bytes)[0] = '\0';
            return;
        }
        function(call.Arg(0), call.Arg(1), size, length, components, type,
                 static_cast<char*>(name.bytes));
    });
    registry.Add("glGetActiveUniform", [](HleCall& call) {
        static const auto function =
            Gl<void (*)(unsigned int, unsigned int, int, int*, int*, unsigned int*, char*)>(
                "glGetActiveUniform");
        if (function == nullptr) {
            return;
        }
        const int size = static_cast<int>(call.Arg(2));
        if (size < 0) {
            return;
        }
        int* length = call.Arg(3) != 0 ? reinterpret_cast<int*>(call.Mapped(call.Arg(3), sizeof(int)))
                                       : nullptr;
        int* components =
            call.Arg(4) != 0 ? reinterpret_cast<int*>(call.Mapped(call.Arg(4), sizeof(int))) : nullptr;
        unsigned int* type =
            call.Arg(5) != 0
                ? reinterpret_cast<unsigned int*>(call.Mapped(call.Arg(5), sizeof(unsigned int)))
                : nullptr;
        const Buffer name = GuestBuffer(call, call.Arg(6), static_cast<std::size_t>(size));
        if ((call.Arg(3) != 0 && length == nullptr) ||
            (call.Arg(4) != 0 && components == nullptr) ||
            (call.Arg(5) != 0 && type == nullptr) ||
            !CheckBuffer("glGetActiveUniform", call.Arg(6), name, static_cast<std::size_t>(size))) {
            return;
        }
        if (MissingObject(call, call.Arg(0), "glGetActiveUniform")) {
            if (length != nullptr) *length = 0;
            if (components != nullptr) *components = 0;
            if (type != nullptr) *type = 0;
            if (name.bytes != nullptr) static_cast<char*>(name.bytes)[0] = '\0';
            return;
        }
        function(call.Arg(0), call.Arg(1), size, length, components, type,
                 static_cast<char*>(name.bytes));
        // A render thread was seen re-entering this call and glGetUniformLocation
        // in a tight loop, which is what an enumeration with a bogus bound looks
        // like. Log the start of every enumeration as well as the first few
        // calls, so the beginning of such a loop is not invisible.
        static std::atomic<unsigned> seen{0};
        const unsigned count = seen.fetch_add(1, std::memory_order_relaxed);
        if (count < 8 || call.Arg(1) == 0 || count % (1u << 20) == 0) {
            ARMBAT_LOG_DEBUG("Armbat",
                                "gles: getActiveUniform #%u program=%u index=%u name='%s' length=%d",
                                count, call.Arg(0), call.Arg(1),
                                static_cast<const char*>(name.bytes),
                                length != nullptr ? *length : -1);
        }
    });
    registry.Add("glIsProgram", [](HleCall& call) {
        static const auto function = Gl<unsigned char (*)(unsigned int)>("glIsProgram");
        call.Return(function != nullptr ? function(call.Arg(0)) : 0);
    });
    registry.Add("glIsShader", [](HleCall& call) {
        static const auto function = Gl<unsigned char (*)(unsigned int)>("glIsShader");
        call.Return(function != nullptr ? function(call.Arg(0)) : 0);
    });

    // ---- vertex attributes and drawing -------------------------------------

    registry.Add("glVertexAttribPointer", [state](HleCall& call) {
        static const auto function =
            Gl<void (*)(unsigned int, int, unsigned int, unsigned char, int, const void*)>(
                "glVertexAttribPointer");
        if (function == nullptr) {
            return;
        }
        std::uint32_t buffer = 0;
        {
            const std::lock_guard lock(state->mutex);
            buffer = state->array_buffer;
        }
        bool ok = true;
        void* pointer =
            OffsetOrPointer(call, call.Arg(5), buffer, 1, "glVertexAttribPointer", &ok);
        if (!ok) {
            return;
        }
        function(call.Arg(0), static_cast<int>(call.Arg(1)), call.Arg(2),
                 static_cast<unsigned char>(call.Arg(3)), static_cast<int>(call.Arg(4)), pointer);
    });
    registry.Add("glEnableVertexAttribArray", [](HleCall& call) {
        static const auto function =
            Gl<void (*)(unsigned int)>("glEnableVertexAttribArray");
        if (function != nullptr) function(call.Arg(0));
    });
    registry.Add("glDisableVertexAttribArray", [](HleCall& call) {
        static const auto function =
            Gl<void (*)(unsigned int)>("glDisableVertexAttribArray");
        if (function != nullptr) function(call.Arg(0));
    });
    registry.Add("glVertexAttrib1f", [](HleCall& call) {
        static const auto function = Gl<void (*)(unsigned int, float)>("glVertexAttrib1f");
        if (function != nullptr) function(call.Arg(0), FloatArg(call, 1));
    });
    registry.Add("glVertexAttrib2f", [](HleCall& call) {
        static const auto function =
            Gl<void (*)(unsigned int, float, float)>("glVertexAttrib2f");
        if (function != nullptr) function(call.Arg(0), FloatArg(call, 1), FloatArg(call, 2));
    });
    registry.Add("glVertexAttrib3f", [](HleCall& call) {
        static const auto function =
            Gl<void (*)(unsigned int, float, float, float)>("glVertexAttrib3f");
        if (function != nullptr) {
            function(call.Arg(0), FloatArg(call, 1), FloatArg(call, 2), FloatArg(call, 3));
        }
    });
    registry.Add("glVertexAttrib4f", [](HleCall& call) {
        static const auto function =
            Gl<void (*)(unsigned int, float, float, float, float)>("glVertexAttrib4f");
        if (function != nullptr) {
            function(call.Arg(0), FloatArg(call, 1), FloatArg(call, 2), FloatArg(call, 3),
                     FloatArg(call, 4));
        }
    });
    registry.Add("glVertexAttrib1fv", [](HleCall& call) {
        static const auto function =
            Gl<void (*)(unsigned int, const float*)>("glVertexAttrib1fv");
        if (function == nullptr) {
            return;
        }
        const Buffer values = GuestBuffer(call, call.Arg(1), 4);
        if (!CheckBuffer("glVertexAttrib1fv", call.Arg(1), values, 4)) {
            return;
        }
        function(call.Arg(0), static_cast<const float*>(values.bytes));
    });
    registry.Add("glVertexAttrib2fv", [](HleCall& call) {
        static const auto function =
            Gl<void (*)(unsigned int, const float*)>("glVertexAttrib2fv");
        if (function == nullptr) {
            return;
        }
        const Buffer values = GuestBuffer(call, call.Arg(1), 8);
        if (!CheckBuffer("glVertexAttrib2fv", call.Arg(1), values, 8)) {
            return;
        }
        function(call.Arg(0), static_cast<const float*>(values.bytes));
    });
    registry.Add("glVertexAttrib3fv", [](HleCall& call) {
        static const auto function =
            Gl<void (*)(unsigned int, const float*)>("glVertexAttrib3fv");
        if (function == nullptr) {
            return;
        }
        const Buffer values = GuestBuffer(call, call.Arg(1), 12);
        if (!CheckBuffer("glVertexAttrib3fv", call.Arg(1), values, 12)) {
            return;
        }
        function(call.Arg(0), static_cast<const float*>(values.bytes));
    });
    registry.Add("glVertexAttrib4fv", [](HleCall& call) {
        static const auto function =
            Gl<void (*)(unsigned int, const float*)>("glVertexAttrib4fv");
        if (function == nullptr) {
            return;
        }
        const Buffer values = GuestBuffer(call, call.Arg(1), 16);
        if (!CheckBuffer("glVertexAttrib4fv", call.Arg(1), values, 16)) {
            return;
        }
        function(call.Arg(0), static_cast<const float*>(values.bytes));
    });
    registry.Add("glGetVertexAttribfv", [](HleCall& call) {
        static const auto function =
            Gl<void (*)(unsigned int, unsigned int, float*)>("glGetVertexAttribfv");
        if (function == nullptr) {
            return;
        }
        float* out = reinterpret_cast<float*>(call.Mapped(call.Arg(2), 16));
        if (out == nullptr) {
            RejectBuffer("glGetVertexAttribfv", call.Arg(2), 16);
            return;
        }
        function(call.Arg(0), call.Arg(1), out);
    });
    registry.Add("glGetVertexAttribiv", [](HleCall& call) {
        static const auto function =
            Gl<void (*)(unsigned int, unsigned int, int*)>("glGetVertexAttribiv");
        if (function == nullptr) {
            return;
        }
        int* out = reinterpret_cast<int*>(call.Mapped(call.Arg(2), 16));
        if (out == nullptr) {
            RejectBuffer("glGetVertexAttribiv", call.Arg(2), 16);
            return;
        }
        function(call.Arg(0), call.Arg(1), out);
    });
    registry.Add("glGetVertexAttribPointerv", [&registry, state](HleCall& call) {
        static const auto function =
            Gl<void (*)(unsigned int, unsigned int, void**)>("glGetVertexAttribPointerv");
        if (function == nullptr) {
            return;
        }
        std::uint32_t* out = reinterpret_cast<std::uint32_t*>(call.Mapped(call.Arg(2), 4));
        if (out == nullptr) {
            RejectBuffer("glGetVertexAttribPointerv", call.Arg(2), 4);
            return;
        }
        // The host stores a 64-bit pointer here; the guest cell is 32 bits. With
        // a buffer bound the value is an offset and passes through unchanged,
        // otherwise it is an arena address and has to be rebased.
        void* host = nullptr;
        function(call.Arg(0), call.Arg(1), &host);
        std::uint32_t value = 0;
        if (host != nullptr) {
            // Throwback32: the buffer this attribute was specified with
            // (GL_VERTEX_ATTRIB_ARRAY_BUFFER_BINDING), not whatever
            // GL_ARRAY_BUFFER holds now.
            static const auto get_attrib =
                Gl<void (*)(unsigned int, unsigned int, int*)>("glGetVertexAttribiv");
            int buffer = 0;
            if (get_attrib != nullptr) {
                get_attrib(call.Arg(0), 0x889f, &buffer);
            }
            if (buffer != 0) {
                value = static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(host));
            } else {
                value = GuestAddress(registry.Arena(), host);
            }
        }
        const std::uint32_t cell = call.Arg(2);
        call.CopyOut(cell, &value, sizeof(value));
    });
    registry.Add("glDrawArrays", [](HleCall& call) {
        static const auto function =
            Gl<void (*)(unsigned int, int, int)>("glDrawArrays");
        if (function == nullptr) {
            return;
        }
        const int first = static_cast<int>(call.Arg(1));
        const int count = static_cast<int>(call.Arg(2));
        if (first < 0 || count < 0) {
            return;
        }
        function(call.Arg(0), first, count);
    });
    registry.Add("glDrawElements", [state](HleCall& call) {
        static const auto function =
            Gl<void (*)(unsigned int, int, unsigned int, const void*)>("glDrawElements");
        if (function == nullptr) {
            return;
        }
        const int count = static_cast<int>(call.Arg(1));
        if (count < 0) {
            return;
        }
        std::uint32_t buffer = 0;
        {
            const std::lock_guard lock(state->mutex);
            buffer = state->element_buffer;
        }
        const std::size_t index_size = IndexSize(call.Arg(2));
        const std::size_t length =
            index_size != 0 ? static_cast<std::size_t>(count) * index_size : 1;
        bool ok = true;
        void* indices = OffsetOrPointer(call, call.Arg(3), buffer, length, "glDrawElements", &ok);
        if (!ok) {
            return;
        }
        function(call.Arg(0), count, call.Arg(2), indices);
    });

    // ---- fixed-function pipeline (GLES 1.x) --------------------------------
    //
    // The guest may ask EGL for a 1.x context; such an engine draws with client
    // arrays and the fixed-function matrix stack instead of shaders. Those
    // entry points exist only in libGLESv1_CM, and their pointer arguments are
    // guest addresses. Leaving them unresolved does not fail loudly: the array
    // stays unset in the driver, and the first glDrawElements reads the vertex
    // array through a null pointer and takes the host process down inside the
    // driver.
    registry.Add("glEnableClientState", [](HleCall& call) {
        static const auto function = Gl1<void (*)(unsigned int)>("glEnableClientState");
        if (function != nullptr) {
            function(call.Arg(0));
        }
    });
    registry.Add("glDisableClientState", [](HleCall& call) {
        static const auto function = Gl1<void (*)(unsigned int)>("glDisableClientState");
        if (function != nullptr) {
            function(call.Arg(0));
        }
    });
    registry.Add("glVertexPointer", [state](HleCall& call) {
        static const auto function =
            Gl1<void (*)(int, unsigned int, int, const void*)>("glVertexPointer");
        if (function == nullptr) {
            return;
        }
        std::uint32_t buffer = 0;
        {
            const std::lock_guard lock(state->mutex);
            buffer = state->array_buffer;
        }
        bool ok = true;
        void* pointer = OffsetOrPointer(call, call.Arg(3), buffer, 1, "glVertexPointer", &ok);
        if (!ok) {
            return;
        }
        function(static_cast<int>(call.Arg(0)), call.Arg(1), static_cast<int>(call.Arg(2)),
                 pointer);
    });
    registry.Add("glColorPointer", [state](HleCall& call) {
        static const auto function =
            Gl1<void (*)(int, unsigned int, int, const void*)>("glColorPointer");
        if (function == nullptr) {
            return;
        }
        std::uint32_t buffer = 0;
        {
            const std::lock_guard lock(state->mutex);
            buffer = state->array_buffer;
        }
        bool ok = true;
        void* pointer = OffsetOrPointer(call, call.Arg(3), buffer, 1, "glColorPointer", &ok);
        if (!ok) {
            return;
        }
        function(static_cast<int>(call.Arg(0)), call.Arg(1), static_cast<int>(call.Arg(2)),
                 pointer);
    });
    registry.Add("glTexCoordPointer", [state](HleCall& call) {
        static const auto function =
            Gl1<void (*)(int, unsigned int, int, const void*)>("glTexCoordPointer");
        if (function == nullptr) {
            return;
        }
        std::uint32_t buffer = 0;
        {
            const std::lock_guard lock(state->mutex);
            buffer = state->array_buffer;
        }
        bool ok = true;
        void* pointer = OffsetOrPointer(call, call.Arg(3), buffer, 1, "glTexCoordPointer", &ok);
        if (!ok) {
            return;
        }
        function(static_cast<int>(call.Arg(0)), call.Arg(1), static_cast<int>(call.Arg(2)),
                 pointer);
    });
    registry.Add("glNormalPointer", [state](HleCall& call) {
        static const auto function =
            Gl1<void (*)(unsigned int, int, const void*)>("glNormalPointer");
        if (function == nullptr) {
            return;
        }
        std::uint32_t buffer = 0;
        {
            const std::lock_guard lock(state->mutex);
            buffer = state->array_buffer;
        }
        bool ok = true;
        void* pointer = OffsetOrPointer(call, call.Arg(2), buffer, 1, "glNormalPointer", &ok);
        if (!ok) {
            return;
        }
        function(call.Arg(0), static_cast<int>(call.Arg(1)), pointer);
    });
    registry.Add("glPointSizePointerOES", [state](HleCall& call) {
        static const auto function =
            Gl1<void (*)(unsigned int, int, const void*)>("glPointSizePointerOES");
        if (function == nullptr) {
            return;
        }
        std::uint32_t buffer = 0;
        {
            const std::lock_guard lock(state->mutex);
            buffer = state->array_buffer;
        }
        bool ok = true;
        void* pointer =
            OffsetOrPointer(call, call.Arg(2), buffer, 1, "glPointSizePointerOES", &ok);
        if (!ok) {
            return;
        }
        function(call.Arg(0), static_cast<int>(call.Arg(1)), pointer);
    });
    // OES_matrix_palette, the skinning path of every GLES1 engine of that era.
    // The Adreno GLES1 driver implements it, but the two pointer setters take
    // guest addresses, so they need the same rebasing as the plain vertex array.
    // Serving them as unknown imports is worse than useless: the array-enabled
    // enum goes through glEnableClientState untouched, so the driver believes
    // the matrix-index array is live while its pointer was never set, and the
    // next draw dereferences it inside the driver and kills the host.
    registry.Add("glMatrixIndexPointerOES", [state](HleCall& call) {
        static const auto function =
            Gl1<void (*)(int, unsigned int, int, const void*)>("glMatrixIndexPointerOES");
        if (function == nullptr) {
            return;
        }
        std::uint32_t buffer = 0;
        {
            const std::lock_guard lock(state->mutex);
            buffer = state->array_buffer;
        }
        bool ok = true;
        void* pointer =
            OffsetOrPointer(call, call.Arg(3), buffer, 1, "glMatrixIndexPointerOES", &ok);
        if (!ok) {
            return;
        }
        function(static_cast<int>(call.Arg(0)), call.Arg(1), static_cast<int>(call.Arg(2)),
                 pointer);
    });
    registry.Add("glWeightPointerOES", [state](HleCall& call) {
        static const auto function =
            Gl1<void (*)(int, unsigned int, int, const void*)>("glWeightPointerOES");
        if (function == nullptr) {
            return;
        }
        std::uint32_t buffer = 0;
        {
            const std::lock_guard lock(state->mutex);
            buffer = state->array_buffer;
        }
        bool ok = true;
        void* pointer = OffsetOrPointer(call, call.Arg(3), buffer, 1, "glWeightPointerOES", &ok);
        if (!ok) {
            return;
        }
        function(static_cast<int>(call.Arg(0)), call.Arg(1), static_cast<int>(call.Arg(2)),
                 pointer);
    });
    registry.Add("glCurrentPaletteMatrixOES", [](HleCall& call) {
        static const auto function = Gl1<void (*)(unsigned int)>("glCurrentPaletteMatrixOES");
        if (function != nullptr) {
            function(call.Arg(0));
        }
    });
    registry.Add("glLoadPaletteFromModelViewMatrixOES", [](HleCall&) {
        static const auto function = Gl1<void (*)()>("glLoadPaletteFromModelViewMatrixOES");
        if (function != nullptr) {
            function();
        }
    });
    registry.Add("glMatrixMode", [](HleCall& call) {
        static const auto function = Gl1<void (*)(unsigned int)>("glMatrixMode");
        if (function != nullptr) {
            function(call.Arg(0));
        }
    });
    registry.Add("glPushMatrix", [](HleCall&) {
        static const auto function = Gl1<void (*)()>("glPushMatrix");
        if (function != nullptr) {
            function();
        }
    });
    registry.Add("glPopMatrix", [](HleCall&) {
        static const auto function = Gl1<void (*)()>("glPopMatrix");
        if (function != nullptr) {
            function();
        }
    });
    registry.Add("glTranslatef", [](HleCall& call) {
        static const auto function = Gl1<void (*)(float, float, float)>("glTranslatef");
        if (function != nullptr) {
            function(FloatArg(call, 0), FloatArg(call, 1), FloatArg(call, 2));
        }
    });
    registry.Add("glRotatef", [](HleCall& call) {
        static const auto function = Gl1<void (*)(float, float, float, float)>("glRotatef");
        if (function != nullptr) {
            function(FloatArg(call, 0), FloatArg(call, 1), FloatArg(call, 2), FloatArg(call, 3));
        }
    });
    registry.Add("glScalef", [](HleCall& call) {
        static const auto function = Gl1<void (*)(float, float, float)>("glScalef");
        if (function != nullptr) {
            function(FloatArg(call, 0), FloatArg(call, 1), FloatArg(call, 2));
        }
    });

    // ---- the rest of the fixed-function state ------------------------------
    //
    // A GLES 1.x engine sets up its pipeline with many small state calls between
    // draws: the projection matrix, the texture environment, fog, the colour of
    // the geometry that follows. An entry point that has no stub is not an error
    // the guest can see -- the platform answers zero and the call vanishes -- so
    // a missing glLoadIdentity/glOrthof pair leaves the projection wherever the
    // previous frame left it and the engine draws its next screen in clip space:
    // the window fills with garbage instead of failing. The whole ES 1.1
    // fixed-function surface is forwarded for that reason.
    registry.Add("glLoadIdentity", [](HleCall&) {
        static const auto function = Gl1<void (*)()>("glLoadIdentity");
        if (function != nullptr) {
            function();
        }
    });
    registry.Add("glLoadMatrixf", [](HleCall& call) {
        static const auto function = Gl1<void (*)(const float*)>("glLoadMatrixf");
        const float* values = ArrayArg<float, 16>(call, call.Arg(0), "glLoadMatrixf");
        if (function != nullptr && values != nullptr) {
            function(values);
        }
    });
    registry.Add("glLoadMatrixx", [](HleCall& call) {
        static const auto function = Gl1<void (*)(const int*)>("glLoadMatrixx");
        const int* values = ArrayArg<int, 16>(call, call.Arg(0), "glLoadMatrixx");
        if (function != nullptr && values != nullptr) {
            function(values);
        }
    });
    registry.Add("glMultMatrixf", [](HleCall& call) {
        static const auto function = Gl1<void (*)(const float*)>("glMultMatrixf");
        const float* values = ArrayArg<float, 16>(call, call.Arg(0), "glMultMatrixf");
        if (function != nullptr && values != nullptr) {
            function(values);
        }
    });
    registry.Add("glMultMatrixx", [](HleCall& call) {
        static const auto function = Gl1<void (*)(const int*)>("glMultMatrixx");
        const int* values = ArrayArg<int, 16>(call, call.Arg(0), "glMultMatrixx");
        if (function != nullptr && values != nullptr) {
            function(values);
        }
    });
    registry.Add("glOrthof", [](HleCall& call) {
        static const auto function =
            Gl1<void (*)(float, float, float, float, float, float)>("glOrthof");
        if (function != nullptr) {
            function(FloatArg(call, 0), FloatArg(call, 1), FloatArg(call, 2), FloatArg(call, 3),
                     FloatArg(call, 4), FloatArg(call, 5));
        }
    });
    registry.Add("glOrthox", [](HleCall& call) {
        static const auto function =
            Gl1<void (*)(int, int, int, int, int, int)>("glOrthox");
        if (function != nullptr) {
            function(static_cast<int>(call.Arg(0)), static_cast<int>(call.Arg(1)),
                     static_cast<int>(call.Arg(2)), static_cast<int>(call.Arg(3)),
                     static_cast<int>(call.Arg(4)), static_cast<int>(call.Arg(5)));
        }
    });
    registry.Add("glFrustumf", [](HleCall& call) {
        static const auto function =
            Gl1<void (*)(float, float, float, float, float, float)>("glFrustumf");
        if (function != nullptr) {
            function(FloatArg(call, 0), FloatArg(call, 1), FloatArg(call, 2), FloatArg(call, 3),
                     FloatArg(call, 4), FloatArg(call, 5));
        }
    });
    registry.Add("glFrustumx", [](HleCall& call) {
        static const auto function =
            Gl1<void (*)(int, int, int, int, int, int)>("glFrustumx");
        if (function != nullptr) {
            function(static_cast<int>(call.Arg(0)), static_cast<int>(call.Arg(1)),
                     static_cast<int>(call.Arg(2)), static_cast<int>(call.Arg(3)),
                     static_cast<int>(call.Arg(4)), static_cast<int>(call.Arg(5)));
        }
    });
    registry.Add("glTranslatex", [](HleCall& call) {
        static const auto function = Gl1<void (*)(int, int, int)>("glTranslatex");
        if (function != nullptr) {
            function(static_cast<int>(call.Arg(0)), static_cast<int>(call.Arg(1)),
                     static_cast<int>(call.Arg(2)));
        }
    });
    registry.Add("glScalex", [](HleCall& call) {
        static const auto function = Gl1<void (*)(int, int, int)>("glScalex");
        if (function != nullptr) {
            function(static_cast<int>(call.Arg(0)), static_cast<int>(call.Arg(1)),
                     static_cast<int>(call.Arg(2)));
        }
    });
    registry.Add("glRotatex", [](HleCall& call) {
        static const auto function = Gl1<void (*)(int, int, int, int)>("glRotatex");
        if (function != nullptr) {
            function(static_cast<int>(call.Arg(0)), static_cast<int>(call.Arg(1)),
                     static_cast<int>(call.Arg(2)), static_cast<int>(call.Arg(3)));
        }
    });
    registry.Add("glColor4f", [](HleCall& call) {
        static const auto function = Gl1<void (*)(float, float, float, float)>("glColor4f");
        if (function != nullptr) {
            function(FloatArg(call, 0), FloatArg(call, 1), FloatArg(call, 2), FloatArg(call, 3));
        }
    });
    registry.Add("glColor4x", [](HleCall& call) {
        static const auto function = Gl1<void (*)(int, int, int, int)>("glColor4x");
        if (function != nullptr) {
            function(static_cast<int>(call.Arg(0)), static_cast<int>(call.Arg(1)),
                     static_cast<int>(call.Arg(2)), static_cast<int>(call.Arg(3)));
        }
    });
    registry.Add("glColor4ub", [](HleCall& call) {
        static const auto function =
            Gl1<void (*)(unsigned char, unsigned char, unsigned char, unsigned char)>(
                "glColor4ub");
        if (function != nullptr) {
            function(static_cast<unsigned char>(call.Arg(0)),
                     static_cast<unsigned char>(call.Arg(1)),
                     static_cast<unsigned char>(call.Arg(2)),
                     static_cast<unsigned char>(call.Arg(3)));
        }
    });
    registry.Add("glNormal3f", [](HleCall& call) {
        static const auto function = Gl1<void (*)(float, float, float)>("glNormal3f");
        if (function != nullptr) {
            function(FloatArg(call, 0), FloatArg(call, 1), FloatArg(call, 2));
        }
    });
    registry.Add("glNormal3x", [](HleCall& call) {
        static const auto function = Gl1<void (*)(int, int, int)>("glNormal3x");
        if (function != nullptr) {
            function(static_cast<int>(call.Arg(0)), static_cast<int>(call.Arg(1)),
                     static_cast<int>(call.Arg(2)));
        }
    });
    registry.Add("glShadeModel", [](HleCall& call) {
        static const auto function = Gl1<void (*)(unsigned int)>("glShadeModel");
        if (function != nullptr) {
            function(call.Arg(0));
        }
    });
    registry.Add("glAlphaFunc", [](HleCall& call) {
        static const auto function = Gl1<void (*)(unsigned int, float)>("glAlphaFunc");
        if (function != nullptr) {
            function(call.Arg(0), FloatArg(call, 1));
        }
    });
    registry.Add("glAlphaFuncx", [](HleCall& call) {
        static const auto function = Gl1<void (*)(unsigned int, int)>("glAlphaFuncx");
        if (function != nullptr) {
            function(call.Arg(0), static_cast<int>(call.Arg(1)));
        }
    });
    registry.Add("glFogf", [](HleCall& call) {
        static const auto function = Gl1<void (*)(unsigned int, float)>("glFogf");
        if (function != nullptr) {
            function(call.Arg(0), FloatArg(call, 1));
        }
    });
    registry.Add("glFogx", [](HleCall& call) {
        static const auto function = Gl1<void (*)(unsigned int, int)>("glFogx");
        if (function != nullptr) {
            function(call.Arg(0), static_cast<int>(call.Arg(1)));
        }
    });
    registry.Add("glFogfv", [](HleCall& call) {
        static const auto function = Gl1<void (*)(unsigned int, const float*)>("glFogfv");
        const float* values = ArrayArg<float, 4>(call, call.Arg(1), "glFogfv");
        if (function != nullptr && values != nullptr) {
            function(call.Arg(0), values);
        }
    });
    registry.Add("glFogxv", [](HleCall& call) {
        static const auto function = Gl1<void (*)(unsigned int, const int*)>("glFogxv");
        const int* values = ArrayArg<int, 4>(call, call.Arg(1), "glFogxv");
        if (function != nullptr && values != nullptr) {
            function(call.Arg(0), values);
        }
    });
    registry.Add("glLightModelf", [](HleCall& call) {
        static const auto function = Gl1<void (*)(unsigned int, float)>("glLightModelf");
        if (function != nullptr) {
            function(call.Arg(0), FloatArg(call, 1));
        }
    });
    registry.Add("glLightModelx", [](HleCall& call) {
        static const auto function = Gl1<void (*)(unsigned int, int)>("glLightModelx");
        if (function != nullptr) {
            function(call.Arg(0), static_cast<int>(call.Arg(1)));
        }
    });
    registry.Add("glLightModelfv", [](HleCall& call) {
        static const auto function = Gl1<void (*)(unsigned int, const float*)>("glLightModelfv");
        const float* values = ArrayArg<float, 4>(call, call.Arg(1), "glLightModelfv");
        if (function != nullptr && values != nullptr) {
            function(call.Arg(0), values);
        }
    });
    registry.Add("glLightModelxv", [](HleCall& call) {
        static const auto function = Gl1<void (*)(unsigned int, const int*)>("glLightModelxv");
        const int* values = ArrayArg<int, 4>(call, call.Arg(1), "glLightModelxv");
        if (function != nullptr && values != nullptr) {
            function(call.Arg(0), values);
        }
    });
    registry.Add("glLightf", [](HleCall& call) {
        static const auto function = Gl1<void (*)(unsigned int, unsigned int, float)>("glLightf");
        if (function != nullptr) {
            function(call.Arg(0), call.Arg(1), FloatArg(call, 2));
        }
    });
    registry.Add("glLightx", [](HleCall& call) {
        static const auto function = Gl1<void (*)(unsigned int, unsigned int, int)>("glLightx");
        if (function != nullptr) {
            function(call.Arg(0), call.Arg(1), static_cast<int>(call.Arg(2)));
        }
    });
    registry.Add("glLightfv", [](HleCall& call) {
        static const auto function =
            Gl1<void (*)(unsigned int, unsigned int, const float*)>("glLightfv");
        const float* values = ArrayArg<float, 4>(call, call.Arg(2), "glLightfv");
        if (function != nullptr && values != nullptr) {
            function(call.Arg(0), call.Arg(1), values);
        }
    });
    registry.Add("glLightxv", [](HleCall& call) {
        static const auto function =
            Gl1<void (*)(unsigned int, unsigned int, const int*)>("glLightxv");
        const int* values = ArrayArg<int, 4>(call, call.Arg(2), "glLightxv");
        if (function != nullptr && values != nullptr) {
            function(call.Arg(0), call.Arg(1), values);
        }
    });
    registry.Add("glMaterialf", [](HleCall& call) {
        static const auto function =
            Gl1<void (*)(unsigned int, unsigned int, float)>("glMaterialf");
        if (function != nullptr) {
            function(call.Arg(0), call.Arg(1), FloatArg(call, 2));
        }
    });
    registry.Add("glMaterialx", [](HleCall& call) {
        static const auto function =
            Gl1<void (*)(unsigned int, unsigned int, int)>("glMaterialx");
        if (function != nullptr) {
            function(call.Arg(0), call.Arg(1), static_cast<int>(call.Arg(2)));
        }
    });
    registry.Add("glMaterialfv", [](HleCall& call) {
        static const auto function =
            Gl1<void (*)(unsigned int, unsigned int, const float*)>("glMaterialfv");
        const float* values = ArrayArg<float, 4>(call, call.Arg(2), "glMaterialfv");
        if (function != nullptr && values != nullptr) {
            function(call.Arg(0), call.Arg(1), values);
        }
    });
    registry.Add("glMaterialxv", [](HleCall& call) {
        static const auto function =
            Gl1<void (*)(unsigned int, unsigned int, const int*)>("glMaterialxv");
        const int* values = ArrayArg<int, 4>(call, call.Arg(2), "glMaterialxv");
        if (function != nullptr && values != nullptr) {
            function(call.Arg(0), call.Arg(1), values);
        }
    });
    registry.Add("glTexEnvi", [](HleCall& call) {
        static const auto function =
            Gl1<void (*)(unsigned int, unsigned int, int)>("glTexEnvi");
        if (function != nullptr) {
            function(call.Arg(0), call.Arg(1), static_cast<int>(call.Arg(2)));
        }
    });
    registry.Add("glTexEnvf", [](HleCall& call) {
        static const auto function =
            Gl1<void (*)(unsigned int, unsigned int, float)>("glTexEnvf");
        if (function != nullptr) {
            function(call.Arg(0), call.Arg(1), FloatArg(call, 2));
        }
    });
    registry.Add("glTexEnvx", [](HleCall& call) {
        static const auto function =
            Gl1<void (*)(unsigned int, unsigned int, int)>("glTexEnvx");
        if (function != nullptr) {
            function(call.Arg(0), call.Arg(1), static_cast<int>(call.Arg(2)));
        }
    });
    registry.Add("glTexEnvfv", [](HleCall& call) {
        static const auto function =
            Gl1<void (*)(unsigned int, unsigned int, const float*)>("glTexEnvfv");
        const float* values = ArrayArg<float, 4>(call, call.Arg(2), "glTexEnvfv");
        if (function != nullptr && values != nullptr) {
            function(call.Arg(0), call.Arg(1), values);
        }
    });
    registry.Add("glTexEnvxv", [](HleCall& call) {
        static const auto function =
            Gl1<void (*)(unsigned int, unsigned int, const int*)>("glTexEnvxv");
        const int* values = ArrayArg<int, 4>(call, call.Arg(2), "glTexEnvxv");
        if (function != nullptr && values != nullptr) {
            function(call.Arg(0), call.Arg(1), values);
        }
    });
    registry.Add("glTexGeni", [](HleCall& call) {
        static const auto function =
            Gl1<void (*)(unsigned int, unsigned int, int)>("glTexGeni");
        if (function != nullptr) {
            function(call.Arg(0), call.Arg(1), static_cast<int>(call.Arg(2)));
        }
    });
    registry.Add("glTexGenf", [](HleCall& call) {
        static const auto function =
            Gl1<void (*)(unsigned int, unsigned int, float)>("glTexGenf");
        if (function != nullptr) {
            function(call.Arg(0), call.Arg(1), FloatArg(call, 2));
        }
    });
    registry.Add("glTexGenx", [](HleCall& call) {
        static const auto function =
            Gl1<void (*)(unsigned int, unsigned int, int)>("glTexGenx");
        if (function != nullptr) {
            function(call.Arg(0), call.Arg(1), static_cast<int>(call.Arg(2)));
        }
    });
    registry.Add("glTexGenfv", [](HleCall& call) {
        static const auto function =
            Gl1<void (*)(unsigned int, unsigned int, const float*)>("glTexGenfv");
        const float* values = ArrayArg<float, 4>(call, call.Arg(2), "glTexGenfv");
        if (function != nullptr && values != nullptr) {
            function(call.Arg(0), call.Arg(1), values);
        }
    });
    registry.Add("glTexGenxv", [](HleCall& call) {
        static const auto function =
            Gl1<void (*)(unsigned int, unsigned int, const int*)>("glTexGenxv");
        const int* values = ArrayArg<int, 4>(call, call.Arg(2), "glTexGenxv");
        if (function != nullptr && values != nullptr) {
            function(call.Arg(0), call.Arg(1), values);
        }
    });
    registry.Add("glClientActiveTexture", [](HleCall& call) {
        static const auto function = Gl1<void (*)(unsigned int)>("glClientActiveTexture");
        if (function != nullptr) {
            function(call.Arg(0));
        }
    });
    registry.Add("glPointSize", [](HleCall& call) {
        static const auto function = Gl1<void (*)(float)>("glPointSize");
        if (function != nullptr) {
            function(FloatArg(call, 0));
        }
    });
    registry.Add("glPointParameterf", [](HleCall& call) {
        static const auto function = Gl1<void (*)(unsigned int, float)>("glPointParameterf");
        if (function != nullptr) {
            function(call.Arg(0), FloatArg(call, 1));
        }
    });
    registry.Add("glPointParameterfv", [](HleCall& call) {
        static const auto function =
            Gl1<void (*)(unsigned int, const float*)>("glPointParameterfv");
        const float* values = ArrayArg<float, 4>(call, call.Arg(1), "glPointParameterfv");
        if (function != nullptr && values != nullptr) {
            function(call.Arg(0), values);
        }
    });
    registry.Add("glClipPlanef", [](HleCall& call) {
        static const auto function = Gl1<void (*)(unsigned int, const float*)>("glClipPlanef");
        const float* values = ArrayArg<float, 4>(call, call.Arg(1), "glClipPlanef");
        if (function != nullptr && values != nullptr) {
            function(call.Arg(0), values);
        }
    });
    registry.Add("glClipPlanex", [](HleCall& call) {
        static const auto function = Gl1<void (*)(unsigned int, const int*)>("glClipPlanex");
        const int* values = ArrayArg<int, 4>(call, call.Arg(1), "glClipPlanex");
        if (function != nullptr && values != nullptr) {
            function(call.Arg(0), values);
        }
    });
    registry.Add("glDepthRangex", [](HleCall& call) {
        static const auto function = Gl1<void (*)(int, int)>("glDepthRangex");
        if (function != nullptr) {
            function(static_cast<int>(call.Arg(0)), static_cast<int>(call.Arg(1)));
        }
    });
    registry.Add("glClearDepthx", [](HleCall& call) {
        static const auto function = Gl1<void (*)(int)>("glClearDepthx");
        if (function != nullptr) {
            function(static_cast<int>(call.Arg(0)));
        }
    });

    // ---- uniforms ----------------------------------------------------------

    registry.Add("glUniform1i", [](HleCall& call) {
        static const auto function = Gl<void (*)(int, int)>("glUniform1i");
        if (function != nullptr) {
            function(static_cast<int>(call.Arg(0)), static_cast<int>(call.Arg(1)));
        }
    });
    registry.Add("glUniform2i", [](HleCall& call) {
        static const auto function = Gl<void (*)(int, int, int)>("glUniform2i");
        if (function != nullptr) {
            function(static_cast<int>(call.Arg(0)), static_cast<int>(call.Arg(1)),
                     static_cast<int>(call.Arg(2)));
        }
    });
    registry.Add("glUniform3i", [](HleCall& call) {
        static const auto function = Gl<void (*)(int, int, int, int)>("glUniform3i");
        if (function != nullptr) {
            function(static_cast<int>(call.Arg(0)), static_cast<int>(call.Arg(1)),
                     static_cast<int>(call.Arg(2)), static_cast<int>(call.Arg(3)));
        }
    });
    registry.Add("glUniform4i", [](HleCall& call) {
        static const auto function = Gl<void (*)(int, int, int, int, int)>("glUniform4i");
        if (function != nullptr) {
            function(static_cast<int>(call.Arg(0)), static_cast<int>(call.Arg(1)),
                     static_cast<int>(call.Arg(2)), static_cast<int>(call.Arg(3)),
                     static_cast<int>(call.Arg(4)));
        }
    });
    registry.Add("glUniform1f", [](HleCall& call) {
        static const auto function = Gl<void (*)(int, float)>("glUniform1f");
        if (function != nullptr) function(static_cast<int>(call.Arg(0)), FloatArg(call, 1));
    });
    registry.Add("glUniform2f", [](HleCall& call) {
        static const auto function = Gl<void (*)(int, float, float)>("glUniform2f");
        if (function != nullptr) {
            function(static_cast<int>(call.Arg(0)), FloatArg(call, 1), FloatArg(call, 2));
        }
    });
    registry.Add("glUniform3f", [](HleCall& call) {
        static const auto function = Gl<void (*)(int, float, float, float)>("glUniform3f");
        if (function != nullptr) {
            function(static_cast<int>(call.Arg(0)), FloatArg(call, 1), FloatArg(call, 2),
                     FloatArg(call, 3));
        }
    });
    registry.Add("glUniform4f", [](HleCall& call) {
        static const auto function =
            Gl<void (*)(int, float, float, float, float)>("glUniform4f");
        if (function != nullptr) {
            function(static_cast<int>(call.Arg(0)), FloatArg(call, 1), FloatArg(call, 2),
                     FloatArg(call, 3), FloatArg(call, 4));
        }
    });
    // Array uniforms: count is the number of vectors the guest promised, and the
    // driver reads count * components floats.
    const auto uniform_vector = [&registry](const char* name, std::size_t components) {
        using Function = void (*)(int, int, const float*);
        const Function function = Gl<Function>(name);  // resolved once, at registration
        registry.Add(name, [name, function, components](HleCall& call) {
            if (function == nullptr) {
                return;
            }
            const int count = static_cast<int>(call.Arg(1));
            if (count < 0 || count > 65536) {
                return;
            }
            const std::size_t length = static_cast<std::size_t>(count) * components * sizeof(float);
            const Buffer values = GuestBuffer(call, call.Arg(2), length);
            if (!CheckBuffer(name, call.Arg(2), values, length)) {
                return;
            }
            function(static_cast<int>(call.Arg(0)), count,
                     static_cast<const float*>(values.bytes));
        });
    };
    uniform_vector("glUniform1fv", 1);
    uniform_vector("glUniform2fv", 2);
    uniform_vector("glUniform3fv", 3);
    uniform_vector("glUniform4fv", 4);
    const auto uniform_int_vector = [&registry](const char* name, std::size_t components) {
        using Function = void (*)(int, int, const int*);
        const Function function = Gl<Function>(name);  // resolved once, at registration
        registry.Add(name, [name, function, components](HleCall& call) {
            if (function == nullptr) {
                return;
            }
            const int count = static_cast<int>(call.Arg(1));
            if (count < 0 || count > 65536) {
                return;
            }
            const std::size_t length = static_cast<std::size_t>(count) * components * sizeof(int);
            const Buffer values = GuestBuffer(call, call.Arg(2), length);
            if (!CheckBuffer(name, call.Arg(2), values, length)) {
                return;
            }
            function(static_cast<int>(call.Arg(0)), count,
                     static_cast<const int*>(values.bytes));
        });
    };
    uniform_int_vector("glUniform1iv", 1);
    uniform_int_vector("glUniform2iv", 2);
    uniform_int_vector("glUniform3iv", 3);
    uniform_int_vector("glUniform4iv", 4);
    const auto uniform_matrix = [&registry](const char* name, std::size_t edge) {
        using Function = void (*)(int, int, unsigned char, const float*);
        const Function function = Gl<Function>(name);  // resolved once, at registration
        registry.Add(name, [name, function, edge](HleCall& call) {
            if (function == nullptr) {
                return;
            }
            const int count = static_cast<int>(call.Arg(1));
            if (count < 0 || count > 65536) {
                return;
            }
            const std::size_t length =
                static_cast<std::size_t>(count) * edge * edge * sizeof(float);
            const Buffer values = GuestBuffer(call, call.Arg(3), length);
            if (!CheckBuffer(name, call.Arg(3), values, length)) {
                return;
            }
            function(static_cast<int>(call.Arg(0)), count,
                     static_cast<unsigned char>(call.Arg(2)),
                     static_cast<const float*>(values.bytes));
        });
    };
    uniform_matrix("glUniformMatrix2fv", 2);
    uniform_matrix("glUniformMatrix3fv", 3);
    uniform_matrix("glUniformMatrix4fv", 4);
    registry.Add("glGetUniformfv", [](HleCall& call) {
        static const auto function =
            Gl<void (*)(unsigned int, int, float*)>("glGetUniformfv");
        if (function == nullptr) {
            return;
        }
        // A uniform is at most a mat4 here; the arena commits whole pages, so a
        // 16-float window is a safe upper bound for the range check.
        float* out = reinterpret_cast<float*>(call.Mapped(call.Arg(2), 16 * sizeof(float)));
        if (out == nullptr) {
            RejectBuffer("glGetUniformfv", call.Arg(2), 16 * sizeof(float));
            return;
        }
        function(call.Arg(0), static_cast<int>(call.Arg(1)), out);
    });
    registry.Add("glGetUniformiv", [](HleCall& call) {
        static const auto function =
            Gl<void (*)(unsigned int, int, int*)>("glGetUniformiv");
        if (function == nullptr) {
            return;
        }
        int* out = reinterpret_cast<int*>(call.Mapped(call.Arg(2), 16 * sizeof(int)));
        if (out == nullptr) {
            RejectBuffer("glGetUniformiv", call.Arg(2), 16 * sizeof(int));
            return;
        }
        function(call.Arg(0), static_cast<int>(call.Arg(1)), out);
    });

    // ---- textures ----------------------------------------------------------

    registry.Add("glGenTextures", [](HleCall& call) {
        static const auto function = Gl<void (*)(int, unsigned int*)>("glGenTextures");
        if (function == nullptr) {
            return;
        }
        const int count = static_cast<int>(call.Arg(0));
        if (count < 0 || count > 65536) {
            return;
        }
        const std::size_t length = static_cast<std::size_t>(count) * sizeof(unsigned int);
        const Buffer out = GuestBuffer(call, call.Arg(1), length);
        if (!RequireArray("glGenTextures", call.Arg(1), out, length, count)) {
            return;
        }
        function(count, static_cast<unsigned int*>(out.bytes));
    });
    registry.Add("glDeleteTextures", [](HleCall& call) {
        static const auto function =
            Gl<void (*)(int, const unsigned int*)>("glDeleteTextures");
        if (function == nullptr) {
            return;
        }
        const int count = static_cast<int>(call.Arg(0));
        if (count < 0 || count > 65536) {
            return;
        }
        const std::size_t length = static_cast<std::size_t>(count) * sizeof(unsigned int);
        const Buffer names = GuestBuffer(call, call.Arg(1), length);
        if (!RequireArray("glDeleteTextures", call.Arg(1), names, length, count)) {
            return;
        }
        function(count, static_cast<const unsigned int*>(names.bytes));
    });
    registry.Add("glBindTexture", [](HleCall& call) {
        static const auto function =
            Gl<void (*)(unsigned int, unsigned int)>("glBindTexture");
        if (function != nullptr) function(call.Arg(0), call.Arg(1));
    });
    registry.Add("glActiveTexture", [](HleCall& call) {
        static const auto function = Gl<void (*)(unsigned int)>("glActiveTexture");
        if (function != nullptr) function(call.Arg(0));
    });
    registry.Add("glTexImage2D", [state](HleCall& call) {
        static const auto function =
            Gl<void (*)(unsigned int, int, int, int, int, int, unsigned int, unsigned int,
                        const void*)>("glTexImage2D");
        if (function == nullptr) {
            return;
        }
        int alignment = 4;
        {
            const std::lock_guard lock(state->mutex);
            alignment = state->unpack_alignment;
        }
        const std::size_t length = ImageSize(call.Arg(3), call.Arg(4), call.Arg(6), call.Arg(7),
                                             alignment);
        const Buffer pixels = PixelBuffer(call, kPixelUnpackBuffer, call.Arg(8), length != 0 ? length : 1);
        if (!CheckBuffer("glTexImage2D", call.Arg(8), pixels, length != 0 ? length : 1)) {
            return;
        }
        function(call.Arg(0), static_cast<int>(call.Arg(1)), static_cast<int>(call.Arg(2)),
                 static_cast<int>(call.Arg(3)), static_cast<int>(call.Arg(4)),
                 static_cast<int>(call.Arg(5)), call.Arg(6), call.Arg(7), pixels.bytes);
    });
    registry.Add("glTexSubImage2D", [state](HleCall& call) {
        static const auto function =
            Gl<void (*)(unsigned int, int, int, int, int, int, unsigned int, unsigned int,
                        const void*)>("glTexSubImage2D");
        if (function == nullptr) {
            return;
        }
        int alignment = 4;
        {
            const std::lock_guard lock(state->mutex);
            alignment = state->unpack_alignment;
        }
        // glTexSubImage2D(target, level, xoffset, yoffset, width, height, format,
        // type, pixels): the size of the source image comes from width and
        // height, which sit two slots later than in glTexImage2D.
        const std::size_t length = ImageSize(call.Arg(4), call.Arg(5), call.Arg(6), call.Arg(7),
                                             alignment);
        // The upload is never refused because of that size. Guest memory is the
        // fastmem view the driver reads directly, so a range that does not fit
        // the mapped run -- a sub-rectangle of a larger atlas, a buffer the
        // guest allocated flat -- still holds the pixels the guest meant to
        // send; dropping the call instead leaves the texture with whatever it
        // had, which looks like a half-rendered frame.
        Buffer pixels = PixelBuffer(call, kPixelUnpackBuffer, call.Arg(8), length != 0 ? length : 1);
        if (!pixels.valid) {
            pixels = GuestBuffer(call, call.Arg(8), 1);
        }
        if (!CheckBuffer("glTexSubImage2D", call.Arg(8), pixels, 1)) {
            return;
        }
        if (length != 0 && pixels.bytes == call.Mapped(call.Arg(8), length)) {
            ProbeStreamUpload(pixels.bytes, static_cast<int>(call.Arg(4)),
                              static_cast<int>(call.Arg(5)), call.Arg(6), call.Arg(7), length);
        }
        function(call.Arg(0), static_cast<int>(call.Arg(1)), static_cast<int>(call.Arg(2)),
                 static_cast<int>(call.Arg(3)), static_cast<int>(call.Arg(4)),
                 static_cast<int>(call.Arg(5)), call.Arg(6), call.Arg(7), pixels.bytes);
    });
    // ---- ES 3.0 texture storage and framebuffer ---------------------------
    // The host driver is ES 3.x and reports that even for the ES 2.0 context the
    // guest asks for. Engines read the version string and therefore reach these
    // calls; forward them so the renderer sees the same surface as on a device.
    registry.Add("glTexStorage2D", [](HleCall& call) {
        static const auto function =
            Gl<void (*)(unsigned int, int, unsigned int, int, int)>("glTexStorage2D");
        if (function == nullptr) return;
        const CompressedFormat* decoded = DecodedFormat(call.Arg(2));
        function(call.Arg(0), static_cast<int>(call.Arg(1)),
                 decoded != nullptr ? DecodedStorage(*decoded) : call.Arg(2),
                 static_cast<int>(call.Arg(3)), static_cast<int>(call.Arg(4)));
    });
    registry.Add("glTexStorage3D", [](HleCall& call) {
        static const auto function =
            Gl<void (*)(unsigned int, int, unsigned int, int, int, int)>(
                "glTexStorage3D");
        if (function == nullptr) return;
        const CompressedFormat* decoded = DecodedFormat(call.Arg(2));
        function(call.Arg(0), static_cast<int>(call.Arg(1)),
                 decoded != nullptr ? DecodedStorage(*decoded) : call.Arg(2),
                 static_cast<int>(call.Arg(3)), static_cast<int>(call.Arg(4)),
                 static_cast<int>(call.Arg(5)));
    });
    registry.Add("glTexImage3D", [state](HleCall& call) {
        static const auto function =
            Gl<void (*)(unsigned int, int, int, int, int, int, int, unsigned int,
                        unsigned int, const void*)>("glTexImage3D");
        if (function == nullptr) return;
        int alignment = 4;
        {
            const std::lock_guard lock(state->mutex);
            alignment = state->unpack_alignment;
        }
        const std::size_t length = ImageSize(call.Arg(3), call.Arg(4) * call.Arg(5), call.Arg(7),
                                             call.Arg(8), alignment);
        const Buffer pixels = PixelBuffer(call, kPixelUnpackBuffer, call.Arg(9), length != 0 ? length : 1);
        if (!CheckBuffer("glTexImage3D", call.Arg(9), pixels, length != 0 ? length : 1)) {
            return;
        }
        function(call.Arg(0), static_cast<int>(call.Arg(1)),
                 static_cast<int>(call.Arg(2)), static_cast<int>(call.Arg(3)),
                 static_cast<int>(call.Arg(4)), static_cast<int>(call.Arg(5)),
                 static_cast<int>(call.Arg(6)), call.Arg(7), call.Arg(8), pixels.bytes);
    });
    registry.Add("glTexSubImage3D", [state](HleCall& call) {
        static const auto function =
            Gl<void (*)(unsigned int, int, int, int, int, int, int, int, unsigned int,
                        unsigned int, const void*)>("glTexSubImage3D");
        if (function == nullptr) return;
        int alignment = 4;
        {
            const std::lock_guard lock(state->mutex);
            alignment = state->unpack_alignment;
        }
        const std::size_t length = ImageSize(call.Arg(5), call.Arg(6) * call.Arg(7), call.Arg(8),
                                             call.Arg(9), alignment);
        const Buffer pixels = PixelBuffer(call, kPixelUnpackBuffer, call.Arg(10), length != 0 ? length : 1);
        if (!CheckBuffer("glTexSubImage3D", call.Arg(10), pixels,
                         length != 0 ? length : 1)) {
            return;
        }
        function(call.Arg(0), static_cast<int>(call.Arg(1)),
                 static_cast<int>(call.Arg(2)), static_cast<int>(call.Arg(3)),
                 static_cast<int>(call.Arg(4)), static_cast<int>(call.Arg(5)),
                 static_cast<int>(call.Arg(6)), static_cast<int>(call.Arg(7)),
                 call.Arg(8), call.Arg(9), pixels.bytes);
    });
    registry.Add("glCompressedTexImage3D", [](HleCall& call) {
        static const auto function =
            Gl<void (*)(unsigned int, int, unsigned int, int, int, int, int, int,
                        const void*)>("glCompressedTexImage3D");
        if (function == nullptr) return;
        const int size = static_cast<int>(call.Arg(7));
        if (const CompressedFormat* decoded = DecodedFormat(call.Arg(2))) {
            UploadDecoded(call, *decoded,
                          {.function = "glCompressedTexImage3D",
                           .target = call.Arg(0),
                           .level = static_cast<int>(call.Arg(1)),
                           .width = static_cast<int>(call.Arg(3)),
                           .height = static_cast<int>(call.Arg(4)),
                           .depth = static_cast<int>(call.Arg(5)),
                           .border = static_cast<int>(call.Arg(6)),
                           .size = size,
                           .data = call.Arg(8),
                           .sub = false,
                           .volume = true});
            return;
        }
        if (size < 0) return;
        const Buffer data = PixelBuffer(call, kPixelUnpackBuffer, call.Arg(8), static_cast<std::size_t>(size));
        if (!CheckBuffer("glCompressedTexImage3D", call.Arg(8), data,
                         static_cast<std::size_t>(size))) {
            return;
        }
        function(call.Arg(0), static_cast<int>(call.Arg(1)), call.Arg(2),
                 static_cast<int>(call.Arg(3)), static_cast<int>(call.Arg(4)),
                 static_cast<int>(call.Arg(5)), static_cast<int>(call.Arg(6)), size,
                 data.bytes);
    });
    registry.Add("glCompressedTexSubImage3D", [](HleCall& call) {
        static const auto function =
            Gl<void (*)(unsigned int, int, int, int, int, int, int, int, unsigned int,
                        int, const void*)>("glCompressedTexSubImage3D");
        if (function == nullptr) return;
        const int size = static_cast<int>(call.Arg(9));
        if (const CompressedFormat* decoded = DecodedFormat(call.Arg(8))) {
            UploadDecoded(call, *decoded,
                          {.function = "glCompressedTexSubImage3D",
                           .target = call.Arg(0),
                           .level = static_cast<int>(call.Arg(1)),
                           .x = static_cast<int>(call.Arg(2)),
                           .y = static_cast<int>(call.Arg(3)),
                           .z = static_cast<int>(call.Arg(4)),
                           .width = static_cast<int>(call.Arg(5)),
                           .height = static_cast<int>(call.Arg(6)),
                           .depth = static_cast<int>(call.Arg(7)),
                           .size = size,
                           .data = call.Arg(10),
                           .sub = true,
                           .volume = true});
            return;
        }
        if (size < 0) return;
        const Buffer data = PixelBuffer(call, kPixelUnpackBuffer, call.Arg(10), static_cast<std::size_t>(size));
        if (!CheckBuffer("glCompressedTexSubImage3D", call.Arg(10), data,
                         static_cast<std::size_t>(size))) {
            return;
        }
        function(call.Arg(0), static_cast<int>(call.Arg(1)),
                 static_cast<int>(call.Arg(2)), static_cast<int>(call.Arg(3)),
                 static_cast<int>(call.Arg(4)), static_cast<int>(call.Arg(5)),
                 static_cast<int>(call.Arg(6)), static_cast<int>(call.Arg(7)),
                 call.Arg(8), size, data.bytes);
    });
    registry.Add("glCopyTexSubImage3D", [](HleCall& call) {
        static const auto function =
            Gl<void (*)(unsigned int, int, int, int, int, int, int, int, int)>(
                "glCopyTexSubImage3D");
        if (function == nullptr) return;
        function(call.Arg(0), static_cast<int>(call.Arg(1)),
                 static_cast<int>(call.Arg(2)), static_cast<int>(call.Arg(3)),
                 static_cast<int>(call.Arg(4)), static_cast<int>(call.Arg(5)),
                 static_cast<int>(call.Arg(6)), static_cast<int>(call.Arg(7)),
                 static_cast<int>(call.Arg(8)));
    });
    registry.Add("glFramebufferTextureLayer", [](HleCall& call) {
        static const auto function =
            Gl<void (*)(unsigned int, unsigned int, unsigned int, int, int)>(
                "glFramebufferTextureLayer");
        if (function == nullptr) return;
        function(call.Arg(0), call.Arg(1), call.Arg(2), static_cast<int>(call.Arg(3)),
                 static_cast<int>(call.Arg(4)));
    });
    registry.Add("glRenderbufferStorageMultisample", [](HleCall& call) {
        static const auto function =
            Gl<void (*)(unsigned int, int, unsigned int, int, int)>(
                "glRenderbufferStorageMultisample");
        if (function == nullptr) return;
        function(call.Arg(0), static_cast<int>(call.Arg(1)), call.Arg(2),
                 static_cast<int>(call.Arg(3)), static_cast<int>(call.Arg(4)));
    });
    registry.Add("glBlitFramebuffer", [](HleCall& call) {
        static const auto function =
            Gl<void (*)(int, int, int, int, int, int, int, int, unsigned int,
                        unsigned int)>("glBlitFramebuffer");
        if (function == nullptr) return;
        function(static_cast<int>(call.Arg(0)), static_cast<int>(call.Arg(1)),
                 static_cast<int>(call.Arg(2)), static_cast<int>(call.Arg(3)),
                 static_cast<int>(call.Arg(4)), static_cast<int>(call.Arg(5)),
                 static_cast<int>(call.Arg(6)), static_cast<int>(call.Arg(7)),
                 call.Arg(8), call.Arg(9));
    });
    registry.Add("glDrawBuffers", [](HleCall& call) {
        static const auto function =
            Gl<void (*)(int, const unsigned int*)>("glDrawBuffers");
        if (function == nullptr) return;
        const int count = static_cast<int>(call.Arg(0));
        if (count < 0) return;
        const Buffer buffers =
            GuestBuffer(call, call.Arg(1), static_cast<std::size_t>(count) * sizeof(unsigned));
        if (!RequireArray("glDrawBuffers", call.Arg(1), buffers,
                          static_cast<std::size_t>(count) * sizeof(unsigned), count)) {
            return;
        }
        function(count, static_cast<const unsigned int*>(buffers.bytes));
    });
    registry.Add("glInvalidateFramebuffer", [](HleCall& call) {
        static const auto function =
            Gl<void (*)(unsigned int, int, const unsigned int*)>(
                "glInvalidateFramebuffer");
        if (function == nullptr) return;
        const int count = static_cast<int>(call.Arg(1));
        if (count < 0) return;
        const Buffer attachments =
            GuestBuffer(call, call.Arg(2), static_cast<std::size_t>(count) * sizeof(unsigned));
        if (!RequireArray("glInvalidateFramebuffer", call.Arg(2), attachments,
                          static_cast<std::size_t>(count) * sizeof(unsigned), count)) {
            return;
        }
        function(call.Arg(0), count,
                 static_cast<const unsigned int*>(attachments.bytes));
    });
    registry.Add("glInvalidateSubFramebuffer", [](HleCall& call) {
        static const auto function =
            Gl<void (*)(unsigned int, int, const unsigned int*, int, int, int, int)>(
                "glInvalidateSubFramebuffer");
        if (function == nullptr) return;
        const int count = static_cast<int>(call.Arg(1));
        if (count < 0) return;
        const Buffer attachments =
            GuestBuffer(call, call.Arg(2), static_cast<std::size_t>(count) * sizeof(unsigned));
        if (!RequireArray("glInvalidateSubFramebuffer", call.Arg(2), attachments,
                          static_cast<std::size_t>(count) * sizeof(unsigned), count)) {
            return;
        }
        function(call.Arg(0), count,
                 static_cast<const unsigned int*>(attachments.bytes),
                 static_cast<int>(call.Arg(3)), static_cast<int>(call.Arg(4)),
                 static_cast<int>(call.Arg(5)), static_cast<int>(call.Arg(6)));
    });
    registry.Add("glGetInternalformativ", [](HleCall& call) {
        static const auto function =
            Gl<void (*)(unsigned int, unsigned int, unsigned int, int, int*)>(
                "glGetInternalformativ");
        if (function == nullptr) return;
        const int count = static_cast<int>(call.Arg(3));
        if (count < 0) return;
        int* out = reinterpret_cast<int*>(
            call.Mapped(call.Arg(4), static_cast<std::size_t>(count) * sizeof(int)));
        if (count > 0 && out == nullptr) {
            RejectBuffer("glGetInternalformativ", call.Arg(4),
                         static_cast<std::size_t>(count) * sizeof(int));
            return;
        }
        function(call.Arg(0), call.Arg(1), call.Arg(2), count, out);
    });
    registry.Add("glClearBufferfv", [](HleCall& call) {
        static const auto function =
            Gl<void (*)(unsigned int, int, const float*)>("glClearBufferfv");
        if (function == nullptr) return;
        const Buffer value = GuestBuffer(call, call.Arg(2), 4 * sizeof(float));
        if (!CheckBuffer("glClearBufferfv", call.Arg(2), value, 4 * sizeof(float))) return;
        function(call.Arg(0), static_cast<int>(call.Arg(1)),
                 static_cast<const float*>(value.bytes));
    });
    registry.Add("glClearBufferiv", [](HleCall& call) {
        static const auto function =
            Gl<void (*)(unsigned int, int, const int*)>("glClearBufferiv");
        if (function == nullptr) return;
        const Buffer value = GuestBuffer(call, call.Arg(2), 4 * sizeof(int));
        if (!CheckBuffer("glClearBufferiv", call.Arg(2), value, 4 * sizeof(int))) return;
        function(call.Arg(0), static_cast<int>(call.Arg(1)),
                 static_cast<const int*>(value.bytes));
    });
    registry.Add("glClearBufferuiv", [](HleCall& call) {
        static const auto function =
            Gl<void (*)(unsigned int, int, const unsigned int*)>("glClearBufferuiv");
        if (function == nullptr) return;
        const Buffer value = GuestBuffer(call, call.Arg(2), 4 * sizeof(unsigned));
        if (!CheckBuffer("glClearBufferuiv", call.Arg(2), value, 4 * sizeof(unsigned))) {
            return;
        }
        function(call.Arg(0), static_cast<int>(call.Arg(1)),
                 static_cast<const unsigned int*>(value.bytes));
    });
    registry.Add("glClearBufferfi", [](HleCall& call) {
        static const auto function =
            Gl<void (*)(unsigned int, int, float, int)>("glClearBufferfi");
        if (function == nullptr) return;
        function(call.Arg(0), static_cast<int>(call.Arg(1)), FloatArg(call, 2),
                 static_cast<int>(call.Arg(3)));
    });
    registry.Add("glCompressedTexImage2D", [](HleCall& call) {
        static const auto function =
            Gl<void (*)(unsigned int, int, unsigned int, int, int, int, int, const void*)>(
                "glCompressedTexImage2D");
        if (function == nullptr) {
            return;
        }
        const int size = static_cast<int>(call.Arg(6));
        if (const CompressedFormat* decoded = DecodedFormat(call.Arg(2))) {
            UploadDecoded(call, *decoded,
                          {.function = "glCompressedTexImage2D",
                           .target = call.Arg(0),
                           .level = static_cast<int>(call.Arg(1)),
                           .width = static_cast<int>(call.Arg(3)),
                           .height = static_cast<int>(call.Arg(4)),
                           .border = static_cast<int>(call.Arg(5)),
                           .size = size,
                           .data = call.Arg(7),
                           .sub = false,
                           .volume = false});
            return;
        }
        if (size < 0) {
            return;
        }
        const Buffer data = PixelBuffer(call, kPixelUnpackBuffer, call.Arg(7), static_cast<std::size_t>(size));
        if (!CheckBuffer("glCompressedTexImage2D", call.Arg(7), data,
                         static_cast<std::size_t>(size))) {
            return;
        }
        function(call.Arg(0), static_cast<int>(call.Arg(1)), Etc1OrEtc2(call.Arg(2)),
                 static_cast<int>(call.Arg(3)), static_cast<int>(call.Arg(4)),
                 static_cast<int>(call.Arg(5)), size, data.bytes);
    });
    registry.Add("glCompressedTexSubImage2D", [](HleCall& call) {
        static const auto function =
            Gl<void (*)(unsigned int, int, int, int, int, int, unsigned int, int, const void*)>(
                "glCompressedTexSubImage2D");
        if (function == nullptr) {
            return;
        }
        const int size = static_cast<int>(call.Arg(7));
        if (const CompressedFormat* decoded = DecodedFormat(call.Arg(6))) {
            UploadDecoded(call, *decoded,
                          {.function = "glCompressedTexSubImage2D",
                           .target = call.Arg(0),
                           .level = static_cast<int>(call.Arg(1)),
                           .x = static_cast<int>(call.Arg(2)),
                           .y = static_cast<int>(call.Arg(3)),
                           .width = static_cast<int>(call.Arg(4)),
                           .height = static_cast<int>(call.Arg(5)),
                           .size = size,
                           .data = call.Arg(8),
                           .sub = true,
                           .volume = false});
            return;
        }
        if (size < 0) {
            return;
        }
        const Buffer data = PixelBuffer(call, kPixelUnpackBuffer, call.Arg(8), static_cast<std::size_t>(size));
        if (!CheckBuffer("glCompressedTexSubImage2D", call.Arg(8), data,
                         static_cast<std::size_t>(size))) {
            return;
        }
        function(call.Arg(0), static_cast<int>(call.Arg(1)), static_cast<int>(call.Arg(2)),
                 static_cast<int>(call.Arg(3)), static_cast<int>(call.Arg(4)),
                 static_cast<int>(call.Arg(5)), Etc1OrEtc2(call.Arg(6)), size, data.bytes);
    });
    registry.Add("glCopyTexImage2D", [](HleCall& call) {
        static const auto function =
            Gl<void (*)(unsigned int, int, unsigned int, int, int, int, int, int)>(
                "glCopyTexImage2D");
        if (function != nullptr) {
            function(call.Arg(0), static_cast<int>(call.Arg(1)), call.Arg(2),
                     static_cast<int>(call.Arg(3)), static_cast<int>(call.Arg(4)),
                     static_cast<int>(call.Arg(5)), static_cast<int>(call.Arg(6)),
                     static_cast<int>(call.Arg(7)));
        }
    });
    registry.Add("glCopyTexSubImage2D", [](HleCall& call) {
        static const auto function =
            Gl<void (*)(unsigned int, int, int, int, int, int, int, int)>("glCopyTexSubImage2D");
        if (function != nullptr) {
            function(call.Arg(0), static_cast<int>(call.Arg(1)), static_cast<int>(call.Arg(2)),
                     static_cast<int>(call.Arg(3)), static_cast<int>(call.Arg(4)),
                     static_cast<int>(call.Arg(5)), static_cast<int>(call.Arg(6)),
                     static_cast<int>(call.Arg(7)));
        }
    });
    registry.Add("glTexParameteri", [](HleCall& call) {
        static const auto function =
            Gl<void (*)(unsigned int, unsigned int, int)>("glTexParameteri");
        if (function != nullptr) {
            function(call.Arg(0), call.Arg(1), static_cast<int>(call.Arg(2)));
        }
    });
    registry.Add("glTexParameterf", [](HleCall& call) {
        static const auto function =
            Gl<void (*)(unsigned int, unsigned int, float)>("glTexParameterf");
        if (function != nullptr) function(call.Arg(0), call.Arg(1), FloatArg(call, 2));
    });
    registry.Add("glTexParameterfv", [](HleCall& call) {
        static const auto function =
            Gl<void (*)(unsigned int, unsigned int, const float*)>("glTexParameterfv");
        if (function == nullptr) {
            return;
        }
        const Buffer values = GuestBuffer(call, call.Arg(2), 4 * sizeof(float));
        if (!CheckBuffer("glTexParameterfv", call.Arg(2), values, 4 * sizeof(float))) {
            return;
        }
        function(call.Arg(0), call.Arg(1), static_cast<const float*>(values.bytes));
    });
    registry.Add("glTexParameteriv", [](HleCall& call) {
        static const auto function =
            Gl<void (*)(unsigned int, unsigned int, const int*)>("glTexParameteriv");
        if (function == nullptr) {
            return;
        }
        const Buffer values = GuestBuffer(call, call.Arg(2), 4 * sizeof(int));
        if (!CheckBuffer("glTexParameteriv", call.Arg(2), values, 4 * sizeof(int))) {
            return;
        }
        function(call.Arg(0), call.Arg(1), static_cast<const int*>(values.bytes));
    });
    registry.Add("glGetTexParameterfv", [](HleCall& call) {
        static const auto function =
            Gl<void (*)(unsigned int, unsigned int, float*)>("glGetTexParameterfv");
        if (function == nullptr) {
            return;
        }
        float* out = reinterpret_cast<float*>(call.Mapped(call.Arg(2), 4 * sizeof(float)));
        if (out == nullptr) {
            RejectBuffer("glGetTexParameterfv", call.Arg(2), 4 * sizeof(float));
            return;
        }
        function(call.Arg(0), call.Arg(1), out);
    });
    registry.Add("glGetTexParameteriv", [](HleCall& call) {
        static const auto function =
            Gl<void (*)(unsigned int, unsigned int, int*)>("glGetTexParameteriv");
        if (function == nullptr) {
            return;
        }
        int* out = reinterpret_cast<int*>(call.Mapped(call.Arg(2), 4 * sizeof(int)));
        if (out == nullptr) {
            RejectBuffer("glGetTexParameteriv", call.Arg(2), 4 * sizeof(int));
            return;
        }
        function(call.Arg(0), call.Arg(1), out);
    });
    registry.Add("glGenerateMipmap", [](HleCall& call) {
        static const auto function = Gl<void (*)(unsigned int)>("glGenerateMipmap");
        if (function != nullptr) function(call.Arg(0));
    });
    registry.Add("glIsTexture", [](HleCall& call) {
        static const auto function = Gl<unsigned char (*)(unsigned int)>("glIsTexture");
        call.Return(function != nullptr ? function(call.Arg(0)) : 0);
    });

    // ---- framebuffer objects (core in GLES 2.0) ---------------------------

    registry.Add("glGenFramebuffers", [](HleCall& call) {
        static const auto function =
            Gl<void (*)(int, unsigned int*)>("glGenFramebuffers");
        if (function == nullptr) {
            return;
        }
        const int count = static_cast<int>(call.Arg(0));
        if (count < 0 || count > 65536) {
            return;
        }
        const std::size_t length = static_cast<std::size_t>(count) * sizeof(unsigned int);
        const Buffer out = GuestBuffer(call, call.Arg(1), length);
        if (!RequireArray("glGenFramebuffers", call.Arg(1), out, length, count)) {
            return;
        }
        function(count, static_cast<unsigned int*>(out.bytes));
    });
    registry.Add("glDeleteFramebuffers", [](HleCall& call) {
        static const auto function =
            Gl<void (*)(int, const unsigned int*)>("glDeleteFramebuffers");
        if (function == nullptr) {
            return;
        }
        const int count = static_cast<int>(call.Arg(0));
        if (count < 0 || count > 65536) {
            return;
        }
        const std::size_t length = static_cast<std::size_t>(count) * sizeof(unsigned int);
        const Buffer names = GuestBuffer(call, call.Arg(1), length);
        if (!RequireArray("glDeleteFramebuffers", call.Arg(1), names, length, count)) {
            return;
        }
        function(count, static_cast<const unsigned int*>(names.bytes));
    });
    registry.Add("glBindFramebuffer", [](HleCall& call) {
        static const auto function =
            Gl<void (*)(unsigned int, unsigned int)>("glBindFramebuffer");
        if (function != nullptr) function(call.Arg(0), call.Arg(1));
    });
    registry.Add("glFramebufferTexture2D", [](HleCall& call) {
        static const auto function =
            Gl<void (*)(unsigned int, unsigned int, unsigned int, unsigned int, int)>(
                "glFramebufferTexture2D");
        if (function != nullptr) {
            function(call.Arg(0), call.Arg(1), call.Arg(2), call.Arg(3),
                     static_cast<int>(call.Arg(4)));
        }
    });
    registry.Add("glFramebufferRenderbuffer", [](HleCall& call) {
        static const auto function =
            Gl<void (*)(unsigned int, unsigned int, unsigned int, unsigned int)>(
                "glFramebufferRenderbuffer");
        if (function != nullptr) {
            function(call.Arg(0), call.Arg(1), call.Arg(2), call.Arg(3));
        }
    });
    registry.Add("glCheckFramebufferStatus", [](HleCall& call) {
        static const auto function = Gl<unsigned int (*)(unsigned int)>("glCheckFramebufferStatus");
        call.Return(function != nullptr ? function(call.Arg(0)) : 0);
    });
    registry.Add("glIsFramebuffer", [](HleCall& call) {
        static const auto function = Gl<unsigned char (*)(unsigned int)>("glIsFramebuffer");
        call.Return(function != nullptr ? function(call.Arg(0)) : 0);
    });
    registry.Add("glGenRenderbuffers", [](HleCall& call) {
        static const auto function =
            Gl<void (*)(int, unsigned int*)>("glGenRenderbuffers");
        if (function == nullptr) {
            return;
        }
        const int count = static_cast<int>(call.Arg(0));
        if (count < 0 || count > 65536) {
            return;
        }
        const std::size_t length = static_cast<std::size_t>(count) * sizeof(unsigned int);
        const Buffer out = GuestBuffer(call, call.Arg(1), length);
        if (!RequireArray("glGenRenderbuffers", call.Arg(1), out, length, count)) {
            return;
        }
        function(count, static_cast<unsigned int*>(out.bytes));
    });
    registry.Add("glDeleteRenderbuffers", [](HleCall& call) {
        static const auto function =
            Gl<void (*)(int, const unsigned int*)>("glDeleteRenderbuffers");
        if (function == nullptr) {
            return;
        }
        const int count = static_cast<int>(call.Arg(0));
        if (count < 0 || count > 65536) {
            return;
        }
        const std::size_t length = static_cast<std::size_t>(count) * sizeof(unsigned int);
        const Buffer names = GuestBuffer(call, call.Arg(1), length);
        if (!RequireArray("glDeleteRenderbuffers", call.Arg(1), names, length, count)) {
            return;
        }
        function(count, static_cast<const unsigned int*>(names.bytes));
    });
    registry.Add("glBindRenderbuffer", [](HleCall& call) {
        static const auto function =
            Gl<void (*)(unsigned int, unsigned int)>("glBindRenderbuffer");
        if (function != nullptr) function(call.Arg(0), call.Arg(1));
    });
    registry.Add("glRenderbufferStorage", [](HleCall& call) {
        static const auto function =
            Gl<void (*)(unsigned int, unsigned int, int, int)>("glRenderbufferStorage");
        if (function != nullptr) {
            function(call.Arg(0), call.Arg(1), static_cast<int>(call.Arg(2)),
                     static_cast<int>(call.Arg(3)));
        }
    });
    registry.Add("glIsRenderbuffer", [](HleCall& call) {
        static const auto function = Gl<unsigned char (*)(unsigned int)>("glIsRenderbuffer");
        call.Return(function != nullptr ? function(call.Arg(0)) : 0);
    });
    registry.Add("glGetFramebufferAttachmentParameteriv", [](HleCall& call) {
        static const auto function =
            Gl<void (*)(unsigned int, unsigned int, unsigned int, int*)>(
                "glGetFramebufferAttachmentParameteriv");
        if (function == nullptr) {
            return;
        }
        int* out = reinterpret_cast<int*>(call.Mapped(call.Arg(3), sizeof(int)));
        if (out == nullptr) {
            RejectBuffer("glGetFramebufferAttachmentParameteriv", call.Arg(3), sizeof(int));
            return;
        }
        function(call.Arg(0), call.Arg(1), call.Arg(2), out);
    });
    registry.Add("glGetRenderbufferParameteriv", [](HleCall& call) {
        static const auto function =
            Gl<void (*)(unsigned int, unsigned int, int*)>("glGetRenderbufferParameteriv");
        if (function == nullptr) {
            return;
        }
        int* out = reinterpret_cast<int*>(call.Mapped(call.Arg(2), sizeof(int)));
        if (out == nullptr) {
            RejectBuffer("glGetRenderbufferParameteriv", call.Arg(2), sizeof(int));
            return;
        }
        function(call.Arg(0), call.Arg(1), out);
    });

    // ---- readback and synchronisation -------------------------------------

    registry.Add("glReadPixels", [state](HleCall& call) {
        static const auto function =
            Gl<void (*)(int, int, int, int, unsigned int, unsigned int, void*)>("glReadPixels");
        if (function == nullptr) {
            return;
        }
        int alignment = 4;
        {
            const std::lock_guard lock(state->mutex);
            alignment = state->pack_alignment;
        }
        const std::size_t length = ImageSize(call.Arg(2), call.Arg(3), call.Arg(4), call.Arg(5),
                                             alignment);
        const Buffer pixels = PixelBuffer(call, kPixelPackBuffer, call.Arg(6), length != 0 ? length : 1);
        if (!CheckBuffer("glReadPixels", call.Arg(6), pixels, length != 0 ? length : 1)) {
            return;
        }
        function(static_cast<int>(call.Arg(0)), static_cast<int>(call.Arg(1)),
                 static_cast<int>(call.Arg(2)), static_cast<int>(call.Arg(3)), call.Arg(4),
                 call.Arg(5), pixels.bytes);
    });
    registry.Add("glFlush", [](HleCall&) {
        static const auto function = Gl<void (*)(void)>("glFlush");
        if (function != nullptr) function();
    });
    registry.Add("glFinish", [](HleCall&) {
        static const auto function = Gl<void (*)(void)>("glFinish");
        if (function != nullptr) function();
    });

    // ---- the rest of ES 3.0 (Throwback32) -----------------------------------
    //
    // The version string promises ES 3.0, so an engine's loader resolves the
    // whole core list and some engines call into it unconditionally at start:
    // Spider-Man Unlimited binds the default transform feedback object while
    // it resets its GL state, and the null pointer it got took its render
    // thread down before the first frame.

    registry.Add("glBindBufferBase", [](HleCall& call) {
        static const auto function =
            Gl<void (*)(unsigned int, unsigned int, unsigned int)>("glBindBufferBase");
        if (function != nullptr) function(call.Arg(0), call.Arg(1), call.Arg(2));
    });
    registry.Add("glBindBufferRange", [](HleCall& call) {
        static const auto function =
            Gl<void (*)(unsigned int, unsigned int, unsigned int, std::ptrdiff_t, std::ptrdiff_t)>(
                "glBindBufferRange");
        if (function != nullptr) {
            function(call.Arg(0), call.Arg(1), call.Arg(2),
                     static_cast<std::int32_t>(call.Arg(3)), static_cast<std::int32_t>(call.Arg(4)));
        }
    });
    registry.Add("glMapBufferRange", [state](HleCall& call) {
        static const auto map =
            Gl<void* (*)(unsigned int, std::ptrdiff_t, std::ptrdiff_t, unsigned int)>(
                "glMapBufferRange");
        static const auto unmap = Gl<unsigned char (*)(unsigned int)>("glUnmapBuffer");
        if (map == nullptr || unmap == nullptr) {
            call.Return(0);
            return;
        }
        const unsigned int target = call.Arg(0);
        const auto offset = static_cast<std::int32_t>(call.Arg(1));
        const auto length = static_cast<std::int32_t>(call.Arg(2));
        const unsigned int access = call.Arg(3);
        if (offset < 0 || length <= 0) {
            // The driver raises the error the guest will look for.
            map(target, offset, length, access);
            call.Return(0);
            return;
        }
        // Unless the guest gave the range up, the bytes it does not write must
        // come back unchanged at unmap, so the shadow starts as a copy; the
        // driver only allows reading the mapping when READ is set, and READ
        // cannot go with an unsynchronized map.
        const bool keep = (access & (kMapInvalidateRange | kMapInvalidateBuffer)) == 0;
        const unsigned int host_access =
            keep && (access & kMapUnsynchronized) == 0 ? access | kMapRead : access;
        auto* host = static_cast<std::uint8_t*>(map(target, offset, length, host_access));
        if (host == nullptr) {
            call.Return(0);
            return;
        }
        call.Return(ShadowMapping(call, *state, target, host, static_cast<std::uint32_t>(length),
                                  access, keep, unmap, "glMapBufferRange"));
    });
    // Throwback32: GL_OES_mapbuffer maps the whole buffer, write-only, and the
    // bytes the guest does not write keep their contents. In an ES 2/3 context
    // that is glMapBufferRange of the whole buffer with read access added (so
    // the shadow starts as a copy). An ES 1 context has only the OES call: its
    // mapping is copied in as the driver left it, which is the buffer's memory.
    registry.Add("glMapBufferOES", [state](HleCall& call) {
        static const auto map_range =
            Gl<void* (*)(unsigned int, std::ptrdiff_t, std::ptrdiff_t, unsigned int)>(
                "glMapBufferRange");
        static const auto unmap = Gl<unsigned char (*)(unsigned int)>("glUnmapBuffer");
        static const auto map_oes = Gl1<void* (*)(unsigned int, unsigned int)>("glMapBufferOES");
        static const auto unmap_oes = Gl1<unsigned char (*)(unsigned int)>("glUnmapBufferOES");
        static const auto get_parameter =
            Gl<void (*)(unsigned int, unsigned int, int*)>("glGetBufferParameteriv");
        constexpr unsigned int kWriteOnly = 0x88B9;  // GL_WRITE_ONLY_OES
        constexpr unsigned int kBufferSize = 0x8764;  // GL_BUFFER_SIZE
        const unsigned int target = call.Arg(0);
        const unsigned int access = call.Arg(1);
        const bool es1 = CurrentClientVersion() == 1;
        int size = 0;
        if (get_parameter != nullptr) {
            get_parameter(target, kBufferSize, &size);
        }
        std::uint8_t* host = nullptr;
        if (es1) {
            if (map_oes != nullptr && unmap_oes != nullptr) {
                // A bad target or access gets the driver's own error.
                host = static_cast<std::uint8_t*>(map_oes(target, access));
            }
        } else if (map_range != nullptr && unmap != nullptr) {
            host = access == kWriteOnly && size > 0
                       ? static_cast<std::uint8_t*>(map_range(target, 0, size, kMapRead | kMapWrite))
                       : static_cast<std::uint8_t*>(map_range(target, 0, size, 0));
        }
        if (host == nullptr || size <= 0) {
            if (host != nullptr) {
                (es1 ? unmap_oes : unmap)(target);
            }
            call.Return(0);
            return;
        }
        call.Return(ShadowMapping(call, *state, target, host, static_cast<std::uint32_t>(size),
                                  kMapWrite, true, es1 ? unmap_oes : unmap, "glMapBufferOES"));
    });
    registry.Add("glFlushMappedBufferRange", [state](HleCall& call) {
        static const auto function =
            Gl<void (*)(unsigned int, std::ptrdiff_t, std::ptrdiff_t)>("glFlushMappedBufferRange");
        if (function == nullptr) {
            return;
        }
        const unsigned int target = call.Arg(0);
        const auto offset = static_cast<std::int32_t>(call.Arg(1));
        const auto length = static_cast<std::int32_t>(call.Arg(2));
        GlesState::Mapping mapping;
        bool found = false;
        {
            const unsigned int buffer = BoundBuffer(target);
            const std::lock_guard lock(state->mutex);
            const auto it = state->mappings.find(buffer);
            if (it != state->mappings.end()) {
                mapping = it->second;
                found = true;
            }
        }
        if (found && offset >= 0 && length > 0 &&
            static_cast<std::uint64_t>(offset) + static_cast<std::uint64_t>(length) <=
                mapping.length) {
            if (const std::byte* shadow = call.Mapped(mapping.guest + offset, length)) {
                std::memcpy(mapping.host + offset, shadow, static_cast<std::size_t>(length));
            }
        }
        function(target, offset, length);
    });
    // glUnmapBufferOES is the same call; an ES 1 context unmaps with the OES
    // call, the only one it has.
    for (const char* name : {"glUnmapBuffer", "glUnmapBufferOES"}) {
    registry.Add(name, [state](HleCall& call) {
        static const auto unmap = Gl<unsigned char (*)(unsigned int)>("glUnmapBuffer");
        static const auto unmap_oes = Gl1<unsigned char (*)(unsigned int)>("glUnmapBufferOES");
        const auto function = CurrentClientVersion() == 1 ? unmap_oes : unmap;
        if (function == nullptr) {
            call.Return(0);
            return;
        }
        const unsigned int target = call.Arg(0);
        GlesState::Mapping mapping;
        bool found = false;
        {
            const unsigned int buffer = BoundBuffer(target);
            const std::lock_guard lock(state->mutex);
            const auto it = state->mappings.find(buffer);
            if (it != state->mappings.end()) {
                mapping = it->second;
                state->mappings.erase(it);
                found = true;
            }
        }
        // An explicit-flush mapping sent its bytes at each flush already.
        if (found && (mapping.access & kMapWrite) != 0 &&
            (mapping.access & kMapFlushExplicit) == 0) {
            if (const std::byte* shadow = call.Mapped(mapping.guest, mapping.length)) {
                std::memcpy(mapping.host, shadow, mapping.length);
            }
        }
        const unsigned char result = function(target);
        if (found) {
            NoteReturnedGlBuffer(mapping.guest, mapping.length, mapping.buffer);
            ReleaseGuestAnonymous(mapping.guest, mapping.length);
        }
        call.Return(result);
    });
    }
    for (const char* name : {"glGetBufferPointerv", "glGetBufferPointervOES"}) {
    registry.Add(name, [state](HleCall& call) {
        constexpr unsigned int kBufferMapPointer = 0x88BD;
        if (call.Arg(1) != kBufferMapPointer) {
            return;
        }
        std::uint32_t value = 0;
        {
            const unsigned int buffer = BoundBuffer(call.Arg(0));
            const std::lock_guard lock(state->mutex);
            const auto it = state->mappings.find(buffer);
            if (it != state->mappings.end()) {
                value = it->second.guest;
            }
        }
        call.CopyOut(call.Arg(2), &value, sizeof(value));
    });
    }
    // GL_QCOM_extended_get: "returns pointer to the buffer chosen with target".
    // The driver's pointer is host memory the guest cannot address; the only
    // guest-visible copy of a buffer's data store is the shadow of a mapped
    // buffer, so that is the answer, and null when the buffer is not mapped.
    registry.Add("glExtGetBufferPointervQCOM", [state](HleCall& call) {
        std::uint32_t value = 0;
        {
            const unsigned int buffer = BoundBuffer(call.Arg(0));
            const std::lock_guard lock(state->mutex);
            const auto it = state->mappings.find(buffer);
            if (it != state->mappings.end()) {
                value = it->second.guest;
            }
        }
        call.CopyOut(call.Arg(1), &value, sizeof(value));
    });

    // Names: queries and transform feedback objects, generated and deleted
    // into a guest array like buffers.
    const auto names = [&registry](const char* name, const char* host_name) {
        const auto function = Gl<void (*)(int, unsigned int*)>(host_name);
        registry.Add(name, [name, function](HleCall& call) {
            if (function == nullptr) {
                return;
            }
            const int count = static_cast<int>(call.Arg(0));
            if (count < 0 || count > 65536) {
                return;
            }
            const std::size_t length = static_cast<std::size_t>(count) * sizeof(unsigned int);
            const Buffer array = GuestBuffer(call, call.Arg(1), length);
            if (!RequireArray(name, call.Arg(1), array, length, count)) {
                return;
            }
            function(count, static_cast<unsigned int*>(array.bytes));
        });
    };
    names("glGenQueries", "glGenQueries");
    names("glDeleteQueries", "glDeleteQueries");
    names("glGenTransformFeedbacks", "glGenTransformFeedbacks");
    names("glDeleteTransformFeedbacks", "glDeleteTransformFeedbacks");

    registry.Add("glBeginQuery", [](HleCall& call) {
        static const auto function = Gl<void (*)(unsigned int, unsigned int)>("glBeginQuery");
        if (function != nullptr) function(call.Arg(0), call.Arg(1));
    });
    registry.Add("glEndQuery", [](HleCall& call) {
        static const auto function = Gl<void (*)(unsigned int)>("glEndQuery");
        if (function != nullptr) function(call.Arg(0));
    });
    registry.Add("glGetQueryObjectuiv", [](HleCall& call) {
        static const auto function =
            Gl<void (*)(unsigned int, unsigned int, unsigned int*)>("glGetQueryObjectuiv");
        if (function == nullptr) {
            return;
        }
        const Buffer out = GuestBuffer(call, call.Arg(2), sizeof(unsigned int));
        if (!RequireArray("glGetQueryObjectuiv", call.Arg(2), out, sizeof(unsigned int), 1)) {
            return;
        }
        function(call.Arg(0), call.Arg(1), static_cast<unsigned int*>(out.bytes));
    });

    registry.Add("glBindTransformFeedback", [](HleCall& call) {
        static const auto function =
            Gl<void (*)(unsigned int, unsigned int)>("glBindTransformFeedback");
        if (function != nullptr) function(call.Arg(0), call.Arg(1));
    });
    registry.Add("glBeginTransformFeedback", [](HleCall& call) {
        static const auto function = Gl<void (*)(unsigned int)>("glBeginTransformFeedback");
        if (function != nullptr) function(call.Arg(0));
    });
    registry.Add("glEndTransformFeedback", [](HleCall&) {
        static const auto function = Gl<void (*)(void)>("glEndTransformFeedback");
        if (function != nullptr) function();
    });
    registry.Add("glTransformFeedbackVaryings", [](HleCall& call) {
        static const auto function =
            Gl<void (*)(unsigned int, int, const char* const*, unsigned int)>(
                "glTransformFeedbackVaryings");
        if (function == nullptr) {
            return;
        }
        const int count = static_cast<int>(call.Arg(1));
        if (count < 0 || count > 1024) {
            return;
        }
        const std::size_t length = static_cast<std::size_t>(count) * sizeof(std::uint32_t);
        const Buffer list = GuestBuffer(call, call.Arg(2), length);
        if (!RequireArray("glTransformFeedbackVaryings", call.Arg(2), list, length, count)) {
            return;
        }
        std::vector<std::string> varyings(static_cast<std::size_t>(count));
        std::vector<const char*> pointers(static_cast<std::size_t>(count));
        for (std::size_t index = 0; index < varyings.size(); ++index) {
            std::uint32_t address = 0;
            std::memcpy(&address, static_cast<const std::byte*>(list.bytes) + index * 4, 4);
            if (!call.ReadCString(address, varyings[index], 4096)) {
                RejectBuffer("glTransformFeedbackVaryings", address, 1);
                return;
            }
            pointers[index] = varyings[index].c_str();
        }
        function(call.Arg(0), count, pointers.data(), call.Arg(3));
    });
    registry.Add("glGetTransformFeedbackVarying", [](HleCall& call) {
        static const auto function =
            Gl<void (*)(unsigned int, unsigned int, int, int*, int*, unsigned int*, char*)>(
                "glGetTransformFeedbackVarying");
        if (function == nullptr) {
            return;
        }
        const int capacity = static_cast<int>(call.Arg(2));
        if (capacity < 0) {
            return;
        }
        const Buffer length = GuestBuffer(call, call.Arg(3), sizeof(int));
        const Buffer size = GuestBuffer(call, call.Arg(4), sizeof(int));
        const Buffer type = GuestBuffer(call, call.Arg(5), sizeof(unsigned int));
        const Buffer name =
            GuestBuffer(call, call.Arg(6), capacity > 0 ? static_cast<std::size_t>(capacity) : 1);
        if (!CheckBuffer("glGetTransformFeedbackVarying", call.Arg(3), length, sizeof(int)) ||
            !RequireArray("glGetTransformFeedbackVarying", call.Arg(4), size, sizeof(int), 1) ||
            !RequireArray("glGetTransformFeedbackVarying", call.Arg(5), type, sizeof(int), 1) ||
            !CheckBuffer("glGetTransformFeedbackVarying", call.Arg(6), name,
                         static_cast<std::size_t>(capacity))) {
            return;
        }
        function(call.Arg(0), call.Arg(1), capacity, static_cast<int*>(length.bytes),
                 static_cast<int*>(size.bytes), static_cast<unsigned int*>(type.bytes),
                 static_cast<char*>(name.bytes));
    });

    registry.Add("glDrawArraysInstanced", [](HleCall& call) {
        static const auto function =
            Gl<void (*)(unsigned int, int, int, int)>("glDrawArraysInstanced");
        if (function == nullptr) {
            return;
        }
        const int first = static_cast<int>(call.Arg(1));
        const int count = static_cast<int>(call.Arg(2));
        const int instances = static_cast<int>(call.Arg(3));
        if (first < 0 || count < 0 || instances < 0) {
            return;
        }
        function(call.Arg(0), first, count, instances);
    });
    registry.Add("glDrawElementsInstanced", [state](HleCall& call) {
        static const auto function =
            Gl<void (*)(unsigned int, int, unsigned int, const void*, int)>(
                "glDrawElementsInstanced");
        if (function == nullptr) {
            return;
        }
        const int count = static_cast<int>(call.Arg(1));
        const int instances = static_cast<int>(call.Arg(4));
        if (count < 0 || instances < 0) {
            return;
        }
        std::uint32_t buffer = 0;
        {
            const std::lock_guard lock(state->mutex);
            buffer = state->element_buffer;
        }
        const std::size_t index_size = IndexSize(call.Arg(2));
        const std::size_t length =
            index_size != 0 ? static_cast<std::size_t>(count) * index_size : 1;
        bool ok = true;
        void* indices =
            OffsetOrPointer(call, call.Arg(3), buffer, length, "glDrawElementsInstanced", &ok);
        if (!ok) {
            return;
        }
        function(call.Arg(0), count, call.Arg(2), indices, instances);
    });
    registry.Add("glVertexAttribDivisor", [](HleCall& call) {
        static const auto function =
            Gl<void (*)(unsigned int, unsigned int)>("glVertexAttribDivisor");
        if (function != nullptr) function(call.Arg(0), call.Arg(1));
    });

    // The rest of the ES 3.x calls whose pointer argument is an offset into a
    // bound buffer or a guest address depending on GL state, or a sync handle.
    // Plain calls go through the forwarders in guest_gles3.cpp.
    auto indices_for = [state](HleCall& call, int count, unsigned int type,
                               std::uint32_t address, const char* name, bool* ok) {
        std::uint32_t buffer = 0;
        {
            const std::lock_guard lock(state->mutex);
            buffer = state->element_buffer;
        }
        const std::size_t index_size = IndexSize(type);
        const std::size_t length =
            index_size != 0 ? static_cast<std::size_t>(count) * index_size : 1;
        return OffsetOrPointer(call, address, buffer, length != 0 ? length : 1, name, ok);
    };
    registry.Add("glDrawRangeElements", [indices_for](HleCall& call) {
        static const auto function =
            Gl<void (*)(unsigned int, unsigned int, unsigned int, int, unsigned int,
                        const void*)>("glDrawRangeElements");
        const int count = static_cast<int>(call.Arg(3));
        if (function == nullptr || count < 0) {
            return;
        }
        bool ok = true;
        void* indices = indices_for(call, count, call.Arg(4), call.Arg(5),
                                    "glDrawRangeElements", &ok);
        if (ok) function(call.Arg(0), call.Arg(1), call.Arg(2), count, call.Arg(4), indices);
    });
    registry.Add("glDrawElementsBaseVertex", [indices_for](HleCall& call) {
        static const auto function =
            Gl<void (*)(unsigned int, int, unsigned int, const void*, int)>(
                "glDrawElementsBaseVertex");
        const int count = static_cast<int>(call.Arg(1));
        if (function == nullptr || count < 0) {
            return;
        }
        bool ok = true;
        void* indices = indices_for(call, count, call.Arg(2), call.Arg(3),
                                    "glDrawElementsBaseVertex", &ok);
        if (ok) function(call.Arg(0), count, call.Arg(2), indices, static_cast<int>(call.Arg(4)));
    });
    registry.Add("glDrawRangeElementsBaseVertex", [indices_for](HleCall& call) {
        static const auto function =
            Gl<void (*)(unsigned int, unsigned int, unsigned int, int, unsigned int, const void*,
                        int)>("glDrawRangeElementsBaseVertex");
        const int count = static_cast<int>(call.Arg(3));
        if (function == nullptr || count < 0) {
            return;
        }
        bool ok = true;
        void* indices = indices_for(call, count, call.Arg(4), call.Arg(5),
                                    "glDrawRangeElementsBaseVertex", &ok);
        if (ok) {
            function(call.Arg(0), call.Arg(1), call.Arg(2), count, call.Arg(4), indices,
                     static_cast<int>(call.Arg(6)));
        }
    });
    // GL_EXT_multi_draw_arrays: count[] and indices[] are guest arrays, and each
    // indices[i] is a guest pointer or an offset into the bound element buffer,
    // so every entry is resolved like glDrawElements' own. The extension is
    // defined as a loop of glDrawElements, so a driver without the call gets
    // that loop.
    registry.Add("glMultiDrawElementsEXT", [indices_for](HleCall& call) {
        static const auto multi =
            Gl<void (*)(unsigned int, const int*, unsigned int, const void* const*, int)>(
                "glMultiDrawElementsEXT");
        static const auto single =
            Gl<void (*)(unsigned int, int, unsigned int, const void*)>("glDrawElements");
        const int draws = static_cast<int>(call.Arg(4));
        if (draws <= 0 || (multi == nullptr && single == nullptr)) {
            return;
        }
        std::vector<int> counts(static_cast<std::size_t>(draws));
        std::vector<std::uint32_t> addresses(counts.size());
        if (!call.CopyIn(call.Arg(1), counts.data(), counts.size() * sizeof(int)) ||
            !call.CopyIn(call.Arg(3), addresses.data(), addresses.size() * 4)) {
            return;
        }
        std::vector<const void*> indices(counts.size());
        for (std::size_t i = 0; i < counts.size(); ++i) {
            if (counts[i] < 0) {
                return;
            }
            bool ok = true;
            indices[i] = indices_for(call, counts[i], call.Arg(2), addresses[i],
                                     "glMultiDrawElementsEXT", &ok);
            if (!ok) {
                return;
            }
        }
        if (multi != nullptr) {
            multi(call.Arg(0), counts.data(), call.Arg(2), indices.data(), draws);
            return;
        }
        for (std::size_t i = 0; i < counts.size(); ++i) {
            single(call.Arg(0), counts[i], call.Arg(2), indices[i]);
        }
    });
    registry.Add("glDrawElementsInstancedBaseVertex", [indices_for](HleCall& call) {
        static const auto function =
            Gl<void (*)(unsigned int, int, unsigned int, const void*, int, int)>(
                "glDrawElementsInstancedBaseVertex");
        const int count = static_cast<int>(call.Arg(1));
        const int instances = static_cast<int>(call.Arg(4));
        if (function == nullptr || count < 0 || instances < 0) {
            return;
        }
        bool ok = true;
        void* indices = indices_for(call, count, call.Arg(2), call.Arg(3),
                                    "glDrawElementsInstancedBaseVertex", &ok);
        if (ok) {
            function(call.Arg(0), count, call.Arg(2), indices, instances,
                     static_cast<int>(call.Arg(5)));
        }
    });
    // ES 3.1 indirect draws read their command from GL_DRAW_INDIRECT_BUFFER;
    // the argument is always an offset into it, never client memory.
    registry.Add("glDrawArraysIndirect", [](HleCall& call) {
        static const auto function =
            Gl<void (*)(unsigned int, const void*)>("glDrawArraysIndirect");
        if (function != nullptr) {
            function(call.Arg(0),
                     reinterpret_cast<const void*>(static_cast<std::uintptr_t>(call.Arg(1))));
        }
    });
    registry.Add("glDrawElementsIndirect", [](HleCall& call) {
        static const auto function =
            Gl<void (*)(unsigned int, unsigned int, const void*)>("glDrawElementsIndirect");
        if (function != nullptr) {
            function(call.Arg(0), call.Arg(1),
                     reinterpret_cast<const void*>(static_cast<std::uintptr_t>(call.Arg(2))));
        }
    });
    registry.Add("glVertexAttribIPointer", [state](HleCall& call) {
        static const auto function =
            Gl<void (*)(unsigned int, int, unsigned int, int, const void*)>(
                "glVertexAttribIPointer");
        if (function == nullptr) {
            return;
        }
        std::uint32_t buffer = 0;
        {
            const std::lock_guard lock(state->mutex);
            buffer = state->array_buffer;
        }
        bool ok = true;
        void* pointer =
            OffsetOrPointer(call, call.Arg(4), buffer, 1, "glVertexAttribIPointer", &ok);
        if (ok) {
            function(call.Arg(0), static_cast<int>(call.Arg(1)), call.Arg(2),
                     static_cast<int>(call.Arg(3)), pointer);
        }
    });
    registry.Add("glReadnPixels", [](HleCall& call) {
        static const auto function =
            Gl<void (*)(int, int, int, int, unsigned int, unsigned int, int, void*)>(
                "glReadnPixels");
        const int capacity = static_cast<int>(call.Arg(6));
        if (function == nullptr || capacity < 0) {
            return;
        }
        const std::size_t length = capacity != 0 ? static_cast<std::size_t>(capacity) : 1;
        const Buffer pixels = PixelBuffer(call, kPixelPackBuffer, call.Arg(7), length);
        if (!CheckBuffer("glReadnPixels", call.Arg(7), pixels, length)) {
            return;
        }
        function(static_cast<int>(call.Arg(0)), static_cast<int>(call.Arg(1)),
                 static_cast<int>(call.Arg(2)), static_cast<int>(call.Arg(3)), call.Arg(4),
                 call.Arg(5), capacity, pixels.bytes);
    });
    // The pointer-labelled object of ES 3.2 is a sync object, and the guest
    // holds the table handle rather than the driver's pointer.
    registry.Add("glObjectPtrLabel", [](HleCall& call) {
        static const auto function =
            Gl<void (*)(const void*, int, const char*)>("glObjectPtrLabel");
        void* sync = FindSync(call.Arg(0), false);
        const int length = static_cast<int>(call.Arg(1));
        const std::size_t bytes = length > 0 ? static_cast<std::size_t>(length) : 1;
        const Buffer label = GuestBuffer(call, call.Arg(2), bytes);
        if (function == nullptr || sync == nullptr ||
            !CheckBuffer("glObjectPtrLabel", call.Arg(2), label, bytes)) {
            return;
        }
        function(sync, length, static_cast<const char*>(label.bytes));
    });
    registry.Add("glGetObjectPtrLabel", [](HleCall& call) {
        static const auto function =
            Gl<void (*)(const void*, int, int*, char*)>("glGetObjectPtrLabel");
        void* sync = FindSync(call.Arg(0), false);
        const int capacity = static_cast<int>(call.Arg(1));
        const std::size_t bytes = capacity > 0 ? static_cast<std::size_t>(capacity) : 1;
        const Buffer length = GuestBuffer(call, call.Arg(2), sizeof(int));
        const Buffer label = GuestBuffer(call, call.Arg(3), bytes);
        if (function == nullptr || sync == nullptr || capacity < 0 ||
            !CheckBuffer("glGetObjectPtrLabel", call.Arg(2), length, sizeof(int)) ||
            !CheckBuffer("glGetObjectPtrLabel", call.Arg(3), label, bytes)) {
            return;
        }
        function(sync, capacity, static_cast<int*>(length.bytes), static_cast<char*>(label.bytes));
    });

    // Sync objects. The 64-bit timeout is the r2:r3 pair.
    registry.Add("glFenceSync", [](HleCall& call) {
        static const auto function = Gl<void* (*)(unsigned int, unsigned int)>("glFenceSync");
        void* sync = function != nullptr ? function(call.Arg(0), call.Arg(1)) : nullptr;
        if (sync == nullptr) {
            call.Return(0);
            return;
        }
        SyncTable& table = Syncs();
        const std::lock_guard lock(table.mutex);
        std::uint32_t handle = table.next++;
        if (handle == 0) {
            handle = table.next++;
        }
        table.objects[handle] = sync;
        call.Return(handle);
    });
    registry.Add("glDeleteSync", [](HleCall& call) {
        static const auto function = Gl<void (*)(void*)>("glDeleteSync");
        void* sync = FindSync(call.Arg(0), true);
        if (function != nullptr && sync != nullptr) function(sync);
    });
    registry.Add("glIsSync", [](HleCall& call) {
        static const auto function = Gl<unsigned char (*)(void*)>("glIsSync");
        void* sync = FindSync(call.Arg(0), false);
        call.Return(function != nullptr && sync != nullptr ? function(sync) : 0);
    });
    registry.Add("glClientWaitSync", [](HleCall& call) {
        static const auto function =
            Gl<unsigned int (*)(void*, unsigned int, std::uint64_t)>("glClientWaitSync");
        constexpr unsigned int kWaitFailed = 0x911D;
        void* sync = FindSync(call.Arg(0), false);
        if (function == nullptr || sync == nullptr) {
            call.Return(kWaitFailed);
            return;
        }
        const std::uint64_t timeout =
            static_cast<std::uint64_t>(call.Arg(2)) | (static_cast<std::uint64_t>(call.Arg(3)) << 32);
        call.Return(function(sync, call.Arg(1), timeout));
    });
    registry.Add("glWaitSync", [](HleCall& call) {
        static const auto function =
            Gl<void (*)(void*, unsigned int, std::uint64_t)>("glWaitSync");
        void* sync = FindSync(call.Arg(0), false);
        if (function == nullptr || sync == nullptr) {
            return;
        }
        const std::uint64_t timeout =
            static_cast<std::uint64_t>(call.Arg(2)) | (static_cast<std::uint64_t>(call.Arg(3)) << 32);
        function(sync, call.Arg(1), timeout);
    });
    registry.Add("glGetSynciv", [](HleCall& call) {
        static const auto function =
            Gl<void (*)(void*, unsigned int, int, int*, int*)>("glGetSynciv");
        void* sync = FindSync(call.Arg(0), false);
        const int capacity = static_cast<int>(call.Arg(2));
        if (function == nullptr || sync == nullptr || capacity < 0) {
            return;
        }
        const std::size_t bytes = static_cast<std::size_t>(capacity) * sizeof(int);
        const Buffer length = GuestBuffer(call, call.Arg(3), sizeof(int));
        const Buffer values = GuestBuffer(call, call.Arg(4), bytes != 0 ? bytes : 1);
        if (!CheckBuffer("glGetSynciv", call.Arg(3), length, sizeof(int)) ||
            !RequireArray("glGetSynciv", call.Arg(4), values, bytes, capacity)) {
            return;
        }
        function(sync, call.Arg(1), capacity, static_cast<int*>(length.bytes),
                 static_cast<int*>(values.bytes));
    });
    RegisterGlesCoreForwarders(registry);
    // The ES 1.1 calls, the extension calls and the extension aliases of core
    // calls, generated from gl.xml; each only where no handler above has the name.
    RegisterGeneratedGlesFunctions(registry);
}

}  // namespace armbat
