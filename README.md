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

<img src="assets/clips/pixel-9-pro-xl-angry-birds.webp" width="640" alt="Angry Birds playing in Throwback32 on a Pixel 9 Pro XL at 60 fps">

Angry Birds on a Pixel 9 Pro XL. A script played it on a rented phone.

<img src="assets/clips/oneplus-13-subway-surfers.webp" width="270" alt="Subway Surfers playing in Throwback32 on a OnePlus 13 at 60 fps, with a frame time graph">

Subway Surfers on a OnePlus 13, played by hand. The graph shows frame times.

<img src="assets/clips/oneplus-13-helix-jump.webp" width="270" alt="Helix Jump playing in Throwback32 on a OnePlus 13 at 60 fps, with a frame time graph">

Helix Jump on a OnePlus 13: the first and second start side by side at 2.5x
speed, then play at real speed. A script on a PC played it.

</div>

The clips here run at 20 to 24 fps to keep the files small. The fps number in
each clip is the game's own speed on the phone.

## Works today

The tables below come from a OnePlus 13 (Android 16) with old 32-bit APKs,
November 2026.

### On a Pixel 9 Pro XL

This phone has a Tensor G4 chip and Android 15, and lists no 32-bit support.
We tested one game on it in December 2026, with a build newer than 0.1.3.

| Game | What the test did | FPS | First frame |
|---|---|---|---|
| Angry Birds 8.0.3 | Cleared levels 1-1 and 1-2, 6 minutes, no crash | 58 on average | 5.5 s after launch |

### Second start

Throwback32 saves the code it translates, so the next start has less to do.
Helix Jump on the OnePlus 13:

| | First start | Second start |
|---|---|---|
| First frame | 16.1 s | 11.5 s |
| Time spent translating | 15.6 s | 0.1 s |

### Plays for an hour

A test tapped through each game for 60 minutes. None crashed.

| Game/app | Gets to | FPS |
|---|---|---|
| Helix Jump | In the game | 56 |
| Hill Climb Racing | In the game | 60 |
| PPSSPP (PSP emulator) | Runs a PSP demo | 60 |
| Stack Ball | In the game | 60 |
| Subway Surfers | In the game | 60 |

### Opens to its menu or login

A test opened each one for 90 seconds. It only tapped safe first-run
buttons. It did not log in or play.

| Game/app | Gets to |
|---|---|
| Adobe Acrobat Reader | Sign-in screen |
| Angry Birds | In a level, with the "how to play" box |
| Angry Birds Go 1.0.1 | In a race, with the data file added and **Play offline** on |
| Angry Birds Rio | Main menu |
| Angry Birds Star Wars | Main menu |
| Asphalt 8: Airborne | In a race, with **Play offline** on |
| Batman: Arkham Origins | In the tutorial, with the data file added and **Play offline** on |
| Candy Crush Saga | Main menu |
| Candy Crush Soda Saga | Main menu |
| Chrome | Welcome screen |
| Create Your Frisk | In a fight, with a mod |
| Dropbox | Sign-up screen |
| Epic Citadel | In the town, with the data file added |
| ES File Explorer | File list |
| Facebook | Login |
| Facebook Lite | Login |
| Firefox | Welcome screen |
| Flappy Bird | Main menu |
| Fruit Ninja | Main menu, with an "update" box |
| Geometry Dash Lite | Main menu |
| Good Pizza, Great Pizza | Title screen |
| Granny | Main menu |
| Hungry Shark Evolution | Title screen |
| Instagram | Login |
| Jetpack Joyride | Title screen, with an "update" box |
| Messenger | Login |
| Minion Rush | In the game (a cutscene) |
| MX Player | File list |
| My Talking Tom | Age screen |
| Opera Mini | Setup screen |
| PicsArt | Explore tab |
| Pixel Gun 3D | Loading screen, still loading at 90 s |
| Plants vs. Zombies 2 | Welcome screen, with the data file added |
| Pokémon GO | Sign-in screen |
| Roblox | Login |
| Rolling Sky | Main menu, with the Google Play services box closed |
| Shadow Fight 2 | Intro, still playing at 90 s |
| Shazam | Welcome screen, with a "no connection" box |
| Skype | Sign-in screen |
| Smash Hit | Main menu |
| Sonic Dash | Age screen |
| Soul Knight | Title screen. Plays with a Google box |
| Speedtest | Welcome screen, privacy options |
| Stack | In the game |
| Telegram | Welcome screen |
| Temple Run | Main menu |
| Temple Run 2 | Main menu |
| The Blockheads | In a world. Digging works, and the world is still there after a restart |
| TikTok | Feed, with the terms box |
| UC Browser | Terms screen |
| Vector | Terms screen |
| Viber | Phone number screen |
| VLC | Plays a video |

### Not yet

| Game/app | Gets to |
|---|---|
| Angry Birds Go 2.9.1 | Closes back to the game list |
| Clash of Clans | "Update is available" box on a black screen |
| FIFA Mobile | "No network" box on a black screen |
| Netflix | "Can't reach the Netflix service" box, then closes |
| WhatsApp | "Phone date is inaccurate" box |
| YouTube | Won't run: needs Google, use the root module |

### Deeper tests

A second list of 43 checks does one real thing in each app: plays a level,
plays a file, runs a JIT. 38 of 43 pass. The app rows:

| Game/app | What the test did | Result |
|---|---|---|
| Apple Flinger | Flings and scores points | Pass |
| Cops N Robbers (Unity, Mono) | Plays a 3D level | Pass |
| Firefox 144 | Runs a JIT and WebAssembly test page | Pass |
| Firefox 144 | Crashes one tab on purpose | Partial: the browser lives on, the page stays grey |
| Flick It | Flicks a puck across the table | Pass |
| GreenAddress | Loads its web pages (WebView) | Pass |
| Minetest | Walks in a 3D world | Pass |
| OGRE sample browser | Runs a 3D sample at 60 FPS | Pass |
| PPSSPP 1.1.1 and 1.19.3 | Runs a PSP demo (GLES and Vulkan) | Pass |
| PrBoom | Plays a Doom level | Pass |
| RetroArch | Runs PS1 and N64 demos with their JIT | Pass |
| ShootAR (Unity) | Plays to Game Over with the camera on | Partial: the camera picture is black |
| Spider-Man Unlimited | Runs a 3D level with swipes and sound | Pass |
| SuperTuxKart | Races for 40 minutes, screen off and on mid-race | Pass |
| Tiny Wings remake | Hills scroll, the bird flies | Pass |
| VLC | Plays a test video | Pass |
| Xmp | Plays music, also in the background with its notification | Pass |

The other rows are self-tests: JNI, threads, GLES, audio, network, WebView,
storage, touch, sensors, crash handling and JIT probes. Two fail by design: the
game runs in a 64-bit process, and Google Play billing is not there.

Tried a game that is not here? [Tell us how it went](https://github.com/Khang5687/throwback32/issues/new/choose).

## Known issues

- **Asphalt 8** hangs after its age question while its old server does not
  answer. Let it download its files first, then turn on **Play offline** on its
  details screen and start it again.
- **Asphalt 8** draws 30 frames a second. Its details screen has a **60 fps**
  switch, off by default: smoother, but races run about 5% slower than real
  time and the phone may get warmer.
- **Plants vs. Zombies 2** and **Epic Citadel** cannot download their game files
  anymore. Add the `.obb` data file together with the APK.
- **Angry Birds Go** 1.0.1 stops at "Download failed" when it is online: a
  file it downloads arrives empty. Add the `.obb` data file and turn on
  **Play offline**.
- **Netflix** says it cannot reach its service, then closes. We do not know why
  yet.
- **Soul Knight** closes the first time you start it, also with the root module.
  An add-on inside the game looks for a file it has not unpacked yet. Start it
  again and it works.
- **ShootAR**: the game plays, but the camera picture behind it is black.
- **VLC** stays black for about 2 minutes before its very first video, while it
  makes a list of the phone's fonts. Leave it open. Later videos start at once.
- A crash in a game's native code closes the game, but no crash notice or
  report shows up yet. Java crashes do get one.
- Games that can play without Google get the standard Google Play services box
  closed and an honest "no Google" answer. Google sign-in and buying do not
  work. Throwback32 does not fake Google Play; apps such as YouTube still stop
  at their box.
- A game's first start is slower than the next ones. After you add a game,
  Throwback32 gets it ready for that start while the app stays open, fastest
  while you stay on its library screen. It waits when the battery is low, the
  phone is hot or less than 1 GB is free, and goes on the next time you open it.
  You can play at any moment.
- Saved translations (they make a game's next start faster) can take up to
  256 MB per game, plus a file of up to 128 MB that saves memory. The game's
  page shows the size and can clear them. All games together stay under 1 GB:
  the least recently played game's go first.

## Install

1. Download the latest APK from [Releases](https://github.com/Khang5687/throwback32/releases).
2. Install it and open Throwback32.
3. Tap **Add game** and pick the 32-bit APK of your game (armeabi-v7a). Then
   tap **Play**.

Needs Android 12 or newer on an arm64 phone. Games that need Google Play
services may not work.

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

When a game crashes, Throwback32 keeps a crash report and shows a
notification. Tap it to see the report. You see everything in it before it
leaves your phone, and you can add what you were doing. Then:

- Tap **Send report**. It goes to the project's report list, with no
  personal files or account info. You get a report ID.
- Or tap **Open GitHub issue**. Your browser opens a new issue with the report
  filled in.
- Or tap **Share** to send the report another way.

Crash reports can be set to ask each time, send on their own, or off, in
Settings.

Each game page also has **Does this game work?**: pick Works, Partly or
Doesn't work. The answers (never your note) show up on the public
[game list](https://throwback32.netlify.app/works/). Each install counts once
per game version: the app sends a random number it made itself (never a
device ID), and a new answer replaces your old one.

With Partly and Doesn't work you can tick **Add the log**. It is off until you
tick it. It sends the last lines Throwback32 and the game wrote during that
game's last run (500 at most), without account names, e-mail addresses, phone
numbers or the names of your own files. Tap **Read the log** to see every line
first. The log is never on the public list.

You can also [open an issue](https://github.com/Khang5687/throwback32/issues/new/choose)
yourself.

Security problems: see [SECURITY.md](SECURITY.md).

## Build from source

You need JDK 21, the Android SDK with NDK 29.0.13113456 and CMake 3.31.6, and
Python 3.8+. The versions are pinned in `app/build.gradle.kts`.

```bash
git clone https://github.com/Khang5687/throwback32.git
cd throwback32
git submodule update --init
./gradlew :app:assembleRelease
```

The APK is written to `app/build/outputs/apk/release/app-release.apk`.

The self-test suites are cross-compiled and run on the phone:

```bash
export ANDROID_NDK_ROOT=<sdk>/ndk/29.0.13113456
export ARMBAT_NINJA=<sdk>/cmake/3.31.6/bin/ninja
cmake --preset arm64
cmake --build --preset arm64
```

How the container works, where it keeps files, the repository layout and where
its parts come from: [DEVELOPING.md](DEVELOPING.md).

See [CONTRIBUTING.md](CONTRIBUTING.md) before you send a pull request.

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
- Thanks to [ZettaBridge](https://github.com/ZailoxTT/ZettaBridge) by
  ZailoxTT for showing this can be done.

[English](README.md) · [中文](README.zh.md)
