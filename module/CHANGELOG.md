<!-- Throwback32 file, GPL-3.0-or-later; see LICENSE. -->
# Throwback32 root module: changelog

The module manager (KernelSU, Magisk, APatch) shows this file when it offers an update.
`update.json` points at the newest zip; `tools/bump-update-json.sh` rewrites it at release time.

## 0.2.7

- KernelSU: apps no longer see the module's mounts (with "Umount modules" on, the default). With NeoZygisk, which
  does the hiding itself, 32-bit apps still see them. 32-bit games start as before.
- A game from the Android 10 days that keeps files in its own folder, such as Minetest, can save there: when Android
  refuses it, the module gives that one game the old-style storage it was made for, and says so once. The game can
  then reach all your shared files, as on Android 9. Turning the module off takes it back.
- A game that asks for memory at a low address now gets it, as on Android. A game that loads its own program file
  (七夜HD) stopped at start without this.
- A game's libraries now open one by one, when the game loads them, as on a phone. All of them used to open at the
  start, also those a game never asks for. A game with two builds of its engine inside (Talking Larry, Talking Santa)
  now runs the one it picks.
- Some Unity 4 games, such as Eyes, no longer close when an advert opens over them.
- With Throwback32 app 0.1.9: games we tested get their best settings by themselves, such as 60 fps (on a fast phone)
  and **Play offline** for Asphalt 8. The app sets them when you open it, and marks them "Tested setting". What you
  picked yourself stays. If 60 fps is too much for your phone, it goes back to 30 when you open the app again.

## 0.2.6

- **Security fix. Please update now**, and the Throwback32 app to 0.1.8 too: the fix is in both. With the versions
  before, a harmful app on your phone could misuse the module.
- Your games play as before. **Play offline** stays on where you turned it on.
- A frame rate or the 60 fps switch that you picked before still counts, but the app shows the default until you pick
  it again. A pick now counts for every user of the phone.
- A rare crash when a game ends one thread while it starts another is fixed.

## 0.2.5

- The Blockheads starts and plays. Worlds are kept, and the picture comes back after you press home.
- Hill Climb Racing no longer closes when **Play offline** is on. A game that plays offline is now told there is no
  network, as in flight mode.
- Helix Jump now asks for the internet when **Play offline** is on. Leave it off for that game.

## 0.2.4

- Batman: Arkham Origins no longer closes at its start. The game is now offered only the kind of textures its data
  file holds. A Google sign-in box comes first: tap Cancel.
- A game that unpacks its main library itself is started with that library. Asphalt 8 1.6.0 closed after a few
  seconds without it (not yet seen on a phone).
- A rare crash when a game starts many threads while one of them takes a signal.
- The Blockheads still does not start with the module.

## 0.2.3

- Asphalt 8 has a **60 fps** switch in the Throwback32 app (the game's own limit is 30). It says what it costs first:
  races run about 5% slower than real time and the phone may get warmer.
- A game keeps its 60 frames a second when the phone runs the screen at 90, 120 or 165 Hz and does not let the
  game change that. Before, some games showed 45 on a 90 Hz screen (Stack Ball, Helix Jump) and others ran too
  fast.
- Asphalt 8 can download its data: Gameloft's server sends the game from http to https, a step Android does not
  take. The same for any other Gameloft game whose server does that.
- Games run at 60 frames a second on a faster screen, as they were made for; some ran too fast at 120. To pick
  90 or 120 for one game, hold it in the Throwback32 app's list. Apps that are not drawn by their own engine
  keep the phone's rate.
- The Throwback32 app has "Add game" in root mode: a plain APK, split APKs, .apks, .xapk or .apkm, and .obb files,
  installed into Android in one go. It also takes games made for Android 5.1 and older, which Android 14's own
  installer refuses (Android 15 and newer: 6.0 and older).
- A game that was not ready when Android handed it the screen gets the screen again, as in the app, instead of
  staying black (Spider-Man Unlimited).
- Older Unity games that showed their menu but ignored every tap take touch now (Stack).
- A library that an app unpacks only after its start is opened when the app asks for it, and the app is told when
  that fails. Before, the module reported success and the library was missing (Facebook).
- A game that starts several processes at once right after its install no longer closes at that first start
  (Rolling Sky). When the libraries of a game do not load, the game is told so, with the reason.
- About every second start of a game that had its translations saved still loaded thousands of them the slow way.
  Android's own libraries lie at the same place at every start now, so the saved code always fits (not yet seen on a
  phone). The first start after this update makes it anew once.
- A game that writes the path of its data file in small letters finds it (Angry Birds Go; not yet seen on a phone).
- GreenAddress's pages get the browser feature Chrome removed (`applicationCache`).
- Video ads show their picture in games that turn hardware drawing off (Unity games do). It also takes work off
  the processor. Not yet seen on a phone.
- 32-bit apps start faster from the second start on: the 32-bit system libraries are set up while Android still
  prepares the app. Not yet measured on a phone.
- Apps built on NativeActivity (RetroArch, Minetest): Back works in apps that leave it to Android, and an app
  that Android closed in the background gets the state it saved. One that is closed and opened again while its
  process lives takes touch again (not yet seen on a phone).
- An app that asks Android whether it is 64-bit (`Process.is64Bit()`) now hears no.
- Phones without OnePlus's 32-bit app slot (Pixel, Samsung, Xiaomi, other Android 14+ phones) can install the
  module. **Untested on all of them**: the installer says so and asks first (volume keys). The module then starts
  its own second zygote, and only turns 32-bit apps on after a trial on that phone passed, so the first install
  takes two reboots. One boot that hangs with 32-bit apps on turns the module off until you turn it on again.
  OnePlus phones work as before.
- "Play offline" for one app (Throwback32 app, the app's menu): that app gets no network, the phone keeps it. For
  old games that hang while they wait for a server, such as Asphalt 8 3.9.0. Android 15, or a late Android 14.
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
