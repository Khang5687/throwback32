# Throwback32 file, GPL-3.0-or-later; see LICENSE.
"""Checks, without a device, that an app's 32-bit libraries can be loaded by the
guest linker and what the container answers for what they import.

Load check: every DT_NEEDED library exists (the app's own, the guest sysroot
or a platform shim) and every strong undefined symbol is exported somewhere in
the library's DT_NEEDED tree or by the global group (the container's -z global
guest libraries in <build>/guest, loaded before the application: resolver,
properties, fast calls). Weak misses are listed too: they load as null,
which is what the platform answers for an API newer than the shims' level.

Served check: a platform shim exports the whole Android API of its library,
and a call the container's HLE registry has no entry for returns 0 and logs
"hle: unimplemented". An import that binds to such a shim function is listed
as unserved. A shim function name that sits in a library's strings without
being imported is listed as a possible dlsym/GetProcAddress lookup (GL, EGL
and Vulkan loaders find their calls that way). The registry's names are read
from the HLE sources (string literals in runtime/src/hle and the generated
Vulkan table), not from a running registry, so a name built at run time would
be missed.

Usage:
  check_guest_imports.py [--build build/arm64] [--table out.md] [LABEL=]<apk or split folder>...

A folder means every *.apk in it (a split install). A LABEL groups targets
into one app (several versions of one package count once in the table).
Needs the NDK's llvm-nm, llvm-readelf and llvm-strings (ANDROID_NDK_ROOT).
"""

from __future__ import annotations

import argparse
import collections
import glob
import os
import re
import subprocess
import sys
import tempfile
import zipfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ABIS = ("lib/armeabi-v7a/", "lib/armeabi/")
IDENTIFIER = re.compile(r'"([A-Za-z_][A-Za-z0-9_]*)"')
# A literal in one of these calls names a host function the registry entry
# forwards to, or a message, not a registry entry.
LOOKUP_BEFORE = re.compile(r"(dlsym|Gl<[^>]*>|Fn<[^>]*>|[A-Za-z]*Symbol|GetProcAddress|load|"
                           r"CheckBuffer|RejectBuffer|RequireArray|LogFailure|ReportOnce|rfind)"
                           r"\s*\([^\"]*$")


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
    defined, undefined, _ = symbol_table(path)
    return defined, undefined


def symbol_table(path: str) -> tuple[set[str], dict[str, str], set[str]]:
    """Defined names, undefined names with their nm kind, and defined functions."""
    out = subprocess.run([tool("llvm-nm"), "-D", "--no-sort", path], capture_output=True,
                         text=True).stdout
    defined: set[str] = set()
    undefined: dict[str, str] = {}
    functions: set[str] = set()
    for line in out.splitlines():
        parts = line.split()
        if len(parts) == 2 and parts[0] in ("U", "w", "v"):
            undefined[parts[1].split("@")[0]] = parts[0]
        elif len(parts) == 3:
            name = parts[2].split("@")[0]
            defined.add(name)
            if parts[1] in ("T", "t", "W", "i"):
                functions.add(name)
    return defined, undefined, functions


def strings(path: str) -> set[str]:
    out = subprocess.run([tool("llvm-strings"), "-n", "4", path], capture_output=True,
                         text=True, errors="replace").stdout
    return set(out.split())


def global_library(path: str) -> bool:
    out = subprocess.run([tool("llvm-readelf"), "-d", path], capture_output=True, text=True).stdout
    return any("(FLAGS_1)" in line and "GLOBAL" in line.split() for line in out.splitlines())


def hle_served(build: str) -> set[str]:
    sources = sorted(glob.glob(os.path.join(ROOT, "runtime", "src", "hle", "*.cpp")))
    sources += glob.glob(os.path.join(build, "generated", "vulkan_thunks.inc"))
    served: set[str] = set()
    for source in sources:
        with open(source, encoding="utf-8", errors="replace") as handle:
            for line in handle:
                if line.lstrip().startswith("//"):
                    continue
                for match in IDENTIFIER.finditer(line):
                    if not LOOKUP_BEFORE.search(line[:match.start()]):
                        served.add(match.group(1))
    return served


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


class Platform:
    def __init__(self, build: str) -> None:
        self.paths: dict[str, str] = {}
        self.shims: set[str] = set()
        for directory, shim in ((os.path.join(ROOT, "runtime", "sysroot", "armeabi-v7a", "lib"), False),
                                (os.path.join(build, "shims", "lib"), True)):
            for path in glob.glob(os.path.join(directory, "*.so")):
                self.paths[os.path.basename(path)] = path
                if shim:
                    self.shims.add(os.path.basename(path))
        self.exports: dict[str, set[str]] = {}
        self.functions: dict[str, set[str]] = {}
        for name, path in self.paths.items():
            defined, _, functions = symbol_table(path)
            self.exports[name] = defined
            self.functions[name] = functions
        self.global_exports: set[str] = set()
        for path in sorted(glob.glob(os.path.join(build, "guest", "*.so"))):
            if global_library(path):
                self.global_exports |= symbols(path)[0]
        self.served = hle_served(build)
        # Every shim function the registry does not answer, by name.
        self.unserved: dict[str, str] = {}
        for shim in sorted(self.shims):
            for name in self.functions[shim]:
                if name not in self.served and name not in self.global_exports:
                    self.unserved.setdefault(name, shim)


# (kind, symbol, library) -> app labels. Kinds: "unresolved" (the library
# cannot load), "weak-null", "unserved" (binds to a shim function the registry
# does not answer) and "lookup?" (an unserved shim name in the library's strings).
Needs = dict[tuple[str, str, str], set[str]]


def check(label: str, target: str, platform: Platform, needs: Needs,
          checked: list[str]) -> int:
    print(f"== {target}")
    problems = 0
    with tempfile.TemporaryDirectory() as scratch:
        app = app_libraries(target, scratch)
        if not app:
            print("  no 32-bit ARM libraries")
            return 0
        if label not in checked:
            checked.append(label)
        info = {name: (needed(path), symbols(path)) for name, path in app.items()}
        known = dict(platform.exports)
        for name, (_, (defined, _)) in info.items():
            known[name] = defined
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
                queue += info[library][0] if library in info else needed(platform.paths[library])
            pool: set[str] = set(platform.global_exports)
            for library in tree:
                pool |= known[library]
            strong = sorted(s for s, kind in undefined.items() if kind == "U" and s not in pool)
            weak = sorted(s for s, kind in undefined.items() if kind != "U" and s not in pool)
            for symbol in strong:
                needs.setdefault(("unresolved", symbol, "-"), set()).add(label)
            for symbol in weak:
                needs.setdefault(("weak-null", symbol, "-"), set()).add(label)
            # The global group is searched first, then the tree in load order.
            unserved = []
            for symbol in undefined:
                if symbol in platform.global_exports:
                    continue
                provider = next((library for library in tree if symbol in known[library]), None)
                if (provider in platform.shims and symbol in platform.functions[provider]
                        and symbol not in platform.served):
                    unserved.append(symbol)
                    needs.setdefault(("unserved", symbol, provider), set()).add(label)
            imported = set(undefined)
            for text in strings(app[name]) & platform.unserved.keys():
                if text not in imported and text not in info[name][1][0]:
                    needs.setdefault(("lookup?", text, platform.unserved[text]), set()).add(label)
            if absent or strong:
                problems += 1
                print(f"  FAIL {name}: missing libraries {absent}; "
                      f"{len(strong)} unresolved: {' '.join(strong)}")
            if weak:
                print(f"  weak, null at run time, {name}: {' '.join(weak)}")
            if unserved:
                print(f"  unserved (answers 0), {name}: {' '.join(sorted(unserved))}")
        print(f"  {len(info)} libraries, {problems} cannot load")
    return problems


def write_table(path: str, needs: Needs, labels: list[str]) -> None:
    order = {"unresolved": 0, "unserved": 1, "weak-null": 2, "lookup?": 3}
    rows = sorted(needs.items(), key=lambda item: (order[item[0][0]], -len(item[1]), item[0][1]))
    with open(path, "w", encoding="utf-8") as handle:
        handle.write(f"Apps checked ({len(labels)}): {', '.join(labels)}\n\n")
        handle.write("| symbol | library | kind | apps | which |\n|---|---|---|---|---|\n")
        for (kind, symbol, library), apps in rows:
            handle.write(f"| `{symbol}` | {library} | {kind} | {len(apps)} | "
                         f"{', '.join(sorted(apps))} |\n")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--build", default=os.path.join(ROOT, "build", "arm64"))
    parser.add_argument("--table", help="write a symbol -> app count table (markdown)")
    parser.add_argument("targets", nargs="+")
    arguments = parser.parse_args()
    platform = Platform(arguments.build)
    needs: Needs = {}
    labels: list[str] = []  # in target order, only those with 32-bit ARM libraries
    failed = 0
    for target in arguments.targets:
        label, _, path = target.rpartition("=") if "=" in target else ("", "", target)
        label = label or os.path.basename(os.path.normpath(path))
        failed += check(label, path, platform, needs, labels)
    if arguments.table:
        write_table(arguments.table, needs, labels)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
