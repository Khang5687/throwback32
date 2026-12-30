// Modified for Throwback32: eglGetProcAddress names that resolve to null are logged as warnings, and gl* ones get the GL error stub; registers AAudio and NdkMedia; NDK sensor API forwarded to the platform; EGL window surfaces counted; mmap-window memory lent to the GLES layer; eglGetConfigs forwarded; eglChooseConfig and eglGetConfigs leave num_config alone on failure, as EGL does; EGL_EXTENSIONS lists only extensions whose entry points the HLE table serves; ALooper_forThread answers the platform looper of a thread that has one (the UI thread), and sources added to it are called back on that thread; eglCreateContext passes the guest's version through; EGL calls are logged at Info; failed swaps are logged, and debug.armbat.glprobe samples the window before a swap; a sensor queue on a platform looper is polled by that looper; the "gles2" debug switch refuses contexts above ES 2; calls past API 24 the shims export (ASharedMemory, AHardwareBuffer, ASystemFontIterator/AFont, android_res_nquery, APerformanceHint, three AMediaDrm calls) answer as the platform does without the feature; shared descriptor maps in the mmap window and the Vulkan bridge registration; ANativeWindow_getFormat asks the platform; ANativeActivity_setWindowFlags posts Window.setFlags through GuestNatives.setWindowFlags; AConfiguration moved to guest_platform.cpp (the platform's own), which is registered here with the camera calls; AAssetDir_rewind; motion events carry their button state; a guest looper can be pumped on a platform looper (PumpThreadLooperOnHost), so platform callbacks such as choreographer frames run in its pollOnce/pollAll; EGL 1.5 and EGL extension calls (generated from egl.xml, platform display/window surface, EGLImage, native client buffer by hand), EGL extension list filtered by egl.xml, attribute lists read pair by pair, eglQueryString cells per display, eglReleaseThread/Wait*/BindAPI/QueryAPI forwarded, eglGetProcAddress null for an extension the driver lacks; a warning when two GL contexts are in use at once or one is made current again after another; the debug.armbat.perf switch logs once a second where the presenting thread's time went; EGL_ANDROID_image_native_buffer and EGL_ANDROID_create_native_client_buffer are kept out of the guest's extension list.
// Also: guest looper sources map ALOOPER_EVENT_* bits to poll bits and back; eglQueryContext, eglBindTexImage/eglReleaseTexImage, eglCreatePixmapSurface, eglCopyBuffers, eglCreatePbufferFromClientBuffer, eglDestroyImageKHR, glEGLImageTarget*OES and EGL_NV_system_time are forwarded; ANativeWindow_toSurface is forwarded; AHardwareBuffer is the platform's (guest_hardware_buffer.cpp), eglGetNativeClientBufferANDROID takes one, and EGL_ANDROID_image_native_buffer and EGL_ANDROID_create_native_client_buffer are offered again; ANativeWindow_acquire/_release reach the platform window, so the reference ANativeWindow_fromSurface hands out is given back; ANativeActivity_finish/_setWindowFlags/_setWindowFormat reach the platform's activity when one is set (SetHostNativeActivity). Also: ANativeActivity_showSoftInput/_hideSoftInput, AMotionEvent_getHistoricalAxisValue/_getActionButton/_getClassification, and the newer calls of guest_newer_api.cpp.
#include <android/log.h>
#include <android/looper.h>
#include <android/sensor.h>
#include <pthread.h>
#include <sys/mman.h>
#include <sys/epoll.h>

#include "armbat/log.h"
#include <dlfcn.h>
#include <dirent.h>
#include <fcntl.h>
#include <poll.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <bit>
#include <chrono>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

#include "armbat/a32_machine.h"
#include "armbat/frame_pacing.h"
#include "armbat/bench.h"
#include "armbat/guest_apk.h"
#include "armbat/guest_arena.h"
#include "armbat/guest_heap.h"
#include "armbat/guest_input.h"
#include "armbat/guest_kernel.h"
#include "armbat/guest_memory.h"
#include "armbat/guest_newer_api.h"
#include "armbat/hardware_buffer.h"
#include "armbat/handles.h"
#include "armbat/hle.h"
#include "armbat/jni_bridge.h"
#include "gles_ext.h"

// The Android platform libraries an ARMv7 native activity imports: assets,
// configuration, window, looper, input and EGL. The Java side of the platform
// runs on the host, so these are served here instead of by the framework.
//
// EGL is forwarded to the host implementation: handles are 32-bit on both sides
// and the only data EGL exchanges are int arrays, which are copied across the
// address-space boundary.

namespace armbat {
namespace {

GuestApk* g_apk = nullptr;
GuestKernel* g_kernel = nullptr;

// The guest's own allocator. libjnigraphics has to hand the guest a buffer it
// can address, and the guest heap is the one allocator that already knows how
// to map pages inside the arena.
GuestHeap* g_heap = nullptr;

// The guest's address-space manager. A whole asset is the one HLE buffer that is
// routinely megabytes: Rovio's themes alone are six, and holding a pack's worth
// of them in the 16 MiB HLE data area ran it dry mid-load, the asset read came
// back empty and the engine took the process down with an uncaught exception.
GuestMemory* g_memory = nullptr;

void Log(const std::string& line) {
    // Per-call platform logging is a trace, not a feature. An engine asks for
    // EGL config attributes thousands of times while it picks a configuration
    // and again on every frame, and the guest's own log shares the container's
    // per-process log quota, so an unbounded trace silences exactly the
    // messages being looked for. Each call name gets a small budget: the first
    // turn of every path stays visible and the total stays bounded.
    static std::mutex mutex;
    static std::unordered_map<std::string, unsigned> counts;
    const std::string name = line.substr(0, line.find('('));
    {
        const std::lock_guard lock(mutex);
        if (++counts[name] > 8) {
            return;
        }
    }
    // Throwback32: Info, so a black window can be read off a normal run: which
    // context and surface each thread made current, in the first few calls.
    ARMBAT_LOG_TEXT(LogLevel::Info, "Armbat", line);
}

// The host window behind a guest handle and one of its dimensions. The window
// belongs to the framework view; the guest only ever learns how big it is.
int WindowExtent(std::uint32_t handle, bool want_height) {
    using Query = int (*)(void*);
    static const Query get_width = [] {
        void* library = ::dlopen("libandroid.so", RTLD_NOW | RTLD_LOCAL);
        return library != nullptr
                   ? reinterpret_cast<Query>(::dlsym(library, "ANativeWindow_getWidth"))
                   : nullptr;
    }();
    static const Query get_height = [] {
        void* library = ::dlopen("libandroid.so", RTLD_NOW | RTLD_LOCAL);
        return library != nullptr
                   ? reinterpret_cast<Query>(::dlsym(library, "ANativeWindow_getHeight"))
                   : nullptr;
    }();
    void* window = LookupHostHandle(handle);
    const Query query = want_height ? get_height : get_width;
    return (window != nullptr && query != nullptr) ? query(window) : 0;
}

// ---- assets ---------------------------------------------------------------

// AAsset has no fields the guest may touch; the guest only ever holds the
// pointer. The container keeps everything behind it.
struct Asset {
	std::string name;
    std::vector<std::uint8_t> data;
    std::uint64_t position = 0;
    bool closed = false;
    // AAsset_getBuffer answers with a pointer into the guest's address space
    // that stays valid until the asset is closed, so the copy is made once and
    // released with the handle. Handing out a fresh block per call exhausts the
    // HLE data area after a few dozen assets -- which is what happened when the
    // engine started reading its resource packs.
    std::uint32_t buffer_cell = 0;
    // Whether the buffer came from the guest's mmap window (large assets) or
    // from the HLE data area (the selftest, where no memory manager is wired).
    bool buffer_mapped = false;
};

std::vector<Asset> g_assets;
// Every asset entry point can be reached from any guest thread at once: the
// engine reads resource packs on a pool of its own. The vectors below are shared
// state, and an unsynchronised push_back reallocating under another thread's
// read is a use-after-free of the host heap, not a guest error.
std::mutex g_asset_mutex;

// A handle that leaves the container is a table index plus one, never zero: the
// guest compares what the platform returned with null, and zero is how it spells
// failure. Slot zero is also the first one the reuse in AAssetManager_open hands
// out, so a raw index made the engine lose whole files at random. The vanilla
// resource pack's manifest was one of them: the open answered zero, the engine
// concluded the pack had no manifest, and the pack stack it builds afterwards
// dereferenced that empty slot.
constexpr std::uint32_t kFirstAssetHandle = 1;

// The slot behind a guest handle, for the asset and the asset directory tables
// alike. A null handle, or one the table does not hold, becomes an index past
// the end so every existing range check keeps working.
std::size_t HandleSlot(std::uint32_t handle) {
    return handle < kFirstAssetHandle ? static_cast<std::size_t>(-1)
                                      : handle - kFirstAssetHandle;
}

// Android's asset implementation rejects seeks outside the asset and rejects
// unknown whence values. Keep the position within [0, length], which also makes
// the following read/remaining-length calculations safe at EOF.
bool SeekAsset(Asset& asset, std::int64_t offset, std::uint32_t whence,
               std::uint64_t* position) {
    std::uint64_t base = 0;
    switch (whence) {
        case SEEK_SET:
            break;
        case SEEK_CUR:
            base = asset.position;
            break;
        case SEEK_END:
            base = asset.data.size();
            break;
        default:
            return false;
    }
    const __int128 target = static_cast<__int128>(base) + offset;
    if (target < 0 || target > static_cast<__int128>(asset.data.size())) {
        return false;
    }
    *position = static_cast<std::uint64_t>(target);
    asset.position = *position;
    return true;
}


// AAssetDir is a name list plus the guest cell the next name is written into:
// the platform owns the returned string until the next call.
struct AssetDir {
    std::vector<std::string> names;
    std::size_t next = 0;
    std::uint32_t cell = 0;
};

constexpr std::uint32_t kAssetDirCell = 512;

std::vector<AssetDir> g_asset_dirs;

// ---- looper ---------------------------------------------------------------
//
// A looper belongs to the thread that prepared it, and only that thread polls
// the sources registered on it. The single global list this replaces let every
// thread see every source: with the input queue among them, several threads
// woke on one touch and raced for the event, so the engine's input thread lost
// touches to whichever thread reached AInputQueue_getEvent first. A wake was
// worse still -- it answered the caller's own ident (1, which is Unity's
// LOOPER_ID_INPUT) instead of ALOOPER_POLL_WAKE (-1), so every wait another
// thread cut short looked like a touch that had already been consumed.

struct LooperSource {
    std::uint32_t fd = 0;
    std::uint32_t ident = 0;
    std::uint32_t events = 0;
    std::uint32_t callback = 0;
    std::uint32_t data = 0;
    // Which ALooper_addFd this is: a callback that answers 0 takes away its own
    // source, not one added for the same descriptor since.
    std::uint32_t serial = 0;
};

struct Looper {
    std::uint32_t handle = 0;
    int wake_read = -1;
    int wake_write = -1;
    // Throwback32: the platform looper this record stands for, or null for a
    // looper the container runs. A platform thread that already loops in Java
    // (the UI thread) has one, and its sources go to it (see HostLooperApi).
    ALooper* host = nullptr;
    // Throwback32: a platform looper prepared on the polling thread (see
    // PumpThreadLooperOnHost), with an epoll set of this looper's own sources
    // registered on it. Null for a looper the platform never needs to reach.
    ALooper* pump = nullptr;
    int pump_epoll = -1;
    // The source the last wait answered by its ident; the next wait looks past
    // it first, so a source nobody drains does not hide the others.
    std::uint32_t answered = 0;
    // One thread waits on the sources and another may attach or detach while it
    // does, so the list is guarded; the wait itself copies it and unlocks.
    std::mutex mutex;
    std::vector<LooperSource> sources;
};

struct LooperTable {
    std::mutex mutex;
    std::unordered_map<std::uint32_t, std::unique_ptr<Looper>> by_handle;
    std::uint32_t next_handle = 1;
};

LooperTable& Loopers() {
    // Deliberately leaked: loopers outlive every other static in the container
    // and a thread may still poll one while the process is unwinding.
    static LooperTable* table = new LooperTable();
    return *table;
}

// The looper of the calling thread, or null before ALooper_prepare.
thread_local Looper* g_thread_looper = nullptr;

// android/looper.h: the answers ALooper_pollOnce and ALooper_pollAll return.
// A loop that switches on these must not mistake a wake for an event: Unity
// reads 1 as LOOPER_ID_INPUT.
constexpr std::int32_t kLooperWake = -1;
constexpr std::int32_t kLooperCallback = -2;
constexpr std::int32_t kLooperTimeout = -3;
constexpr std::int32_t kLooperError = -4;

Looper* LooperForHandle(std::uint32_t handle) {
    if (handle == 0) {
        return g_thread_looper;
    }
    LooperTable& table = Loopers();
    const std::lock_guard lock(table.mutex);
    const auto it = table.by_handle.find(handle);
    return it == table.by_handle.end() ? nullptr : it->second.get();
}

Looper* CreateThreadLooper() {
    LooperTable& table = Loopers();
    std::uint32_t handle = 0;
    {
        const std::lock_guard lock(table.mutex);
        handle = table.next_handle++;
        auto looper = std::make_unique<Looper>();
        looper->handle = handle;
        // The wake pipe is a source of the looper the way it is on a device: a
        // thread asleep in poll() has to leave the wait the moment another
        // thread wakes it, not when its timeout runs out.
        int fds[2] = {-1, -1};
        if (::pipe(fds) == 0) {
            looper->wake_read = fds[0];
            looper->wake_write = fds[1];
            for (const int fd : fds) {
                const int flags = ::fcntl(fd, F_GETFL, 0);
                if (flags >= 0) {
                    ::fcntl(fd, F_SETFL, flags | O_NONBLOCK);
                }
            }
        }
        table.by_handle.emplace(handle, std::move(looper));
    }
    g_thread_looper = LooperForHandle(handle);
    return g_thread_looper;
}

// One descriptor is one source: re-attaching the same queue replaces the entry
// instead of handing one descriptor to two wakes.
void LooperAddSource(Looper& looper, LooperSource source) {
    static std::atomic<std::uint32_t> serial{0};
    source.serial = serial.fetch_add(1, std::memory_order_relaxed) + 1;
    const std::lock_guard lock(looper.mutex);
    for (LooperSource& existing : looper.sources) {
        if (existing.fd == source.fd) {
            existing = source;
            return;
        }
    }
    looper.sources.push_back(source);
}

bool LooperRemoveSource(Looper& looper, std::uint32_t fd) {
    const std::lock_guard lock(looper.mutex);
    const auto end = std::remove_if(looper.sources.begin(), looper.sources.end(),
                                    [fd](const LooperSource& source) {
                                        return source.fd == fd;
                                    });
    if (end == looper.sources.end()) {
        return false;
    }
    looper.sources.erase(end, looper.sources.end());
    return true;
}

bool LooperHasSource(Looper& looper, std::uint32_t serial) {
    const std::lock_guard lock(looper.mutex);
    return std::any_of(looper.sources.begin(), looper.sources.end(),
                       [serial](const LooperSource& source) { return source.serial == serial; });
}

void LooperDropSource(Looper& looper, std::uint32_t serial) {
    const std::lock_guard lock(looper.mutex);
    std::erase_if(looper.sources,
                  [serial](const LooperSource& source) { return source.serial == serial; });
}

// ---- platform loopers (Throwback32) ------------------------------------------
//
// ALooper_forThread on a thread whose loop is the platform's -- the UI thread,
// which Java's Looper.loop drives -- answers that looper on a device. Unity 6
// asks for it there, and with a null answer it leaves its UI-thread task queue
// unbuilt and later posts to it through a null pointer. The guest's sources
// go on the platform looper, and the platform calls them back on that thread,
// which runs the guest function on its own guest context.

struct HostLooperApi {
    using ForThread = ALooper* (*)();
    using AddFd = int (*)(ALooper*, int, int, int, ALooper_callbackFunc, void*);
    using RemoveFd = int (*)(ALooper*, int);
    using Wake = void (*)(ALooper*);

    ForThread for_thread = nullptr;
    AddFd add_fd = nullptr;
    RemoveFd remove_fd = nullptr;
    Wake wake = nullptr;
};

const HostLooperApi& HostLoopers() {
    static const HostLooperApi api = [] {
        HostLooperApi table;
        void* library = ::dlopen("libandroid.so", RTLD_NOW | RTLD_LOCAL);
        if (library == nullptr) {
            return table;
        }
        table.for_thread =
            reinterpret_cast<HostLooperApi::ForThread>(::dlsym(library, "ALooper_forThread"));
        table.add_fd = reinterpret_cast<HostLooperApi::AddFd>(::dlsym(library, "ALooper_addFd"));
        table.remove_fd =
            reinterpret_cast<HostLooperApi::RemoveFd>(::dlsym(library, "ALooper_removeFd"));
        table.wake = reinterpret_cast<HostLooperApi::Wake>(::dlsym(library, "ALooper_wake"));
        return table;
    }();
    return api;
}

// The record that stands for a platform looper, made on first use and kept:
// the guest holds its handle for as long as the thread lives.
Looper* HostBackedLooper(ALooper* host) {
    LooperTable& table = Loopers();
    const std::lock_guard lock(table.mutex);
    for (const auto& [handle, looper] : table.by_handle) {
        if (looper->host == host) {
            return looper.get();
        }
    }
    auto looper = std::make_unique<Looper>();
    looper->handle = table.next_handle++;
    looper->host = host;
    Looper* const result = looper.get();
    table.by_handle.emplace(result->handle, std::move(looper));
    return result;
}

// The guest callback and cookie of one source on a platform looper. The
// platform keeps the pointer until the source goes, and a callback may be
// running on the looper's thread while another thread replaces the source, so
// these are never freed: one per ALooper_addFd, a handful per process.
struct HostLooperSource {
    std::uint32_t callback = 0;
    std::uint32_t data = 0;
};

int HostLooperCallback(int fd, int events, void* cookie) {
    const HostLooperSource source = *static_cast<const HostLooperSource*>(cookie);
    JniBridge* bridge = CurrentJniBridge();
    std::uint32_t keep = 0;
    if (bridge == nullptr ||
        !bridge->CallGuest(source.callback,
                           {static_cast<std::uint32_t>(fd), static_cast<std::uint32_t>(events),
                            source.data},
                           &keep)) {
        ARMBAT_LOG_WARN("Armbat", "looper: no guest context for callback 0x%08x on fd %d",
                        source.callback, fd);
        return 0;  // the platform drops a source whose callback answers 0
    }
    return static_cast<int>(keep);
}

int HostLooperAddFd(Looper& looper, const LooperSource& guest) {
    const HostLooperApi& api = HostLoopers();
    if (api.add_fd == nullptr) {
        return -1;
    }
    if (guest.callback == 0) {
        // An ident source is read by whoever polls the looper; on the platform's
        // own loop nobody does, which is what a device does with it too.
        return api.add_fd(looper.host, static_cast<int>(guest.fd), static_cast<int>(guest.ident),
                          static_cast<int>(guest.events), nullptr,
                          reinterpret_cast<void*>(static_cast<std::uintptr_t>(guest.data)));
    }
    static std::mutex sources_mutex;
    static std::deque<HostLooperSource> sources;
    HostLooperSource* cookie = nullptr;
    {
        const std::lock_guard lock(sources_mutex);
        cookie = &sources.emplace_back(HostLooperSource{guest.callback, guest.data});
    }
    return api.add_fd(looper.host, static_cast<int>(guest.fd), static_cast<int>(guest.ident),
                      static_cast<int>(guest.events), HostLooperCallback, cookie);
}

// The three out parameters a wait fills in. They describe the source that
// fired, and a loop that dispatches through the cookie reads them instead of
// switching on the ident.
//
// They are read once, when the call starts: a guest callback that runs during
// the wait leaves its own r1 behind, and pollAll would write through it.
struct PollOut {
    std::uint32_t fd = 0;
    std::uint32_t events = 0;
    std::uint32_t data = 0;

    explicit PollOut(HleCall& call) : fd(call.Arg(1)), events(call.Arg(2)), data(call.Arg(3)) {}
};

void WritePollResult(HleCall& call, const PollOut& out, std::int32_t fd, std::int32_t events,
                     std::uint32_t data) {
    if (out.fd != 0) {
        call.CopyOut(out.fd, &fd, sizeof(fd));
    }
    if (out.events != 0) {
        call.CopyOut(out.events, &events, sizeof(events));
    }
    if (out.data != 0) {
        call.CopyOut(out.data, &data, sizeof(data));
    }
}

// ---- input -----------------------------------------------------------------
//
// A native activity never looks inside an AInputEvent: the platform keeps the
// event in native memory, hands the archive a pointer, and the archive asks the
// AMotionEvent_* family about it. Here the event lives in the guest, in a slot
// of the HLE data area, and the readers decode that layout.

constexpr std::uint32_t kInputAxes = 48;  // up to AMOTION_EVENT_AXIS_GENERIC_16

struct GuestInputEvent {
    std::int32_t type;
    std::int32_t source;
    std::int32_t device_id;
    std::int32_t action;
    std::int32_t meta_state;
    std::int32_t flags;
    std::int32_t edge_flags;
    std::int32_t key_code;
    std::int32_t repeat_count;
    std::int32_t scan_code;
    std::int32_t pointer_count;
    std::int32_t button_state;  // AMotionEvent_getButtonState
    // The platform reports both in nanoseconds since boot; the host event
    // carries milliseconds, so the reader scales them.
    std::int64_t down_time;
    std::int64_t event_time;
    float axes[kInputAxes];  // InputEvent::axes, all zero when it has none
};
static_assert(sizeof(GuestInputEvent) == 256, "the guest layout is 32-bit");

struct GuestInputPointer {
    std::int32_t id;
    float x;
    float y;
    float raw_x;
    float raw_y;
    float pressure;
    float size;
    float touch_major;
    float touch_minor;
    std::int32_t tool_type;
};
static_assert(sizeof(GuestInputPointer) == 40, "the guest layout is 32-bit");

constexpr std::uint32_t kInputPointers = 16;
constexpr std::uint32_t kInputEventBytes =
    sizeof(GuestInputEvent) + kInputPointers * sizeof(GuestInputPointer);
// A consumer may take many events before it finishes the first; a guest that
// holds more than this finishes none.
constexpr std::uint32_t kInputEventSlots = 256;

struct InputSlot {
    std::uint32_t address = 0;
    bool busy = false;
    std::uint64_t ticket = 0;  // InputEvent::ticket of the event it holds
};

std::vector<InputSlot> g_input_slots;
std::mutex g_input_mutex;

// A source's events are ALOOPER_EVENT_* bits, which are not poll()'s: OUTPUT is
// 2 (POLLPRI), ERROR 4 (POLLOUT), HANGUP 8 (POLLERR). Waits ask for the poll
// bits, and what fired goes back to the guest as ALOOPER_EVENT_* bits.
short PollBitsFor(std::uint32_t looper_events) {
    short bits = 0;
    if ((looper_events & ALOOPER_EVENT_INPUT) != 0) {
        bits |= POLLIN;
    }
    if ((looper_events & ALOOPER_EVENT_OUTPUT) != 0) {
        bits |= POLLOUT;
    }
    return bits;  // poll() reports errors and hangups unasked, as the platform does
}

std::uint32_t LooperBitsFor(short poll_events) {
    std::uint32_t bits = 0;
    if ((poll_events & POLLIN) != 0) {
        bits |= ALOOPER_EVENT_INPUT;
    }
    if ((poll_events & POLLOUT) != 0) {
        bits |= ALOOPER_EVENT_OUTPUT;
    }
    if ((poll_events & POLLERR) != 0) {
        bits |= ALOOPER_EVENT_ERROR;
    }
    if ((poll_events & POLLHUP) != 0) {
        bits |= ALOOPER_EVENT_HANGUP;
    }
    if ((poll_events & POLLNVAL) != 0) {
        bits |= ALOOPER_EVENT_INVALID;
    }
    return bits;
}

// One wait on the guest's own sources of a looper (its wake pipe and the
// descriptors added to it). ALOOPER_POLL_CALLBACK means "a source ran, the
// wait is not over": ALooper_pollAll drains those and only then answers.
std::int32_t PollGuestSources(HleCall& call, const PollOut& out, Looper* looper,
                              const std::vector<LooperSource>& sources, std::int32_t timeout) {
    std::vector<struct pollfd> fds;
    fds.reserve(sources.size() + 1);
    fds.push_back(pollfd{looper->wake_read, POLLIN, 0});
    for (const LooperSource& source : sources) {
        fds.push_back(pollfd{static_cast<int>(source.fd), PollBitsFor(source.events), 0});
    }
    const int ready = ::poll(fds.data(), fds.size(), timeout);
    if (ready < 0) {
        if (errno == EINTR) {
            // The container's wakeup signal interrupted the wait because a
            // guest signal is queued on this thread; the handler runs at the
            // next safe point. That is how a parked thread is reached at all,
            // so it cannot be reported as a looper failure: the platform
            // answers ALOOPER_POLL_WAKE for an interrupted wait, and a loop
            // that treats an error as fatal would stop reading the queue for
            // the rest of the session.
            WritePollResult(call, out, -1, 0, 0);
            call.Return(static_cast<std::uint32_t>(kLooperWake));
            return kLooperWake;
        }
        call.Return(static_cast<std::uint32_t>(kLooperError));
        return kLooperError;
    }
    if (ready == 0) {
        call.Return(static_cast<std::uint32_t>(kLooperTimeout));
        return kLooperTimeout;
    }
    if (fds[0].revents != 0) {
        char buffer[64];
        while (::read(looper->wake_read, buffer, sizeof(buffer)) > 0) {
        }
        WritePollResult(call, out, -1, 0, 0);
        call.Return(static_cast<std::uint32_t>(kLooperWake));
        return kLooperWake;
    }
    // Every ready callback runs, as on a device. One may add or remove sources,
    // so the entries come from the copy this wait polled, a source that is gone
    // by its turn is passed over, and the set is rebuilt by the next wait.
    bool ran = false;
    for (std::size_t i = 1; i < fds.size(); ++i) {
        const LooperSource& source = sources[i - 1];
        if (fds[i].revents == 0 || source.callback == 0 || !LooperHasSource(*looper, source.serial)) {
            continue;
        }
        ran = true;
        const std::uint32_t keep = call.Machine().CallNested(
            source.callback, {source.fd, LooperBitsFor(fds[i].revents), source.data});
        if (keep == 0) {
            LooperDropSource(*looper, source.serial);
        }
    }
    std::size_t first = 0;
    for (std::size_t i = 0; i < sources.size(); ++i) {
        if (sources[i].serial == looper->answered) {
            first = i + 1;
        }
    }
    for (std::size_t step = 0; step < sources.size(); ++step) {
        const std::size_t i = (first + step) % sources.size();
        const LooperSource& source = sources[i];
        if (fds[i + 1].revents == 0 || source.callback != 0 || (ran && !LooperHasSource(*looper, source.serial))) {
            continue;
        }
        looper->answered = source.serial;
        WritePollResult(call, out, static_cast<std::int32_t>(source.fd),
                        static_cast<std::int32_t>(LooperBitsFor(fds[i + 1].revents)), source.data);
        call.Return(source.ident);
        return static_cast<std::int32_t>(source.ident);
    }
    const std::int32_t answer = ran ? kLooperCallback : kLooperTimeout;
    call.Return(static_cast<std::uint32_t>(answer));
    return answer;
}

// ---- platform pump (Throwback32) ---------------------------------------------
//
// The choreographer delivers frames through the platform looper of the thread
// that asked for it, but a guest thread loops on its guest looper: Swappy's
// choreographer thread runs ALooper_prepare, AChoreographer_getInstance and
// then ALooper_pollAll for good. A pumped looper waits on the platform looper
// instead, with the guest's own sources gathered in one epoll descriptor
// registered there. The platform runs its callbacks (frames, refresh-rate
// changes, its own messages) on this thread during the wait, and a ready guest
// source ends the wait so the guest's poll answers it the usual way.

thread_local bool t_guest_sources_ready = false;

int PumpReadyCallback(int, int, void*) {
    t_guest_sources_ready = true;
    return 1;  // keep the source
}

std::int32_t PollPumped(HleCall& call, const PollOut& out, Looper& looper,
                        const std::vector<LooperSource>& sources, std::int32_t timeout) {
    // The guest's sources change between waits, and a closed descriptor leaves
    // an epoll set by itself, so every wait rebuilds the set. Only this thread
    // polls the looper, so the record of what is in the set is per thread.
    static thread_local std::vector<int> registered;
    for (const int fd : registered) {
        ::epoll_ctl(looper.pump_epoll, EPOLL_CTL_DEL, fd, nullptr);
    }
    registered.clear();
    // The same bits the guest-source poll asks for, so both agree on what
    // "ready" means (EPOLLIN and EPOLLOUT are POLLIN and POLLOUT).
    const auto add = [&looper](int fd, std::uint32_t events) {
        epoll_event event{};
        event.events = events;
        event.data.fd = fd;
        if (::epoll_ctl(looper.pump_epoll, EPOLL_CTL_ADD, fd, &event) == 0) {
            registered.push_back(fd);
        }
    };
    add(looper.wake_read, EPOLLIN);
    for (const LooperSource& source : sources) {
        add(static_cast<int>(source.fd), static_cast<std::uint16_t>(PollBitsFor(source.events)));
    }
    const auto start = std::chrono::steady_clock::now();
    for (;;) {
        std::int32_t wait = timeout;
        if (timeout > 0) {
            const auto spent = std::chrono::duration_cast<std::chrono::milliseconds>(
                                   std::chrono::steady_clock::now() - start)
                                   .count();
            wait = spent >= timeout ? 0 : static_cast<std::int32_t>(timeout - spent);
        }
        t_guest_sources_ready = false;
        const int result = ALooper_pollOnce(wait, nullptr, nullptr, nullptr);
        const bool guest_ready = t_guest_sources_ready;
        t_guest_sources_ready = false;
        if (guest_ready) {
            const std::int32_t answer = PollGuestSources(call, out, &looper, sources, 0);
            if (answer != kLooperTimeout) {
                return answer;
            }
        }
        if (result == ALOOPER_POLL_CALLBACK && !guest_ready) {
            // A platform callback ran on this thread (a frame, a message).
            call.Return(static_cast<std::uint32_t>(kLooperCallback));
            return kLooperCallback;
        }
        if (result == ALOOPER_POLL_WAKE) {
            WritePollResult(call, out, -1, 0, 0);
            call.Return(static_cast<std::uint32_t>(kLooperWake));
            return kLooperWake;
        }
        if (result == ALOOPER_POLL_TIMEOUT || wait == 0) {
            call.Return(static_cast<std::uint32_t>(kLooperTimeout));
            return kLooperTimeout;
        }
        if (result != ALOOPER_POLL_CALLBACK) {
            call.Return(static_cast<std::uint32_t>(kLooperError));
            return kLooperError;
        }
        // Only the guest set fired, and its poll found nothing after all:
        // the wait goes on.
    }
}

// One wait on this thread's looper: the guest's sources, and the platform's
// callbacks as well once the looper is pumped.
std::int32_t PollLooperOnce(HleCall& call, const PollOut& out, std::int32_t timeout) {
    Looper* looper = g_thread_looper;
    if (looper == nullptr) {
        looper = CreateThreadLooper();
    }
    if (looper == nullptr) {
        call.Return(static_cast<std::uint32_t>(kLooperError));
        return kLooperError;
    }
    // The wait and the dispatch read one copy of the source list, so a source
    // attached or detached while this thread is asleep cannot shift the index
    // that names the descriptor which fired.
    std::vector<LooperSource> sources;
    {
        const std::lock_guard lock(looper->mutex);
        sources = looper->sources;
    }
    if (looper->pump != nullptr) {
        return PollPumped(call, out, *looper, sources, timeout);
    }
    return PollGuestSources(call, out, looper, sources, timeout);
}

bool PumpCurrentLooper() {
    Looper* const looper = g_thread_looper;
    // A platform-backed looper is the platform's already, and its thread loops
    // in Java.
    if (looper == nullptr || looper->host != nullptr) {
        return false;
    }
    if (looper->pump != nullptr) {
        return true;
    }
    ALooper* const host = ALooper_prepare(0);
    if (host == nullptr) {
        return false;
    }
    const int epoll = ::epoll_create1(EPOLL_CLOEXEC);
    if (epoll < 0) {
        return false;
    }
    if (ALooper_addFd(host, epoll, ALOOPER_POLL_CALLBACK, ALOOPER_EVENT_INPUT, PumpReadyCallback,
                      nullptr) != 1) {
        ::close(epoll);
        return false;
    }
    ALooper_acquire(host);
    looper->pump_epoll = epoll;
    looper->pump = host;
    ARMBAT_LOG_INFO("Armbat", "looper: tid %d's guest looper %u now waits on its platform looper",
                    ::gettid(), looper->handle);
    return true;
}

std::uint32_t StoreInputEvent(HleRegistry& registry, const InputEvent& event) {
    const std::lock_guard lock(g_input_mutex);
    InputSlot* slot = nullptr;
    for (InputSlot& candidate : g_input_slots) {
        if (!candidate.busy) {
            slot = &candidate;
            break;
        }
    }
    if (slot == nullptr) {
        if (g_input_slots.size() >= kInputEventSlots) {
            return 0;
        }
        g_input_slots.push_back(InputSlot{});
        slot = &g_input_slots.back();
        slot->address = registry.AllocateData(kInputEventBytes);
        if (slot->address == 0) {
            g_input_slots.pop_back();
            return 0;
        }
    }
    auto* memory = reinterpret_cast<std::uint8_t*>(registry.Arena().Ptr(slot->address));
    if (memory == nullptr) {
        return 0;
    }
    GuestInputEvent header{};
    header.type = event.type;
    header.source = event.source;
    header.device_id = event.device_id;
    header.action = event.action;
    header.meta_state = event.meta_state;
    header.button_state = event.button_state;
    header.flags = event.flags;
    header.edge_flags = event.edge_flags;
    header.key_code = event.key_code;
    header.repeat_count = event.repeat_count;
    header.scan_code = event.scan_code;
    header.pointer_count = static_cast<std::int32_t>(std::min<std::size_t>(
        event.pointers.size(), kInputPointers));
    header.down_time = event.down_time;
    header.event_time = event.event_time;
    std::copy_n(event.axes.begin(), std::min<std::size_t>(event.axes.size(), kInputAxes), header.axes);
    std::memcpy(memory, &header, sizeof(header));
    for (std::uint32_t index = 0; index < kInputPointers; ++index) {
        GuestInputPointer pointer{};
        if (index < event.pointers.size()) {
            const InputPointer& source = event.pointers[index];
            pointer.id = source.id;
            pointer.x = source.x;
            pointer.y = source.y;
            pointer.raw_x = source.raw_x;
            pointer.raw_y = source.raw_y;
            pointer.pressure = source.pressure;
            pointer.size = source.size;
            pointer.touch_major = source.touch_major;
            pointer.touch_minor = source.touch_minor;
            pointer.tool_type = source.tool_type;
        }
        std::memcpy(memory + sizeof(header) + index * sizeof(pointer), &pointer, sizeof(pointer));
    }
    slot->busy = true;
    slot->ticket = event.ticket;
    return slot->address;
}

// Frees the event's slot and answers its ticket, 0 when it has none.
std::uint64_t ReleaseInputEvent(std::uint32_t address) {
    if (address == 0) {
        return 0;
    }
    const std::lock_guard lock(g_input_mutex);
    for (InputSlot& slot : g_input_slots) {
        if (slot.address == address) {
            slot.busy = false;
            return std::exchange(slot.ticket, 0);
        }
    }
    return 0;
}

const GuestInputEvent* InputEventAt(HleCall& call, std::uint32_t address) {
    if (address == 0) {
        return nullptr;
    }
    return reinterpret_cast<const GuestInputEvent*>(
        call.Mapped(address, sizeof(GuestInputEvent)));
}

const GuestInputEvent* MotionEventAt(HleCall& call, std::uint32_t address) {
    const GuestInputEvent* event = InputEventAt(call, address);
    return event != nullptr && event->type == 2 ? event : nullptr;
}

const GuestInputEvent* KeyEventAt(HleCall& call, std::uint32_t address) {
    const GuestInputEvent* event = InputEventAt(call, address);
    return event != nullptr && event->type == 1 ? event : nullptr;
}

const GuestInputPointer* InputPointerAt(HleCall& call, std::uint32_t address,
                                        std::uint32_t index) {
    const GuestInputEvent* event = MotionEventAt(call, address);
    if (event == nullptr || index >= kInputPointers ||
        index >= static_cast<std::uint32_t>(event->pointer_count)) {
        return nullptr;
    }
    const auto* pointers = reinterpret_cast<const GuestInputPointer*>(call.Mapped(
        address + sizeof(GuestInputEvent), sizeof(GuestInputPointer) * kInputPointers));
    return pointers != nullptr ? &pointers[index] : nullptr;
}

void ReturnFloat(HleCall& call, float value) {
    call.Return(std::bit_cast<std::uint32_t>(value));
}

// ---- EGL ------------------------------------------------------------------

void* EglSymbol(const char* name) {
    static void* library = dlopen("libEGL.so", RTLD_NOW | RTLD_LOCAL);
    return library != nullptr ? dlsym(library, name) : nullptr;
}

// Throwback32: an EGL call by name: libEGL's export, else (an extension it
// does not export) the host eglGetProcAddress.
void* EglProc(const char* name) {
    if (void* symbol = EglSymbol(name)) {
        return symbol;
    }
    using GetProcAddress = void* (*)(const char*);
    static const auto get_proc = reinterpret_cast<GetProcAddress>(EglSymbol("eglGetProcAddress"));
    return get_proc != nullptr ? get_proc(name) : nullptr;
}

// ---- frame probe (Throwback32) ------------------------------------------------
//
// The switch debug.armbat.glprobe (see LogSwitch): an empty file
// <log directory>/switches/debug.armbat.glprobe before a run, or the system
// property of that name. On a few swaps the
// window's back buffer is sampled just before it is presented, and the log
// gets the average colour with the state around it: a frame drawn black, a
// frame drawn into something else, and a thread with no surface current all
// look the same on screen and different here. Debug only: the probe's own GL
// calls can take a GL error the guest has not read yet.
bool FrameProbeEnabled() {
    static const bool enabled = [] {
        const std::string value = LogSwitch("debug.armbat.glprobe");
        const bool on = !value.empty() && value[0] != '0';
        if (on) {
            ARMBAT_LOG_INFO("Armbat", "glprobe: on");
        }
        return on;
    }();
    return enabled;
}

void* GlesSymbol(const char* name) {
    static void* library = dlopen("libGLESv3.so", RTLD_NOW | RTLD_LOCAL);
    return library != nullptr ? dlsym(library, name) : nullptr;
}

void ProbeFrame(void* display, void* surface) {
    static std::atomic<std::uint32_t> swaps{0};
    const std::uint32_t swap = swaps.fetch_add(1, std::memory_order_relaxed) + 1;
    if (swap > 3 && swap != 30 && swap % 600 != 0) {
        return;
    }
    using GetIntegerv = void (*)(unsigned int, int*);
    using BindFramebuffer = void (*)(unsigned int, unsigned int);
    using CheckStatus = unsigned int (*)(unsigned int);
    using PixelStorei = void (*)(unsigned int, int);
    using ReadPixels = void (*)(int, int, int, int, unsigned int, unsigned int, void*);
    using GetError = unsigned int (*)();
    using QuerySurface = int (*)(void*, void*, int, int*);
    using GetCurrentSurface = void* (*)(int);
    static const auto get_integer = reinterpret_cast<GetIntegerv>(GlesSymbol("glGetIntegerv"));
    static const auto bind = reinterpret_cast<BindFramebuffer>(GlesSymbol("glBindFramebuffer"));
    static const auto check =
        reinterpret_cast<CheckStatus>(GlesSymbol("glCheckFramebufferStatus"));
    static const auto store = reinterpret_cast<PixelStorei>(GlesSymbol("glPixelStorei"));
    static const auto read = reinterpret_cast<ReadPixels>(GlesSymbol("glReadPixels"));
    static const auto get_error = reinterpret_cast<GetError>(GlesSymbol("glGetError"));
    static const auto query = reinterpret_cast<QuerySurface>(EglSymbol("eglQuerySurface"));
    static const auto current_surface =
        reinterpret_cast<GetCurrentSurface>(EglSymbol("eglGetCurrentSurface"));
    if (get_integer == nullptr || bind == nullptr || check == nullptr || store == nullptr ||
        read == nullptr || get_error == nullptr || query == nullptr ||
        current_surface == nullptr) {
        return;
    }
    int width = 0;
    int height = 0;
    query(display, surface, 0x3057, &width);   // EGL_WIDTH
    query(display, surface, 0x3056, &height);  // EGL_HEIGHT
    void* const drawing = current_surface(0x3059);  // EGL_DRAW
    int draw_binding = 0;
    int read_binding = 0;
    int pack_alignment = 4;
    get_integer(0x8ca6, &draw_binding);    // GL_DRAW_FRAMEBUFFER_BINDING
    get_integer(0x8caa, &read_binding);    // GL_READ_FRAMEBUFFER_BINDING
    get_integer(0x0d05, &pack_alignment);  // GL_PACK_ALIGNMENT
    constexpr unsigned int kReadFramebuffer = 0x8ca8;
    bind(kReadFramebuffer, 0);
    const unsigned int status = check(kReadFramebuffer);
    store(0x0d05, 1);
    // A 5x5 grid of single pixels: enough to tell black from a picture.
    unsigned int sum[4] = {};
    int lit = 0;
    std::uint8_t center[4] = {};
    for (int row = 0; row < 5; ++row) {
        for (int column = 0; column < 5; ++column) {
            std::uint8_t pixel[4] = {};
            read((2 * column + 1) * width / 10, (2 * row + 1) * height / 10, 1, 1,
                 0x1908 /*GL_RGBA*/, 0x1401 /*GL_UNSIGNED_BYTE*/, pixel);
            for (int c = 0; c < 4; ++c) {
                sum[c] += pixel[c];
            }
            if ((pixel[0] | pixel[1] | pixel[2]) != 0) {
                ++lit;
            }
            if (row == 2 && column == 2) {
                std::memcpy(center, pixel, sizeof(center));
            }
        }
    }
    store(0x0d05, pack_alignment);
    bind(kReadFramebuffer, static_cast<unsigned int>(read_binding));
    const unsigned int error = get_error();
    ARMBAT_LOG_INFO("Armbat",
                    "glprobe: swap %u tid %d surface %dx%d (%s current) draw fb %d, window "
                    "status 0x%04x, 25 samples avg rgba %u,%u,%u,%u, %d not black, center "
                    "%02x%02x%02x%02x, error 0x%04x",
                    swap, ::gettid(), width, height, drawing == surface ? "is" : "NOT",
                    draw_binding, status, sum[0] / 25, sum[1] / 25, sum[2] / 25, sum[3] / 25,
                    lit, center[0], center[1], center[2], center[3], error);
}

// ---- frame pacing (Throwback32) ----------------------------------------------
//
// The switch debug.armbat.perf: once a second the log says where the time of
// the thread that presents went, which tells a game that holds its own frame
// rate from one the container slows down:
//   perf: 30 swaps by tid 812 UnityMain: cpu 310 ms, in swap 40 ms, elsewhere
//   650 ms; process cpu 145%; busiest 812 UnityMain 31%, 840 Worker 12%, ...
// "in swap" is time inside the host eglSwapBuffers (vsync, GPU back-pressure).
// "elsewhere" is the rest of the second: the guest sleeping or waiting on a
// lock or a file. A thread near 1000 ms of cpu is CPU-bound; one with little
// cpu and little time in swap sleeps by its own choice.
bool PacingEnabled() {
    static const bool enabled = [] {
        const std::string value = LogSwitch("debug.armbat.perf");
        const bool on = !value.empty() && value[0] != '0';
        if (on) {
            ARMBAT_LOG_INFO("Armbat", "perf: on");
        }
        return on;
    }();
    return enabled;
}

struct Pacing {
    std::atomic<std::uint64_t> swaps{0};
    std::atomic<std::uint64_t> swap_ns{0};
    std::atomic<int> tid{0};
    std::atomic<std::uint64_t> thread_cpu_ns{0};  // the presenting thread's, at its last swap
};

Pacing& PacingState() {
    static Pacing* pacing = new Pacing();
    return *pacing;
}

// utime + stime in clock ticks, and the thread's name, from a /proc stat file.
bool ReadStatTicks(const std::string& path, std::uint64_t* ticks, std::string* name) {
    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        return false;
    }
    char text[512];
    const ssize_t length = ::read(fd, text, sizeof(text) - 1);
    ::close(fd);
    if (length <= 0) {
        return false;
    }
    text[length] = '\0';
    const char* open = std::strchr(text, '(');
    const char* close = std::strrchr(text, ')');
    if (open == nullptr || close == nullptr || close < open) {
        return false;
    }
    if (name != nullptr) {
        name->assign(open + 1, close);
    }
    // After the name: state is field 3, utime 14 and stime 15.
    const char* p = close + 2;
    unsigned long long utime = 0;
    unsigned long long stime = 0;
    for (int field = 3; field <= 15 && *p != '\0'; ++field) {
        if (field == 14) {
            utime = std::strtoull(p, nullptr, 10);
        } else if (field == 15) {
            stime = std::strtoull(p, nullptr, 10);
        }
        p = std::strchr(p, ' ');
        if (p == nullptr) {
            break;
        }
        ++p;
    }
    *ticks = utime + stime;
    return true;
}

[[noreturn]] void PacingLoop() {
    Pacing& pacing = PacingState();
    const long hz = ::sysconf(_SC_CLK_TCK) > 0 ? ::sysconf(_SC_CLK_TCK) : 100;
    std::uint64_t last_swaps = 0;
    std::uint64_t last_swap_ns = 0;
    std::uint64_t last_cpu_ns = 0;
    int last_tid = 0;
    std::uint64_t last_process = 0;
    std::map<int, std::uint64_t> last_threads;
    auto last_time = std::chrono::steady_clock::now();
    ReadStatTicks("/proc/self/stat", &last_process, nullptr);
    for (;;) {
        std::this_thread::sleep_for(std::chrono::seconds(1));
        const auto now = std::chrono::steady_clock::now();
        const double wall_ms =
            std::chrono::duration<double, std::milli>(now - last_time).count();
        last_time = now;
        const std::uint64_t swaps = pacing.swaps.load(std::memory_order_relaxed);
        const std::uint64_t swap_ns = pacing.swap_ns.load(std::memory_order_relaxed);
        const std::uint64_t cpu_ns = pacing.thread_cpu_ns.load(std::memory_order_relaxed);
        const int tid = pacing.tid.load(std::memory_order_relaxed);

        std::uint64_t process = 0;
        ReadStatTicks("/proc/self/stat", &process, nullptr);
        const double process_ms = static_cast<double>(process - last_process) * 1000.0 / hz;
        last_process = process;

        // Every thread's share of this second, busiest first.
        std::map<int, std::uint64_t> threads;
        std::vector<std::pair<std::uint64_t, std::string>> busiest;
        std::string presenter_name;
        if (DIR* dir = ::opendir("/proc/self/task")) {
            while (const dirent* entry = ::readdir(dir)) {
                const int task = std::atoi(entry->d_name);
                if (task <= 0) {
                    continue;
                }
                std::uint64_t ticks = 0;
                std::string name;
                if (!ReadStatTicks("/proc/self/task/" + std::string(entry->d_name) + "/stat",
                                   &ticks, &name)) {
                    continue;
                }
                threads[task] = ticks;
                if (task == tid) {
                    presenter_name = name;
                }
                const auto before = last_threads.find(task);
                const std::uint64_t used = before != last_threads.end() && ticks >= before->second
                                               ? ticks - before->second
                                               : 0;
                if (used > 0) {
                    busiest.emplace_back(used, std::to_string(task) + " " + name);
                }
            }
            ::closedir(dir);
        }
        last_threads.swap(threads);
        std::sort(busiest.begin(), busiest.end(),
                  [](const auto& a, const auto& b) { return a.first > b.first; });
        std::string top;
        for (std::size_t i = 0; i < busiest.size() && i < 4; ++i) {
            top += (i == 0 ? " " : ", ") + busiest[i].second + " " +
                   std::to_string(busiest[i].first * 100 / hz) + "%";
        }

        if (swaps != last_swaps) {
            const double frame_cpu_ms =
                tid == last_tid ? static_cast<double>(cpu_ns - last_cpu_ns) / 1e6 : 0.0;
            const double in_swap_ms = static_cast<double>(swap_ns - last_swap_ns) / 1e6;
            const double elsewhere = std::max(0.0, wall_ms - frame_cpu_ms - in_swap_ms);
            ARMBAT_LOG_INFO("Armbat",
                            "perf: %llu swaps by tid %d %s: cpu %.0f ms, in swap %.0f ms, "
                            "elsewhere %.0f ms of %.0f; process cpu %.0f%%; busiest%s",
                            static_cast<unsigned long long>(swaps - last_swaps), tid,
                            presenter_name.c_str(), frame_cpu_ms, in_swap_ms, elsewhere,
                            wall_ms, process_ms * 100.0 / wall_ms, top.c_str());
        }
        last_swaps = swaps;
        last_swap_ns = swap_ns;
        last_cpu_ns = cpu_ns;
        last_tid = tid;
    }
}

// Called by the presenting thread around its host swap.
void NotePacing(std::uint64_t in_swap_ns) {
    static std::once_flag started;
    std::call_once(started, [] { std::thread(PacingLoop).detach(); });
    Pacing& pacing = PacingState();
    timespec cpu{};
    ::clock_gettime(CLOCK_THREAD_CPUTIME_ID, &cpu);
    pacing.tid.store(static_cast<int>(::gettid()), std::memory_order_relaxed);
    pacing.thread_cpu_ns.store(static_cast<std::uint64_t>(cpu.tv_sec) * 1000000000ull +
                                   static_cast<std::uint64_t>(cpu.tv_nsec),
                               std::memory_order_relaxed);
    pacing.swap_ns.fetch_add(in_swap_ns, std::memory_order_relaxed);
    pacing.swaps.fetch_add(1, std::memory_order_relaxed);
}

// An EGLint attribute list, read pair by pair up to EGL_NONE. A fixed 256-byte
// copy fails whole for a list near the end of a mapping, and a context would
// then lose its EGL_CONTEXT_CLIENT_VERSION and come up as ES 1. A null list
// stays null for the host.
std::vector<std::int32_t> ReadInts(HleCall& call, std::uint32_t address) {
    if (address == 0) {
        return {};
    }
    std::vector<std::int32_t> values;
    if (!ReadAttribInts(call, address, &values)) {
        ARMBAT_LOG_WARN("Armbat", "egl: attribute list at 0x%08x unmapped after %zu words",
                        address, values.size());
        values.resize(values.size() & ~std::size_t{1});
        values.push_back(0x3038);  // EGL_NONE
    }
    return values;
}

// ---- bitmap ---------------------------------------------------------------

// android/bitmap.h, spelled out because the container does not link the guest's
// copy of the header. The result codes and the pixel formats are the ABI a
// caller switches on: Corona drops every bitmap whose format it cannot name,
// which is why the numbers have to be libjnigraphics' own and not a local enum.
constexpr std::uint32_t kBitmapFormatNone = 0;
constexpr std::uint32_t kBitmapFormatRgba8888 = 1;
constexpr std::uint32_t kBitmapFormatRgb565 = 4;
constexpr std::uint32_t kBitmapFormatRgba4444 = 7;
constexpr std::uint32_t kBitmapFormatA8 = 8;
constexpr std::uint32_t kBitmapFormatRgbaF16 = 9;
constexpr std::uint32_t kBitmapFormatRgba1010102 = 10;

constexpr std::uint32_t kBitmapBadParameter = 0xFFFFFFFFu;     // -1
constexpr std::uint32_t kBitmapJniException = 0xFFFFFFFEu;     // -2
constexpr std::uint32_t kBitmapAllocationFailed = 0xFFFFFFFDu; // -3

struct BitmapInfo {
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::uint32_t stride = 0;
    std::uint32_t format = kBitmapFormatNone;
};

std::string HostString(JNIEnv* env, jstring value) {
    if (value == nullptr) {
        return {};
    }
    const char* text = env->GetStringUTFChars(value, nullptr);
    if (text == nullptr) {
        return {};
    }
    std::string copy(text);
    env->ReleaseStringUTFChars(value, text);
    return copy;
}

// The Java pixel layout in the platform numbering. Bitmap.Config is an enum
// whose name is the only stable way to read it: the constants are ordinary
// static fields, but comparing their names keeps this free of cached ids that
// have to be a global reference each.
std::uint32_t BitmapFormatOf(JNIEnv* env, jobject value) {
    if (value == nullptr) {
        return kBitmapFormatNone;
    }
    jclass config = env->GetObjectClass(value);
    if (config == nullptr) {
        env->ExceptionClear();
        return kBitmapFormatNone;
    }
    std::string name;
    const jmethodID name_of = env->GetMethodID(config, "name", "()Ljava/lang/String;");
    if (name_of != nullptr) {
        auto* text = static_cast<jstring>(env->CallObjectMethod(value, name_of));
        if (text != nullptr) {
            name = HostString(env, text);
            env->DeleteLocalRef(text);
        }
    }
    env->DeleteLocalRef(config);
    if (env->ExceptionCheck() != JNI_FALSE) {
        env->ExceptionClear();
        return kBitmapFormatNone;
    }
    if (name == "ARGB_8888") {
        return kBitmapFormatRgba8888;
    }
    if (name == "RGB_565") {
        return kBitmapFormatRgb565;
    }
    if (name == "RGBA_4444") {
        return kBitmapFormatRgba4444;
    }
    if (name == "ALPHA_8") {
        return kBitmapFormatA8;
    }
    if (name == "RGBA_F16") {
        return kBitmapFormatRgbaF16;
    }
    if (name == "RGBA_1010102") {
        return kBitmapFormatRgba1010102;
    }
    // HARDWARE has no addressable pixels, and libjnigraphics reports it as
    // "no format" too, which makes the caller skip the copy instead of reading
    // a buffer that does not exist.
    return kBitmapFormatNone;
}

bool ReadBitmapInfo(JNIEnv* env, jobject bitmap, BitmapInfo* info) {
    jclass bitmap_class = env->GetObjectClass(bitmap);
    if (bitmap_class == nullptr) {
        env->ExceptionClear();
        return false;
    }
    const jmethodID get_width = env->GetMethodID(bitmap_class, "getWidth", "()I");
    const jmethodID get_height = env->GetMethodID(bitmap_class, "getHeight", "()I");
    const jmethodID get_stride = env->GetMethodID(bitmap_class, "getRowBytes", "()I");
    const jmethodID get_config = env->GetMethodID(bitmap_class, "getConfig",
                                                  "()Landroid/graphics/Bitmap$Config;");
    if (get_width == nullptr || get_height == nullptr || get_stride == nullptr ||
        get_config == nullptr) {
        env->ExceptionClear();
        env->DeleteLocalRef(bitmap_class);
        return false;
    }
    info->width = static_cast<std::uint32_t>(env->CallIntMethod(bitmap, get_width));
    info->height = static_cast<std::uint32_t>(env->CallIntMethod(bitmap, get_height));
    info->stride = static_cast<std::uint32_t>(env->CallIntMethod(bitmap, get_stride));
    jobject config = env->CallObjectMethod(bitmap, get_config);
    info->format = BitmapFormatOf(env, config);
    if (config != nullptr) {
        env->DeleteLocalRef(config);
    }
    env->DeleteLocalRef(bitmap_class);
    if (env->ExceptionCheck() != JNI_FALSE) {
        env->ExceptionClear();
        return false;
    }
    return info->width != 0 && info->height != 0 && info->stride != 0;
}

// A buffer libjnigraphics lent the guest. libjnigraphics on a device returns a
// pointer into the Java bitmap's own pixels, but that allocation is a host
// address the guest cannot reach: the two address spaces are only the same on a
// device. Here the pixels are copied into the guest heap instead, one buffer per
// locked bitmap, and the guest is handed that address.
struct BitmapLock {
    std::uint32_t address = 0;
    std::uint32_t bytes = 0;
    jobject bitmap = nullptr;  // strong reference, released on unlock
};

std::mutex g_bitmap_mutex;
std::vector<BitmapLock> g_bitmap_locks;

// Caller holds g_bitmap_mutex. Objects are compared rather than handles: the
// bridge hands out a fresh handle for every call, so lock and unlock of the same
// bitmap need not arrive with the same number.
std::size_t FindBitmapLock(JNIEnv* env, jobject bitmap) {
    for (std::size_t index = 0; index < g_bitmap_locks.size(); ++index) {
        if (env->IsSameObject(g_bitmap_locks[index].bitmap, bitmap) != JNI_FALSE) {
            return index;
        }
    }
    return g_bitmap_locks.size();
}

// Throwback32: the EGL window surfaces the guest created (GuestSurfaces).
std::atomic<std::uint32_t> g_window_surfaces{0};

// ---- sensors ----------------------------------------------------------------
//
// Throwback32. The NDK sensor API, forwarded to the platform's. A guest queue
// cannot be a platform queue as it is: the platform wakes a platform looper,
// and the guest's looper is the container's (see above). So every guest queue
// is backed by a platform queue on one host thread. That thread copies the
// events into the guest queue's buffer and wakes the guest's looper through a
// pipe registered on it, the way the platform's queue wakes a looper through
// its socket.

struct HostSensorApi {
    using GetInstance = ASensorManager* (*)();
    using GetInstanceForPackage = ASensorManager* (*)(const char*);
    using GetSensorList = int (*)(ASensorManager*, ASensorList*);
    using GetDefaultSensor = const ASensor* (*)(ASensorManager*, int);
    using GetDefaultSensorEx = const ASensor* (*)(ASensorManager*, int, bool);
    using CreateEventQueue = ASensorEventQueue* (*)(ASensorManager*, ALooper*, int,
                                                    ALooper_callbackFunc, void*);
    using DestroyEventQueue = int (*)(ASensorManager*, ASensorEventQueue*);
    using QueueSensor = int (*)(ASensorEventQueue*, const ASensor*);
    using SetEventRate = int (*)(ASensorEventQueue*, const ASensor*, std::int32_t);
    using RegisterSensor = int (*)(ASensorEventQueue*, const ASensor*, std::int32_t,
                                   std::int64_t);
    using GetEvents = ssize_t (*)(ASensorEventQueue*, ASensorEvent*, size_t);
    using SensorText = const char* (*)(const ASensor*);
    using SensorInt = int (*)(const ASensor*);
    using SensorFloat = float (*)(const ASensor*);
    using SensorBool = bool (*)(const ASensor*);
    using LooperPrepare = ALooper* (*)(int);
    using LooperPollOnce = int (*)(int, int*, int*, void**);
    using LooperAddFd = int (*)(ALooper*, int, int, int, ALooper_callbackFunc, void*);

    GetInstance get_instance = nullptr;
    GetInstanceForPackage get_instance_for_package = nullptr;
    GetSensorList get_sensor_list = nullptr;
    GetDefaultSensor get_default_sensor = nullptr;
    GetDefaultSensorEx get_default_sensor_ex = nullptr;
    CreateEventQueue create_event_queue = nullptr;
    DestroyEventQueue destroy_event_queue = nullptr;
    QueueSensor enable_sensor = nullptr;
    QueueSensor disable_sensor = nullptr;
    SetEventRate set_event_rate = nullptr;
    RegisterSensor register_sensor = nullptr;
    GetEvents get_events = nullptr;
    SensorText get_name = nullptr;
    SensorText get_vendor = nullptr;
    SensorText get_string_type = nullptr;
    SensorInt get_type = nullptr;
    SensorInt get_min_delay = nullptr;
    SensorInt get_fifo_max = nullptr;
    SensorInt get_fifo_reserved = nullptr;
    SensorInt get_reporting_mode = nullptr;
    SensorInt get_handle = nullptr;
    SensorFloat get_resolution = nullptr;
    SensorBool is_wake_up = nullptr;
    LooperPrepare looper_prepare = nullptr;
    LooperPollOnce looper_poll_once = nullptr;
    LooperAddFd looper_add_fd = nullptr;
};

const HostSensorApi& SensorApi() {
    static const HostSensorApi api = [] {
        HostSensorApi table;
        void* library = ::dlopen("libandroid.so", RTLD_NOW | RTLD_LOCAL);
        if (library == nullptr) {
            return table;
        }
        const auto load = [library](auto& slot, const char* name) {
            slot = reinterpret_cast<std::remove_reference_t<decltype(slot)>>(::dlsym(library, name));
        };
        load(table.get_instance, "ASensorManager_getInstance");
        load(table.get_instance_for_package, "ASensorManager_getInstanceForPackage");
        load(table.get_sensor_list, "ASensorManager_getSensorList");
        load(table.get_default_sensor, "ASensorManager_getDefaultSensor");
        load(table.get_default_sensor_ex, "ASensorManager_getDefaultSensorEx");
        load(table.create_event_queue, "ASensorManager_createEventQueue");
        load(table.destroy_event_queue, "ASensorManager_destroyEventQueue");
        load(table.enable_sensor, "ASensorEventQueue_enableSensor");
        load(table.disable_sensor, "ASensorEventQueue_disableSensor");
        load(table.set_event_rate, "ASensorEventQueue_setEventRate");
        load(table.register_sensor, "ASensorEventQueue_registerSensor");
        load(table.get_events, "ASensorEventQueue_getEvents");
        load(table.get_name, "ASensor_getName");
        load(table.get_vendor, "ASensor_getVendor");
        load(table.get_string_type, "ASensor_getStringType");
        load(table.get_type, "ASensor_getType");
        load(table.get_min_delay, "ASensor_getMinDelay");
        load(table.get_fifo_max, "ASensor_getFifoMaxEventCount");
        load(table.get_fifo_reserved, "ASensor_getFifoReservedEventCount");
        load(table.get_reporting_mode, "ASensor_getReportingMode");
        load(table.get_handle, "ASensor_getHandle");
        load(table.get_resolution, "ASensor_getResolution");
        load(table.is_wake_up, "ASensor_isWakeUpSensor");
        load(table.looper_prepare, "ALooper_prepare");
        load(table.looper_poll_once, "ALooper_pollOnce");
        load(table.looper_add_fd, "ALooper_addFd");
        return table;
    }();
    return api;
}

// The guest and the platform lay an event out the same way: 104 bytes, the
// timestamp 8-aligned on both ABIs. Events are copied across as they are.
static_assert(sizeof(ASensorEvent) == 104, "ASensorEvent is 104 bytes on both ABIs");

// More events than an engine reads in a frame mean nobody reads them: the
// oldest go, as the platform's socket buffer drops them.
constexpr std::size_t kSensorQueueLimit = 256;

struct SensorQueue {
    ASensorManager* manager = nullptr;
    ASensorEventQueue* host = nullptr;
    Looper* guest_looper = nullptr;
    int read_fd = -1;
    int write_fd = -1;
    std::mutex mutex;
    std::deque<ASensorEvent> events;
    bool dead = false;
};

struct SensorThread {
    std::mutex mutex;
    std::condition_variable ready_signal;
    bool started = false;
    bool ready = false;
    ALooper* looper = nullptr;
    int control_read = -1;
    int control_write = -1;
    // Platform queues the guest destroyed. They end on the sensor thread, the
    // one thread that drains them, so a drain never runs on a freed queue.
    std::vector<SensorQueue*> doomed;
};

SensorThread& Sensors() {
    // Deliberately leaked, like the loopers: the thread polls it until the
    // process ends.
    static SensorThread* sensors = new SensorThread();
    return *sensors;
}

bool NonBlockingPipe(int& read_end, int& write_end) {
    int fds[2] = {-1, -1};
    if (::pipe(fds) != 0) {
        return false;
    }
    for (const int fd : fds) {
        const int flags = ::fcntl(fd, F_GETFL, 0);
        if (flags >= 0) {
            ::fcntl(fd, F_SETFL, flags | O_NONBLOCK);
        }
    }
    read_end = fds[0];
    write_end = fds[1];
    return true;
}

void DrainPipe(int fd) {
    char buffer[64];
    while (::read(fd, buffer, sizeof(buffer)) > 0) {
    }
}

// Runs on the sensor thread whenever a platform queue has events. Its socket
// stays readable until it is read, so a destroyed queue is still drained.
int DrainSensorQueue(int /*fd*/, int /*events*/, void* data) {
    auto* queue = static_cast<SensorQueue*>(data);
    const HostSensorApi& api = SensorApi();
    ASensorEvent batch[16];
    for (;;) {
        const ssize_t count = api.get_events(queue->host, batch, 16);
        if (count <= 0) {
            break;
        }
        const std::lock_guard lock(queue->mutex);
        if (queue->dead) {
            continue;
        }
        const bool was_empty = queue->events.empty();
        for (ssize_t index = 0; index < count; ++index) {
            if (queue->events.size() == kSensorQueueLimit) {
                queue->events.pop_front();
            }
            queue->events.push_back(batch[index]);
        }
        // One byte stands for "the buffer has events"; the guest's read takes
        // it back once the buffer is empty again.
        if (was_empty) {
            const char byte = 1;
            const ssize_t written = ::write(queue->write_fd, &byte, 1);
            (void)written;
        }
    }
    return 1;
}

int RunSensorControl(int fd, int /*events*/, void* /*data*/) {
    DrainPipe(fd);
    SensorThread& sensors = Sensors();
    std::vector<SensorQueue*> doomed;
    {
        const std::lock_guard lock(sensors.mutex);
        doomed.swap(sensors.doomed);
    }
    const HostSensorApi& api = SensorApi();
    for (SensorQueue* queue : doomed) {
        if (api.destroy_event_queue != nullptr && queue->host != nullptr) {
            api.destroy_event_queue(queue->manager, queue->host);
        }
        // The guest's looper may still hold a copy of the read end in a wait
        // that started before the queue was destroyed, so the pipe and the
        // record stay: one per queue an engine ever destroyed.
    }
    return 1;
}

// The platform looper every guest queue's platform queue lives on, started on
// first use. Null when the platform's looper could not be prepared.
ALooper* SensorLooper() {
    SensorThread& sensors = Sensors();
    std::unique_lock lock(sensors.mutex);
    if (!sensors.started) {
        sensors.started = true;
        NonBlockingPipe(sensors.control_read, sensors.control_write);
        std::thread([] {
            ::pthread_setname_np(::pthread_self(), "tb32-sensors");
            const HostSensorApi& api = SensorApi();
            SensorThread& self = Sensors();
            ALooper* looper = api.looper_prepare != nullptr
                                  ? api.looper_prepare(ALOOPER_PREPARE_ALLOW_NON_CALLBACKS)
                                  : nullptr;
            if (looper != nullptr && api.looper_add_fd != nullptr && self.control_read >= 0) {
                api.looper_add_fd(looper, self.control_read, ALOOPER_POLL_CALLBACK,
                                  ALOOPER_EVENT_INPUT, RunSensorControl, nullptr);
            }
            {
                const std::lock_guard ready_lock(self.mutex);
                self.looper = looper;
                self.ready = true;
            }
            self.ready_signal.notify_all();
            if (looper == nullptr || api.looper_poll_once == nullptr) {
                return;
            }
            for (;;) {
                api.looper_poll_once(-1, nullptr, nullptr, nullptr);
            }
        }).detach();
    }
    sensors.ready_signal.wait(lock, [&sensors] { return sensors.ready; });
    return sensors.looper;
}

SensorQueue* SensorQueueForHandle(std::uint32_t handle) {
    return static_cast<SensorQueue*>(LookupHostHandle(handle));
}

const ASensor* SensorForHandle(std::uint32_t handle) {
    return static_cast<const ASensor*>(LookupHostHandle(handle));
}

std::uint32_t SensorHandle(const ASensor* sensor) {
    return RegisterHostHandle(const_cast<void*>(static_cast<const void*>(sensor)));
}

// A sensor's name and vendor are strings the platform owns for the life of the
// process. The guest gets one copy of each, kept for as long.
std::uint32_t GuestSensorText(HleRegistry& registry, HleCall& call, const ASensor* sensor,
                              int which, const char* text) {
    if (text == nullptr) {
        return 0;
    }
    static std::mutex mutex;
    static std::map<std::pair<const ASensor*, int>, std::uint32_t> copies;
    const std::lock_guard lock(mutex);
    const auto key = std::make_pair(sensor, which);
    const auto existing = copies.find(key);
    if (existing != copies.end()) {
        return existing->second;
    }
    const std::size_t length = std::strlen(text) + 1;
    const std::uint32_t address = registry.AllocateData(static_cast<std::uint32_t>(length));
    if (address == 0 || !call.CopyOut(address, text, length)) {
        return 0;
    }
    copies.emplace(key, address);
    return address;
}

std::string SensorLabel(const ASensor* sensor) {
    const HostSensorApi& api = SensorApi();
    if (sensor == nullptr) {
        return "none";
    }
    const char* name = api.get_name != nullptr ? api.get_name(sensor) : nullptr;
    const int type = api.get_type != nullptr ? api.get_type(sensor) : -1;
    return std::string(name != nullptr ? name : "?") + " (type " + std::to_string(type) + ")";
}

std::uint32_t SensorManagerHandle() {
    const HostSensorApi& api = SensorApi();
    ASensorManager* manager = nullptr;
    if (api.get_instance_for_package != nullptr) {
        manager = api.get_instance_for_package(nullptr);
    }
    if (manager == nullptr && api.get_instance != nullptr) {
        manager = api.get_instance();
    }
    const std::uint32_t handle = RegisterHostHandle(manager);
    if (LogAllowed("sensor-manager", 1)) {
        ARMBAT_LOG_INFO("Armbat", "sensor: manager %u (platform %s)", handle,
                        manager != nullptr ? "found" : "missing");
    }
    return handle;
}

void RegisterSensorFunctions(HleRegistry& registry) {
    registry.Add("ASensorManager_getInstance",
                 [](HleCall& call) { call.Return(SensorManagerHandle()); });
    registry.Add("ASensorManager_getInstanceForPackage",
                 [](HleCall& call) { call.Return(SensorManagerHandle()); });
    registry.Add("ASensorManager_getSensorList", [&registry](HleCall& call) {
        const HostSensorApi& api = SensorApi();
        auto* manager = static_cast<ASensorManager*>(LookupHostHandle(call.Arg(0)));
        if (manager == nullptr || api.get_sensor_list == nullptr) {
            call.Return(0);
            return;
        }
        // The list is the platform's and lives as long as the manager; the
        // guest's copy is made once and kept as long.
        static std::mutex mutex;
        static std::map<ASensorManager*, std::pair<std::uint32_t, std::uint32_t>> lists;
        const std::lock_guard lock(mutex);
        auto found = lists.find(manager);
        if (found == lists.end()) {
            ASensorList list = nullptr;
            const int count = api.get_sensor_list(manager, &list);
            std::vector<std::uint32_t> handles;
            for (int index = 0; index < count && list != nullptr; ++index) {
                handles.push_back(SensorHandle(list[index]));
            }
            const std::uint32_t bytes =
                static_cast<std::uint32_t>(std::max<std::size_t>(handles.size(), 1) * 4);
            const std::uint32_t address = registry.AllocateData(bytes);
            if (address == 0 || (!handles.empty() &&
                                 !call.CopyOut(address, handles.data(), handles.size() * 4))) {
                call.Return(0);
                return;
            }
            found = lists.emplace(manager, std::make_pair(
                                               static_cast<std::uint32_t>(handles.size()), address))
                        .first;
            ARMBAT_LOG_INFO("Armbat", "sensor: list of %u sensors", found->second.first);
        }
        if (call.Arg(1) != 0) {
            call.CopyOut(call.Arg(1), &found->second.second, sizeof(std::uint32_t));
        }
        call.Return(found->second.first);
    });
    registry.Add("ASensorManager_getDefaultSensor", [](HleCall& call) {
        const HostSensorApi& api = SensorApi();
        auto* manager = static_cast<ASensorManager*>(LookupHostHandle(call.Arg(0)));
        const ASensor* sensor = manager != nullptr && api.get_default_sensor != nullptr
                                    ? api.get_default_sensor(manager, static_cast<int>(call.Arg(1)))
                                    : nullptr;
        const std::uint32_t handle = SensorHandle(sensor);
        ARMBAT_LOG_INFO("Armbat", "sensor: default for type %d -> %u %s",
                        static_cast<int>(call.Arg(1)), handle, SensorLabel(sensor).c_str());
        call.Return(handle);
    });
    registry.Add("ASensorManager_getDefaultSensorEx", [](HleCall& call) {
        const HostSensorApi& api = SensorApi();
        auto* manager = static_cast<ASensorManager*>(LookupHostHandle(call.Arg(0)));
        const ASensor* sensor =
            manager != nullptr && api.get_default_sensor_ex != nullptr
                ? api.get_default_sensor_ex(manager, static_cast<int>(call.Arg(1)),
                                            (call.Arg(2) & 0xFFu) != 0)
                : nullptr;
        call.Return(SensorHandle(sensor));
    });
    registry.Add("ASensorManager_createEventQueue", [](HleCall& call) {
        const HostSensorApi& api = SensorApi();
        auto* manager = static_cast<ASensorManager*>(LookupHostHandle(call.Arg(0)));
        ALooper* host_looper = manager != nullptr && api.create_event_queue != nullptr &&
                                       api.get_events != nullptr
                                   ? SensorLooper()
                                   : nullptr;
        if (host_looper == nullptr) {
            ARMBAT_LOG_WARN("Armbat", "sensor: no event queue (manager %u, platform looper %s)",
                            call.Arg(0), manager != nullptr ? "missing" : "unused");
            call.Return(0);
            return;
        }
        auto queue = std::make_unique<SensorQueue>();
        if (!NonBlockingPipe(queue->read_fd, queue->write_fd)) {
            call.Return(0);
            return;
        }
        queue->manager = manager;
        queue->host = api.create_event_queue(manager, host_looper, ALOOPER_POLL_CALLBACK,
                                             DrainSensorQueue, queue.get());
        if (queue->host == nullptr) {
            ::close(queue->read_fd);
            ::close(queue->write_fd);
            call.Return(0);
            return;
        }
        // The guest's side: the pipe becomes a source of the looper it named,
        // with its ident or its callback, exactly as the platform registers its
        // queue's socket.
        queue->guest_looper = LooperForHandle(call.Arg(1));
        const std::uint32_t ident = call.Arg(2);
        const std::uint32_t callback = call.Arg(3);
        const std::uint32_t data = call.Arg(4);
        if (queue->guest_looper != nullptr) {
            const LooperSource source{static_cast<std::uint32_t>(queue->read_fd), ident,
                                      static_cast<std::uint32_t>(ALOOPER_EVENT_INPUT), callback,
                                      data};
            // A platform looper (the UI thread's) is polled by the platform, not
            // by the guest: the pipe goes there, or its events wait forever.
            if (queue->guest_looper->host != nullptr) {
                HostLooperAddFd(*queue->guest_looper, source);
            } else {
                LooperAddSource(*queue->guest_looper, source);
            }
        }
        const std::uint32_t handle = RegisterHostHandle(queue.release());
        ARMBAT_LOG_INFO("Armbat",
                        "sensor: queue %u on looper %u ident=%d callback=0x%08x",
                        handle, call.Arg(1), static_cast<int>(ident), callback);
        call.Return(handle);
    });
    registry.Add("ASensorManager_destroyEventQueue", [](HleCall& call) {
        SensorQueue* queue = SensorQueueForHandle(call.Arg(1));
        if (queue == nullptr) {
            call.Return(static_cast<std::uint32_t>(-EINVAL));
            return;
        }
        {
            const std::lock_guard lock(queue->mutex);
            if (queue->dead) {
                call.Return(0);
                return;
            }
            queue->dead = true;
            queue->events.clear();
        }
        if (queue->guest_looper != nullptr) {
            if (queue->guest_looper->host != nullptr) {
                if (HostLoopers().remove_fd != nullptr) {
                    HostLoopers().remove_fd(queue->guest_looper->host, queue->read_fd);
                }
            } else {
                LooperRemoveSource(*queue->guest_looper,
                                   static_cast<std::uint32_t>(queue->read_fd));
            }
        }
        SensorThread& sensors = Sensors();
        {
            const std::lock_guard lock(sensors.mutex);
            sensors.doomed.push_back(queue);
        }
        if (sensors.control_write >= 0) {
            const char byte = 1;
            const ssize_t written = ::write(sensors.control_write, &byte, 1);
            (void)written;
        }
        ARMBAT_LOG_INFO("Armbat", "sensor: queue %u destroyed", call.Arg(1));
        call.Return(0);
    });
    const auto toggle = [](HleCall& call, HostSensorApi::QueueSensor function, const char* what) {
        SensorQueue* queue = SensorQueueForHandle(call.Arg(0));
        const ASensor* sensor = SensorForHandle(call.Arg(1));
        const int result = queue != nullptr && sensor != nullptr && function != nullptr
                               ? function(queue->host, sensor)
                               : -EINVAL;
        ARMBAT_LOG_INFO("Armbat", "sensor: %s %s on queue %u -> %d", what,
                        SensorLabel(sensor).c_str(), call.Arg(0), result);
        call.Return(static_cast<std::uint32_t>(result));
    };
    registry.Add("ASensorEventQueue_enableSensor", [toggle](HleCall& call) {
        toggle(call, SensorApi().enable_sensor, "enable");
    });
    registry.Add("ASensorEventQueue_disableSensor", [toggle](HleCall& call) {
        toggle(call, SensorApi().disable_sensor, "disable");
    });
    registry.Add("ASensorEventQueue_setEventRate", [](HleCall& call) {
        const HostSensorApi& api = SensorApi();
        SensorQueue* queue = SensorQueueForHandle(call.Arg(0));
        const ASensor* sensor = SensorForHandle(call.Arg(1));
        const auto usec = static_cast<std::int32_t>(call.Arg(2));
        const int result = queue != nullptr && sensor != nullptr && api.set_event_rate != nullptr
                               ? api.set_event_rate(queue->host, sensor, usec)
                               : -EINVAL;
        if (LogAllowed("sensor-rate", 8)) {
            ARMBAT_LOG_INFO("Armbat", "sensor: rate %d us for %s -> %d", usec,
                            SensorLabel(sensor).c_str(), result);
        }
        call.Return(static_cast<std::uint32_t>(result));
    });
    registry.Add("ASensorEventQueue_registerSensor", [](HleCall& call) {
        const HostSensorApi& api = SensorApi();
        SensorQueue* queue = SensorQueueForHandle(call.Arg(0));
        const ASensor* sensor = SensorForHandle(call.Arg(1));
        const auto period = static_cast<std::int32_t>(call.Arg(2));
        // The 64-bit latency does not fit the one register left, so AAPCS
        // puts it on the stack, in the first two words.
        const auto latency = static_cast<std::int64_t>(
            static_cast<std::uint64_t>(call.Arg(4)) |
            (static_cast<std::uint64_t>(call.Arg(5)) << 32));
        const int result = queue != nullptr && sensor != nullptr && api.register_sensor != nullptr
                               ? api.register_sensor(queue->host, sensor, period, latency)
                               : -EINVAL;
        ARMBAT_LOG_INFO("Armbat", "sensor: register %s period=%d us -> %d",
                        SensorLabel(sensor).c_str(), period, result);
        call.Return(static_cast<std::uint32_t>(result));
    });
    registry.Add("ASensorEventQueue_hasEvents", [](HleCall& call) {
        SensorQueue* queue = SensorQueueForHandle(call.Arg(0));
        if (queue == nullptr) {
            call.Return(static_cast<std::uint32_t>(-1));
            return;
        }
        const std::lock_guard lock(queue->mutex);
        call.Return(queue->events.empty() ? 0u : 1u);
    });
    registry.Add("ASensorEventQueue_getEvents", [](HleCall& call) {
        SensorQueue* queue = SensorQueueForHandle(call.Arg(0));
        if (queue == nullptr) {
            call.Return(static_cast<std::uint32_t>(-EINVAL));
            return;
        }
        const std::uint32_t address = call.Arg(1);
        const std::uint32_t wanted = call.Arg(2);
        std::uint32_t copied = 0;
        const std::lock_guard lock(queue->mutex);
        while (copied < wanted && !queue->events.empty()) {
            if (!call.CopyOut(address + copied * sizeof(ASensorEvent), &queue->events.front(),
                              sizeof(ASensorEvent))) {
                break;
            }
            queue->events.pop_front();
            ++copied;
        }
        if (queue->events.empty()) {
            DrainPipe(queue->read_fd);
        }
        // An empty queue answers -EAGAIN, as the platform's non-blocking socket
        // does: an engine loops while the answer is positive.
        call.Return(copied > 0 ? copied : static_cast<std::uint32_t>(-EAGAIN));
    });
    registry.Add("ASensor_getName", [&registry](HleCall& call) {
        const ASensor* sensor = SensorForHandle(call.Arg(0));
        const auto get = SensorApi().get_name;
        call.Return(sensor != nullptr && get != nullptr
                        ? GuestSensorText(registry, call, sensor, 0, get(sensor))
                        : 0u);
    });
    registry.Add("ASensor_getVendor", [&registry](HleCall& call) {
        const ASensor* sensor = SensorForHandle(call.Arg(0));
        const auto get = SensorApi().get_vendor;
        call.Return(sensor != nullptr && get != nullptr
                        ? GuestSensorText(registry, call, sensor, 1, get(sensor))
                        : 0u);
    });
    registry.Add("ASensor_getStringType", [&registry](HleCall& call) {
        const ASensor* sensor = SensorForHandle(call.Arg(0));
        const auto get = SensorApi().get_string_type;
        call.Return(sensor != nullptr && get != nullptr
                        ? GuestSensorText(registry, call, sensor, 2, get(sensor))
                        : 0u);
    });
    const auto integer = [](HleCall& call, HostSensorApi::SensorInt get, int fallback) {
        const ASensor* sensor = SensorForHandle(call.Arg(0));
        const int value = sensor != nullptr && get != nullptr ? get(sensor) : fallback;
        call.Return(static_cast<std::uint32_t>(value));
    };
    registry.Add("ASensor_getType",
                 [integer](HleCall& call) { integer(call, SensorApi().get_type, -1); });
    registry.Add("ASensor_getMinDelay",
                 [integer](HleCall& call) { integer(call, SensorApi().get_min_delay, 0); });
    registry.Add("ASensor_getFifoMaxEventCount",
                 [integer](HleCall& call) { integer(call, SensorApi().get_fifo_max, 0); });
    registry.Add("ASensor_getFifoReservedEventCount",
                 [integer](HleCall& call) { integer(call, SensorApi().get_fifo_reserved, 0); });
    registry.Add("ASensor_getReportingMode",
                 [integer](HleCall& call) { integer(call, SensorApi().get_reporting_mode, -1); });
    registry.Add("ASensor_getHandle",
                 [integer](HleCall& call) { integer(call, SensorApi().get_handle, -1); });
    registry.Add("ASensor_getResolution", [](HleCall& call) {
        const ASensor* sensor = SensorForHandle(call.Arg(0));
        const auto get = SensorApi().get_resolution;
        ReturnFloat(call, sensor != nullptr && get != nullptr ? get(sensor) : 0.0F);
    });
    registry.Add("ASensor_isWakeUpSensor", [](HleCall& call) {
        const ASensor* sensor = SensorForHandle(call.Arg(0));
        const auto get = SensorApi().is_wake_up;
        call.Return(sensor != nullptr && get != nullptr && get(sensor) ? 1u : 0u);
    });
}

// EGL extensions stay in the guest's list only when every entry point egl.xml
// gives them resolves in the HLE table (gles_ext.h); one the registry does not
// know adds no function and passes through. EGL_KHR_stream* is a family of its
// own and goes whole; EGL_KHR_lock_surface* hands out a host pointer to the
// locked pixels through eglQuerySurface, which the guest cannot use.
// EGL_ANDROID_image_native_buffer and EGL_ANDROID_create_native_client_buffer
// pass: their client buffers are host buffers behind handles (a guest
// AHardwareBuffer through eglGetNativeClientBufferANDROID, or
// eglCreateNativeClientBufferANDROID's own), which eglCreateImageKHR looks up.
std::string FilterEglExtensions(const HleRegistry& registry, const char* text) {
    std::string kept;
    std::string dropped;
    const char* cursor = text;
    while (*cursor != '\0') {
        while (*cursor == ' ') {
            ++cursor;
        }
        const char* end = cursor;
        while (*end != '\0' && *end != ' ') {
            ++end;
        }
        if (end == cursor) {
            break;
        }
        const std::string name(cursor, end);
        cursor = end;
        bool known = false;
        const bool served = name.rfind("EGL_KHR_stream", 0) != 0 &&
                            name.rfind("EGL_KHR_lock_surface", 0) != 0 &&
                            (ExtensionServed(registry, ExtensionApi::kEgl, name, &known) || !known);
        std::string& list = served ? kept : dropped;
        if (!list.empty()) {
            list += ' ';
        }
        list += name;
    }
    static std::atomic<bool> reported{false};
    if (!dropped.empty() && !reported.exchange(true)) {
        ARMBAT_LOG_INFO("Armbat", "egl: extensions not offered to the guest: %s",
                        dropped.c_str());
    }
    return kept;
}

// GuestNatives.setWindowFlags(Activity, int, int) and setWindowFormat(Activity,
// int), handed over by the JNI layer (SetWindowFlagsMethod). The methods are
// stored first, the class publishes them.
std::atomic<jclass> g_window_flags_class{nullptr};
std::atomic<jmethodID> g_window_flags_method{nullptr};
std::atomic<jmethodID> g_window_format_method{nullptr};

// libarmbat_net.so's android_getaddrinfofornetwork, or 0 (SetGuestNetworkLookup).
std::atomic<std::uint32_t> g_network_lookup{0};

// Throwback32 root module: the platform's ANativeActivity behind the guest's one, or null (SetHostNativeActivity).
std::atomic<void*> g_host_native_activity{nullptr};

// libandroid's ANativeActivity_<name>, for the activity above. Null on a host build.
template <typename Function>
Function HostActivityFunction(const char* name) {
    void* library = ::dlopen("libandroid.so", RTLD_NOW | RTLD_LOCAL);
    return library != nullptr ? reinterpret_cast<Function>(::dlsym(library, name)) : nullptr;
}

// Calls object.name(...) through JNI; null for a missing method or a throw.
jobject CallObject(JNIEnv* env, jobject object, const char* name, const char* signature,
                   jobject argument = nullptr) {
    if (object == nullptr) {
        return nullptr;
    }
    const jmethodID method = env->GetMethodID(env->GetObjectClass(object), name, signature);
    jobject result = method != nullptr ? env->CallObjectMethod(object, method, argument) : nullptr;
    if (env->ExceptionCheck() != JNI_FALSE) {
        env->ExceptionClear();
        return nullptr;
    }
    return result;
}

// ANativeActivity_showSoftInput and _hideSoftInput. The activity is
// ANativeActivity.clazz (offset 12); the flags are InputMethodManager's.
//
// They ask with the window's decor, as games do from their own JNI. The
// platform's functions, which the root module could call, ask with the content
// view of NativeActivity: that one never has the focus, and InputMethodManager
// refuses it ("is not served").
void SetSoftInput(HleCall& call, bool show, std::uint32_t flags) {
    JniBridge* bridge = CurrentJniBridge();
    JNIEnv* env = bridge != nullptr ? bridge->HostEnvironment() : nullptr;
    std::uint32_t clazz = 0;
    bool asked = false;
    if (env != nullptr && call.CopyIn(call.Arg(0) + 12, &clazz, sizeof(clazz)) &&
        env->PushLocalFrame(16) == JNI_OK) {
        jobject activity = clazz != 0 ? bridge->ResolveGuestObject(clazz) : nullptr;
        jobject manager = CallObject(env, activity, "getSystemService",
                                     "(Ljava/lang/String;)Ljava/lang/Object;",
                                     env->NewStringUTF("input_method"));
        jobject view = CallObject(env,
                                  CallObject(env, activity, "getWindow", "()Landroid/view/Window;"),
                                  "getDecorView", "()Landroid/view/View;");
        jobject target =
            show ? view : CallObject(env, view, "getWindowToken", "()Landroid/os/IBinder;");
        if (manager != nullptr && target != nullptr) {
            const jmethodID method =
                show ? env->GetMethodID(env->GetObjectClass(manager), "showSoftInput",
                                        "(Landroid/view/View;I)Z")
                     : env->GetMethodID(env->GetObjectClass(manager), "hideSoftInputFromWindow",
                                        "(Landroid/os/IBinder;I)Z");
            if (method != nullptr) {
                env->CallBooleanMethod(manager, method, target, static_cast<jint>(flags));
                asked = true;
            }
            if (env->ExceptionCheck() != JNI_FALSE) {
                env->ExceptionClear();
                asked = false;
            }
        }
        env->PopLocalFrame(nullptr);
    }
    if (!asked) {
        ARMBAT_LOG_WARN("Armbat", "ANativeActivity_%sSoftInput dropped: no activity or it threw",
                        show ? "show" : "hide");
    }
}

}  // namespace

bool PumpThreadLooperOnHost() { return PumpCurrentLooper(); }

std::uint32_t GuestWindowSurfaceCount() {
    return g_window_surfaces.load(std::memory_order_relaxed);
}

namespace {

using WindowRef = void (*)(void*);

WindowRef WindowFunction(const char* name) {
    void* library = ::dlopen("libandroid.so", RTLD_NOW | RTLD_LOCAL);
    return library != nullptr ? reinterpret_cast<WindowRef>(::dlsym(library, name)) : nullptr;
}

}  // namespace

void AcquireHostWindow(void* window) {
    static const WindowRef acquire = WindowFunction("ANativeWindow_acquire");
    if (window != nullptr && acquire != nullptr) {
        acquire(window);
    }
}

void ReleaseHostWindow(void* window) {
    static const WindowRef release = WindowFunction("ANativeWindow_release");
    if (window != nullptr && release != nullptr) {
        release(window);
    }
}

int OpenGuestFile(const std::string& guest_path) {
    return g_kernel != nullptr ? g_kernel->OpenForHost(guest_path) : -1;
}

std::uint32_t AllocateGuestAnonymous(std::uint32_t length) {
    return g_memory != nullptr && length != 0 ? g_memory->Anonymous(length) : 0;
}

void ReleaseGuestAnonymous(std::uint32_t address, std::uint32_t length) {
    if (g_memory != nullptr && address != 0) {
        g_memory->ReleaseAnonymous(address, length);
    }
}

std::uint32_t MapGuestSharedFd(int fd, std::uint32_t length) {
    if (g_memory == nullptr || fd < 0 || length == 0) {
        return 0;
    }
    constexpr int kShared = 0x01;  // MAP_SHARED
    std::int32_t error = 0;
    return g_memory->Map(0, length, kShared, fd, 0, &error, 3);
}

void SetGuestApk(GuestApk* apk) { g_apk = apk; }

void SetGuestHeap(GuestHeap* heap) { g_heap = heap; }
void SetGuestMemory(GuestMemory* memory) { g_memory = memory; }
void SetGuestKernel(GuestKernel* kernel) { g_kernel = kernel; }
GuestKernel* CurrentGuestKernel() { return g_kernel; }
void SetWindowFlagsMethod(void* global_class, void* flags_method, void* format_method) {
    g_window_flags_method.store(static_cast<jmethodID>(flags_method), std::memory_order_relaxed);
    g_window_format_method.store(static_cast<jmethodID>(format_method), std::memory_order_relaxed);
    g_window_flags_class.store(static_cast<jclass>(global_class), std::memory_order_release);
}

void SetHostNativeActivity(void* activity) {
    g_host_native_activity.store(activity, std::memory_order_release);
}

void SetGuestNetworkLookup(std::uint32_t address) {
    g_network_lookup.store(address, std::memory_order_release);
}

namespace {

// The GL binding cache in guest_gles.cpp (bound array/element buffer, vertex
// array, pixel-store alignment, map records) is kept per container, not per
// EGL context. That is right while one context is in use at a time, which is
// what every game run so far does: Unity moves its one context between two
// threads, Gameloft and Firefox drop a probe context before making the real
// one. Two contexts current on two threads at once, or a return to an earlier
// context, would break that, so it is said once in the log
// ("gles: multi-context ...") for the sweep to find.
struct ContextUse {
    std::mutex mutex;
    std::map<int, std::uint32_t> current;  // thread id -> guest context
    std::vector<std::uint32_t> order;      // contexts in the order first made current
    bool said_concurrent = false;
    bool said_return = false;
};

ContextUse& Contexts() {
    static ContextUse* use = new ContextUse();
    return *use;
}

void NoteMakeCurrent(std::uint32_t context) {
    ContextUse& use = Contexts();
    const int tid = static_cast<int>(::gettid());
    const std::lock_guard lock(use.mutex);
    if (context == 0) {
        use.current.erase(tid);
        return;
    }
    use.current[tid] = context;
    for (const auto& [other_tid, other] : use.current) {
        if (other != context && !use.said_concurrent) {
            use.said_concurrent = true;
            ARMBAT_LOG_WARN("Armbat",
                            "gles: multi-context: contexts %u (thread %d) and %u (thread %d) are "
                            "current at once; GL bindings are tracked per container",
                            context, tid, other, other_tid);
        }
    }
    if (!use.order.empty() && use.order.back() == context) {
        return;
    }
    const auto seen = std::find(use.order.begin(), use.order.end(), context);
    if (seen != use.order.end()) {
        if (!use.said_return) {
            use.said_return = true;
            ARMBAT_LOG_WARN("Armbat",
                            "gles: multi-context: context %u made current again after %u; GL "
                            "bindings are tracked per container",
                            context, use.order.back());
        }
        use.order.erase(seen);
    }
    use.order.push_back(context);
}

void NoteDestroyContext(std::uint32_t context) {
    ContextUse& use = Contexts();
    const std::lock_guard lock(use.mutex);
    use.order.erase(std::remove(use.order.begin(), use.order.end(), context), use.order.end());
    for (auto it = use.current.begin(); it != use.current.end();) {
        it = it->second == context ? use.current.erase(it) : std::next(it);
    }
}

}  // namespace
void RegisterAndroidFunctions(HleRegistry& registry) {
    // ---- AAssetManager ----------------------------------------------------
    //
    // The archive turns the Java AssetManager into the handle it keeps for the
    // life of the process. The container reads assets straight out of the APK
    // and never looks at the handle, so any non-null value is the honest
    // answer -- and null is not a failure an archive can recover from: Wwise
    // aborts its whole sound engine when the AssetManager cannot be set.
    registry.Add("AAssetManager_fromJava", [](HleCall& call) { call.Return(1); });
    registry.Add("AAssetManager_open", [](HleCall& call) {
        std::string name;
        call.ReadCString(call.Arg(1), name, 4096);
        // Reading an entry is a pread plus an inflate of the whole file, and it
        // runs on whichever thread opened it. Nothing in it is shared state: the
        // archive index is immutable once the file is open, and pread leaves the
        // descriptor's offset alone. Doing it under the asset table's mutex made
        // every other thread's asset read wait for the biggest inflate in
        // flight, which is exactly what a world load does on several threads.
        Asset asset;
		asset.name = name;
        std::string error;
        if (g_apk == nullptr || !g_apk->ReadAsset(name, &asset.data, &error)) {
            // Distinct names only: the engine probes the same optional files
            // (import locks, saved manifests, upgrade reports) in every pack, so
            // a repeat is noise while a name never seen before is a fact.
            static std::mutex missing_mutex;
            static std::set<std::string> missing;
            bool first = false;
            {
                const std::lock_guard lock(missing_mutex);
                first = missing.size() < 200 && missing.insert(name).second;
            }
            if (first) {
                Log("asset: cannot open " + name + (error.empty() ? "" : ": " + error));
            }
            call.Return(0);
            return;
        }
        const std::lock_guard asset_lock(g_asset_mutex);
        // A closed handle is a free slot. The engine opens thousands of assets
        // and keeps every one's whole contents, so without reuse the container
        // ends up holding the archive unpacked in memory -- which is both a
        // false memory report to the guest and a reason for the platform to kill
        // the process.
        std::size_t slot = g_assets.size();
        for (std::size_t i = 0; i < g_assets.size(); ++i) {
            if (g_assets[i].closed) {
                slot = i;
                break;
            }
        }
        if (slot == g_assets.size()) {
            g_assets.push_back(std::move(asset));
        } else {
            g_assets[slot] = std::move(asset);
        }
        // The counterpart of the line below: an asset the engine did read, so a
        // missing one is tellable from a file the log never mentions at all.
        if (LogAllowed("asset-opened", 60)) {
            Log("asset: opened " + name + " (" + std::to_string(g_assets[slot].data.size()) +
                " bytes)");
        }
        call.Return(static_cast<std::uint32_t>(slot) + kFirstAssetHandle);
    });
    registry.Add("AAsset_getLength", [](HleCall& call) {
        const std::lock_guard asset_lock(g_asset_mutex);
        const std::size_t index = HandleSlot(call.Arg(0));
        const std::uint64_t size =
            index < g_assets.size() && !g_assets[index].closed ? g_assets[index].data.size() : 0;
        call.Return(static_cast<std::uint32_t>(size));
    });
    registry.Add("AAsset_getRemainingLength", [](HleCall& call) {
        const std::lock_guard asset_lock(g_asset_mutex);
        const std::size_t index = HandleSlot(call.Arg(0));
        if (index >= g_assets.size() || g_assets[index].closed) {
            call.Return(0);
            return;
        }
        const Asset& asset = g_assets[index];
        const std::uint64_t size = asset.data.size();
        const std::uint64_t left = asset.position < size ? size - asset.position : 0;
        call.Return(static_cast<std::uint32_t>(left));
    });
    registry.Add("AAsset_getLength64", [](HleCall& call) {
        const std::lock_guard asset_lock(g_asset_mutex);
        const std::size_t index = HandleSlot(call.Arg(0));
        const std::uint64_t size =
            index < g_assets.size() && !g_assets[index].closed ? g_assets[index].data.size() : 0;
        call.ReturnPair(static_cast<std::uint32_t>(size), static_cast<std::uint32_t>(size >> 32));
    });
    registry.Add("AAsset_getRemainingLength64", [](HleCall& call) {
        const std::lock_guard asset_lock(g_asset_mutex);
        const std::size_t index = HandleSlot(call.Arg(0));
        const std::uint64_t size =
            index < g_assets.size() && !g_assets[index].closed ? g_assets[index].data.size() : 0;
        const std::uint64_t position =
            index < g_assets.size() && !g_assets[index].closed ? g_assets[index].position : 0;
        const std::uint64_t left = position < size ? size - position : 0;
        call.ReturnPair(static_cast<std::uint32_t>(left), static_cast<std::uint32_t>(left >> 32));
    });
    registry.Add("AAsset_read", [](HleCall& call) {
        const std::lock_guard asset_lock(g_asset_mutex);
        const std::size_t index = HandleSlot(call.Arg(0));
        if (index >= g_assets.size() || g_assets[index].closed) {
            call.Return(static_cast<std::uint32_t>(-1));
             return;
        }
        Asset& asset = g_assets[index];
        const std::uint32_t wanted = call.Arg(2);
        const std::size_t left = asset.data.size() - static_cast<std::size_t>(asset.position);
        const std::size_t count = std::min<std::size_t>(wanted, left);
        if (count > 0) {
            call.CopyOut(call.Arg(1), asset.data.data() + asset.position, count);
            asset.position += count;
        }
        call.Return(static_cast<std::uint32_t>(count));
    });
    registry.Add("AAsset_seek", [](HleCall& call) {
        const std::lock_guard asset_lock(g_asset_mutex);
        const std::size_t index = HandleSlot(call.Arg(0));
        if (index >= g_assets.size() || g_assets[index].closed) {
            call.Return(static_cast<std::uint32_t>(-1));
            return;
        }
        std::uint64_t position = 0;
        const std::int64_t offset = static_cast<std::int32_t>(call.Arg(1));
        if (!SeekAsset(g_assets[index], offset, call.Arg(2), &position)) {
            call.Return(static_cast<std::uint32_t>(-1));
            return;
        }
        call.Return(static_cast<std::uint32_t>(position));
    });
    registry.Add("AAsset_seek64", [](HleCall& call) {
        const std::lock_guard asset_lock(g_asset_mutex);
        const std::size_t index = HandleSlot(call.Arg(0));
        if (index >= g_assets.size() || g_assets[index].closed) {
            call.ReturnPair(static_cast<std::uint32_t>(-1), static_cast<std::uint32_t>(-1));
            return;
        }
        // A 64-bit argument starts on an even register: r2:r3, whence stacked.
        const std::uint64_t bits = static_cast<std::uint64_t>(call.Arg(2)) |
                                   (static_cast<std::uint64_t>(call.Arg(3)) << 32);
        const std::int64_t offset = std::bit_cast<std::int64_t>(bits);
        std::uint64_t position = 0;
        if (!SeekAsset(g_assets[index], offset, call.Arg(4), &position)) {
            call.ReturnPair(static_cast<std::uint32_t>(-1), static_cast<std::uint32_t>(-1));
            return;
        }
        call.ReturnPair(static_cast<std::uint32_t>(position),
                        static_cast<std::uint32_t>(position >> 32));
    });
    registry.Add("AAsset_openFileDescriptor64", [](HleCall& call) {
        if (g_apk == nullptr || g_kernel == nullptr) {
            call.Return(static_cast<std::uint32_t>(-1));
            return;
        }
        std::string name;
        {
            const std::lock_guard asset_lock(g_asset_mutex);
            const std::size_t index = HandleSlot(call.Arg(0));
            if (index >= g_assets.size() || g_assets[index].closed) {
                call.Return(static_cast<std::uint32_t>(-1));
                return;
            }
            name = g_assets[index].name;
        }

        std::uint64_t start = 0;
        std::uint64_t length = 0;
        std::string error;
        const int descriptor = g_apk->OpenAssetFileDescriptor(name, &start, &length, &error);
        if (descriptor < 0) {
            if (!error.empty()) Log("asset fd: " + error);
            call.Return(static_cast<std::uint32_t>(-1));
            return;
        }
        const bool start_written = call.Arg(1) == 0 || call.CopyOut(call.Arg(1), &start, sizeof(start));
        const bool length_written =
            call.Arg(2) == 0 || call.CopyOut(call.Arg(2), &length, sizeof(length));
        if (!start_written || !length_written) {
            ::close(descriptor);
            call.Return(static_cast<std::uint32_t>(-1));
            return;
        }
        g_kernel->RegisterGuestFd(descriptor);
        call.Return(static_cast<std::uint32_t>(descriptor));
    });
    registry.Add("AAsset_openFileDescriptor", [](HleCall& call) {
        if (g_apk == nullptr || g_kernel == nullptr) {
            call.Return(static_cast<std::uint32_t>(-1));
            return;
        }
        std::string name;
        {
            const std::lock_guard asset_lock(g_asset_mutex);
            const std::size_t index = HandleSlot(call.Arg(0));
            if (index >= g_assets.size() || g_assets[index].closed) {
                call.Return(static_cast<std::uint32_t>(-1));
                return;
            }
            name = g_assets[index].name;
        }

        std::uint64_t start = 0;
        std::uint64_t length = 0;
        std::string error;
        const int descriptor = g_apk->OpenAssetFileDescriptor(name, &start, &length, &error);
        if (descriptor < 0) {
            if (!error.empty()) Log("asset fd: " + error);
            call.Return(static_cast<std::uint32_t>(-1));
            return;
        }
        // The legacy ARM ABI uses 32-bit off_t. Android documents that these
        // fields are truncated for large offsets; callers needing full ranges
        // use AAsset_openFileDescriptor64.
        const std::uint32_t start32 = static_cast<std::uint32_t>(start);
        const std::uint32_t length32 = static_cast<std::uint32_t>(length);
        const bool start_written =
            call.Arg(1) == 0 || call.CopyOut(call.Arg(1), &start32, sizeof(start32));
        const bool length_written =
            call.Arg(2) == 0 || call.CopyOut(call.Arg(2), &length32, sizeof(length32));
        if (!start_written || !length_written) {
            ::close(descriptor);
            call.Return(static_cast<std::uint32_t>(-1));
            return;
        }
        g_kernel->RegisterGuestFd(descriptor);
        call.Return(static_cast<std::uint32_t>(descriptor));
    });
	registry.Add("AAsset_isAllocated", [](HleCall& call) {
		const std::lock_guard asset_lock(g_asset_mutex);
		const std::size_t index = HandleSlot(call.Arg(0));

		call.Return(index < g_assets.size() && !g_assets[index].closed ? 1 : 0);
	});
    registry.Add("AAsset_getBuffer", [&registry](HleCall& call) {
        const std::lock_guard asset_lock(g_asset_mutex);
        const std::size_t index = HandleSlot(call.Arg(0));
        if (index >= g_assets.size() || g_assets[index].closed) {
            call.Return(0);
            return;
        }
        Asset& asset = g_assets[index];
        if (asset.buffer_cell == 0) {
            // An empty file has a buffer too; null is a failed read.
            const auto bytes = std::max(static_cast<std::uint32_t>(asset.data.size()), 1u);
            // The buffer outlives the call, so it cannot be a temporary: the
            // engine keeps the pointer until AAsset_close. It is mapped in the
            // guest's mmap window, which is the only part of the address space
            // sized for a whole resource pack, and falls back to the HLE data
            // area for platforms where the container wires no memory manager.
            std::uint32_t cell = 0;
            if (g_memory != nullptr) {
                cell = g_memory->Anonymous(bytes);
                asset.buffer_mapped = cell != 0;
            }
            if (cell == 0) {
                cell = registry.AllocateData(bytes);
                asset.buffer_mapped = false;
            }
            if (cell == 0) {
                call.Return(0);
                return;
            }
            asset.buffer_cell = cell;
            call.CopyOut(asset.buffer_cell, asset.data.data(), asset.data.size());
        }
        call.Return(asset.buffer_cell);
    });
    registry.Add("AAsset_close", [&registry](HleCall& call) {
        const std::lock_guard asset_lock(g_asset_mutex);
        const std::size_t index = HandleSlot(call.Arg(0));
        if (index < g_assets.size()) {
            Asset& asset = g_assets[index];
            if (asset.buffer_cell != 0) {
                if (asset.buffer_mapped && g_memory != nullptr) {
                    g_memory->ReleaseAnonymous(
                        asset.buffer_cell,
                        std::max(static_cast<std::uint32_t>(asset.data.size()), 1u));
                } else {
                    registry.ReleaseData(asset.buffer_cell);
                }
                asset.buffer_cell = 0;
                asset.buffer_mapped = false;
            }
            asset.closed = true;
        }
    });
    registry.Add("AAssetManager_openDir", [](HleCall& call) {
        const std::lock_guard asset_lock(g_asset_mutex);
        std::string name;
        call.ReadCString(call.Arg(1), name, 4096);
        AssetDir dir;
        dir.names = g_apk != nullptr ? g_apk->ListAssets(name) : std::vector<std::string>();
        // The platform never fails this call: AAssetManager_openDir wraps
        // AssetManager2::OpenDir in a handler even when the directory does not
        // exist, so the guest gets a valid iterator whose first name is null.
        // Answering null for an empty listing is something an application cannot
        // tell apart from a missing directory.
        g_asset_dirs.push_back(std::move(dir));
        call.Return(static_cast<std::uint32_t>(g_asset_dirs.size()));
    });
    registry.Add("AAssetDir_getNextFileName", [&registry](HleCall& call) {
        const std::lock_guard asset_lock(g_asset_mutex);
        const std::size_t index = HandleSlot(call.Arg(0));
        if (index >= g_asset_dirs.size()) {
            call.Return(0);
            return;
        }
        AssetDir& dir = g_asset_dirs[index];
        if (dir.next >= dir.names.size()) {
            call.Return(0);
            return;
        }
        const std::string& name = dir.names[dir.next++];
        if (dir.cell == 0) {
            dir.cell = registry.AllocateData(kAssetDirCell);
        }
        if (dir.cell == 0) {
            call.Return(0);
            return;
        }
        const std::size_t length = std::min<std::size_t>(name.size(), kAssetDirCell - 1);
        call.CopyOut(dir.cell, name.data(), length);
        const char terminator = 0;
        call.CopyOut(dir.cell + static_cast<std::uint32_t>(length), &terminator, 1);
        call.Return(dir.cell);
    });
    registry.Add("AAssetDir_close", [&registry](HleCall& call) {
        const std::lock_guard asset_lock(g_asset_mutex);
        const std::size_t index = HandleSlot(call.Arg(0));
        if (index >= g_asset_dirs.size()) {
            return;
        }
        AssetDir& dir = g_asset_dirs[index];
        if (dir.cell != 0) {
            registry.ReleaseData(dir.cell);
            dir.cell = 0;
        }
        dir.names.clear();
        dir.next = 0;
    });
    registry.Add("AAssetDir_rewind", [](HleCall& call) {
        const std::lock_guard asset_lock(g_asset_mutex);
        const std::size_t index = HandleSlot(call.Arg(0));
        if (index < g_asset_dirs.size()) {
            g_asset_dirs[index].next = 0;
        }
    });

    // ---- window and activity ---------------------------------------------
    // The size and format the guest renders at; the platform scales. A null or
    // unknown window answers -EINVAL.
    registry.Add("ANativeWindow_setBuffersGeometry", [](HleCall& call) {
        using Set = std::int32_t (*)(void*, std::int32_t, std::int32_t, std::int32_t);
        static const Set set_geometry = [] {
            void* library = ::dlopen("libandroid.so", RTLD_NOW | RTLD_LOCAL);
            return library != nullptr
                       ? reinterpret_cast<Set>(::dlsym(library, "ANativeWindow_setBuffersGeometry"))
                       : nullptr;
        }();
        void* window = LookupHostHandle(call.Arg(0));
        const std::int32_t result =
            (window != nullptr && set_geometry != nullptr)
                ? set_geometry(window, static_cast<std::int32_t>(call.Arg(1)),
                               static_cast<std::int32_t>(call.Arg(2)),
                               static_cast<std::int32_t>(call.Arg(3)))
                : -EINVAL;
        call.Return(static_cast<std::uint32_t>(result));
    });
    // The only way a Java-based engine (Unity above all) turns the Surface the
    // framework handed it into the window EGL draws on. The guest calls it with
    // one of the bridge's object handles, so the host reference has to come back
    // out through the bridge first. Without this the engine gets a null window,
    // never creates an EGL surface and sits on an idle thread -- what looked
    // like a black screen with no error anywhere.
    registry.Add("ANativeWindow_fromSurface", [](HleCall& call) {
        using FromSurface = void* (*)(JNIEnv*, jobject);
        static const auto from_surface = [] {
            void* library = ::dlopen("libandroid.so", RTLD_NOW | RTLD_LOCAL);
            return library != nullptr
                       ? reinterpret_cast<FromSurface>(::dlsym(library, "ANativeWindow_fromSurface"))
                       : nullptr;
        }();
        JniBridge* bridge = CurrentJniBridge();
        JNIEnv* env = bridge != nullptr ? bridge->HostEnvironment() : nullptr;
        jobject surface = bridge != nullptr ? bridge->ResolveGuestObject(call.Arg(1)) : nullptr;
        void* window = (env != nullptr && surface != nullptr && from_surface != nullptr)
                           ? from_surface(env, surface)
                           : nullptr;
        // One host window is one handle: an engine that asks for the window of
        // the same surface twice must not grow the table.
        const std::uint32_t handle = RegisterHostHandle(window);
        Log("ANativeWindow_fromSurface(handle=" + std::to_string(call.Arg(1)) + ") -> " +
            std::to_string(handle) + " host=" +
            std::to_string(reinterpret_cast<std::uintptr_t>(window)));
        call.Return(handle);
    });
    // The way back (API 26): the Surface Java object of a window the guest
    // holds, such as an AImageReader's, as an object handle of the current call.
    registry.Add("ANativeWindow_toSurface", [](HleCall& call) {
        using ToSurface = jobject (*)(JNIEnv*, void*);
        static const auto to_surface = [] {
            void* library = ::dlopen("libandroid.so", RTLD_NOW | RTLD_LOCAL);
            return library != nullptr
                       ? reinterpret_cast<ToSurface>(::dlsym(library, "ANativeWindow_toSurface"))
                       : nullptr;
        }();
        JniBridge* bridge = CurrentJniBridge();
        JNIEnv* env = bridge != nullptr ? bridge->HostEnvironment() : nullptr;
        void* window = LookupHostHandle(call.Arg(1));
        jobject surface = (env != nullptr && window != nullptr && to_surface != nullptr)
                              ? to_surface(env, window)
                              : nullptr;
        call.Return(surface != nullptr ? bridge->GuestObject(env, surface) : 0);
    });
    // ANativeWindow_fromSurface hands out a reference of its own, as on a
    // device, and an engine gives it back with ANativeWindow_release once its
    // EGL surface holds the window. Unity does this on every surface it gets.
    // A no-op release kept each window alive, and with it the view's
    // BLASTBufferQueue and its buffers: Stack Ball's open files grew by about
    // one per trip to the ad browser and back.
    registry.Add("ANativeWindow_acquire", [](HleCall& call) {
        AcquireHostWindow(LookupHostHandle(call.Arg(0)));
    });
    registry.Add("ANativeWindow_release", [](HleCall& call) {
        ReleaseHostWindow(LookupHostHandle(call.Arg(0)));
    });
    // The size of the window the framework handed over. An engine asks for it
    // before its first frame to size the framebuffer and the viewport; a zero
    // answer describes an empty surface.
    registry.Add("ANativeWindow_getWidth", [](HleCall& call) {
        call.Return(static_cast<std::uint32_t>(WindowExtent(call.Arg(0), false)));
    });
    registry.Add("ANativeWindow_getHeight", [](HleCall& call) {
        call.Return(static_cast<std::uint32_t>(WindowExtent(call.Arg(0), true)));
    });
    // The window's pixel format, as the platform reports it. A null or unknown
    // window answers -EINVAL, the platform's error for a failed query.
    registry.Add("ANativeWindow_getFormat", [](HleCall& call) {
        using Query = int (*)(void*);
        static const Query get_format = [] {
            void* library = ::dlopen("libandroid.so", RTLD_NOW | RTLD_LOCAL);
            return library != nullptr
                       ? reinterpret_cast<Query>(::dlsym(library, "ANativeWindow_getFormat"))
                       : nullptr;
        }();
        void* window = LookupHostHandle(call.Arg(0));
        const int format =
            (window != nullptr && get_format != nullptr) ? get_format(window) : -EINVAL;
        call.Return(static_cast<std::uint32_t>(format));
    });
    registry.Add("ANativeActivity_finish", [](HleCall&) {
        using Finish = void (*)(void*);
        static const auto finish = HostActivityFunction<Finish>("ANativeActivity_finish");
        void* host = g_host_native_activity.load(std::memory_order_acquire);
        if (host == nullptr || finish == nullptr) {
            Log("guest requested finish");
            return;
        }
        ARMBAT_LOG_INFO("Armbat", "ANativeActivity_finish: the platform's activity finishes");
        finish(host);
    });
    // What android.app.NativeActivity does with it: Window.setFlags(add,
    // add | remove) on the UI thread, which GuestNatives.setWindowFlags posts.
    // Keep-screen-on and fullscreen requests arrive here. The activity is
    // ANativeActivity.clazz (offset 12), the handle the container wrote.
    registry.Add("ANativeActivity_setWindowFlags", [](HleCall& call) {
        const std::uint32_t add = call.Arg(1);
        const std::uint32_t remove = call.Arg(2);
        using SetFlags = void (*)(void*, std::uint32_t, std::uint32_t);
        static const auto set_flags = HostActivityFunction<SetFlags>("ANativeActivity_setWindowFlags");
        if (void* host = g_host_native_activity.load(std::memory_order_acquire);
            host != nullptr && set_flags != nullptr) {
            set_flags(host, add, remove);
            ARMBAT_LOG_INFO("Armbat", "ANativeActivity_setWindowFlags(add=0x%x, remove=0x%x): platform activity",
                            add, remove);
            return;
        }
        JniBridge* bridge = CurrentJniBridge();
        JNIEnv* env = bridge != nullptr ? bridge->HostEnvironment() : nullptr;
        std::uint32_t clazz = 0;
        jobject activity = nullptr;
        if (bridge != nullptr && call.Arg(0) != 0 &&
            call.CopyIn(call.Arg(0) + 12, &clazz, sizeof(clazz)) && clazz != 0) {
            activity = bridge->ResolveGuestObject(clazz);
        }
        const jclass target = g_window_flags_class.load(std::memory_order_acquire);
        const jmethodID method = g_window_flags_method.load(std::memory_order_relaxed);
        if (env == nullptr || activity == nullptr || target == nullptr || method == nullptr) {
            ARMBAT_LOG_WARN("Armbat",
                            "ANativeActivity_setWindowFlags(add=0x%x, remove=0x%x) dropped: "
                            "no activity or no Java helper",
                            add, remove);
            return;
        }
        env->CallStaticVoidMethod(target, method, activity, static_cast<jint>(add),
                                  static_cast<jint>(add | remove));
        if (env->ExceptionCheck() != JNI_FALSE) {
            env->ExceptionClear();
            ARMBAT_LOG_WARN("Armbat",
                            "ANativeActivity_setWindowFlags(add=0x%x, remove=0x%x): Java threw",
                            add, remove);
            return;
        }
        ARMBAT_LOG_INFO("Armbat", "ANativeActivity_setWindowFlags(add=0x%x, remove=0x%x) posted",
                        add, remove);
    });
    // Throwback32: the soft keyboard (SetSoftInput).
    registry.Add("ANativeActivity_showSoftInput",
                 [](HleCall& call) { SetSoftInput(call, true, call.Arg(1)); });
    registry.Add("ANativeActivity_hideSoftInput",
                 [](HleCall& call) { SetSoftInput(call, false, call.Arg(1)); });
    // Throwback32: the same for the window's pixel format (PixelFormat values),
    // which NativeActivity applies as Window.setFormat on the UI thread.
    registry.Add("ANativeActivity_setWindowFormat", [](HleCall& call) {
        const auto format = static_cast<std::int32_t>(call.Arg(1));
        using SetFormat = void (*)(void*, std::int32_t);
        static const auto set_format = HostActivityFunction<SetFormat>("ANativeActivity_setWindowFormat");
        if (void* host = g_host_native_activity.load(std::memory_order_acquire);
            host != nullptr && set_format != nullptr) {
            set_format(host, format);
            ARMBAT_LOG_INFO("Armbat", "ANativeActivity_setWindowFormat(%d): platform activity", format);
            return;
        }
        JniBridge* bridge = CurrentJniBridge();
        JNIEnv* env = bridge != nullptr ? bridge->HostEnvironment() : nullptr;
        std::uint32_t clazz = 0;
        jobject activity = nullptr;
        if (bridge != nullptr && call.Arg(0) != 0 &&
            call.CopyIn(call.Arg(0) + 12, &clazz, sizeof(clazz)) && clazz != 0) {
            activity = bridge->ResolveGuestObject(clazz);
        }
        const jclass target = g_window_flags_class.load(std::memory_order_acquire);
        const jmethodID method = g_window_format_method.load(std::memory_order_relaxed);
        if (env == nullptr || activity == nullptr || target == nullptr || method == nullptr) {
            ARMBAT_LOG_WARN("Armbat",
                            "ANativeActivity_setWindowFormat(%d) dropped: "
                            "no activity or no Java helper",
                            format);
            return;
        }
        env->CallStaticVoidMethod(target, method, activity, static_cast<jint>(format));
        if (env->ExceptionCheck() != JNI_FALSE) {
            env->ExceptionClear();
            ARMBAT_LOG_WARN("Armbat", "ANativeActivity_setWindowFormat(%d): Java threw", format);
            return;
        }
        ARMBAT_LOG_INFO("Armbat", "ANativeActivity_setWindowFormat(%d) posted", format);
    });

    // Audio (OpenSL ES) has its own file: its objects need guest-side vtables,
    // which is a different kind of work from the flat calls above.
    RegisterOpenslesFunctions(registry);
    RegisterAaudioFunctions(registry);
    RegisterMediandkFunctions(registry);
    RegisterSensorFunctions(registry);
    RegisterCameraFunctions(registry);
    RegisterPlatformFunctions(registry);

    // ---- looper -----------------------------------------------------------
    registry.Add("ALooper_prepare", [](HleCall& call) {
        if (g_thread_looper == nullptr) {
            CreateThreadLooper();
        }
        call.Return(g_thread_looper != nullptr ? g_thread_looper->handle : 0u);
    });
    registry.Add("ALooper_forThread", [](HleCall& call) {
        if (g_thread_looper != nullptr) {
            call.Return(g_thread_looper->handle);
            return;
        }
        // A platform thread with a loop of its own: the UI thread (see
        // HostBackedLooper). Every other thread has none until it prepares one.
        const HostLooperApi& api = HostLoopers();
        ALooper* const host = api.for_thread != nullptr ? api.for_thread() : nullptr;
        if (host == nullptr) {
            call.Return(0);
            return;
        }
        Looper* const looper = HostBackedLooper(host);
        static std::atomic<int> reported{0};
        if (reported.fetch_add(1, std::memory_order_relaxed) < 4) {
            ARMBAT_LOG_INFO("Armbat", "looper: tid %d answers its platform looper as %u",
                            ::gettid(), looper->handle);
        }
        call.Return(looper->handle);
    });
    registry.Add("ALooper_acquire", [](HleCall&) {});
    registry.Add("ALooper_release", [](HleCall&) {});
    // A wake belongs to one looper: the byte goes into that looper's pipe and
    // its own poll answers ALOOPER_POLL_WAKE, which is what the platform
    // promises. Answering an ident instead turns every cut-short wait into a
    // phantom event that drains somebody else's queue.
    registry.Add("ALooper_wake", [](HleCall& call) {
        Looper* looper = LooperForHandle(call.Arg(0));
        if (looper != nullptr && looper->host != nullptr) {
            if (HostLoopers().wake != nullptr) {
                HostLoopers().wake(looper->host);
            }
            return;
        }
        if (looper == nullptr || looper->wake_write < 0) {
            return;
        }
        const char byte = 1;
        // A full pipe already carries a wake the reader has not taken yet.
        const ssize_t written = ::write(looper->wake_write, &byte, 1);
        (void)written;
    });
    registry.Add("ALooper_addFd", [](HleCall& call) {
        Looper* looper = LooperForHandle(call.Arg(0));
        if (looper == nullptr) {
            call.Return(static_cast<std::uint32_t>(-1));
            return;
        }
        const LooperSource source{call.Arg(1), call.Arg(2), call.Arg(3), call.Arg(4),
                                  call.Arg(5)};
        if (looper->host != nullptr) {
            const int result = HostLooperAddFd(*looper, source);
            ARMBAT_LOG_INFO("Armbat",
                            "looper: platform addFd fd=%d ident=%d events=0x%x callback=0x%08x "
                            "data=0x%08x -> %d",
                            static_cast<int>(source.fd), static_cast<int>(source.ident),
                            static_cast<unsigned>(source.events), source.callback, source.data,
                            result);
            call.Return(static_cast<std::uint32_t>(result));
            return;
        }
        LooperAddSource(*looper, source);
        ARMBAT_LOG_INFO("Armbat",
                            "looper: addFd fd=%d ident=%d events=0x%x callback=0x%08x data=0x%08x",
                            static_cast<int>(source.fd), static_cast<int>(source.ident),
                            static_cast<unsigned>(source.events), source.callback, source.data);
        call.Return(1);
    });
    registry.Add("ALooper_removeFd", [](HleCall& call) {
        Looper* looper = LooperForHandle(call.Arg(0));
        if (looper != nullptr && looper->host != nullptr) {
            const HostLooperApi& api = HostLoopers();
            call.Return(static_cast<std::uint32_t>(
                api.remove_fd != nullptr
                    ? api.remove_fd(looper->host, static_cast<int>(call.Arg(1)))
                    : -1));
            return;
        }
        // 0 for a descriptor that was not there, as the platform answers.
        call.Return(looper == nullptr ? static_cast<std::uint32_t>(-1)
                                      : LooperRemoveSource(*looper, call.Arg(1)) ? 1u : 0u);
    });
    registry.Add("ALooper_pollOnce", [](HleCall& call) {
        call.Return(static_cast<std::uint32_t>(
            PollLooperOnce(call, PollOut(call), static_cast<std::int32_t>(call.Arg(0)))));
    });
    registry.Add("ALooper_pollAll", [](HleCall& call) {
        const PollOut out(call);
        const auto timeout = static_cast<std::int32_t>(call.Arg(0));
        const auto start = std::chrono::steady_clock::now();
        std::int32_t result = PollLooperOnce(call, out, timeout);
        // A callback does not end the wait: it goes on for the time that is left.
        while (result == kLooperCallback) {
            std::int32_t left = timeout;
            if (timeout > 0) {
                const auto spent = std::chrono::duration_cast<std::chrono::milliseconds>(
                                       std::chrono::steady_clock::now() - start)
                                       .count();
                left = spent >= timeout ? 0 : static_cast<std::int32_t>(timeout - spent);
            }
            result = PollLooperOnce(call, out, left);
        }
        call.Return(static_cast<std::uint32_t>(result));
    });

    // ---- input ------------------------------------------------------------
    //
    // The container feeds the queue from the host's touch stream
    // (GuestNatives.touch); the archive drains it from its own loop. The wake
    // pipe is what makes ALooper_pollAll return LOOPER_ID_INPUT the way a
    // device's input queue does -- without it the loop sleeps through touches.
    registry.Add("AInputQueue_attachLooper", [](HleCall& call) {
        const int fd = GuestInputQueue::Instance().Attach();
        if (fd < 0) {
            return;
        }
        // The queue goes on the looper the caller names, exactly as on a device.
        Looper* looper = LooperForHandle(call.Arg(1));
        if (looper == nullptr) {
            looper = g_thread_looper != nullptr ? g_thread_looper : CreateThreadLooper();
        }
        if (looper == nullptr) {
            return;
        }
        // A queue has one consumer: the platform attaches it to one looper, and
        // a later attach moves it instead of leaving two readers behind. Two
        // readers split one gesture between them -- one takes the down, the
        // other the move -- and an archive waiting for the rest of that gesture
        // then waits for a touch that was already delivered to somebody else.
        const LooperSource source{static_cast<std::uint32_t>(fd), call.Arg(2),
                                  static_cast<std::uint32_t>(POLLIN), call.Arg(3), call.Arg(4)};
        {
            const std::lock_guard lock(Loopers().mutex);
            for (auto& entry : Loopers().by_handle) {
                if (entry.second.get() != looper) {
                    LooperRemoveSource(*entry.second, static_cast<std::uint32_t>(fd));
                }
            }
            LooperAddSource(*looper, source);
        }
        ARMBAT_LOG_INFO("Armbat",
                            "input: attachLooper looper=%u ident=%d callback=0x%08x data=0x%08x",
                            static_cast<unsigned>(looper->handle),
                            static_cast<int>(source.ident), source.callback, source.data);
    });
    registry.Add("AInputQueue_detachLooper", [](HleCall&) {
        const int fd = GuestInputQueue::Instance().ReadFd();
        if (fd < 0) {
            return;
        }
        {
            // One queue, one owner: the descriptor leaves every looper it was
            // attached to, so a re-attach cannot leave a stale reader behind.
            LooperTable& table = Loopers();
            const std::lock_guard lock(table.mutex);
            for (auto& entry : table.by_handle) {
                LooperRemoveSource(*entry.second, static_cast<std::uint32_t>(fd));
            }
        }
        GuestInputQueue::Instance().Detach(fd);
    });
    registry.Add("AInputQueue_getEvent", [&registry](HleCall& call) {
        InputEvent event;
        if (!GuestInputQueue::Instance().Pop(&event)) {
            call.Return(static_cast<std::uint32_t>(-1));
            return;
        }
        const std::uint32_t address = StoreInputEvent(registry, event);
        if (address == 0 || !call.CopyOut(call.Arg(1), &address, sizeof(address))) {
            ReleaseInputEvent(address);
            GuestInputQueue::Instance().Answer(event.ticket, true);  // lost, not refused
            call.Return(static_cast<std::uint32_t>(-1));
            return;
        }
        call.Return(0);
    });
    // The IME lives in the host and never sees a guest event, so nothing is
    // dispatched for it: the archive handles every event itself.
    registry.Add("AInputQueue_preDispatchEvent", [](HleCall& call) { call.Return(0); });
    // Throwback32: 1 when an event waits, 0 when none (the platform's answers).
    registry.Add("AInputQueue_hasEvents", [](HleCall& call) {
        call.Return(GuestInputQueue::Instance().HasEvents() ? 1u : 0u);
    });
    registry.Add("AInputQueue_finishEvent", [](HleCall& call) {
        GuestInputQueue::Instance().Answer(ReleaseInputEvent(call.Arg(1)), call.Arg(2) != 0);
    });

    registry.Add("AInputEvent_getType", [](HleCall& call) {
        const GuestInputEvent* event = InputEventAt(call, call.Arg(0));
        call.Return(event != nullptr ? static_cast<std::uint32_t>(event->type) : 0u);
    });
    registry.Add("AInputEvent_getSource", [](HleCall& call) {
        const GuestInputEvent* event = InputEventAt(call, call.Arg(0));
        call.Return(event != nullptr ? static_cast<std::uint32_t>(event->source) : 0u);
    });
    registry.Add("AInputEvent_getDeviceId", [](HleCall& call) {
        const GuestInputEvent* event = InputEventAt(call, call.Arg(0));
        call.Return(event != nullptr ? static_cast<std::uint32_t>(event->device_id) : 0u);
    });
    registry.Add("AMotionEvent_getAction", [](HleCall& call) {
        const GuestInputEvent* event = MotionEventAt(call, call.Arg(0));
        call.Return(event != nullptr ? static_cast<std::uint32_t>(event->action) : 0u);
    });
    registry.Add("AMotionEvent_getPointerCount", [](HleCall& call) {
        const GuestInputEvent* event = MotionEventAt(call, call.Arg(0));
        call.Return(event != nullptr ? static_cast<std::uint32_t>(event->pointer_count) : 0u);
    });
    registry.Add("AMotionEvent_getPointerId", [](HleCall& call) {
        const GuestInputPointer* pointer = InputPointerAt(call, call.Arg(0), call.Arg(1));
        call.Return(pointer != nullptr ? static_cast<std::uint32_t>(pointer->id) : 0u);
    });
    const auto add_motion_float = [&registry](const char* name,
                                              float GuestInputPointer::*field) {
        registry.Add(name, [field](HleCall& call) {
            const GuestInputPointer* pointer = InputPointerAt(call, call.Arg(0), call.Arg(1));
            ReturnFloat(call, pointer != nullptr ? pointer->*field : 0.0f);
        });
    };
    add_motion_float("AMotionEvent_getX", &GuestInputPointer::x);
    add_motion_float("AMotionEvent_getY", &GuestInputPointer::y);
    add_motion_float("AMotionEvent_getRawX", &GuestInputPointer::raw_x);
    add_motion_float("AMotionEvent_getRawY", &GuestInputPointer::raw_y);
    add_motion_float("AMotionEvent_getPressure", &GuestInputPointer::pressure);
    add_motion_float("AMotionEvent_getSize", &GuestInputPointer::size);
    add_motion_float("AMotionEvent_getTouchMajor", &GuestInputPointer::touch_major);
    add_motion_float("AMotionEvent_getTouchMinor", &GuestInputPointer::touch_minor);
    add_motion_float("AMotionEvent_getToolMajor", &GuestInputPointer::touch_major);
    add_motion_float("AMotionEvent_getToolMinor", &GuestInputPointer::touch_minor);
    registry.Add("AMotionEvent_getToolType", [](HleCall& call) {
        const GuestInputPointer* pointer = InputPointerAt(call, call.Arg(0), call.Arg(1));
        call.Return(pointer != nullptr ? static_cast<std::uint32_t>(pointer->tool_type) : 0u);
    });
    // The container queues complete events: the host's historical samples are
    // already part of the move stream, so no event carries history of its own.
    registry.Add("AMotionEvent_getHistorySize", [](HleCall& call) { call.Return(0); });
    // Nanoseconds since boot, which is what the platform answers. The host's
    // events carry milliseconds, and a zero here made every frame look
    // simultaneous to a game that measures the time between two events.
    const auto add_motion_time = [](std::int64_t GuestInputEvent::*field) {
        return [field](HleCall& call) {
            const GuestInputEvent* event = MotionEventAt(call, call.Arg(0));
            const std::int64_t nanos = event != nullptr ? event->*field * 1000000 : 0;
            call.ReturnPair(static_cast<std::uint32_t>(nanos & 0xffffffffu),
                            static_cast<std::uint32_t>(nanos >> 32));
        };
    };
    registry.Add("AMotionEvent_getEventTime",
                 add_motion_time(&GuestInputEvent::event_time));
    registry.Add("AMotionEvent_getDownTime",
                 add_motion_time(&GuestInputEvent::down_time));
    // The platform keeps a short history of samples inside one move event; this
    // container queues one sample per event, so the history size is zero. An
    // archive that asks for a historical sample anyway (index 0 is the one a
    // batch-less stream implies) must get the sample the event carries, not a
    // zero: a zero coordinate puts the touch in the corner of the screen and
    // every hit test misses.
    const auto return_axis = [](HleCall& call) {
        const GuestInputPointer* pointer = InputPointerAt(call, call.Arg(0), call.Arg(2));
        if (pointer == nullptr) {
            ReturnFloat(call, 0.0f);
            return;
        }
        float value = 0.0f;
        switch (static_cast<int>(call.Arg(1))) {
            case 0: value = pointer->x; break;            // AMOTION_EVENT_AXIS_X
            case 1: value = pointer->y; break;            // AMOTION_EVENT_AXIS_Y
            case 2: value = pointer->pressure; break;     // AMOTION_EVENT_AXIS_PRESSURE
            case 3: value = pointer->size; break;         // AMOTION_EVENT_AXIS_SIZE
            case 4: value = pointer->touch_major; break;  // AMOTION_EVENT_AXIS_TOUCH_MAJOR
            case 5: value = pointer->touch_minor; break;  // AMOTION_EVENT_AXIS_TOUCH_MINOR
            case 6: value = pointer->touch_major; break;  // AMOTION_EVENT_AXIS_TOOL_MAJOR
            case 7: value = pointer->touch_minor; break;  // AMOTION_EVENT_AXIS_TOOL_MINOR
            default:
                // A gamepad's event has one pointer.
                if (call.Arg(1) < kInputAxes && call.Arg(2) == 0) {
                    value = MotionEventAt(call, call.Arg(0))->axes[call.Arg(1)];
                }
                break;
        }
        ReturnFloat(call, value);
    };
    const auto add_historical_float = [&registry](const char* name,
                                                  float GuestInputPointer::*field) {
        registry.Add(name, [field](HleCall& call) {
            const GuestInputPointer* pointer = InputPointerAt(call, call.Arg(0), call.Arg(1));
            ReturnFloat(call, pointer != nullptr ? pointer->*field : 0.0f);
        });
    };
    add_historical_float("AMotionEvent_getHistoricalX", &GuestInputPointer::x);
    add_historical_float("AMotionEvent_getHistoricalY", &GuestInputPointer::y);
    add_historical_float("AMotionEvent_getHistoricalRawX", &GuestInputPointer::raw_x);
    add_historical_float("AMotionEvent_getHistoricalRawY", &GuestInputPointer::raw_y);
    add_historical_float("AMotionEvent_getHistoricalPressure", &GuestInputPointer::pressure);
    add_historical_float("AMotionEvent_getHistoricalSize", &GuestInputPointer::size);
    // Throwback32: the rest of the historical getters, the same fields the
    // current-sample getters answer (orientation is not carried: 0, as there).
    add_historical_float("AMotionEvent_getHistoricalTouchMajor", &GuestInputPointer::touch_major);
    add_historical_float("AMotionEvent_getHistoricalTouchMinor", &GuestInputPointer::touch_minor);
    add_historical_float("AMotionEvent_getHistoricalToolMajor", &GuestInputPointer::touch_major);
    add_historical_float("AMotionEvent_getHistoricalToolMinor", &GuestInputPointer::touch_minor);
    registry.Add("AMotionEvent_getHistoricalOrientation", [](HleCall& call) { call.Return(0); });
    // (event, axis, pointer, history): the current sample, as above.
    registry.Add("AMotionEvent_getHistoricalAxisValue", return_axis);
    // No event carries a button of its own or a gesture classification
    // (AMOTION_EVENT_CLASSIFICATION_NONE).
    registry.Add("AMotionEvent_getActionButton", [](HleCall& call) { call.Return(0); });
    registry.Add("AMotionEvent_getClassification", [](HleCall& call) { call.Return(0); });
    registry.Add("AMotionEvent_getHistoricalEventTime",
                 add_motion_time(&GuestInputEvent::event_time));
    registry.Add("AMotionEvent_getMetaState", [](HleCall& call) {
        const GuestInputEvent* event = MotionEventAt(call, call.Arg(0));
        call.Return(event != nullptr ? static_cast<std::uint32_t>(event->meta_state) : 0u);
    });
    registry.Add("AMotionEvent_getFlags", [](HleCall& call) {
        const GuestInputEvent* event = MotionEventAt(call, call.Arg(0));
        call.Return(event != nullptr ? static_cast<std::uint32_t>(event->flags) : 0u);
    });
    registry.Add("AMotionEvent_getButtonState", [](HleCall& call) {
        const GuestInputEvent* event = MotionEventAt(call, call.Arg(0));
        call.Return(event != nullptr ? static_cast<std::uint32_t>(event->button_state) : 0u);
    });
    registry.Add("AMotionEvent_getEdgeFlags", [](HleCall& call) {
        const GuestInputEvent* event = MotionEventAt(call, call.Arg(0));
        call.Return(event != nullptr ? static_cast<std::uint32_t>(event->edge_flags) : 0u);
    });
    // The action index is the high byte of the packed action; an event that
    // names no pointer answers index 0, as the platform does.
    registry.Add("AMotionEvent_getActionIndex", [](HleCall& call) {
        const GuestInputEvent* event = MotionEventAt(call, call.Arg(0));
        call.Return(event != nullptr
                        ? static_cast<std::uint32_t>((event->action >> 8) & 0xff)
                        : 0u);
    });
    registry.Add("AMotionEvent_findPointerIndex", [](HleCall& call) {
        const GuestInputEvent* event = MotionEventAt(call, call.Arg(0));
        const auto wanted = static_cast<std::int32_t>(call.Arg(1));
        if (event != nullptr) {
            for (std::uint32_t index = 0; index < static_cast<std::uint32_t>(event->pointer_count);
                 ++index) {
                const GuestInputPointer* pointer = InputPointerAt(call, call.Arg(0), index);
                if (pointer != nullptr && pointer->id == wanted) {
                    call.Return(index);
                    return;
                }
            }
        }
        call.Return(static_cast<std::uint32_t>(-1));
    });
    // The guest's window covers the whole virtual screen, so no event is ever
    // offset from it; only the precision is the identity of the units.
    for (const char* name : {"AMotionEvent_getXOffset", "AMotionEvent_getYOffset"}) {
        registry.Add(name, [](HleCall& call) { ReturnFloat(call, 0.0f); });
    }
    for (const char* name : {"AMotionEvent_getXPrecision", "AMotionEvent_getYPrecision"}) {
        registry.Add(name, [](HleCall& call) { ReturnFloat(call, 1.0f); });
    }
    // AMOTION_EVENT_ORIENTATION_0: the touch surface is upright, which is what
    // the guest's virtual screen is, whatever the device's rotation.
    registry.Add("AMotionEvent_getOrientation", [](HleCall& call) { call.Return(0); });
    registry.Add("AMotionEvent_getAxisValue", return_axis);
    registry.Add("AKeyEvent_getAction", [](HleCall& call) {
        const GuestInputEvent* event = KeyEventAt(call, call.Arg(0));
        call.Return(event != nullptr ? static_cast<std::uint32_t>(event->action) : 0u);
    });
    registry.Add("AKeyEvent_getKeyCode", [](HleCall& call) {
        const GuestInputEvent* event = KeyEventAt(call, call.Arg(0));
        call.Return(event != nullptr ? static_cast<std::uint32_t>(event->key_code) : 0u);
    });
    registry.Add("AKeyEvent_getMetaState", [](HleCall& call) {
        const GuestInputEvent* event = KeyEventAt(call, call.Arg(0));
        call.Return(event != nullptr ? static_cast<std::uint32_t>(event->meta_state) : 0u);
    });
    registry.Add("AKeyEvent_getRepeatCount", [](HleCall& call) {
        const GuestInputEvent* event = KeyEventAt(call, call.Arg(0));
        call.Return(event != nullptr ? static_cast<std::uint32_t>(event->repeat_count) : 0u);
    });
    registry.Add("AKeyEvent_getFlags", [](HleCall& call) {
        const GuestInputEvent* event = KeyEventAt(call, call.Arg(0));
        call.Return(event != nullptr ? static_cast<std::uint32_t>(event->flags) : 0u);
    });
    registry.Add("AKeyEvent_getScanCode", [](HleCall& call) {
        const GuestInputEvent* event = KeyEventAt(call, call.Arg(0));
        call.Return(event != nullptr ? static_cast<std::uint32_t>(event->scan_code) : 0u);
    });
    // A key carries its times the way a touch does: the platform answers
    // nanoseconds since boot and the queued event holds milliseconds.
    const auto add_key_time = [](std::int64_t GuestInputEvent::*field) {
        return [field](HleCall& call) {
            const GuestInputEvent* event = KeyEventAt(call, call.Arg(0));
            const std::int64_t nanos = event != nullptr ? event->*field * 1000000 : 0;
            call.ReturnPair(static_cast<std::uint32_t>(nanos & 0xffffffffu),
                            static_cast<std::uint32_t>(nanos >> 32));
        };
    };
    registry.Add("AKeyEvent_getEventTime", add_key_time(&GuestInputEvent::event_time));
    registry.Add("AKeyEvent_getDownTime", add_key_time(&GuestInputEvent::down_time));

    // ---- EGL --------------------------------------------------------------
    //
    // EGL objects are host pointers but only 32 bits wide in the guest, so every
    // display, config, context and surface crosses the boundary through the
    // shared handle table. Attribute lists are int arrays and are copied.
    registry.Add("eglGetDisplay", [](HleCall& call) {
        using Function = void* (*)(void*);
        const auto function = reinterpret_cast<Function>(EglSymbol("eglGetDisplay"));
        void* display =
            function != nullptr
                ? function(reinterpret_cast<void*>(static_cast<std::uintptr_t>(call.Arg(0))))
                : nullptr;
        const std::uint32_t handle = RegisterHostHandle(display);
        Log("eglGetDisplay(" + std::to_string(call.Arg(0)) + ") -> handle " +
            std::to_string(handle) + " host " + std::to_string(reinterpret_cast<std::uintptr_t>(display)));
        call.Return(handle);
    });
    registry.Add("eglInitialize", [](HleCall& call) {
        using Function = int (*)(void*, int*, int*);
        const auto function = reinterpret_cast<Function>(EglSymbol("eglInitialize"));
        void* display = LookupHostHandle(call.Arg(0));
        int major = 0;
        int minor = 0;
        const int result =
            (function != nullptr && display != nullptr) ? function(display, &major, &minor) : 0;
        if (result != 0 && call.Arg(1) != 0) {
            call.CopyOut(call.Arg(1), &major, sizeof(major));
        }
        if (result != 0 && call.Arg(2) != 0) {
            call.CopyOut(call.Arg(2), &minor, sizeof(minor));
        }
        Log("eglInitialize(display=" + std::to_string(call.Arg(0)) + ") -> " +
            std::to_string(result) + " " + std::to_string(major) + "." + std::to_string(minor));
        call.Return(static_cast<std::uint32_t>(result));
    });
    registry.Add("eglChooseConfig", [](HleCall& call) {
        using Function = int (*)(void*, const int*, void**, int, int*);
        const auto function = reinterpret_cast<Function>(EglSymbol("eglChooseConfig"));
        void* display = LookupHostHandle(call.Arg(0));
        const std::vector<std::int32_t> attribs = ReadInts(call, call.Arg(1));
        const int count = static_cast<int>(call.Arg(3));
        // Ask for a full page of configs even when the caller only wants the
        // count (config_size == 0); some implementations report zero matches
        // when the output array is too small to hold them. Without an array
        // the count is of all that match, so a full page asks for a larger one.
        int capacity = std::max(count, 64);
        std::vector<void*> configs;
        int found = 0;
        int result = 0;
        for (;; capacity *= 4) {
            configs.assign(static_cast<std::size_t>(capacity), nullptr);
            result = (function != nullptr && display != nullptr)
                         ? function(display, attribs.data(), configs.data(), capacity, &found)
                         : 0;
            if (result == 0 || call.Arg(2) != 0 || found < capacity || capacity >= 65536) {
                break;
            }
        }
        if (result != 0 && call.Arg(2) != 0 && count > 0) {
            const int produced = std::min(found, count);
            std::vector<std::uint32_t> handles(static_cast<std::size_t>(produced), 0);
            for (int i = 0; i < produced; ++i) {
                handles[static_cast<std::size_t>(i)] =
                    RegisterHostHandle(configs[static_cast<std::size_t>(i)]);
            }
            call.CopyOut(call.Arg(2), handles.data(), handles.size() * sizeof(std::uint32_t));
        }
        // EGL writes num_config only when the call succeeds, and with an array
        // it is the number written: an engine that asks for 32 and loops over
        // the answer would run past its array on the driver's total.
        if (result != 0 && call.Arg(4) != 0) {
            const int written = call.Arg(2) != 0 ? std::clamp(count, 0, found) : found;
            call.CopyOut(call.Arg(4), &written, sizeof(written));
        }
        // eglGetError is the guest's to call: asking here would clear it.
        std::string line = "eglChooseConfig(display=" + std::to_string(call.Arg(0)) + " count=" +
                           std::to_string(count) + ") -> " + std::to_string(result) + " found=" +
                           std::to_string(found) + " attribs:";
        for (const std::int32_t value : attribs) {
            line += " " + std::to_string(value);
        }
        Log(line);
        call.Return(static_cast<std::uint32_t>(result));
    });
    registry.Add("eglGetConfigAttrib", [](HleCall& call) {
        using Function = int (*)(void*, void*, int, int*);
        const auto function = reinterpret_cast<Function>(EglSymbol("eglGetConfigAttrib"));
        void* config = LookupHostHandle(call.Arg(1));
        int value = 0;
        const int result =
            (function != nullptr && config != nullptr)
                ? function(LookupHostHandle(call.Arg(0)), config, static_cast<int>(call.Arg(2)),
                           &value)
                : 0;
        if (result != 0 && call.Arg(3) != 0) {
            call.CopyOut(call.Arg(3), &value, sizeof(value));
        }
        Log("eglGetConfigAttrib(config=" + std::to_string(call.Arg(1)) + " attr=" +
            std::to_string(call.Arg(2)) + ") -> " + std::to_string(result) + " value=" +
            std::to_string(value));
        call.Return(static_cast<std::uint32_t>(result));
    });
    // RetroArch counts the configs first (configs == NULL) and gives up on
    // EGL when the count fails, so the call is the platform's, with every
    // config it hands out entered in the handle table like eglChooseConfig's.
    registry.Add("eglGetConfigs", [](HleCall& call) {
        using Function = int (*)(void*, void**, int, int*);
        const auto function = reinterpret_cast<Function>(EglSymbol("eglGetConfigs"));
        void* display = LookupHostHandle(call.Arg(0));
        const int count = static_cast<int>(call.Arg(2));
        int found = 0;
        int result = 0;
        if (function != nullptr && display != nullptr) {
            if (call.Arg(1) == 0 || count <= 0) {
                result = function(display, nullptr, 0, &found);
            } else {
                std::vector<void*> configs(static_cast<std::size_t>(count), nullptr);
                result = function(display, configs.data(), count, &found);
                if (result != 0) {
                    const int produced = std::min(found, count);
                    std::vector<std::uint32_t> handles(static_cast<std::size_t>(produced), 0);
                    for (int i = 0; i < produced; ++i) {
                        handles[static_cast<std::size_t>(i)] =
                            RegisterHostHandle(configs[static_cast<std::size_t>(i)]);
                    }
                    call.CopyOut(call.Arg(1), handles.data(),
                                 handles.size() * sizeof(std::uint32_t));
                }
            }
        }
        if (result != 0 && call.Arg(3) != 0) {
            call.CopyOut(call.Arg(3), &found, sizeof(found));
        }
        Log("eglGetConfigs(display=" + std::to_string(call.Arg(0)) + " size=" +
            std::to_string(count) + ") -> " + std::to_string(result) + " found=" +
            std::to_string(found));
        call.Return(static_cast<std::uint32_t>(result));
    });
    registry.Add("eglCreateContext", [](HleCall& call) {
        using Function = void* (*)(void*, void*, void*, const int*);
        const auto function = reinterpret_cast<Function>(EglSymbol("eglCreateContext"));
        std::vector<std::int32_t> attribs = ReadInts(call, call.Arg(3));
        // Throwback32: a version up to 3.0 goes through as it is; the driver
        // answers ES 3.x for 2 anyway. 3.1 and 3.2 are refused, because every
        // version answer this layer gives says 3.0 (GlesOverrideValue). Unity
        // 5.3 probes 3.1 here, picks its ES 3.1 level when it gets a context,
        // then reads 3.0 back and exits with "GPU not supported" (Ketchapp's
        // Stack); refused, it takes its ES 3.0 level as on a 3.0 device. The
        // refusal is the driver's own, for a version nobody has, so
        // eglGetError answers what it does for any such request.
        std::string attrib_text;
        for (const std::int32_t value : attribs) {
            attrib_text += " " + std::to_string(value);
        }
        std::int32_t* major = nullptr;
        std::int32_t minor = 0;
        for (std::size_t index = 0; index + 1 < attribs.size() && attribs[index] != 0x3038;
             index += 2) {
            if (attribs[index] == 0x3098) {  // EGL_CONTEXT_MAJOR_VERSION
                major = &attribs[index + 1];
            } else if (attribs[index] == 0x30fb) {  // EGL_CONTEXT_MINOR_VERSION
                minor = attribs[index + 1];
            }
        }
        if (major != nullptr && *major == 3 && minor > 0) {
            Log("eglCreateContext: version 3." + std::to_string(minor) +
                " refused, the guest is told 3.0");
            *major = 9;
        }
        // Debug switch "gles2": a context above ES 2 is refused, as on a device
        // whose driver has only ES 2, so the renderer falls back to its ES 2 path.
        if (GlesLimitedToEs2()) {
            for (std::size_t index = 0; index + 1 < attribs.size(); index += 2) {
                if (attribs[index] == 0x3038) {  // EGL_NONE
                    break;
                }
                if (attribs[index] == 0x3098 && attribs[index + 1] > 2) {  // CLIENT_VERSION
                    Log("eglCreateContext: version " + std::to_string(attribs[index + 1]) +
                        " refused (gles2 switch)");
                    call.Return(0);
                    return;
                }
            }
        }
        void* context = function != nullptr
                            ? function(LookupHostHandle(call.Arg(0)),
                                       LookupHostHandle(call.Arg(1)),
                                       LookupHostHandle(call.Arg(2)), attribs.data())
                            : nullptr;
        const std::uint32_t handle = RegisterHostHandle(context);
        Log("eglCreateContext(display=" + std::to_string(call.Arg(0)) + " config=" +
            std::to_string(call.Arg(1)) + " share=" + std::to_string(call.Arg(2)) +
            ") -> " + std::to_string(handle) + " attribs:" + attrib_text);
        call.Return(handle);
    });
    registry.Add("eglCreateWindowSurface", [](HleCall& call) {
        using Function = void* (*)(void*, void*, void*, const int*);
        const auto function = reinterpret_cast<Function>(EglSymbol("eglCreateWindowSurface"));
        const std::vector<std::int32_t> attribs = ReadInts(call, call.Arg(3));
        // The third argument is the guest's ANativeWindow handle, not the host
        // window pointer: the container registered that pointer when the
        // framework created the surface.
        void* surface = function != nullptr
                            ? function(LookupHostHandle(call.Arg(0)),
                                       LookupHostHandle(call.Arg(1)),
                                       LookupHostHandle(call.Arg(2)), attribs.data())
                            : nullptr;
        const std::uint32_t handle = RegisterHostHandle(surface);
        if (surface != nullptr) {
            g_window_surfaces.fetch_add(1, std::memory_order_relaxed);
            pacing::ForgetTarget(surface);  // its address may be an older one's
        }
        Log("eglCreateWindowSurface(display=" + std::to_string(call.Arg(0)) + " config=" +
            std::to_string(call.Arg(1)) + " window=" + std::to_string(call.Arg(2)) + ") -> " +
            std::to_string(handle));
        call.Return(handle);
    });
    registry.Add("eglCreatePbufferSurface", [](HleCall& call) {
        using Function = void* (*)(void*, void*, const int*);
        const auto function = reinterpret_cast<Function>(EglSymbol("eglCreatePbufferSurface"));
        const std::vector<std::int32_t> attribs = ReadInts(call, call.Arg(2));
        void* surface = function != nullptr
                            ? function(LookupHostHandle(call.Arg(0)),
                                       LookupHostHandle(call.Arg(1)), attribs.data())
                            : nullptr;
        pacing::NoteSwapInterval(surface, 0);  // no panel shows it
        call.Return(RegisterHostHandle(surface));
    });
    // Throwback32: the EGL 1.5 and extension calls whose native objects or
    // client buffers need the handle table; tools/gen_gles_thunks.py leaves
    // these out and serves the plain ones (registered after this layer).
    // EGLAttrib lists (1.5) are 4 bytes a word in the guest and widened here;
    // the EXT/KHR forms take EGLint lists.
    for (const bool wide : {true, false}) {
        const char* const name = wide ? "eglGetPlatformDisplay" : "eglGetPlatformDisplayEXT";
        void* const proc = EglProc(name);
        registry.Add(name, [name, wide, proc](HleCall& call) {
            using Function = void* (*)(unsigned int, void*, const void*);
            std::vector<std::intptr_t> wide_attribs;
            const std::vector<std::int32_t> attribs = wide ? std::vector<std::int32_t>{}
                                                            : ReadInts(call, call.Arg(2));
            if (wide && !WidenAttribs(call, call.Arg(2), &wide_attribs)) {
                call.Return(0);
                return;
            }
            const void* list = wide ? static_cast<const void*>(
                                          wide_attribs.empty() ? nullptr : wide_attribs.data())
                                    : static_cast<const void*>(
                                          attribs.empty() ? nullptr : attribs.data());
            // Android's only native display is EGL_DEFAULT_DISPLAY (0).
            void* const native = reinterpret_cast<void*>(static_cast<std::uintptr_t>(call.Arg(1)));
            void* display = proc != nullptr ? reinterpret_cast<Function>(proc)(call.Arg(0), native, list)
                                            : nullptr;
            const std::uint32_t handle = RegisterHostHandle(display);
            Log(std::string(name) + "(platform=" + std::to_string(call.Arg(0)) + ") -> handle " +
                std::to_string(handle));
            call.Return(handle);
        });
    }
    for (const bool wide : {true, false}) {
        const char* const name =
            wide ? "eglCreatePlatformWindowSurface" : "eglCreatePlatformWindowSurfaceEXT";
        void* const proc = EglProc(name);
        registry.Add(name, [name, wide, proc](HleCall& call) {
            using Function = void* (*)(void*, void*, void*, const void*);
            std::vector<std::intptr_t> wide_attribs;
            const std::vector<std::int32_t> attribs = wide ? std::vector<std::int32_t>{}
                                                            : ReadInts(call, call.Arg(3));
            if (wide && !WidenAttribs(call, call.Arg(3), &wide_attribs)) {
                call.Return(0);
                return;
            }
            const void* list = wide ? static_cast<const void*>(
                                          wide_attribs.empty() ? nullptr : wide_attribs.data())
                                    : static_cast<const void*>(
                                          attribs.empty() ? nullptr : attribs.data());
            // The window is the guest's ANativeWindow handle, as for
            // eglCreateWindowSurface.
            void* surface = proc != nullptr
                                ? reinterpret_cast<Function>(proc)(LookupHostHandle(call.Arg(0)),
                                                                   LookupHostHandle(call.Arg(1)),
                                                                   LookupHostHandle(call.Arg(2)), list)
                                : nullptr;
            const std::uint32_t handle = RegisterHostHandle(surface);
            if (surface != nullptr) {
                g_window_surfaces.fetch_add(1, std::memory_order_relaxed);
            }
            Log(std::string(name) + "(window=" + std::to_string(call.Arg(2)) + ") -> " +
                std::to_string(handle));
            call.Return(handle);
        });
    }
    // Android has no native pixmaps: the host refuses each of these with
    // EGL_BAD_NATIVE_PIXMAP (or EGL_BAD_PARAMETER), and the guest reads that
    // from eglGetError as on a device.
    for (const char* name :
         {"eglCreatePlatformPixmapSurface", "eglCreatePlatformPixmapSurfaceEXT"}) {
        void* const proc = EglProc(name);
        registry.Add(name, [proc](HleCall& call) {
            using Function = void* (*)(void*, void*, void*, const void*);
            static const std::int32_t kNone[] = {0x3038};
            void* surface = proc != nullptr
                                ? reinterpret_cast<Function>(proc)(LookupHostHandle(call.Arg(0)),
                                                                   LookupHostHandle(call.Arg(1)),
                                                                   nullptr, kNone)
                                : nullptr;
            call.Return(RegisterHostHandle(surface));
        });
    }
    // An EGLImage. The client buffer is a GL object name for the texture and
    // renderbuffer targets, a handle from eglCreateNativeClientBufferANDROID
    // for EGL_NATIVE_BUFFER_ANDROID, and must be null for a dma-buf import.
    for (const bool wide : {true, false}) {
        const char* const name = wide ? "eglCreateImage" : "eglCreateImageKHR";
        void* const proc = EglProc(name);
        registry.Add(name, [name, wide, proc](HleCall& call) {
            using Function = void* (*)(void*, void*, unsigned int, void*, const void*);
            std::vector<std::intptr_t> wide_attribs;
            const std::vector<std::int32_t> attribs = wide ? std::vector<std::int32_t>{}
                                                            : ReadInts(call, call.Arg(4));
            if (wide && !WidenAttribs(call, call.Arg(4), &wide_attribs)) {
                call.Return(0);
                return;
            }
            const void* list = wide ? static_cast<const void*>(
                                          wide_attribs.empty() ? nullptr : wide_attribs.data())
                                    : static_cast<const void*>(
                                          attribs.empty() ? nullptr : attribs.data());
            const unsigned int target = call.Arg(2);
            void* buffer = nullptr;
            if (target == 0x3140) {  // EGL_NATIVE_BUFFER_ANDROID
                buffer = LookupHostHandle(call.Arg(3));
            } else if (target != 0x3270) {  // EGL_LINUX_DMA_BUF_EXT takes null
                buffer = reinterpret_cast<void*>(static_cast<std::uintptr_t>(call.Arg(3)));
            }
            void* image = proc != nullptr
                              ? reinterpret_cast<Function>(proc)(LookupHostHandle(call.Arg(0)),
                                                                 LookupHostHandle(call.Arg(1)),
                                                                 target, buffer, list)
                              : nullptr;
            const std::uint32_t handle = RegisterHostHandle(image);
            Log(std::string(name) + "(target=" + std::to_string(target) + ") -> " +
                std::to_string(handle));
            call.Return(handle);
        });
    }
    registry.Add("eglCreateNativeClientBufferANDROID",
                 [proc = EglProc("eglCreateNativeClientBufferANDROID")](HleCall& call) {
        using Function = void* (*)(const int*);
        const std::vector<std::int32_t> attribs = ReadInts(call, call.Arg(0));
        void* buffer = proc != nullptr ? reinterpret_cast<Function>(proc)(
                                             attribs.empty() ? nullptr : attribs.data())
                                       : nullptr;
        call.Return(RegisterHostHandle(buffer));
    });
    // (const AHardwareBuffer*): the guest's buffer is a handle to the
    // platform's (guest_hardware_buffer.cpp), whose client buffer the driver
    // gives; eglCreateImageKHR(EGL_NATIVE_BUFFER_ANDROID) looks it up above.
    registry.Add("eglGetNativeClientBufferANDROID",
                 [proc = EglProc("eglGetNativeClientBufferANDROID")](HleCall& call) {
        using Function = void* (*)(const AHardwareBuffer*);
        const AHardwareBuffer* buffer = HostHardwareBuffer(call.Arg(0));
        void* client = proc != nullptr && buffer != nullptr
                           ? reinterpret_cast<Function>(proc)(buffer)
                           : nullptr;
        call.Return(RegisterHostHandle(client));
    });
    // The blob cache and debug callbacks are guest code the driver cannot
    // call. Taking the call and never calling back is what a driver without a
    // cache or debug output does.
    registry.Add("eglSetBlobCacheFuncsANDROID", [](HleCall&) {
        static std::atomic<bool> reported{false};
        if (!reported.exchange(true)) {
            Log("eglSetBlobCacheFuncsANDROID: guest callbacks kept out of the driver");
        }
    });
    registry.Add("eglDebugMessageControlKHR",
                 [proc = EglProc("eglDebugMessageControlKHR")](HleCall& call) {
        using Function = int (*)(void*, const std::intptr_t*);
        std::vector<std::intptr_t> attribs;
        if (!WidenAttribs(call, call.Arg(1), &attribs)) {
            call.Return(0x3004u);  // EGL_BAD_ATTRIBUTE
            return;
        }
        // With a null callback the driver keeps none, so messages go nowhere.
        call.Return(static_cast<std::uint32_t>(
            proc != nullptr ? reinterpret_cast<Function>(proc)(
                                  nullptr, attribs.empty() ? nullptr : attribs.data())
                            : 0x3000));  // EGL_SUCCESS
    });
    registry.Add("eglMakeCurrent", [](HleCall& call) {
        using Function = int (*)(void*, void*, void*, void*);
        const auto function = reinterpret_cast<Function>(EglSymbol("eglMakeCurrent"));
        const int result = function != nullptr
                               ? function(LookupHostHandle(call.Arg(0)),
                                          LookupHostHandle(call.Arg(1)),
                                          LookupHostHandle(call.Arg(2)),
                                          LookupHostHandle(call.Arg(3)))
                               : 0;
        Log("eglMakeCurrent(display=" + std::to_string(call.Arg(0)) + " draw=" +
            std::to_string(call.Arg(1)) + " read=" + std::to_string(call.Arg(2)) + " context=" +
            std::to_string(call.Arg(3)) + ") -> " + std::to_string(result));
        if (result != 0) {
            NoteMakeCurrent(call.Arg(3));
        }
        call.Return(static_cast<std::uint32_t>(result));
    });
    registry.Add("eglSwapBuffers", [](HleCall& call) {
        using Function = int (*)(void*, void*);
        const auto function = reinterpret_cast<Function>(EglSymbol("eglSwapBuffers"));
        void* const display = LookupHostHandle(call.Arg(0));
        void* const surface = LookupHostHandle(call.Arg(1));
        if (FrameProbeEnabled()) {
            ProbeFrame(display, surface);
        }
        pacing::BeforePresent(surface);
        const bool timed = PacingEnabled();
        const auto before = timed ? std::chrono::steady_clock::now()
                                   : std::chrono::steady_clock::time_point{};
        const int result = function != nullptr ? function(display, surface) : 0;
        if (timed) {
            NotePacing(static_cast<std::uint64_t>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(
                    std::chrono::steady_clock::now() - before)
                    .count()));
        }
        {
            // Frame spacing for tools/phone/launchbench.sh: swap return to swap
            // return on this thread (armbat/bench.h).
            static thread_local std::uint64_t last_ns = 0;
            const auto now_ns = static_cast<std::uint64_t>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(
                    std::chrono::steady_clock::now().time_since_epoch())
                    .count());
            if (last_ns != 0) {
                armbat::bench::NoteFrame(now_ns - last_ns);
            }
            last_ns = now_ns;
        }
        if (result == 0) {
            // A frame that never reaches the window: the surface is gone or was
            // never this thread's. Said a few times. The reason is left for the
            // guest's eglGetError: an engine rebuilds its surface or context on
            // EGL_BAD_SURFACE or EGL_CONTEXT_LOST after a pause, and asking for
            // it here answered EGL_SUCCESS there.
            static std::atomic<int> reported{0};
            if (reported.fetch_add(1, std::memory_order_relaxed) < 4) {
                ARMBAT_LOG_WARN("Armbat", "egl: eglSwapBuffers(surface=%u) failed", call.Arg(1));
            }
        }
        call.Return(static_cast<std::uint32_t>(result));
    });
    registry.Add("eglSwapInterval", [](HleCall& call) {
        using Function = int (*)(void*, int);
        const auto function = reinterpret_cast<Function>(EglSymbol("eglSwapInterval"));
        using GetCurrentSurface = void* (*)(int);
        static const auto current = reinterpret_cast<GetCurrentSurface>(EglSymbol("eglGetCurrentSurface"));
        if (current != nullptr) {
            constexpr int kDraw = 0x3059;  // EGL_DRAW
            pacing::NoteSwapInterval(current(kDraw), static_cast<int>(call.Arg(1)));
        }
        const int result = function != nullptr
                               ? function(LookupHostHandle(call.Arg(0)),
                                          static_cast<int>(call.Arg(1)))
                               : 0;
        call.Return(static_cast<std::uint32_t>(result));
    });
    registry.Add("eglDestroyContext", [](HleCall& call) {
        using Function = int (*)(void*, void*);
        const auto function = reinterpret_cast<Function>(EglSymbol("eglDestroyContext"));
        const int result = function != nullptr
                               ? function(LookupHostHandle(call.Arg(0)),
                                          LookupHostHandle(call.Arg(1)))
                               : 0;
        if (result != 0) {
            NoteDestroyContext(call.Arg(1));
        }
        call.Return(static_cast<std::uint32_t>(result));
    });
    registry.Add("eglDestroySurface", [](HleCall& call) {
        using Function = int (*)(void*, void*);
        const auto function = reinterpret_cast<Function>(EglSymbol("eglDestroySurface"));
        const int result = function != nullptr
                               ? function(LookupHostHandle(call.Arg(0)),
                                          LookupHostHandle(call.Arg(1)))
                               : 0;
        call.Return(static_cast<std::uint32_t>(result));
    });
    registry.Add("eglTerminate", [](HleCall& call) {
        using Function = int (*)(void*);
        const auto function = reinterpret_cast<Function>(EglSymbol("eglTerminate"));
        const int result =
            function != nullptr ? function(LookupHostHandle(call.Arg(0))) : 0;
        call.Return(static_cast<std::uint32_t>(result));
    });
    registry.Add("eglGetError", [](HleCall& call) {
        using Function = int (*)(void);
        static const auto function = reinterpret_cast<Function>(EglSymbol("eglGetError"));
        const int error = function != nullptr ? function() : 0;
        static std::atomic<int> reported{0};
        if (error != 0x3000 && reported.fetch_add(1, std::memory_order_relaxed) < 16) {
            Log("eglGetError -> " + std::to_string(error));
        }
        call.Return(static_cast<std::uint32_t>(error));
    });
    registry.Add("eglQuerySurface", [](HleCall& call) {
        using Function = int (*)(void*, void*, int, int*);
        const auto function = reinterpret_cast<Function>(EglSymbol("eglQuerySurface"));
        int value = 0;
        const int result = function != nullptr
                               ? function(LookupHostHandle(call.Arg(0)),
                                          LookupHostHandle(call.Arg(1)),
                                          static_cast<int>(call.Arg(2)), &value)
                               : 0;
        if (result != 0 && call.Arg(3) != 0) {
            call.CopyOut(call.Arg(3), &value, sizeof(value));
        }
        call.Return(static_cast<std::uint32_t>(result));
    });
    registry.Add("eglGetCurrentContext", [](HleCall& call) {
        using Function = void* (*)(void);
        const auto function = reinterpret_cast<Function>(EglSymbol("eglGetCurrentContext"));
        call.Return(RegisterHostHandle(function != nullptr ? function() : nullptr));
    });
    registry.Add("eglGetCurrentSurface", [](HleCall& call) {
        using Function = void* (*)(int);
        const auto function = reinterpret_cast<Function>(EglSymbol("eglGetCurrentSurface"));
        call.Return(RegisterHostHandle(
            function != nullptr ? function(static_cast<int>(call.Arg(0))) : nullptr));
    });
    registry.Add("eglGetCurrentDisplay", [](HleCall& call) {
        using Function = void* (*)(void);
        const auto function = reinterpret_cast<Function>(EglSymbol("eglGetCurrentDisplay"));
        call.Return(RegisterHostHandle(function != nullptr ? function() : nullptr));
    });
    // Throwback32: the rest of the EGL 1.4 core the top-50 apps import or look
    // up, forwarded to the platform's EGL. Values come back only on success,
    // as EGL leaves them untouched on failure.
    registry.Add("eglQueryContext", [](HleCall& call) {
        using Function = int (*)(void*, void*, int, int*);
        static const auto function = reinterpret_cast<Function>(EglSymbol("eglQueryContext"));
        int value = 0;
        const int result = function != nullptr
                               ? function(LookupHostHandle(call.Arg(0)),
                                          LookupHostHandle(call.Arg(1)),
                                          static_cast<int>(call.Arg(2)), &value)
                               : 0;
        if (result != 0 && call.Arg(3) != 0) {
            call.CopyOut(call.Arg(3), &value, sizeof(value));
        }
        call.Return(static_cast<std::uint32_t>(result));
    });
    for (const char* name : {"eglBindTexImage", "eglReleaseTexImage"}) {
        registry.Add(name, [name](HleCall& call) {
            using Function = int (*)(void*, void*, int);
            const auto function = reinterpret_cast<Function>(EglSymbol(name));
            const int result = function != nullptr
                                   ? function(LookupHostHandle(call.Arg(0)),
                                              LookupHostHandle(call.Arg(1)),
                                              static_cast<int>(call.Arg(2)))
                                   : 0;
            call.Return(static_cast<std::uint32_t>(result));
        });
    }
    // A guest pixmap means nothing to the platform, and Android has no native
    // pixmaps anyway: the platform gets none, refuses, and keeps the error
    // eglGetError then reports.
    registry.Add("eglCreatePixmapSurface", [](HleCall& call) {
        using Function = void* (*)(void*, void*, void*, const int*);
        static const auto function =
            reinterpret_cast<Function>(EglSymbol("eglCreatePixmapSurface"));
        const std::vector<std::int32_t> attribs = ReadInts(call, call.Arg(3));
        void* surface = function != nullptr
                            ? function(LookupHostHandle(call.Arg(0)),
                                       LookupHostHandle(call.Arg(1)), nullptr, attribs.data())
                            : nullptr;
        call.Return(RegisterHostHandle(surface));
    });
    registry.Add("eglCopyBuffers", [](HleCall& call) {
        using Function = int (*)(void*, void*, void*);
        static const auto function = reinterpret_cast<Function>(EglSymbol("eglCopyBuffers"));
        const int result =
            function != nullptr
                ? function(LookupHostHandle(call.Arg(0)), LookupHostHandle(call.Arg(1)), nullptr)
                : 0;
        call.Return(static_cast<std::uint32_t>(result));
    });
    // The client buffer is an OpenVG image, which Android does not have; the
    // value goes through and the platform answers.
    registry.Add("eglCreatePbufferFromClientBuffer", [](HleCall& call) {
        using Function = void* (*)(void*, unsigned int, void*, void*, const int*);
        static const auto function =
            reinterpret_cast<Function>(EglSymbol("eglCreatePbufferFromClientBuffer"));
        const std::vector<std::int32_t> attribs = ReadInts(call, call.Arg(4));
        void* surface =
            function != nullptr
                ? function(LookupHostHandle(call.Arg(0)), call.Arg(1),
                           reinterpret_cast<void*>(static_cast<std::uintptr_t>(call.Arg(2))),
                           LookupHostHandle(call.Arg(3)), attribs.data())
                : nullptr;
        call.Return(RegisterHostHandle(surface));
    });
    registry.Add("eglDestroyImageKHR", [](HleCall& call) {
        using Function = unsigned int (*)(void*, void*);
        static const auto function = reinterpret_cast<Function>(EglSymbol("eglDestroyImageKHR"));
        const unsigned int result =
            function != nullptr
                ? function(LookupHostHandle(call.Arg(0)), LookupHostHandle(call.Arg(1)))
                : 0;
        call.Return(result);
    });
    for (const char* name :
         {"glEGLImageTargetTexture2DOES", "glEGLImageTargetRenderbufferStorageOES"}) {
        registry.Add(name, [name](HleCall& call) {
            using Function = void (*)(unsigned int, void*);
            const auto function = reinterpret_cast<Function>(EglProc(name));
            if (function != nullptr) {
                function(call.Arg(0), LookupHostHandle(call.Arg(1)));
            }
        });
    }
    // EGL_NV_system_time: its two calls are served from the platform's driver.
    // eglGetProcAddress below hands them out only when the platform has them
    // (the extension-command check there): a null is what tells an engine to
    // use its own clock.
    for (const char* name : {"eglGetSystemTimeNV", "eglGetSystemTimeFrequencyNV"}) {
        registry.Add(name, [name](HleCall& call) {
            using Function = std::uint64_t (*)();
            const auto function = reinterpret_cast<Function>(EglProc(name));
            const std::uint64_t value = function != nullptr ? function() : 0;
            call.ReturnPair(static_cast<std::uint32_t>(value & 0xffffffffu),
                            static_cast<std::uint32_t>(value >> 32));
        });
    }
    // eglReleaseThread, eglWaitClient/GL/Native, eglBindAPI and eglQueryAPI are
    // the driver's (generated): a released context can be made current on
    // another thread, and EGL_OPENGL_API is refused as on a device.
    registry.Add("eglQueryString", [&registry](HleCall& call) {
        using Function = const char* (*)(void*, int);
        const auto function = reinterpret_cast<Function>(EglSymbol("eglQueryString"));
        if (function == nullptr) {
            call.Return(0);
            return;
        }
        const int attribute = static_cast<int>(call.Arg(1));
        const char* text = function(LookupHostHandle(call.Arg(0)), attribute);
        if (text == nullptr) {
            call.Return(0);
            return;
        }
        // The driver's list names extensions whose entry points the container
        // does not serve. eglGetProcAddress answers null for those, and Unity
        // calls eglGetFrameTimestampSupportedANDROID straight through that null
        // once the list says EGL_ANDROID_get_frame_timestamps. Only what the
        // guest can reach is advertised.
        std::string filtered;
        if (attribute == 0x3055) {  // EGL_EXTENSIONS
            filtered = FilterEglExtensions(registry, text);
            text = filtered.c_str();
        }
        // The string lives in the host library, so it has to be copied where the
        // guest can reach it. One cell per display and attribute (the client
        // extensions of EGL_NO_DISPLAY differ from a display's), under a lock,
        // and a cell once handed out is never freed: callers hold on to
        // EGL_EXTENSIONS and the like.
        struct CachedString {
            std::uint32_t cell = 0;
            std::string text;
        };
        static std::mutex cache_mutex;
        static std::unordered_map<std::uint64_t, CachedString> cache;
        const std::lock_guard cache_lock(cache_mutex);
        CachedString& entry =
            cache[(static_cast<std::uint64_t>(call.Arg(0)) << 32) | static_cast<std::uint32_t>(attribute)];
        const std::size_t length = std::strlen(text);
        if (entry.cell == 0 || entry.text != std::string(text, length)) {
            entry.text.assign(text, length);
            entry.cell = registry.AllocateData(static_cast<std::uint32_t>(length + 1));
            if (entry.cell == 0) {
                call.Return(0);
                return;
            }
            call.CopyOut(entry.cell, entry.text.c_str(), entry.text.size() + 1);
        }
        Log("eglQueryString(display=" + std::to_string(call.Arg(0)) + " attr=" +
            std::to_string(attribute) + "): " + entry.text.substr(0, 120));
        call.Return(entry.cell);
    });
    registry.Add("eglGetProcAddress", [&registry](HleCall& call) {
        std::string name;
        if (!call.ReadCString(call.Arg(0), name, 256)) {
            call.Return(0);
            return;
        }
        std::uint32_t address = registry.Resolve(name);
        // Throwback32: an extension command the host driver does not have
        // answers null, as a device's EGL does; engines probe features by their
        // proc address, and the generated forwarder would only drop the call.
        const bool extension = IsExtensionCommand(name);
        if (address != 0 && extension && EglProc(name.c_str()) == nullptr) {
            address = 0;
        }
        // A null here is a function the guest then cannot call, and the only
        // other trace of it is the silence that follows. A core gl* name gets
        // the stub that raises GL_INVALID_OPERATION instead, so an engine that
        // calls without checking gets an error it can see, not a jump to 0.
        const bool unresolved = address == 0;
        if (unresolved && !extension && name.compare(0, 2, "gl") == 0) {
            address = registry.Resolve(kUnresolvedGlName);
        }
        static std::mutex seen_mutex;
        static std::set<std::string> seen;
        bool first = false;
        {
            const std::lock_guard lock(seen_mutex);
            first = seen.size() < 200 && seen.insert(name).second;
        }
        if (first) {
            if (unresolved) {
                ARMBAT_LOG_WARN("Armbat", "egl: eglGetProcAddress(%s) unresolved%s", name.c_str(),
                                address != 0 ? ", handed the GL error stub" : "");
            } else {
                Log("eglGetProcAddress(" + name + ") -> " + std::to_string(address));
            }
        }
        call.Return(address);
    });
    // The rest of EGL 1.5 and the EGL extensions, generated from egl.xml; each
    // registers only where no handler above has the name.
    RegisterGeneratedEglFunctions(registry);

    // ---- bitmap -----------------------------------------------------------
    //
    // libjnigraphics: the Java bitmap a game decodes with BitmapFactory is
    // copied into a guest buffer, and until this existed every texture went
    // through a call that returned zero and left the caller's struct untouched.
    // Corona then read a garbage pixel format, dropped the image, and finally
    // dereferenced the null lockPixels cell and took the process down.
    registry.Add("AndroidBitmap_getInfo", [](HleCall& call) {
        JniBridge* bridge = CurrentJniBridge();
        JNIEnv* env = bridge != nullptr ? bridge->HostEnvironment() : nullptr;
        jobject bitmap = bridge != nullptr ? bridge->ResolveGuestObject(call.Arg(1)) : nullptr;
        if (env == nullptr || bitmap == nullptr || call.Arg(2) == 0) {
            call.Return(kBitmapBadParameter);
            return;
        }
        BitmapInfo info;
        if (!ReadBitmapInfo(env, bitmap, &info)) {
            call.Return(kBitmapJniException);
            return;
        }
        // AndroidBitmapInfo: width, height, stride, format, flags. The flags
        // word has been part of the struct for as long as any caller of this
        // API has been built, and a guest that only knows four fields reads the
        // same three after the header either way.
        const std::uint32_t fields[5] = {info.width, info.height, info.stride,
                                         info.format, 0};
        if (!call.CopyOut(call.Arg(2), fields, sizeof(fields))) {
            call.Return(kBitmapBadParameter);
            return;
        }
        call.Return(0);
    });
    registry.Add("AndroidBitmap_lockPixels", [&registry](HleCall& call) {
        JniBridge* bridge = CurrentJniBridge();
        JNIEnv* env = bridge != nullptr ? bridge->HostEnvironment() : nullptr;
        jobject bitmap = bridge != nullptr ? bridge->ResolveGuestObject(call.Arg(1)) : nullptr;
        if (env == nullptr || bitmap == nullptr || g_heap == nullptr ||
            call.Mapped(call.Arg(2), sizeof(std::uint32_t)) == nullptr) {
            call.Return(kBitmapBadParameter);
            return;
        }
        BitmapInfo info;
        if (!ReadBitmapInfo(env, bitmap, &info)) {
            call.Return(kBitmapJniException);
            return;
        }
        const std::uint64_t bytes = static_cast<std::uint64_t>(info.stride) * info.height;
        if (bytes == 0 || bytes > 0x7FFFFFFFu) {
            call.Return(kBitmapAllocationFailed);
            return;
        }
        const std::uint32_t address = g_heap->Allocate(static_cast<std::uint32_t>(bytes));
        if (address == 0) {
            call.Return(kBitmapAllocationFailed);
            return;
        }

        jclass bitmap_class = env->GetObjectClass(bitmap);
        const jmethodID copy_in =
            bitmap_class != nullptr
                ? env->GetMethodID(bitmap_class, "copyPixelsToBuffer", "(Ljava/nio/Buffer;)V")
                : nullptr;
        if (copy_in == nullptr) {
            env->ExceptionClear();
            if (bitmap_class != nullptr) {
                env->DeleteLocalRef(bitmap_class);
            }
            g_heap->Release(address);
            call.Return(kBitmapJniException);
            return;
        }
        // A direct buffer is a view of the arena, not a copy: the platform writes
        // the bitmap's rows straight into the memory the guest will read.
        jobject buffer = env->NewDirectByteBuffer(registry.Arena().Ptr(address),
                                                  static_cast<jlong>(bytes));
        if (buffer != nullptr) {
            env->CallVoidMethod(bitmap, copy_in, buffer);
            env->DeleteLocalRef(buffer);
        }
        env->DeleteLocalRef(bitmap_class);
        if (buffer == nullptr || env->ExceptionCheck() != JNI_FALSE) {
            env->ExceptionClear();
            g_heap->Release(address);
            call.Return(kBitmapJniException);
            return;
        }

        // The lock outlives the call, so the object behind it has to as well: the
        // bridge's handle is released with the call that carried it.
        jobject kept = env->NewGlobalRef(bitmap);
        if (kept == nullptr) {
            g_heap->Release(address);
            call.Return(kBitmapAllocationFailed);
            return;
        }
        {
            const std::lock_guard lock(g_bitmap_mutex);
            g_bitmap_locks.push_back(
                {address, static_cast<std::uint32_t>(bytes), kept});
        }
        call.CopyOut(call.Arg(2), &address, sizeof(address));
        call.Return(0);
    });
    registry.Add("AndroidBitmap_unlockPixels", [&registry](HleCall& call) {
        JniBridge* bridge = CurrentJniBridge();
        JNIEnv* env = bridge != nullptr ? bridge->HostEnvironment() : nullptr;
        jobject bitmap = bridge != nullptr ? bridge->ResolveGuestObject(call.Arg(1)) : nullptr;
        if (env == nullptr || bitmap == nullptr) {
            call.Return(kBitmapBadParameter);
            return;
        }
        BitmapLock entry;
        {
            const std::lock_guard lock(g_bitmap_mutex);
            const std::size_t index = FindBitmapLock(env, bitmap);
            if (index >= g_bitmap_locks.size()) {
                call.Return(0);
                return;
            }
            entry = g_bitmap_locks[index];
            g_bitmap_locks.erase(g_bitmap_locks.begin() + static_cast<std::ptrdiff_t>(index));
        }

        // A mutable bitmap may have been edited through the buffer; an immutable
        // one rejects the copy back, so it is only asked for when it can accept
        // one. Corona's texture path only reads, and its bitmaps are immutable.
        jclass bitmap_class = env->GetObjectClass(bitmap);
        const jmethodID is_mutable =
            bitmap_class != nullptr ? env->GetMethodID(bitmap_class, "isMutable", "()Z") : nullptr;
        if (is_mutable != nullptr && env->CallBooleanMethod(bitmap, is_mutable) != JNI_FALSE) {
            const jmethodID copy_back = env->GetMethodID(bitmap_class, "copyPixelsFromBuffer",
                                                         "(Ljava/nio/Buffer;)V");
            if (copy_back != nullptr) {
                jobject buffer = env->NewDirectByteBuffer(registry.Arena().Ptr(entry.address),
                                                          static_cast<jlong>(entry.bytes));
                if (buffer != nullptr) {
                    env->CallVoidMethod(bitmap, copy_back, buffer);
                    env->DeleteLocalRef(buffer);
                }
            }
        }
        if (bitmap_class != nullptr) {
            env->DeleteLocalRef(bitmap_class);
        }
        // Any exception here belongs to the container's own copy, not to the
        // guest's call: the lock is released either way.
        if (env->ExceptionCheck() != JNI_FALSE) {
            env->ExceptionClear();
        }
        if (entry.bitmap != nullptr) {
            env->DeleteGlobalRef(entry.bitmap);
        }
        if (g_heap != nullptr) {
            g_heap->Release(entry.address);
        }
        call.Return(0);
    });

    // Calls past API 24 (tools/gen_platform_shims.py NEWER_FUNCTIONS). The
    // guest reads the phone's API level, so it makes them; a null import would
    // jump to address 0. Each answers what the platform answers, or, for a
    // feature the container does not offer, the failure its callers handle.
    const auto fail_errno = [](HleCall& call, std::uint32_t error) {
        call.CopyOut(call.ErrnoCell(), &error, sizeof(error));
        call.Return(static_cast<std::uint32_t>(-1));
    };

    // ASharedMemory (API 26): the same ashmem region a guest /dev/ashmem open
    // gets. The name only shows in a real device's /proc.
    registry.Add("ASharedMemory_create", [fail_errno](HleCall& call) {
        const int fd = g_kernel != nullptr ? g_kernel->CreateAshmemRegion(call.Arg(1)) : -ENOSYS;
        if (fd < 0) {
            fail_errno(call, static_cast<std::uint32_t>(-fd));
            return;
        }
        call.Return(static_cast<std::uint32_t>(fd));
    });
    registry.Add("ASharedMemory_getSize", [](HleCall& call) {
        std::uint32_t size = 0;
        const bool region = g_kernel != nullptr &&
                            g_kernel->AshmemRegionSize(static_cast<int>(call.Arg(0)), &size);
        call.Return(region ? size : 0);
    });
    // The protection mask is accepted and not enforced, as the guest's own
    // ASHMEM_SET_PROT_MASK is: it narrows what another process may map, and
    // the container has no other process.
    registry.Add("ASharedMemory_setProt", [fail_errno](HleCall& call) {
        std::uint32_t size = 0;
        if (g_kernel == nullptr ||
            !g_kernel->AshmemRegionSize(static_cast<int>(call.Arg(0)), &size)) {
            fail_errno(call, ENOTTY);
            return;
        }
        if ((call.Arg(1) & ~static_cast<std::uint32_t>(PROT_READ | PROT_WRITE | PROT_EXEC)) != 0) {
            fail_errno(call, EINVAL);
            return;
        }
        call.Return(0);
    });

    // AHardwareBuffer (API 26, lockPlanes/lockAndGetInfo/isSupported API 29):
    // the platform's buffers behind guest handles.
    RegisterHardwareBufferFunctions(registry);

    // System font iterator (API 29): no iterator, which callers handle by
    // listing the font directory themselves (Firefox scans /system/fonts).
    // With no iterator there is never a font to ask about.
    registry.Add("ASystemFontIterator_open", [](HleCall& call) { call.Return(0); });
    registry.Add("ASystemFontIterator_next", [](HleCall& call) { call.Return(0); });
    registry.Add("ASystemFontIterator_close", [](HleCall&) {});
    registry.Add("AFont_close", [](HleCall&) {});
    registry.Add("AFont_getFontFilePath", [](HleCall& call) { call.Return(0); });

    // android_res_nquery (API 29): a negative errno is the documented failure;
    // callers fall back to getaddrinfo, which the container answers.
    registry.Add("android_res_nquery", [](HleCall& call) {
        call.Return(static_cast<std::uint32_t>(-ENOSYS));
    });

    // Performance hints (API 33): no manager, the documented answer where the
    // device has none, and so no session.
    registry.Add("APerformanceHint_getManager", [](HleCall& call) { call.Return(0); });
    registry.Add("APerformanceHint_createSession", [](HleCall& call) { call.Return(0); });
    registry.Add("APerformanceHint_closeSession", [](HleCall&) {});
    registry.Add("APerformanceHint_updateTargetWorkDuration",
                 [](HleCall& call) { call.Return(EINVAL); });
    registry.Add("APerformanceHint_reportActualWorkDuration",
                 [](HleCall& call) { call.Return(EINVAL); });

    // Throwback32: multinetwork (API 23). A guest descriptor is the host's own,
    // so binding a socket to a network is the platform's call on it. A lookup
    // on a network runs in libarmbat_net.so (SetGuestNetworkLookup), whose
    // freeaddrinfo frees the list it builds. The network handle is 64-bit: r0:r1.
    registry.Add("android_setsocknetwork", [fail_errno](HleCall& call) {
        using Function = int (*)(std::uint64_t, int);
        static const auto function = [] {
            void* library = dlopen("libandroid.so", RTLD_NOW | RTLD_LOCAL);
            return library != nullptr
                       ? reinterpret_cast<Function>(dlsym(library, "android_setsocknetwork"))
                       : nullptr;
        }();
        if (function == nullptr) {
            fail_errno(call, ENOSYS);
            return;
        }
        const std::uint64_t network =
            (static_cast<std::uint64_t>(call.Arg(1)) << 32) | call.Arg(0);
        if (function(network, static_cast<int>(call.Arg(2))) != 0) {
            fail_errno(call, static_cast<std::uint32_t>(errno));
            return;
        }
        call.Return(0);
    });
    registry.Add("android_getaddrinfofornetwork", [](HleCall& call) {
        const std::uint32_t lookup = g_network_lookup.load(std::memory_order_acquire);
        if (lookup == 0) {
            constexpr std::uint32_t kEaiSystem = 11;  // EAI_SYSTEM, with errno
            const std::uint32_t error = ENOSYS;
            call.CopyOut(call.ErrnoCell(), &error, sizeof(error));
            call.Return(kEaiSystem);
            return;
        }
        // network (r0:r1), node, service, then hints and result on the stack.
        call.Return(call.Machine().CallNested(lookup, {call.Arg(0), call.Arg(1), call.Arg(2),
                                                       call.Arg(3), call.Arg(4), call.Arg(5)}));
    });

    // AMediaDrm calls of API 29. AMediaDrm_createByUUID answers null (no
    // scheme, guest_mediandk.cpp), so no drm object exists to act on.
    constexpr std::uint32_t kMediaErrorInvalidObject = static_cast<std::uint32_t>(-10003);
    for (const char* name : {"AMediaDrm_setOnExpirationUpdateListener",
                             "AMediaDrm_setOnKeysChangeListener",
                             "AMediaDrm_getKeyRequestWithDefaultUrlAndType"}) {
        registry.Add(name, [](HleCall& call) { call.Return(kMediaErrorInvalidObject); });
    }

    RegisterNewerApiFunctions(registry);
    RegisterGlesFunctions(registry);
    RegisterVulkanFunctions(registry);
}

}  // namespace armbat
