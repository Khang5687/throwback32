#!/usr/bin/env python3
# Throwback32 file, GPL-3.0-or-later; see LICENSE.
"""Get your own extra track files of Asphalt 8 ready for version 3.9.0j.

usage: asphalt8_tracks.py DLCS_FOLDER [GAME_FILES_FOLDER]

DLCS_FOLDER holds the track files (dlc_v2_etc2_track_*.jpk). The script writes
mnhtn_metadata_android there, the game's own list of installed tracks; without
it the game says "No Internet connection".

Alps and the Great Wall came without their colour table and would be black. With
a copy of the game's files folder as the second argument, they get the game's
own neutral table. Without it they stay out of the list. Dubai always does: it
crashes this version.
"""
import hashlib
import json
import os
import re
import shutil
import sys
import zipfile

CHUNK = 262144
LIST = "mnhtn_metadata_android"
NEUTRAL = "fx_lut_basicraw.tga"
NO_TABLE = {"alp": "fx_lut_alps.tga", "chn": "fx_lut_china2.tga"}
CRASHES = {"dub"}
TRACK = re.compile(r"(dlc_v2_etc2_track_([a-z]+))_android_[a-z]+_\d+\.jpk")


def neutral_table(folder):
    """The game's neutral colour table, from whichever pack holds it."""
    for where, _, names in os.walk(folder):
        for name in sorted(names):
            path = os.path.join(where, name)
            if name == NEUTRAL:
                with open(path, "rb") as f:
                    return f.read()
            if name.endswith(".jpk") and zipfile.is_zipfile(path):
                with zipfile.ZipFile(path) as pack:
                    for inside in pack.namelist():
                        if os.path.basename(inside) == NEUTRAL:
                            return pack.read(inside)
    return None


def has_table(path, name):
    with zipfile.ZipFile(path) as pack:
        return name in pack.namelist()


def add_table(path, name, table):
    """Adds the table to a copy, which takes the file's place once it is whole."""
    new = path + ".new"
    shutil.copyfile(path, new)
    with zipfile.ZipFile(new, "a", zipfile.ZIP_STORED) as pack:
        like = pack.infolist()[0]
        entry = zipfile.ZipInfo(name, like.date_time)
        entry.create_system, entry.external_attr = like.create_system, like.external_attr
        pack.writestr(entry, table)
    os.replace(new, path)


def entry(path, asset):
    hashes = []
    with open(path, "rb") as f:
        while block := f.read(CHUNK):
            hashes.append(hashlib.sha1(block).hexdigest())
    return {"asset_name": asset, "file_name": os.path.basename(path)[:-4], "compression": "none", "active": True,
            "mandatory": False, "size": os.path.getsize(path), "chunk_size": CHUNK, "hashes": hashes}


def main():
    if len(sys.argv) not in (2, 3):
        sys.exit(__doc__)
    folder = sys.argv[1]
    tracks = {m[2]: (m[1], os.path.join(folder, name)) for name in sorted(os.listdir(folder))
              if (m := TRACK.fullmatch(name))}
    if not tracks:
        sys.exit(f"no dlc_v2_etc2_track_*.jpk in {folder}")
    table = neutral_table(sys.argv[2]) if len(sys.argv) == 3 else None
    assets = {}
    for short, (asset, path) in tracks.items():
        if short in CRASHES:
            print(f"{short}: left out, it crashes this version")
            continue
        missing = NO_TABLE.get(short)
        if missing and not has_table(path, missing):
            if table is None:
                print(f"{short}: left out, it would be black (no {NEUTRAL} found)")
                continue
            add_table(path, missing, table)
            print(f"{short}: got its colour table")
        assets[asset] = entry(path, asset)
        print(f"{short}: in the list")
    with open(os.path.join(folder, LIST), "w", encoding="ascii") as f:
        json.dump({"#jserialization::version": 2, "game_version": "3.9.0j", "profile_name": "default",
                   "protocol_version": 2, "bundle_version": 1, "bundle_version_revision": "0",
                   "index_asset_name": "mnhtn_index_android", "toc_asset_name": "mnhtn_toc_android_1",
                   "hash_file_asset_name": "mnhtn_hash_file_android_1", "assets": assets}, f, separators=(",", ":"))


if __name__ == "__main__":
    main()
