#!/usr/bin/env python3
# Throwback32 file, GPL-3.0-or-later; see LICENSE.
"""Counts the arm64 instructions Dynarmic runs per iteration of a guest loop.

  codedump.py loops <guest elf>
      lists the backward branches of an ARMv7 ELF file: "head  branch  symbol"
  codedump.py count <guest elf> <out folder> [--opt HEX] [--strict] [--thumb] name=head[,via...]...
      translates the loops with tb32-codedump (see Makefile), walks the linked
      arm64 code once round each loop in its steady state, and writes
      <out folder>/<name>.s (the path, one line per instruction, with its kind)

Every pc is hexadecimal. The path is the shortest one from the head back to
itself through each "via" block in turn: the slow paths (memory fallback, halt)
never lie on it. NDK_BIN names the folder with llvm-objdump and clang.
"""
import collections
import os
import re
import subprocess
import sys

NDK_BIN = os.environ.get(
    "NDK_BIN", "/home/k/Android/Sdk/ndk/29.0.13113456/toolchains/llvm/prebuilt/linux-x86_64/bin")
HERE = os.path.dirname(os.path.abspath(__file__))
TOOL = os.path.join(HERE, "../../../build/codedump/tb32-codedump")


def disassemble(path):
    out = subprocess.run([NDK_BIN + "/llvm-objdump", "-d", "--no-show-raw-insn", path],
                         check=True, capture_output=True, text=True).stdout
    symbol = ""
    for line in out.splitlines():
        found = re.match(r"^[0-9a-f]+ <(.*)>:", line)
        if found:
            symbol = found.group(1)
        found = re.match(r"^\s*([0-9a-f]+):\s+(\S+)\s*(.*)$", line)
        if found:
            yield int(found.group(1), 16), found.group(2), found.group(3), symbol


def loops(elf):
    for pc, name, args, symbol in disassemble(elf):
        target = re.search(r"\b0x([0-9a-f]+) <", args)
        if name.startswith("b") and not name.startswith(("bl", "bic", "bf")) or name in ("blo", "bls", "blt", "ble"):
            if target and int(target.group(1), 16) <= pc:
                print(f"{int(target.group(1), 16):x} {pc:x} {symbol}")


# What an instruction is there for. Order matters: the first match wins.
KINDS = [
    ("halt check", r"^(ldar|ldr) .*\[x27\]"),
    ("guest flags", r"^(mrs|msr) .*nzcv"),
    ("FPCR/FPSR", r"^(mrs|msr) .*fpc?s?r"),
    ("guest register load", r"^(ldr|ldp|ldur) .*\[x28"),
    ("guest register store", r"^(str|stp|stur) .*\[x28"),
    ("guest memory", r"^(ld|st)\S* .*\[x25"),
    ("jump", r"^(b|br) "),
]


def kind(text):
    for name, pattern in KINDS:
        if re.match(pattern, text, re.I):
            return name
    return "work"


def count(elf, folder, options, specs):
    os.makedirs(folder, exist_ok=True)
    prefix = os.path.join(folder, "code")
    heads = [pc for _, path in specs for pc in path]
    subprocess.run([TOOL, elf, prefix, *options, *heads], check=True)
    with open(prefix + ".words", "rb") as f:
        words = f.read()
    with open(prefix + ".s", "w") as f:
        f.write(".text\n" + "".join(
            f".inst 0x{int.from_bytes(words[i:i + 4], 'little'):08x}\n" for i in range(0, len(words), 4)))
    subprocess.run([NDK_BIN + "/clang", "--target=aarch64-linux-android24", "-march=armv8.2-a+crypto", "-c",
                    prefix + ".s", "-o", prefix + ".o"], check=True)
    code = {pc: (name, args) for pc, name, args, _ in disassemble(prefix + ".o")}
    blocks, entries = {}, {}
    for line in open(prefix + ".blocks"):
        f = line.split()
        if f[0] == "B":
            pc, _, entry, size, end = (int(x, 16) for x in f[1:])
            blocks[pc] = (entry, size, end)
            for at in range(entry, entry + size, 4):
                entries[at] = pc

    def successors(at):
        name, args = code[at]
        found = re.search(r"\b0x([0-9a-f]+)", args) if re.match(r"^(b|b\..*|cbn?z|tbn?z)$", name) else None
        if name in ("br", "ret", "brk", "udf", "blr", "bl"):
            return []
        target = [int(re.findall(r"\b0x([0-9a-f]+)", args)[-1], 16)] if found else []
        return target if name == "b" else [at + 4] + target

    def leg(start, goal):
        """The shortest run from start to a branch into block `goal`."""
        came = {start: None}
        queue = collections.deque([start])
        while queue:
            at = queue.popleft()
            for to in successors(at):
                if to not in entries:
                    continue
                if entries[to] == goal and (entries[at] != goal or to <= at):
                    path = []
                    while at is not None:
                        path.append(at)
                        at = came[at]
                    return path[::-1], to
                if to not in came:
                    came[to] = at
                    queue.append(to)
        raise SystemExit(f"no way from {start:x} to guest {goal:x}")

    print(f"{'loop':28} {'guest':>5} {'host':>5}  kinds")
    for name, path in specs:
        path = [int(pc, 16) for pc in path]
        at = blocks[path[0]][0]
        # Once to reach the steady state, once to count.
        for _ in range(2):
            trace = []
            for goal in path[1:] + path[:1]:
                steps, at = leg(at, goal)
                trace += steps
        guest, last = 0, None
        for step in trace:
            if entries[step] != last or step == blocks[entries[step]][0]:
                last = entries[step]
                guest += (blocks[last][2] - last) // (2 if "--thumb" in options else 4)
        kinds = collections.Counter()
        with open(os.path.join(folder, name + ".s"), "w") as f:
            last = None
            for step in trace:
                if entries[step] != last:
                    last = entries[step]
                    f.write(f"// guest block {last:x}..{blocks[last][2]:x}\n")
                text = " ".join(code[step])
                kinds[kind(text)] += 1
                f.write(f"{step:6x}: {text:50} // {kind(text)}\n")
        print(f"{name:28} {guest:5} {len(trace):5}  " + ", ".join(f"{k} {n}" for k, n in kinds.most_common()))


def main():
    if len(sys.argv) >= 3 and sys.argv[1] == "loops":
        loops(sys.argv[2])
    elif len(sys.argv) >= 5 and sys.argv[1] == "count":
        options, specs, rest = [], [], sys.argv[4:]
        while rest:
            arg = rest.pop(0)
            if arg == "--opt":
                options += [arg, rest.pop(0)]
            elif arg.startswith("--"):
                options.append(arg)
            else:
                name, path = arg.split("=")
                specs.append((name, path.split(",")))
        count(sys.argv[2], sys.argv[3], options, specs)
    else:
        sys.exit(__doc__)


main()
