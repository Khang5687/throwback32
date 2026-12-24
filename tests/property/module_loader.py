#!/usr/bin/env python3
# Throwback32 file, GPL-3.0-or-later; see LICENSE.
"""Whose classes a game's native methods are bound to in the root module: those of the class loader that loads
the library. The Blockheads loads a library without one Java_* function first, on a thread whose context class
loader knows none of the game's classes (it has a sharedUserId), and all its native methods stayed unbound.

LibraryClassLoader of tb32_runtime.cpp in a real Java VM, inside a library's JNI_OnLoad: FindClass looks there
in the loader of the class that called System.load, as in ART. The game's class is in a loader of its own.

On Android Class.getClassLoader answers a BootClassLoader for a boot class, where a JVM answers null. The function
took that one for the game's, on the phone only; so the JVM here answers as Android does."""

import os
import shutil
import subprocess
import tempfile

import module_common as prop

SOURCE = os.path.join(prop.ROOT, "module/src/runtime/tb32_runtime.cpp")
PARTS = (("void ClearException(", "// VMRuntime.getRuntime()"),
         ('// "Java_com_foo_Bar_1Baz_run__I"', "std::string FileName("))
HARNESS = r"""
#include <jni.h>
#include <stdlib.h>

#include <algorithm>
#include <sstream>
#include <string>
#include <vector>

namespace armbat {
struct GuestContainer {
    struct GuestExport {
        std::string symbol;
    };
    std::vector<GuestExport> exports;
    const std::vector<GuestExport>& BionicExports() const { return exports; }
};
}  // namespace armbat
armbat::GuestContainer g_world;
armbat::GuestContainer* g_container = &g_world;

#include "part0.inc"
#include "part1.inc"

// Android's Class.getClassLoader.
const JNINativeInterface_* g_jvm;
jmethodID g_get_loader;
jobject g_boot;

jobject JNICALL AndroidCall(JNIEnv* env, jobject object, jmethodID method, va_list args) {
    jobject result = g_jvm->CallObjectMethodV(env, object, method, args);
    return result == nullptr && method == g_get_loader && !g_jvm->ExceptionCheck(env) ? g_jvm->NewLocalRef(env, g_boot)
                                                                                      : result;
}

extern "C" JNIEXPORT jint JNICALL JNI_OnLoad(JavaVM* vm, void*) {
    JNIEnv* env = nullptr;
    vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6);
    g_get_loader = env->GetMethodID(env->FindClass("java/lang/Class"), "getClassLoader", "()Ljava/lang/ClassLoader;");
    jclass starts = env->FindClass("Main");
    g_boot = env->NewGlobalRef(
        env->GetStaticObjectField(starts, env->GetStaticFieldID(starts, "boot", "Ljava/lang/ClassLoader;")));
    g_jvm = env->functions;
    static JNINativeInterface_ android = *g_jvm;
    android.CallObjectMethodV = AndroidCall;
    env->functions = &android;
    std::istringstream names(getenv("EXPORTS"));
    for (std::string name; names >> name;) {
        g_world.exports.push_back({name});
    }
    std::string from;
    jobject loader = LibraryClassLoader(env, &from);
    env->functions = g_jvm;
    if (env->ExceptionCheck()) {
        env->ExceptionDescribe();
        abort();
    }
    jclass main = env->FindClass("Main");
    env->SetStaticObjectField(main, env->GetStaticFieldID(main, "found", "Ljava/lang/Object;"), loader);
    env->SetStaticObjectField(main, env->GetStaticFieldID(main, "from", "Ljava/lang/String;"),
                              env->NewStringUTF(from.c_str()));
    return JNI_VERSION_1_6;
}
"""
MAIN = """
import java.net.*;
import java.io.File;

public class Main {
    public static final ClassLoader boot = new ClassLoader(null) {};
    public static Object found;
    public static String from;

    // args: the game's folder, the library, how deep the game's own call is
    public static void main(String[] args) throws Exception {
        final ClassLoader game = new URLClassLoader(new URL[] {new File(args[0]).toURI().toURL()});
        final Class<?> type = Class.forName("com.example.game_x.Libs", true, game);
        final Throwable[] thrown = new Throwable[1];
        Thread thread = new Thread(() -> {
            try {
                type.getMethod("load", String.class, int.class).invoke(null, args[1], Integer.parseInt(args[2]));
            } catch (Throwable e) {
                thrown[0] = e;
            }
        });
        // As LoadedApk's WarningContextClassLoader: the boot classes and no more.
        thread.setContextClassLoader(new ClassLoader(null) {});
        thread.start();
        thread.join();
        if (thrown[0] != null) throw new RuntimeException(thrown[0]);
        System.out.println((found == game ? "game" : String.valueOf(found)) + " " + from);
    }
}
"""
GAME = """
package com.example.game_x;

public class Libs {
    public static class Natives {}

    public static void load(String path, int depth) {
        if (depth > 0) {
            load(path, depth - 1);
        } else {
            System.load(path);
        }
    }
}
"""


def build(folder):
    with open(SOURCE) as f:
        text = f.read()
    for index, (first, last) in enumerate(PARTS):
        with open(os.path.join(folder, "part%d.inc" % index), "w") as f:
            f.write(text[text.index(first):text.index(last)])
    for name, content in (("harness.cpp", HARNESS), ("Main.java", MAIN), ("Libs.java", GAME)):
        with open(os.path.join(folder, name), "w") as f:
            f.write(content)
    java = os.path.dirname(os.path.dirname(os.path.realpath(shutil.which("javac"))))
    subprocess.run(["c++", "-std=c++20", "-g", "-shared", "-fPIC", "-I", java + "/include", "-I",
                    java + "/include/linux", os.path.join(folder, "harness.cpp"), "-o",
                    os.path.join(folder, "libfirst.so")], check=True)
    subprocess.run(["javac", "-d", os.path.join(folder, "main"), os.path.join(folder, "Main.java")], check=True)
    subprocess.run(["javac", "-d", os.path.join(folder, "game"), os.path.join(folder, "Libs.java")], check=True)


def loader(random):
    # What the libraries open so far export: names of the game's classes, of boot classes, of classes nobody has.
    names = {"game": "Java_com_example_game_1x_Libs_run", "inner": "Java_com_example_game_1x_Libs_00024Natives_run",
             "boot": "Java_java_lang_String_run", "none": "Java_com_other_sdk_deep_Thing%d_run", "odd": "Java_x"}
    kinds = [random.choice(list(names)) for _ in range(random.choice([0, 0, 1, 2, 5, 40]))]
    exports = [names[kind] % index if "%d" in names[kind] else names[kind] for index, kind in enumerate(kinds)]
    run = subprocess.run(["java", "-Xcheck:jni", "-Xshare:auto", "-XX:TieredStopAtLevel=1", "-cp",
                          os.path.join(folder, "main"), "Main", os.path.join(folder, "game") + "/",
                          os.path.join(folder, "libfirst.so"), str(random.randrange(4))],
                         stdout=subprocess.PIPE, stderr=subprocess.PIPE, env=dict(os.environ, EXPORTS=" ".join(exports)))
    lines = run.stdout.decode().splitlines()
    if run.returncode != 0 or lines != ["game com/example/game_x/Libs"]:
        return "exports %s: exit %d, %s %s" % (kinds, run.returncode, lines, run.stderr.decode()[-300:])


if shutil.which("javac") is None:
    print("SKIP loader: no javac")
    prop.finish()
folder = tempfile.mkdtemp(prefix="tb32-loader-")
try:
    build(folder)
    prop.check("loader: native methods belong to the game's own class loader", 24, loader, workers=4)
finally:
    shutil.rmtree(folder)
prop.finish()
