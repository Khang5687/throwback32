# Throwback32 file, GPL-3.0-or-later; see LICENSE.
"""Reads what the guest's linker reads from a 32-bit ARM library.

Everything comes from PT_DYNAMIC, as in bionic: an app's library may have no
section headers (packers and some strippers remove them), and llvm-nm then sees
no symbols at all. Only symbols a relocation names count as imports, because
bionic looks nothing else up. Standard library only.
"""

from __future__ import annotations

import re
import struct
from dataclasses import dataclass, field

PT_LOAD, PT_DYNAMIC = 1, 2
DT_NEEDED, DT_PLTRELSZ, DT_HASH, DT_STRTAB, DT_SYMTAB, DT_STRSZ = 1, 2, 4, 5, 6, 10
DT_SONAME, DT_REL, DT_RELSZ, DT_JMPREL = 14, 17, 18, 23
DT_GNU_HASH, DT_VERSYM = 0x6FFFFEF5, 0x6FFFFFF0
DT_FLAGS_1, DT_VERDEF, DT_VERDEFNUM = 0x6FFFFFFB, 0x6FFFFFFC, 0x6FFFFFFD
DT_VERNEED, DT_VERNEEDNUM = 0x6FFFFFFE, 0x6FFFFFFF
DT_ANDROID_REL, DT_ANDROID_RELSZ = 0x6000000F, 0x60000010
DF_1_GLOBAL = 2
STB_LOCAL, STB_WEAK = 0, 2
STT_OBJECT, STT_FUNC, STT_GNU_IFUNC = 1, 2, 10

NAME_TEXT = re.compile(rb"(?<![\x20-\x7e])([A-Za-z_][A-Za-z0-9_.]{3,199})\x00")


@dataclass
class Library:
    soname: str = ""
    needed: list[str] = field(default_factory=list)
    # Exported name -> True for a function, False for data.
    defined: dict[str, bool] = field(default_factory=dict)
    # Exported name -> its version names (libc has __aeabi_memcpy under two);
    # only when the library has version tables.
    versions: dict[str, set[str]] | None = None
    # Imported name -> (weak, version name or "").
    undefined: dict[str, tuple[bool, str]] = field(default_factory=dict)
    is_global: bool = False


def is_arm32(head: bytes) -> bool:
    return (len(head) >= 20 and head[:4] == b"\x7fELF" and head[4] == 1 and head[5] == 1
            and struct.unpack_from("<H", head, 18)[0] == 40)


def _sleb128(data: bytes, at: int) -> tuple[int, int]:
    value = shift = 0
    while True:
        byte = data[at]
        at += 1
        value |= (byte & 0x7F) << shift
        shift += 7
        if not byte & 0x80:
            return (value - (1 << shift) if byte & 0x40 else value), at


def _packed_symbols(data: bytes) -> set[int]:
    """Symbol indices of an APS2 packed relocation table (bionic linker_reloc_iterators.h)."""
    if data[:4] != b"APS2":
        return set()
    at = 4
    count, at = _sleb128(data, at)
    _, at = _sleb128(data, at)  # first offset
    found: set[int] = set()
    info = done = 0
    while done < count:
        size, at = _sleb128(data, at)
        flags, at = _sleb128(data, at)
        same_info, same_offset, same_addend, has_addend = flags & 1, flags & 2, flags & 4, flags & 8
        if same_offset:
            _, at = _sleb128(data, at)
        if same_info:
            info, at = _sleb128(data, at)
            found.add(info >> 8)
        if has_addend and same_addend:
            _, at = _sleb128(data, at)
        for _ in range(size):
            if not same_offset:
                _, at = _sleb128(data, at)
            if not same_info:
                info, at = _sleb128(data, at)
                found.add(info >> 8)
            if has_addend and not same_addend:
                _, at = _sleb128(data, at)
        done += size
    return found


def read_library(data: bytes) -> Library | None:
    """None when the bytes are no 32-bit ARM library with a dynamic section."""
    if not is_arm32(data):
        return None
    phoff, = struct.unpack_from("<I", data, 0x1C)
    phentsize, phnum = struct.unpack_from("<HH", data, 0x2A)
    loads: list[tuple[int, int, int]] = []
    dynamic: tuple[int, int] | None = None
    for index in range(phnum):
        kind, offset, address, _, filesz = struct.unpack_from("<5I", data, phoff + index * phentsize)
        if kind == PT_LOAD:
            loads.append((address, offset, filesz))
        elif kind == PT_DYNAMIC:
            dynamic = (offset, filesz)
    if dynamic is None:
        return None

    def at(address: int) -> int:
        for start, offset, size in loads:
            if start <= address < start + size:
                return address - start + offset
        raise ValueError(f"address {address:#x} is in no segment of the file")

    tags: dict[int, int] = {}
    needed_offsets: list[int] = []
    for tag, value in struct.iter_unpack("<II", data[dynamic[0]:dynamic[0] + dynamic[1] // 8 * 8]):
        if tag == 0:
            break
        if tag == DT_NEEDED:
            needed_offsets.append(value)
        tags[tag] = value
    if DT_SYMTAB not in tags or DT_STRTAB not in tags:
        return None
    strtab, symtab = at(tags[DT_STRTAB]), at(tags[DT_SYMTAB])

    def text(offset: int) -> str:
        start = strtab + offset
        return data[start:data.index(b"\0", start)].decode("latin-1")

    library = Library(soname=text(tags[DT_SONAME]) if DT_SONAME in tags else "",
                      needed=[text(offset) for offset in needed_offsets],
                      is_global=bool(tags.get(DT_FLAGS_1, 0) & DF_1_GLOBAL))

    imported: set[int] = set()
    for table, size in ((DT_REL, DT_RELSZ), (DT_JMPREL, DT_PLTRELSZ)):
        if tags.get(table) and tags.get(size):
            start = at(tags[table])
            imported |= {info >> 8 for _, info in
                         struct.iter_unpack("<II", data[start:start + tags[size] // 8 * 8])}
    if tags.get(DT_ANDROID_REL):
        start = at(tags[DT_ANDROID_REL])
        imported |= _packed_symbols(data[start:start + tags[DT_ANDROID_RELSZ]])
    imported.discard(0)

    # The symbol count: DT_HASH says it; a GNU table ends with its last chain.
    count = max(imported, default=0) + 1
    if tags.get(DT_HASH):
        count = max(count, struct.unpack_from("<I", data, at(tags[DT_HASH]) + 4)[0])
    elif tags.get(DT_GNU_HASH):
        table = at(tags[DT_GNU_HASH])
        buckets, first, words, _ = struct.unpack_from("<4I", data, table)
        bucket_at = table + 16 + words * 4
        last = max(struct.unpack_from(f"<{buckets}I", data, bucket_at), default=0)
        if last >= first:
            chain = bucket_at + buckets * 4
            while not struct.unpack_from("<I", data, chain + (last - first) * 4)[0] & 1:
                last += 1
            count = max(count, last + 1)

    versions: dict[int, str] = {}
    versym = at(tags[DT_VERSYM]) if tags.get(DT_VERSYM) else None
    if tags.get(DT_VERDEF):
        library.versions = {}
        entry = at(tags[DT_VERDEF])
        for _ in range(tags.get(DT_VERDEFNUM, 0)):
            _, _, index, _, _, aux, following = struct.unpack_from("<4H3I", data, entry)
            versions[index] = text(struct.unpack_from("<I", data, entry + aux)[0])
            entry += following
    if tags.get(DT_VERNEED):
        entry = at(tags[DT_VERNEED])
        for _ in range(tags.get(DT_VERNEEDNUM, 0)):
            _, auxes, _, aux, following = struct.unpack_from("<2H3I", data, entry)
            item = entry + aux
            for _ in range(auxes):
                _, _, index, name, next_aux = struct.unpack_from("<I2H2I", data, item)
                versions[index & 0x7FFF] = text(name)
                item += next_aux
            entry += following

    for index in range(1, count):
        name_offset, _, _, info, _, section = struct.unpack_from("<IIIBBH", data, symtab + index * 16)
        if name_offset == 0 or info >> 4 == STB_LOCAL:
            continue
        version = ""
        if versym is not None:
            number = struct.unpack_from("<H", data, versym + index * 2)[0] & 0x7FFF
            version = versions.get(number, "") if number > 1 else ""
        if section == 0:
            if index in imported:
                library.undefined[text(name_offset)] = (info >> 4 == STB_WEAK, version)
        else:
            name = text(name_offset)
            library.defined[name] = info & 15 in (STT_FUNC, STT_GNU_IFUNC)
            if library.versions is not None:
                library.versions.setdefault(name, set()).add(version)
    return library


def names_in(data: bytes) -> set[str]:
    """NUL-terminated identifiers in the file: what a dlsym or dlopen call can name."""
    return {match.decode("ascii") for match in NAME_TEXT.findall(data)}
