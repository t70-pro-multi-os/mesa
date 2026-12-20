#!/bin/bash
# dEQP-GLES2/3/31 and KHR-GLES* through Zink on PanVK on the panfrost noop
# drm-shim (Mali-G57), to find crashes and asserts of PanVK under Zink.
#
#   run-shim-zink.sh <builddir> <caselist-file | glob[,glob...]> [outdir]
#   run-shim-zink.sh --trace <builddir> <case or deqp pattern> [outdir]
#
# <builddir> is a build with -Dgallium-drivers=panfrost,zink. Same binaries,
# surface and deqp-runner layout as run-shim-gl.sh; GL_RENDERER must be Zink
# on PanVK and GL_VERSION must carry the build's git sha. A package that
# needs a newer GLES than the context has is not run (not-run.txt).
# Prints the status counts, the Crash/Timeout/Missing lists with the reason
# of each (the assert or signal line of its log), and with BASE_RESULTS the
# cases that became Crash/Timeout/Missing or stopped passing.
# Exit status 1 = crashes/timeouts/missing results (that BASE_RESULTS does
# not have, when given) or a Pass that became something else; 2 = could not run.
#
# --trace runs the case(s) in one deqp process with PANVK_DEBUG=trace and
# runs pandecode-check.sh on the dumps.
#
# The shim executes nothing: rendering cases Fail by construction. The
# signal is Crash/Timeout/assert, the API-only cases and pandecode.
#
# Environment:
#   ES_OVERRIDE=3.1   force the context version (MESA_GLES_VERSION_OVERRIDE):
#                     runs the packages of a version Zink does not reach yet.
#                     Cases that use a feature PanVK lacks then fail inside
#                     Zink or Mesa; only crashes inside PanVK count. Also
#                     forces Mesa's EXT_transform_feedback flag (SKIP the
#                     transform feedback groups).
#   GS_XFB=1          panvk_enable_gs_xfb=true
#   SKIP='regex'      cases to leave out (deqp-runner skip list)
#   PAN_SHIM_DRIVER_MINOR=5   panfrost version the shim poses as
#   JOBS=4 GROUP=250 TIMEOUT=120 FRACTION=N NO_SLOT=1 TRACE_MAX=20
#   BASE_RESULTS=<results.csv of the same list on another build>
#   DEQP_DIR=~/work/mesa-harness/deqp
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
   sed -n '2,37p' "$0" >&2
   exit 2
fi
B=$(readlink -f "$1")
WHAT=$2
OUT=${3:-$WORK/runs/zink-$(basename "$1")-$(date +%m%d-%H%M%S)}

DEQP=${DEQP_DIR:-$WORK/deqp}
BG=$DEQP/build-gles
RUNNER=$HOME/.cargo/bin/deqp-runner
JOBS=${JOBS:-4}
[ "$JOBS" -gt 4 ] && JOBS=4
GROUP=${GROUP:-250}
TIMEOUT=${TIMEOUT:-120}
TRACE_MAX=${TRACE_MAX:-20}
DEQP_ARGS=(--deqp-surface-width=256 --deqp-surface-height=256 --deqp-surface-type=pbuffer
           --deqp-gl-config-name=rgba8888d24s8ms0 --deqp-visibility=hidden
           --deqp-log-images=disable --deqp-log-shader-sources=disable)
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
)

[ -d "$B/src/gallium/drivers/zink" ] ||
   { echo "run-shim-zink.sh: $B has no Zink (MESON_ARGS='-Dgallium-drivers=panfrost,zink' at the first build.sh)" >&2; exit 2; }
export PAN_GPU_ID=${PAN_GPU_ID:-9093}
export PAN_SHIM_DRIVER_MINOR=${PAN_SHIM_DRIVER_MINOR:-5}
# shellcheck disable=SC1091
. "$ROOT/shim-gl-env.sh" "$B"
SRC=$(sed -n 's/.*"source": *"\([^"]*\)".*/\1/p' "$B/meson-info/meson-info.json" | head -1)
export LIBGL_DRIVERS_PATH=$B/src/gallium/targets/dri
export MESA_LOADER_DRIVER_OVERRIDE=zink
export DRIRC_CONFIGDIR=$DRIRC_CONFIGDIR:$SRC/src/panfrost/vulkan
if [ -n "${ES_OVERRIDE:-}" ]; then
   export MESA_GLES_VERSION_OVERRIDE=$ES_OVERRIDE
   # dEQP resets the transform feedback bindings of every context it makes
   # and aborts on a GL error there; with the flag forced Mesa accepts the
   # binding points (with zero feedback buffers) and the reset goes through.
   export MESA_EXTENSION_OVERRIDE=+GL_EXT_transform_feedback
fi
[ -n "${GS_XFB:-}" ] && export panvk_enable_gs_xfb=true

mkdir -p "$OUT"
OUT=$(readlink -f "$OUT")
MASTER=$DEQP/gl-master.txt
[ -s "$MASTER" ] || { echo "run-shim-zink.sh: no $MASTER (run run-shim-gl.sh once)" >&2; exit 2; }
glob_re() { printf '%s' "$1" | sed 's/[.[\^$+?(){}|]/\\&/g; s/\*/.*/g; s/,/|/g'; }

gcc -Wall -Wextra -o "$OUT/egl-info" "$ROOT/smoke/egl-info.c" -lEGL -lGLESv2 || exit 2
LD_PRELOAD=$SHIM_LIB "$OUT/egl-info" es > "$OUT/gl-info.txt" 2> "$OUT/gl-info.err"
rm -f "$OUT/egl-info"
REND=$(sed -n 's/^GL_RENDERER: //p' "$OUT/gl-info.txt")
VERS=$(sed -n 's/^GL_VERSION: //p' "$OUT/gl-info.txt")
case "$REND" in
   zink*MESA_PANVK*) ;;
   *) echo "run-shim-zink.sh: the renderer is '${REND:-none}', not Zink on PanVK" >&2
      tail -5 "$OUT/gl-info.err" >&2
      exit 2 ;;
esac
SHA=$(sed -n 's/.*(git-\([0-9a-f]*\)).*/\1/p' "$B/src/git_sha1.h" 2>/dev/null)
GLVER=$(printf '%s' "$VERS" | sed -n 's/^OpenGL ES \([0-9]\)\.\([0-9]\).*/\1\2/p')
echo "run-shim-zink.sh: $REND, $VERS${ES_OVERRIDE:+ (version forced)}${GS_XFB:+, panvk_enable_gs_xfb}"

if [ -n "$TRACE" ]; then
   bin=
   for e in "${ENTRIES[@]}"; do
      read -r m b pre _ ver <<< "$e"
      [[ $WHAT =~ ^$pre ]] && { bin=$b; break; }
   done
   [ -n "$bin" ] || { echo "run-shim-zink.sh: '$WHAT' is not a dEQP-GLES or KHR-GLES case" >&2; exit 2; }
   [ "$ver" -le "$GLVER" ] || { echo "run-shim-zink.sh: $m needs ES $((ver / 10)).$((ver % 10))" >&2; exit 2; }
   n=$(grep -cE "^($(glob_re "$WHAT"))\$" "$MASTER")
   [ "$n" -le "$TRACE_MAX" ] || { echo "run-shim-zink.sh: '$WHAT' matches $n cases, --trace takes at most TRACE_MAX=$TRACE_MAX" >&2; exit 2; }
   rm -f "$OUT"/pandecode.dump*
   cd "$OUT" || exit 2
   LD_PRELOAD=$SHIM_LIB PANVK_DEBUG=trace${PANVK_DEBUG_EXTRA:+,$PANVK_DEBUG_EXTRA} \
      timeout "$TIMEOUT" "$bin" -n "$WHAT" --deqp-archive-dir="$(dirname "$bin")" "${DEQP_ARGS[@]}" \
      --deqp-log-filename="$OUT/TestResults.qpa" > "$OUT/stdout.log" 2> "$OUT/stderr.log"
   rc=$?
   echo "run-shim-zink.sh --trace: $WHAT ($n case(s) of the mustpass lists), $m exit status $rc"
   [ $rc -eq 124 ] && echo "  TIMEOUT after ${TIMEOUT}s"
   [ $rc -ge 128 ] && echo "  KILLED BY SIGNAL $((rc - 128)) (see $OUT/stderr.log)"
   grep -E '^ *(Pass|Fail|NotSupported|QualityWarning|CompatibilityWarning|InternalError|ResourceError|Crash) \(' "$OUT/stdout.log" \
      | sed 's/^ */  result: /' | sort | uniq -c | sed 's/^ */  /'
   grep -av 'Unknown DRM_IOCTL_PANFROST_GET_PARAM\|not a conformant\|overridden by environment' "$OUT/stderr.log" | tail -5 | sed 's/^/  stderr: /'
   "$ROOT/pandecode-check.sh" "$OUT" "$OUT/stderr.log"
   prc=$?
   echo "output: $OUT ($(du -sh "$OUT" | cut -f1); delete it when done)"
   [ $rc -ge 124 ] && exit 1
   [ $prc -eq 1 ] && exit 1
   exit 0
fi

if [ -f "$WHAT" ]; then
   LIST=$(readlink -f "$WHAT")
else
   LIST=$OUT/caselist.txt
   grep -E "^($(glob_re "$WHAT"))\$" "$MASTER" > "$LIST"
   [ -s "$LIST" ] || { echo "run-shim-zink.sh: '$WHAT' matches no case of the mustpass lists" >&2; exit 2; }
fi
echo "run-shim-zink.sh: $(wc -l < "$LIST") case(s)${FRACTION:+ (every ${FRACTION}th)}, $JOBS jobs, ${TIMEOUT}s/case"

SUITE=$OUT/suite.toml
: > "$SUITE"
: > "$OUT/not-run.txt"
[ -n "${SKIP:-}" ] && printf '%s\n' "$SKIP" > "$OUT/skips.txt"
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
   {
      echo "[[deqp]]"
      echo "deqp = $(q "$bin")"
      echo "caselists = [$(q "$OUT/caselist-$m.txt")]"
      printf 'deqp_args = ['
      sep=
      for a in "${DEQP_ARGS[@]}" "--deqp-archive-dir=$(dirname "$bin")"; do printf '%s%s' "$sep" "$(q "$a")"; sep=', '; done
      echo ']'
      echo "tests_per_group = $GROUP"
      [ -n "${SKIP:-}" ] && echo "skips = [$(q "$OUT/skips.txt")]"
      if [ "$chk" = check ]; then
         echo 'renderer_check = "zink.*MESA_PANVK"'
         [ -n "$SHA" ] && echo "version_check = $(q "git-$SHA")"
      fi
      echo
   } >> "$SUITE"
done
[ -s "$OUT/not-run.txt" ] && echo "run-shim-zink.sh: $(wc -l < "$OUT/not-run.txt") case(s) not run, their package needs a newer GLES: $OUT/not-run.txt"
[ -s "$SUITE" ] || { echo "run-shim-zink.sh: nothing to run" >&2; exit 2; }

if [ -z "${NO_SLOT:-}" ]; then
   mkdir -p "$WORK/locks"
   told=
   while :; do
      for i in 1 2; do
         exec {slot_fd}> "$WORK/locks/shim-slot-$i"
         flock -n "$slot_fd" && break 2
         exec {slot_fd}>&-
      done
      [ -n "$told" ] || { echo "run-shim-zink.sh: both shim slots busy, waiting..." >&2; told=1; }
      sleep 5
   done
fi

RUN=$OUT/deqp-runner
rm -rf "$RUN"
cd "$BG" || exit 2
start=$(date +%s)
nice -n 10 "$RUNNER" suite --suite "$SUITE" --output "$RUN" --jobs "$JOBS" --timeout "$TIMEOUT" \
   ${FRACTION:+--fraction "$FRACTION"} --env "LD_PRELOAD=$SHIM_LIB" > "$OUT/deqp-runner.log" 2>&1
rc=$?
tail -2 "$OUT/deqp-runner.log"
RES=$RUN/results.csv
[ -s "$RES" ] || { echo "run-shim-zink.sh: no results.csv (deqp-runner exit $rc), see $OUT/deqp-runner.log" >&2; exit 2; }
{
   echo "# $(date '+%F %T')  build=$B  gpu=$PAN_GPU_ID  cases=$(wc -l < "$RES")  $(( $(date +%s) - start )) s"
   echo "# $REND, $VERS${ES_OVERRIDE:+ (forced)}${GS_XFB:+, panvk_enable_gs_xfb}"
   cut -d, -f2 "$RES" | sort | uniq -c | awk '{printf "%-14s %d\n", $2, $1}'
} > "$OUT/summary.txt"
cat "$OUT/summary.txt"

# Reason of each crash: the last assert / panic / signal line of the log of
# its deqp process (deqp-runner keeps one log per crashed process and names
# the crashed case in it).
: > "$OUT/crash-reasons.txt"
awk -F, '$2 == "Crash" || $2 == "Timeout" || $2 == "Missing" {print $1 "," $2}' "$RES" | sort > "$OUT/bad.txt"
while IFS=, read -r t st; do
   log=$(grep -lF -- "$t" "$RUN"/*.log 2>/dev/null | head -1)
   why=
   [ -n "$log" ] && why=$(grep -aE 'Assertion|UNREACHABLE|panicked|Segmentation|signal|Aborted|util_vma_heap|VK_ERROR|MESA: error' "$log" | tail -1 | cut -c1-220)
   printf '%s\t%s\t%s\n' "$st" "$t" "${why:-no reason found in ${log:-any log}}" >> "$OUT/crash-reasons.txt"
done < "$OUT/bad.txt"
echo "Crash/Timeout/Missing ($(wc -l < "$OUT/bad.txt")): $OUT/crash-reasons.txt"
cut -f3 "$OUT/crash-reasons.txt" | sed -E 's/^[^:]*deqp[^:]*: //' | sort | uniq -c | sort -rn | head -20 | sed 's/^/  /'

cut -d, -f1 "$OUT/bad.txt" > "$OUT/new-crashes.txt"
: > "$OUT/worse-than-base.txt"
if [ -n "${BASE_RESULTS:-}" ]; then
   awk -F, 'NR == FNR {b[$1] = $2; next}
            ($1 in b) && b[$1] != $2 && ($2 == "Crash" || $2 == "Timeout" || $2 == "Missing" || b[$1] == "Pass") {
               print $1 ": " b[$1] " -> " $2 }' "$BASE_RESULTS" "$RES" > "$OUT/worse-than-base.txt"
   awk -F, 'NR == FNR {if ($2 == "Crash" || $2 == "Timeout" || $2 == "Missing") b[$1] = 1; next} !($1 in b)' \
      "$BASE_RESULTS" "$OUT/new-crashes.txt" > "$OUT/new-crashes.txt.tmp"
   mv "$OUT/new-crashes.txt.tmp" "$OUT/new-crashes.txt"
   echo "worse than $BASE_RESULTS ($(wc -l < "$OUT/worse-than-base.txt")): $OUT/worse-than-base.txt"
   head -20 "$OUT/worse-than-base.txt" | sed 's/^/  /'
fi
echo "output: $OUT ($(du -sh "$OUT" | cut -f1))"
status=0
[ -s "$OUT/new-crashes.txt" ] && status=1
[ -s "$OUT/worse-than-base.txt" ] && status=1
echo "run-shim-zink.sh: exit status $status"
exit $status
