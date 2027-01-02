# Developing Throwback32

Notes for people working on the code: how the container works, where it keeps
files, how to build it and where its parts come from. Most of this text is the
armbat README that Throwback32 started from; the user-facing README is
[README.md](README.md).

## How it works

- **One flat 4 GiB arena.** A guest address is a 32-bit offset into it, so
  fastmem works without translating pointers.
- **Real bionic userland.** The guest is not run against a re-implementation of
  libc: `runtime/sysroot` carries the linker, libc, libm, libdl and libstdc++
  from an official `armeabi-v7a` system image, and the container boots them.
- **Syscalls** go through `SVC #0`, Linux ARM EABI, dispatch by `r7`.
- **HLE only where the platform cannot be reused:** JNI, `AAssetManager`, EGL and
  GLES (forwarded to the host driver), `liblog`, `ANativeWindow`, OpenSLES.
  Guest libraries importing them get trampolines that trap into the container by
  symbol name.
- **Input** is a `MotionEvent` pass-through: the decor view is scaled to the
  guest surface, and the framework translates window to guest pixels per pointer,
  keeping id, action index, pressure and time.
- **ELF32 loader** handles segments, `DT_NEEDED`, `dlopen`/`dlsym`, ARM
  relocations (`R_ARM_RELATIVE`, `ABS32`, `GLOB_DAT`, `JUMP_SLOT`, `PREL31`) and
  `DT_INIT_ARRAY`.

The single real acceptance test is Minecraft 1.2.0.81 (`com.mojang.minecraftpe`):
menu, world creation and loading, rendering, playable frame rate, multitouch. The
synthetic suites under `tests/` are a development aid, not proof.

## Screenshots

|                     N.O.V.A. 3                     |                      The Sims 3                      |
|:--------------------------------------------------:|:----------------------------------------------------:|
| ![N.O.V.A. 3](screenshots/nova3.jpg)               | ![The Sims 3](screenshots/sims3.jpg)                 |

|                     Subway Surfers                     |                     Minecraft                      |
|:------------------------------------------------------:|:--------------------------------------------------:|
| ![Subway Surfers](screenshots/subway.jpg)              | ![Minecraft](screenshots/minecraft.jpg)            |

## Device requirements

- Android 12 (API 31) or newer on `arm64-v8a`. The device may have no 32-bit ABI
  at all; that is the case the container exists for.
- A GPU whose driver exposes EGL and GLES 2.0 or newer; rendering is forwarded to
  the host driver.
- "All files access" granted to the app: the library, a game's data and its
  expansion files live under shared storage.
- Only 32-bit ARMv7 (`armeabi-v7a`) archives are supported. For now.
- 4 KB and 16 KB kernels. The guest always sees 4 KB pages. On a 16 KB kernel a
  single 4 KB guard page beside used memory does not fault, and a shared file
  map that starts on a 4 KB border is a private copy; both are logged
  (`memory: ...`).

The `device:` lines at the start of a log name the phone's page size, thread id
limit, cores and memory tagging.

## Behaviour worth knowing

- **Newer Android calls.** A call newer than Android 7 that the container only
  refuses is exported under a hidden name and reached by strong imports alone
  (`src/kernel/refused_imports.cpp`). `dlsym`, `dlopen` and weak imports must
  keep finding nothing: apps ask that way first and then take their path for an
  older phone. `tools/check_api_coverage.py --strict` fails when a public name
  has no answer.
- **Android 4's private media libraries.** Adobe AIR of 2012-2014 links
  `libstagefright`, `libutils` and `libui` by name. `runtime/guest/oldmedia.cpp`
  stands in for the part it uses, by the same hidden names; it has no decoder,
  so AIR decodes video itself. `libssl` and `libcrypto` are not carried: a phone
  without 32-bit system libraries cannot load a game that links them.
- **Sound files in OpenSL ES.** A player whose source is a file or a descriptor
  is the platform's own player of that file (`guest_opensles.cpp`), also inside
  the archive. A source on the web, and a file decoded into the game's own
  buffers, are not built.
- **A refused microphone.** A game made before Android 6 (target below 23) reads
  silence when the player says no, as on a phone (`GuestMicrophone`). Only Java's
  `AudioRecord`; `MediaRecorder` and AAudio inputs get the phone's error.
- **A silent recorder in OpenSL ES.** An OpenSL ES audio recorder gets buffers
  of zeros at the pace of the format it asked for, whatever the microphone
  permission says: the microphone is never opened.
- **Long play.** Java strings and arrays reach the game as copies in a data area
  of 14 MB. When a game never gives them back, the area grows into the game's
  own memory (`HleRegistry::GrowData`), as the heap of a phone does; until 0.1.9
  the game died there after 10 hours. Log line, once: `hle data area is full and
  grows: N blocks live, most in <count>x<size>`. An OpenSL ES object answers one
  pointer per interface, as on a phone; every ask used to take 16 bytes more.
- **Textures and shaders.** PVRTC, ATC and S3TC textures are decoded to RGBA8
  when the GPU lacks the format (`gles: <format> is not in this GPU, decoded
  ...`). `debug.armbat.gltex` (`all`, or any of `pvrtc`, `atc`, `s3tc`) also
  lists those formats to the game. ES 1.00 shaders with a uniform start value or
  a late `#extension` are repaired (`gles: shader N repaired`); the start value
  is set after the link. A guest that asks for an ES 3.1 or 3.2 context is
  refused, because the container reports 3.0.
- **A live game behind the library.** One process holds one game. The
  Throwback32 icon shows the library over a game that is alive; the game gets
  `onPause` and `onStop`, its views stay in the window but are told they are
  hidden, and a tap on its tile resumes it (`GuestPresence`, log line
  `launch: resumed <package> in N ms`). Another game ends the first one and
  starts in a new process through `RestartActivity`.
- **Unity 4 and a removed picture.** Unity 4 takes its view out of the window on
  a pause and does not tell Android's `SurfaceView`, so that its render thread
  lives on. A "first picture is drawn" still on its way then crashed the game
  (Eyes 2.0, when an advert opened). `GuestSurfaces` tells `SurfaceView`, in the
  app and the root module; log line `surface: <view> left the window without
  telling SurfaceView, told it`. The render thread is not touched.
- **An engine that missed its window.** When no EGL window surface was made in
  the 1.5, 4 and 10 seconds after a surface changed, the game hears of it again
  (`GuestSurfaces`). Only a game with ARM libraries: one without draws from
  Java, which the count does not see, and may build its picture anew each time.
- **Touches.** The picture is enlarged to the panel, so each touch is built anew
  in the game's pixels (`GuestFrame.inGame`): place, `getRawX`, finger size and
  history. `getRawX` equals `getX`, as in a window that fills the screen.
  Android's own `MotionEvent.transform` leaves `getRawX` in the panel's pixels,
  2.25 times too large for a 480 picture on a 1080 panel; Talking Larry took a
  still finger for a stroke. App only: the root module does not enlarge. Not
  covered: a full-screen dialog of the game's own (`GuestWindows`).
- **Keyboard in landscape.** Android's keyboard fills the screen with a text
  page of its own unless the text field forbids it. `GuestWindows.keepInlineIme`
  forbids it for every text field of the game that gets the focus, in its
  activity, dialogs and popups. Not covered: a view of the game's own that is no
  `TextView`. Check: Minecraft PE 1.1.4 in landscape, open the chat, type, close
  the keyboard with Back; the world stays visible all the time and the game
  answers after it.
- **No Google services.** The push library inside some games crashes without
  them, where it promises an `IOException` (Kendall & Kylie). `GuestDex` sends
  `GoogleCloudMessaging.register` to `GuestPush`, which gives that answer; log
  line `push: no Google services here`. App only: with the root module the phone
  has its own Google services. A game that renames the library's classes is not
  covered.
- **Splash screen theme.** An app may tell Android which theme its next splash
  screen gets (`SplashScreen.setSplashScreenTheme`). Android looks the theme up
  in the activity it knows, which is ours, and threw in the app's `onCreate`
  (ZArchiver 1.0.10). `GuestDex` sends the call to `GuestSplash`, which leaves
  it out: a guest never starts from an icon of its own. App only; with the root
  module the app has its own package.
- **Local games.** If Android refuses the Wi-Fi multicast lock, the game starts without it and may not find other players on the network.
- **Google's box.** A game whose own copy of Google's "no Play Store" box cannot be built (Angry Birds Go 2.9.1) hears that it was cancelled, and starts.
- **Closing screens.** `finishAffinity()` closes the guest screen that asked and those below it, not the library.
- **Crash reports.** The English review and shared report say `1 line` and `Last 1 line` for a single line.
- **Background.** An app whose last screen closes ends after half a second,
  unless one of its services is in the foreground. Then the library shows and
  the app runs on, until 60 seconds after its last foreground service stops.
  The log lines start with `guest background:`.
- **Closing a game.** The last screen's `onPause`, `onStop`, `onDestroy` and the
  end each come in a message of their own, under a black screen with a ring
  (`ClosingScreen`): the phone answers touches while the game saves, and the
  player does not tap a picture that is dead. `LastSteps.finish` runs the rest
  at once when something else ends the game first.
- **A hung game that is swiped away.** Android does not end an app with a
  service in the foreground then; it calls the service's `onTaskRemoved`, which
  a game that holds the main thread never lets run, and 20 seconds later the
  player reads "not responding". `SwipedGame` watches from a thread of its own
  and ends the process when the main thread is silent and our task is gone from
  the recent apps. Log line: `main thread: the player swiped the game away`.
- **One theme per screen.** Every screen of a guest starts from Android's
  default theme and its own style (`GuestContext.themeFor`), with nothing of
  the screen before.
- **Receivers.** A receiver the guest registers gets the guest's context, as on
  a phone, not our activity (`GuestContext.receivers`).
- **Unpacked libraries.** `code_cache/armbat/app-libs` keeps the last game's
  libraries and `app-libs.stamps` says what each was made from. Delete the
  stamps to force a fresh unpack. A start removes what an earlier game left
  (`startup: N libraries of an earlier game removed`), because the guest's
  linker looks there before the system's folder. Before that, FIFA Mobile's
  empty `libstdc++.so` stayed behind, and Frontline Commando, started after it,
  died in its first `operator new`. One folder for all games is safe only while
  one game is alive, so a start first ends the slot processes an earlier game
  left (`SavedTranslations.stopGameProcesses`).
- **Rules by target SDK.** Android gives some of its own classes the app's
  target when it starts an app, and in the app that is ours. `MatchVmTargetSdk`
  gives them the game's (`kTargetRules`: Canvas and the other graphics classes,
  `Message`, `SparseArray` and its relatives). Log line
  `launch: platform rules of the archive's target N: graphics messages arrays`.
  With the root module Android does it itself. Check: Frozen Bubble 3.16, tap
  Arcade, a level starts (`Canvas.clipRect` with `REPLACE`). Still ours: the
  flags of `View` and `ImageView`, the executor of `AsyncTask` (target 12 or
  lower) and network on the main thread (target 10 or lower).

## Permissions

An imported archive is never installed, so its manifest does not belong to any
installed package. The guest runs under the container's package name and asks the
platform about itself, and the answer comes from the container's own manifest.
That is why the manifest declares the union of what ARMv7-era archives ask for:
network, phone state, location, camera, microphone, Wi-Fi, Bluetooth, storage and
the rest. A permission the container does not declare cannot be granted to a
guest at all.

Nothing is asked at startup. Before a guest leaves the launcher, the container
intersects the archive's permissions with its own, drops the ones it already
holds, and requests the dangerous remainder in one dialog. The guest cannot ask
for itself: a permission dialog belongs to a real activity and a real
`ActivityThread`, so a guest waiting for one would wait forever. Afterwards the
guest's own `checkPermission` calls see the platform's answer.

Each game asks for each permission at most twice (`PermissionBoxes`), also when
the player closes the box with Back, which Android does not count. Closing the
first box of several counts for all of them. Adding the game anew starts the
count again.

Only the intersection goes into the request. The framework refuses a batch that
contains a name the package does not declare, and refuses the whole batch with
it, so a camera permission the container never declared would silently deny the
phone-state request next to it. Names outside the intersection are logged once
and stay denied, exactly as for a package that never declared them.

Storage is the exception. `READ`/`WRITE_EXTERNAL_STORAGE` are capped by target SDK
on current releases and are answered "denied" to every application, which stops
an old archive at its own permission screen. The container needs all files access
anyway, because the library, a game's data and its expansion files live on shared
storage, so the guest is answered from that grant and the two legacy names are
not requested at all.

## App updates

A release build asks GitHub for the newest release once a day when it opens and
offers it on a card (`Updates`). `SelfUpdate` also installs it without a tap: a
daily job, on from the start, with its own switch in Settings. "Check for
updates" off turns both off. A nightly and a build under another package name
never install themselves.

All of this must hold, in this order, and from "newer" on it is asked again
right before the file is handed to Android (`UpdateRules`, `UpdateRun`):

1. The phone is idle, on Wi-Fi that is not metered, and not low on battery.
   Android starts the job only then.
2. The release on the page is newer than the installed app, GitHub gives a
   sha256 for its `.apk`, and the file is on our own release page.
3. It has been out for 24 hours, by GitHub's clock. A file put in the place of
   another one starts its own 24 hours.
4. The same version was not tried within the last day, and not three times.
5. Both switches are on, and the player allowed the app to install apps.
6. No game starts, runs or waits, nothing is being imported and the app is not
   on screen. The main process is asked (`GuestProviderBroker.busy`).
7. The file has the published size and sha256, and is this package, with the
   version code in its name and the installed app's signing key. Asked once.

When something is missing, the next try is a day later. When Android asks the
player or refuses, the session is dropped and home offers the version by a tap,
as it does three days after a release that has not installed itself. Xiaomi's
HyperOS has refused such installs to another app (sofianeelhor/PKForge#25).

The job runs in the `:report` process. Its log line is in logcat only, tag
`Armbat`: `self-update: <what came of it>`.

### Pull a bad app release

Within 24 hours of its publishing no phone has installed it by itself. Mark it
as a pre-release:

```bash
gh release edit v0.1.10 --prerelease
```

`releases/latest` then names the release before it, so no phone offers or
installs the bad one any more, except from a card it already shows (for a day at
most). Do not delete the page: the module's `update.json` may point at the zip on
it. A phone that already has the bad version only moves to a higher
`versionCode`, so the fix needs a new release, which waits its own 24 hours.

### Check it on a phone

Two debug builds under a package name of their own, and a release page on your
computer:

1. Build the old one and install it:

   ```bash
   ./gradlew :app:assembleDebug -Ptb32.buildTag=upd \
     -Ptb32.releaseApplicationId=dev.armbat.debug.upd \
     -Ptb32.updatesPage=http://127.0.0.1:8099
   adb install app/build/outputs/apk/debug/app-debug.apk
   ```

2. Raise `versionCode` to 11 and `versionName` to 0.1.10 in
   `app/build.gradle.kts`, build again with the same options, and put the APK in
   an empty folder as `armbat-0.1.10-11.apk`. Undo the two numbers.
3. In that folder, write the page and serve it. `date -d '2 days ago'` is what
   lets it install; use `'1 hour ago'` for a release that is too new.

   ```bash
   apk=armbat-0.1.10-11.apk
   printf '{"tag_name":"v0.1.10","published_at":"%s","assets":[{"name":"%s","size":%s,"digest":"sha256:%s","browser_download_url":"http://127.0.0.1:8099/%s"}]}' \
     "$(date -u -d '2 days ago' +%FT%TZ)" $apk $(stat -c %s $apk) $(sha256sum $apk | cut -d' ' -f1) $apk > latest
   python3 -m http.server 8099
   ```

4. `adb reverse tcp:8099 tcp:8099`, then `adb logcat -s Armbat`.
5. Open the app, Settings: "Install updates automatically" is on and says it is
   not allowed yet. Tap it, allow it in Android, come back. Go to the phone's
   home screen and turn the screen off.
6. Run the job: `adb shell cmd jobscheduler run -f dev.armbat.debug.upd 1413624626`.

You should see `self-update: 0.1.10 handed to Android`, no question on the phone,
and `versionCode=11` in `adb shell dumpsys package dev.armbat.debug.upd`. The next
time the app opens it says "Updated to 0.1.10-upd" once.

The other ways, each with the old build installed again (`adb install -r -d`):

| Change | Log line |
| --- | --- |
| A game is open, or left with the home button | `not now: the app is in use` or `a game is open` |
| `'1 hour ago'` in the page | `not now: out for less than a day` |
| Delete `latest` after the download started | `failed: java.io.IOException: HTTP 404` |
| The new APK signed with another key | `not now: the file is refused: it is signed with another key` |
| Wi-Fi off | `not now: no Wi-Fi` |
| Another app is its update owner, or the maker's Android asks | `Android answers -1`, then the card on home |

## Fix notices

A player who ticks "Tell me when this game is fixed" (after a crash report, or
after Partly or Doesn't work) is told by the app, without an account and without
Google services. Everyone else who has a fixed game sees "Got a fix in 0.1.9" on
its row and page until the line is closed or the game was played with the fix.

The list is `fixes.json` in the repository root. The app does not read it there:
it downloads the copy attached to the pre-release with the tag `fixes`
(`FixCheck.PUBLISHED`; a pre-release, so "latest" never points at it). Format 1:

```json
{
  "format": 1,
  "fixes": [
    {
      "package": "com.eyesthegame.eyes",
      "versions": ["2.0"],
      "app": { "code": 10, "name": "0.1.9" },
      "module": { "code": 9, "name": "0.2.7" },
      "tip": { "en": "Short plain text", "ru": "..." }
    }
  ]
}
```

- `package`: the game. `versions`: its version names the fix is about; leave it
  out for all.
- `app`, `module`: the first version of the app, or of the root module, that has
  the fix (`code` is the version code). One of the two or both.
- `tip`: optional, at most 200 characters a language (`en`, `es`, `hi`, `ru`,
  `zh`); a missing language shows English.
- The file is at most 64 KB and 500 entries. Anything wrong in it and the app
  keeps the list it had. An app that does not know a later `format` does the
  same.

Publish a fix: add the entry, run `python3 tools/check_fixes.py`, commit, then
upload the file to the `fixes` release. It may be there before the app release:
the app says nothing about a version that is neither installed nor offered. Add
only what was seen to work on a phone. Keep old entries: a player may update
months later.

GitHub's download count of the file is a rough number of phones a day. A new
upload starts that count at 0, so read it first:

```bash
gh api repos/Khang5687/throwback32/releases/tags/fixes --jq '.assets[].download_count'
gh release upload fixes fixes.json --clobber
```

The first time, make the release:

```bash
gh release create fixes fixes.json --prerelease --title "List of fixed games" \
  --notes "The app downloads this file once a day. See DEVELOPING.md, Fix notices."
```

On the phone: a job in `:report` (`FixCheck`), once a day on any network, fetches
the whole file and compares it there, so no game name and no ID is sent. Once
GitHub has answered with the file, the phone does not ask again that day (UTC),
and the request carries no header of the app's own; keep both, or the count is
wrong. With "Check for updates" off it runs only while a ticked box waits. A notice is posted
once a game and fix, and only for a fix newer than what the game failed with.
Without the notification permission home shows a line instead. Reports sent
before the box existed get that line once. A debug build built with
`-Ptb32.updatesPage=<page>` reads `<page>/fixes.json`. The log tag is `Armbat`:
`fix check: <what came of it>`; run the job now with
`adb shell cmd jobscheduler run -f <package> 1413624627`.

## Where files live

The container keeps everything under one folder on shared storage: `armbat` in
the root of the user storage, `/sdcard/armbat` on most devices. A private app
directory would not do, because imported APKs, saves and expansion files have to
be reachable from a file manager. The same folder is what the guest sees as its
own `/sdcard`.

```
/sdcard/armbat/
  logs/                            runtime and guest log files
  <package>-<version>.apk          imported archives
  Android/data/<package>/
    files/                         Context.getExternalFilesDir()
    cache/                         Context.getExternalCacheDir()
  Android/obb/<package>/           expansion files, main.*.obb and patch.*.obb
  Android/private/<package>/       what a device keeps in /data/data/<package>
    files/                         Context.getFilesDir()
    cache/                         Context.getCacheDir()
    databases/                     SQLite databases
    shared_prefs/                  SharedPreferences
```

Up to version 0.1.8 a game's private folders were in `Android/data/<package>/`
itself, and its external ones in `external/files/` and `external/cache/` below
it. A game that builds the path of its external folder by hand, as many old ones
do, got its private one, and some delete that folder. A game that has a file
below `Android/data/<package>/` when the app first looks for it keeps that layout
for good, so no save moves. `GuestStorage.isApart` decides it and writes the
answer beside the private folders, as a file `<package>-apart` or
`<package>-together`. "Apart" stays open, and its file empty, until the game has
its first private file: when `shared_prefs/`, `databases/` or `external/` with a
file in it shows up below `Android/data/<package>/` before that, a player copied
an earlier version's saves in after he added the game, and it becomes "together".
A backup needs all of `Android/`, that file too.

An imported archive is stored as `<packageName>-<versionName>.apk`, for example
`com.mojang.minecraftpe-1.2.0.81.apk`, and the splits of a split install next to
it in `<packageName>-<versionName>.splits/`, each named after its split. An
import takes plain APKs, a base with its splits, `.apks`, `.xapk` and `.apkm`
archives, a zip with an APK, `Android/obb/<package>/` and
`Android/data/<package>/`, and loose `.obb` files (`GameImport`). Files below
`Android/data/<package>/` go to the game's external folder; a file that is there
already stays, so an import never replaces a save, and `shared_prefs/`,
`databases/` and `external/` in the zip are left out. It is written to the hidden folder `.incoming-set/` first and
renamed into place, and each rename is written down before it is made, so an
import that fails, is cancelled or is cut off changes nothing. Importing another
version of the same package replaces the previous one. An APK copied into the
folder by hand is picked up as well.

An import that picks nothing but plain APK files which the container can open by
their path adds the game by reference (`GameLinks`): the game is in the library
and starts from the picked files at once, through links in the app's private
`files/linked/`, while a thread copies them to `.incoming-copy/`, checks every
entry's CRC, renames the copy into place and moves the links to it. The game
keeps the path of its link from then on. That path is `/data/data/<app>/...`, not
Android's `/data/user/0/<app>/...`, which goes through a link: an Apportable game
resolves its path and then no longer knows its own APK.
`files/linked/<package>.json` says what
is still to be copied; it goes when the copy is in, so a copy that is cut off
starts again with the app. The picked files are only read. One that is gone,
changed or damaged before the copy is in place is named as such on the game's
row, and nothing of it stays in the folder. The log has the time of each step
(`import times:`).

Data can be put in place before the first launch: these directories are created
when the archive is imported, and again whenever the guest asks for one. An obb
only has to be copied into `Android/obb/<package>/` or picked with Add game, a
save into the game's `files/` folder. Do it after the import: files that are in
`Android/data/<package>/` before it give the game the old layout.

Without "all files access" the folder cannot be read and the library stays empty
until the grant is given.

Debug builds also accept a folder that needs no grant: if
`/sdcard/Android/data/dev.armbat.debug/files/armbat` exists and all files access
is not granted, the whole tree above lives there instead. The app has to create
it itself: starting it with `am start -n dev.armbat.debug/dev.armbat.MainActivity
-e import <apk path> -e launch <package>` makes the folder, imports the archive
and starts it. Debug builds also log to
`/sdcard/Android/data/dev.armbat.debug/files/logs` (the app's log plus its own
logcat). Uninstalling the app removes both. `tools/phone/selftest.sh` uses this.
`tools/phone/app-sweep.sh` imports and runs a folder of APK sets this way, one
app after another (90 s each, safe first-run taps only), and writes one CSV row
per app; `tools/phone/app-sweep-summary.py` turns the CSV into a table.

### Saved translations

The JIT keeps the blocks it translates in one file per game, and the next launch
loads a block from there instead of translating it again. The file is
`translations/<package>-f<n>l<n>n<n>c<n>.tb32code` in the code cache of the
process that runs the game: `/data/user/0/<app>/code_cache/` for the container,
the game's own `/data/user/0/<package>/code_cache/` under the root module. The
four digits are the JIT settings the blocks were made with. Android empties
`code_cache` when the app is updated. The file header holds a key made from the
runtime library's GNU build id and Dynarmic's optimisation flags: another build
or other flags start the file over.
Each block carries a hash of the guest code it came from and is loaded only
when the code at its address hashes the same, so each library
file has a guest address of its own (`SetGuestLibraryPlaces`).

File format (version 3, `common/saved_code.cpp`): a 32-byte header (magic,
format version, key), then regions, appended. A region holds about 64 KB of
blocks, compressed as a whole with LZ4 (`third_party/lz4`). Before them stand a
24-byte head and a table with 12 bytes per block: its descriptor, its place in
the region and how much guest code it covers. One crc32 covers head and table
and is checked when the file is opened; another covers the blocks and is
checked when the region is unpacked. A damaged region costs its own blocks; a
damaged head ends the file there. A block's bytes are the ones the shared store
uses (`common/packed_block.h`), so a JIT copies it from the unpacked region
straight into its code cache. Words the JIT links again are saved as 0. A
thread (`tb32-saved`) unpacks the regions in file order, at most 16 MB ahead of
the game; a JIT that needs one sooner unpacks it itself. A region that fills
slowly is written after 1 s, a tiny one after 10 s, so a killed game loses only
the last blocks. A file of another format version or key is started over.

Limits: a file stops growing at 256 MB, a game's code image (same folder and
suffix) at 128 MB, and all games' files together stay under 1 GB, least recently played dropped first (a file's time is set when
its game opens it; a file a running game holds stays).
- Container: every game's file sits in the app's own folder. When a game
  starts, the runtime deletes other games' files there until they and a full
  file of this game fit in 1 GB.
- Root module: each game's file is in that game's own code cache, so a game
  can't see the others. `module/ksu/savedtrim.sh` trims across them: the
  crash watcher (`crashwatch.sh`) runs it in the background once at its
  start and after each exit of one of our processes. It touches only
  `/data/user/*/*/code_cache/translations/*.tb32code`, skips a file whose
  game runs (`pidof`) or that a runtime holds (`flock -n`), and runs one at
  a time (guard directory `savedtrim.run` in the module's state folder).
  Fake-phone tests: `module/tools/fakeenv-test.sh` (`savedtrim`,
  `crashwatch-trim`).

One process uses a file at a time (`flock`); a second
process of the same app runs without one. A file that can't be opened or
written means no saved translations, nothing else. The switch
`debug.armbat.savedcode` (in the container a file in the switch folder, see
`tools/phone/launchbench.sh`; under the root module the system property of
that name, or a file in the game's own
`files/throwback32/switches`):
`0` turns it off, `verify` loads nothing and compares each fresh translation
with its saved copy (`saved_verify_mismatch` in the `bench:` line must stay 0;
the first 12 mismatches are logged as `saved verify mismatch:` lines). The
Dynarmic side is `patches/dynarmic/0029-arm64-saved-translations.patch`,
`0030-saved-translations-one-process-per-file.patch`,
`0031-saved-translations-smaller-records.patch` and
`0040-saved-and-shared-blocks-as-one-piece-of-memory.patch`.

`debug.armbat.jitoff` is a hex mask of JIT code-quality switches to leave out:
`40` HostFlags, `80` BlockExits, `100` PinRegisters, `200` PinVectors, `400`
VectorMemory, `800` FpcrRuns, `1000` ShiftedOperands, `2000` PinLowVectors,
`4000` PinSingles. The last two are two ways to keep q0 to q7: as whole Q
registers, or s0 to s15 one by one. PinSingles goes first when both are on, so
`0` has s0 to s15 one by one, `4000` whole Q registers and `6000` neither.
Unset is `0`: all on.

## Build requirements

JDK 21, Android SDK with NDK 29.0.13113456 and CMake 3.31.6, Python 3.8+. NDK and
build-tools versions are pinned in `app/build.gradle.kts`; Gradle finds them
through the SDK.

## Build

Submodules are required: Dynarmic (a fork), Boost and the guest bionic sysroot.

```bash
git clone https://github.com/Khang5687/throwback32.git
cd throwback32
git submodule update --init

./gradlew :app:assembleRelease
```

The APK is written to `app/build/outputs/apk/release/app-release.apk`. Set
`versionCode`/`versionName` in `app/build.gradle.kts`; the runtime reports the
same number in its first log line, there is no second copy in C++.

### CLI build

The self-test suites are cross-compiled and meant to run on the device:

```bash
export ANDROID_NDK_ROOT=<sdk>/ndk/29.0.13113456
export ARMBAT_NINJA=<sdk>/cmake/3.31.6/bin/ninja
cmake --preset arm64
cmake --build --preset arm64
```

The binaries land in `build/arm64/tests/`. The suites and their fixtures (guest
libraries, test APKs, libc++) are not part of the APK build. To get the in-app
`Native.runSelfTest` entry point, configure with `-DARMBAT_SELFTEST_IN_APK=ON`.

### Tests without a phone

`tools/host/run-tests.sh` runs the headless tests on a Linux machine, under
sanitizers or at full speed (`tools/host/README.md`). On GitHub,
`.github/workflows/host-tests.yml` runs them on x86-64, and
`.github/workflows/arm64.yml` runs them, the A32 difftest and the CPU speed
tests on real 64-bit ARM machines.

The root module has two ways to its second zygote: OnePlus's init service, or
its own (`module/ksu/own.sh`, `module/design.md`, "Other phones").
`module/tools/fakeenv-test.sh` covers both and needs `cc` with a static libc;
`TB32_FAKE_ONLY='own-*'` runs only the second. Run it with `--ref <commit>`
after any change to `module/ksu`: what happens on a OnePlus must stay the same.

## Tested settings

A game we tested starts with its best settings by itself. The list is
`TestedGames.kt`: package, version codes, settings. `TestedSettings.kt` has the
rules: the player's own choice wins, then a setting that was too slow on this
phone stays off, then the list, then the default. The page shows "Tested
setting" on a switch that the list turned on.

To add a game:

1. Test it on a phone with the setting on, as a player would. No test, no entry.
   Write what you saw, the fps and the date as a comment on the entry.
2. Take the version code from the APK: `aapt2 dump badging game.apk`. Name only
   versions you tested.
3. `SIXTY_FPS` and `SHARP` are heavy. Give them only to a game that holds 60 fps
   with them: `SlowGame.java` turns them off on a phone that stays under 48.
   Only a phone that `FastPhone` calls fast gets them. `SHARP` does nothing for
   a game with a targetSdk of 23 or more.
4. `OFFLINE` needs `files`: what proves that all the game's data is there, so
   that a download is never cut off. For an `.obb` game that is the `.obb`. For a
   game that downloads by itself, find what it writes last, not the files it
   fills. No `files` means the APK holds everything.
5. `oldUnityCache` is for a Unity game whose data only exists as an old copy.
   Unity deletes a folder of `files/UnityCache/Shared/` that was not used for 150
   days, by the date in line 2 of its `__info`. `UnityCache.kt` puts today there
   before the game starts, when the date is more than 100 days old. The log says
   `unity cache: <package>: <folder>: last use <old> -> <new>`, or why it left the
   file as it is. In root mode this does not happen.
6. Run `./gradlew :app:testDebugUnitTest --tests '*TestedSettingsTest'`.

A run's log says what was on and who decided:
`settings: <package>: sharp on (tested setting), offline off (picked by the player)`.

With the root module, `RootTested` writes the same list into the module when the
app is opened (`module/README.md`). The module has no "Sharp picture".

## Repository layout

```
app/                  Kotlin/Compose UI and the launcher that owns the window,
                      EGL surface, input and orientation
platform/             android.app.NativeActivity compiled and dexed for the guest
runtime/
  include/armbat/     public headers: arena, A32Machine, loader, reports
  src/bionic/         start-up stack and the kuser helper page
  src/cpu/            arena and the Dynarmic wrapper
  src/heap/           guest malloc/free/calloc/realloc
  src/hle/            host implementations of platform imports
  src/kernel/         Linux ARM syscalls and guest memory
  src/loader/         ELF32: segments, dynamic section, relocations, dlopen
  src/jni/            JNI bridge and the Java-facing entry points
  src/runtime/        container, threads, watchdog, crash handler
  src/selftest/       JIT and loader suites
  sysroot/            bionic-sysroot submodule: guest linker, libc, libm, ...
tests/guest/          ARMv7 test program, native test libraries, baseline
tools/                generators, log analysis, APK packaging
third_party/          dynarmic and boost submodules
```

## Dynarmic fork

The JIT fixes (FPSR at run boundaries, whole-register `VLD1`/`VST1`, `VADDHN`,
and others) live as commits in `https://github.com/dima-xd/dynarmic`, pulled in as
the `third_party/dynarmic` submodule.

## Guest sysroot provenance

`runtime/sysroot` is not built by Armbat. It is a submodule pinned to a commit of
`dima-xd/bionic-sysroot`, which holds `linker`, `libc`, `libm`, `libdl`, `libc++`,
`libstdc++` and `libz` copied byte for byte out of the official Android 7.0
`armeabi-v7a` system image `system-images;android-24;default;armeabi-v7a`
(package `armeabi-v7a-24_r07.zip`, SHA-1
`3454546b4eed2d6c3dd06d47757d6da9f4176033`). The reproduction script lives at
`runtime/sysroot/tools/fetch-sysroot.ps1`; it verifies that archive and extracts
the files with `debugfs`. `runtime/sysroot/CHECKSUMS.txt` pins every extracted
file. All of it is AOSP bionic under Apache-2.0; see `NOTICE`.

Building these libraries from AOSP sources for `armeabi-v7a` API 24 is the
planned next step. Until then the pinned official image is the source of truth,
and no binary in this repository comes from anywhere else.

## Bundled components

Bundled components keep their own terms: Dynarmic is 0BSD, Boost comes from
`Vita3K/ext-boost` (BSL-1.0), and `runtime/sysroot` is AOSP bionic (Apache-2.0),
copied byte for byte from the Android 7.0 `armeabi-v7a` system image. All
submodules are pinned to commits; `NOTICE` lists them. The licence of the whole
work is in [LICENSING.md](LICENSING.md).
