// Modified for Throwback32: declares RegisterFastCalls; GL call probe for first-error logging; AAudio; NdkMedia; EGL window surface count; guest mmap-window memory for the GLES layer; the stub for unresolved GL names; the ES 3.x core forwarders; the "gles2" debug switch; a shared file mapping in the guest window and the Vulkan bridge; SetWindowFlagsMethod for ANativeActivity_setWindowFlags; the camera and platform (configuration, choreographer, trace, window lock) forwarders; PumpThreadLooperOnHost for platform callbacks on a guest looper; HleRegistry::AddAlias.
// Also: SetWindowFlagsMethod hands over GuestNatives.setWindowFormat for ANativeActivity_setWindowFormat too; SetGuestNetworkLookup for android_getaddrinfofornetwork; AcquireHostWindow/ReleaseHostWindow; the recent-call ring's fields are relaxed atomics (ThreadSanitizer, host build); SetHostNativeActivity; a by-name call finds its function without a lock or a string copy, and the recent-call ring is one per thread.
#pragma once

#include <cstddef>
#include <array>
#include <atomic>
#include <memory>
#include <mutex>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace armbat {

class A32Machine;
class GuestApk;
class GuestArena;
class GuestHeap;
class GuestMemory;
class GuestKernel;

// One call from guest code into a host implementation.
class HleCall {
public:
    HleCall(A32Machine& machine, GuestArena& arena) : machine_(machine), arena_(arena) {}

    // AAPCS argument: r0..r3, then stacked words.
    std::uint32_t Arg(std::size_t index) const;

    void Return(std::uint32_t value);
    void ReturnPair(std::uint32_t first, std::uint32_t second);
    void ReturnQuad(std::uint32_t r0, std::uint32_t r1, std::uint32_t r2, std::uint32_t r3);

    bool CopyIn(std::uint32_t address, void* destination, std::size_t length) const;
    bool CopyOut(std::uint32_t address, const void* source, std::size_t length);
    bool CopyWithin(std::uint32_t destination, std::uint32_t source, std::size_t length);
    bool CompareWithin(std::uint32_t left, std::uint32_t right, std::size_t length, int* result);
    bool Fill(std::uint32_t address, std::uint8_t value, std::size_t length);
    bool Zero(std::uint32_t address, std::size_t length);

    // Copies a NUL-terminated guest string, at most max_length bytes. Returns
    // false when the terminator is not inside that window or the bytes are not
    // mapped: a truncated string is a fault, not a shorter string.
    bool ReadCString(std::uint32_t address, std::string& out, std::size_t max_length) const;

    // Copies the window strncmp is allowed to look at: stops at the terminator or
    // after max_length bytes, whichever comes first. Returns false only when a
    // byte inside that window is unmapped, so a bounded comparison never reads
    // past its limit.
    bool ReadCStringWindow(std::uint32_t address, std::size_t max_length,
                           std::string& out) const;

    // Length of a NUL-terminated guest string, scanned in place: strlen must not
    // allocate a copy of a string that may be megabytes long.
    bool CStringLength(std::uint32_t address, std::uint64_t& length) const;

    // Host view of a mapped guest range, or nullptr when it is not mapped.
    std::byte* Mapped(std::uint32_t address, std::size_t length);

    // The machine that executed the trap. A handler that has to call back into
    // guest code (pthread_once) needs it.
    A32Machine& Machine() { return machine_; }

    // Guest address of this thread's errno cell. bionic keeps it in slot 2 of
    // the thread pointer block, so it follows the calling thread, not the process.
    std::uint32_t ErrnoCell() const;

private:
    bool ReadString(std::uint32_t address, std::size_t max_length, bool require_terminator,
                    std::string& out) const;

    A32Machine& machine_;
    GuestArena& arena_;
};

using HleFunction = std::function<void(HleCall&)>;

// Resolves imported symbols to guest stubs that trap into host code.
//
// Each imported name gets an 8-byte stub: `SVC #id` followed by `BX LR`. Calling
// code jumps there through the PLT/GOT like any other function; the trap runs the
// host implementation and the `BX LR` returns to the caller. SVC #0 stays
// reserved for "halt the JIT".
class HleRegistry {
public:
    HleRegistry(A32Machine& machine, GuestArena& arena, std::uint32_t stub_base);

    // Maps and fills the stub page, and installs the SVC handler on the machine.
    bool Prepare(std::string* error);

    void Add(std::string name, HleFunction function);

    // A second name for an existing function: `name` gets its own stub that runs
    // a copy of `existing`'s handler (as registered now). No-op when `existing`
    // is not registered.
    void AddAlias(std::string name, std::string_view existing);

    // Guest memory for an imported *variable* rather than a function, such as
    // `stdout`. The import resolves to the returned address, so guest code can
    // load and store the cell like any other global.
    std::uint32_t AddData(std::string name, std::uint32_t size = 4);

    // Anonymous guest memory of at least `size` bytes, 16-byte aligned. Pages are
    // mapped on demand, so this can be called before Prepare(). Once the data
    // area is full the memory comes from the guest's mmap window: a game may
    // keep every string it ever asked Java for. 0 when that is full too, or
    // when no memory manager is wired (SetGuestMemory).
    std::uint32_t AllocateData(std::uint32_t size);

    GuestArena& Arena() { return arena_; }

    // Guest address of the stub for `name`, or 0 if this name is not implemented.
    std::uint32_t Resolve(std::string_view name) const;

    // Name of the most recent HLE call. A hang report is far more useful with the
    // import that was executing than with a bare PC. Returns a copy: the caller
    // is usually another thread, and Dispatch must not hand out a reference to a
    // string it is about to rewrite.
    std::string LastFunctionName() const;

    // The first four arguments of that call: a fault inside an import is almost
    // always a bad pointer in one of these.
    std::array<std::uint32_t, 4> LastFunctionArgs() const;

    // The last few imports, oldest first. A crash deep inside a library is
    // usually explained by which platform calls led to it. With a thread id the
    // list holds only that thread's calls, each prefixed with where it was made.
    std::vector<std::string> RecentFunctions() const;
    std::vector<std::string> RecentFunctions(std::int32_t thread) const;

    // The newest calls of each thread that made one of the last few hundred,
    // newest first: one string per thread, "tid: name@pc ...". Used by the hang
    // watchdog.
    std::vector<std::string> ThreadTails(std::size_t per_thread) const;

    // Adds an entry to the calling thread's ring from outside the HLE table, so a JNI
    // dispatch interleaves with the imports that led to it. The JNI bridge
    // identifies an env call by its table index, and formatting the index into a
    // string on the guest's own thread made every JNI call allocate and take a
    // lock; the ring keeps the number and the name is rendered on demand.
    void RecordJniCall(std::uint32_t index, std::uint32_t pc);

    // Returns a block to the data area. `address` must be one AllocateData
    // handed out; anything else is ignored. Guest code releases strings through
    // ReleaseStringUTFChars, and without reuse a startup-long conversation
    // between the guest and the framework runs the area dry.
    void ReleaseData(std::uint32_t address);

    // The start of the live AllocateData block that holds `address`, or 0.
    // AOSP-style JNI code (libGDX's AndroidGL20) releases an array at
    // base + buffer offset, not at the pointer the Get returned; ART accepts
    // that, so the bridge maps it back to its block.
    std::uint32_t LiveDataBase(std::uint32_t address);

    std::size_t Count() const { return functions_.size(); }

    // The graphics calls that build a shader or issue a draw, as one compact
    // line of name=count pairs. Counted per function on the call path, read
    // here.
    std::string CallSummary() const;

    // Runs after each of the first kGlProbeCalls calls of every gl* import
    // except glGetError, with the import's name and call number. The GLES layer
    // uses it to name the first error each function raises.
    using GlCallProbe = std::function<void(const std::string&, std::uint32_t)>;
    static constexpr std::uint32_t kGlProbeCalls = 64;
    void SetGlCallProbe(GlCallProbe probe) { gl_probe_ = std::move(probe); }

private:
    // One remembered call. `call` is the HLE or JNI table index and a JNI bit.
    struct RecentCall {
        std::uint64_t stamp = 0;
        std::int32_t thread = 0;
        std::uint32_t pc = 0;
        std::uint32_t call = 0;
    };
    // The calls one thread made last (hle.cpp). Only that thread writes it.
    struct CallRing;
    // What a shim's name address stands for. Never changed once published.
    struct NameBinding {
        std::uint32_t address = 0;
        std::uint32_t index = 0;  // kNoFunction: not implemented, answers zero
        std::string name;
    };
    // Per import, filled in by Prepare so a call compares no names.
    struct CallInfo {
        std::atomic<std::uint32_t> count{0};
        bool counted = false;     // a gl*/egl* import, or a Vulkan present
        bool swap = false;        // eglSwapBuffers, vkQueuePresentKHR
        bool probed = false;      // gl* except glGetError
        // Throwback32 (armbat/bench.h): 1 glCompileShader, 2 glLinkProgram, 3
        // glProgramBinary(OES); the dispatch times those calls.
        std::uint8_t bench = 0;
    };

    // The three below are called with data_mutex_ held.
    std::uint32_t TakeFreeData(std::uint32_t size);
    void AddFreeData(std::uint32_t address, std::uint32_t size);
    std::uint32_t GrowData(std::uint32_t size);

    bool Dispatch(std::uint32_t svc, A32Machine& machine);
    bool DispatchIndex(std::uint32_t index, A32Machine& machine);
    // The binding of a shim's name address: from the cache, or made now. Null
    // when the name cannot be read.
    const NameBinding* CachedName(std::uint32_t address) const;
    const NameBinding* BindName(std::uint32_t address, A32Machine& machine);
    // The call number of a counted import (1 for the first call).
    std::uint32_t CensusCall(CallInfo& info, std::uint32_t index) const;
    // The calling thread's ring; null while the thread is exiting.
    CallRing* Ring() const;
    CallRing* AcquireRing() const;
    static void Record(CallRing& ring, std::uint32_t call, std::uint32_t pc);
    // The newest kRecentCount calls, oldest first, of `thread` or of all (0).
    std::vector<RecentCall> RecentCalls(std::int32_t thread) const;
    // The ring whose import is the newest of all; null before the first call.
    const CallRing* LastRing() const;
    std::string DescribeRecent(const RecentCall& entry) const;

    A32Machine& machine_;
    GuestArena& arena_;
    std::uint32_t stub_base_;
    std::uint32_t data_cursor_ = 0;
    std::vector<HleFunction> functions_;
    std::unordered_map<std::string, std::uint32_t> by_name_;
    std::unordered_map<std::string, std::uint32_t> data_by_name_;
    struct DataBlock {
        std::uint32_t address = 0;
        std::uint32_t size = 0;
    };
    std::mutex data_mutex_;
    std::vector<DataBlock> data_free_;
    struct LiveData {
        std::uint32_t size = 0;
        bool own_mapping = false;  // unmapped on release, never reused
    };
    // By address: a pointer into a block finds it among a long game's hundreds
    // of thousands.
    std::map<std::uint32_t, LiveData> data_live_;
    bool data_grown_ = false;
    std::vector<std::string> names_;
    // Prepare() can be called again after more functions are added: the stub
    // page grows with the table, but the SVC handler is installed only once.
    bool handler_installed_ = false;
    static constexpr std::size_t kRecentCount = 512;
    // One per function, allocated when the table is complete; a function added
    // later simply is not counted.
    std::unique_ptr<CallInfo[]> info_;
    std::size_t info_size_ = 0;
    GlCallProbe gl_probe_;
    // The platform shims dispatch by name, and a trampoline always hands over
    // the address of the same name string. The address is the key of this cache,
    // and a hit compares the name the guest has there now with the bound one: a
    // shim library that was closed and another mapped in its place must not run
    // the old one's function. A hit takes no lock and copies nothing.
    static constexpr std::size_t kNameCacheSlots = 4096;
    static constexpr std::size_t kNameCacheProbes = 4;
    static constexpr std::uint32_t kNoFunction = 0xFFFFFFFFu;
    static std::size_t NameSlot(std::uint32_t address) {
        return (address * 2654435761u) >> 20;  // the top 12 bits: 4096 slots
    }
    std::array<std::atomic<const NameBinding*>, kNameCacheSlots> name_cache_{};
    std::mutex name_cache_mutex_;
    // Guarded by name_cache_mutex_. A binding lives as long as the registry: a
    // thread may still be reading one that lost its slot.
    std::deque<NameBinding> bindings_;
    std::unordered_map<std::uint32_t, const NameBinding*> binding_by_address_;
};

// Registers the functions Armbat currently implements: the C memory and string
// routines and the ARM EABI integer division helpers that compiled ARMv7 code
// cannot do without.
void RegisterStandardFunctions(HleRegistry& registry);

// The address a guest passed to abort(), recorded so the container can name
// the function it came from. An ARMv7 image has no unwinder here.
void NoteGuestAbort(std::uint32_t return_address);
std::uint32_t LastGuestAbort();

// The Android platform libraries: assets, configuration, window, looper, input
// and EGL. They need the archive the guest was started from, hence the setter.
void SetGuestApk(GuestApk* apk);

// The guest's allocator. libjnigraphics copies a Java bitmap into guest memory
// and hands the guest its address, which only the guest heap can provide.
void SetGuestHeap(GuestHeap* heap);

// The guest's address-space manager. A whole APK asset goes here: AAsset_getBuffer
// hands the guest a pointer to megabytes of data that stays valid until the asset
// is closed, and the HLE data area is too small to hold a pack's worth of them.
void SetGuestMemory(GuestMemory* memory);

// Throwback32: memory in the guest's mmap window, for host data the guest keeps
// a pointer to across calls (a mapped GL buffer's shadow). 0 when no memory
// manager is wired or the window is full.
std::uint32_t AllocateGuestAnonymous(std::uint32_t length);
void ReleaseGuestAnonymous(std::uint32_t address, std::uint32_t length);

// Throwback32: the guest's copies of mapped GL buffers that went back at the
// unmap, the last 16, so that a crash on one of them can be named. Noted before
// the memory goes, from any thread.
void NoteReturnedGlBuffer(std::uint32_t address, std::uint32_t length, std::uint32_t buffer);
// Writes "the copy of GL buffer 7 (...), unmapped 12 ms ago" when `address` was
// in one. Takes no lock and no memory: the caller is a thread that crashed.
bool DescribeReturnedGlBuffer(std::uint32_t address, char* text, std::size_t size);

// Throwback32: maps `length` bytes of a shareable descriptor (a dma-buf or an
// opaque memory fd from the Vulkan driver) shared into the guest's mmap window,
// so guest stores reach the same pages the GPU sees. 0 when no memory manager
// is wired or the map fails; release with ReleaseGuestAnonymous.
std::uint32_t MapGuestSharedFd(int fd, std::uint32_t length);

// The guest kernel owns the descriptors returned by AAsset_openFileDescriptor.
void SetGuestKernel(GuestKernel* kernel);

// ANativeActivity_setWindowFlags posts Window.setFlags to the UI thread through
// the static GuestNatives.setWindowFlags(Object, int, int), and
// ANativeActivity_setWindowFormat posts Window.setFormat through
// GuestNatives.setWindowFormat(Object, int). A guest thread cannot look an app
// class up, so the JNI layer hands over a global reference to the class (a
// jclass) and the methods (jmethodIDs; null when missing) from a Java thread.
void SetWindowFlagsMethod(void* global_class, void* flags_method, void* format_method);

// Throwback32 root module: the platform's own ANativeActivity behind the guest's one (android.app.NativeActivity
// of the real platform loaded the archive). While set, ANativeActivity_finish, _setWindowFlags and
// _setWindowFormat call libandroid's functions on it, which post to the UI thread as on a device. Null clears it.
void SetHostNativeActivity(void* activity);

// The guest address of libarmbat_net.so's android_getaddrinfofornetwork, which
// the HLE libandroid entry of that name calls (its list is the guest
// allocator's, freed by that library's freeaddrinfo). 0 when it is not loaded.
void SetGuestNetworkLookup(std::uint32_t address);

void RegisterAndroidFunctions(HleRegistry& registry);

// GLES 2.0 entry points, reached through eglGetProcAddress.
void RegisterGlesFunctions(HleRegistry& registry);

// The ES 3.0-3.2 core calls with plain arguments, forwarded to the driver by
// their prototypes. RegisterGlesFunctions calls it after its own handlers.
void RegisterGlesCoreForwarders(HleRegistry& registry);

// Throwback32: the Vulkan bridge. The guest libvulkan.so shim traps into these
// handlers, which convert 32-bit structures and call the host loader. Off
// unless the "vulkan" debug switch (debug.armbat.vulkan) or THROWBACK32_VULKAN=1
// is set; when off the shim is not served and the guest sees no Vulkan.
bool VulkanBridgeEnabled();
void RegisterVulkanFunctions(HleRegistry& registry);

// Debug switch "gles2" (a file in the log directory's switches folder): the
// guest is offered OpenGL ES 2.0 only -- contexts are created as ES 2 and the
// version queries answer 2.0 -- so a renderer's ES 2 path can be compared with
// its ES 3 one on the same build.
bool GlesLimitedToEs2();

// The HLE function eglGetProcAddress hands out for a gl* name the GLES layer
// does not serve: it sets GL_INVALID_OPERATION instead of being a null call.
inline constexpr char kUnresolvedGlName[] = "armbat_gl_unresolved";

// OpenSL ES. Unlike the flat entry points these hand the guest objects with
// vtables of their own, so they are built here instead of forwarded to a host
// engine.
void RegisterOpenslesFunctions(HleRegistry& registry);

// Runs a guest function on a host thread that owns a guest context. The audio
// engine needs it: OpenSL ES delivers buffer-queue callbacks on a thread of its
// own, and an engine's mixer only refills the queue from there. The container is
// the only place that can hand a host thread a guest context, so it injects the
// runner.
using GuestCallRunner =
    std::function<bool(std::uint32_t entry, const std::vector<std::uint32_t>& args)>;
void SetGuestCallRunner(GuestCallRunner runner);

// The file a guest path names, for a platform player that reads it itself;
// see GuestKernel::OpenForHost. -1 without one.
int OpenGuestFile(const std::string& guest_path);

// Stops the thread that delivers those callbacks. Called before the container
// tears down the arena that thread runs on.
void StopGuestCallThread();

// Throwback32: the same runner, with the guest function's r0. The AAudio pump
// needs it to honour a data callback that answers STOP.
using GuestCallResultRunner = std::function<bool(
    std::uint32_t entry, const std::vector<std::uint32_t>& args, std::uint32_t* result)>;
void SetGuestCallResultRunner(GuestCallResultRunner runner);

// Throwback32: AAudio, forwarded to the platform's libaaudio (guest_aaudio.cpp).
void RegisterAaudioFunctions(HleRegistry& registry);

// Stops every AAudio callback pump and closes the host streams. Called before
// the container tears down the arena the pumps run on.
void StopAaudioStreams();

// Throwback32: NdkMedia extractor, codec and format, forwarded to the
// platform's libmediandk (guest_mediandk.cpp).
void RegisterMediandkFunctions(HleRegistry& registry);

// Throwback32: libcamera2ndk (guest_camera.cpp). The manager, camera list,
// characteristics and output containers are the platform's; opening a camera
// is refused with ACAMERA_ERROR_CAMERA_DISABLED, so no device, session or
// request ever exists in the guest.
void RegisterCameraFunctions(HleRegistry& registry);

// Throwback32: libandroid calls forwarded to the platform (guest_platform.cpp):
// AConfiguration, AChoreographer (frame, vsync and refresh-rate callbacks),
// ATrace, ANativeWindow_lock/unlockAndPost, setFrameRate and setBuffersTransform.
void RegisterPlatformFunctions(HleRegistry& registry);

// Throwback32 (guest_android.cpp): the calling thread's guest looper also
// waits on a platform looper prepared on this thread, so a callback the
// platform posts there (the choreographer's frames) runs on this thread inside
// the guest's own ALooper_pollOnce / pollAll, as it does on a device. False
// when the thread has no guest looper or the platform looper is unavailable.
bool PumpThreadLooperOnHost();

// libm, the rest of libc that platform libraries call, and liblog. The bionic
// path needs this for liblog alone: its shim traps __android_log_print by name,
// and without the registration the guest's own diagnostics go nowhere.
void RegisterExtraFunctions(HleRegistry& registry);

// Throwback32: the host half of the memory fast-call shim (tb32_memcpy, ...),
// see runtime/src/hle/fast_calls.cpp.
void RegisterFastCalls(HleRegistry& registry);

// Throwback32: how many EGL window surfaces the guest created. The Java side
// reads it to tell whether an engine took the window it was handed.
std::uint32_t GuestWindowSurfaceCount();

// Throwback32: one platform window reference more or less
// (ANativeWindow_acquire/_release). Null is ignored.
void AcquireHostWindow(void* window);
void ReleaseHostWindow(void* window);

// logd drops a process's own lines once it logs faster than its share allows,
// and the lines it drops are the ones that explain a startup problem. A
// diagnostic category that repeats is capped instead: the first `limit` calls
// are logged and the rest are silently counted.
bool LogAllowed(const char* category, unsigned limit);

// Counts of the graphics calls that build a shader and issue a draw, as one
// compact line: whether a program was ever created and a frame ever drawn.
std::string GraphicsCallSummary();

// The registry a fault report reads: a guest that dies deep inside a library is
// usually explained by the platform calls that led there, and those are only
// known by the registry that recorded them.
void SetDiagnosticRegistry(HleRegistry* registry);

// The last `count` platform calls of one thread, oldest first, each with the
// guest address it was made from. Empty when that thread never made one.
std::vector<std::string> RecentCallsOfThread(std::int32_t thread, std::size_t count);

}  // namespace armbat
