#!/usr/bin/env python3
# Throwback32 file, GPL-3.0-or-later; see LICENSE.
#
# Clears DF_1_PIE from DT_FLAGS_1 of a 32-bit little-endian ELF, in place.
# lld sets that bit on every -pie link, and the guest's pinned bionic linker
# predates it: it warns "unsupported flags DT_FLAGS_1=0x8000001" on each start.
# The bit only marks the file as a PIE; ET_DYN with PT_INTERP says the same to
# that linker, so nothing else changes. Standard library only.
#
#   clear_df1_pie.py <elf>

import struct
import sys

DT_NULL = 0
DT_FLAGS_1 = 0x6FFFFFFB
DF_1_PIE = 0x08000000
PT_DYNAMIC = 2


def main():
    if len(sys.argv) != 2:
        sys.exit("usage: clear_df1_pie.py <elf>")
    path = sys.argv[1]
    data = bytearray(open(path, "rb").read())
    if data[:4] != b"\x7fELF" or data[4] != 1 or data[5] != 1:
        sys.exit(f"clear_df1_pie: {path}: not a 32-bit little-endian ELF")
    phoff, = struct.unpack_from("<I", data, 28)
    phentsize, phnum = struct.unpack_from("<HH", data, 42)
    for i in range(phnum):
        p_type, p_offset, _, _, p_filesz = struct.unpack_from("<IIIII", data, phoff + i * phentsize)
        if p_type != PT_DYNAMIC:
            continue
        for at in range(p_offset, p_offset + p_filesz, 8):
            tag, value = struct.unpack_from("<iI", data, at)
            if tag == DT_NULL:
                break
            if tag == DT_FLAGS_1 and value & DF_1_PIE:
                struct.pack_into("<I", data, at + 4, value & ~DF_1_PIE)
                open(path, "wb").write(data)
        return
    sys.exit(f"clear_df1_pie: {path}: no PT_DYNAMIC")


if __name__ == "__main__":
    main()
