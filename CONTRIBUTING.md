# Contributing to Throwback32

Thanks for helping. The most useful thing most people can do is test games
and report what happens. Code is welcome too; this file covers how.

## Code of conduct

This project follows the [Contributor Covenant](CODE_OF_CONDUCT.md). Be kind
and keep to the work.

## Reports first

- A game does not work: open a [bug report](https://github.com/Khang5687/throwback32/issues/new?template=bug_report.yml).
  Add the report ID from the in-app report button if you have one.
- You tried a game and want to say how far it gets: tap **Does this game
  work?** on its page in the app, or open a
  [game report](https://github.com/Khang5687/throwback32/issues/new?template=game_report.yml).
- For anything larger than a small fix, open an issue before you write code,
  so we can agree on the approach.

## Build

You need JDK 21, the Android SDK with NDK 29.0.13113456 and CMake 3.31.6, and
Python 3.8+. The versions are pinned in `app/build.gradle.kts`.

```bash
git clone https://github.com/Khang5687/throwback32.git
cd throwback32
git submodule update --init
./gradlew :app:assembleRelease
```

The APK is written to `app/build/outputs/apk/release/app-release.apk`.

## Test

The self-test suites are cross-compiled and run on an arm64 phone:

```bash
export ANDROID_NDK_ROOT=<sdk>/ndk/29.0.13113456
export ARMBAT_NINJA=<sdk>/cmake/3.31.6/bin/ninja
cmake --preset arm64
cmake --build --preset arm64
```

The binaries land in `build/arm64/tests/`. `tools/phone/` has scripts that
drive a phone over adb: `selftest.sh` runs the in-app self-test,
`app-sweep.sh` runs a folder of games one after another and writes a CSV row
per game. Set `SERIAL` to your phone's adb serial, or attach exactly one
phone. Read the header of each script before you run it; it says what the
script changes on the phone and how to undo it.

A change to the runtime should be tried on a real phone with at least one
game it touches. Say which phone, which game and what you saw in the pull
request.

## Add a game to the test list

1. Open a [game report](https://github.com/Khang5687/throwback32/issues/new?template=game_report.yml)
   with the package name and version, and say in the notes where the APK came
   from.
2. If you have the APK set, put it in a folder named after the package (base
   APK plus any splits) and run
   `tools/phone/app-sweep.sh --apks <dir> <package>`; attach the CSV row and
   screenshots to the issue.
3. Once it plays, a pull request may add it to the right table in
   `GAMES.md` with its status and FPS.

Never attach paid APKs or APKs you may not share. Give the store name and
version instead.

## Patch style

- One change per pull request. Keep it small and focused.
- Follow the style of the code around you. Do not reformat files you did not
  otherwise change.
- Original armbat code stays Apache-2.0, but your changes to it are
  GPL-3.0-or-later. If you change an armbat file, keep its licence header and
  add the one-line "Modified for Throwback32" note if it is not there yet.
- New files are GPL-3.0-or-later (`Throwback32 file, GPL-3.0-or-later; see
  LICENSE.` as the first line).
- Do not add third-party code without saying where it is from and under which
  licence; see `LICENSING.md`.

## Commit messages

Use the same short form as the history:

```
fix(jni): recycle freed reference slots
feat(container): System.load ARMv7 library files outside the archive
```

Type (`fix`, `feat`, `docs`, `test`, `build`, `chore`), an optional scope in
brackets, then what changed, in lower case, no full stop. Add a body when the
reason is not obvious.

## AI-assisted changes

AI tools are fine, but you own what you submit. Large AI-generated pull
requests that were not built and tested on a real phone will be closed.
Understand every line you send.

## Contributor licence agreement

Every contribution is made under the [Throwback32 CLA](CLA.md). It lets the
owner offer Throwback32 under a commercial licence as well as
GPL-3.0-or-later, and promises your work also stays available as open source.
To agree, add this line to your pull request description and tick the box in
the template:

```
I have read the Throwback32 CLA (CLA.md) and I agree to it.
```

A CLA Assistant bot may be added later to collect this once per person.

## Security

Do not open public issues for security problems. See [SECURITY.md](SECURITY.md).
