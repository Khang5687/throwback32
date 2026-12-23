// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// The table of functions the runtime answers itself (runtime/src/hle/hle.cpp):
// a name finds the function registered for it last, whatever was called,
// replaced or unloaded before; the memory it hands out stays in its own part of
// the guest's address space; its history of calls is each thread's own. And the
// guest's output (LineLogSink, runtime/src/hle/guest_stdio.cpp) reaches the log
// line by line, however it was cut up.
#include "property.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include <pthread.h>
#include <unistd.h>

#include "armbat/a32_machine.h"
#include "armbat/guest_arena.h"
#include "armbat/guest_stdio.h"
#include "armbat/hle.h"
#include "armbat/log.h"

namespace {

constexpr std::uint32_t kTrap = 0x00F00000;
constexpr std::uint32_t kStubs = 0x01000000;
// The guest's heap begins here in the container (guest_container.cpp).
constexpr std::uint32_t kHeap = 0x02000000;
constexpr std::uint32_t kStack = 0x00800000;
constexpr std::uint32_t kStackSize = 0x00010000;
// A shim library's code and the names it passes.
constexpr std::uint32_t kLibrary = 0x00500000;
constexpr std::uint32_t kNames = 0x00510000;
constexpr std::uint32_t kNameSize = 32;
constexpr std::uint32_t kNameCount = 6000;

struct World {
    armbat::GuestArena arena{0x04000000};
    armbat::A32Machine machine{arena};
    std::unique_ptr<armbat::HleRegistry> registry =
        std::make_unique<armbat::HleRegistry>(machine, arena, kStubs);

    World() {
        const std::uint32_t halt = 0xEFFFFFFFu;
        // What a shim library exports for each name (tools/gen_platform_shims.py):
        // the name's address into r12, the trap, back to the caller.
        const std::uint32_t code[] = {0xE59FC004u,   // ldr r12, [pc, #4]
                                      0xEF00FFFEu,   // svc 0xFFFE
                                      0xE12FFF1Eu,   // bx lr
                                      0u};
        arena.Map(kTrap, 0x1000);
        arena.Map(kStack, kStackSize);
        arena.Map(kLibrary, 0x10000);
        arena.Map(kNames, (kNameCount * kNameSize + 0xFFF) & ~0xFFFu);
        std::memcpy(arena.Ptr(kTrap), &halt, sizeof halt);
        // The name's address is data here, so one trampoline serves every name.
        std::memcpy(arena.Ptr(kLibrary), code, sizeof code);
        machine.SetReturnTrap(kTrap);
    }
    std::uint32_t Call(std::uint32_t code, std::uint32_t argument) {
        machine.SetSp(kStack + kStackSize - 64);
        return machine.CallFunction(code, {argument});
    }
    std::uint32_t CallByName(std::uint32_t name_address, std::uint32_t argument) {
        std::memcpy(arena.Ptr(kLibrary + 12), &name_address, sizeof name_address);
        return Call(kLibrary, argument);
    }
};

World& TheWorld() {
    static World world;
    return world;
}

// --- names -----------------------------------------------------------------------

// What each name runs now: a function answers its own mark xor its argument.
struct NameModel {
    std::map<std::string, std::uint32_t> mark;           // of a function added itself
    std::map<std::string, std::string> alias;            // name to the one it follows
    std::map<std::uint32_t, std::string> at;             // the name a library holds at an address
    std::uint32_t next = 1;

    // The mark the name answers with now, or 0.
    std::uint32_t Of(std::string name) const {
        for (auto found = alias.find(name); found != alias.end(); found = alias.find(name)) {
            name = found->second;
        }
        const auto function = mark.find(name);
        return function == mark.end() ? 0 : function->second;
    }
};

std::string AnyName(prop::Random& random) {
    static const std::vector<std::string> kStems = {"gl", "egl", "AAsset_", "__android_log_", "vk", "strlen"};
    // Mostly a few, so that a name is replaced after an alias of it was made.
    return random.Pick(kStems) + std::to_string(random.Below(random.Chance(70) ? 2 : 60));
}

// One table's life: functions added, replaced and aliased while libraries are
// mapped, called, closed and replaced.
std::string NameFindsItsFunction(prop::Random& random) {
    World world;
    armbat::HleRegistry& registry = *world.registry;
    NameModel model;
    std::string error;
    registry.Add(armbat::kUnresolvedGlName, [](armbat::HleCall& call) { call.Return(0x47u); });
    if (!registry.Prepare(&error)) {
        return error;
    }
    for (int step = 0; step < 400; ++step) {
        const std::string name = AnyName(random);
        const std::string second = name + "_alias" + std::to_string(random.Below(3));
        const std::uint32_t change = random.Below(10);
        if (change == 0) {
            // One mark for each registration, so a stale one shows.
            const std::uint32_t mark = model.next++ << 8;
            registry.Add(name, [mark](armbat::HleCall& call) { call.Return(mark ^ call.Arg(0)); });
            model.mark[name] = mark;
        } else if (change == 1) {
            // A second name follows the first one, also when that one is
            // replaced later; an alias of nothing adds nothing.
            registry.AddAlias(second, name);
            if (model.mark.count(name) != 0) {
                model.alias[second] = name;
            }
        }

        // A library may be closed and another mapped in its place, so an
        // address holds another name than it did. Mostly a few addresses,
        // called often.
        const std::uint32_t address =
            kNames + kNameSize * (random.Chance(60) ? random.Below(12) : random.Below(kNameCount));
        auto held = model.at.find(address);
        if (held == model.at.end() || random.Chance(15)) {
            const std::string& now = random.Chance(30) ? second : name;
            std::memcpy(world.arena.Ptr(address), now.c_str(), now.size() + 1);
            held = model.at.insert_or_assign(address, now).first;
        }
        const std::string& called = held->second;
        const std::uint32_t argument = random.Below(200);
        const std::uint32_t mark = model.Of(called);
        // A call nobody implements answers zero, and a GL one goes to the
        // function that raises the GL error for it.
        const std::uint32_t want = mark != 0 ? mark ^ argument : called.compare(0, 2, "gl") == 0 ? 0x47u : 0u;
        const std::string where = "step " + std::to_string(step) + ", " + called;
        char text[200];
        if (const std::uint32_t got = world.CallByName(address, argument); got != want) {
            std::snprintf(text, sizeof text, "%s at 0x%x with %u answered 0x%x, not 0x%x", where.c_str(), address,
                          argument, got, want);
            return text;
        }
        // dlsym's way: a stub address for a name that is there, none for one
        // that is not, and the stub runs the same function.
        const std::uint32_t stub = registry.Resolve(called);
        if ((stub != 0) != (mark != 0)) {
            std::snprintf(text, sizeof text, "%s resolves to 0x%x, but its function is %s", where.c_str(), stub,
                          mark != 0 ? "there" : "missing");
            return text;
        }
        if (stub != 0 && random.Chance(30)) {
            registry.Prepare(&error);
            if (const std::uint32_t direct = world.Call(stub, argument); direct != want) {
                std::snprintf(text, sizeof text, "%s through its stub answered 0x%x, by name 0x%x", where.c_str(),
                              direct, want);
                return text;
            }
        }
    }
    return "";
}

// --- memory ---------------------------------------------------------------------

std::string DataBlocks(prop::Random& random) {
    World& world = TheWorld();
    armbat::HleRegistry registry(world.machine, world.arena, kStubs);
    std::map<std::uint32_t, std::uint32_t> live;
    char text[200];
    const bool fill = random.Chance(4);
    // Blocks of one size come and go, far more of them than there is room for:
    // the released ones are handed out again.
    const std::uint32_t churn = !fill && random.Chance(4) ? 0x20000 + random.Below(0x20000) : 0;
    const std::uint32_t steps = fill || churn != 0 ? 400 : 1 + random.Below(60);
    for (std::uint32_t step = 0; step < steps; ++step) {
        if (!live.empty() && random.Chance(fill ? 5 : 40)) {
            auto block = live.begin();
            std::advance(block, random.Below(static_cast<std::uint32_t>(live.size())));
            registry.ReleaseData(block->first);
            live.erase(block);
        } else {
            if (churn != 0 && live.size() == 20) {
                continue;
            }
            const std::uint32_t size = churn != 0        ? churn
                                       : fill            ? 0x8000 + random.Below(0x40000)
                                       : random.Chance(5) ? 0
                                                          : 1 + random.Below(9000);
            const std::uint32_t at = registry.AllocateData(size);
            if (at == 0) {
                if (!fill) {
                    return "no room for " + std::to_string(size) + " bytes after " + std::to_string(step) + " steps";
                }
                continue;
            }
            const std::uint64_t end = static_cast<std::uint64_t>(at) + std::max(size, 4u);
            const auto after = live.upper_bound(at);
            const bool overlap = (after != live.end() && end > after->first) ||
                                 (after != live.begin() && std::prev(after)->second > at);
            // The heap is another allocator's: a block in it is written by both.
            if (overlap || at % 16 != 0 || at < kStubs || end > kHeap || !world.arena.IsMapped(at, end - at)) {
                std::snprintf(text, sizeof text, "%u bytes at 0x%x to 0x%llx: %s", size, at,
                              static_cast<unsigned long long>(end),
                              overlap ? "inside a live block" : end > kHeap ? "in the guest's heap" : "misplaced");
                return text;
            }
            live.emplace(at, static_cast<std::uint32_t>(end));
        }
        // JNI code gives back an array at a pointer inside it: the block it is
        // in is found from any of its bytes, and none from outside one.
        const std::uint32_t probe =
            live.empty() || random.Chance(20)
                ? kStubs + 0x200000 + random.Below(0x40000)
                : std::next(live.begin(), random.Below(static_cast<std::uint32_t>(live.size())))->first +
                      random.Below(9000);
        std::uint32_t want = 0;
        std::uint32_t rounded_end = 0;
        if (const auto after = live.upper_bound(probe); after != live.begin()) {
            const auto block = std::prev(after);
            rounded_end = (block->second + 15) & ~15u;
            want = probe < block->second ? block->first : 0;
        }
        const std::uint32_t got = registry.LiveDataBase(probe);
        // The few bytes a size was rounded up by belong to the block too.
        if (got != want && !(want == 0 && got != 0 && probe < rounded_end)) {
            std::snprintf(text, sizeof text, "0x%x is in the block at 0x%x, LiveDataBase says 0x%x", probe, want, got);
            return text;
        }
    }
    return "";
}

// --- the history of calls -----------------------------------------------------------

std::vector<std::string> Newest(const std::vector<std::string>& calls, std::size_t count) {
    return {calls.end() - static_cast<std::ptrdiff_t>(std::min(count, calls.size())), calls.end()};
}

std::string Joined(const std::vector<std::string>& calls) {
    std::string out;
    for (const std::string& call : calls) {
        out += " " + call;
    }
    return out;
}

// A crash or hang report lists what each thread called last. One busy thread
// must not push out the others' calls, and a thread's tail is its newest calls.
std::string CallHistory(prop::Random& random) {
    World& world = TheWorld();
    armbat::HleRegistry registry(world.machine, world.arena, kStubs);
    struct Thread {
        std::vector<std::vector<std::uint32_t>> bursts;
        std::vector<std::string> made;
        int tid = 0;
    };
    std::vector<Thread> threads(1 + random.Below(3));
    for (Thread& thread : threads) {
        const std::uint32_t count = random.Chance(30) ? 200 + random.Below(700) : 1 + random.Below(40);
        std::vector<std::uint32_t> calls;
        for (std::uint32_t i = 0; i < count; ++i) {
            calls.push_back(random.Below(233));
        }
        thread.bursts.push_back(std::move(calls));
    }
    // One after another, or at once with a report being made meanwhile; what
    // each thread did is the same either way.
    const bool together = random.Chance(20);
    std::vector<std::thread> running;
    for (Thread& thread : threads) {
        running.emplace_back([&registry, &thread] {
            thread.tid = ::gettid();
            std::uint32_t pc = 0x1000;
            for (const std::uint32_t call : thread.bursts[0]) {
                registry.RecordJniCall(call, pc);
                char text[48];
                std::snprintf(text, sizeof text, "jni#%u@0x%08x", call, pc);
                thread.made.push_back(text);
                pc += 4;
            }
        });
        if (!together) {
            running.back().join();
        }
    }
    if (together) {
        for (int i = 0; i < 5; ++i) {
            (void)registry.ThreadTails(4);
            (void)registry.RecentFunctions();
        }
        for (std::thread& one : running) {
            one.join();
        }
    }
    for (const Thread& thread : threads) {
        const std::vector<std::string> got = registry.RecentFunctions(thread.tid);
        const std::size_t kept = std::min<std::size_t>(thread.made.size(), 100);
        if (got.size() < kept || got.size() > thread.made.size() || got != Newest(thread.made, got.size())) {
            return "thread of " + std::to_string(thread.made.size()) + " calls among " +
                   std::to_string(threads.size()) + " threads shows" + Joined(Newest(got, 4)) + " (" +
                   std::to_string(got.size()) + "), its last were" + Joined(Newest(thread.made, 4));
        }
    }
    const std::size_t per_thread = 1 + random.Below(6);
    const std::vector<std::string> tails = registry.ThreadTails(per_thread);
    const Thread& last = threads.back();
    std::vector<std::string> newest = Newest(last.made, per_thread);
    std::reverse(newest.begin(), newest.end());
    const std::string want = std::to_string(last.tid) + ":" + Joined(newest);
    if (!together && std::find(tails.begin(), tails.end(), want) == tails.end()) {
        return "the tails are" + Joined(tails) + ", without \"" + want + "\"";
    }
    return "";
}

// --- the guest's output ---------------------------------------------------------------

std::vector<std::string> g_records;

// Each record after the last "mark" one, as "O text" or "E text".
void TakeRecord(const char* line, std::size_t length) {
    std::string text(line, length);
    if (!text.empty() && text.back() == '\n') {
        text.pop_back();
    }
    const std::size_t thread = text.find(" property ");
    if (thread == std::string::npos) {
        return;
    }
    const std::string body = text.substr(thread + 12);
    if (text.find("/Mark ") != std::string::npos) {
        g_records.clear();
    } else if (text.find("I/Guest ") != std::string::npos) {
        g_records.push_back("O" + body);
    } else if (text.find("E/Guest ") != std::string::npos) {
        g_records.push_back("E" + body);
    }
}

std::string OutputLines(prop::Random& random) {
    const armbat::StdioWriteSink sink = armbat::LineLogSink();
    std::vector<std::string> lines[2];
    std::string stream[2];
    const std::uint32_t count = 1 + random.Below(12);
    for (std::uint32_t i = 0; i < count; ++i) {
        const std::uint32_t which = random.Below(2);
        std::string line;
        // The dynamic linker logs its warnings itself and writes a copy to stderr.
        if (random.Chance(25)) {
            line = "WARNING: linker: ";
        }
        const std::uint32_t length = random.Chance(10) ? 1000 + random.Below(400) : random.Below(80);
        for (std::uint32_t at = 0; at < length; ++at) {
            line += static_cast<char>('!' + random.Below(94));
        }
        stream[which] += line + "\n";
        const bool copy = which == 1 && line.compare(0, 17, "WARNING: linker: ") == 0;
        if (!line.empty() && !copy) {
            lines[which].push_back(line);
        }
    }
    // The log drops records when its writer is a whole ring behind.
    armbat::LogFlush();
    LogWrite(armbat::LogLevel::Info, "Mark", "mark");
    std::size_t at[2] = {0, 0};
    std::string cuts;
    while (at[0] < stream[0].size() || at[1] < stream[1].size()) {
        const std::uint32_t which = at[0] >= stream[0].size() ? 1 : at[1] >= stream[1].size() ? 0 : random.Below(2);
        const std::size_t size = std::min<std::size_t>(1 + random.Below(random.Chance(50) ? 8 : 600),
                                                       stream[which].size() - at[which]);
        sink(which == 1 ? 2 : 1, std::string_view(stream[which]).substr(at[which], size));
        at[which] += size;
        cuts += " " + std::to_string(size);
    }
    g_records.clear();
    armbat::LogLastLines(400, TakeRecord);
    for (std::uint32_t which = 0; which < 2; ++which) {
        std::vector<std::string> got;
        for (const std::string& record : g_records) {
            if (record[0] == (which == 1 ? 'E' : 'O')) {
                got.push_back(record.substr(1));
            }
        }
        std::size_t next = 0;
        for (const std::string& line : lines[which]) {
            // One record a line; a line too long for one is cut, not lost.
            std::string record = next < got.size() ? got[next++] : "";
            while (line.size() > 800 && record.size() < line.size() && next < got.size()) {
                record += got[next++];
            }
            if (record != line) {
                return std::string(which == 1 ? "stderr" : "stdout") + " line \"" + line.substr(0, 60) + "\" (" +
                       std::to_string(line.size()) + ") came out as \"" + record.substr(0, 60) + "\" (" +
                       std::to_string(record.size()) + "), written in pieces of" + cuts.substr(0, 80);
            }
        }
        if (next != got.size()) {
            return "a record nobody wrote: \"" + got[next].substr(0, 80) + "\"";
        }
    }
    return "";
}

}  // namespace

int main(int argc, char** argv) {
    prop::Check("a name finds its function", 60, NameFindsItsFunction);
    prop::Check("memory for the guest", 2000, DataBlocks);
    prop::Check("each thread's last calls", 200, CallHistory);

    const std::string folder = argc > 1 ? argv[1] : std::string("/tmp/tb32-libc-table.") + std::to_string(::getpid());
    pthread_setname_np(pthread_self(), "property");
    if (!armbat::LogStart(folder + "/libc-table-log")) {
        std::printf("FAIL no log in %s\n", folder.c_str());
        return 1;
    }
    armbat::LogSetLevels(armbat::LogLevel::Info, armbat::LogLevel::Off);
    prop::Check("the guest's output, line by line", 1500, OutputLines);
    armbat::LogStop();
    return prop::Finish();
}
