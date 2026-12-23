# Throwback32 file, GPL-3.0-or-later; see LICENSE.
"""Differential tester for A32/T32 code: integer, Thumb, VFP and Advanced SIMD.

Each case is a short instruction sequence plus a random CPU state. It runs on
two CPUs:
  - the reference: Unicorn (QEMU's ARM model; `pip install unicorn`), and
  - ours: Dynarmic's arm64 backend, configured like A32Machine, inside the
    static tb32-a32-difftest harness under qemu-aarch64, or on the CPU itself
    on an aarch64 machine (--harness build/host-arm64-plain/tests/...). With
    --qemu "" an x86_64 host build's harness checks the x64 backend.
Every field of the end state is compared, and mismatches are grouped by
instruction and by what differed.

Instructions come from two sources:
  patterns: every INST() line of Dynarmic's asimd.inc and vfp.inc (the
            commented-out ones too, which are the instructions Dynarmic lacks),
            with random operand bits;
  space:    random words anywhere in the ASIMD and VFP encoding spaces, so an
            instruction no table names still gets tried; the reference decides
            what is defined.
T32 cases are the same instructions in their Thumb-2 encodings.

  python3 difftest.py run --count 20000 --seed 1 --out /tmp/dt
  python3 difftest.py show /tmp/dt 1234      # one case, both end states

What real code uses: `hist` counts the instructions of the 32-bit libraries in
APKs by the Dynarmic decoder row that takes them (A32, Thumb16, Thumb32, VFP,
ASIMD), and `run --set corpus` draws cases by those counts (--weight-power),
half from real words with a few operand bits flipped, half with random operand
bits, under random conditions, flags and FPSCR modes. `--set it` runs IT
blocks of 1-4 such Thumb instructions, `--set excl` exclusive-monitor
sequences (LDREX/STREX/CLREX of every size), `--set wide` all three:

  python3 difftest.py hist top50/apks --each --out /tmp/hist.json
  python3 difftest.py run --set wide --hist /tmp/hist.json --count 200000 --out /tmp/w

`--set core` needs no histogram: it draws from every row of the five decoder
tables alike (integer, Thumb16 and Thumb32 too, which patterns and space leave
out), and exits with 1 when ours is at fault. --only takes one instruction:

  python3 difftest.py run --set core --only 'CMP_reg_t2|CRC32' --count 400 --out /tmp/c
The harness takes --ship to run Advanced SIMD float ops under the guest FPSCR
(the shipping A32Machine default). That mode trades exact denormal and NaN
results for speed by design, so its runs pin FPSCR to the standard value
(DN, FZ, round to nearest) where both modes must agree.

`unpred` hunts encodings ours refuses (UNPREDICTABLE or UNDEFINED in
Dynarmic) that the reference runs, from every Thumb16 halfword, data-processing
forms with r0, r1, SP and PC in each register field, or every distinct word in
the 32-bit libraries of given APKs or ELF files (real compiler output):

  python3 difftest.py unpred --thumb16 --regs --out /tmp/unpred.json
  python3 difftest.py unpred --corpus game.apk lib.so --out /tmp/corpus.json
"""

import argparse
import collections
import itertools
import json
import multiprocessing
import multiprocessing.connection
import os
import platform
import random
import re
import resource
import struct
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
DECODER = os.path.join(ROOT, "third_party/dynarmic/src/dynarmic/frontend/A32/decoder")
DEFAULT_HARNESS = os.path.join(ROOT, "build/arm64/tests/tb32-a32-difftest")

CODE_ADDR = 0x00010000
CODE_SIZE = 0x1000
DATA_ADDR = 0x00020000
DATA_SIZE = 0x2000
MAGIC = 0x31435444
SEED_POOL = 64

IN_FMT = "<III16I16III64IIQ"
OUT_FMT = "<II16III64IQII"
IN_SIZE = struct.calcsize(IN_FMT)
OUT_SIZE = struct.calcsize(OUT_FMT)

ST_END, ST_UNDEF, ST_UNPRED, ST_DECODE, ST_FAULT, ST_OTHER, ST_FALLBACK, ST_ELSEWHERE, ST_CRASH = range(9)
STATUS_NAMES = ["end", "undef", "unpredictable", "decode-error", "mem-fault", "exception",
                "interp-fallback", "stopped-elsewhere", "harness-abort"]

FPSCR_MAIN = 0xFFF00000  # NZCV, QC, AHP, DN, FZ, RMode
FPSCR_CUM = 0x0000009F   # IDC, IXC, UFC, OFC, DZC, IOC
CPSR_MASK = 0xF80F0000   # NZCVQ, GE


# ---- encodings ---------------------------------------------------------------

INST_RE = re.compile(r'^\s*(//)?\s*INST\((\w+),\s*"([^"]*)",\s*"([01A-Za-z\-]{32})"\)')


def load_patterns():
    patterns = []
    for name in ("asimd.inc", "vfp.inc"):
        with open(os.path.join(DECODER, name)) as f:
            for line in f:
                m = INST_RE.match(line)
                if not m:
                    continue
                commented, ident, title, bits = m.groups()
                if ident in ("arm_UDF",):
                    continue
                fixed_mask = fixed_val = 0
                for i, ch in enumerate(bits):
                    bit = 31 - i
                    if ch in "01":
                        fixed_mask |= 1 << bit
                        fixed_val |= (ch == "1") << bit
                patterns.append({
                    "id": ident if not commented else "missing:" + ident,
                    "title": title, "bits": bits, "mask": fixed_mask, "value": fixed_val,
                    "cond": bits.startswith("cccc"),
                    "memory": bool(re.search(r"VLD|VST|VPUSH|VPOP", title)),
                })
    return patterns


def fill(pattern, rng):
    word = pattern["value"] | (rng.getrandbits(32) & ~pattern["mask"])
    if pattern["cond"]:
        cond = 0xE if rng.random() < 0.7 else rng.randrange(0xF)
        word = (word & 0x0FFFFFFF) | (cond << 28)
    return word & 0xFFFFFFFF


# Encoding spaces (A32 form): (mask, value) of the class, and whether it
# touches memory.
SPACES = [
    ("asimd-dp", 0xFE000000, 0xF2000000, False),
    ("asimd-ls", 0xFF100000, 0xF4000000, True),
    ("vfp-dp", 0x0F000E10, 0x0E000A00, False),   # cond 1110 .... 101x ...0 ....
    ("vfp-xfer", 0x0F000E10, 0x0E000A10, False), # VMOV core, VMRS/VMSR, VDUP
    ("vfp-64xfer", 0x0FE00E00, 0x0C400A00, False),
    ("vfp-ls", 0x0E000E00, 0x0C000A00, True),
]


def space_word(space, rng):
    _, mask, value, _ = space
    word = value | (rng.getrandbits(32) & ~mask)
    if mask & 0xF0000000 == 0:  # conditional class
        cond = 0xE if rng.random() < 0.7 else rng.randrange(0xF)
        word = (word & 0x0FFFFFFF) | (cond << 28)
    return word & 0xFFFFFFFF


# Coprocessor instructions for coprocessors the app does not install: all but
# cp10/cp11 (the VFP and ASIMD space) and cp15. Every one must be UNDEF.
COPROC_SPACES = [
    ("coproc-ldc-stc", 0x0E000000, 0x0C000000, True),  # also MCRR/MRRC
    ("coproc-cdp", 0x0F000010, 0x0E000000, False),
    ("coproc-mcr-mrc", 0x0F000010, 0x0E000010, False),
]
UNINSTALLED_COPROCS = [0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 12, 13, 14]


def coproc_word(rng):
    space = rng.choice(COPROC_SPACES)
    word = space_word(space, rng)
    if rng.random() < 0.2:
        word = (word & 0x0FFFFFFF) | 0xF0000000  # the unconditional "2" forms
    coproc = rng.choice(UNINSTALLED_COPROCS)
    return (word & ~0xF00) | (coproc << 8), space[3], "%s:p%d" % (space[0], coproc)


def to_thumb(word):
    """A32 encoding -> T32 encoding (first halfword in the high bits)."""
    if word & 0xFE000000 == 0xF2000000:      # ASIMD data processing
        u = (word >> 24) & 1
        return 0xEF000000 | (u << 28) | (word & 0x00FFFFFF)
    if word & 0xFF100000 == 0xF4000000:      # ASIMD element/structure load/store
        return 0xF9000000 | (word & 0x00FFFFFF)
    if word >> 28 == 0xF:                    # unconditional VFP (v8: VSEL, VMAXNM, VRINT...)
        return word
    return 0xE0000000 | (word & 0x0FFFFFFF)  # VFP: cond becomes AL


def classify(word, patterns):
    best = None
    for p in patterns:
        test = word
        if p["cond"]:
            if word >> 28 == 0xF:
                continue
            mask = p["mask"] & 0x0FFFFFFF
        else:
            mask = p["mask"]
        if test & mask == p["value"] & mask:
            if best is None or bin(mask).count("1") > bin(best[1]).count("1"):
                best = (p, mask)
    return best[0]["id"] if best else None


# ---- every A32 decoder table: what real code uses ------------------------------
#
# `hist` names each instruction of the 32-bit libraries in given APKs by the
# Dynarmic decoder row that takes it (A32, Thumb16, Thumb32, VFP, ASIMD), and
# counts them; `run --set corpus|it|excl|wide` then draws cases by those counts.

TABLE_RE = re.compile(r'^\s*(//)?\s*INST\((\w+),\s*"([^"]*)",\s*"([01A-Za-z\-]{16}(?:[01A-Za-z\-]{16})?)"\)')
TABLE_NAMES = ("arm", "thumb16", "thumb32", "asimd", "vfp")
_TABLES = None


def load_tables():
    """Every INST() row of the five tables, each in the order its decoder tries
    them: arm and asimd most fixed bits first, the rest file order; vfp split
    into unconditional and conditional rows. Commented-out rows (instructions
    Dynarmic lacks) come after the live ones, as "missing:<id>". A name used
    twice in one table (two encodings) gets "#2"."""
    global _TABLES
    if _TABLES is not None:
        return _TABLES
    tables, by_key = {}, {}
    for t in TABLE_NAMES:
        live, missing, seen = [], [], collections.Counter()
        with open(os.path.join(DECODER, t + ".inc")) as f:
            for line in f:
                m = TABLE_RE.match(line)
                if not m:
                    continue
                commented, ident, title, bits = m.groups()
                mask = value = 0
                for i, ch in enumerate(bits):
                    if ch in "01":
                        mask |= 1 << (len(bits) - 1 - i)
                        value |= (ch == "1") << (len(bits) - 1 - i)
                uid = ("missing:" if commented else "") + ident
                seen[uid] += 1
                if seen[uid] > 1:
                    uid += "#%d" % seen[uid]
                p = {"id": uid, "title": title, "mask": mask, "value": value, "width": len(bits),
                     "cond": bits.startswith("cccc"), "table": t,
                     "memory": bool(re.search(r"LD|ST|PUSH|POP|PL[DI]|SWP|TBB|TBH|RFE|SRS", title + ident))}
                (missing if commented else live).append(p)
                by_key[uid] = p
        if t in ("arm", "asimd"):
            live.sort(key=lambda p: -bin(p["mask"]).count("1"))
        tables[t] = live + missing
    tables["vfp-uncond"] = [p for p in tables["vfp"] if p["mask"] & 0xF0000000 == 0xF0000000]
    tables["vfp-cond"] = [p for p in tables["vfp"] if p["mask"] & 0xF0000000 != 0xF0000000]
    _TABLES = (tables, by_key)
    return _TABLES


def _a32_key(w):
    return ((w >> 20) & 0xFF) << 4 | (w >> 4) & 0xF | (0x1000 if w >> 28 == 0xF else 0)


def _t32_key(w):
    return (w >> 20) & 0xFFF


_BUCKETS = {}


def _buckets(name, rows, keyfn, nkeys):
    """Candidate rows per key (bits a decoder row may fix), in table order."""
    if name not in _BUCKETS:
        keyed = [(keyfn(p["mask"]), keyfn(p["value"]), p) for p in rows]
        _BUCKETS[name] = [[p for km, kv, p in keyed if k & km == kv] for k in range(nkeys)]
    return _BUCKETS[name]


def asimd_from_thumb(w):
    """Dynarmic's ConvertASIMDInstruction: a T32 ASIMD word in A32 form, or None."""
    if w & 0xEF000000 == 0xEF000000:
        return 0xF2000000 | ((w >> 28) & 1) << 24 | (w & 0x00FFFFFF)
    if w & 0xFF000000 == 0xF9000000:
        return 0xF4000000 | (w & 0x00FFFFFF)
    return None


def a32_form(isa, row, w):
    """The word in the form `row` matches: T32 VFP/ASIMD words become A32."""
    if isa == "T32" and row["table"] == "asimd":
        return asimd_from_thumb(w)
    if isa == "T32" and row["table"] == "vfp" and w >> 28 == 0xE:
        return w  # cond 1110: the A32 form is the same word
    return w


def classify_any(isa, w):
    """The decoder row that takes word w ("A32", "T16" halfword, "T32"), as
    Dynarmic tries the tables: A32 vfp, asimd, arm; T32 vfp, asimd (converted),
    thumb32 for the coprocessor/ASIMD space, else thumb32. None: no row."""
    tables, _ = load_tables()
    def first(rows, word):
        for p in rows:
            if word & p["mask"] == p["value"]:
                return p
        return None
    if isa == "T16":
        return first(_buckets("t16", tables["thumb16"], lambda v: (v >> 8) & 0xFF, 256)[(w >> 8) & 0xFF], w)
    if isa == "A32":
        k = _a32_key(w)
        vfp = tables["vfp-uncond"] if w >> 28 == 0xF else tables["vfp-cond"]
        return (first(_buckets("a32-vfp-u" if w >> 28 == 0xF else "a32-vfp-c", vfp, _a32_key, 0x2000)[k], w)
                or first(_buckets("a32-asimd", tables["asimd"], _a32_key, 0x2000)[k], w)
                or first(_buckets("a32-arm", tables["arm"], _a32_key, 0x2000)[k], w))
    k = _t32_key(w)
    if w & 0xEC000000 == 0xEC000000 or w & 0xFF100000 == 0xF9000000:
        vfp = tables["vfp-uncond"] if w >> 28 == 0xF else tables["vfp-cond"]
        p = first(_buckets("t32-vfp-u" if w >> 28 == 0xF else "t32-vfp-c", vfp, _t32_key, 0x1000)[k], w)
        if p:
            return p
        a = asimd_from_thumb(w)
        if a is not None:
            p = first(_buckets("a32-asimd", tables["asimd"], _a32_key, 0x2000)[_a32_key(a)], a)
            if p:
                return p
    return first(_buckets("t32", tables["thumb32"], _t32_key, 0x1000)[k], w)


# Rows `run` does not draw from the histogram: branches leave the case (immediate
# ones always do), exception and wait instructions stop it on one CPU only,
# SETEND switches data to big-endian, and coprocessors other than cp10/11
# depend on the harness (cp15 is not installed there; `--set coproc` covers the
# rest). YIELD is an exception to Unicorn. IT has its own generator (`--set it`).
# CPS, RFE and SRS stay in: User mode makes them a NOP or a trap (Dynarmic patch
# 0018).
EXCLUDE_RE = re.compile(r"^(?:missing:)?(?:arm|thumb16|thumb32)_(?:B|BL|B_t1|B_t2|B_cond|BL_imm|BLX_imm|BLX_reg|BX|BXJ|"
                        r"CBZ_CBNZ|TBB|TBH|SVC|BKPT|UDF|IT|WFE|WFI|SETEND|CDP|LDC|STC|MCR|MCRR|MRC|"
                        r"MRRC|YIELD)(?:#\d+)?$")


# ARMv8 instructions the guest is told it has (HWCAP2: aes pmull sha1 sha2
# crc32), so a v7 core that refuses them excuses nothing.
ADVERTISED_V8_RE = re.compile(r"CRC32|AESE|AESD|AESMC|AESIMC|SHA1|SHA256|asimd_VMULL$")


def core_classes(isa, only):
    """Every row of the five tables in each ISA that has it, all with one weight."""
    tables, _ = load_tables()
    isas = {"arm": ("A32",), "thumb16": ("T16",), "thumb32": ("T32",), "asimd": ("A32", "T32"), "vfp": ("A32", "T32")}
    rows = []
    for table in TABLE_NAMES:
        for row in tables[table]:
            if EXCLUDE_RE.match(row["id"]) or only and not re.search(only, row["id"]):
                continue
            for cls_isa in isas[table]:
                if isa == "a32" and cls_isa != "A32" or isa == "t32" and cls_isa == "A32":
                    continue
                rows.append({"key": "%s:%s" % (cls_isa, row["id"]), "isa": cls_isa, "row": row,
                             "weight": 1, "samples": []})
    if not rows:
        sys.exit("--only %s names no instruction" % only)
    return rows


def core_word(cls, rng):
    """A random word that the decoder gives to this very row: free operand bits
    can also spell a special case with a row of its own (NOP and WFE)."""
    for _ in range(20):
        w = corpus_word(cls, rng)
        if classify_any(cls["isa"], w) is cls["row"]:
            break
    return w


def hist_worker(args):
    """Instruction counts of one library: {class key: [count, sample words]}."""
    path, member = args
    import zipfile
    if member:
        with zipfile.ZipFile(path) as z:
            data = z.read(member)
    else:
        with open(path, "rb") as f:
            data = f.read()
    try:
        counts, ranges, how = elf_code_words(data, count=True, whole=True)
    except (struct.error, IndexError, ValueError) as e:  # packed or damaged
        return "%s %s: unreadable ELF (%s)" % (os.path.basename(path), member or "", str(e)[:60]), {}
    del data
    import zlib
    rng = random.Random(zlib.crc32(("%s %s" % (path, member)).encode()))
    classes = {}
    for (isa, w), n in counts.items():
        row = classify_any(isa, w)
        key = "%s:%s" % (isa, row["id"] if row else "none")
        c = classes.setdefault(key, [0, 0, []])
        c[0] += n
        c[1] += 1
        # a reservoir of distinct words, in the form the row matches
        form = a32_form(isa, row, w) if row else w
        if len(c[2]) < 48:
            c[2].append(form)
        elif rng.randrange(c[1]) < 48:
            c[2][rng.randrange(48)] = form
    return "%s %s: %d ranges by %s, %d instructions" % (
        os.path.basename(path), member or "", ranges, how, sum(counts.values())), classes


def lib_members(path):
    """(path, member or None, sha1, size) of each 32-bit ARM library in an APK,
    a split-APK folder or an ELF file."""
    import hashlib
    import zipfile
    files = sorted(os.path.join(path, n) for n in os.listdir(path)) if os.path.isdir(path) else [path]
    out = []
    for file in files:
        if zipfile.is_zipfile(file):
            with zipfile.ZipFile(file) as z:
                for name in z.namelist():
                    if re.match(r"lib/armeabi[^/]*/[^/]+\.so$", name):
                        data = z.read(name)
                        out.append((file, name, hashlib.sha1(data).hexdigest(), len(data)))
        elif os.path.isfile(file):
            with open(file, "rb") as f:
                if f.read(4) != b"\x7fELF":
                    continue
                f.seek(0)
                data = f.read()
            out.append((file, None, hashlib.sha1(data).hexdigest(), len(data)))
    return out


def cmd_hist(args):
    paths = []
    for p in args.corpus:
        paths += sorted(os.path.join(p, n) for n in os.listdir(p)) if args.each and os.path.isdir(p) else [p]
    with multiprocessing.Pool(args.jobs) as pool:
        listed = sum(pool.map(lib_members, paths), [])
        unique = {}
        for file, member, sha, size in listed:
            unique.setdefault(sha, (size, file, member))
        print("%d libraries, %d distinct" % (len(listed), len(unique)), flush=True)
        # biggest first, so the long ones start early
        jobs = [(file, member) for _, file, member in sorted(unique.values(), reverse=True)]
        merged, coverage = {}, []
        rng = random.Random(args.seed)
        for line, classes in pool.imap_unordered(hist_worker, jobs):
            coverage.append(line)
            for key, (n, distinct, samples) in classes.items():
                m = merged.setdefault(key, {"count": 0, "distinct": 0, "libs": 0, "samples": []})
                m["count"] += n
                m["distinct"] += distinct
                m["libs"] += 1
                m["samples"] += samples
                if len(m["samples"]) > 256:
                    m["samples"] = rng.sample(m["samples"], 256)
    _, by_key = load_tables()
    total = sum(m["count"] for m in merged.values())
    out = {"total": total, "libraries": len(unique), "coverage": sorted(coverage), "classes": {}}
    for key, m in sorted(merged.items(), key=lambda kv: -kv[1]["count"]):
        ident = key.split(":", 1)[1]
        row = by_key.get(ident)
        out["classes"][key] = {"count": m["count"], "share": m["count"] / total, "distinct": m["distinct"],
                               "libs": m["libs"], "title": row["title"] if row else "",
                               "excluded": bool(EXCLUDE_RE.match(ident)),
                               "samples": ["%08x" % s for s in m["samples"]]}
    with open(args.out, "w") as f:
        json.dump(out, f, indent=1)
    print("%d instructions in %d classes (%s)" % (total, len(merged), args.out))
    for key, c in list(out["classes"].items())[:args.top]:
        print("%7.3f%%  %-40s %s" % (100 * c["share"], key, c["title"]))


def load_hist(path, isa, power):
    """Classes to draw from, with weights count**power."""
    _, by_key = load_tables()
    with open(path) as f:
        hist = json.load(f)
    rows = []
    for key, c in hist["classes"].items():
        cls_isa, ident = key.split(":", 1)
        if ident == "none" or EXCLUDE_RE.match(ident) or ident not in by_key:
            continue
        if isa == "a32" and cls_isa != "A32" or isa == "t32" and cls_isa == "A32":
            continue
        rows.append({"key": key, "isa": cls_isa, "row": by_key[ident], "weight": c["count"] ** power,
                     "samples": [int(s, 16) for s in c["samples"]]})
    return rows


def corpus_word(cls, rng):
    """A word of this class: a real one with a few operand bits flipped, or the
    row's fixed bits with random operand bits; in its ISA's encoding."""
    row = cls["row"]
    full = (1 << row["width"]) - 1
    free = ~row["mask"] & full
    if cls["samples"] and rng.random() < 0.5:
        w = rng.choice(cls["samples"])
        bits = [b for b in range(row["width"]) if free >> b & 1]
        for _ in range(rng.randrange(4) if bits else 0):
            w ^= 1 << rng.choice(bits)
    else:
        w = row["value"] | (rng.getrandbits(row["width"]) & free)
    if cls["isa"] == "A32" and row["cond"]:
        cond = w >> 28 if rng.random() < 0.6 and w >> 28 != 0xF else rng.randrange(0xF)
        w = (w & 0x0FFFFFFF) | cond << 28
    if cls["isa"] == "T32" and row["table"] in ("asimd", "vfp"):
        w = to_thumb(w)
    return w & full


def word_bytes(isa, w):
    if isa == "T16":
        return struct.pack("<H", w)
    if isa == "T32":
        return struct.pack("<HH", w >> 16, w & 0xFFFF)
    return struct.pack("<I", w)


def it_block(thumb, cum, rng):
    """IT plus 1-4 Thumb instructions (drawn from `thumb` by `cum`) under it:
    the code, a name, and whether any of them touches memory."""
    k = rng.randint(1, 4)
    firstcond = 0xE if rng.random() < 0.1 else rng.randrange(0xE)
    mask = 1 << (4 - k)
    for i in range(k - 1):
        # each later slot: then (bit = firstcond[0]) or else; AL takes no else
        bit = firstcond & 1 if firstcond == 0xE else rng.getrandbits(1)
        mask |= bit << (3 - i)
    code = struct.pack("<H", 0xBF00 | firstcond << 4 | mask)
    memory = False
    for _ in range(k):
        cls = rng.choices(thumb, cum_weights=cum)[0]
        code += word_bytes(cls["isa"], corpus_word(cls, rng))
        memory = memory or cls["row"]["memory"]
    return code, "it%d" % k, memory


# Exclusive monitor sequences. Variants whose result the architecture leaves
# IMPLEMENTATION DEFINED or UNPREDICTABLE are marked so a difference there is
# not counted as a fault of ours.
EXCL_VARIANTS = [
    ("pair", False),          # LDREX; STREX same address: succeeds
    ("pair-dmb", False),      # LDREX; DMB; STREX
    ("clrex", False),         # LDREX; CLREX; STREX: fails
    ("no-ldrex", False),      # STREX alone: fails
    ("reload", False),        # LDREX a; LDREX b; STREX b: succeeds
    ("other-addr", True),     # LDREX a; STREX b
    ("plain-store", True),    # LDREX a; STR a; STREX a
    ("size-mismatch", True),  # LDREX size x; STREX size y
]


def _excl_words(thumb, size, rt, rt2, rn, rd):
    """(LDREX, STREX) words for size 1, 2, 4 or 8 (8: rt, rt2 pair)."""
    if thumb:
        ld = {1: 0xE8D00F4F, 2: 0xE8D00F5F, 4: 0xE8500F00, 8: 0xE8D0007F}[size] | rn << 16 | rt << 12
        st = {1: 0xE8C00F40 | rt << 12 | rd, 2: 0xE8C00F50 | rt << 12 | rd, 4: 0xE8400000 | rt << 12 | rd << 8,
              8: 0xE8C00070 | rt << 12 | rt2 << 8 | rd}[size] | rn << 16
        if size == 8:
            ld |= rt2 << 8
        return ld, st
    ld = {1: 0xE1D00F9F, 2: 0xE1F00F9F, 4: 0xE1900F9F, 8: 0xE1B00F9F}[size] | rn << 16 | rt << 12
    st = {1: 0xE1C00F90, 2: 0xE1E00F90, 4: 0xE1800F90, 8: 0xE1A00F90}[size] | rn << 16 | rd << 12 | rt
    return ld, st


def excl_case(rng, thumb, ship):
    variant, impdef = rng.choice(EXCL_VARIANTS)
    size = rng.choice([1, 2, 4, 4, 4, 8])
    size2 = rng.choice([s for s in (1, 2, 4, 8) if s != size]) if variant == "size-mismatch" else size
    # All distinct, SP, LR and PC kept out. A32 pairs take an even rt and
    # rt2 = rt + 1; T32 pairs any two.
    if thumb:
        rt, rt2, rn, rn2, rd, rs = rng.sample(range(13), 6)
    else:
        rt = rng.choice((0, 2, 4, 6, 8, 10))
        rt2 = rt + 1
        rn, rn2, rd, rs = rng.sample([r for r in range(13) if r not in (rt, rt2)], 4)
    case = rand_case(rng, 0, thumb, False, ship)
    for r, size_r in ((rn, size), (rn2, size2)):
        addr = DATA_ADDR + 0x100 + rng.randrange(0, 0x1000 // 8) * 8
        if size_r > 1 and rng.random() < 0.1:
            addr += rng.randrange(1, size_r)  # unaligned: a core faults
        case["regs"][r] = addr
    ld, st = _excl_words(thumb, size, rt, rt2, rn, rd)
    words = []
    if variant == "pair":
        words = [ld, st]
    elif variant == "pair-dmb":
        words = [ld, 0xF3BF8F5B if thumb else 0xF57FF05B, st]
    elif variant == "clrex":
        words = [ld, 0xF3BF8F2F if thumb else 0xF57FF01F, st]
    elif variant == "no-ldrex":
        words = [st]
    elif variant == "reload":
        ld2, st2 = _excl_words(thumb, size, rt, rt2, rn2, rd)
        words = [ld, ld2, st2]
    elif variant == "other-addr":
        _, st2 = _excl_words(thumb, size, rt, rt2, rn2, rd)
        words = [ld, st2]
    elif variant == "plain-store":
        store = (0xF8C00000 | rn << 16 | rs << 12) if thumb else (0xE5800000 | rn << 16 | rs << 12)
        words = [ld, store, st]
    else:
        _, st2 = _excl_words(thumb, size2, rt, rt2, rn, rd)
        words = [ld, st2]
    code = b"".join(word_bytes("T32" if thumb else "A32", w) for w in words)
    return case, code, "excl:%s:%d%s" % (variant, size, "/%d" % size2 if size2 != size else ""), impdef


def make_wide_cases(args):
    """Cases for --set core, corpus, it, excl or wide (the last three mixed)."""
    core = args.set == "core"
    classes = core_classes(args.isa, args.only) if core else load_hist(args.hist, args.isa, args.weight_power)
    cum = list(itertools.accumulate(c["weight"] for c in classes))
    thumb_classes = [c for c in classes if c["isa"] != "A32"]
    thumb_cum = list(itertools.accumulate(c["weight"] for c in thumb_classes))
    rng = random.Random(args.seed)
    cases, sources = [], []
    ship = args.config == "ship"
    for _ in range(args.count):
        kind = args.set
        if kind == "wide":
            kind = rng.choices(["corpus", "it", "excl"], weights=[75, 15, 10])[0]
        if kind == "it" and args.isa == "a32":
            kind = "corpus"
        if kind in ("core", "corpus"):
            cls = rng.choices(classes, cum_weights=cum)[0]
            w = core_word(cls, rng) if core else corpus_word(cls, rng)
            case = rand_case(rng, w, cls["isa"] != "A32", cls["row"]["memory"], ship)
            case["code"] = word_bytes(cls["isa"], w)
            name = cls["key"]
        elif kind == "it":
            code, name, memory = it_block(thumb_classes, thumb_cum, rng)
            case = rand_case(rng, struct.unpack_from("<H", code)[0], True, memory, ship)
            case["code"] = code
        else:
            thumb = args.isa == "t32" or (args.isa == "both" and rng.random() < 0.5)
            case, code, name, impdef = excl_case(rng, thumb, ship)
            case["code"] = code
            case["impdef"] = impdef
            case["word"] = struct.unpack_from("<I", code)[0] if not thumb else 0
        cases.append(case)
        sources.append(name)
    return cases, sources


# ---- states ------------------------------------------------------------------

F32_SPECIAL = [0x00000000, 0x80000000, 0x00000001, 0x807FFFFF, 0x007FFFFF, 0x00800000,
               0x80800000, 0x7F7FFFFF, 0x7F800000, 0xFF800000, 0x7FC00000, 0xFFC00000,
               0x7F800001, 0x7FBFFFFF, 0xFFC12345, 0x7FA54321, 0x3F800000, 0xBF800000,
               0x3F000000, 0x3FC00000, 0x4F000000, 0x4F800000, 0xCF000000, 0xCF000001,
               0x5F000000, 0x47000000, 0x46FFFE00, 0x3EFFFFFF, 0x40490FDB, 0x00400000]
F64_SPECIAL = [0x0000000000000000, 0x8000000000000000, 0x0000000000000001,
               0x000FFFFFFFFFFFFF, 0x0010000000000000, 0x7FEFFFFFFFFFFFFF,
               0x7FF0000000000000, 0xFFF0000000000000, 0x7FF8000000000000,
               0x7FF0000000000001, 0xFFF8000000012345, 0x3FF0000000000000,
               0xBFF0000000000000, 0x3FE0000000000000, 0x41E0000000000000,
               0x41F0000000000000, 0xC1E0000000000000, 0x43E0000000000000,
               0x3810000000000000, 0x47EFFFFFE0000000, 0x36A0000000000000]
INT_SPECIAL = [0, 1, 2, 0x7F, 0x80, 0xFF, 0x100, 0x7FFF, 0x8000, 0xFFFF, 0x10000,
               0x7FFFFFFF, 0x80000000, 0xFFFFFFFF, 0xFFFFFFFE, 0x80000001, 0x40000000]


def rand_f32(rng):
    r = rng.random()
    if r < 0.3:
        return rng.choice(F32_SPECIAL)
    if r < 0.85:
        return (rng.getrandbits(1) << 31) | (rng.randrange(100, 160) << 23) | rng.getrandbits(23)
    return rng.getrandbits(32)


def rand_f64(rng):
    r = rng.random()
    if r < 0.3:
        return rng.choice(F64_SPECIAL)
    if r < 0.85:
        return (rng.getrandbits(1) << 63) | (rng.randrange(900, 1150) << 52) | rng.getrandbits(52)
    return rng.getrandbits(64)


def rand_lane_word(rng):
    r = rng.random()
    if r < 0.3:
        return rng.choice(INT_SPECIAL)
    if r < 0.45:
        # two halfwords or four bytes from the edges
        h = [rng.choice([0, 1, 0x7F, 0x80, 0xFF, 0x7FFF, 0x8000, 0xFFFF, rng.getrandbits(16)])
             for _ in range(2)]
        return (h[0] & 0xFFFF) | ((h[1] & 0xFFFF) << 16)
    if r < 0.55:
        return int.from_bytes(bytes(rng.choice([0, 1, 0x7F, 0x80, 0xFF, rng.getrandbits(8)])
                                    for _ in range(4)), "little")
    return rng.getrandbits(32)


def rand_dreg(rng):
    r = rng.random()
    if r < 0.35:
        return rand_f32(rng) | (rand_f32(rng) << 32)
    if r < 0.55:
        return rand_f64(rng)
    return rand_lane_word(rng) | (rand_lane_word(rng) << 32)


def rand_fpscr(rng, ship):
    if ship:
        control = 0x03000000  # DN | FZ, round to nearest: the standard FPSCR
    else:
        control = rng.choice([0, 0, 0x03000000, 0x02000000, 0x01000000]) | (rng.randrange(4) << 22)
        if rng.random() < 0.1:
            control |= 0x04000000  # AHP
    flags = rng.getrandbits(5) << 27  # NZCV, QC
    return control | flags


def rand_case(rng, word, thumb, memory, ship):
    regs = []
    for i in range(16):
        if memory and rng.random() < 0.85:
            align = rng.choice([1, 2, 4, 8, 16, 32, 32, 32])
            regs.append(DATA_ADDR + 0x800 + rng.randrange(0, 0x1000 // align) * align)
        elif rng.random() < 0.3:
            regs.append(rng.choice(INT_SPECIAL))
        else:
            regs.append(rng.getrandbits(32))
    ext = []
    for _ in range(32):
        d = rand_dreg(rng)
        ext += [d & 0xFFFFFFFF, d >> 32]
    cpsr = rng.getrandbits(5) << 27 | rng.getrandbits(4) << 16
    return {
        "word": word, "thumb": thumb, "regs": regs, "cpsr": cpsr,
        "fpscr": rand_fpscr(rng, ship), "ext": ext, "seed": rng.randrange(SEED_POOL),
    }


def code_bytes(case):
    if "code" in case:  # raw bytes: Thumb16 halfwords, IT blocks, sequences
        return case["code"] + (struct.pack("<H", 0xDF00) if case["thumb"] else struct.pack("<I", 0xEF000000))
    words = case["words"] if "words" in case else [case["word"]]
    out = b""
    for w in words:
        if case["thumb"]:
            out += struct.pack("<HH", w >> 16, w & 0xFFFF)
        else:
            out += struct.pack("<I", w)
    out += struct.pack("<H", 0xDF00) if case["thumb"] else struct.pack("<I", 0xEF000000)
    return out


def pack_case(case):
    code = code_bytes(case)
    padded = code + b"\0" * (64 - len(code))
    return struct.pack(IN_FMT, MAGIC, 1 if case["thumb"] else 0, len(code),
                       *struct.unpack("<16I", padded), *case["regs"], case["cpsr"],
                       case["fpscr"], *case["ext"], 0, case["seed"])


# ---- memory ------------------------------------------------------------------

def splitmix_page(seed):
    state = seed
    out = bytearray()
    mask = (1 << 64) - 1
    for _ in range(DATA_SIZE // 8):
        state = (state + 0x9E3779B97F4A7C15) & mask
        z = state
        z = ((z ^ (z >> 30)) * 0xBF58476D1CE4E5B9) & mask
        z = ((z ^ (z >> 27)) * 0x94D049BB133111EB) & mask
        out += struct.pack("<Q", z ^ (z >> 31))
    return bytes(out)


PAGES = None


def pages():
    global PAGES
    if PAGES is None:
        PAGES = [splitmix_page(s) for s in range(SEED_POOL)]
    return PAGES


def fnv(data):
    h = 0xCBF29CE484222325
    for b in data:
        h = ((h ^ b) * 0x100000001B3) & 0xFFFFFFFFFFFFFFFF
    return h


# ---- reference ---------------------------------------------------------------

UC = None
# The exception the reference took, from its interrupt hook. Without the hook
# Unicorn reports every exception as UC_ERR_EXCEPTION, so an alignment fault
# (a data abort) would read as UNDEF.
REF_EXCEPTION = []
EXCP_UDEF, EXCP_DATA_ABORT = 1, 4  # QEMU's numbers
FAULT_DATA_ABORT = 1004  # fault code for an abort that is not an unmapped access


def reference_cpu(model):
    import unicorn
    from unicorn import arm_const as A
    uc = unicorn.Uc(unicorn.UC_ARCH_ARM, unicorn.UC_MODE_ARM)
    uc.ctl_set_cpu_model(getattr(A, model))
    uc.mem_map(CODE_ADDR, CODE_SIZE, unicorn.UC_PROT_ALL)
    uc.mem_map(DATA_ADDR, DATA_SIZE, unicorn.UC_PROT_READ | unicorn.UC_PROT_WRITE)

    def on_exception(uc, intno, _):
        REF_EXCEPTION.append(intno)
        uc.emu_stop()
    uc.hook_add(unicorn.UC_HOOK_INTR, on_exception)
    return uc


def run_reference(uc, case, want_memory=False):
    import unicorn
    from unicorn import arm_const as A
    code = code_bytes(case)
    term = 2 if case["thumb"] else 4
    # The whole page, as the harness does: a literal load may read past the block.
    uc.mem_write(CODE_ADDR, code + b"\0" * (CODE_SIZE - len(code)))
    # Unicorn can keep a translated block for the old code at this address (seen
    # after a block that ended in UNDEF): drop them all, or the next case reruns it.
    uc.ctl_remove_cache(CODE_ADDR, CODE_ADDR + CODE_SIZE)
    uc.mem_write(DATA_ADDR, pages()[case["seed"]])
    # CPSR first: Unicorn starts in SVC mode, and SP/LR are banked per mode.
    uc.reg_write(A.UC_ARM_REG_CPSR, (case["cpsr"] & CPSR_MASK) | 0x10 | (0x20 if case["thumb"] else 0))
    for i in range(15):
        uc.reg_write(A.UC_ARM_REG_R0 + i if i < 13 else (A.UC_ARM_REG_SP if i == 13 else A.UC_ARM_REG_LR),
                     case["regs"][i])
    uc.reg_write(A.UC_ARM_REG_FPEXC, 0x40000000)
    uc.reg_write(A.UC_ARM_REG_FPSCR, case["fpscr"])
    ext = case["ext"]
    for d in range(32):
        uc.reg_write(A.UC_ARM_REG_D0 + d, ext[2 * d] | (ext[2 * d + 1] << 32))
    end = CODE_ADDR + len(code) - term
    status = ST_END
    fault = 0
    REF_EXCEPTION.clear()
    try:
        uc.emu_start(CODE_ADDR | (1 if case["thumb"] else 0), end, count=64)
    except unicorn.UcError as e:
        if e.errno in (unicorn.UC_ERR_READ_UNMAPPED, unicorn.UC_ERR_WRITE_UNMAPPED,
                       unicorn.UC_ERR_READ_PROT, unicorn.UC_ERR_WRITE_PROT,
                       unicorn.UC_ERR_READ_UNALIGNED, unicorn.UC_ERR_WRITE_UNALIGNED):
            status = ST_FAULT
        elif e.errno in (unicorn.UC_ERR_INSN_INVALID, unicorn.UC_ERR_EXCEPTION):
            status = ST_UNDEF
        else:
            status = ST_OTHER
        fault = e.errno
    if REF_EXCEPTION:
        intno = REF_EXCEPTION[0]
        status = {EXCP_UDEF: ST_UNDEF, EXCP_DATA_ABORT: ST_FAULT}.get(intno, ST_OTHER)
        fault = FAULT_DATA_ABORT if intno == EXCP_DATA_ABORT else unicorn.UC_ERR_EXCEPTION
        if status == ST_OTHER:
            fault = 1000 + intno
    pc = uc.reg_read(A.UC_ARM_REG_PC)
    if status == ST_END and pc != end:
        status = ST_ELSEWHERE
    regs = [uc.reg_read(A.UC_ARM_REG_R0 + i) for i in range(13)]
    regs += [uc.reg_read(A.UC_ARM_REG_SP), uc.reg_read(A.UC_ARM_REG_LR), pc]
    out_ext = []
    for d in range(32):
        v = uc.reg_read(A.UC_ARM_REG_D0 + d)
        out_ext += [v & 0xFFFFFFFF, v >> 32]
    memory = bytes(uc.mem_read(DATA_ADDR, DATA_SIZE))
    result = {
        "status": status, "pc": pc, "regs": regs, "cpsr": uc.reg_read(A.UC_ARM_REG_CPSR),
        "fpscr": uc.reg_read(A.UC_ARM_REG_FPSCR), "ext": out_ext,
        "mem_hash": fnv(memory), "fault": fault,
    }
    if want_memory:
        result["memory"] = memory
    return result


def no_core_dump():
    """A limit of 1, not 0: where core_pattern is a pipe (Ubuntu's apport) the kernel starts that at 0 too, which
    takes a second a death, and never at 1."""
    hard = resource.getrlimit(resource.RLIMIT_CORE)[1]
    if hard != 0:
        resource.setrlimit(resource.RLIMIT_CORE, (1, hard))


def reference_worker(args):
    """End states on the reference CPU, each with the status a v7 core
    (Cortex-A15) gives, which marks the ARMv8-only encodings."""
    blob, model, v7_model = args
    no_core_dump()
    uc = reference_cpu(model)
    v7 = reference_cpu(v7_model)
    cases = [unpack_in(blob[i:i + IN_SIZE]) for i in range(0, len(blob), IN_SIZE)]
    return [(run_reference(uc, c), run_reference(v7, c)["status"]) for c in cases]


def _answer(sender, work, args):
    try:
        sender.send((work(args), None))
    except Exception as error:
        sender.send((None, error))


def in_processes(tasks, jobs):
    """[(work, args)], each in a process of its own, `jobs` at once: what work(args) returns, or None where the
    process died. This thread starts them all: with a ProcessPoolExecutor in each of two threads a worker is
    forked while the other thread holds a lock, and on Python 3.14 it then never ends."""
    context = multiprocessing.get_context("fork")
    answers = [None] * len(tasks)
    waiting = list(enumerate(tasks))[::-1]
    running = {}
    while waiting or running:
        while waiting and len(running) < jobs:
            number, (work, args) = waiting.pop()
            receiver, sender = context.Pipe(duplex=False)
            process = context.Process(target=_answer, args=(sender, work, args), daemon=True)
            process.start()
            sender.close()  # the worker has the only one left, so its death ends the pipe
            running[receiver] = number, process
        for receiver in multiprocessing.connection.wait(list(running)):
            number, process = running.pop(receiver)
            try:
                answers[number], error = receiver.recv()
            except (EOFError, OSError):
                error = None
            receiver.close()
            process.join()
            if error:
                raise error
    return answers


def unpack_in(raw):
    v = struct.unpack(IN_FMT, raw)
    flags, code_len = v[1], v[2]
    code = struct.pack("<16I", *v[3:19])[:code_len]
    thumb = bool(flags & 1)
    term = 2 if thumb else 4
    body = code[:-term]
    if thumb:  # halfwords: a body may hold Thumb16 instructions
        words = list(struct.unpack("<%dH" % (len(body) // 2), body))
    else:
        words = list(struct.unpack("<%dI" % (len(body) // 4), body))
    return {"words": words, "code": body, "thumb": thumb, "regs": list(v[19:35]), "cpsr": v[35],
            "fpscr": v[36], "ext": list(v[37:101]), "seed": v[102]}


# ---- ours --------------------------------------------------------------------

def parse_ours(data, dump):
    step = OUT_SIZE + (DATA_SIZE if dump else 0)
    results = []
    for i in range(0, len(data) - step + 1, step):
        v = struct.unpack(OUT_FMT, data[i:i + OUT_SIZE])
        r = {"status": v[0], "pc": v[1], "regs": list(v[2:18]), "cpsr": v[18], "fpscr": v[19],
             "ext": list(v[20:84]), "mem_hash": v[84], "fault": v[85], "exception": v[86]}
        if dump:
            r["memory"] = data[i + OUT_SIZE:i + step]
        results.append(r)
    return results


def run_ours(blob, harness, qemu, flags, dump=False):
    """Our end states. A case that makes the harness abort (a Dynarmic assert)
    gets a harness-abort record, and the rest of the batch runs on."""
    cmd = ([qemu] if qemu else []) + [harness, "--trace"] + flags + (["--dump"] if dump else [])
    results = []
    while blob:
        proc = subprocess.run(cmd, input=blob, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        done = parse_ours(proc.stdout, dump)
        if proc.returncode == 0:
            return results + done
        traced = re.findall(rb"^case (\d+)$", proc.stderr, re.M)
        if not traced:
            raise RuntimeError("harness failed (%d): %s" % (proc.returncode, proc.stderr[-2000:]))
        bad = int(traced[-1])
        message = re.sub(rb"^case \d+\n", b"", proc.stderr, flags=re.M).decode(errors="replace")
        results += done[:bad]
        results.append({"status": ST_CRASH, "pc": 0, "regs": [0] * 16, "cpsr": 0, "fpscr": 0,
                        "ext": [0] * 64, "mem_hash": 0, "fault": 0, "exception": 0,
                        "crash": message.strip()[:300], "memory": b"\0" * DATA_SIZE})
        blob = blob[(bad + 1) * IN_SIZE:]
    return results


def ours_worker(args):
    blob, harness, qemu, flags = args
    no_core_dump()
    return run_ours(blob, harness, qemu, flags)


# ---- comparison --------------------------------------------------------------

def compare(case, ref, ours):
    """The fields that differ, as category names."""
    diffs = []
    if ref["status"] == ST_CRASH:
        return diffs  # no reference to compare with
    if ref["status"] != ours["status"]:
        diffs.append("status:%s/%s" % (STATUS_NAMES[ref["status"]], STATUS_NAMES[ours["status"]]))
        return diffs
    if ref["status"] != ST_END:
        return diffs  # both stopped the same way; the state is not comparable
    if ref["regs"][:15] != ours["regs"][:15]:
        diffs.append("gpr")
    if (ref["cpsr"] ^ ours["cpsr"]) & CPSR_MASK:
        diffs.append("cpsr")
    x = ref["fpscr"] ^ ours["fpscr"]
    if x & 0xF0000000:
        diffs.append("fpscr.nzcv")
    if x & 0x08000000:
        diffs.append("fpscr.qc")
    if x & 0x07F00000:
        diffs.append("fpscr.ctl")
    if x & FPSCR_CUM:
        diffs.append("fpscr.cum")
    if ref["ext"] != ours["ext"]:
        diffs.append("ext")
    if ref["mem_hash"] != ours["mem_hash"]:
        diffs.append("mem")
    return diffs


SIGILL_STATUSES = (ST_UNDEF, ST_UNPRED, ST_DECODE)


def condition_passed(cond, cpsr):
    n, z, c, v = (cpsr >> 31) & 1, (cpsr >> 30) & 1, (cpsr >> 29) & 1, (cpsr >> 28) & 1
    base = [z, c, n, v, c and not z, n == v, not z and n == v, True][cond >> 1]
    return bool(base) != bool(cond & 1 and cond != 0xF)


def odd_pair(case):
    """LDREXD or LDAEXD of an odd register: UNPREDICTABLE, but ours runs it."""
    return not case["thumb"] and case.get("word", 0) & 0x0FF010F0 == 0x01B01090


def must_run(case):
    """UNPREDICTABLE in the manual, but compilers emit it and every CPU runs it:
    the Thumb CMP of two low registers in its second encoding (patch 0016)."""
    return case["thumb"] and case.get("word", 0) & 0xFFFFFFC0 == 0x4500


def store_at_pc(case):
    """A Thumb STR, STRB or STRH with the PC as its base: UNDEFINED in the manual,
    but Unicorn runs it."""
    return case["thumb"] and case.get("word", 0) & 0xFF1F0000 == 0xF80F0000


# What a mismatch means for a guest, most serious first. Only "abort", "value",
# "status" and "flags" are faults of ours; the rest are allowed differences.
CATEGORY_NOTES = {
    "abort": "the harness process died (a Dynarmic assert): the guest process would too",
    "value": "both ran it; registers, memory, NZCV or QC differ",
    "status": "one CPU ran it and the other refused or faulted",
    "flags": "only FPSCR cumulative exception flags (IOC..IDC) differ",
    "unpredictable": "ours stops on an UNPREDICTABLE encoding; a CPU runs it or faults its own way",
    "reference": "the reference runs an encoding the manual makes UNDEFINED",
    "cond-fail-undef": "an undefined encoding whose condition fails: trap or NOP is IMPLEMENTATION DEFINED",
    "alignment": "the reference takes an alignment fault (LDRD, LDM, LDREX, VLDR...); ours does the access",
    "impdef": "an exclusive-monitor sequence the architecture leaves IMPLEMENTATION DEFINED",
    "same-sigill": "undefined vs unpredictable vs decode error: the guest gets SIGILL either way",
    "v8-only": "a v7 core refuses it: not part of armeabi-v7a",
}


def category(case, ref, ours, diffs, v8):
    if ours["status"] == ST_CRASH:
        return "abort"
    if v8:
        return "v8-only"
    if case.get("impdef"):
        return "impdef"
    if ref["status"] != ours["status"]:
        if (ref["status"] == ST_FAULT and ours["status"] == ST_END
                and ref["fault"] == FAULT_DATA_ABORT):
            return "alignment"
        if ref["status"] in SIGILL_STATUSES and ours["status"] in SIGILL_STATUSES:
            return "same-sigill"
        word = case["words"][0] if "words" in case else case["word"]
        cond = word >> 28
        if (not case["thumb"] and ref["status"] == ST_END and ours["status"] in SIGILL_STATUSES
                and cond < 0xE and not condition_passed(cond, case["cpsr"])):
            return "cond-fail-undef"
        if ours["status"] == ST_UNPRED and not must_run(case) or odd_pair(case):
            return "unpredictable"
        if ours["status"] == ST_UNDEF and store_at_pc(case):
            return "reference"
        return "status"
    if diffs == ["fpscr.cum"]:
        return "flags"
    return "value"


# ---- driver ------------------------------------------------------------------

def make_cases(args, patterns):
    rng = random.Random(args.seed)
    cases = []
    sources = []
    wanted = [p for p in patterns if not args.only or re.search(args.only, p["id"])]
    for i in range(args.count):
        thumb = args.isa == "t32" or (args.isa == "both" and rng.random() < 0.5)
        name = None
        if args.set == "coproc":
            word, memory, name = coproc_word(rng)
        elif args.set == "patterns" or (args.set == "both" and rng.random() < 0.7):
            p = rng.choice(wanted)
            word, memory = fill(p, rng), p["memory"]
        else:
            space = rng.choice(SPACES)
            word, memory = space_word(space, rng), space[3]
        name = name or classify(word, patterns) or "unnamed:%08x" % (word & 0xFFF00F10)
        if thumb:
            word = to_thumb(word)
        case = rand_case(rng, word, thumb, memory, args.config == "ship")
        if args.chain > 1 and not memory and rng.random() < 0.3:
            # a few instructions of the same class in one block: the register
            # allocator sees values flow between them
            extra = []
            for _ in range(args.chain - 1):
                p = rng.choice([q for q in patterns if not q["memory"] and not q["id"].startswith("missing")])
                w = fill(p, rng)
                extra.append(to_thumb(w) if thumb else w)
            case["words"] = [word] + extra
        cases.append(case)
        sources.append(name)
    return cases, sources


def execute(blob, count, args, flags):
    """Runs the packed cases on the reference (and the v7 model) and on ours."""
    shards = max(1, min(args.jobs, count // 200 or 1))
    per = (count + shards - 1) // shards
    chunks = [blob[i * per * IN_SIZE:(i + 1) * per * IN_SIZE] for i in range(shards)]
    answers = in_processes([(ours_worker, (c, args.harness, args.qemu, flags)) for c in chunks], args.jobs)
    assert None not in answers, "a worker of ours died"
    ours = sum(answers, [])
    # On aarch64 Unicorn 2.1.4 dies on some words (SIGILL in its own generated code). Small pieces: one that
    # holds such a word runs again in halves, down to the case, which comes back as ST_CRASH.
    refs_v7 = [({"status": ST_CRASH}, ST_CRASH)] * count
    pieces = [range(i, min(i + 100, count)) for i in range(0, count, 100)]
    while pieces:
        answers = in_processes([(reference_worker, (blob[p.start * IN_SIZE:p.stop * IN_SIZE], args.model, args.v7_model))
                                for p in pieces], args.jobs)
        halves = []
        for piece, answer in zip(pieces, answers):
            if answer is not None:
                refs_v7[piece.start:piece.stop] = answer
            elif len(piece) > 1:
                middle = len(piece) // 2
                halves += [piece[:middle], piece[middle:]]
        pieces = halves
    refs = [r for r, _ in refs_v7]
    v7_status = [s for _, s in refs_v7]
    assert len(refs) == len(ours) == count, (len(refs), len(ours), count)
    return refs, v7_status, ours


# One line per fixed mismatch class: (patch, what, A32 word[, options]). Each
# word also runs as T32 unless options say "a32"; with "t32" the word is a T32
# word (first halfword high) and runs only as T32. "memory" points the base
# registers into the data window; with "x64-flags" the x64 backend, which no phone
# runs, may get the cumulative flags wrong. --states random states per ISA. Legal
# neighbours sit beside the words a fix made UNDEF, so a fix that refuses too
# much fails here as well.
REGRESS = [
    ("0003", "CRC32B r2, r0, r1", 0xFAC1F082, "t32"),
    ("0003", "CRC32W r2, r0, r1", 0xFAC1F0A2, "t32"),
    ("0003", "CRC32CH r2, r0, r1", 0xFAD1F092, "t32"),
    ("0004", "VQADD.S64 d0, d1, d2", 0xF2310012),
    ("0004", "VQSUB.U64 q0, q1, q2", 0xF3320254),
    ("0005", "VADDHN.I16 d0, q1, q2", 0xF2820404),
    ("0005", "VRSUBHN.I32 d1, q2, q3", 0xF3941606),
    ("0016", "CMP r0, r1 (T2, both low)", 0xBF004508, "t32"),
    ("0025", "SHA1C q0, q1, q2", 0xF2020C44),
    ("0025", "SHA1H q0, q1", 0xF3B902C2),
    ("0025", "SHA1SU1 q0, q1", 0xF3BA0382),
    ("0006", "MCRR p10 outside the VMOV space: UNDEF, no abort", 0xEC410A00),
    ("0006", "MRRC p11 outside the VMOV space: UNDEF, no abort", 0xEC510B00),
    ("0006", "VMOV d0, r0, r1 (legal neighbour)", 0xEC410B10),
    ("0007", "VQRSHL.S16 q2, q0, q1", 0xF2124550),
    ("0007", "VQRSHL.U8 q2, q0, q1", 0xF3024550),
    ("0007", "VQRSHL.S64 q2, q0, q1", 0xF2324550),
    ("0008", "VQDMULL.S16 q2, d0, d2", 0xF2904D02),
    ("0008", "VQDMLAL.S32 q2, d0, d2", 0xF2A04902),
    ("0008", "VQDMLSL.S16 q2, d0, d2[1] (scalar)", 0xF290474A),
    ("0009", "VMULL.P64 q2, d0, d2", 0xF2A04E02),
    ("0009", "VMULL.P8 q2, d0, d2", 0xF2804E02),
    ("0009", "VMULL.P with size 01: UNDEF", 0xF2904E02),
    ("0010", "VRECPE size 01: UNDEF, no abort", 0xF3F70523),
    ("0010", "VRSQRTE size 01: UNDEF, no abort", 0xF3B7D5A7),
    ("0010", "VRECPE.F32 q (legal neighbour)", 0xF3FB0544),
    ("0011", "VCVT.F32.S16 s8, s8, #? under FPSCR.RMode", 0xEEBA4AEC),
    ("0011", "VCVT.F64.U32 d6, d6, #? under FPSCR.RMode", 0xEEBB6BEA),
    ("0012", "VADDHN.I16 with odd Qm: UNDEF", 0xF2C6D42F),
    ("0012", "VADDHN.I16 with odd Qn: UNDEF", 0xF2810400),
    ("0012", "VSUBHN.I32 with odd Qn: UNDEF", 0xF2930604),
    ("0012", "VRADDHN.I64 with odd Qm: UNDEF", 0xF3A20405),
    ("0012", "VRSUBHN.I16 with odd Qn: UNDEF", 0xF3810602),
    ("0012", "VADDHN.I16 d0, q1, q2 (legal neighbour)", 0xF2820404),
    ("0012", "VSUBHN.I32 d1, q2, q3 (legal neighbour)", 0xF2941606),
    ("0012", "VRADDHN.I64 d3, q4, q5 (legal neighbour)", 0xF3A8340A),
    ("0012", "VRSUBHN.I16 d4, q6, q7 (legal neighbour)", 0xF38C460E),
    ("0013", "VRECPS.F32 q2, q0, q1 (rounded twice, not fused)", 0xF2004F52, "x64-flags"),
    ("0013", "VRSQRTS.F32 q2, q0, q1 (rounded twice, not fused)", 0xF2204F52, "x64-flags"),
    ("0014", "VRECPE.F32 d2, d4 (no DZC from unused lanes)", 0xF3BB2504),
    ("0014", "VRSQRTE.F32 d2, d4 (no DZC from unused lanes)", 0xF3BB2584, "x64-flags"),
    ("0015", "CDP p3 (no coprocessor 3): UNDEF, no abort", 0xEE123304),
    ("0015", "MCR p7 (no coprocessor 7): UNDEF, no abort", 0xEE010772),
    ("0015", "MRC p0 (no coprocessor 0): UNDEF, no abort", 0xEE321093),
    ("0015", "LDC p12 (no coprocessor 12): UNDEF, no abort", 0xED901C01),
    ("0015", "STC p13 (no coprocessor 13): UNDEF, no abort", 0xED212D02),
    ("0015", "MCRR p9 (no coprocessor 9): UNDEF, no abort", 0xEC410923),
    ("0015", "MRRC p14 (no coprocessor 14): UNDEF, no abort", 0xEC532E59),
    ("0015", "VMOV s0, r0 (cp10, legal neighbour)", 0xEE000A10),
    ("0017", "LDRT r3, [r2], #4", 0xE4B23004, "a32 memory"),
    ("0017", "LDRBT lr, [r2], #2", 0xE4F2E002, "a32 memory"),
    ("0017", "LDRHT r1, [r2], #2", 0xE0F210B2, "a32 memory"),
    ("0017", "LDRHT r1, [r2], r3", 0xE0B210B3, "a32 memory"),
    ("0017", "LDRSBT r1, [r2], #2", 0xE0F210D2, "a32 memory"),
    ("0017", "LDRSHT r1, [r2], #2", 0xE0F210F2, "a32 memory"),
    ("0017", "LDRT r4, [r2], r12, lsl #2", 0xE6B2410C, "a32 memory"),
    ("0017", "STRT r3, [r2], #4", 0xE4A23004, "a32 memory"),
    ("0017", "STRBT lr, [r2], #-12", 0xE462E00C, "a32 memory"),
    ("0017", "STRHT r1, [r2], #2", 0xE0E210B2, "a32 memory"),
    ("0017", "LDR r3, [r2], #4 (legal neighbour)", 0xE4923004, "a32 memory"),
    ("0018", "STMIA r0, {r1}^ (user registers): trap, no abort", 0xE8C00002, "a32 memory"),
    ("0018", "LDMIA r0, {r1}^ (user registers): trap, no abort", 0xE8D00002, "a32 memory"),
    ("0018", "LDMIA r0, {r1, pc}^ (exception return): trap, no abort", 0xE8D08002, "a32 memory"),
    ("0018", "CPS #0x13: no effect in User mode, no abort", 0xF1020013, "a32"),
    ("hint", "CSDB: a hint this CPU does not know is a NOP", 0xF3AF8014, "t32"),
    ("hint", "DBG #3: a NOP", 0xF3AF80F3, "t32"),
    ("hint", "CPSID.W i: no effect in User mode", 0xF3AF8640, "t32"),
    ("hint", "CSDB (A32)", 0xE320F014, "a32"),
    ("0018", "RFEIA r0: trap, no abort", 0xF8900A00, "a32 memory"),
    ("0018", "SRSDB sp!, #0x13: trap, no abort", 0xF96D0513, "a32"),
    ("0018", "LDMIA r0, {r1} (legal neighbour)", 0xE8900002, "a32 memory"),
    ("0019", "UQADD8 r0, r1, r2: FPSCR.QC untouched", 0xE6610F92, "a32"),
    ("0019", "UQSUB16 r0, r1, r2: FPSCR.QC untouched", 0xE6610F72, "a32"),
    ("0019", "QADD8 r0, r1, r2: FPSCR.QC untouched", 0xE6210F92, "a32"),
    ("0019", "UQADD8 r0, r1, r2: FPSCR.QC untouched", 0xFA81F052, "t32"),
    ("0019", "UQSUB16 r0, r1, r2: FPSCR.QC untouched", 0xFAD1F052, "t32"),
    ("0019", "VQADD.U8 d0, d1, d2 (still sets QC, neighbour)", 0xF3010012),
    ("0020", "MRS r6, APSR: execution state bits read as zero", 0xE10F6000, "a32"),
    ("0020", "MRS r6, APSR: T bit reads as zero", 0xF3EF8600, "t32"),
    ("0021", "VCVT.S16.F32 s14, s14, #0 (no IXC beside IOC)", 0xEEBE7A48, "x64-flags"),
    ("0021", "VCVT.U16.F32 s11, s11, #1 (no IOC for (-1, 0))", 0xEEFF5A67, "x64-flags"),
    ("0021", "VCVT.S16.F64 d28, d28, #15 (no IXC beside IOC)", 0xEEFECB60, "x64-flags"),
]
X64_FLAGS = {what for _, what, _, *options in REGRESS if options and "x64-flags" in options[0].split()}

FAULT_CATEGORIES = ("abort", "value", "status", "flags")


def fault_categories(args):
    """The x64 backend, which no phone runs, is not exact in the cumulative flags."""
    arm = args.qemu or platform.machine() == "aarch64"
    return FAULT_CATEGORIES if arm else tuple(c for c in FAULT_CATEGORIES if c != "flags")


def cmd_regress(args):
    rng = random.Random(args.seed)
    cases, rows = [], []
    for patch, what, word, *options in REGRESS:
        options = options[0].split() if options else []
        for thumb in (False,) if "a32" in options else (True,) if "t32" in options else (False, True):
            w = word if "t32" in options else to_thumb(word) if thumb else word
            for _ in range(args.states):
                cases.append(rand_case(rng, w, thumb, "memory" in options, args.config == "ship"))
                rows.append((patch, what, word, thumb))
    blob = b"".join(pack_case(c) for c in cases)
    flags = (["--ship"] if args.config == "ship" else []) + (["--no-fastmem"] if args.no_fastmem else [])
    refs, _, ours = execute(blob, len(cases), args, flags)
    result = collections.OrderedDict()
    for case, row, ref, our in zip(cases, rows, refs, ours):
        diffs = compare(case, ref, our)
        # No excuse for a row the reference runs and ours does not: each one is an
        # instruction that guests use.
        cat = category(case, ref, our, diffs, False) if diffs else ""
        if ref["status"] == ST_END and our["status"] in SIGILL_STATUSES:
            cat = "status"
        r = result.setdefault(row, {"ref": collections.Counter(), "bad": collections.Counter()})
        r["ref"][STATUS_NAMES[ref["status"]]] += 1
        if cat in (fault_categories(args) if row[1] in X64_FLAGS else FAULT_CATEGORIES):
            r["bad"][cat + ":" + " ".join(diffs)] += 1
    failed = 0
    for (patch, what, word, thumb), r in result.items():
        failed += bool(r["bad"])
        print("%s %s %s %08x  %-50s ref %-12s %s" % (
            "FAIL" if r["bad"] else "ok  ", patch, "T32" if thumb else "A32", word, what,
            ",".join(sorted(r["ref"])), " ".join("%s x%d" % kv for kv in r["bad"].items())))
    print("%d of %d rows failed" % (failed, len(result)))
    sys.exit(1 if failed else 0)


def cmd_run(args):
    if args.set in ("core", "corpus", "it", "excl", "wide"):
        if not args.hist and args.set != "core":
            sys.exit("--set %s needs --hist (from the hist command)" % args.set)
        cases, sources = make_wide_cases(args)
    else:
        cases, sources = make_cases(args, load_patterns())
    os.makedirs(args.out, exist_ok=True)
    blob = b"".join(pack_case(c) for c in cases)
    with open(os.path.join(args.out, "cases.bin"), "wb") as f:
        f.write(blob)
    with open(os.path.join(args.out, "sources.json"), "w") as f:
        json.dump({"sources": sources, "args": vars(args)}, f)

    flags = (["--ship"] if args.config == "ship" else []) + (["--no-fastmem"] if args.no_fastmem else [])
    refs, v7_status, ours = execute(blob, len(cases), args, flags)

    per_source = collections.Counter(sources)
    classes = collections.OrderedDict()
    bad_sources = collections.Counter()
    executed = collections.Counter()  # both CPUs ran it to the end: values were compared
    for i, (case, ref, our) in enumerate(zip(cases, refs, ours)):
        diffs = compare(case, ref, our)
        if ref["status"] == ST_END and our["status"] == ST_END:
            executed[sources[i]] += 1
        if not diffs:
            continue
        source = sources[i]
        v8 = (v7_status[i] == ST_UNDEF and refs[i]["status"] != ST_UNDEF
              and not ADVERTISED_V8_RE.search(sources[i]))
        if v8:
            source = "v8:" + source  # a v7 core would refuse it: not an armeabi-v7a instruction
        cat = category(case, ref, our, diffs, v8)
        key = (cat, source, "T32" if case["thumb"] else "A32", " ".join(diffs))
        entry = classes.setdefault(key, {"count": 0, "examples": []})
        entry["count"] += 1
        if len(entry["examples"]) < 4:
            entry["examples"].append(i)
        bad_sources[sources[i]] += 1

    summary = {
        "cases": len(cases),
        "mismatching_cases": sum(e["count"] for e in classes.values()),
        "classes": [
            {"category": k[0], "source": k[1], "isa": k[2], "diff": k[3], "count": v["count"],
             "examples": v["examples"],
             "words": [cases[j]["code"].hex() if "code" in cases[j] else
                       "%08x" % (cases[j]["words"][0] if "words" in cases[j] else cases[j]["word"])
                       for j in v["examples"]]}
            for k, v in sorted(classes.items(), key=lambda kv: (list(CATEGORY_NOTES).index(kv[0][0]),
                                                                  -kv[1]["count"]))
        ],
        # instruction: [cases, cases that differ, cases both CPUs executed]
        "per_source": {s: [per_source[s], bad_sources[s], executed[s]] for s in sorted(per_source)},
    }
    with open(os.path.join(args.out, "summary.json"), "w") as f:
        json.dump(summary, f, indent=1)
    print("cases %d, mismatching %d, classes %d" % (summary["cases"], summary["mismatching_cases"],
                                                   len(summary["classes"])))
    dead = collections.Counter(sources[i] for i, ref in enumerate(refs) if ref["status"] == ST_CRASH)
    if dead:
        print("no reference for %d cases, Unicorn died on them: %s" % (
            sum(dead.values()), ", ".join("%s %d" % d for d in dead.most_common(20))))
    totals = collections.Counter()
    for c in summary["classes"]:
        totals[c["category"]] += c["count"]
    for cat, note in CATEGORY_NOTES.items():
        if totals[cat]:
            print("%6d  %-18s %s" % (totals[cat], cat, note))
    shown = 0
    for c in summary["classes"]:
        if c["category"] in ("same-sigill", "cond-fail-undef", "v8-only") or shown >= args.top:
            continue
        shown += 1
        print("%6d  %-18s %-30s %s  %-30s e.g. #%d %s" % (c["count"], c["category"], c["source"], c["isa"],
                                                       c["diff"], c["examples"][0], c["words"][0]))
    if args.set == "core":
        sys.exit(1 if any(totals[c] for c in fault_categories(args)) else 0)


def fmt_ext_diff(ref, ours):
    lines = []
    for d in range(32):
        a = ref["ext"][2 * d] | (ref["ext"][2 * d + 1] << 32)
        b = ours["ext"][2 * d] | (ours["ext"][2 * d + 1] << 32)
        if a != b:
            lines.append("  D%-2d ref %016x ours %016x" % (d, a, b))
    return lines


def cmd_show(args):
    with open(os.path.join(args.dir, "cases.bin"), "rb") as f:
        blob = f.read()
    with open(os.path.join(args.dir, "sources.json")) as f:
        meta = json.load(f)
    run_args = meta["args"]
    raw = blob[args.index * IN_SIZE:(args.index + 1) * IN_SIZE]
    case = unpack_in(raw)
    flags = (["--ship"] if run_args["config"] == "ship" else []) + \
            (["--no-fastmem"] if run_args["no_fastmem"] else [])
    ours = run_ours(raw, args.harness, args.qemu, flags, dump=True)[0]
    ref = run_reference(reference_cpu(run_args["model"]), case, want_memory=True)
    print("case #%d  %s  %s  words %s" % (args.index, meta["sources"][args.index],
                                          "T32" if case["thumb"] else "A32",
                                          case["code"].hex()))
    print("in : fpscr %08x cpsr %08x" % (case["fpscr"], case["cpsr"]))
    print("     r: " + " ".join("%08x" % r for r in case["regs"][:15]))
    print("status ref %s ours %s (fault %s / %s exc %d)" % (
        STATUS_NAMES[ref["status"]], STATUS_NAMES[ours["status"]], ref["fault"],
        hex(ours["fault"]), ours["exception"]))
    if "crash" in ours:
        print("harness abort: " + ours["crash"])
        return
    print("fpscr ref %08x ours %08x" % (ref["fpscr"], ours["fpscr"]))
    print("cpsr  ref %08x ours %08x" % (ref["cpsr"], ours["cpsr"]))
    for i in range(15):
        if ref["regs"][i] != ours["regs"][i]:
            print("  r%-2d ref %08x ours %08x" % (i, ref["regs"][i], ours["regs"][i]))
    for line in fmt_ext_diff(ref, ours):
        print(line)
    ins = {d: case["ext"][2 * d] | (case["ext"][2 * d + 1] << 32) for d in range(32)}
    if args.inputs:
        for d in range(32):
            print("  in D%-2d %016x" % (d, ins[d]))
    if ref["memory"] != ours["memory"]:
        for off in range(0, DATA_SIZE, 16):
            a, b = ref["memory"][off:off + 16], ours["memory"][off:off + 16]
            if a != b:
                print("  mem %05x ref %s ours %s" % (DATA_ADDR + off, a.hex(), b.hex()))


# ---- unpred: what real compilers emit that ours refuses ------------------------
#
# Dynarmic stops on encodings the ARM ARM calls UNPREDICTABLE, but a core runs
# most of them one sensible way, and compilers emit some (clang -O0 writes the
# Thumb16 CMP Rn, Rm form with two low registers). This sweep feeds ours words
# from three sources and lists those ours refuses (SIGILL) while the reference
# runs them:
#   thumb16: every 16-bit Thumb halfword (NOP after it);
#   regs:    data processing with SP and PC in each register field (A32, T32);
#   corpus:  every distinct instruction word in the 32-bit ARM libraries of the
#            given APKs or ELF files, in function ranges (mapping symbols when
#            the library keeps .symtab, else FUNC symbols; bit 0 is Thumb).
# QEMU is not a real core: a "ref runs it" row is evidence, and a word seen in
# shipped libraries is the stronger half of it.

def elf_code_words(data, count=False, whole=False):
    """(thumb, word, address) for each instruction in function ranges of a
    32-bit ARM ELF, plus the number of ranges and how they were found. With
    count: a Counter of ("A32" | "T16" | "T32", word) instead of the list."""
    if data[:4] != b"\x7fELF" or data[4] != 1 or struct.unpack_from("<H", data, 18)[0] != 40:
        return (collections.Counter() if count else []), 0, "not arm32"
    shoff, = struct.unpack_from("<I", data, 0x20)
    shentsize, shnum, shstrndx = struct.unpack_from("<HHH", data, 0x2E)
    sections = []
    for i in range(shnum):
        name, typ, flags, addr, off, size, link, _, _, entsize = struct.unpack_from(
            "<10I", data, shoff + i * shentsize)
        sections.append({"name": name, "type": typ, "flags": flags, "addr": addr, "off": off,
                         "size": size, "link": link, "entsize": entsize})

    def strtab(index, at):
        s = sections[index]
        end = data.index(b"\0", s["off"] + at)
        return data[s["off"] + at:end].decode(errors="replace")

    def symbols(typ):
        out = []
        for s in sections:
            if s["type"] != typ or not s["entsize"]:
                continue
            for j in range(s["size"] // s["entsize"]):
                n, value, size, info, _, shndx = struct.unpack_from("<IIIBBH", data, s["off"] + j * s["entsize"])
                out.append((strtab(s["link"], n), value, size, info & 0xF, shndx))
        return out

    code = [s for s in sections if s["type"] == 1 and s["flags"] & 4]

    def read(addr, size):
        for s in code:
            if s["addr"] <= addr and addr + size <= s["addr"] + s["size"]:
                return data[s["off"] + addr - s["addr"]:s["off"] + addr - s["addr"] + size]
        return b""

    ranges = []
    symtab = symbols(2)
    marks = sorted((v, n[1]) for n, v, _, _, shndx in symtab
                   if n[:2] in ("$a", "$t", "$d") and (len(n) == 2 or n[2] == ".") and shndx)
    how = "mapping symbols"
    if marks:
        for s in code:
            inside = [(v, k) for v, k in marks if s["addr"] <= v < s["addr"] + s["size"]]
            for j, (v, k) in enumerate(inside):
                end = inside[j + 1][0] if j + 1 < len(inside) else s["addr"] + s["size"]
                if k in "at":
                    ranges.append((v, end, k == "t"))
    else:
        how = "FUNC symbols"
        seen = set()
        for _, value, size, typ, shndx in symtab + symbols(11):
            if typ == 2 and size and shndx and value not in seen:
                seen.add(value)
                ranges.append((value & ~1, (value & ~1) + size, bool(value & 1)))
    if whole and how == "FUNC symbols":
        # A stripped library names a few exported functions only. Take every
        # code section but the PLT whole, in the mode most of its functions
        # use (literal pools come along as noise).
        how = "whole sections"
        sized = []
        for s in code:
            if strtab(shstrndx, s["name"]) == ".plt":
                continue
            modes = [t for v, e, t in ranges if s["addr"] <= v < s["addr"] + s["size"]]
            if modes:
                thumb = 2 * sum(modes) >= len(modes)
            else:
                body = data[s["off"]:s["off"] + s["size"]]
                thumb = body.count(b"\x70\x47") > 4 * body.count(b"\x1e\xff\x2f\xe1")
            sized.append((s["addr"], s["addr"] + s["size"], thumb))
        ranges = sized
    if count:
        return count_code(ranges, read), len(ranges), how
    out = []
    for start, end, thumb in ranges:
        body = read(start, end - start)
        i = 0
        while i + 2 <= len(body):
            if thumb:
                hw, = struct.unpack_from("<H", body, i)
                if hw >> 11 in (0x1D, 0x1E, 0x1F):
                    if i + 4 > len(body):
                        break
                    out.append((True, (hw << 16) | struct.unpack_from("<H", body, i + 2)[0], start + i))
                    i += 4
                else:
                    out.append((True, (hw << 16) | 0xBF00, start + i))
                    i += 2
            else:
                if i + 4 > len(body):
                    break
                out.append((False, struct.unpack_from("<I", body, i)[0], start + i))
                i += 4
    return out, len(ranges), how


def count_code(ranges, read):
    """Counter of (isa, word) over code ranges; a T16 word is its halfword."""
    import array
    counts = collections.Counter()
    for start, end, thumb in ranges:
        body = read(start, end - start)
        if not thumb:
            a = array.array("I")
            a.frombytes(body[:len(body) // 4 * 4])
            counts.update(("A32", w) for w in a)
            continue
        h = array.array("H")
        h.frombytes(body[:len(body) // 2 * 2])
        i, n = 0, len(h)
        while i < n:
            hw = h[i]
            if hw >> 11 in (0x1D, 0x1E, 0x1F):
                if i + 1 >= n:
                    break
                counts[("T32", hw << 16 | h[i + 1])] += 1
                i += 2
            else:
                counts[("T16", hw)] += 1
                i += 1
    return counts


def corpus_libraries(paths):
    """(label, library name, bytes) for each 32-bit ARM library in the given
    APKs (lib/armeabi*/), split-APK directories or ELF files."""
    import zipfile
    for path in paths:
        label = os.path.basename(os.path.normpath(path))
        files = sorted(os.path.join(path, n) for n in os.listdir(path)) if os.path.isdir(path) else [path]
        for file in files:
            if zipfile.is_zipfile(file):
                with zipfile.ZipFile(file) as z:
                    for name in z.namelist():
                        if re.match(r"lib/armeabi[^/]*/[^/]+\.so$", name):
                            yield label, name, z.read(name)
            elif os.path.isfile(file):
                with open(file, "rb") as f:
                    yield label, os.path.basename(file), f.read()


def unpred_thumb16():
    """Every 16-bit Thumb halfword, minus the 32-bit prefixes and IT (whose
    block would swallow the NOP and the terminating SVC)."""
    return [(True, (h << 16) | 0xBF00) for h in range(0xE800)
            if not (h >> 8 == 0xBF and h & 0xF)]


def unpred_regs():
    """Data processing with r0, r1, SP and PC in every register field."""
    regs = (0, 1, 13, 15)
    words = []
    for op in range(16):
        for s in (0, 1):
            for rn in regs:
                for rd in regs:
                    for rm in regs:
                        # T32 shifted register (shift 0) and modified immediate (#1)
                        words.append((True, 0xEA000000 | op << 21 | s << 20 | rn << 16 | rd << 8 | rm))
                        if rm == 0:
                            words.append((True, 0xF0000000 | op << 21 | s << 20 | rn << 16 | rd << 8 | 1))
                        # A32 register (LSL #0), register-shifted register (LSL r1) and immediate
                        words.append((False, 0xE0000000 | op << 21 | s << 20 | rn << 16 | rd << 12 | rm))
                        words.append((False, 0xE0000110 | op << 21 | s << 20 | rn << 16 | rd << 12 | rm))
                        if rm == 0:
                            words.append((False, 0xE2000001 | op << 21 | s << 20 | rn << 16 | rd << 12))
    for rn in regs:
        for rd in regs:
            # T32 ADDW/SUBW/MOVW/MOVT, plain binary immediate
            for op in (0xF2000000, 0xF2A00000, 0xF2400000, 0xF2C00000):
                words.append((True, op | rn << 16 | rd << 8 | 1))
    return sorted(set(words))


def cmd_unpred(args):
    rng = random.Random(args.seed)
    seen = collections.OrderedDict()  # (thumb, word) -> {"count", "libs", "where"}

    def add(thumb, word, lib=None, where=None):
        e = seen.setdefault((thumb, word), {"count": 0, "libs": set(), "where": None})
        if lib:
            e["count"] += 1  # occurrences in shipped code
            e["libs"].add(lib)
            e["where"] = e["where"] or where

    if args.thumb16:
        for thumb, word in unpred_thumb16():
            add(thumb, word)
    if args.regs:
        for thumb, word in unpred_regs():
            add(thumb, word)
    coverage = []
    for label, name, data in corpus_libraries(args.corpus or []):
        words, ranges, how = elf_code_words(data)
        coverage.append("%s %s: %d ranges by %s, %d instructions" % (label, name, ranges, how, len(words)))
        for thumb, word, addr in words:
            if thumb and word >> 24 == 0xBF and (word >> 16) & 0xF:
                continue  # IT: see unpred_thumb16
            # Immediate branches are always defined, and each target is its own word.
            if not thumb and (word >> 25) & 7 == 5:
                continue
            if thumb and word >> 27 == 0x1E and word & 0x8000 and word & 0x5000:
                continue
            add(thumb, word, label, (label, name, addr))
    keys = list(seen)
    print("%d distinct words" % len(keys))
    flags = (["--ship"] if args.config == "ship" else []) + (["--no-fastmem"] if args.no_fastmem else [])

    # Pass 1: ours alone, one state per word, in batches; only refusals go on.
    refused = []
    with multiprocessing.Pool(args.jobs) as pool:
        for first in range(0, len(keys), 100000):
            batch = keys[first:first + 100000]
            blob = b"".join(pack_case(rand_case(rng, w, t, False, args.config == "ship")) for t, w in batch)
            shards = max(1, min(args.jobs * 4, len(batch) // 500 or 1))
            per = (len(batch) + shards - 1) // shards
            chunks = [blob[i * per * IN_SIZE:(i + 1) * per * IN_SIZE] for i in range(shards)]
            ours = sum(pool.map(ours_worker, [(c, args.harness, args.qemu, flags) for c in chunks]), [])
            refused += [k for k, o in zip(batch, ours) if o["status"] in SIGILL_STATUSES + (ST_CRASH,)]
            print("pass 1: %d of %d words, ours refuses %d" % (first + len(batch), len(keys), len(refused)),
                  flush=True)

    # Pass 2: refusals on both CPUs, --states states each.
    cases, owners = [], []
    for k in refused:
        for _ in range(args.states):
            cases.append(rand_case(rng, k[1], k[0], False, args.config == "ship"))
            owners.append(k)
    rows = collections.OrderedDict()
    if cases:
        blob = b"".join(pack_case(c) for c in cases)
        refs, v7_status, ours = execute(blob, len(cases), args, flags)
        for k, ref, our, v7 in zip(owners, refs, ours, v7_status):
            r = rows.setdefault(k, {"ref": collections.Counter(), "ours": collections.Counter(), "v7": collections.Counter()})
            r["ref"][STATUS_NAMES[ref["status"]]] += 1
            r["ours"][STATUS_NAMES[our["status"]]] += 1
            r["v7"][STATUS_NAMES[v7]] += 1
    runs = [(k, r) for k, r in rows.items()
            if any(s not in ("undefined", "unpredictable", "decode-error") for s in r["ref"])]
    out = {"coverage": coverage, "distinct": len(keys), "refused": len(refused), "rows": [
        {"isa": "T32" if k[0] else "A32", "word": "%08x" % k[1], "ref": dict(r["ref"]),
         "v7": dict(r["v7"]), "ours": dict(r["ours"]), "count": seen[k]["count"],
         "libs": sorted(seen[k]["libs"]), "where": seen[k]["where"]} for k, r in runs]}
    with open(args.out, "w") as f:
        json.dump(out, f, indent=1)
    print("ours refuses, the reference runs: %d words (%s)" % (len(runs), args.out))
    for row in out["rows"][:args.top]:
        print("%s %s ref %-30s ours %-24s seen %d in %d libs" % (
            row["isa"], row["word"], ",".join(sorted(row["ref"])), ",".join(sorted(row["ours"])),
            row["count"], len(row["libs"])))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--harness", default=DEFAULT_HARNESS)
    ap.add_argument("--qemu", default=os.environ.get(
                        "TB32_QEMU_AARCH64", "" if platform.machine() in ("aarch64", "arm64") else "qemu-aarch64"),
                    help="runs the harness; empty: the harness is a program of this machine (the default on aarch64)")
    sub = ap.add_subparsers(dest="cmd", required=True)
    run = sub.add_parser("run")
    run.add_argument("--count", type=int, default=20000)
    run.add_argument("--seed", type=int, default=1)
    run.add_argument("--set", choices=["patterns", "space", "both", "coproc", "core", "corpus", "it", "excl", "wide"],
                     default="both", help="corpus/it/excl/wide draw from --hist: real instructions, IT blocks, "
                                          "exclusive-monitor sequences, or all three (75/15/10)")
    run.add_argument("--hist", help="class counts from the hist command")
    run.add_argument("--weight-power", type=float, default=0.5,
                     help="a class is drawn with weight count**power (1: as often as in the libraries)")
    run.add_argument("--isa", choices=["a32", "t32", "both"], default="both")
    run.add_argument("--config", choices=["strict", "ship"], default="strict")
    run.add_argument("--no-fastmem", action="store_true")
    run.add_argument("--model", default="UC_CPU_ARM_MAX", help="reference CPU")
    run.add_argument("--v7-model", default="UC_CPU_ARM_CORTEX_A15",
                     help="v7 CPU that marks ARMv8-only encodings")
    run.add_argument("--only", help="regex on the pattern id")
    run.add_argument("--chain", type=int, default=1, help="instructions per block (data processing)")
    run.add_argument("--jobs", type=int, default=max(1, (os.cpu_count() or 2) - 2))
    run.add_argument("--top", type=int, default=60)
    run.add_argument("--out", required=True)
    show = sub.add_parser("show")
    show.add_argument("dir")
    show.add_argument("index", type=int)
    show.add_argument("--inputs", action="store_true")
    regress = sub.add_parser("regress", help="re-check every fixed mismatch class against the reference")
    regress.add_argument("--states", type=int, default=12, help="random states per word and ISA")
    regress.add_argument("--seed", type=int, default=1)
    regress.add_argument("--config", choices=["strict", "ship"], default="strict")
    regress.add_argument("--no-fastmem", action="store_true")
    regress.add_argument("--model", default="UC_CPU_ARM_MAX")
    regress.add_argument("--v7-model", default="UC_CPU_ARM_CORTEX_A15")
    regress.add_argument("--jobs", type=int, default=max(1, (os.cpu_count() or 2) - 2))
    hist = sub.add_parser("hist", help="count the instruction classes of the 32-bit libraries in APKs")
    hist.add_argument("corpus", nargs="+", help="APKs, split-APK folders, ELF files, or folders of them (--each)")
    hist.add_argument("--each", action="store_true", help="each argument is a folder of APK folders")
    hist.add_argument("--seed", type=int, default=1)
    hist.add_argument("--jobs", type=int, default=max(1, (os.cpu_count() or 2) - 2))
    hist.add_argument("--top", type=int, default=40)
    hist.add_argument("--out", required=True, help="JSON: counts and sample words per class")
    unpred = sub.add_parser("unpred", help="encodings ours refuses that the reference runs (thumb16, regs, APK corpus)")
    unpred.add_argument("--thumb16", action="store_true", help="every 16-bit Thumb halfword")
    unpred.add_argument("--regs", action="store_true", help="data processing with SP/PC in each register field")
    unpred.add_argument("--corpus", nargs="*", help="APKs or ELF files: every distinct word in their 32-bit libraries")
    unpred.add_argument("--states", type=int, default=4, help="random states per refused word")
    unpred.add_argument("--seed", type=int, default=1)
    unpred.add_argument("--config", choices=["strict", "ship"], default="ship")
    unpred.add_argument("--no-fastmem", action="store_true")
    unpred.add_argument("--model", default="UC_CPU_ARM_MAX")
    unpred.add_argument("--v7-model", default="UC_CPU_ARM_CORTEX_A15")
    unpred.add_argument("--jobs", type=int, default=max(1, (os.cpu_count() or 2) - 2))
    unpred.add_argument("--top", type=int, default=80)
    unpred.add_argument("--out", required=True, help="JSON report")
    args = ap.parse_args()
    {"run": cmd_run, "show": cmd_show, "regress": cmd_regress, "unpred": cmd_unpred,
     "hist": cmd_hist}[args.cmd](args)


if __name__ == "__main__":
    main()
