# Throwback32 file, GPL-3; see COPYING.
"""Checks, without a device, that an app's 32-bit libraries can be loaded by the
guest linker: every DT_NEEDED library exists (the app's own, the guest sysroot
or a platform shim) and every strong undefined symbol is exported somewhere in
the library's DT_NEEDED tree. Weak misses are listed too: they load as null,
which is what the platform answers for an API newer than the shims' level.

Usage:
  check_guest_imports.py [--build build/arm64] <apk or split folder>...

A folder means every *.apk in it (a split install). Needs the NDK's llvm-nm and
llvm-readelf (ANDROID_NDK_ROOT).
"""

from __future__ import annotations

import argparse
import collections
import glob
import os
import subprocess
import sys
import tempfile
import zipfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ABIS = ("lib/armeabi-v7a/", "lib/armeabi/")


def tool(name: str) -> str:
    ndk = os.environ.get("ANDROID_NDK_ROOT", "")
    found = glob.glob(os.path.join(ndk, "toolchains", "llvm", "prebuilt", "*", "bin", name))
    if not found:
        raise SystemExit(f"{name}: not found; set ANDROID_NDK_ROOT")
    return found[0]


def needed(path: str) -> list[str]:
    out = subprocess.run([tool("llvm-readelf"), "-d", path], capture_output=True, text=True).stdout
    return [line.split("[")[1].split("]")[0] for line in out.splitlines() if "(NEEDED)" in line]


def symbols(path: str) -> tuple[set[str], dict[str, str]]:
    out = subprocess.run([tool("llvm-nm"), "-D", "--no-sort", path], capture_output=True,
                         text=True).stdout
    defined: set[str] = set()
    undefined: dict[str, str] = {}
    for line in out.splitlines():
        parts = line.split()
        if len(parts) == 2 and parts[0] in ("U", "w", "v"):
            undefined[parts[1].split("@")[0]] = parts[0]
        elif len(parts) == 3:
            defined.add(parts[2].split("@")[0])
    return defined, undefined


def app_libraries(target: str, scratch: str) -> dict[str, str]:
    apks = sorted(glob.glob(os.path.join(target, "*.apk"))) if os.path.isdir(target) else [target]
    found: dict[str, str] = {}
    for abi in ABIS:
        for apk in apks:
            with zipfile.ZipFile(apk) as archive:
                for entry in archive.namelist():
                    if entry.startswith(abi) and entry.endswith(".so"):
                        name = os.path.basename(entry)
                        path = os.path.join(scratch, name)
                        with open(path, "wb") as handle:
                            handle.write(archive.read(entry))
                        found[name] = path
        if found:
            break  # one ABI per install, v7a first, as the container picks
    return found


def check(target: str, platform: dict[str, str], exports: dict[str, set[str]]) -> int:
    print(f"== {target}")
    problems = 0
    with tempfile.TemporaryDirectory() as scratch:
        app = app_libraries(target, scratch)
        if not app:
            print("  no 32-bit ARM libraries")
            return 0
        info = {name: (needed(path), symbols(path)) for name, path in app.items()}
        known = dict(exports)
        for name, (_, (defined, _)) in info.items():
            known[name] = defined
        absent_count: collections.Counter[str] = collections.Counter()
        for name in sorted(info):
            deps, (_, undefined) = info[name]
            absent = [dep for dep in deps if dep not in known]
            tree: list[str] = []
            queue = list(deps)
            while queue:
                library = queue.pop(0)
                if library in tree or library not in known:
                    continue
                tree.append(library)
                queue += info[library][0] if library in info else needed(platform[library])
            pool: set[str] = set()
            for library in tree:
                pool |= known[library]
            strong = sorted(s for s, kind in undefined.items() if kind == "U" and s not in pool)
            weak = sorted(s for s, kind in undefined.items() if kind != "U" and s not in pool)
            absent_count.update(absent)
            if absent or strong:
                problems += 1
                print(f"  FAIL {name}: missing libraries {absent}; "
                      f"{len(strong)} unresolved: {' '.join(strong)}")
            if weak:
                print(f"  weak, null at run time, {name}: {' '.join(weak)}")
        print(f"  {len(info)} libraries, {problems} cannot load")
    return problems


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--build", default=os.path.join(ROOT, "build", "arm64"))
    parser.add_argument("targets", nargs="+")
    arguments = parser.parse_args()
    platform: dict[str, str] = {}
    for directory in (os.path.join(ROOT, "runtime", "sysroot", "armeabi-v7a", "lib"),
                      os.path.join(arguments.build, "shims", "lib")):
        for path in glob.glob(os.path.join(directory, "*.so")):
            platform[os.path.basename(path)] = path
    exports = {name: symbols(path)[0] for name, path in platform.items()}
    failed = sum(check(target, platform, exports) for target in arguments.targets)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
