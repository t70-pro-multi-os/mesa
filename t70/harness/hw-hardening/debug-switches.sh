#!/bin/bash
# Run a Vulkan test program on the shim (G57) under pandecode with each of the
# job ordering switches of PanVK's job manager backend (PANVK_DEBUG
# jm_no_prefetch, jm_flush, jm_split; jm/panvk_cmd_jobs.h), check the dumps
# and print what changed in the job chains.
#
#   debug-switches.sh <builddir> <outdir> [program args...]
#
# Default program: pvk-smoke of ~/work/mesa-harness/bin/smoke with that
# directory as its argument, as smoke.sh runs it (smoke/build.sh builds it).
# Per switch set: <outdir>/<set>/ (pandecode dumps, stdout/stderr,
# check.txt). Exit status 1 if a run failed or a dump did not decode cleanly.
set -uo pipefail
ROOT=$(cd "$(dirname "$(readlink -f "$0")")/.." && pwd)
SB=${MESA_HARNESS_WORK:-$HOME/work/mesa-harness}/bin/smoke
B=${1:?usage: debug-switches.sh <builddir> <outdir> [program args...]}
OUT=${2:?usage: debug-switches.sh <builddir> <outdir> [program args...]}
shift 2
[ $# -gt 0 ] || set -- "$SB/pvk-smoke" "$SB"
SETS=${SETS:-"base jm_no_prefetch jm_flush jm_split jm_no_prefetch,jm_flush,jm_split"}

# shellcheck disable=SC1091
. "$ROOT/shim-env.sh" "$B"
mkdir -p "$OUT"
fail=0
for s in $SETS; do
   d=$OUT/${s//,/+}
   mkdir -p "$d"
   rm -f "$d"/pandecode.dump*
   dbg=trace
   [ "$s" = base ] || dbg=trace,$s
   LD_PRELOAD=$SHIM_LIB PANVK_DEBUG=$dbg PANDECODE_DUMP_FILE=$d/pandecode.dump \
      timeout 600 "$@" > "$d/stdout.log" 2> "$d/stderr.log"
   rc=$?
   "$ROOT/pandecode-check.sh" "$d" "$d/stderr.log" > "$d/check.txt"
   crc=$?
   jobs=$(grep -A12 '^ *Job Header' "$d"/pandecode.dump* 2>/dev/null |
          grep -o 'Type: [A-Za-z ]*$' | sort | uniq -c |
          awk '{n=$1; $1=""; printf "%s%s=%d", sep, substr($0, 8), n; sep=", "}')
   sp=$(cat "$d"/pandecode.dump* 2>/dev/null | grep -c 'Suppress Prefetch: true')
   printf '%-40s exit %d, decode %s, %s, suppress prefetch %d\n' "$s" "$rc" \
      "$([ $crc -eq 0 ] && echo clean || echo ERRORS)" "$jobs" "$sp"
   if [ $rc -ne 0 ] || [ $crc -ne 0 ]; then
      fail=1
      tail -5 "$d/stderr.log"
      grep -A5 'ERRORS' "$d/check.txt"
   fi
done
exit $fail
