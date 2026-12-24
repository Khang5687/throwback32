#!/usr/bin/env python3
# Throwback32 file, GPL-3.0-or-later; see LICENSE.
"""The libraries a game loads in the root module: whatever file comes first, the guest world starts with the
game's own APK, once, and a copy of one of the game's libraries is that library. Asphalt 8's installer loads a
copy from temp/<random>/ before any library of its lib folder, and the module refused it: no world yet.

The code is two parts of tb32_runtime.cpp, with a made-up guest world that writes down what it is asked for, on
made-up installs: libraries unpacked to lib/arm or left in the APK, one APK or a split install, and loads by
System.loadLibrary's path, by the path of a copy, of a changed copy and of a file of no library's name."""

import os
import shutil
import subprocess
import tempfile

import module_common as prop

SOURCE = os.path.join(prop.ROOT, "module/src/runtime/tb32_runtime.cpp")
PARTS = (("std::string FileName(", "// Another APK's library, by its arm64 build"),
         ("void* LoadLibrary(", "void* GetTrampoline("))
HARNESS = r"""
#include <dlfcn.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <cstdint>
#include <cstdio>
#include <mutex>
#include <string>
#include <vector>

struct JNIEnv {};
#define RT_LOG(...) (void)0
#define RT_WARN(...) (void)0

std::recursive_mutex g_mutex;
std::string g_error, g_package, g_loaded_apk;

namespace armbat {
class GuestContainer {
public:
    struct GuestExport {};
    struct GuestFile {
        std::uint32_t handle = 0, on_load = 0;
        std::vector<GuestExport> exports;
    };
    // The library's file in the install says the same as this one: a copy.
    bool IsArchiveCopy(const std::string& path) const {
        const std::string own = getenv("OWN");
        return Read(path) == Read(own + "/" + path.substr(path.rfind('/') + 1)) && !Read(path).empty();
    }
    std::string LateLibraryPath(const std::string& name) const {
        return (":" + std::string(getenv("LATE")) + ":").find(":" + name + ":") != std::string::npos ? "late/" + name : "";
    }
    bool OpenGuestFile(const std::string& path, GuestFile*, std::string*) {
        printf("open %s\n", path.c_str());
        return true;
    }

private:
    static std::string Read(const std::string& path) {
        std::string text(100, '\0');
        FILE* file = fopen(path.c_str(), "rb");
        text.resize(file != nullptr ? fread(text.data(), 1, text.size(), file) : 0);
        if (file != nullptr) {
            fclose(file);
        }
        return text;
    }
};
}  // namespace armbat

armbat::GuestContainer* g_container = nullptr;

struct LibraryHandle {
    std::string path, name;
    bool from_apk = true;
    std::uint32_t on_load = 0;
    std::vector<armbat::GuestContainer::GuestExport> exports;
    void* host = nullptr;
};

namespace tb32 {
void AccelerateStartingActivities(JNIEnv*) {}
}
bool SwitchedOff(const char*) { return false; }
void SetError(const std::string& text) { g_error = text; }
JNIEnv* CurrentEnv() {
    static JNIEnv env;
    return &env;
}
void* LoadArm64Twin(const std::string&, const std::string&) { return nullptr; }
bool EnsureContainer(JNIEnv*, const std::string& apk) {
    if (g_container == nullptr) {
        printf("start %s\n", apk.c_str());
        g_container = new armbat::GuestContainer;
        g_loaded_apk = apk;
    }
    return true;
}
#include "part0.inc"
#include "part1.inc"

// argv: the package, the class loader's library paths, then the files it loads.
int main(int argc, char** argv) {
    g_package = argv[1];
    for (int index = 3; index < argc; ++index) {
        auto* library = static_cast<LibraryHandle*>(LoadLibrary(argv[index], 0, argv[2]));
        if (library == nullptr) {
            printf("refused %s\n", g_error.c_str());
        } else if (library->from_apk) {
            printf("own %s\n", library->name.c_str());
        }
    }
    return 0;
}
"""
ARM = b"\x7fELF\x01\x01\x01" + b"\0" * 11 + b"\x28\0"


def build(folder):
    with open(SOURCE) as f:
        text = f.read()
    for index, (first, last) in enumerate(PARTS):
        with open(os.path.join(folder, "part%d.inc" % index), "w") as f:
            f.write(text[text.index(first):text.index(last)])
    with open(os.path.join(folder, "harness.cpp"), "w") as f:
        f.write(HARNESS)
    program = os.path.join(folder, "harness")
    subprocess.run(["c++", "-std=c++20", "-g", "-fsanitize=address,undefined", os.path.join(folder, "harness.cpp"),
                    "-o", program], check=True)
    return program


def write(path, content):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "wb") as f:
        f.write(content)


def loads(random):
    root = tempfile.mkdtemp(dir=folder)
    package = random.choice(["com.example.game", "org.a", "com.example.game.HEP"])
    app = "%s/app/~~x==/%s-y==" % (root, package)
    apks = ["base.apk"] + ["split_config.armeabi_v7a.apk"] * (random.random() < 0.4)
    for apk in apks:
        write(app + "/" + apk, b"PK")
    holder = apks[-1]  # the APK with the libraries
    unpacked = random.random() < 0.5
    names = ["lib%s.so" % name for name in "abcd"[:random.randrange(1, 5)]]
    content = {name: ARM + name.encode() for name in names}
    own = app + "/lib/arm" if unpacked else root + "/own"
    for name in names:
        write(own + "/" + name, content[name])
    late = [name for name in names if random.random() < 0.3]
    paths = [app + "/lib/arm"] + ["%s/%s!/lib/armeabi-v7a" % (app, apk) for apk in apks]
    if random.random() < 0.3:  # a class loader of another APK's code comes with that APK's folder first
        paths.insert(0, root + "/app/com.google.android.webview-z==/base.apk!/lib/armeabi-v7a")

    arguments, wanted = [], []
    for step in range(random.randrange(1, 6)):
        name, kind = random.choice(names), random.choice(["name", "name", "copy", "changed", "new"])
        if kind == "name":  # System.loadLibrary: findLibrary's answer
            path = own + "/" + name if unpacked else "%s/%s!/lib/armeabi-v7a/%s" % (app, holder, name)
        else:
            path = "%s/data/%s/files/temp/%d/%s" % (root, package, step, name if kind != "new" else "libnew.so")
            write(path, content[name] + (b"!" if kind == "changed" else b"new" if kind == "new" else b""))
        arguments.append(path)
        if kind in ("changed", "new"):
            wanted.append("open " + path)
        else:
            wanted.append("open late/" + name if name in late else "own " + name)
    run = subprocess.run([program, package, ":".join(paths)] + arguments, stdout=subprocess.PIPE,
                         stderr=subprocess.PIPE,
                         env=dict(os.environ, ASAN_OPTIONS="detect_leaks=0", OWN=own, LATE=":".join(late)))
    shutil.rmtree(root)
    if run.returncode != 0:
        return "exit %d, %s" % (run.returncode, run.stderr.decode()[-400:])
    lines = run.stdout.decode().splitlines()
    starts = [app + "/" + apk for apk in apks]
    if not lines or not lines[0].startswith("start ") or lines[0][6:] not in starts:
        return "%s: the world did not start with the game's APK: %s" % (arguments, lines[:1])
    if lines[1:] != wanted:
        return "%s: got %s, not %s" % (arguments, lines[1:], wanted)


folder = tempfile.mkdtemp(prefix="tb32-load-")
try:
    program = build(folder)
    prop.check("load: a game's first library may come from anywhere", 150, loads)
finally:
    shutil.rmtree(folder)
prop.finish()
