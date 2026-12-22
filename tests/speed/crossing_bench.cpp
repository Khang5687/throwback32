// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// `tb32-crossing-bench <tb32-crossing.apk> <cache-directory> [calls] [threads]`
//
// What one guest call into host code costs: a GLES draw, JNI CallIntMethod,
// memcpy and an uncontended mutex pair, each made in a loop by guest code
// (crossing.c) on the container a game runs in. The Java runtime is a function
// table of this file whose entries do nothing, so the numbers are the bridge's
// own. "ns" is one call with the guest's loop and call instruction subtracted
// (the `empty` line), in the thread's own processor time, which other programs
// on the machine disturb least. The second column is the same loop on `threads`
// guest threads at once, per call and thread, by the clock on the wall, so
// waiting for each other counts; run it on an idle machine.
//
// Every loop's answer is checked. Exit status 0 when all are right.

#include <jni.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>
#include <vector>

#include "armbat/a32_machine.h"
#include "armbat/guest_container.h"
#include "armbat/jni_bridge.h"
#include "armbat/log.h"

namespace {

// ---- a Java runtime that does nothing ---------------------------------------

char g_object_storage;
char g_class_storage;
char g_method_storage;

JNINativeInterface g_functions;
JNIInvokeInterface g_invoke;
JNIEnv g_env;
JavaVM g_vm;

std::uintptr_t AnswerZero() { return 0; }

jclass AnyClass() { return reinterpret_cast<jclass>(&g_class_storage); }

void BuildRuntime() {
    // Every entry answers zero until it is given a body below.
    auto** entries = reinterpret_cast<void**>(&g_functions);
    for (std::size_t i = 4; i < sizeof(g_functions) / sizeof(void*); ++i) {
        entries[i] = reinterpret_cast<void*>(&AnswerZero);
    }
    g_functions.FindClass = [](JNIEnv*, const char*) { return AnyClass(); };
    g_functions.GetObjectClass = [](JNIEnv*, jobject) { return AnyClass(); };
    g_functions.GetMethodID = [](JNIEnv*, jclass, const char*, const char*) {
        return reinterpret_cast<jmethodID>(&g_method_storage);
    };
    g_functions.NewGlobalRef = [](JNIEnv*, jobject object) { return object; };
    g_functions.IsSameObject = [](JNIEnv*, jobject a, jobject b) -> jboolean { return a == b; };
    g_functions.CallIntMethodA = [](JNIEnv*, jobject, jmethodID, const jvalue* args) -> jint {
        return args[0].i + 1;
    };
    g_functions.GetJavaVM = [](JNIEnv*, JavaVM** vm) -> jint {
        *vm = &g_vm;
        return JNI_OK;
    };
    g_invoke.GetEnv = [](JavaVM*, void** env, jint) -> jint {
        *env = &g_env;
        return JNI_OK;
    };
    g_invoke.AttachCurrentThread = [](JavaVM*, JNIEnv** env, void*) -> jint {
        *env = &g_env;
        return JNI_OK;
    };
    g_invoke.DetachCurrentThread = [](JavaVM*) -> jint { return JNI_OK; };
    g_env.functions = &g_functions;
    g_vm.functions = &g_invoke;
}

// ---- the loops --------------------------------------------------------------

struct Case {
    const char* name;
    std::uint32_t kind;  // crossing.c's
};

constexpr Case kCases[] = {
    {"empty", 0},
    {"glDrawElements", 1},
    {"jni CallIntMethod", 2},
    {"jni CallIntMethodV", 9},
    {"jni ExceptionCheck", 8},
    {"memcpy 32", 7},
    {"memcpy 64", 3},
    {"memcpy 256", 5},
    {"memcpy 1024", 6},
    {"mutex lock+unlock", 4},
};

constexpr int kRounds = 7;

// `threads` guest threads run `calls` calls of `kind` each; the slowest one's
// nanoseconds per call. Adds the threads that answered wrong to `wrong`.
double Measure(armbat::GuestContainer& container, std::uint32_t run, std::uint32_t kind,
               std::uint32_t calls, int threads, int& wrong) {
    struct Answer {
        std::uint32_t low = 0;
        std::uint32_t high = 0;
    };
    const std::vector<std::uint32_t> args{kind, calls, threads > 1 ? 1u : 0u};
    std::vector<Answer> answers(static_cast<std::size_t>(threads));
    std::vector<std::thread> group;
    for (Answer& answer : answers) {
        group.emplace_back([&container, run, &args, &answer] {
            container.RunOnGuestThread(run, args, &answer.low, &answer.high);
        });
    }
    for (std::thread& thread : group) {
        thread.join();
    }
    std::uint32_t slowest = 0;
    for (const Answer& answer : answers) {
        wrong += answer.low == calls ? 0 : 1;
        slowest = std::max(slowest, answer.high);
    }
    return slowest * 1000.0 / calls;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 3) {
        std::fprintf(stderr,
                     "usage: tb32-crossing-bench <tb32-crossing.apk> <cache-directory> [calls] [threads]\n");
        return 2;
    }
    const int asked = argc > 3 ? std::atoi(argv[3]) : 1000000;
    const int threads = argc > 4 ? std::atoi(argv[4]) : 4;
    if (asked <= 0 || threads <= 0) {
        std::fprintf(stderr, "calls and threads must be positive\n");
        return 2;
    }
    const auto calls = static_cast<std::uint32_t>(asked);

    BuildRuntime();
    armbat::GuestContainer container;
    std::string error;
    if (!container.Start(&error)) {
        std::fprintf(stderr, "container: %s\n", error.c_str());
        return 125;
    }
    const std::string report = container.LoadApk(argv[1], argv[2], 0, &error);
    if (!error.empty()) {
        std::fprintf(stderr, "%s\nerror: %s\n", report.c_str(), error.c_str());
        return 125;
    }
    const std::uint32_t setup = container.FindExport("crossing_setup");
    const std::uint32_t run = container.FindExport("crossing_run");
    if (setup == 0 || run == 0) {
        std::fprintf(stderr, "error: crossing_setup=0x%08x crossing_run=0x%08x\n", setup, run);
        return 125;
    }

    armbat::JniBridge& jni = container.Jni();
    jni.RegisterExports(&g_env, AnyClass());
    const std::uint32_t object =
        jni.KeepObject(&g_env, reinterpret_cast<jobject>(&g_object_storage));
    const std::uint32_t type = jni.KeepObject(&g_env, AnyClass());
    armbat::A32Machine& machine = container.Machine();
    if (machine.CallFunction(setup, {jni.GuestEnv(), object, type}) != 0) {
        std::fprintf(stderr, "error: crossing_setup failed: %s\n", machine.LastError().c_str());
        return 125;
    }

    int wrong = 0;
    double empty_one = 0;
    double empty_many = 0;
    std::printf("%-20s %10s %7s x%d\n", "call", "ns", "ns", threads);
    for (const Case& entry : kCases) {
        double one = 1e18;
        double many = 1e18;
        for (int round = 0; round < kRounds; ++round) {
            one = std::min(one, Measure(container, run, entry.kind, calls, 1, wrong));
            many = std::min(many, Measure(container, run, entry.kind, calls, threads, wrong));
        }
        if (entry.kind == 0) {
            empty_one = one;
            empty_many = many;
            std::printf("%-20s %10.2f %10.2f  (subtracted below)\n", entry.name, one, many);
        } else {
            std::printf("%-20s %10.2f %10.2f\n", entry.name, one - empty_one, many - empty_many);
        }
        std::fflush(stdout);
    }
    std::printf("CROSSING DONE wrong=%d\n", wrong);
    std::fflush(stdout);
    armbat::LogFlush();
    // Not `return`: guest threads are still parked in the container.
    std::_Exit(wrong == 0 ? 0 : 1);
}
