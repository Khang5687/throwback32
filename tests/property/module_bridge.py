#!/usr/bin/env python3
# Throwback32 file, GPL-3.0-or-later; see LICENSE.
"""tb32_nb.cpp hands the runtime to an app child as a descriptor, because KernelSU may take the module's mounts away
from the child before the bridge loads it. The bridge is built for the host and loaded by a small "zygote" that forks
as ART's does; the file is removed in the child, as the unmount does. The runtime is a stand-in."""

import os
import shutil
import subprocess
import tempfile

import module_common as prop

SOURCE = os.path.join(prop.ROOT, "module/src/nb/tb32_nb.cpp")
STUBS = {
    "android/log.h": "#define ANDROID_LOG_INFO 4\n#define ANDROID_LOG_WARN 5\n"
                     "static inline int __android_log_print(int, const char*, const char*, ...) { return 0; }\n",
    "android/dlext.h": "#pragma once\n#include <stdint.h>\n#define ANDROID_DLEXT_USE_LIBRARY_FD 0x10\n"
                       "struct android_dlextinfo { uint64_t flags; int library_fd; };\n"
                       "extern \"C\" void* android_dlopen_ext(const char*, int, const android_dlextinfo*);\n",
}
# Android's linker, for the one flag the bridge uses.
LINKER = r"""
#include <android/dlext.h>
#include <dlfcn.h>
#include <stdio.h>
extern "C" void* android_dlopen_ext(const char*, int mode, const android_dlextinfo* info) {
    char path[64];
    snprintf(path, sizeof(path), "/proc/self/fd/%d", info->library_fd);
    return info->flags == ANDROID_DLEXT_USE_LIBRARY_FD ? dlopen(path, mode) : nullptr;
}
"""
RUNTIME = r"""
#include <stdlib.h>
#include "native_bridge_abi.h"
static bool Initialize(const char*, const char*) { setenv("RUNTIME_STARTED", "1", 1); return true; }
extern "C" __attribute__((visibility("default"))) Tb32RuntimeV1 tb32_runtime_v1 = {
    2, Initialize, nullptr, nullptr, nullptr, nullptr};
"""
ZYGOTE = r"""
#include <dirent.h>
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>
#include "native_bridge_abi.h"

static const char* g_runtime_path;

static int Held() {  // descriptors on the runtime file
    int held = 0;
    DIR* fds = opendir("/proc/self/fd");
    for (dirent* entry; (entry = readdir(fds)) != nullptr;) {
        char link[4096] = {};
        if (readlinkat(dirfd(fds), entry->d_name, link, sizeof(link) - 1) > 0 &&
            strncmp(link, g_runtime_path, strlen(g_runtime_path)) == 0) {
            ++held;
        }
    }
    closedir(fds);
    return held;
}
static void Check(const char* what, bool ok) {
    if (!ok) {
        printf("%s\n", what);
        fflush(stdout);
        _exit(1);
    }
}
template <typename Body>
static void Child(const char* what, Body body) {
    const pid_t pid = fork();
    if (pid == 0) {
        body();
        _exit(0);
    }
    int status = 0;
    waitpid(pid, &status, 0);
    Check(what, WIFEXITED(status) && WEXITSTATUS(status) == 0);
}

int main(int, char** argv) {
    g_runtime_path = argv[2];
    void* bridge = dlopen(argv[1], RTLD_NOW);
    Check("the bridge does not load", bridge != nullptr);
    const auto* itf = static_cast<const NativeBridgeCallbacks*>(dlsym(bridge, "NativeBridgeItf"));

    Child("an app child", [&] {
        Check("the child has no descriptor on the runtime", Held() == 1);
        // Processes the child makes itself get nothing new.
        Child("the child's own child", [] { Check("it holds more than it inherited", Held() == 1); });
        Check("the child's fork changed its descriptor", Held() == 1);
        Check("unlink", unlink(g_runtime_path) == 0);  // the unmount
        Check("initialize", itf->initialize(nullptr, nullptr, "arm"));
        Check("the runtime did not start from the descriptor", getenv("RUNTIME_STARTED") != nullptr);
        Check("the descriptor stays open after the load", Held() == 0);
        Child("a fork after initialize", [] { Check("it got a descriptor", Held() == 0); });
    });
    Check("the zygote holds a descriptor after fork", Held() == 0);

    // The child removed the file: the next fork finds none. The bridge is then a stub, not a crash.
    Child("a child without a runtime file", [&] {
        Check("initialize without a runtime", itf->initialize(nullptr, nullptr, "arm"));
        Check("a library loads without a runtime", itf->loadLibrary("/x/lib/arm/a.so", 0) == nullptr);
    });

    FILE* file = fopen(g_runtime_path, "w");
    Check("rewrite", file != nullptr && fclose(file) == 0);
    Child("a child that ART takes the bridge from", [&] {
        Check("no descriptor", Held() == 1);
        dlclose(bridge);
        Check("the unloaded bridge left its descriptor open", Held() == 0);
    });
    return 0;
}
"""


def handover(_):
    folder = tempfile.mkdtemp(prefix="tb32-bridge-")
    try:
        for name, text in dict(STUBS, **{"linker.cpp": LINKER, "runtime.cpp": RUNTIME, "zygote.cpp": ZYGOTE}).items():
            path = os.path.join(folder, name)
            os.makedirs(os.path.dirname(path), exist_ok=True)
            with open(path, "w") as f:
                f.write(text)
        java = os.path.dirname(shutil.which("javac") and os.path.realpath(shutil.which("javac")))[: -len("/bin")]
        runtime = os.path.join(folder, "libtb32_runtime.so")
        bridge = os.path.join(folder, "libtb32nb.so")
        build = ["c++", "-std=c++20", "-g", "-w", "-I" + folder, "-I" + os.path.dirname(SOURCE), "-I" + java + "/include",
                 "-I" + java + "/include/linux"]
        subprocess.run(build + ["-shared", "-fPIC", os.path.join(folder, "runtime.cpp"), "-o", runtime], check=True)
        subprocess.run(build + ["-shared", "-fPIC", '-DTB32_RUNTIME_PATH="%s"' % runtime, SOURCE,
                                os.path.join(folder, "linker.cpp"), "-o", bridge, "-ldl", "-lpthread"], check=True)
        zygote = os.path.join(folder, "zygote")
        subprocess.run(build + [os.path.join(folder, "zygote.cpp"), "-o", zygote, "-ldl"], check=True)
        run = subprocess.run([zygote, bridge, runtime], stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=60)
        if run.returncode != 0:
            return "exit %d: %s %s" % (run.returncode, run.stdout.decode()[-400:], run.stderr.decode()[-400:])
    finally:
        shutil.rmtree(folder)


prop.check("bridge: an app child loads the runtime after its mounts are gone", 1, handover)
prop.finish()
