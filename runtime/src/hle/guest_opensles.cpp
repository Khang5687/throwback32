// Modified for Throwback32: the host player opens in the guest player's own play state (was always playing), so buffers an engine queues before it plays are not consumed, and no queue callback runs, until it does; the host queue holds as many buffers as the guest's buffer-queue locator asks for (at least 2, at most 32), so a stopped player can be primed in full.
// Also: a player whose source is a file (SL_DATALOCATOR_URI, SL_DATALOCATOR_ANDROIDFD) is the platform's own player of that file, with its play, seek, volume and prefetch interfaces; it was silent.
// Also: an object answers one pointer per interface for its whole life; each GetInterface made a new block, kept until Destroy.
// Also: Realize with "async" true ends on a worker, which then tells the object's callback; the callback was never kept. AbortAsyncOperation is served, a second Realize is refused, and GetInterface before the end of Realize answers PRECONDITIONS_VIOLATED, as on the platform.
// Also: slQueryNumSupportedEngineInterfaces and slQuerySupportedEngineInterfaces answer the engine's own QueryNumSupportedInterfaces list (empty); SL_IID_ANDROIDEFFECTCAPABILITIES has its own table (no effects, every index out of range) instead of no-op stubs that leave the count unwritten.
#include <SLES/OpenSLES.h>
#include <SLES/OpenSLES_Android.h>
#include <android/log.h>
#include <fcntl.h>
#include <strings.h>
#include <unistd.h>

#include "armbat/log.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "armbat/guest_arena.h"
#include "armbat/hle.h"

// OpenSL ES on Android is a tree of C++-style objects. The guest holds a
// pointer to an object block whose first word points at a table of function
// pointers, and it calls the methods through that table. The table and every
// entry in it must live in guest memory, so the host's own OpenSL ES cannot be
// forwarded the way EGL is: its vtables are host pointers the guest cannot
// execute.
//
// This file builds the objects itself. A vtable is a block of ordinary HLE
// stubs, and the object state (realized, play state, volume, queue callback)
// stays on the host, keyed by the guest address of the block. An interface is a
// second guest block: [vtable][owner], so a method always learns which object
// it was called on without the guest seeing any host pointer.
//
// The player's PCM goes to the platform's own OpenSL ES engine, the same way
// EGL is forwarded to the platform's GLES driver: the guest's objects stay in
// the container, and only the samples cross over. The host engine then consumes
// them at the device rate and calls back, which is what the guest's buffer
// queue callback expects to see, and the platform handles mixing, resampling,
// volume keys and audio focus on its own.
//
// A player of a file has no samples to forward: the platform decodes the file.
// Its player is made with the guest's, and the guest's calls go to it.

namespace armbat {
namespace {

constexpr std::uint32_t kSlSuccess = 0;
constexpr std::uint32_t kSlPreconditionsViolated = 1;
constexpr std::uint32_t kSlParameterInvalid = 2;
constexpr std::uint32_t kSlMemoryFailure = 3;
constexpr std::uint32_t kSlBufferInsufficient = 7;
constexpr std::uint32_t kSlContentUnsupported = 9;
constexpr std::uint32_t kSlFeatureUnsupported = 12;
constexpr std::uint32_t kSlOperationAborted = 15;

constexpr std::uint32_t kObjectStateUnrealized = 1;
constexpr std::uint32_t kObjectStateRealized = 2;
constexpr std::uint32_t kObjectEventAsyncTermination = 2;
constexpr std::uint32_t kPlayStopped = 1;
constexpr std::uint32_t kPlayPaused = 2;
constexpr std::uint32_t kPlayPlaying = 3;
// SL_RECORDSTATE_* have the same values as the play states.
constexpr std::uint32_t kSlTimeUnknown = 0xFFFFFFFFu;

// Every shim object (SL_IID_*) is a word pointing at a descriptor. The
// generator stamps the descriptor with this magic and the interface's own name,
// which is how the container tells SL_IID_PLAY from SL_IID_VOLUME without a
// private table of addresses that changes with the load address of the shim.
constexpr std::uint32_t kDescriptorMagic = 0x41524254u;  // "ARBT"
constexpr std::uint32_t kDescriptorNameOffset = 4;

// Vtables are made longer than the largest real interface: a slot past the end
// of the struct is never called, and a slot past the end of the *block* would
// be a jump into whatever follows. Forty covers every interface in OpenSL ES
// 1.0.1 plus the Android extensions.
constexpr std::uint32_t kSlotsPerVtable = 40;
constexpr std::uint32_t kBlockBytes = 8;

enum class Kind : std::uint32_t { Engine, OutputMix, Player, Recorder };
enum class Phase { Unrealized, Realizing, Realized };  // Realizing: an ObjectEvent waits to end it

// The PCM format the player was configured with. It is kept on the object
// because the output device can only be opened once the engine starts pushing
// samples, not when the player is created.
struct PcmFormat {
    std::uint32_t format_type = 0;  // SL_DATAFORMAT_*
    std::uint32_t locator = 0;
    // numBuffers of a buffer-queue locator: how many buffers the guest may
    // have queued at once. 0 when the locator is not a buffer queue.
    std::uint32_t queue_buffers = 0;
    std::uint32_t channels = 0;
    std::uint32_t rate = 0;
    std::uint32_t bits = 0;
};

// A recorder has no host object: opening one would open the microphone. Its
// worker thread only counts off the time each queued buffer lasts.
struct Recorder {
    PcmFormat format;  // set once, before the worker starts
    std::mutex mutex;  // guards what follows; taken after g_mutex, never before
    std::condition_variable wake;
    std::deque<std::chrono::nanoseconds> buffers;  // how long each queued buffer lasts
    std::thread thread;
    bool recording = false;
    bool stop = false;
    std::chrono::steady_clock::time_point started{};  // when the front buffer began; unset while none records
    std::uint32_t index = 0;
    std::chrono::nanoseconds recorded{0};
    std::uint32_t callback = 0;
    std::uint32_t context = 0;
    std::uint32_t itf = 0;
};

// The platform stream a player's samples go to, opened on the first buffer.
//
// The samples are forwarded to the host's own OpenSL ES engine, the same way
// EGL is forwarded: our engine stays in the guest, the PCM goes out through a
// real buffer queue. That is what paces the guest's mixer -- the host queue
// takes a buffer once per device period -- and the platform then does the
// mixing, resampling, volume keys and audio focus that a game expects.
struct AudioDevice {
    SLObjectItf engine_object = nullptr;
    SLEngineItf engine = nullptr;
    SLObjectItf mix_object = nullptr;
    SLObjectItf player_object = nullptr;
    SLPlayItf play = nullptr;
    SLVolumeItf volume = nullptr;  // null when the platform's player has none
    SLAndroidSimpleBufferQueueItf queue = nullptr;

    // Set for a player of a file: `file` is the container's own descriptor of
    // it, and the mix is shared (FileOutput), not the device's.
    int file = -1;
    SLSeekItf seek = nullptr;
    SLPrefetchStatusItf prefetch = nullptr;

    // The host queue holds the guest's own number of buffers; the copies have
    // to stay alive until it has played them, and the free slot count is what
    // the guest's Enqueue waits for. An engine primes all of them while its
    // player is stopped, before anything drains, so a shorter host queue
    // would stall and drop the rest.
    static constexpr std::uint32_t kMinQueueDepth = 2;
    static constexpr std::uint32_t kMaxQueueDepth = 32;
    std::uint32_t depth = kMinQueueDepth;
    std::mutex mutex;
    std::condition_variable room;
    std::deque<std::vector<std::uint8_t>> buffers;
    // Buffers taken since the queue was made or cleared, played or not.
    std::uint32_t taken = 0;

    // Which guest callback to wake when the host consumes a buffer. The guest
    // registers it on its queue interface; the host callback runs on the
    // platform's thread and cannot look into the guest.
    std::uint32_t itf = 0;
    std::uint32_t callback = 0;
    std::uint32_t context = 0;

    // The same for the events of a file's player.
    struct Listener {
        std::uint32_t itf = 0;
        std::uint32_t callback = 0;
        std::uint32_t context = 0;
    };
    Listener on_play;
    Listener on_prefetch;
};

struct ObjectState {
    Kind kind = Kind::Engine;
    Phase phase = Phase::Unrealized;
    std::uint32_t object_callback = 0;
    std::uint32_t object_context = 0;
    std::uint32_t play_state = kPlayStopped;
    std::int32_t volume = 0;
    std::uint32_t muted = 0;
    std::uint32_t queue_callback = 0;
    std::uint32_t queue_context = 0;
    std::uint32_t buffers_queued = 0;
    PcmFormat format;
    std::shared_ptr<AudioDevice> device;
    std::shared_ptr<Recorder> recorder;
    bool device_failed = false;
    // The guest's interfaces of this object, by InterfaceKey: one each for the
    // object's life, as on the platform.
    std::unordered_map<std::string, std::uint32_t> interfaces;
};

HleRegistry* g_registry = nullptr;

// Guest threads reach these objects concurrently: the mixer thread drives the
// player while the application thread realizes and queries it.
std::mutex g_mutex;
// Never destroyed: a recorder left alive at exit still has its worker thread,
// and destroying a running std::thread terminates the process.
std::unordered_map<std::uint32_t, ObjectState>& g_objects =
    *new std::unordered_map<std::uint32_t, ObjectState>;
std::unordered_map<std::uint32_t, std::uint32_t> g_block_owner;
std::unordered_map<std::string, std::uint32_t> g_vtables;

void LogOnce(const char* category, const std::string& line) {
    if (LogAllowed(category, 1)) {
        ARMBAT_LOG_INFO("Armbat", "%s", line.c_str());
    }
}

// Defined with the output device, far below the object table that has to drop
// the last reference to one.
void CloseDevice(AudioDevice& device);
void StopRecorder(Recorder& recorder);

// ---- callback thread -----------------------------------------------------
//
// OpenSL ES delivers a buffer-queue callback on its own thread, and an engine
// relies on that: it fills the queue once at startup and refills it from the
// callback. Delivering the callback from inside Enqueue would recurse (the
// callback enqueues again), and delivering it on the thread that filled the
// queue would block the application -- that thread is the engine's main one.
// One container thread therefore runs the callbacks, in the order the buffers
// were consumed, exactly like the platform engine does.
struct CallbackRequest {
    std::uint32_t callback = 0;
    std::uint32_t itf = 0;
    std::uint32_t context = 0;
    std::uint32_t event = 0;              // what a play or prefetch callback is told; a queue's takes no third argument
    const void* identity = nullptr;       // whose buffer it was; never followed
};

// Never destroyed: the thread runs on during exit().
GuestCallRunner& g_guest_call = *new GuestCallRunner;
std::mutex& g_callback_mutex = *new std::mutex;
std::condition_variable& g_callback_ready = *new std::condition_variable;
std::deque<CallbackRequest>& g_callback_queue = *new std::deque<CallbackRequest>;
std::thread& g_callback_thread = *new std::thread;
bool g_callback_stopping = false;
const void* g_callback_running = nullptr;  // the identity of the callback that runs now
std::condition_variable& g_callback_done = *new std::condition_variable;

void CallbackLoop() {
    for (;;) {
        CallbackRequest request;
        GuestCallRunner runner;
        {
            std::unique_lock lock(g_callback_mutex);
            g_callback_ready.wait(
                lock, [] { return g_callback_stopping || !g_callback_queue.empty(); });
            if (g_callback_stopping) {
                return;
            }
            request = g_callback_queue.front();
            g_callback_queue.pop_front();
            runner = g_guest_call;
            g_callback_running = request.identity;
        }
        if (runner) {
            runner(request.callback, {request.itf, request.context, request.event});
        }
        {
            const std::lock_guard lock(g_callback_mutex);
            g_callback_running = nullptr;
        }
        g_callback_done.notify_all();
    }
}

// Takes back the callbacks that have not started, without waiting for one that
// runs: a game may clear while it holds a lock that its callback takes.
void ForgetCallbacks(const void* identity) {
    const std::lock_guard lock(g_callback_mutex);
    std::erase_if(g_callback_queue, [identity](const CallbackRequest& request) { return request.identity == identity; });
}

// A destroyed player calls nobody: what still waits is dropped, and the one
// that runs is waited for, as the platform's Destroy does. Its context is the
// engine's to free right after. A callback that destroys its own player does
// not wait for itself.
void DropCallbacks(const void* identity) {
    ForgetCallbacks(identity);
    std::unique_lock lock(g_callback_mutex);
    if (g_callback_thread.get_id() != std::this_thread::get_id()) {
        g_callback_done.wait(lock, [identity] { return g_callback_running != identity; });
    }
}

// One callback per consumed buffer, like the device: an engine that mixes ahead
// relies on each of its enqueues coming back as a wake-up. The cap only keeps a
// stalled engine from growing the queue without bound.
void PostCallback(const CallbackRequest& request) {
    const std::lock_guard lock(g_callback_mutex);
    if (g_callback_stopping || g_callback_queue.size() >= 64) {
        return;
    }
    if (!g_callback_thread.joinable()) {
        g_callback_thread = std::thread(CallbackLoop);
    }
    g_callback_queue.push_back(request);
    g_callback_ready.notify_one();
}

void WriteU32(HleCall& call, std::uint32_t address, std::uint32_t value) {
    if (address != 0) {
        call.CopyOut(address, &value, sizeof(value));
    }
}

void WriteU16(HleCall& call, std::uint32_t address, std::uint16_t value) {
    if (address != 0) {
        call.CopyOut(address, &value, sizeof(value));
    }
}

// The interface name behind an SLInterfaceID, or false when the guest handed
// over something that is not a shim descriptor.
bool ReadInterfaceId(HleCall& call, std::uint32_t iid, std::string& name) {
    if (iid == 0) {
        return false;
    }
    std::uint32_t magic = 0;
    std::uint32_t name_address = 0;
    if (!call.CopyIn(iid, &magic, sizeof(magic)) || magic != kDescriptorMagic) {
        return false;
    }
    if (!call.CopyIn(iid + kDescriptorNameOffset, &name_address, sizeof(name_address))) {
        return false;
    }
    return name_address != 0 && call.ReadCString(name_address, name, 48);
}

// The vtable layout a requested interface needs. An empty answer means the
// container does not know the method order and must not guess one: a wrong
// table turns the first call into a jump to an unrelated method.
std::string InterfaceKey(const std::string& name) {
    if (name == "SL_IID_OBJECT") return "object";
    if (name == "SL_IID_ENGINE") return "engine";
    if (name == "SL_IID_PLAY") return "play";
    if (name == "SL_IID_BUFFERQUEUE") return "bufferqueue";
    if (name == "SL_IID_ANDROIDSIMPLEBUFFERQUEUE") return "androidbufferqueue";
    if (name == "SL_IID_VOLUME") return "volume";
    if (name == "SL_IID_ANDROIDCONFIGURATION") return "configuration";
    if (name == "SL_IID_OUTPUTMIX") return "outputmix";
    if (name == "SL_IID_SEEK") return "seek";
    if (name == "SL_IID_PREFETCHSTATUS") return "prefetchstatus";
    if (name == "SL_IID_RECORD") return "record";
    // The platform hands every engine this interface. A no-op table would
    // answer QueryNumEffects with success and leave the count as the caller's
    // stack had it; Skype then loops over that many "effects" for as long as
    // it has to.
    if (name == "SL_IID_ANDROIDEFFECTCAPABILITIES") return "effectcapabilities";
    // Everything else the platform exports is optional for an output engine:
    // reverb, effects, recording, prefetch. Refusing them is what an engine
    // without those features does, and callers fall back. They still get a
    // table of no-op stubs so a required request does not fail the whole
    // player.
    if (name.rfind("SL_IID_", 0) == 0 && name != "SL_IID_NULL") return "generic";
    return {};
}

std::uint32_t Stub(const std::string& name) {
    return g_registry != nullptr ? g_registry->Resolve(name) : 0;
}

// Builds (once) the guest-side vtable for one interface key. Called with
// g_mutex held.
std::uint32_t VtableFor(const std::string& key) {
    const auto cached = g_vtables.find(key);
    if (cached != g_vtables.end()) {
        return cached->second;
    }
    if (g_registry == nullptr) {
        return 0;
    }
    const std::uint32_t unused = Stub("sl.unused");
    if (unused == 0) {
        return 0;
    }
    std::uint32_t words[kSlotsPerVtable] = {};
    for (std::uint32_t& word : words) {
        word = unused;
    }
    const auto place = [&words](std::uint32_t slot, const std::string& name) {
        if (slot >= kSlotsPerVtable) {
            return;
        }
        const std::uint32_t stub = Stub(name);
        if (stub != 0) {
            words[slot] = stub;
        }
    };

    if (key == "object") {
        place(0, "sl.object.Realize");
        place(2, "sl.object.GetState");
        place(3, "sl.object.GetInterface");
        place(4, "sl.object.RegisterCallback");
        place(5, "sl.object.AbortAsyncOperation");
        place(6, "sl.object.Destroy");
        place(8, "sl.object.GetPriority");
    } else if (key == "engine") {
        place(2, "sl.engine.CreateAudioPlayer");
        place(3, "sl.engine.CreateAudioRecorder");
        place(7, "sl.engine.CreateOutputMix");
        place(10, "sl.engine.QueryNumSupportedInterfaces");
        place(11, "sl.engine.QuerySupportedInterfaces");
    } else if (key == "play") {
        place(0, "sl.play.SetPlayState");
        place(1, "sl.play.GetPlayState");
        place(2, "sl.play.GetDuration");
        place(3, "sl.play.GetPosition");
        place(4, "sl.play.RegisterCallback");
        place(5, "sl.play.SetCallbackEventsMask");
        place(6, "sl.play.GetCallbackEventsMask");
        place(7, "sl.play.SetMarkerPosition");
        place(8, "sl.play.ClearMarkerPosition");
        place(9, "sl.play.GetMarkerPosition");
        place(10, "sl.play.SetPositionUpdatePeriod");
        place(11, "sl.play.GetPositionUpdatePeriod");
    } else if (key == "record") {
        place(0, "sl.record.SetRecordState");
        place(1, "sl.play.GetPlayState");  // the record states have the play states' numbers
        place(3, "sl.record.GetPosition");
        // RegisterCallback stays unused: no record events are sent, and it must
        // not replace the queue's callback.
    } else if (key == "seek") {
        place(0, "sl.seek.SetPosition");
        place(1, "sl.seek.SetLoop");
        place(2, "sl.seek.GetLoop");
    } else if (key == "prefetchstatus") {
        place(0, "sl.prefetch.GetPrefetchStatus");
        place(1, "sl.prefetch.GetFillLevel");
        place(2, "sl.prefetch.RegisterCallback");
        place(3, "sl.prefetch.SetCallbackEventsMask");
        place(4, "sl.prefetch.GetCallbackEventsMask");
        place(5, "sl.prefetch.SetFillUpdatePeriod");
        place(6, "sl.prefetch.GetFillUpdatePeriod");
    } else if (key == "androidbufferqueue") {
        place(0, "sl.queue.Enqueue");
        place(1, "sl.queue.Clear");
        place(2, "sl.queue.GetState");
        place(3, "sl.queue.RegisterCallback");
    } else if (key == "bufferqueue") {
        place(0, "sl.queue.Enqueue");
        place(1, "sl.queue.Clear");
        place(2, "sl.queue.GetState");
        place(3, "sl.queue.RegisterCallback");
    } else if (key == "volume") {
        place(0, "sl.volume.SetVolumeLevel");
        place(1, "sl.volume.GetVolumeLevel");
        place(2, "sl.volume.GetMaxVolumeLevel");
        place(3, "sl.volume.SetMute");
        place(4, "sl.volume.GetMute");
        place(5, "sl.volume.EnableStereoPosition");
        place(6, "sl.volume.IsEnabledStereoPosition");
        place(7, "sl.volume.SetStereoPosition");
        place(8, "sl.volume.GetStereoPosition");
    } else if (key == "configuration") {
        place(0, "sl.configuration.SetConfiguration");
        place(1, "sl.configuration.GetConfiguration");
        place(2, "sl.configuration.AcquireJavaProxy");
        place(3, "sl.configuration.ReleaseJavaProxy");
    } else if (key == "outputmix") {
        place(0, "sl.outputmix.GetDestinationOutputDeviceIDs");
        place(1, "sl.outputmix.RegisterDeviceChangeCallback");
    } else if (key == "effectcapabilities") {
        place(0, "sl.effectcapabilities.QueryNumEffects");
        place(1, "sl.effectcapabilities.QueryEffect");
    }

    const std::uint32_t table_address = g_registry->AllocateData(sizeof(words));
    if (table_address == 0) {
        return 0;
    }
    std::memcpy(g_registry->Arena().Ptr(table_address), words, sizeof(words));
    g_vtables.emplace(key, table_address);
    return table_address;
}

// The guest's block for one interface of an object: [vtable][owner object]. The
// platform answers the same pointer every time (wilhelm IObject.cpp,
// IObject_GetInterface), and an engine may ask before each call it makes.
// Called with g_mutex held.
std::uint32_t InterfaceBlock(const std::string& key, std::uint32_t owner, ObjectState& object) {
    if (const auto made = object.interfaces.find(key); made != object.interfaces.end()) {
        return made->second;
    }
    const std::uint32_t table = VtableFor(key);
    if (table == 0) {
        return 0;
    }
    const std::uint32_t block = g_registry->AllocateData(kBlockBytes);
    if (block == 0) {
        return 0;
    }
    const std::uint32_t words[2] = {table, owner};
    std::memcpy(g_registry->Arena().Ptr(block), words, sizeof(words));
    g_block_owner[block] = owner;
    object.interfaces.emplace(key, block);
    return block;
}

// Called with g_mutex held.
std::uint32_t CreateObject(Kind kind) {
    if (g_registry == nullptr) {
        return 0;
    }
    const std::uint32_t table = VtableFor("object");
    if (table == 0) {
        return 0;
    }
    const std::uint32_t block = g_registry->AllocateData(kBlockBytes);
    if (block == 0) {
        return 0;
    }
    const std::uint32_t words[2] = {table, block};
    std::memcpy(g_registry->Arena().Ptr(block), words, sizeof(words));
    ObjectState state;
    state.kind = kind;
    g_objects.emplace(block, std::move(state));
    g_block_owner[block] = block;
    return block;
}

// The object a `self` pointer belongs to. A block the container never handed
// out is not an object: answering "success" to it would hide a guest bug.
ObjectState* Owner(std::uint32_t self) {
    const auto block = g_block_owner.find(self);
    if (block == g_block_owner.end()) {
        return nullptr;
    }
    const auto object = g_objects.find(block->second);
    return object != g_objects.end() ? &object->second : nullptr;
}

// ---- asynchronous Realize --------------------------------------------------
//
// wilhelm (IObject.cpp) hands Realize(async) to a pool of its engine: a worker
// makes the object realized and then calls the object's callback, without the
// object's lock. This is that worker. It is not the callback thread above: a
// buffer-queue callback may wait for an object it realizes.

struct ObjectEvent {
    std::uint32_t object = 0;
    std::uint64_t serial = 0;
    bool aborted = false;
    // Of an aborted one, whose object may be gone when it is told. The others
    // take the callback the object has when its Realize ends.
    std::uint32_t callback = 0;
    std::uint32_t context = 0;
};

// All guarded by g_mutex. Never destroyed: the thread runs on during exit().
std::deque<ObjectEvent>& g_object_events = *new std::deque<ObjectEvent>;
std::condition_variable& g_object_event_ready = *new std::condition_variable;
std::condition_variable& g_object_event_done = *new std::condition_variable;
std::thread& g_object_thread = *new std::thread;
bool g_object_thread_stopping = false;
std::uint64_t g_object_events_made = 0;
std::uint64_t g_object_events_done = 0;  // the serial of the last one that was told

// Called without g_mutex: the callback calls back into the object.
void CallObjectCallback(std::uint32_t callback, std::uint32_t self, std::uint32_t context, std::uint32_t result,
                        std::uint32_t state) {
    GuestCallRunner runner;
    {
        const std::lock_guard lock(g_callback_mutex);
        runner = g_guest_call;
    }
    if (runner) {
        runner(callback, {self, context, kObjectEventAsyncTermination, result, state, 0});
    }
}

void ObjectEventLoop() {
    std::unique_lock lock(g_mutex);
    for (;;) {
        g_object_event_ready.wait(lock, [] { return g_object_thread_stopping || !g_object_events.empty(); });
        if (g_object_thread_stopping) {
            return;
        }
        ObjectEvent event = g_object_events.front();
        g_object_events.pop_front();
        if (ObjectState* state = event.aborted ? nullptr : Owner(event.object)) {
            state->phase = Phase::Realized;
            event.callback = state->object_callback;
            event.context = state->object_context;
        }
        if (event.callback != 0) {
            lock.unlock();
            CallObjectCallback(event.callback, event.object, event.context,
                               event.aborted ? kSlOperationAborted : kSlSuccess,
                               event.aborted ? kObjectStateUnrealized : kObjectStateRealized);
            lock.lock();
        }
        g_object_events_done = event.serial;
        g_object_event_done.notify_all();
    }
}

// Ends a Realize the worker has not begun: its callback hears that it was
// aborted. The platform's Abort and Destroy poll every 20 ms until the worker
// has seen the abort, so that callback has run when they return, unless it
// waits for the caller. Here the wait has a limit for that case.
void AbortRealize(std::unique_lock<std::mutex>& lock, std::uint32_t self) {
    const auto event = std::find_if(g_object_events.begin(), g_object_events.end(), [self](const ObjectEvent& one) {
        return one.object == self && !one.aborted;
    });
    ObjectState* const state = Owner(self);
    if (event == g_object_events.end() || state == nullptr) {
        return;
    }
    state->phase = Phase::Unrealized;
    if (state->object_callback == 0) {
        g_object_events.erase(event);
        return;
    }
    event->aborted = true;
    event->callback = state->object_callback;
    event->context = state->object_context;
    if (g_object_thread.get_id() == std::this_thread::get_id()) {
        return;  // from another object's callback: this one is told after it
    }
    g_object_event_done.wait_until(lock, std::chrono::steady_clock::now() + std::chrono::milliseconds(100),
                                   [serial = event->serial] { return g_object_events_done >= serial; });
}

void StopObjectThread() {
    std::thread thread;
    {
        const std::lock_guard lock(g_mutex);
        g_object_events.clear();
        if (!g_object_thread.joinable()) {
            return;
        }
        if (g_object_thread.get_id() == std::this_thread::get_id()) {
            g_object_thread.detach();  // as StopGuestCallThread does for its own
            return;
        }
        g_object_thread_stopping = true;
        thread = std::move(g_object_thread);
        g_object_event_ready.notify_all();
    }
    thread.join();
    const std::lock_guard lock(g_mutex);
    g_object_thread_stopping = false;
}

void ReleaseObject(std::uint32_t self) {
    std::vector<std::uint32_t> blocks = {self};
    std::shared_ptr<AudioDevice> device;
    std::shared_ptr<Recorder> recorder;
    {
        std::unique_lock lock(g_mutex);
        AbortRealize(lock, self);
        const auto object = g_objects.find(self);
        if (object == g_objects.end()) {
            return;
        }
        for (const auto& [key, block] : object->second.interfaces) {
            blocks.push_back(block);
        }
        device = std::move(object->second.device);
        recorder = std::move(object->second.recorder);
        g_objects.erase(object);
        for (const std::uint32_t block : blocks) {
            g_block_owner.erase(block);
        }
    }
    if (recorder != nullptr) {
        StopRecorder(*recorder);
    }
    if (device != nullptr) {
        CloseDevice(*device);
        DropCallbacks(device.get());
    }
    for (const std::uint32_t block : blocks) {
        g_registry->ReleaseData(block);
    }
}

// ---- object interface -----------------------------------------------------

// The platform has one engine: a second slCreateEngine answers the same one, so
// what one of the guest's engines is, all of them are. Called with g_mutex held.
bool EngineRealized() {
    return std::any_of(g_objects.begin(), g_objects.end(), [](const auto& entry) {
        return entry.second.kind == Kind::Engine && entry.second.phase == Phase::Realized;
    });
}

void ObjectRealize(HleCall& call) {
    const std::uint32_t self = call.Arg(0);
    const bool async = call.Arg(1) != 0;
    std::uint32_t callback = 0;
    std::uint32_t context = 0;
    {
        const std::lock_guard lock(g_mutex);
        ObjectState* const state = Owner(self);
        if (state == nullptr) {
            call.Return(kSlParameterInvalid);
            return;
        }
        const bool engine = state->kind == Kind::Engine;
        if (state->phase != Phase::Unrealized) {
            const auto engines = std::count_if(g_objects.begin(), g_objects.end(), [](const auto& entry) {
                return entry.second.kind == Kind::Engine;
            });
            call.Return(engine && engines > 1 ? kSlSuccess : kSlPreconditionsViolated);
            return;
        }
        if (async && !engine) {
            state->phase = Phase::Realizing;
            g_object_events.push_back({.object = self, .serial = ++g_object_events_made});
            if (!g_object_thread.joinable()) {
                g_object_thread = std::thread(ObjectEventLoop);
            }
            g_object_event_ready.notify_one();
            call.Return(kSlSuccess);
            return;
        }
        state->phase = Phase::Realized;
        if (engine) {
            for (auto& [address, other] : g_objects) {
                if (other.kind == Kind::Engine) {
                    other.phase = Phase::Realized;
                }
            }
        }
        if (async) {
            callback = state->object_callback;
            context = state->object_context;
        }
    }
    // The engine's pool is not there before the engine is: the platform realizes
    // it on the calling thread, and tells its callback there too.
    if (callback != 0) {
        CallObjectCallback(callback, self, context, kSlSuccess, kObjectStateRealized);
    }
    call.Return(kSlSuccess);
}

void ObjectRegisterCallback(HleCall& call) {
    const std::lock_guard lock(g_mutex);
    ObjectState* const state = Owner(call.Arg(0));
    if (state == nullptr) {
        call.Return(kSlParameterInvalid);
        return;
    }
    state->object_callback = call.Arg(1);
    state->object_context = call.Arg(2);
    call.Return(kSlSuccess);
}

void ObjectAbortAsyncOperation(HleCall& call) {
    std::unique_lock lock(g_mutex);
    AbortRealize(lock, call.Arg(0));
}

void ObjectGetState(HleCall& call) {
    const std::lock_guard lock(g_mutex);
    const ObjectState* state = Owner(call.Arg(0));
    if (state == nullptr) {
        call.Return(kSlParameterInvalid);
        return;
    }
    WriteU32(call, call.Arg(1), state->phase == Phase::Realized ? kObjectStateRealized : kObjectStateUnrealized);
    call.Return(kSlSuccess);
}

void ObjectGetInterface(HleCall& call) {
    const std::uint32_t self = call.Arg(0);
    const std::uint32_t iid = call.Arg(1);
    const std::uint32_t out = call.Arg(2);
    if (self == 0 || out == 0) {
        call.Return(kSlParameterInvalid);
        return;
    }
    // As on the platform, every refusal leaves null behind.
    WriteU32(call, out, 0);
    std::string name;
    if (!ReadInterfaceId(call, iid, name)) {
        call.Return(kSlFeatureUnsupported);
        return;
    }
    const std::string key = InterfaceKey(name);
    if (key.empty()) {
        LogOnce(("opensles-missing:" + name).c_str(), "opensles: no interface " + name);
        call.Return(kSlFeatureUnsupported);
        return;
    }
    if (key == "object") {
        // SL_IID_OBJECT is the object itself, not a second block.
        WriteU32(call, out, self);
        call.Return(kSlSuccess);
        return;
    }

    std::uint32_t block = 0;
    {
        const std::lock_guard lock(g_mutex);
        ObjectState* state = Owner(self);
        if (state == nullptr) {
            call.Return(kSlParameterInvalid);
            return;
        }
        // A recorder has capture interfaces only; the other objects have no
        // SL_IID_RECORD.
        const bool capture = key == "record" || key == "androidbufferqueue" || key == "bufferqueue" ||
                             key == "configuration";
        if (state->kind == Kind::Recorder ? !capture : key == "record") {
            call.Return(kSlFeatureUnsupported);
            return;
        }
        // The configuration is the one that is set before Realize (wilhelm
        // classes.cpp, INTERFACE_EXPLICIT_PREREALIZE).
        if (state->phase != Phase::Realized && key != "configuration") {
            call.Return(kSlPreconditionsViolated);
            return;
        }
        block = InterfaceBlock(key, self, *state);
    }
    if (block == 0) {
        call.Return(kSlMemoryFailure);
        return;
    }
    WriteU32(call, out, block);
    LogOnce(("opensles-iface:" + name).c_str(), "opensles: interface " + name + " -> 0x" +
                                                       std::to_string(block));
    call.Return(kSlSuccess);
}

void ObjectDestroy(HleCall& call) {
    ReleaseObject(call.Arg(0));
}

void ObjectGetPriority(HleCall& call) {
    WriteU32(call, call.Arg(1), 0);
    WriteU32(call, call.Arg(2), 0);
    call.Return(kSlSuccess);
}

// ---- engine interface -----------------------------------------------------

void EngineCreateOutputMix(HleCall& call) {
    const std::uint32_t out = call.Arg(1);
    if (out == 0) {
        call.Return(kSlParameterInvalid);
        return;
    }
    std::uint32_t block = 0;
    {
        const std::lock_guard lock(g_mutex);
        if (Owner(call.Arg(0)) == nullptr) {
            call.Return(kSlParameterInvalid);
            return;
        }
        block = CreateObject(Kind::OutputMix);
    }
    if (block == 0) {
        call.Return(kSlMemoryFailure);
        return;
    }
    WriteU32(call, out, block);
    LogOnce("opensles-mix", "opensles: output mix created at 0x" + std::to_string(block));
    call.Return(kSlSuccess);
}

bool ReadPcmFormat(HleCall& call, std::uint32_t source, PcmFormat* format) {
    std::uint32_t locator_pointer = 0;
    std::uint32_t format_pointer = 0;
    if (!call.CopyIn(source, &locator_pointer, sizeof(locator_pointer)) ||
        !call.CopyIn(source + 4, &format_pointer, sizeof(format_pointer))) {
        return false;
    }
    if (locator_pointer != 0) {
        call.CopyIn(locator_pointer, &format->locator, sizeof(format->locator));
        constexpr std::uint32_t kLocatorBufferQueue = 0x00000006;   // SL_DATALOCATOR_BUFFERQUEUE
        constexpr std::uint32_t kLocatorAndroidQueue = 0x800007BD;  // ..._ANDROIDSIMPLEBUFFERQUEUE
        if (format->locator == kLocatorBufferQueue || format->locator == kLocatorAndroidQueue) {
            call.CopyIn(locator_pointer + 4, &format->queue_buffers, sizeof(format->queue_buffers));
        }
    }
    if (format_pointer == 0) {
        return false;
    }
    // SLDataFormat_PCM and SLAndroidDataFormat_PCM_EX agree on the leading
    // fields: formatType, numChannels, samplesPerSec (milliHertz), bitsPerSample.
    std::uint32_t fields[4] = {};
    if (!call.CopyIn(format_pointer, fields, sizeof(fields))) {
        return false;
    }
    format->format_type = fields[0];
    format->channels = fields[1];
    format->rate = fields[2] / 1000;
    format->bits = fields[3];
    return true;
}

// ---- recorder ------------------------------------------------------------
//
// The container never opens the microphone. A game gets buffers of zeros, each
// one after the time it would take to record: some stop at start when they get
// no recorder at all.

// Ends a recorder's worker. The worker never runs guest code, so joining it is
// safe even from the recorder's own callback.
void StopRecorder(Recorder& recorder) {
    {
        const std::lock_guard lock(recorder.mutex);
        recorder.stop = true;
    }
    recorder.wake.notify_all();
    recorder.thread.join();
    DropCallbacks(&recorder);
}

void RecorderWorker(Recorder* recorder) {
    std::unique_lock lock(recorder->mutex);
    while (!recorder->stop) {
        if (!recorder->recording || recorder->buffers.empty()) {
            recorder->wake.wait(lock);
            continue;
        }
        const auto now = std::chrono::steady_clock::now();
        if (recorder->started == std::chrono::steady_clock::time_point{}) {
            recorder->started = now;
        }
        const auto due = recorder->started + recorder->buffers.front();
        if (now < due) {
            recorder->wake.wait_until(lock, due);
            continue;
        }
        recorder->recorded += recorder->buffers.front();
        recorder->buffers.pop_front();
        ++recorder->index;
        // The next buffer began when this one ended, so late wake-ups do not add
        // up. With none queued, the next one begins when it arrives.
        recorder->started = recorder->buffers.empty() ? std::chrono::steady_clock::time_point{} : due;
        if (recorder->callback != 0) {
            // Only queues it. Done under the lock, so that after Clear none can
            // still be on its way in.
            PostCallback({.callback = recorder->callback,
                          .itf = recorder->itf,
                          .context = recorder->context,
                          .identity = recorder});
        }
    }
}

void EngineCreateAudioRecorder(HleCall& call) {
    constexpr std::uint32_t kLocatorIoDevice = 3;               // SL_DATALOCATOR_IODEVICE
    constexpr std::uint32_t kAudioInput = 1;                    // SL_IODEVICE_AUDIOINPUT
    constexpr std::uint32_t kLocatorAndroidQueue = 0x800007BD;  // ..._ANDROIDSIMPLEBUFFERQUEUE
    constexpr std::uint32_t kDataFormatPcm = 2;                 // SL_DATAFORMAT_PCM
    const std::uint32_t out = call.Arg(1);
    if (out == 0) {
        call.Return(kSlParameterInvalid);
        return;
    }
    // As on the platform, every refusal leaves null behind.
    WriteU32(call, out, 0);
    std::uint32_t source = 0;
    std::uint32_t device[2] = {};  // locatorType, deviceType
    PcmFormat sink;
    if (!call.CopyIn(call.Arg(2), &source, sizeof(source)) || !call.CopyIn(source, device, sizeof(device)) ||
        !ReadPcmFormat(call, call.Arg(3), &sink)) {
        call.Return(kSlParameterInvalid);
        return;
    }
    // 16-bit only: zero bytes are not silence in 8-bit PCM.
    if (device[0] != kLocatorIoDevice || device[1] != kAudioInput || sink.locator != kLocatorAndroidQueue ||
        sink.queue_buffers == 0 || sink.format_type != kDataFormatPcm || sink.bits != 16 || sink.channels == 0 ||
        sink.channels > 2 || sink.rate < 8000 || sink.rate > 192000) {
        LogOnce("opensles-recorder-format",
                "opensles: no recorder for " + std::to_string(sink.rate) + " Hz " + std::to_string(sink.channels) +
                    " ch " + std::to_string(sink.bits) + "-bit");
        call.Return(kSlContentUnsupported);
        return;
    }
    const std::lock_guard lock(g_mutex);
    if (Owner(call.Arg(0)) == nullptr) {
        call.Return(kSlParameterInvalid);
        return;
    }
    const std::uint32_t block = CreateObject(Kind::Recorder);
    if (block == 0) {
        call.Return(kSlMemoryFailure);
        return;
    }
    ObjectState* state = Owner(block);
    state->recorder = std::make_shared<Recorder>();
    state->recorder->format = sink;
    state->recorder->thread = std::thread(RecorderWorker, state->recorder.get());
    WriteU32(call, out, block);
    LogOnce("opensles-recorder", "opensles: a silent recorder at " + std::to_string(sink.rate) + " Hz " +
                                     std::to_string(sink.channels) + " ch");
    call.Return(kSlSuccess);
}

// ---- record interface ----------------------------------------------------

void RecordSetState(HleCall& call) {
    const std::uint32_t wanted = call.Arg(1);
    const std::lock_guard lock(g_mutex);
    ObjectState* state = Owner(call.Arg(0));
    if (state == nullptr || state->recorder == nullptr || wanted < kPlayStopped || wanted > kPlayPlaying) {
        call.Return(kSlParameterInvalid);
        return;
    }
    state->play_state = wanted;
    Recorder& recorder = *state->recorder;
    const bool recording = wanted == kPlayPlaying;
    {
        const std::lock_guard recorder_lock(recorder.mutex);
        recorder.recording = recording;
        if (!recording) {
            recorder.started = {};  // the buffer's time starts over, or a resume fires it at once
        }
    }
    recorder.wake.notify_all();
    // A callback that waits still runs: its buffer is counted as recorded, and a
    // game that only pauses would wait for it forever.
    call.Return(kSlSuccess);
}

// Milliseconds of sound in the buffers recorded since the recorder was made.
void RecordGetPosition(HleCall& call) {
    const std::lock_guard lock(g_mutex);
    const ObjectState* state = Owner(call.Arg(0));
    if (state == nullptr || state->recorder == nullptr) {
        call.Return(kSlParameterInvalid);
        return;
    }
    const std::lock_guard recorder_lock(state->recorder->mutex);
    const auto recorded = std::chrono::duration_cast<std::chrono::milliseconds>(state->recorder->recorded);
    WriteU32(call, call.Arg(1), static_cast<std::uint32_t>(recorded.count()));
    call.Return(kSlSuccess);
}

// ---- output device -------------------------------------------------------

// Releases the host objects. The platform's queue callback stops arriving once
// the player is destroyed, so no guest callback can be posted after this.
void CloseDevice(AudioDevice& device) {
    if (device.player_object != nullptr) {
        if (device.play != nullptr) {
            (*device.play)->SetPlayState(device.play, SL_PLAYSTATE_STOPPED);
        }
        (*device.player_object)->Destroy(device.player_object);
        device.player_object = nullptr;
        device.play = nullptr;
        device.volume = nullptr;
        device.queue = nullptr;
        device.seek = nullptr;
        device.prefetch = nullptr;
    }
    if (device.file >= 0) {
        ::close(device.file);
        device.file = -1;
    }
    if (device.mix_object != nullptr) {
        (*device.mix_object)->Destroy(device.mix_object);
        device.mix_object = nullptr;
    }
    if (device.engine_object != nullptr) {
        (*device.engine_object)->Destroy(device.engine_object);
        device.engine_object = nullptr;
        device.engine = nullptr;
    }
    const std::lock_guard lock(device.mutex);
    device.buffers.clear();
    device.callback = 0;
}

// Runs on the platform's own audio thread: one buffer has been played and the
// guest's queue has room again. That is the callback an engine's mixer waits
// for, so it is handed to the container thread the guest can be entered from.
void HostQueueCallback(SLAndroidSimpleBufferQueueItf queue, void* context) {
    auto* device = static_cast<AudioDevice*>(context);
    CallbackRequest request;
    {
        const std::lock_guard lock(device->mutex);
        // The copies the platform is done with, by its own count: a buffer
        // played just before a Clear reports itself after it, when the front
        // copy is already the next buffer's.
        SLAndroidSimpleBufferQueueState state = {};
        (*queue)->GetState(queue, &state);
        while (device->buffers.size() > state.count) {
            device->buffers.pop_front();
        }
        request.callback = device->callback;
        request.itf = device->itf;
        request.context = device->context;
        request.identity = device;
        device->room.notify_one();
    }
    if (request.callback != 0) {
        PostCallback(request);
    }
}

// The host engine's play state for a guest one (SL_PLAYSTATE_* share values,
// but the guest's is a plain number read from its memory).
SLuint32 HostPlayState(std::uint32_t guest_state) {
    return guest_state == kPlayPlaying  ? SL_PLAYSTATE_PLAYING
           : guest_state == kPlayPaused ? SL_PLAYSTATE_PAUSED
                                        : SL_PLAYSTATE_STOPPED;
}

// The guest's level and mute on the platform's player; the samples go out as
// the guest wrote them. Called with g_mutex held.
void ApplyVolume(const AudioDevice* device, std::int32_t level, bool muted) {
    if (device == nullptr || device->volume == nullptr) {
        return;
    }
    (*device->volume)->SetVolumeLevel(device->volume, static_cast<SLmillibel>(level));
    (*device->volume)->SetMute(device->volume, muted ? SL_BOOLEAN_TRUE : SL_BOOLEAN_FALSE);
}

// The platform's engine and output mix, for `engine_object`, `engine` and
// `mix_object` of a device; false when it has none.
bool OpenOutput(AudioDevice& device) {
    // The HLE mirrors the platform's own API surface, deprecated entry points
    // included, so this one warning is expected rather than actionable.
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
    const SLresult created =
        slCreateEngine(&device.engine_object, 0, nullptr, 0, nullptr, nullptr);
#pragma clang diagnostic pop
    if (created != SL_RESULT_SUCCESS || device.engine_object == nullptr) {
        LogOnce("opensles-device", "opensles: no output engine");
        return false;
    }
    (*device.engine_object)->Realize(device.engine_object, SL_BOOLEAN_FALSE);
    (*device.engine_object)->GetInterface(device.engine_object, SL_IID_ENGINE, &device.engine);
    if (device.engine == nullptr ||
        (*device.engine)->CreateOutputMix(device.engine, &device.mix_object, 0, nullptr,
                                          nullptr) != SL_RESULT_SUCCESS ||
        device.mix_object == nullptr) {
        LogOnce("opensles-device", "opensles: no output mix");
        CloseDevice(device);
        return false;
    }
    (*device.mix_object)->Realize(device.mix_object, SL_BOOLEAN_FALSE);
    return true;
}

// The one output all players of files share, open until the process ends: a
// game loads each of its sounds into a player of its own, and the platform
// counts a mix against the 32 objects it allows. Called with g_mutex held.
AudioDevice* FileOutput() {
    static AudioDevice* const output = [] {
        auto* made = new AudioDevice;
        if (!OpenOutput(*made)) {
            delete made;
            made = nullptr;
        }
        return made;
    }();
    return output;
}

// Runs on the platform's thread; hands an event of a file's player to the guest.
void HostEvent(AudioDevice* device, AudioDevice::Listener AudioDevice::* which, SLuint32 event) {
    CallbackRequest request;
    {
        const std::lock_guard lock(device->mutex);
        const AudioDevice::Listener& listener = device->*which;
        request = {listener.callback, listener.itf, listener.context, event, device};
    }
    if (request.callback != 0) {
        PostCallback(request);
    }
}

// The file a source names: the guest's descriptor or a path of the guest's, with
// or without "file://". The descriptor in `locator` is the container's own copy,
// since the platform reads it only once the player starts to play. False for a
// source that is no file; `locator->fd` is -1 for one that does not open.
bool ReadFileSource(HleCall& call, std::uint32_t source, std::uint32_t sink, SLDataLocator_AndroidFD* locator) {
    std::uint32_t from[2] = {};
    std::uint32_t to = 0;
    std::uint32_t kind = 0;
    if (!call.CopyIn(source, from, sizeof(from)) || !call.CopyIn(from[0], &kind, sizeof(kind)) ||
        (kind != SL_DATALOCATOR_URI && kind != SL_DATALOCATOR_ANDROIDFD)) {
        return false;
    }
    std::uint32_t target = 0;
    if (!call.CopyIn(sink, &to, sizeof(to)) || !call.CopyIn(to, &target, sizeof(target)) ||
        target != SL_DATALOCATOR_OUTPUTMIX) {
        LogOnce("opensles-decode", "opensles: a file decoded into the game's own buffers is not supported");
        return false;
    }
    *locator = {SL_DATALOCATOR_ANDROIDFD, -1, 0, SL_DATALOCATOR_ANDROIDFD_USE_FILE_SIZE};
    if (kind == SL_DATALOCATOR_ANDROIDFD) {
        // No padding between the fields: the 32-bit guest's struct is the host's.
        if (call.CopyIn(from[0], locator, sizeof(*locator))) {
            locator->fd = ::fcntl(locator->fd, F_DUPFD_CLOEXEC, 0);
        }
        return true;
    }
    std::uint32_t text = 0;
    std::string uri;
    if (call.CopyIn(from[0] + 4, &text, sizeof(text)) && call.ReadCString(text, uri, 4096)) {
        locator->fd = OpenGuestFile(::strncasecmp(uri.c_str(), "file://", 7) == 0 ? uri.substr(7) : uri);
    }
    return true;
}

// The platform's player of a file, stopped. Takes the descriptor over. Called
// with g_mutex held.
std::shared_ptr<AudioDevice> OpenFilePlayer(SLDataLocator_AndroidFD& locator) {
    if (locator.fd < 0) {
        LogOnce("opensles-file", "opensles: a sound file does not open");
        return nullptr;
    }
    auto device = std::make_shared<AudioDevice>();
    device->file = locator.fd;
    AudioDevice* const output = FileOutput();
    if (output == nullptr) {
        CloseDevice(*device);
        return nullptr;
    }
    SLDataFormat_MIME mime = {SL_DATAFORMAT_MIME, nullptr, SL_CONTAINERTYPE_UNSPECIFIED};
    SLDataSource source = {&locator, &mime};
    SLDataLocator_OutputMix mix = {SL_DATALOCATOR_OUTPUTMIX, output->mix_object};
    SLDataSink sink = {&mix, nullptr};
    const SLInterfaceID ids[] = {SL_IID_SEEK, SL_IID_VOLUME, SL_IID_PREFETCHSTATUS};
    const SLboolean required[] = {SL_BOOLEAN_FALSE, SL_BOOLEAN_FALSE, SL_BOOLEAN_FALSE};
    const SLresult made = (*output->engine)->CreateAudioPlayer(output->engine, &device->player_object, &source, &sink,
                                                               3, ids, required);
    if (made == SL_RESULT_SUCCESS && device->player_object != nullptr) {
        const auto get = [&device](SLInterfaceID id, auto* itf) {
            if ((*device->player_object)->GetInterface(device->player_object, id, itf) != SL_RESULT_SUCCESS) {
                *itf = nullptr;
            }
        };
        (*device->player_object)->Realize(device->player_object, SL_BOOLEAN_FALSE);
        get(SL_IID_PLAY, &device->play);
        get(SL_IID_SEEK, &device->seek);
        get(SL_IID_VOLUME, &device->volume);
        get(SL_IID_PREFETCHSTATUS, &device->prefetch);
    }
    if (device->play == nullptr) {
        LogOnce("opensles-file-player", "opensles: the platform refused a file's player: " + std::to_string(made));
        CloseDevice(*device);
        return nullptr;
    }
    LogOnce("opensles-file-player", "opensles: a file's player opened");
    return device;
}

// Interleaved signed 16-bit PCM, which is what every Android engine hands to
// OpenSL ES. Anything else is left silent rather than played as noise.
//
// The device opens on the guest's first Enqueue, which an engine makes while
// its player is still stopped: it primes the queue, then sets it playing. So
// the host player starts in the guest player's state. Started playing, it
// would consume the priming buffers at once and run the guest's queue callback
// on the callback thread while the engine is still priming on its own; Unity
// advances one ring position from both and copies with a negative length.
std::shared_ptr<AudioDevice> OpenDevice(const PcmFormat& format, std::uint32_t play_state) {
    if (format.bits != 16 || format.channels == 0 || format.channels > 2 || format.rate < 8000) {
        LogOnce("opensles-format", "opensles: no output for " + std::to_string(format.rate) +
                                       " Hz " + std::to_string(format.channels) + " ch " +
                                       std::to_string(format.bits) + "-bit");
        return nullptr;
    }
    auto device = std::make_shared<AudioDevice>();
    device->depth = std::clamp(format.queue_buffers, AudioDevice::kMinQueueDepth,
                               AudioDevice::kMaxQueueDepth);
    if (!OpenOutput(*device)) {
        return nullptr;
    }

    SLDataLocator_AndroidSimpleBufferQueue locator = {
        SL_DATALOCATOR_ANDROIDSIMPLEBUFFERQUEUE, device->depth};
    SLDataFormat_PCM pcm = {};
    pcm.formatType = SL_DATAFORMAT_PCM;
    pcm.numChannels = format.channels;
    pcm.samplesPerSec = format.rate * 1000;
    pcm.bitsPerSample = SL_PCMSAMPLEFORMAT_FIXED_16;
    pcm.containerSize = SL_PCMSAMPLEFORMAT_FIXED_16;
    pcm.channelMask = format.channels == 1 ? SL_SPEAKER_FRONT_CENTER
                                           : (SL_SPEAKER_FRONT_LEFT | SL_SPEAKER_FRONT_RIGHT);
    pcm.endianness = SL_BYTEORDER_LITTLEENDIAN;
    SLDataSource source = {&locator, &pcm};
    SLDataLocator_OutputMix output = {SL_DATALOCATOR_OUTPUTMIX, device->mix_object};
    SLDataSink sink = {&output, nullptr};
    const SLInterfaceID ids[] = {SL_IID_ANDROIDSIMPLEBUFFERQUEUE, SL_IID_VOLUME};
    const SLboolean required[] = {SL_BOOLEAN_TRUE, SL_BOOLEAN_FALSE};
    if ((*device->engine)->CreateAudioPlayer(device->engine, &device->player_object, &source, &sink,
                                             2, ids, required) != SL_RESULT_SUCCESS ||
        device->player_object == nullptr) {
        LogOnce("opensles-device", "opensles: output player refused");
        CloseDevice(*device);
        return nullptr;
    }
    (*device->player_object)->Realize(device->player_object, SL_BOOLEAN_FALSE);
    (*device->player_object)->GetInterface(device->player_object, SL_IID_PLAY, &device->play);
    (*device->player_object)
        ->GetInterface(device->player_object, SL_IID_ANDROIDSIMPLEBUFFERQUEUE, &device->queue);
    if ((*device->player_object)
            ->GetInterface(device->player_object, SL_IID_VOLUME, &device->volume) != SL_RESULT_SUCCESS) {
        device->volume = nullptr;
    }
    if (device->play == nullptr || device->queue == nullptr) {
        LogOnce("opensles-device", "opensles: output player incomplete");
        CloseDevice(*device);
        return nullptr;
    }
    (*device->queue)->RegisterCallback(device->queue, HostQueueCallback, device.get());
    (*device->play)->SetPlayState(device->play, HostPlayState(play_state));
    LogOnce("opensles-device", "opensles: output device " + std::to_string(format.rate) + " Hz " +
                                   std::to_string(format.channels) + " ch 16-bit opened");
    return device;
}

// Runs without g_mutex: a full host queue makes this wait for the device, and
// the object map has to stay available to the engine's control thread meanwhile.
std::uint32_t EnqueueToDevice(AudioDevice* device, const void* data, std::size_t bytes) {
    if (device == nullptr || device->queue == nullptr || data == nullptr || bytes == 0) {
        return kSlSuccess;
    }
    const auto* first = static_cast<const std::uint8_t*>(data);
    const auto* last = first + bytes;
    std::unique_lock lock(device->mutex);
    const bool room = device->room.wait_for(lock, std::chrono::milliseconds(100), [device] {
        return device->buffers.size() < device->depth;
    });
    if (!room) {
        // The device stopped draining: refuse the buffer instead of freezing the
        // guest's mixer thread. The guest has to hear it: it gets no callback
        // for this one.
        return SL_RESULT_BUFFER_INSUFFICIENT;
    }
    device->buffers.emplace_back(first, last);
    const SLresult result =
        (*device->queue)->Enqueue(device->queue, device->buffers.back().data(), bytes);
    if (result != SL_RESULT_SUCCESS) {
        device->buffers.pop_back();
        return result;
    }
    ++device->taken;
    return kSlSuccess;
}

void EngineCreateAudioPlayer(HleCall& call) {
    const std::uint32_t out = call.Arg(1);
    if (out == 0) {
        call.Return(kSlParameterInvalid);
        return;
    }
    std::uint32_t block = 0;
    {
        const std::lock_guard lock(g_mutex);
        if (Owner(call.Arg(0)) == nullptr) {
            call.Return(kSlParameterInvalid);
            return;
        }
        block = CreateObject(Kind::Player);
    }
    if (block == 0) {
        call.Return(kSlMemoryFailure);
        return;
    }
    WriteU32(call, out, block);

    PcmFormat format;
    SLDataLocator_AndroidFD file = {};
    if (ReadFileSource(call, call.Arg(2), call.Arg(3), &file)) {
        const std::lock_guard lock(g_mutex);
        if (ObjectState* state = Owner(block)) {
            state->device = OpenFilePlayer(file);
            state->device_failed = state->device == nullptr;
        } else if (file.fd >= 0) {
            ::close(file.fd);
        }
    } else if (ReadPcmFormat(call, call.Arg(2), &format)) {
        LogOnce("opensles-player-format",
                "opensles: player " + std::to_string(format.rate) + " Hz " +
                    std::to_string(format.channels) + " ch " + std::to_string(format.bits) +
                    "-bit locator=0x" + std::to_string(format.locator) +
                    " buffers=" + std::to_string(format.queue_buffers));
        const std::lock_guard lock(g_mutex);
        if (ObjectState* state = Owner(block)) {
            state->format = format;
        }
    }
    LogOnce("opensles-player", "opensles: player created at 0x" + std::to_string(block));
    call.Return(kSlSuccess);
}

void EngineQueryNumSupportedInterfaces(HleCall& call) {
    WriteU32(call, call.Arg(1), 0);
    call.Return(kSlSuccess);
}

void EngineQuerySupportedInterfaces(HleCall& call) {
    call.Return(kSlFeatureUnsupported);
}

// ---- play interface -------------------------------------------------------
// The platform's player when `self` belongs to a player of a file, else null.
// Called with g_mutex held; a player of buffers answers for itself.
AudioDevice* FilePlayer(std::uint32_t self) {
    const ObjectState* state = Owner(self);
    return state != nullptr && state->device != nullptr && state->device->file >= 0 ? state->device.get() : nullptr;
}

void SetListener(HleCall& call, AudioDevice* device, AudioDevice::Listener AudioDevice::* which) {
    const std::lock_guard lock(device->mutex);
    device->*which = {call.Arg(0), call.Arg(1), call.Arg(2)};
}


void PlaySetPlayState(HleCall& call) {
    const std::lock_guard lock(g_mutex);
    ObjectState* state = Owner(call.Arg(0));
    if (state == nullptr) {
        call.Return(kSlParameterInvalid);
        return;
    }
    state->play_state = call.Arg(1);
    // The host engine owns the device now, so stopping the guest's player has
    // to stop the samples too; otherwise a paused game keeps playing.
    if (state->device != nullptr && state->device->play != nullptr) {
        const SLuint32 target = HostPlayState(state->play_state);
        (*state->device->play)->SetPlayState(state->device->play, target);
    }
    if (state->play_state == kPlayPlaying) {
        LogOnce("opensles-playing", "opensles: player set to playing");
    }
    call.Return(kSlSuccess);
}

void PlayGetPlayState(HleCall& call) {
    const std::lock_guard lock(g_mutex);
    const ObjectState* state = Owner(call.Arg(0));
    if (state == nullptr) {
        call.Return(kSlParameterInvalid);
        return;
    }
    SLuint32 now = state->play_state;
    if (const AudioDevice* file = FilePlayer(call.Arg(0))) {
        (*file->play)->GetPlayState(file->play, &now);  // a file that ended has paused itself
    }
    WriteU32(call, call.Arg(1), now);
    call.Return(kSlSuccess);
}

// A getter of the play interface: the platform's answer for a file's player,
// `otherwise` for a player of buffers.
void PlayGet(HleCall& call, SLresult (*SLPlayItf_::*getter)(SLPlayItf, SLuint32*), std::uint32_t otherwise) {
    const std::lock_guard lock(g_mutex);
    SLuint32 value = otherwise;
    SLresult result = SL_RESULT_SUCCESS;
    if (const AudioDevice* file = FilePlayer(call.Arg(0))) {
        result = ((*file->play)->*getter)(file->play, &value);
    }
    WriteU32(call, call.Arg(1), value);
    call.Return(result);
}

void PlaySet(HleCall& call, SLresult (*SLPlayItf_::*setter)(SLPlayItf, SLuint32)) {
    const std::lock_guard lock(g_mutex);
    const AudioDevice* file = FilePlayer(call.Arg(0));
    call.Return(file != nullptr ? ((*file->play)->*setter)(file->play, call.Arg(1)) : kSlSuccess);
}

void PlayGetDuration(HleCall& call) { PlayGet(call, &SLPlayItf_::GetDuration, kSlTimeUnknown); }
void PlayGetPosition(HleCall& call) { PlayGet(call, &SLPlayItf_::GetPosition, 0); }
void PlayGetCallbackEventsMask(HleCall& call) { PlayGet(call, &SLPlayItf_::GetCallbackEventsMask, 0); }
void PlayGetMarkerPosition(HleCall& call) { PlayGet(call, &SLPlayItf_::GetMarkerPosition, 0); }
void PlayGetPositionUpdatePeriod(HleCall& call) { PlayGet(call, &SLPlayItf_::GetPositionUpdatePeriod, 1000); }
void PlaySetCallbackEventsMask(HleCall& call) { PlaySet(call, &SLPlayItf_::SetCallbackEventsMask); }
void PlaySetMarkerPosition(HleCall& call) { PlaySet(call, &SLPlayItf_::SetMarkerPosition); }
void PlaySetPositionUpdatePeriod(HleCall& call) { PlaySet(call, &SLPlayItf_::SetPositionUpdatePeriod); }

void PlayClearMarkerPosition(HleCall& call) {
    const std::lock_guard lock(g_mutex);
    const AudioDevice* file = FilePlayer(call.Arg(0));
    call.Return(file != nullptr ? (*file->play)->ClearMarkerPosition(file->play) : kSlSuccess);
}

void PlayRegisterCallback(HleCall& call) {
    const std::lock_guard lock(g_mutex);
    if (AudioDevice* file = FilePlayer(call.Arg(0))) {
        SetListener(call, file, &AudioDevice::on_play);
        (*file->play)->RegisterCallback(
            file->play,
            [](SLPlayItf, void* device, SLuint32 event) {
                HostEvent(static_cast<AudioDevice*>(device), &AudioDevice::on_play, event);
            },
            file);
    }
    call.Return(kSlSuccess);
}

// ---- seek interface: a player of buffers has none, and says it did ----------

void SeekSetPosition(HleCall& call) {
    const std::lock_guard lock(g_mutex);
    const AudioDevice* file = FilePlayer(call.Arg(0));
    call.Return(file != nullptr && file->seek != nullptr
                    ? (*file->seek)->SetPosition(file->seek, call.Arg(1), call.Arg(2))
                    : kSlSuccess);
}

void SeekSetLoop(HleCall& call) {
    const std::lock_guard lock(g_mutex);
    const AudioDevice* file = FilePlayer(call.Arg(0));
    // SLboolean: only the low byte of the register is the value.
    const SLboolean loop = (call.Arg(1) & 0xFF) != 0 ? SL_BOOLEAN_TRUE : SL_BOOLEAN_FALSE;
    call.Return(file != nullptr && file->seek != nullptr
                    ? (*file->seek)->SetLoop(file->seek, loop, call.Arg(2), call.Arg(3))
                    : kSlSuccess);
}

void SeekGetLoop(HleCall& call) {
    const std::lock_guard lock(g_mutex);
    SLboolean loop = SL_BOOLEAN_FALSE;
    SLmillisecond start = 0;
    SLmillisecond end = SL_TIME_UNKNOWN;
    if (const AudioDevice* file = FilePlayer(call.Arg(0)); file != nullptr && file->seek != nullptr) {
        (*file->seek)->GetLoop(file->seek, &loop, &start, &end);
    }
    const std::uint8_t byte = loop != SL_BOOLEAN_FALSE ? 1 : 0;
    if (call.Arg(1) != 0) {
        call.CopyOut(call.Arg(1), &byte, sizeof(byte));
    }
    WriteU32(call, call.Arg(2), start);
    WriteU32(call, call.Arg(3), end);
    call.Return(kSlSuccess);
}

// ---- prefetch status: a player of buffers is always ready --------------------

SLPrefetchStatusItf Prefetch(std::uint32_t self) {
    const AudioDevice* file = FilePlayer(self);
    return file != nullptr ? file->prefetch : nullptr;
}

void PrefetchGetStatus(HleCall& call) {
    const std::lock_guard lock(g_mutex);
    SLuint32 status = SL_PREFETCHSTATUS_SUFFICIENTDATA;
    if (SLPrefetchStatusItf itf = Prefetch(call.Arg(0))) {
        (*itf)->GetPrefetchStatus(itf, &status);
    }
    WriteU32(call, call.Arg(1), status);
    call.Return(kSlSuccess);
}

void PrefetchGetFillLevel(HleCall& call) {
    const std::lock_guard lock(g_mutex);
    SLpermille level = 1000;
    if (SLPrefetchStatusItf itf = Prefetch(call.Arg(0))) {
        (*itf)->GetFillLevel(itf, &level);
    }
    WriteU16(call, call.Arg(1), static_cast<std::uint16_t>(level));
    call.Return(kSlSuccess);
}

void PrefetchRegisterCallback(HleCall& call) {
    const std::lock_guard lock(g_mutex);
    if (SLPrefetchStatusItf itf = Prefetch(call.Arg(0))) {
        AudioDevice* file = FilePlayer(call.Arg(0));
        SetListener(call, file, &AudioDevice::on_prefetch);
        (*itf)->RegisterCallback(
            itf,
            [](SLPrefetchStatusItf, void* device, SLuint32 event) {
                HostEvent(static_cast<AudioDevice*>(device), &AudioDevice::on_prefetch, event);
            },
            file);
    }
    call.Return(kSlSuccess);
}

void PrefetchSetCallbackEventsMask(HleCall& call) {
    const std::lock_guard lock(g_mutex);
    SLPrefetchStatusItf itf = Prefetch(call.Arg(0));
    call.Return(itf != nullptr ? (*itf)->SetCallbackEventsMask(itf, call.Arg(1)) : kSlSuccess);
}

void PrefetchGetCallbackEventsMask(HleCall& call) {
    const std::lock_guard lock(g_mutex);
    SLuint32 mask = 0;
    if (SLPrefetchStatusItf itf = Prefetch(call.Arg(0))) {
        (*itf)->GetCallbackEventsMask(itf, &mask);
    }
    WriteU32(call, call.Arg(1), mask);
    call.Return(kSlSuccess);
}

void PrefetchSetFillUpdatePeriod(HleCall& call) {
    const std::lock_guard lock(g_mutex);
    SLPrefetchStatusItf itf = Prefetch(call.Arg(0));
    call.Return(itf != nullptr ? (*itf)->SetFillUpdatePeriod(itf, static_cast<SLpermille>(call.Arg(1))) : kSlSuccess);
}

void PrefetchGetFillUpdatePeriod(HleCall& call) {
    const std::lock_guard lock(g_mutex);
    SLpermille period = 100;
    if (SLPrefetchStatusItf itf = Prefetch(call.Arg(0))) {
        (*itf)->GetFillUpdatePeriod(itf, &period);
    }
    WriteU16(call, call.Arg(1), static_cast<std::uint16_t>(period));
    call.Return(kSlSuccess);
}

// ---- buffer queue ---------------------------------------------------------
//
// The samples leave the guest here. The host engine consumes them one device
// period at a time and reports each one through HostQueueCallback, which is
// what the guest's own queue callback then sees.

void QueueEnqueue(HleCall& call) {
    std::shared_ptr<AudioDevice> device;
    const std::uint32_t itf = call.Arg(0);
    const std::uint32_t address = call.Arg(1);
    const std::uint32_t size = call.Arg(2);
    std::uint32_t callback = 0;
    std::uint32_t context = 0;
    {
        const std::lock_guard lock(g_mutex);
        ObjectState* state = Owner(itf);
        if (state == nullptr) {
            call.Return(kSlParameterInvalid);
            return;
        }
        if (state->recorder != nullptr) {
            Recorder& recorder = *state->recorder;
            auto* const data = call.Mapped(address, size);
            if (address == 0 || size == 0 || data == nullptr) {
                call.Return(kSlParameterInvalid);
                return;
            }
            const std::lock_guard recorder_lock(recorder.mutex);
            if (recorder.buffers.size() >= recorder.format.queue_buffers) {
                call.Return(kSlBufferInsufficient);
                return;
            }
            // The silence is written now, not when the buffer is due: the worker
            // then never touches guest memory, which the game may free after
            // Destroy.
            std::memset(data, 0, size);
            const std::uint32_t frame = recorder.format.channels * (recorder.format.bits / 8);
            recorder.buffers.emplace_back(std::uint64_t{size} * 1'000'000'000 / (frame * recorder.format.rate));
            recorder.wake.notify_all();
            call.Return(kSlSuccess);
            return;
        }
        if (state->device == nullptr && !state->device_failed) {
            state->device = OpenDevice(state->format, state->play_state);
            state->device_failed = state->device == nullptr;
            ApplyVolume(state->device.get(), state->volume, state->muted != 0);
        }
        if (state->device == nullptr) {
            ++state->buffers_queued;  // silent: taken and gone
        }
        device = state->device;
        callback = state->queue_callback;
        context = state->queue_context;
        LogOnce("opensles-enqueue", "opensles: first buffer of " + std::to_string(size) +
                                        " bytes accepted");
    }
    if (device != nullptr) {
        {
            const std::lock_guard lock(device->mutex);
            device->itf = itf;
            device->callback = callback;
            device->context = context;
        }
        if (const void* data = call.Mapped(address, size)) {
            call.Return(EnqueueToDevice(device.get(), data, size));
            return;
        }
    }
    call.Return(kSlSuccess);
}

void QueueClear(HleCall& call) {
    const std::lock_guard lock(g_mutex);
    if (ObjectState* state = Owner(call.Arg(0))) {
        state->buffers_queued = 0;
        if (Recorder* recorder = state->recorder.get()) {
            {
                const std::lock_guard recorder_lock(recorder->mutex);
                recorder->buffers.clear();
                recorder->started = {};
                recorder->index = 0;  // as the platform's Clear
            }
            recorder->wake.notify_all();
            ForgetCallbacks(recorder);
        } else if (AudioDevice* device = state->device.get(); device != nullptr && device->queue != nullptr) {
            const std::lock_guard device_lock(device->mutex);
            (*device->queue)->Clear(device->queue);
            device->buffers.clear();
            device->taken = 0;
            device->room.notify_all();
        }
    }
    call.Return(kSlSuccess);
}

// The engine uses the state to know how much of its audio is still queued, so
// it reports the host queue's depth rather than an always-empty queue. The
// index counts the buffers that are done.
void QueueGetState(HleCall& call) {
    const std::uint32_t out = call.Arg(1);
    std::uint32_t count = 0;
    std::uint32_t index = 0;
    {
        const std::lock_guard lock(g_mutex);
        const ObjectState* state = Owner(call.Arg(0));
        if (state != nullptr) {
            index = state->buffers_queued;
            if (state->recorder != nullptr) {
                const std::lock_guard recorder_lock(state->recorder->mutex);
                count = static_cast<std::uint32_t>(state->recorder->buffers.size());
                index = state->recorder->index;
            } else if (state->device != nullptr) {
                const std::lock_guard device_lock(state->device->mutex);
                count = static_cast<std::uint32_t>(state->device->buffers.size());
                index = state->device->taken - count;
            }
        }
    }
    if (out != 0) {
        const std::uint32_t fields[2] = {count, index};
        call.CopyOut(out, fields, sizeof(fields));
    }
    call.Return(kSlSuccess);
}

void QueueRegisterCallback(HleCall& call) {
    const std::lock_guard lock(g_mutex);
    ObjectState* state = Owner(call.Arg(0));
    if (state == nullptr) {
        call.Return(kSlParameterInvalid);
        return;
    }
    state->queue_callback = call.Arg(1);
    state->queue_context = call.Arg(2);
    if (state->recorder != nullptr) {
        const std::lock_guard recorder_lock(state->recorder->mutex);
        state->recorder->itf = call.Arg(0);
        state->recorder->callback = state->queue_callback;
        state->recorder->context = state->queue_context;
    }
    if (state->device != nullptr) {
        const std::lock_guard device_lock(state->device->mutex);
        state->device->itf = call.Arg(0);
        state->device->callback = state->queue_callback;
        state->device->context = state->queue_context;
    }
    LogOnce("opensles-callback", "opensles: buffer queue callback registered");
    call.Return(kSlSuccess);
}

// ---- volume interface -----------------------------------------------------

void VolumeSetLevel(HleCall& call) {
    const std::lock_guard lock(g_mutex);
    if (ObjectState* state = Owner(call.Arg(0))) {
        // SLmillibel: only the low half of the register is the level.
        state->volume = static_cast<std::int16_t>(call.Arg(1));
        ApplyVolume(state->device.get(), state->volume, state->muted != 0);
    }
    call.Return(kSlSuccess);
}

void VolumeGetLevel(HleCall& call) {
    const std::lock_guard lock(g_mutex);
    const ObjectState* state = Owner(call.Arg(0));
    // SLmillibel is a 16-bit scalar; a 4-byte write past its offset once
    // clobbered the caller's next stack slot.
    WriteU16(call, call.Arg(1),
             state != nullptr ? static_cast<std::uint16_t>(state->volume) : 0);
    call.Return(kSlSuccess);
}

void VolumeGetMaxLevel(HleCall& call) {
    // SLmillibel is 16-bit; see the note below on why the width matters.
    WriteU16(call, call.Arg(1), 0);
    call.Return(kSlSuccess);
}

void VolumeSetMute(HleCall& call) {
    const std::lock_guard lock(g_mutex);
    if (ObjectState* state = Owner(call.Arg(0))) {
        state->muted = call.Arg(1);
        ApplyVolume(state->device.get(), state->volume, state->muted != 0);
    }
    call.Return(kSlSuccess);
}

void VolumeGetMute(HleCall& call) {
    const std::lock_guard lock(g_mutex);
    const ObjectState* state = Owner(call.Arg(0));
    WriteU32(call, call.Arg(1), state != nullptr ? state->muted : 0);
    call.Return(kSlSuccess);
}

void VolumeEnableStereoPosition(HleCall& call) {
    call.Return(kSlSuccess);
}

void VolumeIsEnabledStereoPosition(HleCall& call) {
    // Stereo positioning is not implemented; saying so lets the caller keep
    // using its own panning instead of trusting a value that never applies.
    WriteU32(call, call.Arg(1), 0);
    call.Return(kSlSuccess);
}

void VolumeSetStereoPosition(HleCall& call) {
    call.Return(kSlSuccess);
}

void VolumeGetStereoPosition(HleCall& call) {
    // SLpermille is a 16-bit scalar like SLmillibel.
    WriteU16(call, call.Arg(1), 0);
    call.Return(kSlSuccess);
}

// ---- Android configuration ------------------------------------------------

void ConfigSetConfiguration(HleCall& call) {
    call.Return(kSlSuccess);
}

void ConfigGetConfiguration(HleCall& call) {
    const std::uint32_t size_address = call.Arg(2);
    const std::uint32_t value = call.Arg(3);
    std::uint32_t size = 0;
    if (size_address != 0) {
        call.CopyIn(size_address, &size, sizeof(size));
    }
    if (value != 0 && size >= sizeof(std::uint32_t)) {
        WriteU32(call, value, 0);
        WriteU32(call, size_address, sizeof(std::uint32_t));
    } else if (size_address != 0) {
        WriteU32(call, size_address, sizeof(std::uint32_t));
    }
    call.Return(kSlSuccess);
}

void ConfigAcquireJavaProxy(HleCall& call) {
    call.Return(kSlFeatureUnsupported);
}

void ConfigReleaseJavaProxy(HleCall& call) {
    call.Return(kSlSuccess);
}

// ---- output mix -----------------------------------------------------------

void MixGetDestinationOutputDeviceIDs(HleCall& call) {
    WriteU32(call, call.Arg(1), 0);
    call.Return(kSlSuccess);
}

void MixRegisterDeviceChangeCallback(HleCall& call) {
    call.Return(kSlSuccess);
}

// ---- Android effect capabilities --------------------------------------------

// The container's engine has no audio effects (no echo canceller, noise
// suppressor or equalizer of its own), so the list is empty, as on a device
// whose audio HAL offers none.
void EffectsQueryNum(HleCall& call) {
    if (call.Arg(1) == 0) {
        call.Return(kSlParameterInvalid);
        return;
    }
    WriteU32(call, call.Arg(1), 0);
    call.Return(kSlSuccess);
}

// QueryEffect(self, index, pEffectType, pEffectImplementation, pName,
// pNameSize): with no effects every index is out of range.
void EffectsQuery(HleCall& call) {
    call.Return(kSlParameterInvalid);
}

// ---- entry point ----------------------------------------------------------

void SlCreateEngine(HleCall& call) {
    const std::uint32_t out = call.Arg(0);
    if (out == 0) {
        call.Return(kSlParameterInvalid);
        return;
    }
    std::uint32_t block = 0;
    {
        const std::lock_guard lock(g_mutex);
        const bool realized = EngineRealized();
        block = CreateObject(Kind::Engine);
        if (block != 0 && realized) {
            Owner(block)->phase = Phase::Realized;
        }
    }
    if (block == 0) {
        call.Return(kSlMemoryFailure);
        return;
    }
    WriteU32(call, out, block);
    LogOnce("opensles-engine", "opensles: engine created at 0x" + std::to_string(block));
    call.Return(kSlSuccess);
}

}  // namespace

void SetGuestCallRunner(GuestCallRunner runner) {
    const std::lock_guard lock(g_callback_mutex);
    g_guest_call = std::move(runner);
}

void StopGuestCallThread() {
    StopObjectThread();
    std::thread thread;
    bool joined = false;
    {
        const std::lock_guard lock(g_callback_mutex);
        g_callback_queue.clear();
        if (!g_callback_thread.joinable()) {
            return;
        }
        if (g_callback_thread.get_id() == std::this_thread::get_id()) {
            // The callback itself is asking: joining would deadlock, and the
            // thread has nothing left to run once the process is going away.
            g_callback_thread.detach();
        } else {
            g_callback_stopping = true;
            thread = std::move(g_callback_thread);
            joined = true;
        }
        g_callback_ready.notify_all();
    }
    if (joined) {
        thread.join();
        const std::lock_guard lock(g_callback_mutex);
        g_callback_stopping = false;
    }
}

void RegisterOpenslesFunctions(HleRegistry& registry) {
    g_registry = &registry;

    registry.Add("slCreateEngine", SlCreateEngine);
    // Throwback32: the global forms of the engine's interface queries. They
    // answer what the engine's own QueryNumSupportedInterfaces answers: an
    // empty list (an interface ID is a shim object the container cannot name
    // from here), so every index is out of range.
    registry.Add("slQueryNumSupportedEngineInterfaces", [](HleCall& call) {
        if (call.Arg(0) == 0) {
            call.Return(kSlParameterInvalid);
            return;
        }
        WriteU32(call, call.Arg(0), 0);
        call.Return(kSlSuccess);
    });
    registry.Add("slQuerySupportedEngineInterfaces", [](HleCall& call) {
        if (call.Arg(1) != 0) {
            WriteU32(call, call.Arg(1), 0);
        }
        call.Return(kSlParameterInvalid);
    });

    // A slot the interface has but the container does not model. Success is the
    // honest answer for a setter and the only safe one for a method whose
    // out-parameters the caller may not read.
    registry.Add("sl.unused", [](HleCall& call) { call.Return(kSlSuccess); });

    registry.Add("sl.object.Realize", ObjectRealize);
    registry.Add("sl.object.GetState", ObjectGetState);
    registry.Add("sl.object.GetInterface", ObjectGetInterface);
    registry.Add("sl.object.RegisterCallback", ObjectRegisterCallback);
    registry.Add("sl.object.AbortAsyncOperation", ObjectAbortAsyncOperation);
    registry.Add("sl.object.Destroy", ObjectDestroy);
    registry.Add("sl.object.GetPriority", ObjectGetPriority);

    registry.Add("sl.engine.CreateAudioPlayer", EngineCreateAudioPlayer);
    registry.Add("sl.engine.CreateAudioRecorder", EngineCreateAudioRecorder);
    registry.Add("sl.engine.CreateOutputMix", EngineCreateOutputMix);
    registry.Add("sl.engine.QueryNumSupportedInterfaces", EngineQueryNumSupportedInterfaces);
    registry.Add("sl.engine.QuerySupportedInterfaces", EngineQuerySupportedInterfaces);

    registry.Add("sl.play.SetPlayState", PlaySetPlayState);
    registry.Add("sl.play.GetPlayState", PlayGetPlayState);
    registry.Add("sl.play.GetDuration", PlayGetDuration);
    registry.Add("sl.play.GetPosition", PlayGetPosition);
    registry.Add("sl.play.RegisterCallback", PlayRegisterCallback);
    registry.Add("sl.play.SetCallbackEventsMask", PlaySetCallbackEventsMask);
    registry.Add("sl.play.GetCallbackEventsMask", PlayGetCallbackEventsMask);
    registry.Add("sl.play.GetMarkerPosition", PlayGetMarkerPosition);
    registry.Add("sl.play.GetPositionUpdatePeriod", PlayGetPositionUpdatePeriod);
    registry.Add("sl.play.SetMarkerPosition", PlaySetMarkerPosition);
    registry.Add("sl.play.ClearMarkerPosition", PlayClearMarkerPosition);
    registry.Add("sl.play.SetPositionUpdatePeriod", PlaySetPositionUpdatePeriod);

    registry.Add("sl.record.SetRecordState", RecordSetState);
    registry.Add("sl.record.GetPosition", RecordGetPosition);

    registry.Add("sl.seek.SetPosition", SeekSetPosition);
    registry.Add("sl.seek.SetLoop", SeekSetLoop);
    registry.Add("sl.seek.GetLoop", SeekGetLoop);

    registry.Add("sl.prefetch.GetPrefetchStatus", PrefetchGetStatus);
    registry.Add("sl.prefetch.GetFillLevel", PrefetchGetFillLevel);
    registry.Add("sl.prefetch.RegisterCallback", PrefetchRegisterCallback);
    registry.Add("sl.prefetch.SetCallbackEventsMask", PrefetchSetCallbackEventsMask);
    registry.Add("sl.prefetch.GetCallbackEventsMask", PrefetchGetCallbackEventsMask);
    registry.Add("sl.prefetch.SetFillUpdatePeriod", PrefetchSetFillUpdatePeriod);
    registry.Add("sl.prefetch.GetFillUpdatePeriod", PrefetchGetFillUpdatePeriod);

    registry.Add("sl.queue.Enqueue", QueueEnqueue);
    registry.Add("sl.queue.Clear", QueueClear);
    registry.Add("sl.queue.GetState", QueueGetState);
    registry.Add("sl.queue.RegisterCallback", QueueRegisterCallback);

    registry.Add("sl.volume.SetVolumeLevel", VolumeSetLevel);
    registry.Add("sl.volume.GetVolumeLevel", VolumeGetLevel);
    registry.Add("sl.volume.GetMaxVolumeLevel", VolumeGetMaxLevel);
    registry.Add("sl.volume.SetMute", VolumeSetMute);
    registry.Add("sl.volume.GetMute", VolumeGetMute);
    registry.Add("sl.volume.EnableStereoPosition", VolumeEnableStereoPosition);
    registry.Add("sl.volume.IsEnabledStereoPosition", VolumeIsEnabledStereoPosition);
    registry.Add("sl.volume.SetStereoPosition", VolumeSetStereoPosition);
    registry.Add("sl.volume.GetStereoPosition", VolumeGetStereoPosition);

    registry.Add("sl.configuration.SetConfiguration", ConfigSetConfiguration);
    registry.Add("sl.configuration.GetConfiguration", ConfigGetConfiguration);
    registry.Add("sl.configuration.AcquireJavaProxy", ConfigAcquireJavaProxy);
    registry.Add("sl.configuration.ReleaseJavaProxy", ConfigReleaseJavaProxy);

    registry.Add("sl.outputmix.GetDestinationOutputDeviceIDs", MixGetDestinationOutputDeviceIDs);
    registry.Add("sl.outputmix.RegisterDeviceChangeCallback", MixRegisterDeviceChangeCallback);

    registry.Add("sl.effectcapabilities.QueryNumEffects", EffectsQueryNum);
    registry.Add("sl.effectcapabilities.QueryEffect", EffectsQuery);
}

}  // namespace armbat
