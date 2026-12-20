#!/bin/bash
# Run dEQP-VK against PanVK on the panfrost noop drm-shim (Mali-G57, 0x9093).
#
#   run-shim.sh <builddir> <caselist-file | dEQP glob[,glob...]> [outdir]
#   run-shim.sh --trace <builddir> <one case name> [outdir]
#
# Normal mode: deqp-runner, at most 4 jobs, per-case timeout; prints
# Pass/Fail/Crash/Timeout/Skip counts, the Crash and Timeout lists, and what
# got worse compared with the base build's baseline (baseline/results.csv)
# for the cases both runs contain (cases of baseline/unstable.txt left out).
#
# --trace: one case run directly under PANVK_DEBUG=trace (pandecode decodes
# every submitted job chain), then pandecode-check.sh reports decode errors.
#
# REMEMBER: nothing executes on the shim. Rendering/compute cases Fail
# (readbacks are zero); the signal is Crash/Timeout/assert, the pass rate of
# API-only cases, and pandecode. Correctness = "to verify on device".
#
# Environment:
#   PAN_GPU_ID=9093   7212 = G52 (v7), a867 = G610 (v10) for comparison
#   JOBS=4            deqp-runner jobs (capped at 4)
#   TIMEOUT=120       seconds per case
#   FRACTION=N        run every Nth case only (deqp-runner --fraction)
#   DEQP_DIR=~/work/mesa-harness/deqp
#   PANVK_DEBUG_EXTRA=sync   extra PANVK_DEBUG flags in --trace mode
#   NO_SLOT=1         skip the "2 shim runs at once" lock
#   MESA_HARNESS_WORK=~/work/mesa-harness   runs/ (default outdir), locks/, deqp/
set -uo pipefail

ROOT=$(cd "$(dirname "$(readlink -f "$0")")" && pwd)
WORK=${MESA_HARNESS_WORK:-$HOME/work/mesa-harness}

TRACE=
if [ "${1:-}" = "--trace" ]; then
   TRACE=1
   shift
fi
if [ $# -lt 2 ]; then
   sed -n '2,27p' "$0" >&2
   exit 2
fi

B=$(readlink -f "$1")
WHAT=$2
NAME=$(basename "$1")
# The source tree of the build, for the commit named in summary.txt.
SRC=$(sed -n 's/.*"source": *"\([^"]*\)".*/\1/p' "$B/meson-info/meson-info.json" 2>/dev/null | head -1)
OUT=${3:-$WORK/runs/$NAME-$(date +%m%d-%H%M%S)}

DEQP=${DEQP_DIR:-$WORK/deqp}
CTS=$DEQP/build/external/vulkancts/modules/vulkan
MP=$DEQP/src/external/vulkancts/mustpass/main
RUNNER=$HOME/.cargo/bin/deqp-runner
JOBS=${JOBS:-4}
[ "$JOBS" -gt 4 ] && JOBS=4
TIMEOUT=${TIMEOUT:-120}

# shellcheck disable=SC1091
. "$ROOT/shim-env.sh" "$B"
[ -e "$SHIM_LIB" ] && [ -e "$VK_ICD_FILENAMES" ] || exit 2
[ -x "$CTS/deqp-vk" ] || { echo "run-shim.sh: no $CTS/deqp-vk (run build-cts.sh)" >&2; exit 2; }

mkdir -p "$OUT"
OUT=$(readlink -f "$OUT")

if [ -n "$TRACE" ]; then
   rm -f "$OUT"/pandecode.dump*
   cd "$CTS" || exit 2
   LD_PRELOAD=$SHIM_LIB \
   PANVK_DEBUG=trace${PANVK_DEBUG_EXTRA:+,$PANVK_DEBUG_EXTRA} \
   PANDECODE_DUMP_FILE=$OUT/pandecode.dump \
      timeout "$TIMEOUT" ./deqp-vk -n "$WHAT" --deqp-archive-dir="$CTS" \
      --deqp-log-filename="$OUT/TestResults.qpa" --deqp-log-images=disable \
      --deqp-log-shader-sources=disable > "$OUT/stdout.log" 2> "$OUT/stderr.log"
   rc=$?
   echo "run-shim.sh --trace: $WHAT (GPU id $PAN_GPU_ID), deqp-vk exit status $rc"
   [ $rc -eq 124 ] && echo "  TIMEOUT after ${TIMEOUT}s"
   [ $rc -ge 128 ] && echo "  KILLED BY SIGNAL $((rc - 128)) (crash/assert, see $OUT/stderr.log)"
   grep -E '^ *(Pass|Fail|NotSupported|QualityWarning|CompatibilityWarning|InternalError|ResourceError|Crash) \(' "$OUT/stdout.log" | sed 's/^ */  result: /'
   grep -cE "^Test case '" "$OUT/stdout.log" | sed 's/^/  cases executed: /'
   tail -5 "$OUT/stderr.log" | sed 's/^/  stderr: /'
   "$ROOT/pandecode-check.sh" "$OUT" "$OUT/stderr.log"
   prc=$?
   echo "output: $OUT ($(du -sh "$OUT" | cut -f1))"
   [ $rc -ge 124 ] && exit 1
   [ $prc -eq 1 ] && exit 1
   exit 0
fi

# ---- case list -------------------------------------------------------------
if [ -f "$WHAT" ]; then
   LIST=$(readlink -f "$WHAT")
else
   MASTER=$DEQP/vk-master.txt
   if [ ! -s "$MASTER" ]; then
      (cd "$MP" && sed 's/^/.\//' vk-default.txt | xargs cat) > "$MASTER.tmp.$$" && mv "$MASTER.tmp.$$" "$MASTER"
   fi
   LIST=$OUT/caselist.txt
   re=$(printf '%s' "$WHAT" | sed 's/[.[\^$+?(){}|]/\\&/g; s/\*/.*/g; s/,/|/g')
   grep -E "^($re)\$" "$MASTER" > "$LIST"
   if [ ! -s "$LIST" ]; then
      echo "run-shim.sh: '$WHAT' is not a file and matches no case of the vk-default mustpass" >&2
      exit 2
   fi
fi
echo "run-shim.sh: $(wc -l < "$LIST") case(s) from $LIST${FRACTION:+ (every ${FRACTION}th)}, GPU id $PAN_GPU_ID, $JOBS jobs, ${TIMEOUT}s/case"

# ---- at most 2 shim runs at a time ------------------------------------------
if [ -z "${NO_SLOT:-}" ]; then
   mkdir -p "$WORK/locks"
   told=
   while :; do
      for i in 1 2; do
         exec {slot_fd}> "$WORK/locks/shim-slot-$i"
         flock -n "$slot_fd" && break 2
         exec {slot_fd}>&-
      done
      [ -n "$told" ] || { echo "run-shim.sh: both dEQP slots busy, waiting..." >&2; told=1; }
      sleep 5
   done
fi

RUN=$OUT/deqp-runner
rm -rf "$RUN"
cd "$CTS" || exit 2
nice -n 10 "$RUNNER" run --deqp "$CTS/deqp-vk" --caselist "$LIST" \
   --output "$RUN" --jobs "$JOBS" --timeout "$TIMEOUT" \
   ${FRACTION:+--fraction "$FRACTION"} \
   --env "LD_PRELOAD=$SHIM_LIB" -- \
   --deqp-archive-dir="$CTS" --deqp-log-images=disable \
   --deqp-log-shader-sources=disable > "$OUT/deqp-runner.log" 2>&1
rc=$?
tail -3 "$OUT/deqp-runner.log"

RES=$RUN/results.csv
if [ ! -s "$RES" ]; then
   echo "run-shim.sh: no results.csv (deqp-runner exit $rc), see $OUT/deqp-runner.log" >&2
   exit 2
fi

{
   echo "# $(date '+%F %T')  build=$B  gpu=$PAN_GPU_ID  cases=$(wc -l < "$RES")"
   echo "# mesa: ${SRC:+$(git -C "$SRC" log -1 --format='%h %s' 2>/dev/null)}"
   cut -d, -f2 "$RES" | sort | uniq -c | awk '{printf "%-14s %d\n", $2, $1}'
} > "$OUT/summary.txt"
cat "$OUT/summary.txt"

for st in Crash Timeout; do
   awk -F, -v s="$st" '$2 == s {print $1}' "$RES" | sort > "$OUT/$st.txt"
   n=$(wc -l < "$OUT/$st.txt")
   echo "$st list ($n): $OUT/$st.txt"
   if [ "$n" -gt 0 ]; then
      # collapse to groups when long
      if [ "$n" -gt 30 ]; then
         sed -E 's/^(([^.]+\.){4}).*/\1*/' "$OUT/$st.txt" | sort | uniq -c | sort -rn | head -30 | sed 's/^/  /'
      else
         sed 's/^/  /' "$OUT/$st.txt"
      fi
   fi
done
if [ -s "$OUT/Crash.txt" ] || [ -s "$OUT/Timeout.txt" ]; then
   # shim artifacts vs. driver asserts/panics/signals, one line per case
   "$ROOT/crash-reasons.sh" "$OUT" > "$OUT/crash-reasons.txt" 2>&1
   echo "crash reasons (only \"shim:\" and \"runner:\" are harmless): $OUT/crash-reasons.txt"
   sed -n '/^per class:/,$p' "$OUT/crash-reasons.txt" | tail -n +2
fi

BASE=$ROOT/baseline/results.csv
cmp_base=
if [ -s "$BASE" ] && [ "$PAN_GPU_ID" = 9093 ]; then
   cmp_base=1
   # Cases whose status flips between identical runs of the base build (a
   # lost device or a stale readback left by an earlier case of the same
   # process) are listed in unstable.txt next to the baseline. They never
   # count as worse or as new crashes, unless crash-reasons.sh puts the
   # crash in a DRIVER: class.
   UNSTABLE=$ROOT/baseline/unstable.txt
   [ -s "$UNSTABLE" ] || UNSTABLE=/dev/null
   : > "$OUT/driver-crashes.txt"
   [ -s "$OUT/crash-reasons.txt" ] &&
      awk -F'\t' '$1 ~ /^DRIVER:/ {print $2}' "$OUT/crash-reasons.txt" > "$OUT/driver-crashes.txt"
   grep -vxFf "$OUT/driver-crashes.txt" "$UNSTABLE" > "$OUT/unstable-ignored.txt"
   # worse = was not Crash/Timeout in the base build and is now, or Pass -> not Pass/Skip
   awk -F, 'FILENAME == ARGV[1] {u[$1] = 1; next}
            FILENAME == ARGV[2] {b[$1] = $2; next}
            ($1 in u) {next}
            ($1 in b) && b[$1] != $2 {
               if ($2 == "Crash" || $2 == "Timeout" || (b[$1] == "Pass" && $2 != "Skip"))
                  print $1 ": " b[$1] " -> " $2
               else
                  better[$1] = b[$1] " -> " $2
            }
            END {for (k in better) print k ": " better[k] > "/dev/stderr"}' \
      "$OUT/unstable-ignored.txt" "$BASE" "$RES" > "$OUT/worse-than-base.txt" 2> "$OUT/changed-other.txt"
   echo "worse than the base build ($(wc -l < "$OUT/worse-than-base.txt")): $OUT/worse-than-base.txt"
   [ "$UNSTABLE" != /dev/null ] && echo "  ($(wc -l < "$OUT/unstable-ignored.txt") cases of $UNSTABLE ignored: their status depends on what ran before them)"
   head -20 "$OUT/worse-than-base.txt" | sed 's/^/  /'
   echo "other status changes vs base ($(wc -l < "$OUT/changed-other.txt")): $OUT/changed-other.txt"
fi
# Crashes/timeouts the base build does not have in its baseline (a case that
# is not in the baseline list at all counts as new: run it on a build of the
# base commit too).
cat "$OUT/Crash.txt" "$OUT/Timeout.txt" | sort -u > "$OUT/new-crashes.txt"
if [ -n "$cmp_base" ]; then
   awk -F, 'FILENAME == ARGV[1] {u[$1] = 1; next}
            FILENAME == ARGV[2] {if ($2 == "Crash" || $2 == "Timeout") b[$1] = 1; next}
            !($1 in b) && !($1 in u)' \
      "$OUT/unstable-ignored.txt" "$BASE" "$OUT/new-crashes.txt" > "$OUT/new-crashes.txt.tmp"
   mv "$OUT/new-crashes.txt.tmp" "$OUT/new-crashes.txt"
fi
echo "crashes/timeouts that are not in the base build's baseline ($(wc -l < "$OUT/new-crashes.txt")): $OUT/new-crashes.txt"
head -20 "$OUT/new-crashes.txt" | sed 's/^/  /'
echo "output: $OUT ($(du -sh "$OUT" | cut -f1))"
[ -s "$OUT/new-crashes.txt" ] && exit 1
exit 0
