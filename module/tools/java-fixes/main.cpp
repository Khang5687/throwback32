// Throwback32 file, GPL-3.0-or-later; see LICENSE.
// Runs the module's Java fixes (../../src/runtime/java_fixes.cpp, the file the phone runs) against a JVM on the
// PC, then Game.java's checks. Built and run by ../java-fixes-test.sh.
// Usage: java-fixes-test <dex> <class path> <fixes class path> <package> <has the http fix: 0|1> <dex loads>
//                        <the game's external files> <60 fps switch> <the game's FPSLimit afterwards>
//                        <plays offline: 0|1>
#include <jni.h>

#include <android/log.h>

#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "../../src/runtime/java_fixes.h"

namespace {
bool g_thread_windows = false;
}

extern "C" int __android_log_print(int, const char* tag, const char* format, ...) {
    g_thread_windows |= std::strstr(format, "does not wait for windows of the game's threads") != nullptr;
    va_list args;
    va_start(args, format);
    std::printf("    %s: ", tag);
    std::vprintf(format, args);
    std::printf("\n");
    va_end(args);
    return 0;
}

int main(int argc, char** argv) {
    if (argc != 11) {
        std::fprintf(stderr, "see java-fixes-test.sh\n");
        return 2;
    }
    std::ifstream file(argv[1], std::ios::binary);
    const std::vector<char> dex((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    std::string class_path = std::string("-Djava.class.path=") + argv[2];
    std::string fixes_path = std::string("-Dtb32.fixes.classes=") + argv[3];
    // The JVM guards its own packages from reflection; Android has no such rule for a public API.
    std::string open_net = "--add-opens=java.base/java.net=ALL-UNNAMED";
    std::string check = "-Xcheck:jni";
    JavaVMOption options[4];
    options[0].optionString = class_path.data();
    options[1].optionString = fixes_path.data();
    options[2].optionString = open_net.data();
    options[3].optionString = check.data();
    JavaVMInitArgs args{};
    args.version = JNI_VERSION_1_6;
    args.nOptions = 4;
    args.options = options;
    JavaVM* vm = nullptr;
    JNIEnv* env = nullptr;
    if (JNI_CreateJavaVM(&vm, &env, &args) != JNI_OK) {
        std::fprintf(stderr, "no JVM\n");
        return 2;
    }
    jclass game = env->FindClass("Game");
    if (game == nullptr) {
        env->ExceptionDescribe();
        return 2;
    }
    jstring files = env->NewStringUTF(argv[7]);
    env->CallStaticVoidMethod(game, env->GetStaticMethodID(game, "before", "(Ljava/lang/String;)V"), files);
    if (env->ExceptionCheck()) {
        env->ExceptionDescribe();
        return 2;
    }
    std::setvbuf(stdout, nullptr, _IOLBF, 0);
    std::printf("%s\n", argv[4]);
    tb32::InstallJavaFixes(vm, argv[4], dex.data(), dex.size(), argv[7], std::atoi(argv[8]),
                           argv[10][0] == '1' && std::strcmp(argv[4], "com.fingersoft.hillclimb") != 0);
    if (env->ExceptionCheck()) {
        env->ExceptionDescribe();
        return 1;
    }
    const jint failures = env->CallStaticIntMethod(
        game, env->GetStaticMethodID(game, "play", "(ZILjava/lang/String;IZ)I"),
        static_cast<jboolean>(argv[5][0] == '1'), static_cast<jint>(std::atoi(argv[6])), files,
        static_cast<jint>(std::atoi(argv[9])), static_cast<jboolean>(argv[10][0] == '1'));
    if (env->ExceptionCheck()) {
        env->ExceptionDescribe();
        return 1;
    }
    // What the phone runs for a game that draws itself. There is no Application here, so its windows are not watched
    // after this; the platform's list of windows must still reach ThreadWindows.java.
    if (std::strcmp(argv[4], "com.example.game") == 0) {
        jint (*const none)(JNIEnv*, jclass) = [](JNIEnv*, jclass) -> jint { return 0; };
        tb32::InstallGameWindows(vm, 60, none, std::atoi(argv[8]) == 60 ? none : nullptr, dex.data(), dex.size());
        if (!g_thread_windows) {
            std::printf("    the platform's list of windows was not found\n");
            return 1;
        }
    }
    return failures == 0 ? 0 : 1;
}
