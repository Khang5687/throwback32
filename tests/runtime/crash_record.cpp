// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// `tb32-crash-record <tb32-crash.apk> <directory> [case]`
//
// The record a dying process leaves for the app's crash report (SetCrashRecord
// in crash_handler.h). Each case runs in a process of its own: the container
// starts, the guest crashes one way (tests/hard/crash.c) or the host does, and
// this process reads what is left in <directory>/<case>.record. The cases that
// recover, or end on purpose, must leave nothing. Exit status 0 when every
// case did; [case] runs one and prints its record. No case may leave a core
// dump: a container's is many gigabytes (NoCoreDump).
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "armbat/a32_machine.h"
#include "armbat/crash_handler.h"
#include "armbat/guest_container.h"
#include "armbat/hle.h"
#include "armbat/log.h"

namespace {

struct Case {
    const char* name;
    int died_of;        // the signal the process ends with; 0: it returns 0
    int signal;         // the record's signal; 0: no record
    const char* fault;  // the start of its "fault" line, "" for none
    int own_frames;     // frames in libtb32_crash.so it names at least
    bool overflow = false;
};

const Case kCases[] = {
    {"crash_null", SIGKILL, SIGSEGV, "fault 11 1 0x00000010", 3},
    {"crash_abort", SIGKILL, SIGABRT, "", 1},
    {"crash_fortify", SIGKILL, SIGABRT, "", 1},
    {"crash_illegal", SIGKILL, SIGILL, "fault 4 1 0x", 1},
    {"crash_divide", SIGKILL, SIGFPE, "", 1},
    {"crash_bus", SIGKILL, SIGBUS, "fault 7 2 0x", 3},
    // The same caller over and over is one frame.
    {"crash_overflow", SIGKILL, SIGSEGV, "fault 11 1 0x", 2, true},
    {"crash_reporter", SIGKILL, SIGSEGV, "fault 11 1 0x00000020", 3},
    {"crash_handler_abort", SIGKILL, SIGABRT, "fault 11 1 0x00000030", 3},
    {"crash_recover_abort", SIGKILL, SIGABRT, "", 1},
    {"crash_recover", 0, 0, "", 0},
    {"crash_repair", 0, 0, "", 0},
    {"crash_quit", SIGKILL, 0, "", 0},
    {"host_fault", SIGSEGV, SIGSEGV, "", 0},
    {"host_abort", SIGABRT, SIGABRT, "", 0},
};

constexpr const char* kMarker = "crash record test: last line before";

// Every process of this test calls this first. The limit alone is not enough
// where core_pattern is a pipe (Ubuntu's apport): the kernel starts that at
// limit 0 too, but never for a process that is not dumpable. exec makes a
// process dumpable again, so a child calls it on both sides of that.
void NoCoreDump() {
    const rlimit none{0, 0};
    if (::setrlimit(RLIMIT_CORE, &none) != 0 || ::prctl(PR_SET_DUMPABLE, 0) != 0) {
        std::perror("cannot turn core dumps off");
        std::_Exit(119);
    }
}

[[noreturn]] void RunCase(const std::string& apk, const std::string& directory,
                          const std::string& name) {
    if (!armbat::LogStart(directory + "/" + name + ".cache")) {
        std::_Exit(120);
    }
    armbat::LogSetLevels(armbat::LogLevel::Info, armbat::LogLevel::Off);
    static armbat::GuestContainer container;
    std::string error;
    if (!container.Start(&error)) {
        std::fprintf(stderr, "container: %s\n", error.c_str());
        std::_Exit(121);
    }
    container.LoadApk(apk, directory + "/" + name + ".cache", 0, &error);
    const bool host = name.rfind("host_", 0) == 0;
    const std::uint32_t entry = host ? 0 : container.FindExport(name);
    if (!error.empty() || (!host && entry == 0)) {
        std::fprintf(stderr, "%s: %s\n", name.c_str(), error.empty() ? "no export" : error.c_str());
        std::_Exit(122);
    }
    // Again: nothing the container started may have undone it.
    NoCoreDump();
    armbat::SetCrashRecord((directory + "/" + name + ".record").c_str());
    ARMBAT_LOG_INFO("Test", "%s %s", kMarker, name.c_str());
    if (name == "host_fault") {
        // Read back from memory: the compiler may turn a store it knows to be
        // near address 0 into a trap.
        volatile int* volatile nowhere = reinterpret_cast<volatile int*>(0x18);
        *nowhere = 1;
    }
    if (name == "host_abort") {
        std::abort();
    }
    if (name == "crash_null") {
        armbat::NoteReturnedGlBuffer(0, 0x1000, 7);  // the crash is on it
    }
    armbat::A32Machine& machine = container.Machine();
    const std::uint32_t result = machine.CallFunction(entry, {0, 0});
    const std::string stopped = machine.LastError();
    armbat::LogFlush();
    if (!stopped.empty()) {
        std::fprintf(stderr, "%s: guest stopped: %s\n", name.c_str(), stopped.c_str());
        std::_Exit(123);
    }
    std::_Exit(static_cast<int>(result & 0x7f));
}

std::string ReadFile(const std::string& path) {
    std::ifstream file(path);
    std::stringstream text;
    text << file.rdbuf();
    return text.str();
}

std::string Judge(const Case& test, int status, int pid, const std::string& record) {
    const int died_of = WIFSIGNALED(status) ? WTERMSIG(status) : 0;
    if (died_of != test.died_of || (died_of == 0 && WEXITSTATUS(status) != 0)) {
        return "ended with signal " + std::to_string(died_of) + ", status " +
               std::to_string(WIFEXITED(status) ? WEXITSTATUS(status) : -1);
    }
    if (test.signal == 0) {
        return record.empty() ? "" : "left a record";
    }
    std::vector<std::string> lines;
    std::stringstream text(record);
    for (std::string line; std::getline(text, line);) {
        lines.push_back(line);
    }
    const auto has = [&](const std::string& wanted) {
        return std::find(lines.begin(), lines.end(), wanted) != lines.end();
    };
    const auto starts = [&](const char* wanted) {
        return std::count_if(lines.begin(), lines.end(), [&](const std::string& line) {
            return line.rfind(wanted, 0) == 0;
        });
    };
    const bool host = std::strncmp(test.name, "host_", 5) == 0;
    if (lines.empty() || lines.front() != "throwback32-crash 1") {
        return "no record";
    }
    if (!has("pid " + std::to_string(pid))) {
        return "wrong pid";
    }
    if (!has("signal " + std::to_string(test.signal))) {
        return "wrong signal";
    }
    if (!has(host ? "kind host" : "kind guest") || starts("host ") != (host ? 1 : 0)) {
        return "wrong kind";
    }
    if (starts("fault ") != (*test.fault != '\0' ? 1 : 0) || starts(test.fault) == 0) {
        return "wrong fault line";
    }
    if (has("stack-overflow") != test.overflow) {
        return "stack overflow misjudged";
    }
    if (test.overflow && !has("thread Deep_Thread")) {
        return "wrong thread name";
    }
    if (starts("regs ") != 1) {
        return "no registers";
    }
    if (starts("frame libtb32_crash.so+0x") < test.own_frames) {
        return "too few frames";
    }
    // A crash in the test's own code is also its first frame.
    if (test.fault[0] != '\0') {
        const auto first = std::find_if(lines.begin(), lines.end(), [](const std::string& line) {
            return line.rfind("frame ", 0) == 0;
        });
        if (first == lines.end() || first->rfind("frame libtb32_crash.so+0x", 0) != 0) {
            return "the first frame is not the crash";
        }
    }
    if (lines.back() != "end") {
        return "cut short";
    }
    if (record.find(std::string(kMarker) + " " + test.name) == std::string::npos) {
        return "the log's last line is missing";
    }
    if ((record.find("fault: 0x00000010 was the copy of GL buffer 7 ") != std::string::npos) !=
        (std::strcmp(test.name, "crash_null") == 0)) {
        return "a GL buffer's copy misjudged";
    }
    return "";
}

}  // namespace

int main(int argc, char** argv) {
    NoCoreDump();
    if (argc < 3) {
        std::fprintf(stderr, "usage: tb32-crash-record <tb32-crash.apk> <directory> [case]\n");
        return 2;
    }
    const std::string apk = argv[1];
    const std::string directory = argv[2];
    if (argc > 4 && std::strcmp(argv[4], "--child") == 0) {
        RunCase(apk, directory, argv[3]);
    }
    bool failed = false;
    for (const Case& test : kCases) {
        if (argc > 3 && std::strcmp(argv[3], test.name) != 0) {
            continue;
        }
        std::filesystem::create_directories(directory + "/" + test.name + ".cache");
        const std::string path = directory + "/" + test.name + ".record";
        std::filesystem::remove(path);
        std::fflush(nullptr);
        const pid_t pid = ::fork();
        if (pid == 0) {
            NoCoreDump();
            ::execl("/proc/self/exe", argv[0], argv[1], argv[2], test.name, "--child", nullptr);
            std::_Exit(124);
        }
        int status = 0;
        ::waitpid(pid, &status, 0);
        const std::string record = ReadFile(path);
        if (argc > 3) {
            std::printf("%s\n", record.c_str());
        }
        const std::string problem = Judge(test, status, pid, record);
        std::printf("%s %s%s%s\n", problem.empty() ? "PASS" : "FAIL", test.name,
                    problem.empty() ? "" : ": ", problem.c_str());
        failed = failed || !problem.empty();
    }
    return failed ? 1 : 0;
}
