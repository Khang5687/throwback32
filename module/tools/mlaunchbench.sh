#!/usr/bin/env bash
# Throwback32 file, GPL-3.0-or-later; see LICENSE.
#
# Throwback32 root module: the launch bench for a 32-bit game installed as a
# normal app (it runs in the module's second zygote, no container). The same
# tool as tools/phone/launchbench.sh in its --module mode, the way msoak.sh is
# the module's soak.sh; the numbers mean the same, with these differences:
# first_frame_ms is `am start -W`'s TotalTime, frame600_ms adds the time
# SurfaceFlinger saw between the game's first and 600th frame, and the shader
# columns stay empty (the module's guest talks to the GL driver directly; the
# translate columns come from the runtime's "bench:" logcat lines, which need a
# module zip built with armbat/bench.h).
#
#   mlaunchbench.sh <package> <seconds> [tap file]
#
# Env: PHONE_LOCK (required), SERIAL, RUNS, OUT, COOL_C, COOL_MAX, LAUNCH_EXTRAS;
# see tools/phone/launchbench.sh.
exec bash "$(cd "$(dirname "$0")" && pwd)/../../tools/phone/launchbench.sh" --module "$@"
