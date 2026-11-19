#!/system/bin/sh
# Throwback32 file, GPL-3.0-or-later; see LICENSE.
#
# Throwback32 speed bench. Runs the speed programs (cpubench and fpops from
# tests/bench, neonf and fastcalls from tests/speed) natively and under
# Throwback32, keeps the fastest time of N runs per line and prints a table.
# Runs on the phone as the shell user, from the staged folder (default: the
# folder this script is in; override with BENCH_DIR):
#   bin/tb32-native-<test>        native arm64 executables
#   bin/tb32-arm32-<test>         ARMv7 executables (for --tango)
#   bin/throwback32-run           the runner
#   apk/tb32-<test>.apk           ARMv7 guest libraries
#   cache/                        the guest's cache folder (created if missing)
#   results/<timestamp>/          output
#
# Usage: bench.sh [-n runs] [--tango] [--levers] [-t "test test ..."]
#   -n N        runs per test and mode; the fastest time is kept (default 3)
#   --tango     also run bin/tb32-arm32-<test> directly (the platform's own
#               translator)
#   --levers    also run a "base" mode: translated, with the fast-call shims
#               and the NEON FPCR handling switched off
#   -t LIST     tests to run (default: cpubench fpops neonf fastcalls)
#
# A timed line is any output line with a token <digits>.<digits>s. Its key is
# "<test>.<words before the time, joined with _>", its value the time in ms, its
# check the rest of the line after the time token (spaces removed).

RUNS=3
TESTS="cpubench fpops neonf fastcalls"
TANGO=0
LEVERS=0
while [ $# -gt 0 ]; do
    case "$1" in
        -n) RUNS="$2"; shift 2 ;;
        --tango) TANGO=1; shift ;;
        --levers) LEVERS=1; shift ;;
        -t) TESTS="$2"; shift 2 ;;
        -h|--help) sed -n '2,/^$/p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
        *) echo "bench.sh: unknown argument: $1" >&2; exit 2 ;;
    esac
done

D="${BENCH_DIR:-$(cd "$(dirname "$0")" && pwd)}"
OUT="$D/results/$(date +%Y%m%d-%H%M%S)"
mkdir -p "$OUT" "$D/cache" || exit 1

MODES="native translated"
[ "$LEVERS" = 1 ] && MODES="$MODES base"
[ "$TANGO" = 1 ] && MODES="$MODES tango"

run_one() { # mode test
    case "$1" in
        native) "$D/bin/tb32-native-$2" ;;
        translated) "$D/bin/throwback32-run" "$D/apk/tb32-$2.apk" "$D/cache" main ;;
        base) env THROWBACK32_FASTCALLS=none THROWBACK32_NEON_GUEST_FPCR=0 \
                  "$D/bin/throwback32-run" "$D/apk/tb32-$2.apk" "$D/cache" main ;;
        tango) "$D/bin/tb32-arm32-$2" ;;
    esac
}

# num <digits>: the value with leading zeros removed (so $(( )) is not octal).
num() {
    n="$1"
    while [ "${n#0}" != "$n" ]; do n="${n#0}"; done
    echo "${n:-0}"
}

# parse <test> <file>: print "key ms check" for every timed line.
parse() {
    while IFS= read -r line; do
        set -f
        set -- $line
        set +f
        name=""; found=0; ms=0; check=""
        for w in "$@"; do
            if [ "$found" = 1 ]; then
                check="$check$w"
                continue
            fi
            case "$w" in
                [0-9]*.[0-9]*s)
                    t="${w%s}"
                    case "$t" in *[!0-9.]*) name="${name:+${name}_}$w"; continue ;; esac
                    frac="${t#*.}000"
                    ms=$(( $(num "${t%%.*}") * 1000 + $(num "$(printf '%s' "$frac" | cut -c1-3)") ))
                    found=1
                    ;;
                *) name="${name:+${name}_}$w" ;;
            esac
        done
        if [ "$found" = 1 ] && [ -n "$name" ]; then echo "$test.$name $ms $check"; fi
    done < "$1"
}

# best <key> <file>: sets bms/bchk to the smallest time for key and its check.
best() {
    bms=""; bchk=""
    while read -r bk bt bc; do
        [ "$bk" = "$1" ] || continue
        if [ -z "$bms" ] || [ "$bt" -lt "$bms" ]; then bms="$bt"; bchk="$bc"; fi
    done < "$2"
}

for mode in $MODES; do
    : > "$OUT/$mode.all"
    for test in $TESTS; do
        i=0
        while [ "$i" -lt "$RUNS" ]; do
            i=$((i + 1))
            run_one "$mode" "$test" > "$OUT/$mode-$test.cur" 2>> "$OUT/$mode-$test.err"
            cat "$OUT/$mode-$test.cur" >> "$OUT/$mode-$test.out"
            parse "$OUT/$mode-$test.cur" >> "$OUT/$mode.all"
        done
        rm -f "$OUT/$mode-$test.cur"
    done
    # Fastest time per key, in first-seen order, into <mode>.txt.
    : > "$OUT/$mode.txt"
    seen=" "
    while read -r k ms c; do
        case "$seen" in *" $k "*) continue ;; esac
        seen="$seen$k "
        best "$k" "$OUT/$mode.all"
        echo "$k $bms $bchk" >> "$OUT/$mode.txt"
    done < "$OUT/$mode.all"
done

# Table: rows are native's keys. Every other mode gets "ms" and "x" (ratio to
# native); "FAIL" means the mode printed no line for that key. The last column
# is "same" when every mode printed native's check, else "DIFF:<modes>".
{
    printf '%-34s %8s' "test" "native"
    for mode in $MODES; do
        [ "$mode" = native ] && continue
        printf ' %10s %7s' "$mode ms" "x"
    done
    printf '  %s\n' "check"
    while read -r k nms nchk; do
        printf '%-34s %8s' "$k" "$nms"
        diffs=""
        for mode in $MODES; do
            [ "$mode" = native ] && continue
            best "$k" "$OUT/$mode.txt"
            if [ -z "$bms" ]; then
                printf ' %10s %7s' "FAIL" "-"
                continue
            fi
            if [ "$nms" -gt 0 ]; then
                r=$(( bms * 100 / nms ))
                x="$((r / 100)).$(printf '%02d' $((r % 100)))"
            else
                x="-"
            fi
            printf ' %10s %7s' "$bms" "$x"
            [ "$bchk" = "$nchk" ] || diffs="$diffs,$mode"
        done
        if [ -n "$diffs" ]; then printf '  DIFF:%s\n' "${diffs#,}"; else printf '  same\n'; fi
    done < "$OUT/native.txt"
} > "$OUT/table.txt"

cat "$OUT/table.txt"
echo "results: $OUT"
