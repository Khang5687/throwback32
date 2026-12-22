#!/usr/bin/env python3
# Throwback32 file, GPL-3.0-or-later; see LICENSE.
"""Adds one DT_NEEDED entry to a prebuilt 32-bit ARM library.

The guest's libc.so is the pinned Android 7 binary. Its dynamic section ends in
spare DT_NULL entries, and its string table holds "libc.so", whose tail "c.so"
is a string too, so a dependency on a library of that name fits without moving
a byte: the only change is one 8-byte entry (runtime/guest/newer.c is that
library). A few bytes after the end of the file make the size differ from the
original, because the sysroot is written again only when a size changes.

Usage: add_guest_needed.py --input libc.so --needed c.so --output out/libc.so
"""

from __future__ import annotations

import argparse
import struct

PT_LOAD, PT_DYNAMIC = 1, 2
DT_NULL, DT_NEEDED, DT_STRTAB, DT_STRSZ = 0, 1, 5, 10


def add_needed(data: bytes, name: str) -> bytes:
    out = bytearray(data)
    if data[:4] != b"\x7fELF" or data[4] != 1 or data[5] != 1:
        raise SystemExit("not a little-endian ELF32 file")
    table, = struct.unpack_from("<I", data, 28)
    size, count = struct.unpack_from("<HH", data, 42)
    segments = [struct.unpack_from("<8I", data, table + index * size) for index in range(count)]

    def offset_of(address: int) -> int:
        for kind, offset, start, _, length, *_ in segments:
            if kind == PT_LOAD and start <= address < start + length:
                return address - start + offset
        raise SystemExit(f"address {address:#x} is in no segment")

    _, dynamic, _, _, length, *_ = next(s for s in segments if s[0] == PT_DYNAMIC)
    entries = [struct.unpack_from("<II", data, dynamic + at) for at in range(0, length, 8)]
    tags = dict(reversed(entries))
    strings = offset_of(tags[DT_STRTAB])
    text = data[strings:strings + tags[DT_STRSZ]]
    needed = [text[value:text.index(b"\0", value)].decode()
              for tag, value in entries if tag == DT_NEEDED]
    if name in needed:
        raise SystemExit(f"{name} is a dependency already")
    where = text.find(name.encode() + b"\0")
    if where < 0:
        raise SystemExit(f'the string table has no "{name}"')
    end = next(index for index, entry in enumerate(entries) if entry[0] == DT_NULL)
    if end + 1 >= len(entries):
        raise SystemExit("the dynamic section has no spare entry")
    struct.pack_into("<II", out, dynamic + end * 8, DT_NEEDED, where)
    return bytes(out) + b"TB32"


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--input", required=True)
    parser.add_argument("--needed", required=True)
    parser.add_argument("--output", required=True)
    arguments = parser.parse_args()
    with open(arguments.input, "rb") as handle:
        data = add_needed(handle.read(), arguments.needed)
    with open(arguments.output, "wb") as handle:
        handle.write(data)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
