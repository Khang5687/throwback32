<!-- Throwback32 file, GPL-3.0-or-later; see LICENSE. -->
# Launch bench

`soak.sh` and `msoak.sh` give fps per minute. The launch bench measures what
they do not: how long a cold start takes, how smooth the first three minutes
are, and where the time goes (JIT translation, GL shaders).

```bash
export PHONE_LOCK=/path/to/phone.lock            # the lock every phone user shares
# container mode: the game is imported into the app first (APK is optional once it is in the library)
APK=<apk folder> APP_PKG=dev.armbat.debug.a1 RUNS=3 \
  tools/phone/launchbench.sh com.azurgames.stackball 240 tools/phone/soak/com.azurgames.stackball.taps
# module mode (game installed as a normal app, root module on)
RUNS=3 module/tools/mlaunchbench.sh com.azurgames.stackball 240 tools/phone/soak/com.azurgames.stackball.taps
```

240 s is enough for most games (loading, then the 150 s window). Each run force-stops the game, waits until the
phone is cool (`COOL_C`, default battery 38 C and thermal status 0, at most
`COOL_MAX` 600 s, no lock held), then takes the lock for the run. Switches are
files, never `setprop`.

**Compare two results only with the tool**, never by hand:

```bash
tools/bench/launchbench_report.py --compare <old folder> <new folder>
```

It prints the factors only when the phone was in the same state: battery heat
within 1 C, CPU clocks within 10 %. Otherwise it says `DO NOT COMPARE` and why,
and exits with 3. A set whose own runs differ that much gets no median start time.
The reason: on one build, a warm phone started Stack Ball in 15 s and a cool one in
11 s, and that was once taken for a faster build.

**Coming back to a live game:** `launchbench.sh --resume <package> <seconds>` plays
as usual, then presses Home, waits `RESUME_AWAY` seconds and opens the game again,
`RESUMES` times. `resume_ms` runs from that command to the first new game frame on
the screen. A game that had to start again is named and left out.

Baseline set (one run per game, the five website games, the table the website
reads): run the tool once per game with `RUNS=1`, then
`tools/bench/baseline_summary.py <mode folder>` writes `summary.md` from
`<mode folder>/work/<game id>/run-1/metrics.json`. `SWITCHES="debug.armbat.vulkan"`
turns a debug switch on for a run (a file in the app's switch folder, deleted
again), as in `soak.sh`.

## What you get (result folder)

| file | what |
|---|---|
| `summary.md`, `results.csv` | one row per run and the median; column meanings are the top comment of `launchbench_report.py` |
| `<game id>.csv`, `<game id>.png` | frame times of the median-fps run: `time_s,frame_ms`, one row per frame (ids: `subway`, `hillclimb`, `stackball`, `ppsspp`, `helix`), and its graph |
| `run-N/frames.raw` | SurfaceFlinger's frame times as polled (every ~0.6 s; polls overlap and are de-duplicated) |
| `run-N/frames.csv`, `frametimes.png` | the same run's frame times and graph: ms per frame over time, 16.7 and 33.3 ms lines, fps and 1% low in the title |
| `run-N/app-logs/` or `logcat.txt` | the app log (container) or the runtime's logcat lines (module) the numbers come from |
| `run-N/run.json`, `metrics.json`, `taps.log`, `shots/end.png` | the run's facts, numbers, taps and last screen |
| `run-N/state.txt` | battery, thermal status and CPU clocks at the start, 10 s later and at the end |
| `run-N/resume-K.raw` | `--resume`: the frames after coming back, the process ids before and after |

## Where the numbers come from

- Frame times: `dumpsys SurfaceFlinger --latency <layer>` (the second column, when
  the frame reached the screen). A frame interval is kept only when one poll saw
  both frames, so a missed poll is a counted gap, never one huge frame.
- First frame and frame 600, both modes: the runtime's `gfx: first eglSwapBuffers`
  and `gfx: eglSwapBuffers 600` log lines (app log, or the module's logcat) against
  the phone clock taken in the same shell call as `am start`. A module run without
  those lines leaves the columns empty. `am start -W`'s TotalTime has its own
  column, `activity_window_ms`: it is when the activity's window first drew, long
  before the game's first frame (Stack Ball in the module: 1.8 s against 7.9 s).
  Module summaries written before this column existed hold TotalTime as
  `first_frame_ms`; run the report again on the run folder.
- Translate time and block count: the dynarmic patch
  `patches/dynarmic/0026-arm64-translation-time-counters.patch` times guest-to-IR
  plus host emit in `AddressSpace::GetOrEmit` (AArch64 backend only; summed over
  all guest threads).
- Where the blocks come from: patch `0027-arm64-translation-source-counters.patch`
  splits them into first-in-the-process (`translate_unique`), made again by
  another thread's code cache (`translate_other_cache`) and made again by the
  same cache after an invalidation (`translate_again`). Patch
  `0028-arm64-share-translated-blocks-between-jits.patch` lets a thread copy a
  block another thread already made (`shared_copied`). The switch file
  `debug.armbat.sharedcode` in the app's `files/logs/switches/` turns that off
  (`0`) or into verify mode (`verify`: no copies; every repeat translation is
  compared with the shared one, `verify_mismatch` must stay 0; the app log
  describes the first 12 as `verify mismatch:` lines, and
  `verify_guest_changed` / `verify_ir_differs` / `verify_host_differs` say
  where each began).
- Saved translations: patch `0029-arm64-saved-translations.patch` also writes
  the shared blocks to `code_cache/translations/<game>-<settings>.tb32code`
  (up to 256 MB a file; keyed on the runtime library's build id, so a new
  build starts the file over), and the next launch of the game loads a block
  from there instead of translating it when the guest code at its address
  hashes the same (`saved_loaded`; `saved_stale` when it did not). The game's
  own libraries are placed at the same guest addresses every launch for this
  (`SetGuestLibraryZone`). The switch file `debug.armbat.savedcode` turns it
  off (`0`) or into verify mode (`verify`: nothing is loaded; each fresh
  translation the file holds is compared with the saved copy,
  `saved_verify_mismatch` must stay 0, the first 12 are logged as
  `saved verify mismatch:` lines). Measure a second launch: the first one
  after an install fills the file.
- The code image: patch `0087-arm64-code-image.patch` has a running game make a
  second file beside the saved translations, `...-image.tb32code` (up to 128 MB),
  first after 60 seconds and then every 3 minutes while it still meets new code.
  Its code is already linked, and the next launch runs it in place on all
  threads: no block is loaded, copied or indexed (`image_blocks`: how many it
  holds). The guest code under a part of it is hashed when a thread first gets
  there (`image_check_ms`); `image_killed` counts blocks taken out because their
  guest code changed or an access faulted. A thread reads the file ahead, for a
  start after a reboot (`image_read_kb`, `image_read_ms`), up to a sixteenth of
  the memory that is available. `image_asked` counts blocks threads took from the
  image, `image_make_ms` is what making the next one cost (and once a week
  summing the one in use: 16 ms for 85 MB), and the report's
  `code_ms` adds up all of it and every translation timer. The switch file
  `debug.armbat.codeimage` turns it off (`0`). It needs one launch of more than a
  minute, so measure the third: the first fills the file, the second makes the
  image (or the first does, if it is played for longer).
- Translating ahead: patch `0092-arm64-translate-ahead.patch` has two threads
  make the blocks that a new block leads to, before a guest thread gets there
  (`ahead_made`, `ahead_ms`; `ahead_taken`: how many it then needed). A block is
  only used when its guest code hashes the same at that moment (`ahead_stale`
  when it did not), and only saved when it is used. A start with a code image
  makes none before 1,000 blocks were new to it (patch
  `0094-arm64-no-idle-work-beside-a-code-image.patch`). The switch file
  `debug.armbat.ahead` sets the number of threads (`0` for none; an empty file or
  `1` leaves the usual number).
- Shader time: the HLE dispatch (`runtime/src/hle/hle.cpp`) times
  `glCompileShader`, `glLinkProgram` and `glProgramBinary` (container mode only).
- Frame histogram: `eglSwapBuffers` gaps per thread (container mode only), a
  cross-check of the SurfaceFlinger numbers.
- `runtime/src/runtime/bench.cpp` writes the counters to the app log as one
  `bench: up_ms=... translate_blocks=... compile_ms=...` line every 2 s while
  anything changes (`runtime/include/armbat/bench.h`).

`frametimes.py <run folder>` redraws one run's graph; it needs matplotlib
(`pip install matplotlib`), the numbers and the CSV do not.

## CPU speed without a phone

`arm64_bench.py --build build/host-arm64-plain --out <folder>` runs the CPU speed
tests on an aarch64 Linux machine: native 64-bit code, the same source as ARMv7
code through our JIT, and that ARMv7 code run by the CPU itself where its user
mode still takes 32-bit code (many newer cores do not; the report says which).
`.github/workflows/arm64.yml` runs it on GitHub's ARM machines. The numbers are
for that CPU: compare the ratios with a phone's, not the milliseconds.

`calls_bench.py` does the same for small calls (libc, locks, atomics, system
calls, one thread and four; memmove, a lock and an atomic also on two and
eight): any number of builds take turns with the native
programs, and each is divided by the CPU's own 32-bit speed. The workflow's
`calls` job compares a branch `x100/calls*` with the commit the speed work
started from (`old_tree.sh`).

## Limits

- The ad guard is lighter than `soak.sh`'s: it reads only the newest guest
  activity (container) or the resumed activity (module) and sends BACK on an ad,
  web or store page. A run whose game was not in front at the end says so in
  `summary.md`.
- The module twin's translate columns need a module zip built with these
  counters; its shader columns stay empty (the game talks to the GL driver
  directly).
- The numbers cover the playing window: 150 s from frame 600 on (`BENCH_WINDOW`
  seconds; a game that never reaches frame 600 is counted from its first
  frame). Translate and shader totals run from the launch to the window's end.
  The CSV and graph hold only the window.
- `panel_hz` is the screen's refresh rate during the window. Never read or compare
  fps without it: Helix Jump in the app gave 57 to 60 fps in every run with the
  screen at 60 Hz and 45 to 55 fps in every run with it at 90 Hz, on the same phone.
- `fps` is frames per second of the whole window, so loading and ad pauses
  count against it; `fps_playing` leaves out pauses over 250 ms (the speed while
  the game draws). The graph breaks its line at a pause.
- Shader numbers differ between a first run and later runs: later runs load the
  driver's cached program binaries (`glProgramBinary`) instead of compiling.
- The frame source is the game's SurfaceView layer, picked again every ~30 s
  (`run-N/layers.txt` lists the picks). While an ad covers the game the layer
  can disappear; those seconds show as a gap, not as slow frames.
- Frame times sit on the launch clock through each poll's phone `date` against
  SurfaceFlinger's clock (accurate to about 0.1 s). A game that never logs
  `eglSwapBuffers` (a GLSurfaceView game such as Hill Climb) takes its first
  frame and frame 600 from SurfaceFlinger too, so its "first frame" is the
  window's first image, not the game's own menu.
- Vulkan games (Subway Surfers) show no shader numbers: the shader columns
  count GL programs only.
