# Provenance: LZ4 1.10.0 (the library only)

- Source: `lib/lz4.c`, `lib/lz4.h` and `lib/LICENSE` of the LZ4 release tag
  `v1.10.0`, `https://github.com/lz4/lz4/tree/v1.10.0/lib`, copied
  unmodified. SHA-256:
  - `lz4.c` `9396f7de527bc8435de9c7569fb7998e56545a84b4f3c2d808c0235c01774539`
  - `lz4.h` `26b82efc53d1570f3b54eef02e9c4764c1ad374ff03cac04e2ced5ea4d4c552f`
  - `LICENSE` `8b58c446121a109ccf32edc094bba3010a3d85e4ee3702950db55e4d3e87736c`
- License: BSD-2-Clause (`LICENSE` here; also in `NOTICE`).
- Built by the top-level `CMakeLists.txt` as the static library `tb32_lz4`
  and linked into Dynarmic.
- Why: saved translations (`common/saved_code.cpp` in the Dynarmic patches,
  `DEVELOPING.md` "Saved translations") compress each translated block on its
  own, and a game's next start reads back hundreds of thousands of them. The
  zlib that ships with Android took about 9 µs per block on the build machine
  (each small stream builds its own Huffman tables); LZ4 about 0.1 µs.
