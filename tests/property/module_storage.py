#!/usr/bin/env python3
# Throwback32 file, GPL-3.0-or-later; see LICENSE.
"""Which refused creates make a game ask for old-style storage (module/src/runtime/storage_access.h): only those on
the user's own shared storage, outside the folders every app may make files in."""

import os
import shutil
import subprocess
import tempfile

import module_common as prop

HARNESS = r"""
#include <cstdio>
#include "storage_access.h"
int main(int argc, char** argv) {
    for (int i = 1; i < argc; ++i) {
        std::printf("%d\n", tb32::OutsideAllowedFolders(argv[i], 10) ? 1 : 0);
    }
}
"""
ROOTS = ["/sdcard", "/mnt/sdcard", "/storage/self/primary", "/storage/emulated/10"]
ELSEWHERE = ["/storage/emulated/0", "/storage/emulated/100", "/storage/1234-ABCD", "/data/data/a.game/files",
             "/sdcardx", "/system", "sdcard", ""]
ALLOWED = ["Android", "Music", "Podcasts", "Ringtones", "Alarms", "Notifications", "Pictures", "Movies", "Download",
           "DCIM", "Documents", "Audiobooks", "Recordings"]
OWN = ["Minetest", "games", "Downloads", "Android2", ".hidden", "save.dat", "a b"]


def cases(random):
    paths, wanted = [], []
    for _ in range(200):
        ours = random.random() < 0.8
        root = random.choice(ROOTS if ours else ELSEWHERE)
        allowed = random.random() < 0.5
        first = random.choice(ALLOWED if allowed else OWN)
        if random.random() < 0.3:
            first = first.swapcase()
        rest = "".join("/" + random.choice(["world", "Download", "map.sqlite"]) for _ in range(random.randrange(3)))
        spelled = root + random.choice(["/", "//", "/./", "/Download/../"]) + first + rest
        paths.append(spelled)
        wanted.append(ours and not allowed)
    # The root itself, and a way out of it, are nobody's folder.
    paths += ["/sdcard", "/sdcard/", "/sdcard/Minetest/..", "/sdcard/../data/x"]
    wanted += [False] * 4
    return paths, wanted


def body(random):
    paths, wanted = cases(random)
    got = subprocess.run([program] + paths, stdout=subprocess.PIPE, check=True).stdout.decode().split()
    for path, want, answer in zip(paths, wanted, got):
        if (answer == "1") != want:
            return "%r: asks=%s, not %s" % (path, answer == "1", want)


folder = tempfile.mkdtemp(prefix="tb32-storage-")
try:
    with open(os.path.join(folder, "harness.cpp"), "w") as f:
        f.write(HARNESS)
    program = os.path.join(folder, "harness")
    java = os.path.realpath(shutil.which("javac"))[: -len("/bin/javac")]
    subprocess.run(["c++", "-std=c++20", "-g", "-fsanitize=address,undefined", "-I" + java + "/include",
                    "-I" + java + "/include/linux", "-I" + os.path.join(prop.ROOT, "module/src/runtime"),
                    os.path.join(folder, "harness.cpp"), "-o", program], check=True)
    prop.check("storage: only the user's own folders on shared storage make a game ask", 20, body)
finally:
    shutil.rmtree(folder)
prop.finish()
