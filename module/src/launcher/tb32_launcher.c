// Throwback32 file, GPL-3.0-or-later; see LICENSE.
// /system/bin/app_process32 of the Throwback32 module: a 64-bit launcher for OnePlus' zygote_tango service.
//
// init starts it as `app_process32 -Xzygote /system/bin --zygote --socket-name=zygote_secondary` (domain
// zygote, init's sockets in the environment). It replaces itself with a copy of the stock app_process64 that
// loads our native bridge and announces armeabi-v7a and armeabi, so system_server sends 32-bit apps here:
//
//   tb32_app_process64 -XX:NativeBridge=libtb32nb.so -Xzygote /system/bin --zygote --nice-name=zygote
//                      --socket-name=zygote_secondary --abi-list=armeabi-v7a,armeabi
//
// An app whose primaryCpuAbi is armeabi (ARMv5/v6 builds) asks for a zygote that lists armeabi; without it
// system_server fails the start with "Unsupported zygote ABI: armeabi".
//
// app_process64 puts its own --abi-list=<abilist64> first; ZygoteInit keeps the last one (ours). The copy has its
// own path so NeoZygisk, which injects into execs of /system/bin/app_process64 only, leaves this zygote alone.
#include <android/log.h>
#include <errno.h>
#include <string.h>
#include <unistd.h>

#define TAG "tb32nb"
#define TARGET "/system/bin/tb32_app_process64"

int main(int argc, char** argv) {
    (void)argc;
    (void)argv;
    char* const args[] = {
        (char*)"tb32_app_process64",
        (char*)"-XX:NativeBridge=libtb32nb.so",
        (char*)"-Xzygote",
        (char*)"/system/bin",
        (char*)"--zygote",
        (char*)"--nice-name=zygote",
        (char*)"--socket-name=zygote_secondary",
        (char*)"--abi-list=armeabi-v7a,armeabi",
        NULL,
    };
    __android_log_print(ANDROID_LOG_INFO, TAG, "launcher: pid %d exec %s", getpid(), TARGET);
    execv(TARGET, args);
    __android_log_print(ANDROID_LOG_ERROR, TAG, "launcher: exec %s failed: %s", TARGET, strerror(errno));
    // Do not spin: init restarts the service after this exit, a short pause keeps the log readable.
    sleep(5);
    return 1;
}
