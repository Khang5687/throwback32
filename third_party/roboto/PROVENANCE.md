# Provenance: Roboto (Android 7.1.2)

- Source: AOSP `platform/external/roboto-fonts`, tag `android-7.1.2_r1`,
  `https://android.googlesource.com/platform/external/roboto-fonts/+/refs/tags/android-7.1.2_r1`,
  unmodified. Git blob ids there and here (`git hash-object`):
  - `Roboto-Regular.ttf` `88dae907b6dcc473016279c0cb88831e5a0b202f`
  - `Roboto-Bold.ttf` `7e9b371d80862953a2fc1e154c12511a88395c07`
  - `Roboto-Italic.ttf` `81124d76d167c817b592753617e7f13bb859d772`
  - `RobotoCondensed-Bold.ttf` `9a67077fe43b1281e6d19fb3ec453bd4116bfa29`
- License: Apache-2.0, the repository's `NOTICE` file, copied here as `LICENSE`.
- Why: the guest's world is Android 7, which had one Roboto file per weight. A
  phone of today has one file for all weights, and lists it in
  `/system/etc/fonts.xml` in a form that old native font readers do not
  understand. The Blockheads' `libCoreGraphics.so` then has no plain font and
  crashes on the missing one. Served to the guest, and added to the font list it
  reads, by `runtime/src/bionic/guest_sysroot.cpp`; tested by
  `tests/property/font_list.cpp`.
