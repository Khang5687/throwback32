#!/usr/bin/env python3
# Throwback32 file, GPL-3.0-or-later; see LICENSE.
"""What the module tells Android on a OnePlus (the props of common.sh, the zygote's --abi-list of tb32_launcher.c)
against the platform's own two rules: which zygote starts an app, and which of its library folders it loads."""

import os
import shutil
import subprocess
import tempfile

import module_common as prop

SRC = os.path.join(prop.ROOT, "module")
ISA = {"armeabi": "arm", "armeabi-v7a": "arm", "arm64-v8a": "arm64"}  # VMRuntime.ABI_TO_INSTRUCTION_SET_MAP
STOCK_ABIS = ["arm64-v8a"]


def announced():
    """The props the module sets."""
    text = subprocess.run(["sh", "-c", '. "$0"; echo "$TB32_PROPS"', os.path.join(SRC, "ksu/common.sh")],
                          stdout=subprocess.PIPE, check=True).stdout.decode()
    return dict(line.split("=", 1) for line in text.splitlines())


def zygote_abis():
    """The last --abi-list of the command tb32_launcher becomes; ZygoteInit keeps the last one."""
    folder = tempfile.mkdtemp(prefix="tb32-abi-")
    try:
        os.mkdir(os.path.join(folder, "android"))
        with open(os.path.join(folder, "android/log.h"), "w") as f:
            f.write("#define ANDROID_LOG_INFO 4\n#define ANDROID_LOG_ERROR 6\n#define __android_log_print(...) ((void)0)\n")
        with open(os.path.join(folder, "main.c"), "w") as f:
            f.write('#include <stdio.h>\n#include <stdlib.h>\n#include <unistd.h>\n'
                    'static int tell(char* const* args) { while (*args) puts(*args++); exit(0); }\n'
                    '#define execv(path, args) tell(args)\n#include "%s"\n'
                    % os.path.join(SRC, "src/launcher/tb32_launcher.c"))
        out = os.path.join(folder, "launcher")
        subprocess.run(["cc", "-w", "-I", folder, "-o", out, os.path.join(folder, "main.c")], check=True)
        args = subprocess.run([out], stdout=subprocess.PIPE, check=True).stdout.decode().split("\n")
    finally:
        shutil.rmtree(folder)
    return [a for a in args if a.startswith("--abi-list=")][-1].split("=", 1)[1].split(",")


PROPS = announced()
ZYGOTES = {"zygote": STOCK_ABIS, "zygote_secondary": zygote_abis()}


def start(random):
    # An armeabi app installed, and no zygote took it: "Unsupported zygote ABI: armeabi".
    abis = PROPS["ro.product.cpu.abilist"].split(",")
    built = random.sample(sorted(ISA), random.randint(1, 3))
    abi = next((a for a in abis if a in built), None)  # PackageManager: the phone's first ABI the app has
    if abi is None:
        return "an app with %s cannot be installed, the phone lists %s" % (built, abis)
    name = next((z for z, takes in ZYGOTES.items() if abi in takes), None)  # ZygoteProcess.openZygoteSocketIfNeeded
    if name != ("zygote" if ISA[abi] == "arm64" else "zygote_secondary"):
        return "an app with %s runs as %s, its zygote is %s of %s" % (built, abi, name, ZYGOTES)


def libraries(random):
    # ro.dalvik.vm.isa.arm=arm64 made 64-bit processes of WebView and Play services load their 32-bit libraries.
    primary, secondary = random.sample(sorted(ISA), 2)
    if ISA[primary] == ISA[secondary]:
        return None
    process = random.choice([ISA[primary], ISA[secondary]])
    # LoadedApk.adjustNativeLibraryPaths: the secondary folder when its ISA, or what the prop maps it to, is ours.
    # A 32-bit app of ours runs in the arm64 runtime and never comes here with two ABIs.
    second = ISA[secondary]
    second = PROPS.get("ro.dalvik.vm.isa." + second, "") or second
    loads = secondary if process == second else primary
    if ISA[loads] != process:
        return "a %s process of an app with %s first and %s second loads the %s libraries" % (
            process, primary, secondary, loads)


prop.check("every app the props let in finds its zygote", 60, start)
prop.check("a process loads the libraries of its own kind", 60, libraries)
prop.finish()
