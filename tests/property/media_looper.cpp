// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// Loopers (guest_android.cpp): a wait answers what a device's looper may answer
// at that moment, and nothing else. The input queue and the sensor queues are
// sources of a looper, so their rules are here too. No wait sleeps: the test
// decides what happens during it.
#if !__has_include(<android/looper.h>)
#include <cstdio>
int main() {
    std::puts("SKIP media_looper: no NDK headers");
    return 0;
}
#else
#define MEDIA_OWN_LOOPER
#include "media_android.h"

#include <fcntl.h>
#include <unistd.h>

#include <algorithm>
#include <deque>
#include <vector>

#include "property.h"

using prop::Random;

namespace {

constexpr std::uint32_t kOut = media::Guest::kCells;
constexpr std::uint32_t kEvents = media::Guest::kCells + 0x1000;
constexpr std::int32_t kWake = -1, kCallback = -2, kTimeout = -3;  // android/looper.h

media::Guest* g_guest = nullptr;

// ---- the platform's looper of a pumped thread, and of the sensor thread --------

struct HostLooper {
    int fd = -1;
    ALooper_callbackFunc callback = nullptr;
    void* data = nullptr;
    int frames = 0;  // platform messages that wait
};
HostLooper g_pump;
int g_sensor_looper;
struct PlatformCall {
    std::string name;
    std::vector<std::int64_t> args;
    bool operator==(const PlatformCall&) const = default;
};
std::vector<PlatformCall> g_platform_calls;

}  // namespace

extern "C" {
ALooper* ALooper_prepare(int) { return reinterpret_cast<ALooper*>(&g_pump); }
void ALooper_acquire(ALooper*) {}
int ALooper_addFd(ALooper* looper, int fd, int, int, ALooper_callbackFunc callback, void* data) {
    auto* host = reinterpret_cast<HostLooper*>(looper);
    host->fd = fd;
    host->callback = callback;
    host->data = data;
    return 1;
}
int ALooper_pollOnce(int timeout, int*, int*, void**) {
    if (g_pump.frames > 0) {
        --g_pump.frames;
        return ALOOPER_POLL_CALLBACK;
    }
    pollfd wait{g_pump.fd, POLLIN, 0};
    const int ready = FakePoll(&wait, 1, timeout);
    if (ready < 0) return ALOOPER_POLL_WAKE;
    if (ready == 0) return ALOOPER_POLL_TIMEOUT;
    g_pump.callback(g_pump.fd, ALOOPER_EVENT_INPUT, g_pump.data);
    return ALOOPER_POLL_CALLBACK;
}
}

namespace {

// ---- a case of loopers -------------------------------------------------------------

struct Source {
    int fd = -1;    // what the guest registers
    int peer = -1;  // the other end
    bool writes = false;
    std::uint32_t bytes = 0;
    bool registered = false;
    std::uint32_t looper = 0;
    std::uint32_t ident = 0;
    std::uint32_t asked = 0;
    bool callback = false;
    std::uint32_t data = 0;
    bool drains = true;  // the callback reads what woke it
    bool keep = true;    // the callback's answer

    std::uint32_t Bits() const {
        std::uint32_t bits = 0;
        if (!writes && bytes > 0) bits |= asked & ALOOPER_EVENT_INPUT;
        if (writes) bits |= asked & ALOOPER_EVENT_OUTPUT;
        if (peer < 0) bits |= writes ? ALOOPER_EVENT_ERROR : ALOOPER_EVENT_HANGUP;
        return bits;
    }
    void Fill() {
        if (writes || peer < 0) return;
        const char byte = 1;
        if (::write(peer, &byte, 1) == 1) ++bytes;
    }
    void Drain() {
        char buffer[64];
        while (bytes > 0) {
            const ssize_t got = ::read(fd, buffer, std::min<std::size_t>(sizeof(buffer), bytes));
            if (got <= 0) break;
            bytes -= static_cast<std::uint32_t>(got);
        }
    }
};

struct Ran {
    std::uint32_t fd, events, data;
};

std::vector<Source> g_sources;
std::vector<Ran> g_ran;
std::string g_callback_broke;

void GuestLooperCallback(armbat::HleCall& call) {
    const Ran ran{call.Arg(0), call.Arg(1), call.Arg(2)};
    g_ran.push_back(ran);
    call.Return(1);
    for (Source& source : g_sources) {
        if (static_cast<std::uint32_t>(source.fd) != ran.fd) continue;
        if (!source.registered || !source.callback) {
            g_callback_broke = "a callback ran for a source that was not there";
        } else if (ran.data != source.data || ran.events != source.Bits()) {
            g_callback_broke = "the callback got events " + std::to_string(ran.events) + ", the source has " + std::to_string(source.Bits());
        }
        if (source.drains) source.Drain();
        if (!source.keep) source.registered = false;
        call.Return(source.keep ? 1 : 0);
        return;
    }
    g_callback_broke = "a callback got a descriptor nobody added";
}

// Two loopers, each the thread's own in turn.
struct Loopers {
    std::uint32_t handle[2] = {};
    armbat::Looper* record[2] = {};
    bool wake[2] = {};  // a wake nobody answered yet
    int current = 0;

    explicit Loopers(bool pumped) {
        g_pump = HostLooper{};
        for (int i = 0; i < 2; ++i) {
            armbat::g_thread_looper = nullptr;
            handle[i] = g_guest->Call("ALooper_prepare", {0});
            record[i] = armbat::g_thread_looper;
        }
        Switch(0);
        if (pumped) armbat::PumpThreadLooperOnHost();
    }
    ~Loopers() {
        for (Source& source : g_sources) {
            ::close(source.fd);
            if (source.peer >= 0) ::close(source.peer);
        }
        g_sources.clear();
        for (armbat::Looper* looper : record) {
            ::close(looper->wake_read);
            ::close(looper->wake_write);
            if (looper->pump_epoll >= 0) ::close(looper->pump_epoll);
        }
        armbat::Loopers().by_handle.clear();
        armbat::g_thread_looper = nullptr;
        media::Waiting() = media::Waits{};
    }
    void Switch(int to) {
        current = to;
        armbat::g_thread_looper = record[to];
    }
    std::uint32_t Mine() const { return static_cast<std::uint32_t>(current); }
};

Source NewSource(bool writes) {
    int fds[2];
    if (::pipe(fds) != 0) return Source{};
    ::fcntl(fds[0], F_SETFL, O_NONBLOCK);
    ::fcntl(fds[1], F_SETFL, O_NONBLOCK);
    Source source;
    source.writes = writes;
    source.fd = writes ? fds[1] : fds[0];
    source.peer = writes ? fds[0] : fds[1];
    return source;
}

void Register(Loopers& loopers, Source& source, std::uint32_t looper, std::uint32_t value, bool callback) {
    source.registered = true;
    source.looper = looper;
    source.ident = 1 + value % 200;
    source.asked = value % 5 == 0 ? static_cast<std::uint32_t>(ALOOPER_EVENT_INPUT | ALOOPER_EVENT_OUTPUT)
                                  : static_cast<std::uint32_t>(source.writes ? ALOOPER_EVENT_OUTPUT : ALOOPER_EVENT_INPUT);
    source.callback = callback;
    source.data = 0xD0000000u | (value & 0xFFFF);
    g_guest->Call("ALooper_addFd", {loopers.handle[looper], static_cast<std::uint32_t>(source.fd), source.ident, source.asked,
                                    callback ? g_guest->Address("test.looper") : 0, source.data});
}

enum class Op { kAdd, kAddCallback, kRemove, kFill, kDrain, kCloseOther, kWake, kSwitch, kPollOnce, kPollAll };
const char* const kOpNames[] = {"add", "add callback", "remove", "fill", "drain", "close peer", "wake", "switch", "pollOnce", "pollAll"};
struct Step {
    Op op;
    std::uint32_t value;
};
struct Rules {
    bool one_shot = false;  // some callbacks answer 0: they are gone after it
    bool long_all = false;  // pollAll with a wait
    bool unknown = false;   // removeFd of what was not added
    bool outs = false;      // pollAll's out parameters after a callback
};

// One poll, judged by the state just before it. `later`: what happens while the
// thread sleeps (the source to fill, or none).
std::string Poll(Loopers& loopers, bool all, std::int32_t timeout, int later, bool outs = true) {
    media::Waits& waits = media::Waiting();
    waits.stuck = false;
    bool slept_out = false;
    waits.later = [&](int) {
        if (later >= 0) {
            Source& source = g_sources[static_cast<std::size_t>(later)];
            later = -1;
            source.Fill();
            return true;
        }
        slept_out = true;
        return false;
    };
    g_ran.clear();
    g_callback_broke.clear();
    constexpr std::uint32_t kPoison = 0xBADBAD00u;
    for (std::uint32_t i = 0; i < 3; ++i) g_guest->Put(kOut + i * 4, kPoison + i);
    const int frames = g_pump.frames;
    const auto answer = static_cast<std::int32_t>(g_guest->Call(all ? "ALooper_pollAll" : "ALooper_pollOnce",
                                                               {static_cast<std::uint32_t>(timeout), kOut, kOut + 4, kOut + 8}));
    if (!g_callback_broke.empty()) return g_callback_broke;
    const std::uint32_t mine = loopers.Mine();
    if (answer == kWake) {
        const bool was = loopers.wake[mine];
        loopers.wake[mine] = false;
        return was || waits.stuck ? "" : "answered a wake nobody sent";
    }
    if (answer == kCallback) {
        if (all) return "pollAll answered POLL_CALLBACK";
        return !g_ran.empty() || g_pump.frames < frames ? "" : "answered a callback, none ran";
    }
    if (answer == kTimeout) {
        for (const Source& source : g_sources) {
            if (source.registered && source.looper == mine && source.Bits() != 0) return "timed out beside a ready source";
        }
        if (loopers.wake[mine]) return "timed out on a wake";
        if (g_pump.frames > 0) return "timed out while a frame of the platform waits";  // a choreographer thread hung
        if (timeout != 0 && !slept_out) return "timed out before the wait was over";
        return timeout < 0 ? "a wait without an end timed out" : "";
    }
    if (!outs && all && !g_ran.empty()) return "";
    const auto fd = g_guest->Get<std::uint32_t>(kOut);
    for (const Source& source : g_sources) {
        if (!source.registered || source.looper != mine || static_cast<std::uint32_t>(source.fd) != fd) continue;
        if (source.callback) return "answered an ident for a source with a callback";
        if (static_cast<std::uint32_t>(answer) != source.ident) return "answered ident " + std::to_string(answer) + ", the source has " + std::to_string(source.ident);
        if (source.Bits() == 0) return "answered a source that is not ready";
        if (g_guest->Get<std::uint32_t>(kOut + 4) != source.Bits()) {
            return "events " + std::to_string(g_guest->Get<std::uint32_t>(kOut + 4)) + ", the source has " + std::to_string(source.Bits());
        }
        return g_guest->Get<std::uint32_t>(kOut + 8) == source.data ? "" : "the source's data is lost";
    }
    return "answered " + std::to_string(answer) + " with descriptor " + std::to_string(fd) + ", which this looper has not";
}

std::string Replay(bool pumped, const Rules& rules, const std::vector<Step>& steps) {
    Loopers loopers(pumped);
    for (int i = 0; i < 5; ++i) g_sources.push_back(NewSource(i % 3 == 2));
    for (std::size_t at = 0; at < steps.size(); ++at) {
        const auto [op, value] = steps[at];
        Source& source = g_sources[value % g_sources.size()];
        const std::uint32_t mine = loopers.Mine();
        std::string broke;
        switch (op) {
            case Op::kAdd:
            case Op::kAddCallback: {
                // A descriptor belongs to one looper at a time here.
                const std::uint32_t looper = source.registered ? source.looper : (value >> 4) % 2;
                source.keep = !rules.one_shot || (value >> 5) % 2 == 0;
                source.drains = true;
                // An undrained source is always ready, and its callback always
                // runs: pollAll never ends on it, on a device too.
                Register(loopers, source, looper, value, op == Op::kAddCallback && !source.writes && source.peer >= 0);
                break;
            }
            case Op::kRemove: {
                if (!source.registered && !rules.unknown) break;
                const std::uint32_t looper = source.registered ? source.looper : mine;
                const std::uint32_t expected = source.registered ? 1 : 0;
                const std::uint32_t result = g_guest->Call("ALooper_removeFd", {loopers.handle[looper], static_cast<std::uint32_t>(source.fd)});
                source.registered = false;
                if (result != expected) broke = "removeFd answered " + std::to_string(static_cast<std::int32_t>(result)) + ", a device answers " + std::to_string(expected);
                break;
            }
            case Op::kFill:
                source.Fill();
                break;
            case Op::kDrain:
                source.Drain();
                break;
            case Op::kCloseOther:
                if (source.peer >= 0 && !source.callback) {
                    ::close(source.peer);
                    source.peer = -1;
                }
                break;
            case Op::kWake: {
                const std::uint32_t looper = (value >> 4) % 2;
                g_guest->Call("ALooper_wake", {loopers.handle[looper]});
                loopers.wake[looper] = true;
                break;
            }
            case Op::kSwitch:
                if (!pumped) loopers.Switch(1 - loopers.current);
                if (pumped) ++g_pump.frames;
                break;
            case Op::kPollOnce:
            case Op::kPollAll: {
                const std::int32_t waits[] = {0, 0, 1000, -1};
                const std::int32_t timeout = op == Op::kPollAll && !rules.long_all ? 0 : waits[(value >> 6) % 4];
                broke = Poll(loopers, op == Op::kPollAll, timeout, (value >> 8) % 2 == 0 ? static_cast<int>(value % g_sources.size()) : -1,
                             rules.outs);
                break;
            }
        }
        if (!broke.empty()) return "step " + std::to_string(at + 1) + " (" + kOpNames[static_cast<int>(op)] + "): " + broke;
    }
    return "";
}

std::string LooperProperty(Random& random, const Rules& rules) {
    static const std::vector<Op> ops = {Op::kAdd, Op::kAdd, Op::kAddCallback, Op::kRemove, Op::kFill, Op::kFill, Op::kDrain, Op::kCloseOther,
                                        Op::kWake, Op::kSwitch, Op::kPollOnce, Op::kPollOnce, Op::kPollOnce, Op::kPollOnce, Op::kPollAll};
    const bool pumped = random.Chance(30);
    std::vector<Step> steps;
    const std::uint32_t count = 5 + random.Below(40);
    for (std::uint32_t i = 0; i < count; ++i) steps.push_back({random.Pick(ops), static_cast<std::uint32_t>(random.Next() >> 40)});
    if (Replay(pumped, rules, steps).empty()) return "";
    steps = prop::Shrink(steps, [&](const std::vector<Step>& fewer) { return !Replay(pumped, rules, fewer).empty(); });
    std::string text = Replay(pumped, rules, steps) + (pumped ? "; pumped" : "") + "; steps:";
    for (const Step& step : steps) text += std::string(" ") + kOpNames[static_cast<int>(step.op)] + "(" + std::to_string(step.value) + ")";
    return text;
}

// Ready sources take turns: with n of them, none waits longer than a round.
std::string TurnsProperty(Random& random) {
    Loopers loopers(false);
    const std::uint32_t count = 2 + random.Below(4);
    for (std::uint32_t i = 0; i < count; ++i) {
        g_sources.push_back(NewSource(false));
        g_sources.back().drains = false;
        Register(loopers, g_sources.back(), 0, i + 1, random.Chance(30));
        g_sources.back().Fill();
    }
    std::vector<bool> served(count);
    for (std::uint32_t round = 0; round < 2 * count; ++round) {
        const std::string broke = Poll(loopers, false, 0, -1);
        if (!broke.empty()) return broke;
        for (std::uint32_t i = 0; i < count; ++i) {
            const auto fd = static_cast<std::uint32_t>(g_sources[i].fd);
            if (g_guest->Get<std::uint32_t>(kOut) == fd) served[i] = true;
            for (const Ran& ran : g_ran) {
                if (ran.fd == fd) served[i] = true;
            }
        }
    }
    for (std::uint32_t i = 0; i < count; ++i) {
        if (!served[i]) {
            return "source " + std::to_string(i + 1) + " of " + std::to_string(count) + " ready ones was not answered in " +
                   std::to_string(2 * count) + " polls";
        }
    }
    return "";
}

// ---- the input queue ------------------------------------------------------------------

// One queue has one reader. Every event is read once, in order, by the looper of
// the last attach, and no other looper hears of it.
std::string InputQueueProperty(Random& random) {
    Loopers loopers(false);
    armbat::GuestInputQueue& queue = armbat::GuestInputQueue::Instance();
    int owner = -1;
    std::uint32_t ident = 0;
    std::uint32_t serial = 0;
    std::deque<std::uint32_t> waiting;
    std::string broke;
    const std::uint32_t count = 10 + random.Below(60);
    for (std::uint32_t step = 0; step < count && broke.empty(); ++step) {
        switch (random.Below(6)) {
            case 0: {  // attach, to a named looper or (0) to the thread's own
                const bool named = random.Chance(70);
                const int to = named ? static_cast<int>(random.Below(2)) : loopers.current;
                ident = 1 + random.Below(100);
                g_guest->Call("AInputQueue_attachLooper", {1, named ? loopers.handle[to] : 0, ident, 0, 0x77});
                owner = to;
                break;
            }
            case 1:
                if (random.Chance(20)) {
                    g_guest->Call("AInputQueue_detachLooper", {1});
                    owner = -1;
                    waiting.clear();
                }
                break;
            case 2:
            case 3: {
                armbat::InputEvent event;
                event.device_id = static_cast<std::int32_t>(++serial);
                event.pointers.resize(1);
                const bool taken = queue.Push(event);
                if (taken != (owner >= 0)) broke = taken ? "an event went to a queue nobody reads" : "the queue refused an event";
                if (taken) waiting.push_back(serial);
                break;
            }
            case 4: {
                loopers.Switch(static_cast<int>(random.Below(2)));
                const auto answer = static_cast<std::int32_t>(g_guest->Call("ALooper_pollOnce", {0, kOut, kOut + 4, kOut + 8}));
                const std::int32_t expected = loopers.current == owner && !waiting.empty() ? static_cast<std::int32_t>(ident) : kTimeout;
                if (answer != expected) {
                    broke = "a poll answered " + std::to_string(answer) + ", expected " + std::to_string(expected) + " with " +
                            std::to_string(waiting.size()) + " events waiting";
                }
                break;
            }
            default: {
                if (g_guest->Call("AInputQueue_hasEvents", {1}) != (waiting.empty() ? 0u : 1u)) {
                    broke = "hasEvents is wrong with " + std::to_string(waiting.size()) + " waiting";
                    break;
                }
                const auto answer = static_cast<std::int32_t>(g_guest->Call("AInputQueue_getEvent", {1, kOut}));
                if ((answer >= 0) != !waiting.empty()) {
                    broke = "getEvent answered " + std::to_string(answer) + " with " + std::to_string(waiting.size()) + " waiting";
                } else if (answer >= 0) {
                    const auto event = g_guest->Get<std::uint32_t>(kOut);
                    const std::uint32_t got = g_guest->Call("AInputEvent_getDeviceId", {event});
                    if (got != waiting.front()) broke = "event " + std::to_string(got) + " came, " + std::to_string(waiting.front()) + " was next";
                    waiting.pop_front();
                    g_guest->Call("AInputQueue_finishEvent", {1, event, 1});
                }
                break;
            }
        }
    }
    g_guest->Call("AInputQueue_detachLooper", {1});
    return broke;
}

// ---- a thread whose looper is the platform's --------------------------------------------

int g_ui[2];
ALooper* g_for_thread = nullptr;
ALooper* PlatformForThread() { return g_for_thread; }
ALooper_callbackFunc g_added = nullptr;
void* g_added_data = nullptr;
int PlatformAddFd(ALooper* looper, int fd, int ident, int events, ALooper_callbackFunc callback, void* data) {
    if (looper == reinterpret_cast<ALooper*>(&g_sensor_looper)) return 1;
    g_added = callback;
    g_added_data = data;
    g_platform_calls.push_back({"add", {looper == g_for_thread, fd, ident, events, callback != nullptr}});
    return 1;
}
int PlatformRemoveFd(ALooper* looper, int fd) {
    g_platform_calls.push_back({"remove", {looper == g_for_thread, fd}});
    return 1;
}
void PlatformWake(ALooper* looper) { g_platform_calls.push_back({"wake", {looper == g_for_thread}}); }

// A thread without a guest looper answers its platform one, the same each time,
// and what the guest does to it reaches the platform as it was asked.
std::string PlatformLooperProperty(Random& random) {
    armbat::g_thread_looper = nullptr;
    std::string broke;
    std::uint32_t handles[2] = {};
    const std::uint32_t count = 3 + random.Below(12);
    for (std::uint32_t step = 0; step < count && broke.empty(); ++step) {
        const std::uint32_t which = random.Below(3);
        g_for_thread = which < 2 ? reinterpret_cast<ALooper*>(&g_ui[which]) : nullptr;
        const std::uint32_t handle = g_guest->Call("ALooper_forThread", {0});
        if (which == 2) {
            if (handle != 0) broke = "a thread with no looper answered " + std::to_string(handle);
            continue;
        }
        if (handle == 0 || (handles[which] != 0 && handles[which] != handle) || handle == handles[1 - which]) {
            broke = "platform looper " + std::to_string(which) + " answered " + std::to_string(handle) + " after " +
                    std::to_string(handles[which]) + "; the other is " + std::to_string(handles[1 - which]);
            continue;
        }
        handles[which] = handle;
        const std::uint32_t fd = random.Below(1000), ident = random.Below(50), events = 1 + random.Below(3);
        const bool callback = random.Chance(50);
        g_platform_calls.clear();
        std::vector<PlatformCall> expected;
        switch (random.Below(3)) {
            case 0: {
                const std::uint32_t data = static_cast<std::uint32_t>(random.Next());
                const std::uint32_t entry = 0x1000 + random.Below(100) * 4;
                g_guest->Call("ALooper_addFd", {handle, fd, ident, events, callback ? entry : 0u, data});
                expected = {{"add", {1, fd, ident, events, callback}}};
                if (g_added == nullptr) break;
                // The platform calls back on that thread: the guest function runs
                // with its own arguments, and its answer keeps or drops the source.
                armbat::FakeJniBridge bridge;
                std::vector<std::uint32_t> got;
                const std::uint32_t keep = random.Below(2);
                bridge.call = [&](std::uint32_t function, const std::vector<std::uint32_t>& args) {
                    got = args;
                    got.push_back(function);
                    return keep;
                };
                armbat::FakeBridge() = &bridge;
                const int answer = g_added(static_cast<int>(fd), 1, g_added_data);
                armbat::FakeBridge() = nullptr;
                if (got != std::vector<std::uint32_t>{fd, 1, data, entry} || answer != static_cast<int>(keep)) broke = "the guest's callback did not get what it registered";
                break;
            }
            case 1:
                g_guest->Call("ALooper_removeFd", {handle, fd});
                expected = {{"remove", {1, fd}}};
                break;
            default:
                g_guest->Call("ALooper_wake", {handle});
                expected = {{"wake", {1}}};
                break;
        }
        if (broke.empty() && g_platform_calls != expected) broke = "the platform was not asked to " + expected[0].name + " what the guest named";
    }
    armbat::Loopers().by_handle.clear();
    return broke;
}

// ---- sensors ------------------------------------------------------------------------------

int g_manager;
struct HostSensorQueue {
    std::deque<ASensorEvent> events;
    ALooper_callbackFunc callback = nullptr;
    void* data = nullptr;
};
HostSensorQueue g_host_sensors;

ASensorManager* SensorInstance() { return reinterpret_cast<ASensorManager*>(&g_manager); }
ASensorEventQueue* CreateSensorQueue(ASensorManager*, ALooper*, int, ALooper_callbackFunc callback, void* data) {
    g_host_sensors = HostSensorQueue{{}, callback, data};
    return reinterpret_cast<ASensorEventQueue*>(&g_host_sensors);
}
ssize_t TakeSensorEvents(ASensorEventQueue*, ASensorEvent* out, std::size_t count) {
    std::size_t taken = 0;
    for (; taken < count && !g_host_sensors.events.empty(); ++taken) {
        out[taken] = g_host_sensors.events.front();
        g_host_sensors.events.pop_front();
    }
    return static_cast<ssize_t>(taken);
}
ALooper* SensorThreadLooper(int) { return reinterpret_cast<ALooper*>(&g_sensor_looper); }
int SensorThreadSleeps(int, int*, int*, void**) { return ::pause(); }

// The guest's looper is ready exactly while its sensor queue holds events, and
// they come out whole, once and in order (the oldest go past 256 waiting).
std::string SensorProperty(Random& random) {
    Loopers loopers(false);
    const std::uint32_t manager = g_guest->Call("ASensorManager_getInstance", {});
    const std::uint32_t ident = 1 + random.Below(100);
    const std::uint32_t queue = g_guest->Call("ASensorManager_createEventQueue", {manager, loopers.handle[0], ident, 0, 0x99});
    if (queue == 0) return "no sensor queue";
    std::deque<std::string> waiting;
    std::string broke;
    const std::uint32_t count = 5 + random.Below(40);
    for (std::uint32_t step = 0; step < count && broke.empty(); ++step) {
        switch (random.Below(3)) {
            case 0: {
                const std::uint32_t more = random.Chance(5) ? 200 + random.Below(200) : random.Below(40);
                for (std::uint32_t i = 0; i < more; ++i) {
                    ASensorEvent event;
                    std::string bytes;
                    for (std::size_t b = 0; b < sizeof(event); ++b) bytes.push_back(static_cast<char>(random.Next() >> 56));
                    std::memcpy(&event, bytes.data(), sizeof(event));
                    g_host_sensors.events.push_back(event);
                    waiting.push_back(bytes);
                    if (waiting.size() > 256) waiting.pop_front();
                }
                g_host_sensors.callback(0, ALOOPER_EVENT_INPUT, g_host_sensors.data);
                break;
            }
            case 1: {
                const auto answer = static_cast<std::int32_t>(g_guest->Call("ALooper_pollOnce", {0, kOut, kOut + 4, kOut + 8}));
                const std::int32_t expected = waiting.empty() ? kTimeout : static_cast<std::int32_t>(ident);
                if (answer != expected) broke = "a poll answered " + std::to_string(answer) + " with " + std::to_string(waiting.size()) + " sensor events waiting";
                if (g_guest->Call("ASensorEventQueue_hasEvents", {queue}) != (waiting.empty() ? 0u : 1u)) broke = "hasEvents is wrong";
                break;
            }
            default: {
                const std::uint32_t wanted = 1 + random.Below(random.Chance(20) ? 400 : 20);
                const std::uint32_t got = g_guest->Call("ASensorEventQueue_getEvents", {queue, kEvents, wanted});
                const std::uint32_t expected = waiting.empty() ? static_cast<std::uint32_t>(-EAGAIN)
                                                               : static_cast<std::uint32_t>(std::min<std::size_t>(wanted, waiting.size()));
                if (got != expected) {
                    broke = "getEvents(" + std::to_string(wanted) + ") answered " + std::to_string(static_cast<std::int32_t>(got)) + ", expected " +
                            std::to_string(static_cast<std::int32_t>(expected));
                    break;
                }
                for (std::uint32_t i = 0; !waiting.empty() && i < got && broke.empty(); ++i) {
                    if (std::memcmp(g_guest->Arena().Ptr(kEvents + i * 104), waiting.front().data(), 104) != 0) broke = "sensor event " + std::to_string(i) + " is not the next one";
                    waiting.pop_front();
                }
                break;
            }
        }
    }
    auto* record = armbat::SensorQueueForHandle(queue);
    g_guest->Call("ASensorManager_destroyEventQueue", {manager, queue});
    // Late events of a destroyed queue go nowhere.
    g_host_sensors.events.push_back(ASensorEvent{});
    g_host_sensors.callback(0, ALOOPER_EVENT_INPUT, g_host_sensors.data);
    const auto after = static_cast<std::int32_t>(g_guest->Call("ALooper_pollOnce", {0, kOut, kOut + 4, kOut + 8}));
    if (broke.empty() && after != kTimeout) broke = "a destroyed sensor queue still wakes the looper";
    ::close(record->read_fd);
    ::close(record->write_fd);
    return broke;
}

}  // namespace

int main() {
    media::Provide("ALooper_forThread", PlatformForThread);
    media::Provide("ALooper_addFd", PlatformAddFd);
    media::Provide("ALooper_removeFd", PlatformRemoveFd);
    media::Provide("ALooper_wake", PlatformWake);
    media::Provide("ALooper_prepare", SensorThreadLooper);
    media::Provide("ALooper_pollOnce", SensorThreadSleeps);
    media::Provide("ASensorManager_getInstance", SensorInstance);
    media::Provide("ASensorManager_createEventQueue", CreateSensorQueue);
    media::Provide("ASensorEventQueue_getEvents", TakeSensorEvents);
    media::Guest guest;
    g_guest = &guest;
    armbat::MediaRegisterAndroidFunctions(guest.Registry());
    guest.Callback("test.looper", GuestLooperCallback);
    if (!guest.Ready()) {
        std::puts("FAIL media_looper: no guest");
        return 1;
    }

    prop::Check("looper: a poll answers a source that is ready, a wake that was sent, or the end of its wait", 400,
                [](Random& random) { return LooperProperty(random, {}); });
    prop::Check("input queue: one reader, every event once and in order", 300, InputQueueProperty);
    prop::Check("looper: a platform thread's looper is the platform's", 200, PlatformLooperProperty);
    prop::Check("sensors: the looper is ready while events wait, and they come out whole and in order", 200, SensorProperty);
    prop::Check("looper: a callback that answers 0 is not called again", 200,
                [](Random& random) { return LooperProperty(random, {.one_shot = true}); });
    prop::Check("looper: pollAll waits out its time after a callback", 300,
                [](Random& random) { return LooperProperty(random, {.long_all = true}); });
    prop::Check("looper: removeFd of a stranger answers 0", 200, [](Random& random) { return LooperProperty(random, {.unknown = true}); });
    prop::Check("looper: pollAll says which source it answers after a callback", 400,
                [](Random& random) { return LooperProperty(random, {.outs = true}); });
    prop::Check("looper: ready sources take turns", 200, TurnsProperty);
    return prop::Finish();
}
#endif
