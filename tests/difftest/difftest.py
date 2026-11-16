# Throwback32 file, GPL-3; see COPYING.
"""Differential tester for the A32/T32 Advanced SIMD and VFP instructions.

Each case is a short instruction sequence plus a random CPU state. It runs on
two CPUs:
  - the reference: Unicorn (QEMU's ARM model; `pip install unicorn`), and
  - ours: Dynarmic's arm64 backend, configured like A32Machine, inside the
    static tb32-a32-difftest harness under qemu-aarch64.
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
import json
import multiprocessing
import os
import random
import re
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


def reference_cpu(model):
    import unicorn
    from unicorn import arm_const as A
    uc = unicorn.Uc(unicorn.UC_ARCH_ARM, unicorn.UC_MODE_ARM)
    uc.ctl_set_cpu_model(getattr(A, model))
    uc.mem_map(CODE_ADDR, CODE_SIZE, unicorn.UC_PROT_ALL)
    uc.mem_map(DATA_ADDR, DATA_SIZE, unicorn.UC_PROT_READ | unicorn.UC_PROT_WRITE)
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


def reference_worker(args):
    """End states on the reference CPU, each with the status a v7 core
    (Cortex-A15) gives, which marks the ARMv8-only encodings."""
    blob, model, v7_model = args
    uc = reference_cpu(model)
    v7 = reference_cpu(v7_model)
    cases = [unpack_in(blob[i:i + IN_SIZE]) for i in range(0, len(blob), IN_SIZE)]
    return [(run_reference(uc, c), run_reference(v7, c)["status"]) for c in cases]


def unpack_in(raw):
    v = struct.unpack(IN_FMT, raw)
    flags, code_len = v[1], v[2]
    code = struct.pack("<16I", *v[3:19])[:code_len]
    thumb = bool(flags & 1)
    term = 2 if thumb else 4
    body = code[:-term]
    if thumb:
        words = [(struct.unpack_from("<H", body, i)[0] << 16) | struct.unpack_from("<H", body, i + 2)[0]
                 for i in range(0, len(body), 4)]
    else:
        words = list(struct.unpack("<%dI" % (len(body) // 4), body))
    return {"words": words, "thumb": thumb, "regs": list(v[19:35]), "cpsr": v[35],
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
    cmd = [qemu, harness, "--trace"] + flags + (["--dump"] if dump else [])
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
    return run_ours(blob, harness, qemu, flags)


# ---- comparison --------------------------------------------------------------

def compare(case, ref, ours):
    """The fields that differ, as category names."""
    diffs = []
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


# What a mismatch means for a guest, most serious first. Only "abort", "value",
# "status" and "flags" are faults of ours; the rest are allowed differences.
CATEGORY_NOTES = {
    "abort": "the harness process died (a Dynarmic assert): the guest process would too",
    "value": "both ran it; registers, memory, NZCV or QC differ",
    "status": "one CPU ran it and the other refused or faulted",
    "flags": "only FPSCR cumulative exception flags (IOC..IDC) differ",
    "unpredictable": "ours stops on an UNPREDICTABLE encoding; a CPU runs it or faults its own way",
    "cond-fail-undef": "an undefined encoding whose condition fails: trap or NOP is IMPLEMENTATION DEFINED",
    "same-sigill": "undefined vs unpredictable vs decode error: the guest gets SIGILL either way",
    "v8-only": "a v7 core refuses it: not part of armeabi-v7a",
}


def category(case, ref, ours, diffs, v8):
    if ours["status"] == ST_CRASH:
        return "abort"
    if v8:
        return "v8-only"
    if ref["status"] != ours["status"]:
        if ref["status"] in SIGILL_STATUSES and ours["status"] in SIGILL_STATUSES:
            return "same-sigill"
        word = case["words"][0] if "words" in case else case["word"]
        cond = word >> 28
        if (not case["thumb"] and ref["status"] == ST_END and ours["status"] in SIGILL_STATUSES
                and cond < 0xE and not condition_passed(cond, case["cpsr"])):
            return "cond-fail-undef"
        if ours["status"] == ST_UNPRED:
            return "unpredictable"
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
    with multiprocessing.Pool(args.jobs) as pool:
        ours_async = pool.map_async(ours_worker, [(c, args.harness, args.qemu, flags) for c in chunks])
        refs_v7 = sum(pool.map(reference_worker, [(c, args.model, args.v7_model) for c in chunks]), [])
        ours = sum(ours_async.get(), [])
    refs = [r for r, _ in refs_v7]
    v7_status = [s for _, s in refs_v7]
    assert len(refs) == len(ours) == count, (len(refs), len(ours), count)
    return refs, v7_status, ours


# One line per fixed mismatch class: (patch, what, A32 word). Each word also runs
# as T32, on --states random states per ISA. Legal neighbours sit beside the
# words a fix made UNDEF, so a fix that refuses too much fails here as well.
REGRESS = [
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
    ("0013", "VRECPS.F32 q2, q0, q1 (rounded twice, not fused)", 0xF2004F52),
    ("0013", "VRSQRTS.F32 q2, q0, q1 (rounded twice, not fused)", 0xF2204F52),
    ("0014", "VRECPE.F32 d2, d4 (no DZC from unused lanes)", 0xF3BB2504),
    ("0014", "VRSQRTE.F32 d2, d4 (no DZC from unused lanes)", 0xF3BB2584),
    ("0015", "CDP p3 (no coprocessor 3): UNDEF, no abort", 0xEE123304),
    ("0015", "MCR p7 (no coprocessor 7): UNDEF, no abort", 0xEE010772),
    ("0015", "MRC p0 (no coprocessor 0): UNDEF, no abort", 0xEE321093),
    ("0015", "LDC p12 (no coprocessor 12): UNDEF, no abort", 0xED901C01),
    ("0015", "STC p13 (no coprocessor 13): UNDEF, no abort", 0xED212D02),
    ("0015", "MCRR p9 (no coprocessor 9): UNDEF, no abort", 0xEC410923),
    ("0015", "MRRC p14 (no coprocessor 14): UNDEF, no abort", 0xEC532E59),
    ("0015", "VMOV s0, r0 (cp10, legal neighbour)", 0xEE000A10),
]
FAULT_CATEGORIES = ("abort", "value", "status", "flags")


def cmd_regress(args):
    rng = random.Random(args.seed)
    cases, rows = [], []
    for patch, what, word in REGRESS:
        for thumb in (False, True):
            w = to_thumb(word) if thumb else word
            for _ in range(args.states):
                cases.append(rand_case(rng, w, thumb, False, args.config == "ship"))
                rows.append((patch, what, word, thumb))
    blob = b"".join(pack_case(c) for c in cases)
    flags = (["--ship"] if args.config == "ship" else []) + (["--no-fastmem"] if args.no_fastmem else [])
    refs, v7_status, ours = execute(blob, len(cases), args, flags)
    result = collections.OrderedDict()
    for case, row, ref, our, v7 in zip(cases, rows, refs, ours, v7_status):
        diffs = compare(case, ref, our)
        cat = category(case, ref, our, diffs, v7 == ST_UNDEF and ref["status"] != ST_UNDEF) if diffs else ""
        r = result.setdefault(row, {"ref": collections.Counter(), "bad": collections.Counter()})
        r["ref"][STATUS_NAMES[ref["status"]]] += 1
        if cat in FAULT_CATEGORIES:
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
    patterns = load_patterns()
    cases, sources = make_cases(args, patterns)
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
        v8 = v7_status[i] == ST_UNDEF and refs[i]["status"] != ST_UNDEF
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
             "words": ["%08x" % (cases[j]["words"][0] if "words" in cases[j] else cases[j]["word"])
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
                                          " ".join("%08x" % w for w in case["words"])))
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

def elf_code_words(data):
    """(thumb, word, address) for each instruction in function ranges of a
    32-bit ARM ELF, plus the number of ranges and how they were found."""
    if data[:4] != b"\x7fELF" or data[4] != 1 or struct.unpack_from("<H", data, 18)[0] != 40:
        return [], 0, "not arm32"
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
    ap.add_argument("--qemu", default=os.environ.get("TB32_QEMU_AARCH64", "qemu-aarch64"))
    sub = ap.add_subparsers(dest="cmd", required=True)
    run = sub.add_parser("run")
    run.add_argument("--count", type=int, default=20000)
    run.add_argument("--seed", type=int, default=1)
    run.add_argument("--set", choices=["patterns", "space", "both", "coproc"], default="both")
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
    {"run": cmd_run, "show": cmd_show, "regress": cmd_regress, "unpred": cmd_unpred}[args.cmd](args)


if __name__ == "__main__":
    main()
