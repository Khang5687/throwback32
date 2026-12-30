# Throwback32 file, GPL-3.0-or-later; see LICENSE.
"""Checks, without a device, that an app's 32-bit libraries can be loaded by the
guest linker and what the container answers for what they import.

Load check: every DT_NEEDED library exists (the app's own, the guest sysroot
or a platform shim) and every strong symbol a relocation names is exported
somewhere in the library's DT_NEEDED tree or by the global group (the
container's -z global guest libraries in <build>/guest, loaded before the
application: resolver, properties, fast calls). The guest's libc.so brings
c.so, the calls newer than Android 7 (runtime/guest/newer.c), into every tree.
Weak misses are listed too: they load as null.

Served check: a platform shim exports the whole Android API of its library,
and a call the container's HLE registry has no entry for returns 0 and logs
"hle: unimplemented". An import that binds to such a shim function is listed
as unserved; one that binds to a call the container refuses with an error
(guest_api_errors.cpp) is listed as refused. A shim function name that sits in a library's strings without
being imported is listed as a possible dlsym/GetProcAddress lookup (GL, EGL
and Vulkan loaders find their calls that way). The registry's names are read
from the HLE sources (string literals in runtime/src/hle and the generated
Vulkan and GLES tables), not from a running registry, so a name built at run time would
be missed.

Usage:
  check_guest_imports.py [--build build/arm64] [--table out.md] [LABEL=]<apk or split folder>...

A folder means every *.apk in it (a split install). A LABEL groups targets
into one app (several versions of one package count once in the table).
The last line counts everything, to compare two builds (--source names the
source tree the build came from when it is not this one). Needs no NDK.
"""

from __future__ import annotations

import argparse
import collections
import glob
import os
import re
import sys
import zipfile

import guest_elf

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ABIS = ("lib/armeabi-v7a/", "lib/armeabi/")
IDENTIFIER = re.compile(r'"([A-Za-z_][A-Za-z0-9_]*)"')
# A literal in one of these calls names a host function the registry entry
# forwards to, or a message, not a registry entry.
LOOKUP_BEFORE = re.compile(r"(dlsym|Gl<[^>]*>|Fn<[^>]*>|[A-Za-z]*Symbol|GetProcAddress|load|"
                           r"CheckBuffer|RejectBuffer|RequireArray|LogFailure|ReportOnce|rfind)"
                           r"\s*\([^\"]*$")


def read_file(path: str) -> guest_elf.Library:
    with open(path, "rb") as handle:
        library = guest_elf.read_library(handle.read())
    if library is None:
        raise SystemExit(f"{path}: not a 32-bit ARM library")
    return library


def registry_names(path: str) -> set[str]:
    names: set[str] = set()
    with open(path, encoding="utf-8", errors="replace") as handle:
        for line in handle:
            if line.lstrip().startswith("//"):
                continue
            for match in IDENTIFIER.finditer(line):
                if not LOOKUP_BEFORE.search(line[:match.start()]):
                    names.add(match.group(1))
    return names


def hle_names(build: str, source_root: str = ROOT) -> tuple[set[str], set[str]]:
    """The registry's names, and the ones only guest_api_errors.cpp has."""
    sources = glob.glob(os.path.join(source_root, "runtime", "src", "hle", "*.cpp"))
    for table in ("vulkan_thunks.inc", "gles_thunks.inc"):
        sources += glob.glob(os.path.join(build, "generated", table))
    served: set[str] = set()
    errors: set[str] = set()
    for source in sources:
        if os.path.basename(source) == "guest_api_errors.cpp":
            errors = registry_names(source)
            with open(source, encoding="utf-8") as handle:
                table = handle.read().split("constexpr Group kGroups[] = {")[1].split("\n};")[0]
            errors |= set(" ".join(re.findall(r'"([^"]*)"', table)).split())
        else:
            served |= registry_names(source)
    return served | errors, errors - served


def app_libraries(target: str) -> dict[str, bytes]:
    apks = sorted(glob.glob(os.path.join(target, "*.apk"))) if os.path.isdir(target) else [target]
    found: dict[str, bytes] = {}
    for abi in ABIS:
        for apk in apks:
            with zipfile.ZipFile(apk) as archive:
                for entry in archive.namelist():
                    if entry.startswith(abi) and entry.endswith(".so"):
                        found[os.path.basename(entry)] = archive.read(entry)
        if found:
            break  # one ABI per install, v7a first, as the container picks
    return found


class Platform:
    def __init__(self, build: str, source_root: str = ROOT) -> None:
        self.libraries: dict[str, guest_elf.Library] = {}
        self.shims: set[str] = set()
        for directory, shim in (
                (os.path.join(ROOT, "runtime", "sysroot", "armeabi-v7a", "lib"), False),
                (os.path.join(build, "shims", "lib"), True)):
            for path in glob.glob(os.path.join(directory, "*.so")):
                if os.path.basename(path) == "libc++.so":
                    continue  # in the pinned set, not served (guest_sysroot.cpp)
                self.libraries[os.path.basename(path)] = read_file(path)
                if shim:
                    self.shims.add(os.path.basename(path))
        # ICU, built from source: libicuuc, libicui18n and libicu over them.
        for path in glob.glob(os.path.join(build, "icu-armeabi-v7a", "libicu*[cn].so")) + glob.glob(
                os.path.join(build, "shims", "icu", "lib", "*.so")):
            self.libraries[os.path.basename(path)] = read_file(path)
        # Android 4's private media libraries (runtime/guest/oldmedia.cpp).
        for path in glob.glob(os.path.join(build, "guest", "_ib*.so")):
            self.libraries[os.path.basename(path)] = read_file(path)
        newer = os.path.join(build, "guest", "c.so")
        if os.path.isfile(newer):
            self.libraries["c.so"] = read_file(newer)
            self.libraries["libc.so"].needed.append("c.so")
        self.global_exports: set[str] = set()
        for path in sorted(glob.glob(os.path.join(build, "guest", "*.so"))):
            library = read_file(path)
            if library.is_global:
                self.global_exports |= library.defined.keys()
        self.served, self.refused = hle_names(build, source_root)
        # Names only a strong import reaches (src/kernel/refused_imports.cpp),
        # hidden name -> real name.
        self.real: dict[str, str] = {}
        hidden = os.path.join(build, "shims", "refused_names.inc")
        if os.path.isfile(hidden):
            with open(hidden, encoding="ascii") as handle:
                self.real = {"_" + name[1:]: name for name in re.findall(r'"([^"]+)"', handle.read())}
        # Every platform call that traps, by name: a shim's functions, and the
        # ones c.so has for the shims.
        self.traps: dict[str, str] = {}
        real = {name for library in ("libc.so", "libm.so", "libz.so", "libdl.so")
                for name in self.libraries[library].defined}
        for shim in sorted(self.shims):
            for name, function in self.libraries[shim].defined.items():
                if function and name not in real and name not in self.global_exports:
                    self.traps.setdefault(self.real.get(name, name), shim)
        # Every shim function the registry does not answer, by name.
        self.unserved = {name: shim for name, shim in self.traps.items() if name not in self.served}


def redirect(app: dict[str, guest_elf.Library], platform: Platform) -> None:
    """What refused_imports.cpp does to the libraries of an application."""
    hidden = {name: alias for alias, name in platform.real.items()}
    for library in app.values():
        own = {name for dep in library.needed if dep in app for name in app[dep].defined}
        library.undefined = {
            name if weak or name in own else hidden.get(name, name): (weak, version)
            for name, (weak, version) in library.undefined.items()}
        library.needed = [dep if dep in app else hidden.get(dep, dep) for dep in library.needed]


def binds(library: guest_elf.Library, symbol: str, version: str) -> bool:
    """Whether bionic takes this library's symbol for an import of `version`."""
    if symbol not in library.defined:
        return False
    if library.versions is None or not version or version in library.versions[symbol]:
        return True
    return not any(version in names for names in library.versions.values())


# (kind, symbol, library) -> app labels. Kinds: "no-library" (a DT_NEEDED name
# nobody has), "unresolved" (the library cannot load), "weak-null", "unserved"
# (binds to a shim function the registry does not answer), "refused" (binds to a
# call that answers with an error) and "lookup?" (an unserved shim name in the
# library's strings).
Needs = dict[tuple[str, str, str], set[str]]


def check(label: str, target: str, platform: Platform, needs: Needs, checked: list[str],
          totals: collections.Counter[str]) -> int:
    print(f"== {target}")
    problems = 0
    app: dict[str, guest_elf.Library] = {}
    names: dict[str, set[str]] = {}
    for name, data in app_libraries(target).items():
        library = guest_elf.read_library(data)
        if library is None:
            print(f"  {name}: no 32-bit ARM library, skipped")
            continue
        app[name] = library
        names[name] = guest_elf.names_in(data)
    if not app:
        print("  no 32-bit ARM libraries")
        return 0
    if label not in checked:
        checked.append(label)
    redirect(app, platform)
    known = {**platform.libraries, **app}
    for name, library in sorted(app.items()):
        absent = [dep for dep in library.needed if dep not in known]
        tree: list[str] = []
        queue = list(library.needed)
        while queue:
            dependency = queue.pop(0)
            if dependency not in tree and dependency in known:
                tree.append(dependency)
                queue += known[dependency].needed
        strong, weak, unserved, refused = [], [], [], []
        # The global group is searched first, then the library and its tree in
        # load order.
        for symbol, (is_weak, version) in sorted(library.undefined.items()):
            if symbol in platform.global_exports or symbol in library.defined:
                continue
            provider = next((dep for dep in tree if binds(known[dep], symbol, version)), None)
            if provider is None:
                (weak if is_weak else strong).append(symbol)
            elif provider not in app:
                symbol = platform.real.get(symbol, symbol)
                if symbol not in platform.served and symbol in platform.traps:
                    unserved.append((symbol, provider))
                elif symbol in platform.refused:
                    refused.append((symbol, provider))
        for kind, found in (("no-library", [(dep, "-") for dep in absent]),
                            ("unresolved", [(symbol, "-") for symbol in strong]),
                            ("weak-null", [(symbol, "-") for symbol in weak]),
                            ("unserved", unserved), ("refused", refused)):
            totals[kind] += len(found)
            for symbol, provider in found:
                needs.setdefault((kind, symbol, provider), set()).add(label)
        for text in names[name] & platform.unserved.keys():
            if text not in library.undefined and text not in library.defined:
                needs.setdefault(("lookup?", text, platform.unserved[text]), set()).add(label)
        if absent or strong:
            problems += 1
            print(f"  FAIL {name}: missing libraries {absent}; "
                  f"{len(strong)} unresolved: {' '.join(strong)}")
        if weak:
            print(f"  weak, null at run time, {name}: {' '.join(weak)}")
        if unserved:
            print(f"  unserved (answers 0), {name}: {' '.join(symbol for symbol, _ in unserved)}")
        if refused:
            print(f"  refused (answers an error), {name}: "
                  f"{' '.join(symbol for symbol, _ in refused)}")
    totals["libraries"] += len(app)
    print(f"  {len(app)} libraries, {problems} cannot load")
    return problems


def write_table(path: str, needs: Needs, labels: list[str]) -> None:
    order = {"no-library": 0, "unresolved": 1, "unserved": 2, "refused": 3, "weak-null": 4,
             "lookup?": 5}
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
    parser.add_argument("--source", default=ROOT, help="source tree of that build")
    parser.add_argument("--table", help="write a symbol -> app count table (markdown)")
    parser.add_argument("targets", nargs="+")
    arguments = parser.parse_args()
    platform = Platform(arguments.build, arguments.source)
    needs: Needs = {}
    labels: list[str] = []  # in target order, only those with 32-bit ARM libraries
    failed = 0
    totals: collections.Counter[str] = collections.Counter()
    for target in arguments.targets:
        label, _, path = target.rpartition("=") if "=" in target else ("", "", target)
        label = label or os.path.basename(os.path.normpath(path))
        failed += check(label, path, platform, needs, labels, totals)
    print(f"total: {len(labels)} apps, {totals['libraries']} libraries, {failed} cannot load; "
          f"{totals['no-library']} missing libraries, {totals['unresolved']} unresolved, "
          f"{totals['unserved']} unserved, {totals['refused']} refused, {totals['weak-null']} weak null")
    if arguments.table:
        write_table(arguments.table, needs, labels)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
