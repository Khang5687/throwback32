<!-- Throwback32 file, GPL-3.0-or-later; see LICENSE. -->
# Throwback32 root module: changelog

The module manager (KernelSU, Magisk, APatch) shows this file when it offers an update.
`update.json` points at the newest zip; `tools/bump-update-json.sh` rewrites it at release time.

## 0.2.1

- A guest crash now ends with a normal crash record (a tombstone and the system's "keeps stopping" box).
- Apps that only ship `armeabi` code start: the second zygote announces `armeabi` too.
- The ad-close helper skips "Report Ads" buttons.

## 0.2.0

- First preview: a second arm64 zygote that runs 32-bit ARM apps with the Throwback32 runtime.
