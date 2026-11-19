#!/usr/bin/env python3
# Throwback32 file, GPL-3.0-or-later; see LICENSE.
"""Generates the GLES and EGL entry points the hand-written layer does not serve.

guest_gles.cpp, guest_gles3.cpp and the EGL part of guest_android.cpp serve the
ES 2.0-3.2 core, most of ES 1.1 and the EGL 1.4 calls an engine makes, by hand,
because many of those calls need state (buffer bindings, mapped shadows, sync
and EGL handle tables). Everything else a guest can reach -- the rest of ES 1.1,
the GL extension commands the libGLESv1_CM/libGLESv2 shims export or
eglGetProcAddress hands out, EGL 1.5 and the EGL extension commands -- is
generated here from the Khronos registries (gl.xml, egl.xml):

  * an extension command the registry marks as an alias of an ES core command
    (glBlendFunciEXT -> glBlendFunci, glFenceSyncAPPLE -> glFenceSync) becomes
    a second name of the core handler, so it gets the same marshalling;
  * a command whose arguments are values or guest pointers the driver reads or
    writes in place becomes a forwarder: the guest is armeabi-v7a softfp
    (AAPCS: floats in core registers, 64-bit values in an even register pair or
    an 8-aligned stack slot), the arena is ordinary host memory, so a guest
    pointer is only range-checked;
  * EGL objects are host pointers and cross through the shared handle table;
    EGLAttrib is 4 bytes in the guest and 8 on the host, so attribute lists are
    widened and EGLAttrib results narrowed;
  * a command that needs more than that (a pointer that may be a buffer offset,
    pixel data a pixel buffer may source, an array of pointers, a returned
    pointer or sync object, a guest callback, a native window or client
    buffer) is left out and listed, with the reason, in the output and on
    stderr. guest_gles_ext.cpp serves the EGL ones of those by hand.

Every generated entry registers only when no hand-written one has the name, so
the hand-written layer stays authoritative.

Outputs (--out): one C++ include for runtime/src/hle/guest_gles_ext.cpp with
RegisterGeneratedGl / RegisterGeneratedEgl, the alias table, the list of
names the selftest checks resolve (kGlesEglReachable) and the extension names
eglGetProcAddress checks against the host driver (kGlesEglExtensionNames).
Forwarders are generated only for the vendors Android drivers ship (GL_VENDORS,
EGL_VENDORS, plus the GL_EXTRA_EXTENSIONS phone drivers export); desktop-only
vendor commands stay unserved.

Usage: gen_gles_thunks.py --gl gl.xml --egl egl.xml --out gles_thunks.inc
"""

from __future__ import annotations

import argparse
import collections
import sys
import xml.etree.ElementTree as ET

# ---- GL ------------------------------------------------------------------

# ptype -> (kind, host C type). Kinds: u32 / i32 (one register, zero- or
# sign-extended), f32 (float bits in a core register), ip (GLintptr: a 32-bit
# signed guest value widened), u64 / i64 / f64 (a register pair), image (an
# EGLImage handle from the handle table).
GL_VALUE_TYPES = {
    "GLenum": ("u32", "std::uint32_t"),
    "GLbitfield": ("u32", "std::uint32_t"),
    "GLuint": ("u32", "std::uint32_t"),
    "GLboolean": ("u32", "std::uint8_t"),
    "GLubyte": ("u32", "std::uint8_t"),
    "GLushort": ("u32", "std::uint16_t"),
    "GLhalf": ("u32", "std::uint16_t"),
    "GLint": ("i32", "std::int32_t"),
    "GLsizei": ("i32", "std::int32_t"),
    "GLfixed": ("i32", "std::int32_t"),
    "GLclampx": ("i32", "std::int32_t"),
    "GLbyte": ("i32", "std::int8_t"),
    "GLshort": ("i32", "std::int16_t"),
    "GLfloat": ("f32", "float"),
    "GLclampf": ("f32", "float"),
    "GLintptr": ("ip", "std::intptr_t"),
    "GLsizeiptr": ("ip", "std::intptr_t"),
    "GLint64": ("i64", "std::int64_t"),
    "GLint64EXT": ("i64", "std::int64_t"),
    "GLuint64": ("u64", "std::uint64_t"),
    "GLuint64EXT": ("u64", "std::uint64_t"),
    "GLdouble": ("f64", "double"),
    "GLeglImageOES": ("image", "void*"),
}

# A pointer with one of these names may be an offset into a bound buffer
# (vertex attributes, element indices, indirect commands) rather than a guest
# address; a forwarder cannot tell the two apart.
OFFSET_POINTERS = {"indices", "pointer", "indirect", "offset"}

# Extension commands the registry does not mark as aliases although they are
# the ES 3.0 core call under another name, with the same arguments. The core
# handlers know when the pixel pointer is a pixel-buffer offset.
MANUAL_GL_ALIASES = {
    "glTexImage3DOES": "glTexImage3D",
    "glTexSubImage3DOES": "glTexSubImage3D",
    "glCopyTexSubImage3DOES": "glCopyTexSubImage3D",
    "glCompressedTexImage3DOES": "glCompressedTexImage3D",
    "glCompressedTexSubImage3DOES": "glCompressedTexSubImage3D",
}

# Forwarders only for suffixes an Android GLES driver exports; NV/AMD/INTEL/...
# commands on ES are mostly desktop-vendor or Tegra-only and would only add dead
# code. The extensions named in GL_EXTRA_EXTENSIONS are the exceptions: ES
# drivers on phones export them (Adreno ships GL_AMD_performance_monitor), so
# their commands forward when the host has them and are dropped, as on a device
# without them, when it does not.
GL_VENDORS = ("OES", "EXT", "KHR", "ANDROID", "QCOM", "ARM", "IMG", "OVR")
GL_EXTRA_EXTENSIONS = ("GL_AMD_performance_monitor", "GL_NV_fence", "GL_NV_coverage_sample")

# ---- EGL -----------------------------------------------------------------

EGL_HANDLES = {
    "EGLDisplay", "EGLSurface", "EGLContext", "EGLConfig", "EGLImage", "EGLImageKHR",
    "EGLSync", "EGLSyncKHR", "EGLSyncNV", "EGLStreamKHR", "EGLDeviceEXT",
    "EGLOutputLayerEXT", "EGLOutputPortEXT", "EGLObjectKHR",
}
EGL_VALUE_TYPES = {
    "EGLint": ("i32", "std::int32_t"),
    "EGLBoolean": ("u32", "std::uint32_t"),
    "EGLenum": ("u32", "std::uint32_t"),
    "EGLNativeFileDescriptorKHR": ("i32", "int"),
    "EGLAttrib": ("ip", "std::intptr_t"),
    "EGLAttribKHR": ("ip", "std::intptr_t"),
    "EGLTime": ("u64", "std::uint64_t"),
    "EGLTimeKHR": ("u64", "std::uint64_t"),
    "EGLTimeNV": ("u64", "std::uint64_t"),
    "EGLuint64KHR": ("u64", "std::uint64_t"),
    "EGLuint64NV": ("u64", "std::uint64_t"),
    "EGLnsecsANDROID": ("i64", "std::int64_t"),
    # A label is the guest's own value, handed back to it unread.
    "EGLLabelKHR": ("label", "void*"),
}
# Pointed-to element types whose guest and host layouts are the same.
EGL_INPLACE_POINTEES = {
    "EGLint", "EGLBoolean", "EGLenum", "int", "char", "EGLuint64KHR", "EGLnsecsANDROID",
    "EGLTimeKHR",
}
EGL_CORE = ["EGL_VERSION_1_0", "EGL_VERSION_1_1", "EGL_VERSION_1_2", "EGL_VERSION_1_3",
            "EGL_VERSION_1_4", "EGL_VERSION_1_5"]
EGL_VENDORS = ("KHR", "EXT", "ANDROID")


class Param:
    def __init__(self, element: ET.Element) -> None:
        self.name = element.find("name").text
        ptype = element.find("ptype")
        text = "".join(element.itertext())
        decl = text[: text.rfind(self.name)] if element.tag == "param" else text
        if element.tag == "proto":
            decl = text[: text.rfind(self.name)]
        self.stars = decl.count("*")
        self.const = "const" in decl
        self.ptype = ptype.text if ptype is not None else decl.replace("const", "").replace(
            "*", "").strip()


class Command:
    def __init__(self, element: ET.Element) -> None:
        proto = element.find("proto")
        self.name = proto.find("name").text
        self.ret = Param(proto)
        self.params = [Param(p) for p in element.findall("param")]
        alias = element.find("alias")
        self.alias = alias.get("name") if alias is not None else None


def load(path: str) -> tuple[ET.Element, dict[str, Command]]:
    root = ET.parse(path).getroot()
    return root, {c.name: c for c in (Command(e) for e in root.find("commands"))}


def slots(kinds: list[str]) -> list[int]:
    """The AAPCS argument word each parameter starts at (0-3 registers, 4+ stack).

    A 64-bit value starts at an even word: r0/r2, or an 8-aligned stack slot;
    once one has gone to the stack, nothing goes back into a register."""
    out = []
    word = 0
    for kind in kinds:
        if kind in ("u64", "i64", "f64"):
            word += word & 1
            out.append(word)
            word += 2
        else:
            out.append(word)
            word += 1
    return out


def arg_expr(kind: str, slot: int) -> str:
    if kind == "u32":
        return f"call.Arg({slot})"
    if kind == "i32":
        return f"static_cast<std::int32_t>(call.Arg({slot}))"
    if kind == "f32":
        return f"FloatBits(call.Arg({slot}))"
    if kind == "ip":
        return f"static_cast<std::intptr_t>(static_cast<std::int32_t>(call.Arg({slot})))"
    if kind == "u64":
        return f"Pair(call, {slot})"
    if kind == "i64":
        return f"static_cast<std::int64_t>(Pair(call, {slot}))"
    if kind == "f64":
        return f"DoubleBits(Pair(call, {slot}))"
    if kind in ("image", "handle"):
        return f"LookupHostHandle(call.Arg({slot}))"
    if kind == "label":
        return f"reinterpret_cast<void*>(static_cast<std::uintptr_t>(call.Arg({slot})))"
    raise ValueError(kind)


def return_stmt(kind: str, value: str) -> str:
    if kind in ("u32", "i32"):
        return f"call.Return(static_cast<std::uint32_t>({value}));"
    if kind == "f32":
        return f"call.Return(FloatToBits({value}));"
    if kind in ("u64", "i64"):
        return f"ReturnPair64(call, static_cast<std::uint64_t>({value}));"
    if kind == "handle":
        return f"call.Return(RegisterHostHandle({value}));"
    raise ValueError(kind)


class Emitter:
    def __init__(self) -> None:
        self.lines: list[str] = []
        self.left_out: list[tuple[str, str]] = []
        self.generated: list[str] = []

    def thunk(self, register: str, name: str, ret: tuple[str, str] | None,
              params: list[tuple[str, str]], library: int,
              ) -> None:
        """params: (kind, host type); kinds include 'ptr' (in-place guest pointer),
        'attribs' (EGLAttrib list to widen) and 'attrib_out' (one EGLAttrib result)."""
        word_kinds = ["u32" if k in ("ptr", "attribs", "attrib_out") else k for k, _ in params]
        where = slots(word_kinds)
        host_types = []
        for kind, ctype in params:
            if kind == "ptr":
                host_types.append("void*")
            elif kind == "attribs":
                host_types.append("const std::intptr_t*")
            elif kind == "attrib_out":
                host_types.append("std::intptr_t*")
            else:
                host_types.append(ctype)
        rtype = ret[1] if ret else "void"
        fail = "call.Return(0); " if ret else ""
        body = [f'    {register}("{name}", [](HleCall& call) {{',
                f"        using Fn = {rtype} (*)({', '.join(host_types)});",
                f'        static const Fn fn = reinterpret_cast<Fn>(GlesEglProc("{name}", {library}));',
                f'        if (fn == nullptr) {{ Missing(call, "{name}"); {fail}return; }}']
        args = []
        for i, ((kind, _), slot) in enumerate(zip(params, where)):
            if kind == "ptr":
                body.append(f"        void* p{i} = nullptr;")
                body.append(f"        if (!GuestPointer(call, call.Arg({slot}), &p{i})) "
                            f'{{ Unmapped(call, "{name}"); {fail}return; }}')
                args.append(f"p{i}")
            elif kind == "attribs":
                body.append(f"        std::vector<std::intptr_t> a{i};")
                body.append(f"        if (!WidenAttribs(call, call.Arg({slot}), &a{i})) "
                            f'{{ Unmapped(call, "{name}"); {fail}return; }}')
                args.append(f"a{i}.empty() ? nullptr : a{i}.data()")
            elif kind == "attrib_out":
                body.append(f"        std::intptr_t o{i} = 0;")
                body.append(f"        const std::uint32_t out{i} = call.Arg({slot});")
                args.append(f"out{i} != 0 ? &o{i} : nullptr")
            else:
                args.append(arg_expr(kind, slot))
        call_expr = f"fn({', '.join(args)})"
        outs = [i for i, (k, _) in enumerate(params) if k == "attrib_out"]
        if ret:
            body.append(f"        const auto result = {call_expr};")
        else:
            body.append(f"        {call_expr};")
        for i in outs:
            body.append(f"        if (out{i} != 0) {{ const std::int32_t narrow = "
                        f"static_cast<std::int32_t>(o{i}); call.CopyOut(out{i}, &narrow, 4); }}")
        if ret:
            body.append("        " + return_stmt(ret[0], "result"))
        body.append("    });")
        self.lines.extend(body)
        self.generated.append(name)


def gl_sets(root: ET.Element) -> tuple[dict[str, set[str]], dict[str, set[str]],
                                       dict[str, dict[str, set[str]]]]:
    """ES core commands per API, the APIs each extension command belongs to, and
    each extension's commands per API (an extension without any is listed too)."""
    core: dict[str, set[str]] = {"gles1": set(), "gles2": set()}
    ext_apis: dict[str, set[str]] = collections.defaultdict(set)
    ext_cmds: dict[str, dict[str, set[str]]] = {"gles1": {}, "gles2": {}}
    for feature in root.findall("feature"):
        api = feature.get("api")
        if api not in core:
            continue
        for require in feature.findall("require"):
            if require.get("api") not in (None, api):
                continue
            core[api].update(c.get("name") for c in require.findall("command"))
    for extension in root.find("extensions"):
        supported = set(extension.get("supported", "").split("|")) & {"gles1", "gles2"}
        if not supported:
            continue
        for api in supported:
            ext_cmds[api].setdefault(extension.get("name"), set())
        for require in extension.findall("require"):
            apis = supported & ({require.get("api")} if require.get("api") else supported)
            for c in require.findall("command"):
                ext_apis[c.get("name")] |= apis
                for api in apis:
                    ext_cmds[api][extension.get("name")].add(c.get("name"))
    return core, ext_apis, ext_cmds


def emit_extension_tables(text: list[str], tables: list[tuple[str, dict[str, set[str]]]]) -> None:
    """kExtensionCommandList plus one sorted {name, first, count} table per API."""
    flat: list[str] = []
    index: dict[tuple[str, ...], int] = {}
    bodies = []
    for table, extensions in tables:
        rows = []
        for name in sorted(extensions):
            commands = tuple(sorted(extensions[name]))
            if commands not in index:
                index[commands] = len(flat)
                flat.extend(commands)
            rows.append(f'    {{"{name}", {index[commands]}, {len(commands)}}},')
        bodies.append((table, rows))
    text.append("// What each extension adds, per API: it is offered to the guest only when")
    text.append("// every one of these resolves in the HLE table.")
    text.append("constexpr const char* kExtensionCommandList[] = {")
    text.extend(f'    "{n}",' for n in flat)
    text.append("};")
    for table, rows in bodies:
        text.append(f"constexpr ExtensionCommands {table}[] = {{")
        text.extend(rows)
        text.append("};")
    text.append("")


def classify_gl(cmd: Command) -> tuple[str | None, list[tuple[str, str]], tuple[str, str] | None]:
    """Returns (reason it is left out or None, params, return)."""
    params = []
    pixel_call = any(word in cmd.name for word in ("TexImage", "TexSubImage", "ReadPixels",
                                                   "ReadnPixels", "TexturePage"))
    for p in cmd.params:
        if p.stars == 0:
            if p.ptype == "GLsync":
                return "takes a sync object", [], None
            if p.ptype not in GL_VALUE_TYPES:
                return f"takes {p.ptype}", [], None
            params.append(GL_VALUE_TYPES[p.ptype])
        elif p.stars == 1:
            if p.ptype in ("GLDEBUGPROC", "GLDEBUGPROCKHR", "GLeglClientBufferEXT"):
                return f"takes {p.ptype}", [], None
            if p.name in OFFSET_POINTERS:
                return f"'{p.name}' may be a buffer offset", [], None
            if pixel_call and p.name in ("pixels", "data", "img"):
                return "pixel data may come from a pixel buffer", [], None
            params.append(("ptr", "void*"))
        else:
            return "takes an array of pointers", [], None
    ret = None
    if cmd.ret.stars:
        return "returns a pointer", [], None
    if cmd.ret.ptype == "GLsync":
        return "returns a sync object", [], None
    if cmd.ret.ptype not in ("void", ""):
        if cmd.ret.ptype not in GL_VALUE_TYPES:
            return f"returns {cmd.ret.ptype}", [], None
        ret = GL_VALUE_TYPES[cmd.ret.ptype]
    return None, params, ret


def classify_egl(cmd: Command) -> tuple[str | None, list[tuple[str, str]], tuple[str, str] | None]:
    params = []
    for p in cmd.params:
        if p.stars == 0:
            if p.ptype in EGL_HANDLES:
                params.append(("handle", "void*"))
            elif p.ptype in EGL_VALUE_TYPES:
                params.append(EGL_VALUE_TYPES[p.ptype])
            else:
                return f"takes {p.ptype}", [], None
        elif p.stars == 1:
            if p.ptype in ("EGLAttrib", "EGLAttribKHR"):
                params.append(("attribs", "") if p.const else ("attrib_out", ""))
            elif p.ptype in EGL_INPLACE_POINTEES:
                params.append(("ptr", "void*"))
            else:
                return f"takes {p.ptype}*", [], None
        else:
            return "takes an array of pointers", [], None
    ret = None
    if cmd.ret.stars:
        return "returns a pointer", [], None
    if cmd.ret.ptype in EGL_HANDLES:
        ret = ("handle", "void*")
    elif cmd.ret.ptype in EGL_VALUE_TYPES:
        ret = EGL_VALUE_TYPES[cmd.ret.ptype]
    elif cmd.ret.ptype != "void":
        return f"returns {cmd.ret.ptype}", [], None
    return None, params, ret


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--gl", required=True)
    parser.add_argument("--egl", required=True)
    parser.add_argument("--out", required=True)
    args = parser.parse_args()

    gl_root, gl_cmds = load(args.gl)
    core, ext_apis, gl_ext_cmds = gl_sets(gl_root)
    out = Emitter()
    aliases: list[tuple[str, str]] = []

    out.lines.append("void RegisterGeneratedGl(const AddIfMissing& add) {")
    # ES 1.1 core the hand-written layer may not have: forwarded to libGLESv1_CM.
    for name in sorted(core["gles1"] - core["gles2"]):
        reason, params, ret = classify_gl(gl_cmds[name])
        if reason:
            out.left_out.append((name, reason))
            continue
        out.thunk("add", name, ret, params, 1)
    extra = {c for api in gl_ext_cmds.values() for e in GL_EXTRA_EXTENSIONS for c in api.get(e, ())}
    for name in sorted(ext_apis):
        if name in core["gles1"] or name in core["gles2"]:
            continue
        cmd = gl_cmds[name]
        target = MANUAL_GL_ALIASES.get(name) or cmd.alias
        apis = ext_apis[name]
        if target and any(target in core[api] for api in apis):
            aliases.append((name, target))
            continue
        if not name.endswith(GL_VENDORS) and name not in extra:
            out.left_out.append((name, "vendor not shipped by Android GPU drivers"))
            continue
        reason, params, ret = classify_gl(cmd)
        if reason:
            out.left_out.append((name, reason))
            continue
        out.thunk("add", name, ret, params, 0)
    out.lines.append("}")
    out.lines.append("")
    gl_generated = list(out.generated)

    egl_root, egl_cmds = load(args.egl)
    egl_core: set[str] = set()
    for feature in egl_root.findall("feature"):
        if feature.get("name") in EGL_CORE:
            for require in feature.findall("require"):
                egl_core.update(c.get("name") for c in require.findall("command"))
    egl_ext: set[str] = set()
    egl_ext_cmds: dict[str, set[str]] = {}
    for extension in egl_root.find("extensions"):
        commands = egl_ext_cmds.setdefault(extension.get("name"), set())
        for require in extension.findall("require"):
            commands.update(c.get("name") for c in require.findall("command"))
        egl_ext |= commands
    out.generated = []
    out.lines.append("void RegisterGeneratedEgl(const AddIfMissing& add) {")
    for name in sorted(egl_core | egl_ext):
        if name not in egl_core and not name.endswith(EGL_VENDORS):
            out.left_out.append((name, "vendor not shipped by Android EGL"))
            continue
        reason, params, ret = classify_egl(egl_cmds[name])
        if reason:
            out.left_out.append((name, reason))
            continue
        out.thunk("add", name, ret, params, 2)
    out.lines.append("}")
    egl_generated = list(out.generated)

    text = ["// Generated by tools/gen_gles_thunks.py from gl.xml and egl.xml. Do not edit.", ""]
    text.append("// Extension commands that are an ES core command under another name.")
    text.append("constexpr const char* kGlAliases[][2] = {")
    text.extend(f'    {{"{a}", "{t}"}},' for a, t in aliases)
    text.append("};")
    text.append("")
    text.extend(out.lines)
    text.append("")
    # The names a guest reaches through the platform shims or eglGetProcAddress
    # that this container serves: every core command (by hand where it is left
    # out here) and everything generated. The selftest resolves each.
    reachable = sorted(core["gles1"] | core["gles2"] | egl_core | set(gl_generated)
                       | set(egl_generated) | {a for a, _ in aliases})
    text.append("constexpr const char* kGlesEglReachable[] = {")
    text.extend(f'    "{n}",' for n in reachable)
    text.append("};")
    text.append("")
    # Extension names (not core in any ES or EGL version), sorted for a binary
    # search: eglGetProcAddress answers NULL for one the host driver lacks, so a
    # guest that probes a feature by its proc address sees the truth.
    extensions = sorted(set(ext_apis) - core["gles1"] - core["gles2"]) + sorted(egl_ext - egl_core)
    text.append("constexpr const char* kGlesEglExtensionNames[] = {")
    text.extend(f'    "{n}",' for n in sorted(extensions))
    text.append("};")
    text.append("")
    emit_extension_tables(text, [("kGles1ExtensionCommands", gl_ext_cmds["gles1"]),
                                 ("kGles2ExtensionCommands", gl_ext_cmds["gles2"]),
                                 ("kEglExtensionCommands", egl_ext_cmds)])
    text.append("// Left out, with the reason; the hand-written layer serves the ones a")
    text.append("// guest needs (guest_gles*.cpp, guest_android.cpp, guest_gles_ext.cpp).")
    text.extend(f"//   {n}: {r}" for n, r in sorted(out.left_out))
    text.append("")
    with open(args.out, "w", encoding="utf-8") as handle:
        handle.write("\n".join(text))
    print(f"gen_gles_thunks: {len(gl_generated)} GL forwarders, {len(aliases)} GL aliases, "
          f"{len(egl_generated)} EGL forwarders, {len(out.left_out)} left out", file=sys.stderr)
    return 0


if __name__ == "__main__":
    sys.exit(main())
