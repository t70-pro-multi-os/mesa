#!/bin/bash
# Run dEQP-GLES2/3/31 and the Khronos KHR-GLES2/3/31/32, KHR-GLESEXT,
# KHR-NoContext and KHR-Single-GLES31/32 cases against the panfrost gallium
# driver on the panfrost noop drm-shim (Mali-G57, 0x9093).
#
#   run-shim-gl.sh <builddir> <caselist-file | glob[,glob...]> [outdir]
#   run-shim-gl.sh --trace <builddir> <case or deqp pattern> [outdir]
#
# Normal mode: deqp-runner suite, one entry per binary of
# ~/work/mesa-harness/deqp/build-gles (build-cts-gles.sh): deqp-gles2, -gles3, -gles31
# (dEQP-GLESn.*), glcts (KHR-*), 256x256 pbuffer rgba8888d24s8ms0, at most 4
# jobs, groups of at most GROUP cases, per-case timeout. Before anything runs
# it checks with smoke/gles-smoke --info that the libgallium of <builddir>
# is the one that gets loaded (not the system Mesa), and deqp-runner checks
# GL_RENDERER/GL_VERSION (git sha of <builddir>) for the dEQP-GLES entries
# (it cannot for KHR lists). dEQP-EGL does not run here: the surfaceless
# target of dEQP has no EGL platform ("EGL is not supported"), it needs a
# window system; the EGL extension list is compared through gles-smoke.
# Prints Pass/Fail/Crash/Timeout/Skip counts, the Crash and Timeout lists, a
# class for every crash (crash-reasons-gl.sh), and against the base build's
# GL baseline (baseline-gl/): what got worse for the cases both runs
# contain, and the extensions and limits of gles-smoke --info that were
# added, removed, raised or lowered.
# Exit status 1 = crashes/timeouts the baseline does not have, cases worse
# than the baseline (Pass -> anything but Skip, anything -> Crash/Timeout,
# anything -> Skip = lost support), or an extension/limit lost.
#
# --trace: the case(s) run directly in one deqp process with
# PAN_MESA_DEBUG=trace,perf (pandecode decodes every submitted job chain;
# perf prints the driver's performance warnings), then pandecode-check.sh
# reports decode errors and the perf warnings are counted. Refuses a
# pattern that matches more than TRACE_MAX cases of the mustpass lists.
#
# REMEMBER: nothing executes on the shim. Rendering/compute cases Fail
# (readbacks are zero); the signal is Crash/Timeout/assert, the API-only
# cases (state_query, negative_api, debug, program_interface_query, ...),
# NotSupported vs not, the extension list, and pandecode. Correctness =
# "to verify on device".
#
# Environment:
#   PAN_GPU_ID=9093   7212 = G52 (v7), a867 = G610 (v10) for comparison
#   JOBS=4            deqp-runner jobs (capped at 4)
#   GROUP=250         most cases per deqp process; a suite entry of N cases
#                     is cut into groups of min(ceil(N/JOBS), GROUP) cases,
#                     so for N >= 4*GROUP the cut does not depend on JOBS
#   TIMEOUT=120       seconds per case
#   FRACTION=N        run every Nth case only
#   DEQP_DIR=~/work/mesa-harness/deqp
#   BASE_RESULTS=     another results.csv to compare with (default
#                     baseline-gl/results.csv, used for GPU 9093 only); an
#                     unstable.txt next to it lists cases never counted as
#                     worse, a gl-info.txt next to it (or one level up) is
#                     the extension/limit list to compare with
#   TRACE_MAX=20      --trace: most cases one trace may run
#   PAN_MESA_DEBUG_EXTRA=sync   extra PAN_MESA_DEBUG flags in --trace mode
#   NO_SLOT=1         skip the "2 shim runs at once" lock (shared with run-shim.sh)
#   MESA_HARNESS_WORK=~/work/mesa-harness   runs/ (default outdir), locks/, deqp/,
#                     bin/smoke/gles-smoke (built by smoke/build-gl.sh)
set -uo pipefail

ROOT=$(cd "$(dirname "$(readlink -f "$0")")" && pwd)
WORK=${MESA_HARNESS_WORK:-$HOME/work/mesa-harness}

TRACE=
if [ "${1:-}" = "--trace" ]; then
   TRACE=1
   shift
fi
if [ $# -lt 2 ]; then
   sed -n '2,58p' "$0" >&2
   exit 2
fi

B=$(readlink -f "$1")
WHAT=$2
NAME=$(basename "$1")
# The source tree of the build, for the commit named in summary.txt.
SRC=$(sed -n 's/.*"source": *"\([^"]*\)".*/\1/p' "$B/meson-info/meson-info.json" 2>/dev/null | head -1)
OUT=${3:-$WORK/runs/gl-$NAME-$(date +%m%d-%H%M%S)}

DEQP=${DEQP_DIR:-$WORK/deqp}
BG=$DEQP/build-gles
MPDIR=$DEQP/src/external/openglcts/data/gl_cts/data/mustpass
RUNNER=$HOME/.cargo/bin/deqp-runner
JOBS=${JOBS:-4}
[ "$JOBS" -gt 4 ] && JOBS=4
GROUP=${GROUP:-250}
TIMEOUT=${TIMEOUT:-120}
TRACE_MAX=${TRACE_MAX:-20}
DEQP_ARGS=(--deqp-surface-width=256 --deqp-surface-height=256 --deqp-surface-type=pbuffer
           --deqp-gl-config-name=rgba8888d24s8ms0 --deqp-visibility=hidden
           --deqp-log-images=disable --deqp-log-shader-sources=disable)

# Suite entries: name, binary (its directory is the archive dir), case
# prefix (regex), whether deqp-runner can check the renderer, the GLES
# version the package creates its context with (x10). glcts creates one
# context per package and exits on the first one the driver cannot create,
# taking the rest of its group with it, so every KHR package is an entry of
# its own and a package that needs a newer version than the driver exposes
# is not run (its cases are listed in not-run.txt).
GLCTS=$BG/external/openglcts/modules/glcts
ENTRIES=(
   "gles2        $BG/modules/gles2/deqp-gles2   dEQP-GLES2\\.         check 20"
   "gles3        $BG/modules/gles3/deqp-gles3   dEQP-GLES3\\.         check 30"
   "gles31       $BG/modules/gles31/deqp-gles31 dEQP-GLES31\\.        check 31"
   "khr-gles2    $GLCTS KHR-GLES2\\.          - 20"
   "khr-gles3    $GLCTS KHR-GLES3\\.          - 30"
   "khr-gles31   $GLCTS KHR-GLES31\\.         - 31"
   "khr-gles32   $GLCTS KHR-GLES32\\.         - 32"
   "khr-glesext  $GLCTS KHR-GLESEXT\\.        - 31"
   "khr-noctx    $GLCTS KHR-NoContext\\.      - 20"
   "khr-single31 $GLCTS KHR-Single-GLES31\\.  - 31"
   "khr-single32 $GLCTS KHR-Single-GLES32\\.  - 32"
)
entry_of() {
   local e n bin pre chk ver
   for e in "${ENTRIES[@]}"; do
      read -r n bin pre chk ver <<< "$e"
      if [[ $1 =~ ^$pre ]]; then
         echo "$n $bin $pre $chk $ver"
         return 0
      fi
   done
   return 1
}

# shellcheck disable=SC1091
. "$ROOT/shim-gl-env.sh" "$B"
[ -e "$SHIM_LIB" ] && [ -d "$B/src/gallium/targets/dri" ] || exit 2

mkdir -p "$OUT"
OUT=$(readlink -f "$OUT")

# Every case of the mustpass lists, for globs and for --trace counts.
MASTER=$DEQP/gl-master.txt
if [ ! -s "$MASTER" ]; then
   cat "$MPDIR"/gles/aosp_mustpass/main/gles{2,3,31}-main.txt \
       "$MPDIR"/gles/khronos_mustpass/main/gles{2,3,31,32}-khr-main.txt \
       "$MPDIR"/gles/khronos_mustpass/main/gles32-khr-glesext.txt \
       "$MPDIR"/gles/khronos_mustpass_noctx/main/gles{2,32}-khr-noctx-main.txt \
       "$MPDIR"/gles/khronos_mustpass_single/main/gles{31,32}-khr-single.txt > "$MASTER.tmp.$$" &&
      mv "$MASTER.tmp.$$" "$MASTER"
fi
glob_re() { printf '%s' "$1" | sed 's/[.[\^$+?(){}|]/\\&/g; s/\*/.*/g; s/,/|/g'; }

# ---- the build's driver, not the system's --------------------------------
SMOKE=$WORK/bin/smoke/gles-smoke
[ -x "$SMOKE" ] && [ "$SMOKE" -nt "$ROOT/smoke/gles-smoke.c" ] ||
   "$ROOT/smoke/build-gl.sh" "$(dirname "$SMOKE")" > /dev/null || exit 2
LD_PRELOAD=$SHIM_LIB "$SMOKE" --info > "$OUT/gl-info.txt" 2> "$OUT/gl-info.err"
drv=$(sed -n 's/^driver: //p' "$OUT/gl-info.txt")
case "$drv" in
   "$B"/*) ;;
   *) echo "run-shim-gl.sh: the GL driver loaded is '${drv:-none}', not one of $B" >&2
      cat "$OUT/gl-info.txt" "$OUT/gl-info.err" >&2
      exit 2 ;;
esac
SHA=$(sed -n 's/.*(git-\([0-9a-f]*\)).*/\1/p' "$B/src/git_sha1.h" 2>/dev/null)
GLVER=$(( $(sed -n 's/^limit MAJOR_VERSION: //p' "$OUT/gl-info.txt") * 10 + $(sed -n 's/^limit MINOR_VERSION: //p' "$OUT/gl-info.txt") ))
echo "run-shim-gl.sh: $(sed -n 's/^GL_RENDERER: //p' "$OUT/gl-info.txt"), $(sed -n 's/^GL_VERSION: //p' "$OUT/gl-info.txt")"

if [ -n "$TRACE" ]; then
   ent=$(entry_of "$WHAT") ||
      { echo "run-shim-gl.sh: '$WHAT' is not a dEQP-GLES2/3/31 or KHR- case" >&2; exit 2; }
   read -r m bin _ _ ver <<< "$ent"
   if [ "$ver" -gt "$GLVER" ]; then
      echo "run-shim-gl.sh: $m needs an ES $((ver / 10)).$((ver % 10)) context, the driver exposes $((GLVER / 10)).$((GLVER % 10))" >&2
      exit 2
   fi
   [ -x "$bin" ] || { echo "run-shim-gl.sh: no $bin (run build-cts-gles.sh)" >&2; exit 2; }
   n=$(grep -cE "^($(glob_re "$WHAT"))\$" "$MASTER")
   if [ "$n" -eq 0 ] && [[ $WHAT == *'*'* ]]; then
      echo "run-shim-gl.sh: '$WHAT' matches no case of the mustpass lists" >&2
      exit 2
   fi
   if [ "$n" -gt "$TRACE_MAX" ]; then
      echo "run-shim-gl.sh: '$WHAT' matches $n cases; a trace writes about 1 MB per draw-heavy case," >&2
      echo "  so --trace takes at most TRACE_MAX=$TRACE_MAX (raise it, or narrow the pattern)" >&2
      exit 2
   fi
   rm -f "$OUT"/pandecode.dump*
   cd "$(dirname "$bin")" || exit 2
   LD_PRELOAD=$SHIM_LIB \
   PAN_MESA_DEBUG=trace,perf${PAN_MESA_DEBUG_EXTRA:+,$PAN_MESA_DEBUG_EXTRA} \
   PANDECODE_DUMP_FILE=$OUT/pandecode.dump \
      timeout "$TIMEOUT" "$bin" -n "$WHAT" --deqp-archive-dir="$(dirname "$bin")" "${DEQP_ARGS[@]}" \
      --deqp-log-filename="$OUT/TestResults.qpa" > "$OUT/stdout.log" 2> "$OUT/stderr.log"
   rc=$?
   echo "run-shim-gl.sh --trace: $WHAT ($n case(s) of the mustpass lists, GPU id $PAN_GPU_ID), $m exit status $rc"
   [ $rc -eq 124 ] && echo "  TIMEOUT after ${TIMEOUT}s"
   [ $rc -ge 128 ] && echo "  KILLED BY SIGNAL $((rc - 128)) (crash/assert, see $OUT/stderr.log)"
   grep -E '^ *(Pass|Fail|NotSupported|QualityWarning|CompatibilityWarning|InternalError|ResourceError|Crash) \(' "$OUT/stdout.log" \
      | sed 's/^ */  result: /' | sort | uniq -c | sed 's/^ */  /'
   grep -cE "^Test case '" "$OUT/stdout.log" | sed 's/^/  cases executed: /'
   echo "  perf warnings (PAN_MESA_DEBUG=perf):"
   grep -a 'MESA: warning: ' "$OUT/stderr.log" | sed 's/.*MESA: warning: //' | sort | uniq -c | sort -rn | head -15 | sed 's/^/    /'
   grep -av 'MESA: warning: \|Unknown DRM_IOCTL_PANFROST_GET_PARAM' "$OUT/stderr.log" | tail -5 | sed 's/^/  stderr: /'
   "$ROOT/pandecode-check.sh" "$OUT" "$OUT/stderr.log"
   prc=$?
   echo "  pandecode dumps: $(find "$OUT" -maxdepth 1 -name 'pandecode.dump*' | wc -l) file(s), $(du -ch "$OUT"/pandecode.dump* 2>/dev/null | tail -1 | cut -f1)"
   echo "output: $OUT ($(du -sh "$OUT" | cut -f1); delete it when done)"
   [ $rc -ge 124 ] && exit 1
   [ $prc -eq 1 ] && exit 1
   exit 0
fi

# ---- case list -------------------------------------------------------------
if [ -f "$WHAT" ]; then
   LIST=$(readlink -f "$WHAT")
else
   LIST=$OUT/caselist.txt
   grep -E "^($(glob_re "$WHAT"))\$" "$MASTER" > "$LIST"
   if [ ! -s "$LIST" ]; then
      echo "run-shim-gl.sh: '$WHAT' is not a file and matches no case of the gles2/3/31 and khr mustpass lists" >&2
      exit 2
   fi
fi
echo "run-shim-gl.sh: $(wc -l < "$LIST") case(s) from $LIST${FRACTION:+ (every ${FRACTION}th)}, GPU id $PAN_GPU_ID, $JOBS jobs, ${TIMEOUT}s/case"

# One deqp-runner suite entry per binary.
SUITE=$OUT/suite.toml
: > "$SUITE"
: > "$OUT/not-run.txt"
GROUPS_LINE=
q() { printf '"%s"' "$(printf '%s' "$1" | sed 's/\\/\\\\/g; s/"/\\"/g')"; }
for e in "${ENTRIES[@]}"; do
   read -r m bin pre chk ver <<< "$e"
   grep -E "^$pre" "$LIST" > "$OUT/caselist-$m.txt"
   [ -s "$OUT/caselist-$m.txt" ] || { rm -f "$OUT/caselist-$m.txt"; continue; }
   if [ "$ver" -gt "$GLVER" ]; then
      sed "s/\$/,NotRun (needs ES $((ver / 10)).$((ver % 10)))/" "$OUT/caselist-$m.txt" >> "$OUT/not-run.txt"
      rm -f "$OUT/caselist-$m.txt"
      continue
   fi
   [ -x "$bin" ] || { echo "run-shim-gl.sh: no $bin for the $m cases (run build-cts-gles.sh)" >&2; exit 2; }
   n=$(wc -l < "$OUT/caselist-$m.txt")
   [ -n "${FRACTION:-}" ] && n=$(( (n + FRACTION - 1) / FRACTION ))
   g=$(( (n + JOBS - 1) / JOBS ))
   [ "$g" -gt "$GROUP" ] && g=$GROUP
   GROUPS_LINE="$GROUPS_LINE $m:$n/$g"
   {
      echo "[[deqp]]"
      echo "deqp = $(q "$bin")"
      echo "caselists = [$(q "$OUT/caselist-$m.txt")]"
      printf 'deqp_args = ['
      sep=
      for a in "${DEQP_ARGS[@]}" "--deqp-archive-dir=$(dirname "$bin")"; do printf '%s%s' "$sep" "$(q "$a")"; sep=', '; done
      echo ']'
      echo "tests_per_group = $GROUP"
      if [ "$chk" = check ]; then
         echo 'renderer_check = "Panfrost"'
         [ -n "$SHA" ] && echo "version_check = $(q "git-$SHA")"
      fi
      echo
   } >> "$SUITE"
done
GROUPS_LINE="jobs=$JOBS group<=$GROUP fraction=${FRACTION:-1} cases/group:$GROUPS_LINE"
[ -s "$OUT/not-run.txt" ] && echo "run-shim-gl.sh: $(wc -l < "$OUT/not-run.txt") case(s) not run, their package needs a newer GLES than $((GLVER / 10)).$((GLVER % 10)): $OUT/not-run.txt"
[ -s "$SUITE" ] || { echo "run-shim-gl.sh: nothing to run" >&2; exit 2; }
other=$(grep -cvE '^(dEQP-GLES(2|3|31)\.|KHR-)' "$LIST")
[ "$other" -gt 0 ] && echo "run-shim-gl.sh: $other line(s) of the list are not dEQP-GLES2/3/31 or KHR- cases and are ignored (dEQP-EGL cannot run on the surfaceless target)" >&2

# ---- at most 2 shim runs at a time (same slots as run-shim.sh) --------------
if [ -z "${NO_SLOT:-}" ]; then
   mkdir -p "$WORK/locks"
   told=
   while :; do
      for i in 1 2; do
         exec {slot_fd}> "$WORK/locks/shim-slot-$i"
         flock -n "$slot_fd" && break 2
         exec {slot_fd}>&-
      done
      [ -n "$told" ] || { echo "run-shim-gl.sh: both shim slots busy, waiting..." >&2; told=1; }
      sleep 5
   done
fi

RUN=$OUT/deqp-runner
rm -rf "$RUN"
cd "$BG" || exit 2
start=$(date +%s)
nice -n 10 "$RUNNER" suite --suite "$SUITE" \
   --output "$RUN" --jobs "$JOBS" --timeout "$TIMEOUT" \
   ${FRACTION:+--fraction "$FRACTION"} \
   --env "LD_PRELOAD=$SHIM_LIB" > "$OUT/deqp-runner.log" 2>&1
rc=$?
tail -3 "$OUT/deqp-runner.log"

RES=$RUN/results.csv
if [ ! -s "$RES" ]; then
   echo "run-shim-gl.sh: no results.csv (deqp-runner exit $rc), see $OUT/deqp-runner.log" >&2
   exit 2
fi

{
   echo "# $(date '+%F %T')  build=$B  gpu=$PAN_GPU_ID  cases=$(wc -l < "$RES")  $(( $(date +%s) - start )) s"
   echo "# mesa: ${SRC:+$(git -C "$SRC" log -1 --format='%h %s' 2>/dev/null)}"
   echo "# $(sed -n 's/^GL_VERSION: //p' "$OUT/gl-info.txt")"
   echo "# $GROUPS_LINE"
   cut -d, -f2 "$RES" | sort | uniq -c | awk '{printf "%-14s %d\n", $2, $1}'
} > "$OUT/summary.txt"
cat "$OUT/summary.txt"

for st in Crash Timeout Missing; do
   awk -F, -v s="$st" '$2 == s {print $1}' "$RES" | sort > "$OUT/$st.txt"
   n=$(wc -l < "$OUT/$st.txt")
   echo "$st list ($n): $OUT/$st.txt"
   if [ "$n" -gt 0 ]; then
      if [ "$n" -gt 30 ]; then
         sed -E 's/^(([^.]+\.){4}).*/\1*/' "$OUT/$st.txt" | sort | uniq -c | sort -rn | head -30 | sed 's/^/  /'
      else
         sed 's/^/  /' "$OUT/$st.txt"
      fi
   fi
done
if [ -s "$OUT/Crash.txt" ] || [ -s "$OUT/Timeout.txt" ] || [ -s "$OUT/Missing.txt" ]; then
   # crash-reasons-gl.sh reruns some cases alone, in this environment
   CR_DEQP_ARGS="${DEQP_ARGS[*]}" CR_TIMEOUT=$TIMEOUT CR_BUILD_GLES=$BG \
      "$ROOT/crash-reasons-gl.sh" "$OUT" > "$OUT/crash-reasons.txt" 2>&1
   echo "crash reasons (only \"shim:\" and \"runner:\" are harmless): $OUT/crash-reasons.txt"
   sed -n '/^per class:/,$p' "$OUT/crash-reasons.txt" | tail -n +2
fi

BASE=${BASE_RESULTS:-$ROOT/baseline-gl/results.csv}
cmp_base=
lost=0
if [ -s "$BASE" ] && { [ -n "${BASE_RESULTS:-}" ] || [ "$PAN_GPU_ID" = 9093 ]; }; then
   cmp_base=1
   BDIR=$(dirname "$BASE")
   # deqp-runner cuts every suite entry into groups after a fixed shuffle;
   # cases that read memory left by earlier cases of their process can
   # change status when the cut changes.
   for s in "$BDIR/summary.txt" "$(dirname "$BDIR")/summary.txt"; do
      [ -s "$s" ] || continue
      bg=$(sed -n 's/^# \(jobs=.*\)/\1/p' "$s")
      if [ -n "$bg" ] && [ "$bg" != "$GROUPS_LINE" ]; then
         echo "run-shim-gl.sh: NOTE the base ran as '$bg', this run as '$GROUPS_LINE':"
         echo "  cases are cut into other deqp processes, readback results that depend on"
         echo "  leftover memory may differ (same list, JOBS and FRACTION as the base avoid this)"
      fi
      break
   done
   # Cases whose readback result changes between two runs of the same build
   # (stale memory on the shim) are listed in unstable.txt next to the
   # baseline; they never count as worse.
   UNSTABLE=$BDIR/unstable.txt
   [ -s "$UNSTABLE" ] || UNSTABLE=/dev/null
   awk -F, 'FILENAME == ARGV[1] {u[$1] = 1; next}
            FILENAME == ARGV[2] {b[$1] = $2; next}
            ($1 in u) {next}
            ($1 in b) && b[$1] != $2 {
               if ($2 == "Crash" || $2 == "Timeout" || $2 == "Missing" || (b[$1] == "Pass" && $2 != "Skip"))
                  print $1 ": " b[$1] " -> " $2
               else if ($2 == "Skip")
                  print $1 ": " b[$1] " -> Skip (lost support)"
               else
                  better[$1] = b[$1] " -> " $2
            }
            END {for (k in better) print k ": " better[k] > "/dev/stderr"}' \
      "$UNSTABLE" "$BASE" "$RES" > "$OUT/worse-than-base.txt" 2> "$OUT/changed-other.txt"
   echo "worse than the base ($BASE) ($(wc -l < "$OUT/worse-than-base.txt")): $OUT/worse-than-base.txt"
   [ "$UNSTABLE" != /dev/null ] && echo "  ($(wc -l < "$UNSTABLE") cases of $UNSTABLE ignored: their readback result flips between identical runs)"
   head -20 "$OUT/worse-than-base.txt" | sed 's/^/  /'
   echo "other status changes vs base ($(wc -l < "$OUT/changed-other.txt")): $OUT/changed-other.txt"
   sed 's/^[^:]*: //' "$OUT/changed-other.txt" | sort | uniq -c | sort -rn | head -8 | sed 's/^/  /'

   # Extensions and limits of gles-smoke --info.
   BINFO=
   for i in "$BDIR/gl-info.txt" "$(dirname "$BDIR")/gl-info.txt"; do
      [ -s "$i" ] && { BINFO=$i; break; }
   done
   if [ -n "$BINFO" ]; then
      exts() { grep -E '^(gl-ext|egl-ext|egl-client-ext) ' "$1" | LC_ALL=C sort -u; }
      LC_ALL=C comm -13 <(exts "$BINFO") <(exts "$OUT/gl-info.txt") | sed 's/^/added   /' > "$OUT/gl-info-diff.txt"
      LC_ALL=C comm -23 <(exts "$BINFO") <(exts "$OUT/gl-info.txt") | sed 's/^/REMOVED /' >> "$OUT/gl-info-diff.txt"
      awk 'FNR == 1 {f++}
           /^limit / {sub(/^limit /, ""); i = index($0, ": "); k = substr($0, 1, i - 1); v = substr($0, i + 2)
                      if (f == 1) b[k] = v; else { n[k] = v; order[++c] = k } }
           END {
              for (j = 1; j <= c; j++) { k = order[j]
                 if (!(k in b)) print "added   limit " k ": " n[k]
                 else if (n[k] + 0 > b[k] + 0) print "raised  limit " k ": " b[k] " -> " n[k]
                 else if (n[k] + 0 < b[k] + 0) print "LOWERED limit " k ": " b[k] " -> " n[k] }
              for (k in b) if (!(k in n)) print "REMOVED limit " k ": " b[k]
           }' "$BINFO" "$OUT/gl-info.txt" >> "$OUT/gl-info-diff.txt"
      lost=$(grep -cE '^(REMOVED|LOWERED) ' "$OUT/gl-info-diff.txt")
      for w in 'GL_VERSION: ' 'GL_SHADING_LANGUAGE_VERSION: '; do
         bv=$(grep "^$w" "$BINFO" | sed 's/ Mesa .*//'); nv=$(grep "^$w" "$OUT/gl-info.txt" | sed 's/ Mesa .*//')
         [ "$bv" != "$nv" ] && echo "changed $bv -> $nv" >> "$OUT/gl-info-diff.txt"
      done
      echo "extensions and limits vs the base ($BINFO): $(grep -c . "$OUT/gl-info-diff.txt") change(s), $lost lost: $OUT/gl-info-diff.txt"
      sed 's/^/  /' "$OUT/gl-info-diff.txt" | head -40
   else
      echo "extensions and limits: no gl-info.txt next to $BASE, not compared"
   fi
fi
cat "$OUT/Crash.txt" "$OUT/Timeout.txt" "$OUT/Missing.txt" | sort -u > "$OUT/new-crashes.txt"
if [ -n "$cmp_base" ]; then
   awk -F, 'NR == FNR {if ($2 == "Crash" || $2 == "Timeout" || $2 == "Missing") b[$1] = 1; next} !($1 in b)' \
      "$BASE" "$OUT/new-crashes.txt" > "$OUT/new-crashes.txt.tmp"
   mv "$OUT/new-crashes.txt.tmp" "$OUT/new-crashes.txt"
fi
echo "crashes/timeouts/missing results that are not in the base's results ($(wc -l < "$OUT/new-crashes.txt")): $OUT/new-crashes.txt"
head -20 "$OUT/new-crashes.txt" | sed 's/^/  /'
echo "output: $OUT ($(du -sh "$OUT" | cut -f1))"
status=0
[ -s "$OUT/new-crashes.txt" ] && status=1
[ -n "$cmp_base" ] && [ -s "$OUT/worse-than-base.txt" ] && status=1
[ "$lost" -gt 0 ] && status=1
echo "run-shim-gl.sh: exit status $status$([ $status -ne 0 ] && echo ' (new crashes/timeouts, cases worse than the base, or lost extensions/limits)')"
exit $status
