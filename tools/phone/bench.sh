#!/system/bin/sh
# Throwback32 speed bench. Runs the ZettaBridge 38620dc `bench` and `fpmicro`
# programs (tests/third_party/zettabridge-38620dc) and our tests/speed programs
# (`neonf`, `fastcalls`) as native arm64 and as ARMv7 translated by
# Throwback32, and prints one table.
#
# Runs as the plain adb shell user from the folder it sits in (normally
# /data/local/tmp/open-tango32). No root, no su, no props; it writes only
# inside that folder (cache/, files/, results/).
#
#   sh /data/local/tmp/open-tango32/bench.sh [-n RUNS] [--tango] [--levers] [-t "TESTS"]
#
#   -n RUNS   run each program RUNS times and keep the fastest time (default 1)
#   --tango   also exec the ARMv7 executables directly, so the platform's own
#             32-bit translator (Tango on OnePlus) runs them
#   --levers  also run Throwback32 with every speed lever off ("base":
#             THROWBACK32_FASTCALLS=none) and with every lever on ("allon":
#             THROWBACK32_FASTCALLS=mem,math THROWBACK32_NEON_GUEST_FPCR=1)
#   -t TESTS  space-separated subset of: bench fpmicro neonf fastcalls
#
# Modes: native, translated (Throwback32 defaults: mem fast calls on, libm
# fast calls off, NEON under the standard FPSCR), then base/allon/tango when
# asked. Each mode gets "<mode> ms" and "x" (ratio to native). result = "same"
# when every mode printed native's checksum, else "DIFF:<modes>".

set -u
D=$(cd "$(dirname "$0")" && pwd)
RUNS=1
TANGO=0
LEVERS=0
TESTS="bench fpmicro neonf fastcalls"
while [ $# -gt 0 ]; do
    case $1 in
        -n) RUNS=$2; shift 2 ;;
        --tango) TANGO=1; shift ;;
        --levers) LEVERS=1; shift ;;
        -t) TESTS=$2; shift 2 ;;
        *) echo "usage: sh $0 [-n RUNS] [--tango] [--levers] [-t \"TESTS\"]" >&2; exit 2 ;;
    esac
done

OUT=$D/results/$(date +%Y%m%d-%H%M%S)
mkdir -p "$OUT" "$D/cache" || exit 1
chmod 755 "$D"/bin/* || exit 1

# One run of one program; stdout to $OUT/<mode>-<test>.out (appended per run),
# stderr to the matching .err. Returns the program's exit code.
run() {
    mode=$1; test=$2
    case $mode in
        native) "$D/bin/tb32-native-$test" ;;
        translated) "$D/bin/throwback32-run" "$D/apk/tb32-$test.apk" "$D/cache" main ;;
        base) THROWBACK32_FASTCALLS=none \
            "$D/bin/throwback32-run" "$D/apk/tb32-$test.apk" "$D/cache" main ;;
        allon) THROWBACK32_FASTCALLS=mem,math THROWBACK32_NEON_GUEST_FPCR=1 \
            "$D/bin/throwback32-run" "$D/apk/tb32-$test.apk" "$D/cache" main ;;
        tango) "$D/bin/tb32-arm32-$test" ;;
    esac >>"$OUT/$mode-$test.out" 2>>"$OUT/$mode-$test.err"
}

# "<suite>.<name> <ms> <checksum>" per timed line, fastest of all runs. A timed
# line is "<name words> <seconds>s [(<checksum>)]".
parse() {
    awk -v suite="$2" '
        {
            for (i = 1; i <= NF; i++) if ($i ~ /^[0-9]+\.[0-9]+s$/) break
            if (i > NF) next
            name = $1; for (j = 2; j < i; j++) name = name "_" $j
            ms = substr($i, 1, length($i) - 1) * 1000
            check = ""; for (j = i + 1; j <= NF; j++) check = check $j
            key = suite "." name
            if (!(key in best) || ms < best[key]) best[key] = ms
            sum[key] = check; if (!(key in order)) { order[key] = ++n; keys[n] = key }
        }
        END { for (k = 1; k <= n; k++) printf "%s %.1f %s\n", keys[k], best[keys[k]], (sum[keys[k]] == "" ? "-" : sum[keys[k]]) }
    ' "$1"
}

MODES="native translated"
[ $LEVERS = 1 ] && MODES="$MODES base allon"
[ $TANGO = 1 ] && MODES="$MODES tango"
for mode in $MODES; do
    : >"$OUT/$mode.txt"
    for test in $TESTS; do
        : >"$OUT/$mode-$test.out"
        r=1
        while [ $r -le $RUNS ]; do
            echo "running $mode $test ($r/$RUNS)" >&2
            if ! run $mode $test; then
                echo "FAILED: $mode $test, see $OUT/$mode-$test.err" >&2
                tail -5 "$OUT/$mode-$test.err" >&2
                break
            fi
            r=$((r + 1))
        done
        parse "$OUT/$mode-$test.out" $test >>"$OUT/$mode.txt"
    done
done

# One table: rows from native, a "ms" and "x" column per other mode.
for mode in $MODES; do
    awk -v mode=$mode '{ print mode, $0 }' "$OUT/$mode.txt"
done | awk -v modes="$MODES" '
    {
        mode = $1; key = $2
        if (mode == "native" && !(key in seen)) { seen[key] = 1; order[++n] = key }
        ms[mode, key] = $3; sum[mode, key] = $4; has[mode, key] = 1
    }
    END {
        m = split(modes, list, " ")
        printf "%-26s %9s", "test", "native"
        for (i = 2; i <= m; i++) printf " %10s %6s", list[i], "x"
        printf "  result\n"
        for (k = 1; k <= n; k++) {
            key = order[k]
            printf "%-26s %9s", key, ms["native", key]
            diff = ""
            for (i = 2; i <= m; i++) {
                mo = list[i]
                if (!((mo, key) in has)) { printf " %10s %6s", "FAIL", "-"; diff = diff (diff == "" ? "" : ",") mo; continue }
                ratio = (ms["native", key] > 0) ? sprintf("%.2f", ms[mo, key] / ms["native", key]) : "-"
                printf " %10s %6s", ms[mo, key], ratio
                if (sum["native", key] != "-" && sum[mo, key] != sum["native", key]) diff = diff (diff == "" ? "" : ",") mo
            }
            printf "  %s\n", (diff == "" ? "same" : "DIFF:" diff)
        }
    }
' | tee "$OUT/table.txt"
echo "raw output: $OUT" >&2
