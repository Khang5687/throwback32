# Provenance: ICU 76.1 (icu4c)

- Source: Unicode ICU release `release-76-1`,
  `https://github.com/unicode-org/icu/releases/download/release-76-1/icu4c-76_1-src.tgz`,
  unmodified. Not stored here: the build downloads it (`runtime/CMakeLists.txt`,
  ExternalProject `icu4c_source`) and checks it against the release's own
  `SHASUM512.txt`:
  `b702ab62fb37a1574d5f4a768326d0f8fa30d9db5b015605b5f8215b5d8547f83d84880c586d3dcc7b6c76f8d47ef34e04b0f51baa55908f737024dd79a42a6c`
  (SHA-256 `dfacb46bfe4747410472ce3e1144bf28a102feeaa4e3875bac9b4c6cf30f4f3e`).
  Set `TB32_ICU_SOURCE` to a local path of the same file to build offline.
- License: Unicode License v3 plus the third-party notices of ICU's own
  `LICENSE` file, copied here unmodified as `LICENSE`.
- Built by `CMakeLists.txt` here (Throwback32's, GPL-3) with the NDK's
  armeabi-v7a toolchain, API 21, static private libc++: `libicuuc.so` (ICU's
  `common/` plus its stub data library) and `libicui18n.so` (`i18n/`). Exported
  names keep ICU's version suffix (`ucol_open_76`), the same names as the
  Android i18n module's ICU 76.
- Data: none built. The guest reads the host phone's own
  `/apex/com.android.i18n/etc/icu/icudt76l.dat` through `ICU_DATA`
  (`runtime/src/bionic/bionic_boot.cpp`). When the phone's i18n module moves to
  another ICU major version, that file's name changes with it and this pin has
  to follow.
- Why: some apps open the device's ICU by path instead of shipping their own.
  Viber's `libsqliteX.so` dlopens `/system/lib/libicuuc.so` and
  `libicui18n.so`, finds the version suffix, and calls `ucol_open_76` and
  friends; with no 32-bit ICU on the phone the load fails and it calls a null
  `ucol_open`. Served to the guest by `runtime/src/bionic/guest_sysroot.cpp`;
  tested by `tests/hard/icu.c` (`bench/tb32-icu.apk`).
