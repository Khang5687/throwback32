# Licensing

Throwback32 as a whole (the combined work: source tree, APK and binaries) is
distributed under the GNU General Public License, version 3 or (at your
option) any later version (GPL-3.0-or-later). The full text of version 3 is in
`LICENSE`.

The owner, Khang Nguyen, may also offer the Throwback32 parts under a separate
commercial licence. That is why contributions come under the contributor
licence agreement in `CLA.md`. The commercial licence covers only code the
owner holds or may relicense; the third-party parts below keep their own
licences in every case.

Parts keep their own licences. Each one is compatible with GPL-3.0-or-later,
and its notice travels with it:

| Part | Licence | Where | Notice |
|---|---|---|---|
| armbat by dima-xd (all files Throwback32 started from) | Apache-2.0 | most of the tree | `LICENSES/Apache-2.0.txt`, `NOTICE`; files changed for Throwback32 carry a "Modified for Throwback32" note |
| Dynarmic (dima-xd fork), original code | 0BSD | `third_party/dynarmic` | `NOTICE`, `third_party/dynarmic/LICENSE.txt` |
| {fmt}, mcl, oaknut, robin-map (Dynarmic externals) | MIT | `third_party/dynarmic/externals` | `NOTICE` |
| LZ4 1.10.0 (the library: `lz4.c`, `lz4.h`) | BSD-2-Clause | `third_party/lz4` | `NOTICE`, `third_party/lz4/LICENSE`, `PROVENANCE.md` there |
| Boost (Vita3K/ext-boost), source tree only | BSL-1.0 | `third_party/boost` | its own files |
| AOSP bionic guest sysroot, byte-for-byte copies | Apache-2.0 | `runtime/sysroot` | `runtime/sysroot/NOTICE` |
| ICU 76.1 (icu4c, downloaded and built from source; the guest's libicuuc.so/libicui18n.so) | Unicode-3.0 | `third_party/icu` | `third_party/icu/LICENSE`, `PROVENANCE.md` there |
| Roboto (four font files of Android 7.1.2, unmodified) | Apache-2.0 | `third_party/roboto` | `third_party/roboto/LICENSE`, `PROVENANCE.md` there |
| New Throwback32 files | GPL-3.0-or-later | e.g. `tests/run_tool.cpp`, `tools/phone/`, `module/` | `LICENSE` |

## Changes to Apache-2.0 and 0BSD code

- The original armbat code by dima-xd stays Apache-2.0 (`LICENSES/Apache-2.0.txt`,
  `NOTICE`).
- Every change and addition made for Throwback32 is GPL-3.0-or-later. That
  includes changes inside armbat files, which are marked "Modified for
  Throwback32". Apache-2.0 section 4 allows this: you "may provide additional or
  different license terms and conditions for use, reproduction, or distribution
  of Your modifications".
- The same holds for the Dynarmic fork: the original code stays 0BSD, and every
  Throwback32 change to it (including `patches/dynarmic/*.patch`) is
  GPL-3.0-or-later.
- Untouched upstream code keeps its own licence. Apache-2.0 code may be
  combined into a GPL-3.0-or-later work; the reverse is not true. The combined work is therefore GPL-3.0-or-later. Keep `LICENSE`,
  `LICENSES/Apache-2.0.txt` and `NOTICE` in every source and binary
  distribution.
