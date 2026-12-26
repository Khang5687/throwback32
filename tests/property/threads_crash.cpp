// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// The crash record (runtime/src/runtime/crash_handler.cpp), read back. The test
// builds guest libraries and a stack, so it knows every frame before the
// record is written (9af89cb: a native crash left no record at all).
//   - registers, fault and thread are the ones of the crash, and the log's
//     newest lines follow;
//   - the frames are the pc, lr and the return addresses on the stack, each
//     with its library and offset, and no other word of the stack;
//   - a guest's touch behind the end of a shared file is the guest's death, any
//     other fatal host signal the runtime's own (71dcdc1), and the process ends
//     by that signal;
//   - reading a stack for its frames ends where the memory ends, also when
//     another thread takes it away in the middle of the reading (thread-churn
//     died of it once, at the exit of a detached thread).
// A process crashes once, so each case is a process of its own.
#include "property.h"

#include <array>
#include <cerrno>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <functional>
#include <pthread.h>
#include <sstream>
#include <string>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

#include "armbat/a32_machine.h"
#include "armbat/crash_handler.h"
#include "armbat/guest_arena.h"
#include "armbat/guest_modules.h"
#include "armbat/log.h"

namespace {

using armbat::A32Machine;
using armbat::GuestArena;
using armbat::GuestCrash;

constexpr std::uint32_t kPage = 0x1000;
constexpr std::uint32_t kStack = 0x40000000;
constexpr std::uint32_t kStackSize = 0x8000;

std::string g_folder;

std::string Hex(std::uint32_t value, const char* format) {
    char text[32];
    std::snprintf(text, sizeof text, format, value);
    return text;
}

// A name as the record writes it: one word.
std::string OneWord(std::string name) {
    for (char& c : name) {
        const bool plain = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                           std::string("._+-#:").find(c) != std::string::npos;
        c = plain ? c : '_';
    }
    return name;
}

std::string AnyName(prop::Random& random, std::uint32_t most) {
    static const std::string kLetters = "abcXYZ019._+-#: /(\xc3\xa9";
    std::string name(1 + random.Below(most), 'a');
    for (char& c : name) {
        c = kLetters[random.Below(static_cast<std::uint32_t>(kLetters.size()))];
    }
    return name;
}

struct Library {
    std::uint32_t start = 0;
    std::uint32_t end = 0;
    std::string name;
    std::vector<std::uint32_t> returns;   // addresses behind a call, Thumb ones odd
    std::vector<std::uint32_t> pointers;  // addresses behind something else
    std::string Frame(std::uint32_t address) const { return "frame " + name + "+" + Hex(address - start, "0x%x"); }
};

// A library as the guest's linker leaves it in memory.
Library Load(GuestArena& arena, prop::Random& random, std::uint32_t start, bool name_last) {
    const std::uint32_t pages = 3 + random.Below(12);
    const std::uint32_t size = pages * kPage;
    arena.Map(start, size);
    const auto put = [&](std::uint32_t at, std::uint32_t value) { std::memcpy(arena.Ptr(start + at), &value, 4); };
    // Two or three segments; the first one's address in the file may not be 0.
    const std::uint32_t base = random.Chance(70) ? 0 : kPage * random.Below(100);
    const std::uint32_t headers = 52 + 4 * random.Below(8);
    const std::uint32_t split = kPage * (1 + random.Below(pages - 1));
    const std::uint32_t dynamic = split + 0x100 + 8 * random.Below(32);
    put(0, 0x464c457f);
    put(28, headers);
    put(44, 4 | random.Word() << 16);
    const auto segment = [&](int index, std::uint32_t type, std::uint32_t at, std::uint32_t length) {
        const std::uint32_t header = headers + 32 * static_cast<std::uint32_t>(index);
        put(header, type);
        put(header + 8, base + at);
        put(header + 20, length);
    };
    segment(0, 6, headers, 128);
    segment(1, 1, 0, split);
    segment(2, 1, split, size - split);
    segment(3, 2, dynamic, 64);

    Library library;
    library.start = start;
    library.end = start + size;
    const bool named = random.Chance(85);
    const std::string name = "lib" + AnyName(random, 40) + ".so";
    library.name = named ? OneWord(name) : "library-at-" + Hex(start, "0x%x");
    // The string table; `name_last`: it may be the last thing in the library's memory.
    const std::uint32_t length = static_cast<std::uint32_t>(name.size()) + 1;
    const std::uint32_t strings = name_last && random.Chance(50) ? size - length - 1 : dynamic + 0x80 + random.Below(4);
    std::memcpy(arena.Ptr(start + strings + 1), name.c_str(), length);
    std::uint32_t entry = dynamic;
    const auto tag = [&](std::uint32_t which, std::uint32_t value) {
        put(entry, which);
        put(entry + 4, value);
        entry += 8;
    };
    tag(1, 0);
    if (named && random.Chance(50)) {
        tag(14, 1);
    }
    tag(5, base + strings);
    if (named && entry == dynamic + 16) {
        tag(14, 1);
    }
    tag(0, 0);

    // Code in the first segment, 32 bytes to a spot.
    for (int i = 0; i < 12; ++i) {
        const std::uint32_t spot = 0x200 + 0x20 * (static_cast<std::uint32_t>(i) * 8 + random.Below(8));
        const std::uint32_t half = 2 * random.Below(2);
        const std::uint32_t cond = random.Below(15) << 28;
        bool arm = true;
        const auto thumb = [&](std::uint32_t first, std::uint32_t second) {
            const std::uint16_t halves[2] = {static_cast<std::uint16_t>(first), static_cast<std::uint16_t>(second)};
            std::memcpy(arena.Ptr(start + spot + half), halves, 4);
            arm = false;
        };
        bool call = true;
        switch (random.Below(8)) {
        case 0: put(spot, cond | 0x0B000000 | (random.Word() & 0xffffff)); break;               // bl
        case 1: put(spot, 0xFA000000 | (random.Word() & 0x1ffffff)); break;                     // blx label
        case 2: put(spot, cond | 0x012FFF30 | random.Below(15)); break;                         // blx register
        case 3: thumb(0xF000 | random.Below(0x800), 0xD000 | (random.Word() & 0x2fff)); break;  // bl
        case 4: thumb(0xF000 | random.Below(0x800), 0xC000 | (random.Word() & 0x2ffe)); break;  // blx label
        case 5: thumb(0xBF00, 0x4780 | random.Below(15) << 3); break;                           // blx register
        case 6: put(spot, 0xE1A00000); call = false; break;
        default: thumb(0xBF00, 0xBF00); call = false; break;
        }
        (call ? library.returns : library.pointers).push_back(arm ? start + spot + 4 : start + spot + half + 5);
    }
    return library;
}

// The record of a crash in a child process, and how the child ended.
int InChild(const std::function<void(const std::string& path)>& body, std::string* record, std::string* said) {
    static int number = 0;
    const std::string path = g_folder + "/" + std::to_string(++number);
    int ends[2];
    if (::pipe(ends) != 0) {
        return -1;
    }
    const pid_t child = ::fork();
    if (child == 0) {
        ::close(ends[0]);
        ::dup2(ends[1], 3);
        const int nothing = ::open("/dev/null", O_WRONLY);
        ::dup2(nothing, 2);
        ::prctl(PR_SET_DUMPABLE, 0);  // no core: a core program on a pipe runs whatever the limit is
        body(path);
        ::_exit(0);
    }
    ::close(ends[1]);
    char part[4096];
    for (ssize_t got; (got = ::read(ends[0], part, sizeof part)) > 0;) {
        said->append(part, static_cast<std::size_t>(got));
    }
    ::close(ends[0]);
    int status = 0;
    ::waitpid(child, &status, 0);
    std::ostringstream text;
    text << std::ifstream(path).rdbuf();
    *record = text.str();
    ::unlink(path.c_str());
    std::filesystem::remove_all(path + ".logs");
    return status;
}

void Say(const std::string& line) { (void)!::write(3, (line + "\n").c_str(), line.size() + 1); }

std::vector<std::string> LinesOf(const std::string& text) {
    std::vector<std::string> lines;
    std::istringstream in(text);
    for (std::string line; std::getline(in, line);) {
        lines.push_back(line);
    }
    return lines;
}

std::string Compare(const std::string& record, const std::string& said) {
    std::vector<std::string> got = LinesOf(record);
    const std::vector<std::string> want = LinesOf(said);
    for (std::size_t i = 0; i < std::max(got.size(), want.size()); ++i) {
        const std::string mine = i < want.size() ? want[i] : "(nothing)";
        std::string line = i < got.size() ? got[i] : "(nothing)";
        // The one thing the test cannot know.
        if (mine == "time" && line.rfind("time ", 0) == 0 && line.size() == 18) {
            line = "time";
        }
        if (mine.rfind("host ", 0) == 0 && line.rfind("host ", 0) == 0) {
            line = mine == "host any" ? mine : "host at" + line.substr(line.rfind(' '));  // the pc is the host's
        }
        if (line != mine) {
            return "line " + std::to_string(i) + " is \"" + line + "\", not \"" + mine + "\"";
        }
    }
    return "";
}

// Names the thread, starts a log with some lines; the log's part of the record.
std::string LogLines(prop::Random& random, const std::string& path) {
    if (random.Chance(40)) {
        return "";
    }
    armbat::LogStart(path + ".logs", "crash");
    armbat::LogSetLevels(armbat::LogLevel::Info, armbat::LogLevel::Off);
    const std::uint32_t lines = random.Below(random.Chance(20) ? 500 : 20);
    for (std::uint32_t i = 0; i < lines; ++i) {
        const std::string text(random.Below(random.Chance(10) ? 890 : 60), static_cast<char>('a' + i % 26));
        armbat::LogWrite(armbat::LogLevel::Info, "Test", "%u %s", i, text.c_str());
    }
    static std::string all;
    armbat::LogLastLines(300, [](const char* line, std::size_t length) { all.append(line, length); });
    return all;
}

// What is at the top of every record.
void SayHead(const std::string& thread, const char* kind, int signal) {
    Say("throwback32-crash 1");
    Say("pid " + std::to_string(::getpid()));
    Say("tid " + std::to_string(::gettid()));
    Say("time");
    Say("thread " + OneWord(thread));
    Say(std::string("kind ") + kind);
    Say("signal " + std::to_string(signal));
}

struct Scene {
    GuestArena arena;
    std::vector<Library> libraries;
    std::array<std::uint32_t, 16> regs{};
    std::uint32_t cpsr = 0;
    std::vector<std::string> frames;
};

// Libraries, a stack with return addresses and other words, and the registers.
void Build(Scene& scene, prop::Random& random, bool name_last) {
    std::uint32_t at = 0x10000000;
    const std::uint32_t count = 1 + random.Below(5);
    for (std::uint32_t i = 0; i < count; ++i) {
        at += kPage * (random.Chance(30) ? 0 : 1 + random.Below(3000));
        scene.libraries.push_back(Load(scene.arena, random, at, name_last));
        at = scene.libraries.back().end;
    }
    scene.arena.Map(kStack, kStackSize);
    for (std::uint32_t& value : scene.regs) {
        value = random.Word();
    }
    scene.cpsr = random.Chance(20) ? 0 : random.Word();
    const auto any = [&]() -> const Library& { return random.Pick(scene.libraries); };
    std::uint32_t last = 0;
    const auto frame = [&](const Library& library, std::uint32_t address) {
        if (address != last && scene.frames.size() < 32) {
            scene.frames.push_back(library.Frame(address));
            last = address;
        }
    };

    // The pc: in a library, or where no library is.
    if (random.Chance(75)) {
        const Library& library = any();
        const std::uint32_t pc = library.start + random.Below(library.end - library.start);
        scene.regs[15] = pc;
        scene.frames.push_back(library.Frame(pc));
    } else {
        static const std::vector<std::uint32_t> kWild = {0, 4, 0x0f000000, 0x7ffffff0, 0xfffffffe};
        scene.regs[15] = random.Pick(kWild);
        scene.frames.push_back("frame " + Hex(scene.regs[15], "0x%08x"));
    }
    const auto word = [&](std::uint32_t chance) -> std::uint32_t {
        const Library& library = any();
        if (random.Chance(chance) && !library.returns.empty()) {
            const std::uint32_t address = random.Chance(15) && last != 0 ? 0 : random.Pick(library.returns);
            if (address == 0) {
                return last;  // the same frame twice in a row: a saved lr, say
            }
            frame(library, address);
            return address;
        }
        if (random.Chance(40) && !library.pointers.empty()) {
            return random.Pick(library.pointers);
        }
        return random.Chance(50) ? random.Below(0x10000) : kStack + 4 * random.Below(kStackSize / 4);
    };
    scene.regs[14] = word(70);

    // The stack pointer: on the stack, or in the guard below it.
    std::uint32_t from = kStack + random.Below(kStackSize - 4);
    scene.regs[13] = from;
    if (random.Chance(25)) {
        from = kStack;
        scene.regs[13] = kStack - 1 - random.Below(0x1e000);
    }
    from &= ~3u;
    const std::uint32_t chance = random.Chance(30) ? 60 : 2;
    for (std::uint32_t slot = kStack; slot < kStack + kStackSize; slot += 4) {
        std::uint32_t value = 0;
        if (slot >= from && slot < from + 0x2000) {
            value = word(chance);
        } else if (!scene.libraries[0].returns.empty()) {
            value = scene.libraries[0].returns[0];  // out of reach: never a frame
        }
        std::memcpy(scene.arena.Ptr(slot), &value, 4);
    }
}

std::string Registers(const Scene& scene, bool with_cpsr) {
    std::string line = "regs";
    for (const std::uint32_t value : scene.regs) {
        line += " " + Hex(value, "%08x");
    }
    return with_cpsr ? line + " " + Hex(scene.cpsr, "%08x") : line;
}

void SayRest(const Scene& scene, const std::string& log) {
    for (const std::string& line : scene.frames) {
        Say(line);
    }
    Say("log");
    (void)!::write(3, log.data(), log.size());
    Say("end");
}

std::string Guest(prop::Random& random, bool name_last) {
    std::string record;
    std::string said;
    const int status = InChild([&](const std::string& path) {
        Scene scene;
        Build(scene, random, name_last);
        const std::string thread = AnyName(random, 15);
        ::pthread_setname_np(::pthread_self(), thread.c_str());
        A32Machine machine(scene.arena);
        const std::string log = LogLines(random, path);
        GuestCrash crash;
        static const std::vector<int> kSignals = {SIGSEGV, SIGILL, SIGBUS, SIGABRT, SIGFPE, 63};
        crash.signal = random.Pick(kSignals);
        crash.regs = scene.regs;
        crash.cpsr = scene.cpsr;
        bool overflow = false;
        if (random.Chance(75)) {
            crash.fault_signal = random.Chance(70) ? SIGSEGV : random.Pick(kSignals);
            crash.fault_code = static_cast<int>(random.Below(12)) - 6;
            crash.fault_address = random.Below(0x4000);  // a field of a null pointer
            const std::uint32_t sp = crash.regs[13];
            if (sp < kStack + 0xf00 && random.Chance(60)) {
                // A push below the end of the stack.
                const std::uint32_t top = std::min(sp, kStack - 1);
                crash.fault_address = top - random.Below(kPage - (sp - top));
                overflow = crash.fault_signal == SIGSEGV;
            }
        }
        SayHead(thread, "guest", crash.signal);
        if (crash.fault_signal != 0) {
            Say("fault " + std::to_string(crash.fault_signal) + " " + std::to_string(std::max(crash.fault_code, 0)) + " " +
                Hex(crash.fault_address, "0x%08x"));
            if (overflow) {
                Say("stack-overflow");
            }
        }
        Say(Registers(scene, scene.cpsr != 0));
        SayRest(scene, log);
        armbat::SetCrashRecord(path.c_str());
        armbat::WriteGuestCrash(machine, crash);
        // Only the first crash counts.
        crash.signal = 1;
        armbat::WriteGuestCrash(machine, crash);
    }, &record, &said);
    return status == 0 ? Compare(record, said) : "the process ended with status " + std::to_string(status);
}

std::string Host(prop::Random& random) {
    std::string record;
    std::string said;
    static const std::vector<int> kSignals = {SIGSEGV, SIGILL, SIGBUS, SIGFPE, SIGABRT, SIGTRAP};
    const int how = static_cast<int>(random.Below(4));
    const int signal = how == 0 ? SIGBUS : how == 1 ? SIGSEGV : random.Pick(kSignals);
    const int status = InChild([&](const std::string& path) {
        Scene scene;
        Build(scene, random, false);
        const std::string thread = AnyName(random, 15);
        ::pthread_setname_np(::pthread_self(), thread.c_str());
        A32Machine machine(scene.arena);
        const std::string log = LogLines(random, path);
        A32Machine::GuestContext context = machine.SaveContext();
        context.regs = scene.regs;
        machine.RestoreContext(context);
        // The report is of the machine that runs on the crashing thread, not of
        // the process's first one (3bcd630).
        A32Machine first(scene.arena);
        const bool inside = random.Chance(50);
        A32Machine& known = inside ? first : machine;
        armbat::InstallCrashHandler(&known);
        armbat::SetCrashMachine(&known);
        armbat::SetCrashArena(scene.arena.Base(), scene.arena.Size());
        armbat::SetCrashRecord(path.c_str());
        const auto die = [&] {
            A32Machine::GuestContext context = machine.SaveContext();
            context.regs = scene.regs;
            machine.RestoreContext(context);
            if (how == 0) {  // the guest shortened a file it still has mapped
                const std::uint32_t page = 0x50000000 + kPage * random.Below(100);
                const int fd = static_cast<int>(::memfd_create("short", 0));
                scene.arena.Map(page, kPage);
                ::mmap(scene.arena.Ptr(page), kPage, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, fd, 0);
                const std::uint32_t address = page + random.Below(kPage);
                SayHead(thread, "guest", SIGBUS);
                Say("fault " + std::to_string(SIGBUS) + " " + std::to_string(BUS_ADRERR) + " " + Hex(address, "0x%08x"));
                Say(Registers(scene, false));
                SayRest(scene, log);
                *reinterpret_cast<volatile char*>(scene.arena.Ptr(address)) = 1;
            }
            SayHead(thread, "host", signal);
            const std::uint32_t address = random.Below(kPage);
            Say(how == 1 ? "host at " + Hex(address, "0x%x") : "host any");
            Say(Registers(scene, false));
            SayRest(scene, log);
            if (how == 1) {
                *reinterpret_cast<volatile char*>(static_cast<std::uintptr_t>(address)) = 1;
            } else if (signal == SIGABRT) {
                std::abort();
            } else {
                ::raise(signal);
            }
        };
        if (inside) {
            constexpr std::uint32_t kCode = 0x60000000;
            scene.arena.Map(kCode, kPage);
            *reinterpret_cast<std::uint32_t*>(scene.arena.Ptr(kCode)) = 0xEF000001;      // svc 1
            *reinterpret_cast<std::uint32_t*>(scene.arena.Ptr(kCode + 4)) = 0xEFFFFFFF;  // the return trap
            machine.SetReturnTrap(kCode + 4);
            machine.AddSvcHandler([&](std::uint32_t, A32Machine&) {
                die();
                return true;
            });
            machine.CallFunction(kCode, {});
        } else {
            die();
        }
    }, &record, &said);
    if (!WIFSIGNALED(status) || WTERMSIG(status) != signal) {
        return "signal " + std::to_string(signal) + " ended the process with status " + std::to_string(status);
    }
    return Compare(record, said);
}

// A page the arena calls mapped and the kernel has closed: what a reader meets
// when another thread unmaps the page, or makes it a guard page, between the
// reader's question and its read.
std::string Closing(prop::Random& random) {
    std::string record;
    std::string said;
    const int status = InChild([&](const std::string&) {
        GuestArena arena;
        const std::uint32_t page = static_cast<std::uint32_t>(arena.PageSize());
        const Library library = Load(arena, random, 0x10000000, false);
        armbat::RegisterGuestModuleMapping(library.start, library.end - library.start, "/data/libframes.so");
        arena.Map(kStack, 4 * page);
        for (std::uint32_t slot = kStack; slot < kStack + 4 * page; slot += 4) {
            const std::vector<std::uint32_t>& words = random.Chance(50) ? library.returns : library.pointers;
            const std::uint32_t value = words.empty() ? 0 : random.Pick(words);
            std::memcpy(arena.Ptr(slot), &value, 4);
        }
        const A32Machine machine(arena);
        const std::uint32_t closed = kStack + page * (1 + random.Below(3));
        // The dying thread's own page, or one further up.
        const std::uint32_t sp = random.Chance(20) ? closed + 4 * random.Below(page / 4)
                                                   : closed - 4 * (1 + random.Below(page / 4));
        const std::vector<std::uint32_t> before =
            sp < closed ? machine.GuestReturnAddresses(sp, closed - sp) : std::vector<std::uint32_t>();
        ::mprotect(arena.Ptr(closed), page, PROT_NONE);
        std::uint32_t word = 0;
        if (!arena.IsMapped(closed, 4)) {
            Say("the arena knows of the closed page");
        } else if (machine.GuestReturnAddresses(sp, 2 * page) != before) {
            Say("other frames than those below the closed page");
        } else if (machine.ReadGuestWord(closed + 4 * random.Below(page / 4), &word)) {
            Say("read a word of the closed page");
        } else if (!machine.ReadGuestWord(closed - 4, &word)) {
            Say("did not read the word below the closed page");
        }
    }, &record, &said);
    return status == 0 ? said : "the process ended with status " + std::to_string(status);
}

}  // namespace

int main(int argc, char** argv) {
    const rlimit none{1, 1};  // at 0 a core_pattern that is a pipe still runs
    ::setrlimit(RLIMIT_CORE, &none);
    g_folder = std::string(argc > 1 ? argv[1] : "/tmp") + "/threads_crash." + std::to_string(::getpid());
    std::filesystem::create_directories(g_folder);
#if defined(__SANITIZE_THREAD__)
    // A machine starts a thread, and ThreadSanitizer ends the child of a process
    // with threads (exit code 66) as soon as it starts one too, as the log does.
    // So each child builds the tables itself: slow, hence few cases.
    constexpr int kGuest = 6;
    constexpr int kHost = 6;
    constexpr int kNames = 3;
#else
    constexpr int kGuest = 24;
    constexpr int kHost = 16;
    constexpr int kNames = 10;
    {
        // The JIT's tables are built once, and the children have them for free.
        GuestArena arena;
        const A32Machine machine(arena);
    }
#endif
    prop::Check("a guest crash reads back from its record", kGuest, [](prop::Random& random) { return Guest(random, false); });
    prop::Check("a crash of the runtime reads back from its record", kHost, Host);
    prop::Check("a stack that is taken away while it is read", kHost, Closing);
    prop::Check("a library's name at the very end of its memory", kNames, [](prop::Random& random) { return Guest(random, true); });
    std::filesystem::remove_all(g_folder);
    return prop::Finish();
}
