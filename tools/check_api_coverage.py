# Throwback32 file, GPL-3.0-or-later; see LICENSE.
"""Compares every function and object Android's own armeabi-v7a libraries have
offered to apps since API 9 with what the container serves.

The API lists are the NDK's stub libraries (API 21 and up) and, for the levels
newer NDKs dropped, tools/android_api_9_19.txt (written by --legacy from the
stubs of NDK r14b). What is served is read from a build: the guest sysroot, the
platform shims, the global guest libraries and c.so (runtime/guest/newer.c),
and the names of the HLE registry (check_guest_imports.py).

  code     real ARM code or data in the guest
  handled  a trap the container implements or forwards
  refused  a trap that answers the error its documentation gives, logged once;
           for most only a strong import finds it, dlsym answers null
  silent   a trap nobody answers: returns 0 and logs "hle: unimplemented"
  missing  no library has the name: a strong import stops the app's library
           from loading, and dlsym answers null

Usage:
  check_api_coverage.py [--build build/arm64] [--out table.md] [--strict]
  check_api_coverage.py --legacy NDK_R14B_STUBS   (a folder of <api>/*.so)

The build needs the targets guest_shims, guest_net, guest_props, guest_compat,
gles_thunks and vulkan_thunks (armbat_core builds them all). --strict exits
with 1 when a name the newest level still has is missing, or any is silent. Needs ANDROID_NDK_ROOT for the stubs,
or --ndk.
"""

from __future__ import annotations

import argparse
import collections
import glob
import importlib.util
import os
import re
import sys

import guest_elf
from check_guest_imports import ROOT, Platform, read_file

LEGACY = os.path.join(ROOT, "tools", "android_api_9_19.txt")
LIBRARIES = """libc libm libdl libstdc++ libz liblog libandroid libjnigraphics libEGL libGLESv1_CM
libGLESv2 libGLESv3 libOpenSLES libOpenMAXAL libmediandk libaaudio libcamera2ndk libvulkan
libnativewindow libsync libbinder_ndk libneuralnetworks libicu libamidi libnativehelper""".split()
KINDS = ("code", "handled", "refused", "silent", "missing")
# What a linker puts into every library; no app imports it from another one.
LINKER_NAMES = frozenset("""_end _edata __bss_start __bss_start__ __bss_end__ _bss_end__ __end__
__data_start _init _fini _DYNAMIC _GLOBAL_OFFSET_TABLE_ __exidx_start __exidx_end""".split())

# library -> name -> (first level, last level, is a function)
Api = dict[str, dict[str, tuple[int, int, bool]]]


def add_level(api: Api, level: int, library: str, defined: dict[str, bool]) -> None:
    names = api.setdefault(library, {})
    for name, function in defined.items():
        if name in LINKER_NAMES or re.fullmatch(r"LIBC(_[A-Z0-9]+)?", name):
            continue
        first, last, _ = names.get(name, (level, level, function))
        names[name] = (min(first, level), max(last, level), function)


def read_stubs(api: Api, root: str, wanted: range | None = None) -> list[int]:
    levels = sorted(int(name) for name in os.listdir(root) if name.isdigit())
    for level in levels:
        if wanted is not None and level not in wanted:
            continue
        for library in LIBRARIES:
            path = os.path.join(root, str(level), library + ".so")
            if os.path.isfile(path):
                add_level(api, level, library, read_file(path).defined)
    return levels


def write_legacy(root: str) -> None:
    api: Api = {}
    read_stubs(api, root, range(9, 20))
    with open(LEGACY, "w", encoding="ascii", newline="\n") as handle:
        handle.write("# Throwback32 file, GPL-3.0-or-later; see LICENSE.\n"
                     "# Names the armeabi-v7a stub libraries of NDK r14b export at API 9 to 19, written by\n"
                     "# tools/check_api_coverage.py --legacy. <library> <first>-<last> <function|object> names...\n")
        for library in LIBRARIES:
            groups = collections.defaultdict(list)
            for name, (first, last, function) in api.get(library, {}).items():
                groups[first, last, function].append(name)
            for (first, last, function), names in sorted(groups.items()):
                handle.write(f"{library} {first}-{last} {'function' if function else 'object'} "
                             f"{' '.join(sorted(names))}\n")


def read_legacy(api: Api) -> None:
    with open(LEGACY, encoding="ascii") as handle:
        for line in handle:
            if line.startswith("#"):
                continue
            library, levels, kind, *names = line.split()
            for level in levels.split("-"):
                add_level(api, int(level), library, {name: kind == "function" for name in names})


def classify(platform: Platform, traps: dict[str, str], library: str, name: str) -> str:
    alias = "_" + name[1:]
    if alias in platform.real:
        function = any(have.defined.get(alias, False) for have in platform.libraries.values())
        return "silent" if function and name not in platform.served else "refused"
    provider = platform.libraries.get(library + ".so")
    newer = platform.libraries.get("c.so")
    if provider is None:
        return "missing"
    if name in platform.traps:
        trap = True
        if name not in provider.defined and (newer is None or name not in newer.defined):
            return "missing"
    elif name in platform.global_exports or name in provider.defined:
        trap = library + ".so" in platform.shims and provider.defined.get(name, False) \
            and name not in platform.global_exports
    elif newer is not None and name in newer.defined:
        # libc's newer calls are code; a platform library's are traps.
        trap = library + ".so" in platform.shims
    else:
        return "missing"
    if not trap:
        return "code"
    name = traps.get(name, name)
    if name in platform.refused:
        return "refused"
    return "handled" if name in platform.served else "silent"


def trap_names(source_root: str) -> dict[str, str]:
    """Shim functions that trap under another name (that tree's generator)."""
    path = os.path.join(source_root, "tools", "gen_platform_shims.py")
    spec = importlib.util.spec_from_file_location("shim_generator", path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return getattr(module, "TRAP_NAMES", {})


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--build", default=os.path.join(ROOT, "build", "arm64"))
    parser.add_argument("--source", default=ROOT, help="source tree of that build")
    parser.add_argument("--ndk", default=os.environ.get("ANDROID_NDK_ROOT", ""))
    parser.add_argument("--out", help="write the table and every name that is not served")
    parser.add_argument("--strict", action="store_true")
    parser.add_argument("--legacy", metavar="STUBS", help="write tools/android_api_9_19.txt")
    arguments = parser.parse_args()
    if arguments.legacy:
        write_legacy(arguments.legacy)
        return 0

    stubs = glob.glob(os.path.join(arguments.ndk, "toolchains", "llvm", "prebuilt", "*", "sysroot",
                                   "usr", "lib", "arm-linux-androideabi"))
    if not stubs:
        raise SystemExit("no NDK stub libraries; set ANDROID_NDK_ROOT")
    api: Api = {}
    read_legacy(api)
    levels = read_stubs(api, stubs[0])
    platform = Platform(arguments.build, arguments.source)
    traps = trap_names(arguments.source)

    lines = [f"API 9 to {levels[-1]}, armeabi-v7a.", "",
             "| library | names | " + " | ".join(KINDS) + " |",
             "|---|" + "---|" * (len(KINDS) + 1)]
    total: collections.Counter[str] = collections.Counter()
    gaps = 0
    details: list[str] = []
    for library in LIBRARIES:
        found = collections.defaultdict(list)
        for name, (first, last, _) in sorted(api[library].items()):
            found[classify(platform, traps, library, name)].append((name, first, last))
        counts = {kind: len(found[kind]) for kind in KINDS}
        total.update(counts)
        gaps += counts["silent"] + sum(last == levels[-1] for _, _, last in found["missing"])
        served = "" if {library + ".so", "_" + library[1:] + ".so"} & platform.libraries.keys() else " (no such library)"
        lines.append(f"| {library}{served} | {len(api[library])} | "
                     + " | ".join(str(counts[kind]) for kind in KINDS) + " |")
        for kind in ("missing", "silent", "refused"):
            by_level = collections.defaultdict(list)
            for name, first, last in found[kind]:
                by_level[first, last].append(name)
            for (first, last), names in sorted(by_level.items()):
                until = "" if last == levels[-1] else f", gone after {last}"
                details.append(f"- {library} {kind}, API {first}{until}: {' '.join(names)}")
    lines.append(f"| all | {sum(total.values())} | "
                 + " | ".join(str(total[kind]) for kind in KINDS) + " |")
    print("\n".join(lines))
    if arguments.out:
        with open(arguments.out, "w", encoding="utf-8") as handle:
            handle.write("\n".join(lines) + "\n\n" + "\n".join(details) + "\n")
    return 1 if arguments.strict and gaps else 0


if __name__ == "__main__":
    sys.exit(main())
