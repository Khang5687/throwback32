<!-- Throwback32 file, GPL-3.0-or-later; see LICENSE. -->
# Throwback32 root module: changelog

The module manager (KernelSU, Magisk, APatch) shows this file when it offers an update.
`update.json` points at the newest zip; `tools/bump-update-json.sh` rewrites it at release time.

## Unreleased

- Phones without OnePlus's 32-bit app slot (Pixel, Samsung, Xiaomi, other Android 14+ phones) can install the
  module. **Untested on all of them**: the installer says so and asks first (volume keys). The module then starts
  its own second zygote, and only turns 32-bit apps on after a trial on that phone passed, so the first install
  takes two reboots. One boot that hangs with 32-bit apps on turns the module off until you turn it on again.
  OnePlus phones work as before.
- Saved translations of all games together stay under 1 GB: the crash watcher deletes the least recently
  played games' files first, never the file of a game that runs.
- Saved translations take less space: a new file format (Stack Ball's file: 138 MB to 46 MB). Files of the
  old format start over once.

## 0.2.2

- Apps built on NativeActivity (OGRE, Minetest, RetroArch) start, draw and take touch and keys.
- Magisk and APatch install and run the module too (beta: not tested on a real phone). Our mounts carry the
  name of the root tool in use, so NeoZygisk hides them from 64-bit apps on all three.
- Boot log: `post-fs-data: took N ms (root tool X)`; the status file names the root tool.

## 0.2.1

- A guest crash now ends with a normal crash record (a tombstone and the system's "keeps stopping" box).
- Apps that only ship `armeabi` code start: the second zygote announces `armeabi` too.
- The ad-close helper skips "Report Ads" buttons.

## 0.2.0

- First preview: a second arm64 zygote that runs 32-bit ARM apps with the Throwback32 runtime.
