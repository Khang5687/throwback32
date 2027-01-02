<div align="center">

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="assets/icon-dark.png">
  <img src="assets/icon.png" width="80" alt="Throwback32 icon">
</picture>

# Throwback32

[![Releases](https://img.shields.io/github/v/release/Khang5687/throwback32?style=for-the-badge&color=111111&label=Releases)](https://github.com/Khang5687/throwback32/releases)
[![Report a bug](https://img.shields.io/github/issues/Khang5687/throwback32?style=for-the-badge&color=111111&label=Report%20a%20bug)](https://github.com/Khang5687/throwback32/issues/new/choose)
[![XDA thread](https://img.shields.io/badge/XDA-thread-111111?style=for-the-badge)](https://xdaforums.com/t/app-12-open-source-root-throwback32-run-old-32-bit-games-on-64-bit-only-phones.4812514/)
[![License](https://img.shields.io/badge/License-GPL--3.0--or--later-111111?style=for-the-badge)](LICENSING.md)

**Play your old 32-bit Android games on new 64-bit-only phones. No root.**

</div>

New phones (Pixel 7 and later, OnePlus 13 and others) can no
longer run 32-bit-only Android apps. Throwback32 is an app that runs them
anyway. You import the 32-bit APK into Throwback32 and launch it from there.
It translates the old 32-bit ARM code to 64-bit as it runs, and needs no root.
It is based on [armbat](https://github.com/dima-xd/armbat) by dima-xd and the
[Dynarmic](https://github.com/azahar-emu/dynarmic) JIT.

This is an early preview. Many games work, many do not yet. Reports help.

<div align="center">

Defenders & Dragons on a OnePlus 13, on version 0.1.9

https://github.com/user-attachments/assets/f0296bbb-b179-486b-96f3-bc6c1507a0f4

Asphalt 8 on a OnePlus 13, with its 60 fps switch on

https://github.com/user-attachments/assets/1952f059-5309-4ae9-9d2a-999fab46ed12

Angry Birds on a Pixel 9 Pro XL

https://github.com/user-attachments/assets/51d7fffa-e1db-461b-be3a-be5101309de9

Subway Surfers on a OnePlus 13, with the root module

https://github.com/user-attachments/assets/7f2a17b2-32e2-43d8-8c1d-270d38f52c0a

Hill Climb Racing on a OnePlus 13, with the root module

https://github.com/user-attachments/assets/bc85661f-04cd-4260-b691-3bb71ebdc355

</div>

## Install

1. Download the latest APK from [Releases](https://github.com/Khang5687/throwback32/releases).
2. Install it and open Throwback32.
3. Tap **Add game** and pick the 32-bit APK of your game (armeabi-v7a). Then
   tap **Play**.

More detail: [how to run 32-bit games](https://throwback32.netlify.app/how-to-run-32-bit-games/).

Needs Android 12 or newer on an arm64 phone. Games that need Google Play
services may not work.

## Works today

A test tapped through each of these for 60 minutes on a OnePlus 13. None
crashed.

| Game/app | Gets to | FPS |
|---|---|---|
| Helix Jump | In the game | 56 |
| Hill Climb Racing | In the game | 60 |
| PPSSPP (PSP emulator) | Runs a PSP demo | 60 |
| Stack Ball | In the game | 60 |
| Subway Surfers | In the game | 60 |

- **All the apps and games we tested:** [GAMES.md](GAMES.md), about 60 of them,
  with what needs a data file or **Play offline**.
- **What players report:** the [game list](https://throwback32.netlify.app/works/)
  on the website.

Tried a game that is not there? [Tell us how it went](https://github.com/Khang5687/throwback32/issues/new?template=game_report.yml).

## Known issues

- Games that can play without Google get the standard Google Play services box
  closed and an honest "no Google" answer. Google sign-in and buying do not
  work. Throwback32 does not fake Google Play; apps such as YouTube still stop
  at their box.
- A game's first start, also the first one after an update, is slower than the next ones. After you add a game,
  Throwback32 gets it ready for that start while the app stays open, fastest
  while you stay on its library screen. It waits when the battery is low, the
  phone is hot or less than 1 GB is free, and goes on the next time you open it.
  You can play at any moment.
- Saved translations (they make a game's next start faster) can take up to
  256 MB per game, plus a file of up to 128 MB that saves memory. The game's
  page shows the size and can clear them. All games together stay under 1 GB:
  the least recently played game's go first.

Issues with one game, such as Asphalt 8 or VLC, are in
[GAMES.md](GAMES.md#issues-with-one-game).

## Rooted phone? The root module

On a rooted OnePlus 13 you can skip the import step: the Throwback32 root
module lets 32-bit games install like normal apps, with their own icon. It is
an early preview.

- Tested with KernelSU-Next on a OnePlus 13 (OxygenOS 16).
- Magisk and APatch: beta, not tested on a real phone yet.
- Other Android 14+ phones: you can try it, nobody has yet. The installer asks
  first, and the module turns itself off if a boot hangs.

Download the module zip from [Releases](https://github.com/Khang5687/throwback32/releases)
and install it in your root manager. Details, known issues and how to undo it:
[module/README.md](module/README.md).

## Report a problem

When a game crashes, Throwback32 shows a notification. Tap it to read the
report, then send it, open a GitHub issue with it, or share it. No report leaves
your phone before you have seen it, unless you turn on automatic sending in
Settings. It has no personal files or account info.

Once a day the app downloads a small list of fixed games from GitHub; GitHub
counts the downloads, which tells us roughly how many phones use the app, and
the app sends no name, no ID and no game. Turning off **Check for updates** in
Settings stops this, except while you wait for a game you ticked.

Each game page also has **Does this game work?** Your answer (never your note)
goes to the public game list. It counts once per install and game version, with
a random number the app made itself, never a device ID.

With Partly and Doesn't work you can tick **Add the log**, off by default. It
sends up to 500 last lines of that game's last run, without account names,
e-mail addresses, phone numbers or the names of your own files. Tap **Read the
log** to see every line first. The log is never on the public list.

After a report you can tick **Tell me when this game is fixed**. The app
compares that list on your phone and shows a notification when the fix is out,
or a line on the home screen without notifications.

You can also [open an issue](https://github.com/Khang5687/throwback32/issues/new/choose).
Security problems: see [SECURITY.md](SECURITY.md).

## Build and contribute

How to build and test: [DEVELOPING.md](DEVELOPING.md#build). It also says how
the app works and where its parts come from. See
[CONTRIBUTING.md](CONTRIBUTING.md) before you send a pull request.

## Licence

Throwback32 is GPL-3.0-or-later (`LICENSE`). The original armbat code stays
Apache-2.0 (`LICENSES/Apache-2.0.txt`, `NOTICE`); every change made for
Throwback32 is GPL-3.0-or-later. Other parts keep their own licences.
Details: [LICENSING.md](LICENSING.md). Contributions are made under
[CLA.md](CLA.md).

## Credits

- [armbat](https://github.com/dima-xd/armbat) by dima-xd, which Throwback32 is
  based on.
- [Dynarmic](https://github.com/azahar-emu/dynarmic) (A32/T32 to arm64 JIT,
  0BSD).
- [THUMB](https://github.com/whodfisbane/thumb) by whodfisbane (another in-app
  32-bit runner on Dynarmic).
- [@CoolestEnoch](https://github.com/CoolestEnoch) for the landscape keyboard
  and widescreen fixes in 0.1.9, and for testing Minecraft PE
  ([pull request 2](https://github.com/Khang5687/throwback32/pull/2)).
- Thanks to [ZettaBridge](https://github.com/ZailoxTT/ZettaBridge) by
  ZailoxTT for showing this can be done.

[English](README.md) · [中文](README.zh.md)
