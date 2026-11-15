#!/system/bin/sh
# Throwback32 speed bench. Runs the ZettaBridge 38620dc `bench` and `fpmicro`
# programs (tests/third_party/zettabridge-38620dc) as native arm64 and as ARMv7
# translated by Throwback32, and prints one table.
#
# Runs as the plain adb shell user from the folder it sits in (normally
# /data/local/tmp/open-tango32). No root, no su, no props; it writes only
# inside that folder (cache/, files/, results/).
#
#   sh /data/local/tmp/open-tango32/bench.sh [-n RUNS] [--tango]
#
#   -n RUNS   run each program RUNS times and keep the fastest time (default 1)
#   --tango   also exec the ARMv7 executables directly, so the platform's own
#             32-bit translator (Tango on OnePlus) runs them; adds a column
#
# Columns: native ms, translated ms, ratio = translated / native, result =
# "same" when the translated run printed the same checksum as native.

set -u
D=$(cd "$(dirname "$0")" && pwd)
RUNS=1
TANGO=0
while [ $# -gt 0 ]; do
    case $1 in
        -n) RUNS=$2; shift 2 ;;
        --tango) TANGO=1; shift ;;
        *) echo "usage: sh $0 [-n RUNS] [--tango]" >&2; exit 2 ;;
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
        END { for (k = 1; k <= n; k++) printf "%s %.0f %s\n", keys[k], best[keys[k]], (sum[keys[k]] == "" ? "-" : sum[keys[k]]) }
    ' "$1"
}

MODES="native translated"
[ $TANGO = 1 ] && MODES="$MODES tango"
for mode in $MODES; do
    for test in bench fpmicro; do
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

[ -f "$OUT/tango.txt" ] || : >"$OUT/tango.txt"
awk -v tango=$TANGO '
    FILENAME ~ /native.txt$/     { if (!($1 in nat)) order[++n] = $1; nat[$1] = $2; nsum[$1] = $3; next }
    FILENAME ~ /translated.txt$/ { tr[$1] = $2; tsum[$1] = $3; next }
    FILENAME ~ /tango.txt$/      { tg[$1] = $2; gsum[$1] = $3; next }
    END {
        if (tango) printf "%-18s %10s %14s %7s %10s %7s %s\n", "test", "native ms", "translated ms", "ratio", "tango ms", "ratio", "result"
        else       printf "%-18s %10s %14s %7s %s\n", "test", "native ms", "translated ms", "ratio", "result"
        for (k = 1; k <= n; k++) {
            t = order[k]
            trs = (t in tr) ? tr[t] : "FAIL"
            ratio = (t in tr && nat[t] > 0) ? sprintf("%.2f", tr[t] / nat[t]) : "-"
            result = !(t in tr) ? "FAIL" : (nsum[t] == "-" ? "-" : (tsum[t] == nsum[t] ? "same" : "DIFF"))
            if (tango) {
                tgs = (t in tg) ? tg[t] : "FAIL"
                gratio = (t in tg && nat[t] > 0) ? sprintf("%.2f", tg[t] / nat[t]) : "-"
                printf "%-18s %10s %14s %7s %10s %7s %s\n", t, nat[t], trs, ratio, tgs, gratio, result
            } else {
                printf "%-18s %10s %14s %7s %s\n", t, nat[t], trs, ratio, result
            }
        }
    }
' "$OUT/native.txt" "$OUT/translated.txt" "$OUT/tango.txt" | tee "$OUT/table.txt"
echo "raw output: $OUT" >&2
