// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// OpenSL ES (guest_opensles.cpp): a guest player against a model of a device's
// one. The platform's engine is a fake that plays a buffer only when the test
// says so, so the order of play and callbacks is the seed's. A player of a file
// is the platform's own: what the guest asks of it is what the fake was asked.
#if !__has_include(<SLES/OpenSLES.h>)
#include <cstdio>
int main() {
    std::puts("SKIP media_opensles: no NDK headers");
    return 0;
}
#else
#include "media_ndk.h"

#include <SLES/OpenSLES.h>
#include <SLES/OpenSLES_Android.h>
#include <fcntl.h>
#include <unistd.h>

#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <deque>
#include <memory>

#include "media_guest.h"
#include "property.h"

// The product waits up to 100 ms for room in a full queue. Nothing plays while
// it waits here, so the wait is cut to none.
#define wait_for(lock, time, ...) wait_for(lock, std::chrono::milliseconds(0), __VA_ARGS__)
// The host library has stand-ins of these names (runtime/host/host_platform.cpp).
#define SetGuestCallRunner MediaSetGuestCallRunner
#define StopGuestCallThread MediaStopGuestCallThread
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunknown-pragmas"
#include "guest_opensles.cpp"
#pragma GCC diagnostic pop
#undef wait_for
#undef SetGuestCallRunner
#undef StopGuestCallThread

using prop::Random;

// ---- the platform's engine ---------------------------------------------------

namespace {

const SLInterfaceID_ kEngineId{1, 0, 0, 0, {0}};
const SLInterfaceID_ kPlayId{2, 0, 0, 0, {0}};
const SLInterfaceID_ kQueueId{3, 0, 0, 0, {0}};
const SLInterfaceID_ kVolumeId{4, 0, 0, 0, {0}};
const SLInterfaceID_ kSeekId{5, 0, 0, 0, {0}};
const SLInterfaceID_ kPrefetchId{6, 0, 0, 0, {0}};

struct HostPlayer {
    bool alive = false;
    SLuint32 state = SL_PLAYSTATE_STOPPED;
    SLuint32 depth = 0;
    SLuint32 played = 0;
    SLmillisecond position = 0;
    SLmillibel level = 0;
    SLboolean mute = SL_BOOLEAN_FALSE;
    slAndroidSimpleBufferQueueCallback callback = nullptr;
    void* context = nullptr;
    std::deque<std::pair<const void*, SLuint32>> waiting;
    // A player of a file.
    SLDataLocator_AndroidFD file{0, -1, 0, 0};
    SLboolean loop = SL_BOOLEAN_FALSE;
    SLuint32 events = 0;
    slPlayCallback on_play = nullptr;
    void* play_context = nullptr;
};

HostPlayer g_host;
std::vector<std::string> g_heard;  // the bytes of each buffer as it played

extern const SLObjectItf_* const g_engine_object;
extern const SLObjectItf_* const g_mix_object;
extern const SLObjectItf_* const g_player_object;
extern const SLEngineItf_* const g_engine;
extern const SLPlayItf_* const g_play;
extern const SLAndroidSimpleBufferQueueItf_* const g_queue;
extern const SLVolumeItf_* const g_volume;
extern const SLSeekItf_* const g_seek;
extern const SLPrefetchStatusItf_* const g_prefetch;

SLresult Realize(SLObjectItf, SLboolean) { return SL_RESULT_SUCCESS; }
SLresult GetInterface(SLObjectItf self, const SLInterfaceID id, void* out) {
    const void* itf = nullptr;
    if (self == &g_engine_object && id == &kEngineId) itf = &g_engine;
    if (self == &g_player_object && id == &kPlayId) itf = &g_play;
    if (self == &g_player_object && id == &kQueueId && g_host.file.fd < 0) itf = &g_queue;
    if (self == &g_player_object && id == &kSeekId && g_host.file.fd >= 0) itf = &g_seek;
    if (self == &g_player_object && id == &kPrefetchId && g_host.file.fd >= 0) itf = &g_prefetch;
    if (self == &g_player_object && id == &kVolumeId) itf = &g_volume;
    std::memcpy(out, &itf, sizeof(itf));
    return itf != nullptr ? SL_RESULT_SUCCESS : SL_RESULT_FEATURE_UNSUPPORTED;
}
void Destroy(SLObjectItf self) {
    if (self == &g_player_object) g_host = HostPlayer{};
}
SLresult CreateMix(SLEngineItf, SLObjectItf* out, SLuint32, const SLInterfaceID*, const SLboolean*) {
    *out = &g_mix_object;
    return SL_RESULT_SUCCESS;
}
SLresult CreatePlayer(SLEngineItf, SLObjectItf* out, SLDataSource* source, SLDataSink*, SLuint32, const SLInterfaceID*,
                      const SLboolean*) {
    g_host = HostPlayer{};
    g_host.alive = true;
    if (*static_cast<SLuint32*>(source->pLocator) == SL_DATALOCATOR_ANDROIDFD) {
        g_host.file = *static_cast<SLDataLocator_AndroidFD*>(source->pLocator);
    } else {
        g_host.depth = static_cast<SLDataLocator_AndroidSimpleBufferQueue*>(source->pLocator)->numBuffers;
    }
    *out = &g_player_object;
    return SL_RESULT_SUCCESS;
}
SLresult SetPlayState(SLPlayItf, SLuint32 state) {
    // The platform reads the file when it first plays, not before.
    if (g_host.file.fd >= 0 && state == SL_PLAYSTATE_PLAYING && g_host.state != state) {
        std::string bytes(64, '\0');
        const bool whole = g_host.file.length == SL_DATALOCATOR_ANDROIDFD_USE_FILE_SIZE;
        const std::size_t most = whole ? bytes.size() : static_cast<std::size_t>(g_host.file.length);
        const ssize_t got = ::pread(g_host.file.fd, bytes.data(), most, g_host.file.offset);
        bytes.resize(got > 0 ? static_cast<std::size_t>(got) : 0);
        g_heard.push_back(bytes);
    }
    g_host.state = state;
    return SL_RESULT_SUCCESS;
}
SLresult GetHostPlayState(SLPlayItf, SLuint32* out) {
    *out = g_host.state;
    return SL_RESULT_SUCCESS;
}
SLresult GetPlayDuration(SLPlayItf, SLmillisecond* out) {
    *out = 4321;
    return SL_RESULT_SUCCESS;
}
SLresult SetPlayEvents(SLPlayItf, SLuint32 events) {
    g_host.events = events;
    return SL_RESULT_SUCCESS;
}
SLresult RegisterPlay(SLPlayItf, slPlayCallback callback, void* context) {
    g_host.on_play = callback;
    g_host.play_context = context;
    return SL_RESULT_SUCCESS;
}
SLresult SetSeekPosition(SLSeekItf, SLmillisecond position, SLuint32) {
    g_host.position = position;
    return SL_RESULT_SUCCESS;
}
SLresult SetSeekLoop(SLSeekItf, SLboolean loop, SLmillisecond, SLmillisecond) {
    g_host.loop = loop;
    return SL_RESULT_SUCCESS;
}
SLresult GetPrefetch(SLPrefetchStatusItf, SLuint32* out) {
    *out = SL_PREFETCHSTATUS_UNDERFLOW;
    return SL_RESULT_SUCCESS;
}
SLresult GetPlayPosition(SLPlayItf, SLmillisecond* out) {
    *out = g_host.position;
    return SL_RESULT_SUCCESS;
}
SLresult Enqueue(SLAndroidSimpleBufferQueueItf, const void* data, SLuint32 bytes) {
    if (g_host.waiting.size() >= g_host.depth) return SL_RESULT_BUFFER_INSUFFICIENT;
    g_host.waiting.emplace_back(data, bytes);
    return SL_RESULT_SUCCESS;
}
SLresult Clear(SLAndroidSimpleBufferQueueItf) {
    g_host.waiting.clear();
    g_host.played = 0;
    return SL_RESULT_SUCCESS;
}
SLresult GetQueueState(SLAndroidSimpleBufferQueueItf, SLAndroidSimpleBufferQueueState* out) {
    *out = {static_cast<SLuint32>(g_host.waiting.size()), g_host.played};
    return SL_RESULT_SUCCESS;
}
SLresult RegisterCallback(SLAndroidSimpleBufferQueueItf, slAndroidSimpleBufferQueueCallback callback, void* context) {
    g_host.callback = callback;
    g_host.context = context;
    return SL_RESULT_SUCCESS;
}
SLresult SetLevel(SLVolumeItf, SLmillibel level) {
    g_host.level = level;
    return SL_RESULT_SUCCESS;
}
SLresult SetMute(SLVolumeItf, SLboolean mute) {
    g_host.mute = mute;
    return SL_RESULT_SUCCESS;
}

template <typename Table>
Table Filled(void (*fill)(Table&)) {
    Table table{};
    fill(table);
    return table;
}
const SLObjectItf_ kObjectTable = Filled<SLObjectItf_>([](SLObjectItf_& t) {
    t.Realize = Realize;
    t.GetInterface = GetInterface;
    t.Destroy = Destroy;
});
const SLEngineItf_ kEngineTable = Filled<SLEngineItf_>([](SLEngineItf_& t) {
    t.CreateOutputMix = CreateMix;
    t.CreateAudioPlayer = CreatePlayer;
});
const SLPlayItf_ kPlayTable = Filled<SLPlayItf_>([](SLPlayItf_& t) {
    t.SetPlayState = SetPlayState;
    t.GetPlayState = GetHostPlayState;
    t.GetDuration = GetPlayDuration;
    t.GetPosition = GetPlayPosition;
    t.RegisterCallback = RegisterPlay;
    t.SetCallbackEventsMask = SetPlayEvents;
});
const SLSeekItf_ kSeekTable = {SetSeekPosition, SetSeekLoop, nullptr};
const SLPrefetchStatusItf_ kPrefetchTable = Filled<SLPrefetchStatusItf_>([](SLPrefetchStatusItf_& t) { t.GetPrefetchStatus = GetPrefetch; });
const SLAndroidSimpleBufferQueueItf_ kQueueTable = {Enqueue, Clear, GetQueueState, RegisterCallback};
const SLVolumeItf_ kVolumeTable = Filled<SLVolumeItf_>([](SLVolumeItf_& t) {
    t.SetVolumeLevel = SetLevel;
    t.SetMute = SetMute;
});
const SLObjectItf_* const g_engine_object = &kObjectTable;
// Three objects, one table: the pointers tell them apart.
const SLObjectItf_* const g_mix_object = &kObjectTable;
const SLObjectItf_* const g_player_object = &kObjectTable;
const SLEngineItf_* const g_engine = &kEngineTable;
const SLPlayItf_* const g_play = &kPlayTable;
const SLAndroidSimpleBufferQueueItf_* const g_queue = &kQueueTable;
const SLVolumeItf_* const g_volume = &kVolumeTable;
const SLSeekItf_* const g_seek = &kSeekTable;
const SLPrefetchStatusItf_* const g_prefetch = &kPrefetchTable;

// The device plays its next buffer to the end and says so.
bool HostPlaysOne() {
    if (!g_host.alive || g_host.state != SL_PLAYSTATE_PLAYING || g_host.waiting.empty()) return false;
    const auto [data, bytes] = g_host.waiting.front();
    g_heard.emplace_back(static_cast<const char*>(data), bytes);
    g_host.waiting.pop_front();
    ++g_host.played;
    if (g_host.callback != nullptr) g_host.callback(&g_queue, g_host.context);
    return true;
}

}  // namespace

extern "C" {
const SLInterfaceID SL_IID_ENGINE = &kEngineId;
const SLInterfaceID SL_IID_PLAY = &kPlayId;
const SLInterfaceID SL_IID_ANDROIDSIMPLEBUFFERQUEUE = &kQueueId;
const SLInterfaceID SL_IID_VOLUME = &kVolumeId;
const SLInterfaceID SL_IID_SEEK = &kSeekId;
const SLInterfaceID SL_IID_PREFETCHSTATUS = &kPrefetchId;
SLresult slCreateEngine(SLObjectItf* out, SLuint32, const SLEngineOption*, SLuint32, const SLInterfaceID*,
                        const SLboolean*) {
    *out = &g_engine_object;
    return SL_RESULT_SUCCESS;
}
}

// ---- the guest -----------------------------------------------------------------

namespace {

constexpr std::uint32_t kOut = media::Guest::kCells;           // out parameters
constexpr std::uint32_t kIds = media::Guest::kCells + 0x1000;  // interface ids and their names
constexpr std::uint32_t kSource = media::Guest::kCells + 0x3000;
constexpr std::uint32_t kPcm = media::Guest::kCells + 0x4000;
constexpr std::uint32_t kDescriptor = 0x41524254u;  // what the shim generator stamps (tools/gen_shims.py)
constexpr std::uint32_t kFullQueue = 7;             // SL_RESULT_BUFFER_INSUFFICIENT

media::Guest* g_guest = nullptr;
std::vector<std::pair<std::uint32_t, std::uint32_t>> g_ran;  // each guest callback: interface, context
std::uint32_t g_event = 0;                                   // the last one's third argument

std::uint32_t InterfaceId(const std::string& name) {
    static std::vector<std::string> made;
    std::size_t at = 0;
    while (at < made.size() && made[at] != name) ++at;
    const std::uint32_t id = kIds + static_cast<std::uint32_t>(at) * 64;
    if (at == made.size()) {
        made.push_back(name);
        g_guest->Put(id, kDescriptor);
        g_guest->Put(id + 4, id + 8);
        g_guest->PutText(id + 8, name);
    }
    return id;
}

// A method by its place in the interface struct, as compiled guest code calls it.
std::uint32_t Method(std::uint32_t itf, std::size_t host_offset, std::vector<std::uint32_t> args) {
    args.insert(args.begin(), itf);
    const std::uint32_t slot = static_cast<std::uint32_t>(host_offset / sizeof(void*));
    return g_guest->CallAt(g_guest->Get<std::uint32_t>(g_guest->Get<std::uint32_t>(itf) + slot * 4), args);
}
#define SL(type, method, itf, ...) Method(itf, offsetof(type, method), {__VA_ARGS__})

std::uint32_t Interface(std::uint32_t object, const std::string& name) {
    const std::uint32_t result = SL(SLObjectItf_, GetInterface, object, InterfaceId(name), kOut);
    return result == SL_RESULT_SUCCESS ? g_guest->Get<std::uint32_t>(kOut) : 0;
}

struct Player {
    std::uint32_t object = 0;
    std::uint32_t play = 0;
    std::uint32_t queue = 0;
    std::uint32_t volume = 0;
};

std::uint32_t Engine() {
    static const std::uint32_t engine = [] {
        g_guest->Call("slCreateEngine", {kOut, 0, 0, 0, 0, 0});
        const auto object = g_guest->Get<std::uint32_t>(kOut);
        SL(SLObjectItf_, Realize, object, 0);
        return Interface(object, "SL_IID_ENGINE");
    }();
    return engine;
}

Player NewPlayer(std::uint32_t buffers, std::uint32_t channels) {
    // SLDataSource, the queue locator and SLDataFormat_PCM as a 32-bit guest lays them out.
    const std::uint32_t source[] = {kSource + 16, kSource + 32};
    // An engine asks for the standard's queue or for Android's; the two share a layout.
    const bool standard = buffers % 2 == 0;
    const std::uint32_t locator[] = {standard ? SL_DATALOCATOR_BUFFERQUEUE : SL_DATALOCATOR_ANDROIDSIMPLEBUFFERQUEUE, buffers};
    const std::uint32_t pcm[] = {SL_DATAFORMAT_PCM, channels, SL_SAMPLINGRATE_44_1, 16, 16, 0, SL_BYTEORDER_LITTLEENDIAN};
    g_guest->Put(kSource, source);
    g_guest->Put(kSource + 16, locator);
    g_guest->Put(kSource + 32, pcm);
    Player player;
    SL(SLEngineItf_, CreateAudioPlayer, Engine(), kOut, kSource, 0, 0, 0, 0);
    player.object = g_guest->Get<std::uint32_t>(kOut);
    SL(SLObjectItf_, Realize, player.object, 0);
    player.play = Interface(player.object, "SL_IID_PLAY");
    player.queue = Interface(player.object, standard ? "SL_IID_BUFFERQUEUE" : "SL_IID_ANDROIDSIMPLEBUFFERQUEUE");
    player.volume = Interface(player.object, "SL_IID_VOLUME");
    return player;
}

// What the container's callback thread would do next, done here.
bool RunOneCallback() {
    armbat::CallbackRequest request;
    {
        const std::lock_guard lock(armbat::g_callback_mutex);
        if (armbat::g_callback_queue.empty()) return false;
        request = armbat::g_callback_queue.front();
        armbat::g_callback_queue.pop_front();
    }
    g_guest->CallAt(request.callback, {request.itf, request.context, request.event});
    return true;
}

// ---- the properties --------------------------------------------------------------

enum class Op { kEnqueue, kPlayOne, kSetState, kRunCallback, kGetState, kClear, kVolume, kMute };
struct Step {
    Op op;
    std::uint32_t value;
};
const char* const kOpNames[] = {"Enqueue", "host plays one", "SetPlayState", "run callback", "GetState", "Clear", "SetVolumeLevel", "SetMute"};

// What a property asks beyond the order of the buffers.
struct Rules {
    bool overfill = false;  // steps may enqueue into a full queue
    bool index = false;     // GetState's index counts the buffers played
    bool destroy = false;   // no callback runs after Destroy
};

// One player's life beside a model of the platform's queue.
std::string Replay(std::uint32_t buffers, const Rules& rules, const std::vector<Step>& steps) {
    g_heard.clear();
    g_ran.clear();
    {
        const std::lock_guard lock(armbat::g_callback_mutex);
        armbat::g_callback_queue.clear();
    }
    const Player player = NewPlayer(buffers, 2);
    if (player.play == 0 || player.queue == 0 || player.volume == 0) return "no player";
    constexpr std::uint32_t kContext = 0xC0DE;
    SL(SLAndroidSimpleBufferQueueItf_, RegisterCallback, player.queue, g_guest->Address("test.queue"), kContext);

    std::deque<std::string> waiting;
    std::vector<std::string> heard;
    std::uint32_t state = SL_PLAYSTATE_STOPPED;
    std::uint32_t finished = 0;       // since the last Clear
    std::uint32_t owed = 0;           // callbacks
    std::uint32_t serial = 0;
    std::uint32_t capacity = buffers < 2 ? 2 : buffers;  // a shorter queue would stall the guest
    std::int16_t level = 0;
    std::uint32_t mute = 0;
    std::string broke;
    for (std::size_t at = 0; at < steps.size() && broke.empty(); ++at) {
        const auto [op, value] = steps[at];
        switch (op) {
            case Op::kEnqueue: {
                if (waiting.size() >= capacity && !rules.overfill) break;
                std::string pcm(4 + value % 60, '\0');
                for (std::size_t i = 0; i < pcm.size(); ++i) pcm[i] = static_cast<char>(value * 7 + serial * 31 + i);
                ++serial;
                std::memcpy(g_guest->Arena().Ptr(kPcm), pcm.data(), pcm.size());
                const std::uint32_t result = SL(SLAndroidSimpleBufferQueueItf_, Enqueue, player.queue, kPcm,
                                                static_cast<std::uint32_t>(pcm.size()));
                // The guest may reuse its buffer: only what was handed over counts.
                std::memset(g_guest->Arena().Ptr(kPcm), 0x55, pcm.size());
                const std::uint32_t expected = waiting.size() < capacity ? SL_RESULT_SUCCESS : kFullQueue;
                if (result != expected) {
                    broke = "Enqueue answered " + std::to_string(result) + " with " + std::to_string(waiting.size()) + " of " +
                            std::to_string(capacity) + " waiting, a device answers " + std::to_string(expected);
                } else if (result == SL_RESULT_SUCCESS) {
                    waiting.push_back(pcm);
                }
                break;
            }
            case Op::kPlayOne:
                HostPlaysOne();
                if (state == SL_PLAYSTATE_PLAYING && !waiting.empty()) {
                    heard.push_back(waiting.front());
                    waiting.pop_front();
                    ++finished;
                    ++owed;
                }
                break;
            case Op::kSetState:
                state = SL_PLAYSTATE_STOPPED + value % 3;
                SL(SLPlayItf_, SetPlayState, player.play, state);
                SL(SLPlayItf_, GetPlayState, player.play, kOut);
                if (g_guest->Get<std::uint32_t>(kOut) != state) broke = "GetPlayState is not what was set";
                break;
            case Op::kRunCallback: {
                const bool ran = RunOneCallback();
                if (ran != (owed > 0)) {
                    broke = ran ? "a callback nobody owed" : "a played buffer gave no callback";
                } else if (ran) {
                    --owed;
                    if (g_ran.back() != std::make_pair(player.queue, kContext)) broke = "the callback's interface or context is wrong";
                }
                break;
            }
            case Op::kGetState: {
                SL(SLAndroidSimpleBufferQueueItf_, GetState, player.queue, kOut);
                const auto count = g_guest->Get<std::uint32_t>(kOut);
                const auto index = g_guest->Get<std::uint32_t>(kOut + 4);
                if (count != waiting.size()) {
                    broke = "GetState count " + std::to_string(count) + ", waiting " + std::to_string(waiting.size());
                } else if (rules.index && index != finished) {
                    broke = "GetState index " + std::to_string(index) + ", buffers finished " + std::to_string(finished);
                }
                break;
            }
            case Op::kClear:
                SL(SLAndroidSimpleBufferQueueItf_, Clear, player.queue, );
                waiting.clear();
                finished = 0;
                break;
            case Op::kVolume:
                level = static_cast<std::int16_t>(-static_cast<std::int32_t>(value % 9600));
                SL(SLVolumeItf_, SetVolumeLevel, player.volume, static_cast<std::uint32_t>(static_cast<std::int32_t>(level)));
                break;
            case Op::kMute:
                mute = value & 1;
                SL(SLVolumeItf_, SetMute, player.volume, mute);
                break;
        }
        if (broke.empty() && g_heard != heard) {
            broke = "the device played " + std::to_string(g_heard.size()) + " buffers, the guest's were " +
                    std::to_string(heard.size()) + (g_heard.size() == heard.size() ? " with other bytes" : "");
        }
        if (broke.empty() && g_host.alive && (g_host.level != level || (g_host.mute != 0) != (mute != 0))) {
            broke = "the device plays at " + std::to_string(g_host.level) + (g_host.mute ? " muted" : "") + ", the guest set " +
                    std::to_string(level) + (mute != 0 ? " muted" : "");
        }
        if (!broke.empty()) broke = "step " + std::to_string(at + 1) + " (" + kOpNames[static_cast<int>(op)] + "): " + broke;
    }
    SL(SLObjectItf_, Destroy, player.object, );
    // Destroy is the last a guest hears of a player: it frees the context next.
    const std::size_t ran = g_ran.size();
    while (RunOneCallback()) {
    }
    if (broke.empty() && rules.destroy && g_ran.size() != ran) broke = "a callback ran after Destroy";
    return broke;
}

std::string QueueProperty(Random& random, const std::vector<Op>& ops, const Rules& rules) {
    const std::uint32_t buffers = random.Chance(20) ? 1 + random.Below(32) : 1 + random.Below(5);
    std::vector<Step> steps;
    const std::uint32_t count = 5 + random.Below(60);
    for (std::uint32_t i = 0; i < count; ++i) {
        const Op op = random.Pick(ops);
        const auto value = static_cast<std::uint32_t>(random.Next() >> 40);
        steps.push_back({op, op == Op::kSetState && random.Chance(60) ? 2u : value});
    }
    if (Replay(buffers, rules, steps).empty()) return "";
    steps = prop::Shrink(steps, [&](const std::vector<Step>& fewer) { return !Replay(buffers, rules, fewer).empty(); });
    std::string text = Replay(buffers, rules, steps) + "; numBuffers " + std::to_string(buffers) + ", steps:";
    for (const Step& step : steps) text += std::string(" ") + kOpNames[static_cast<int>(step.op)] + "(" + std::to_string(step.value) + ")";
    return text;
}

// A getter writes its own value, all of it and nothing beside it. An unwritten
// count is what the caller's stack held; a wide write lands on its next slot.
struct Getter {
    const char* interface;
    const char* name;
    std::size_t offset;
    std::uint32_t bytes;
};
const Getter kGetters[] = {
    {"SL_IID_VOLUME", "GetVolumeLevel", offsetof(SLVolumeItf_, GetVolumeLevel), sizeof(SLmillibel)},
    {"SL_IID_VOLUME", "GetMaxVolumeLevel", offsetof(SLVolumeItf_, GetMaxVolumeLevel), sizeof(SLmillibel)},
    {"SL_IID_VOLUME", "GetStereoPosition", offsetof(SLVolumeItf_, GetStereoPosition), sizeof(SLpermille)},
    {"SL_IID_VOLUME", "GetMute", offsetof(SLVolumeItf_, GetMute), sizeof(SLboolean)},
    {"SL_IID_VOLUME", "IsEnabledStereoPosition", offsetof(SLVolumeItf_, IsEnabledStereoPosition), sizeof(SLboolean)},
    {"SL_IID_PLAY", "GetPlayState", offsetof(SLPlayItf_, GetPlayState), sizeof(SLuint32)},
    {"SL_IID_PLAY", "GetDuration", offsetof(SLPlayItf_, GetDuration), sizeof(SLmillisecond)},
    {"SL_IID_PLAY", "GetPosition", offsetof(SLPlayItf_, GetPosition), sizeof(SLmillisecond)},
    {"SL_IID_PLAY", "GetCallbackEventsMask", offsetof(SLPlayItf_, GetCallbackEventsMask), sizeof(SLuint32)},
    {"SL_IID_PLAY", "GetPositionUpdatePeriod", offsetof(SLPlayItf_, GetPositionUpdatePeriod), sizeof(SLmillisecond)},
    {"SL_IID_ANDROIDSIMPLEBUFFERQUEUE", "GetState", offsetof(SLAndroidSimpleBufferQueueItf_, GetState),
     sizeof(SLAndroidSimpleBufferQueueState)},
    {"SL_IID_ANDROIDEFFECTCAPABILITIES", "QueryNumEffects", offsetof(SLAndroidEffectCapabilitiesItf_, QueryNumEffects),
     sizeof(SLuint32)},
    {"", "slQueryNumSupportedEngineInterfaces", 0, sizeof(SLuint32)},
};

std::string GetterProperty(Random& random) {
    static const Player player = NewPlayer(4, 2);
    const Getter& getter = kGetters[random.Below(std::size(kGetters))];
    const std::uint32_t at = kOut + 32 + random.Below(16) * 4;
    // Two backgrounds: a byte the call left alone differs between them.
    std::string after[2];
    for (int run = 0; run < 2; ++run) {
        std::memset(g_guest->Arena().Ptr(kOut), run == 0 ? 0xA5 : 0x5A, 256);
        std::uint32_t result = 0;
        if (*getter.interface == '\0') {
            result = g_guest->Call(getter.name, {at});
        } else {
            const std::uint32_t itf = Interface(player.object, getter.interface);
            g_guest->Put(kOut, static_cast<std::uint8_t>(run == 0 ? 0xA5 : 0x5A));
            std::memset(g_guest->Arena().Ptr(kOut), run == 0 ? 0xA5 : 0x5A, 8);
            result = Method(itf, getter.offset, {at});
        }
        if (result != SL_RESULT_SUCCESS) return std::string(getter.name) + " answered " + std::to_string(result);
        after[run].assign(reinterpret_cast<const char*>(g_guest->Arena().Ptr(kOut)), 256);
    }
    for (std::uint32_t i = 0; i < 256; ++i) {
        const bool own = kOut + i >= at && kOut + i < at + getter.bytes;
        const bool written = after[0][i] == after[1][i];
        if (own != written) {
            return std::string(getter.name) + (own ? " left byte " : " wrote byte ") + std::to_string(static_cast<int>(kOut + i - at)) +
                   (own ? " of its value unwritten" : ", outside its value of " + std::to_string(getter.bytes) + " bytes");
        }
    }
    return "";
}

// A game that hands over whole sound files, by path (SlidingChen) or by
// descriptor (Angry Birds Go), and closes its descriptor right after.
std::string FileProperty(Random& random) {
    g_heard.clear();
    g_ran.clear();
    std::string bytes(20 + random.Below(40), '\0');
    for (char& byte : bytes) byte = static_cast<char>('a' + random.Below(26));
    char path[] = "/tmp/media_opensles.XXXXXX";
    const int fd = ::mkstemp(path);
    const bool written = fd >= 0 && ::write(fd, bytes.data(), bytes.size()) == static_cast<ssize_t>(bytes.size());
    const bool by_path = random.Chance(50);
    std::string expected = bytes;
    const std::uint32_t at = kSource + 16;
    if (by_path) {
        const std::uint32_t locator[] = {SL_DATALOCATOR_URI, kSource + 0x100};
        g_guest->Put(at, locator);
        g_guest->PutText(kSource + 0x100, (random.Chance(50) ? "file://" : "") + std::string(path));
    } else {
        const std::uint32_t offset = random.Below(8);
        const std::uint32_t length = 1 + random.Below(12);
        expected = bytes.substr(offset, length);
        const std::uint32_t locator[] = {SL_DATALOCATOR_ANDROIDFD, static_cast<std::uint32_t>(fd), offset, 0, length, 0};
        g_guest->Put(at, locator);
    }
    const std::uint32_t mime[] = {SL_DATAFORMAT_MIME, 0, SL_CONTAINERTYPE_UNSPECIFIED};
    const std::uint32_t source[] = {at, kSource + 64, kSource + 80, 0};  // the source, then the sink
    const std::uint32_t mix[] = {SL_DATALOCATOR_OUTPUTMIX, 0};
    g_guest->Put(kSource + 64, mime);
    g_guest->Put(kSource + 80, mix);
    g_guest->Put(kSource, source);
    SL(SLEngineItf_, CreateAudioPlayer, Engine(), kOut, kSource, kSource + 8, 0, 0, 0);
    const auto object = g_guest->Get<std::uint32_t>(kOut);
    if (fd >= 0) ::close(fd);
    ::unlink(path);
    if (!written) return "the test cannot write its file";

    SL(SLObjectItf_, Realize, object, 0);
    const std::uint32_t play = Interface(object, "SL_IID_PLAY");
    const std::uint32_t seek = Interface(object, "SL_IID_SEEK");
    const std::uint32_t volume = Interface(object, "SL_IID_VOLUME");
    const std::uint32_t prefetch = Interface(object, "SL_IID_PREFETCHSTATUS");
    const bool loop = random.Chance(50);
    const std::int32_t level = -static_cast<std::int32_t>(random.Below(5000));
    SL(SLPlayItf_, RegisterCallback, play, g_guest->Address("test.queue"), 0xBEE);
    SL(SLPlayItf_, SetCallbackEventsMask, play, SL_PLAYEVENT_HEADATEND);
    SL(SLSeekItf_, SetLoop, seek, loop ? 1u : 0u, 0, SL_TIME_UNKNOWN);
    SL(SLVolumeItf_, SetVolumeLevel, volume, static_cast<std::uint32_t>(level));
    SL(SLPlayItf_, SetPlayState, play, SL_PLAYSTATE_PLAYING);
    const auto got = [](std::uint32_t itf, std::size_t offset) {
        Method(itf, offset, {kOut});
        return g_guest->Get<std::uint32_t>(kOut);
    };
    std::string broke;
    if (!g_host.alive || g_heard != std::vector<std::string>{expected}) {
        broke = "the platform did not play the file";
    } else if ((g_host.loop != 0) != loop || g_host.level != level || g_host.events != SL_PLAYEVENT_HEADATEND) {
        broke = "the platform's player was not told the loop, the volume or the events";
    } else if (got(play, offsetof(SLPlayItf_, GetDuration)) != 4321 ||
               got(prefetch, offsetof(SLPrefetchStatusItf_, GetPrefetchStatus)) != SL_PREFETCHSTATUS_UNDERFLOW) {
        broke = "the guest does not see the platform's duration or prefetch status";
    } else {
        // The end of the file: the platform pauses the player and says so.
        g_host.state = SL_PLAYSTATE_PAUSED;
        g_host.on_play(&g_play, g_host.play_context, SL_PLAYEVENT_HEADATEND);
        if (got(play, offsetof(SLPlayItf_, GetPlayState)) != SL_PLAYSTATE_PAUSED) {
            broke = "a sound that ended still plays for the guest";
        } else if (!RunOneCallback() || g_ran.back() != std::make_pair(play, 0xBEEu) || g_event != SL_PLAYEVENT_HEADATEND) {
            broke = "the guest did not hear of the end";
        }
    }
    const int kept = g_host.file.fd;
    SL(SLObjectItf_, Destroy, object, );
    if (broke.empty() && (g_host.alive || ::fcntl(kept, F_GETFD) != -1)) broke = "Destroy left the player or its descriptor";
    return broke.empty() ? "" : broke + (by_path ? " (by path)" : " (by descriptor)");
}

}  // namespace

int main() {
    media::Guest guest;
    g_guest = &guest;
    armbat::RegisterOpenslesFunctions(guest.Registry());
    guest.Callback("test.queue", [](armbat::HleCall& call) {
        g_ran.emplace_back(call.Arg(0), call.Arg(1));
        g_event = call.Arg(2);
    });
    if (!guest.Ready()) {
        std::puts("FAIL media_opensles: no guest");
        return 1;
    }
    // The product starts its callback thread when there is none: this one has
    // already ended, so the queue is left for RunOneCallback.
    armbat::g_callback_thread = std::thread([] {});

    const std::vector<Op> basic = {Op::kEnqueue, Op::kEnqueue, Op::kPlayOne, Op::kPlayOne, Op::kSetState, Op::kRunCallback, Op::kGetState};
    const auto with = [&basic](std::initializer_list<Op> more) {
        std::vector<Op> ops = basic;
        ops.insert(ops.end(), more);
        return ops;
    };
    prop::Check("opensles: every buffer plays once, in order, and gives one callback", 1500,
                [&](Random& random) { return QueueProperty(random, basic, {}); });
    prop::Check("opensles: a getter writes its value and nothing beside it", 600, GetterProperty);
    prop::Check("opensles: what Clear drops never plays", 800,
                [&](Random& random) { return QueueProperty(random, with({Op::kClear}), {}); });
    prop::Check("opensles: a full queue says so", 800,
                [&](Random& random) { return QueueProperty(random, basic, {.overfill = true}); });
    prop::Check("opensles: GetState's index counts the buffers played", 800,
                [&](Random& random) { return QueueProperty(random, with({Op::kGetState}), {.index = true}); });
    prop::Check("opensles: no callback runs after Destroy", 800,
                [&](Random& random) { return QueueProperty(random, basic, {.destroy = true}); });
    prop::Check("opensles: the device plays at the guest's volume", 800,
                [&](Random& random) { return QueueProperty(random, with({Op::kVolume, Op::kMute}), {}); });

    prop::Check("opensles: a player of a file is the platform's player of that file", 200, FileProperty);

    armbat::MediaStopGuestCallThread();
    return prop::Finish();
}
#endif
