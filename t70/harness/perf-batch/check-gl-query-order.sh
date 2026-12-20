#!/bin/bash
# Order of GPU timestamps and compute work as the panfrost gallium driver
# submits them, on the drm-shim as Mali-G57 (v9, job manager).
#
#   check-gl-query-order.sh <builddir> [outdir]
#
# outdir defaults to ~/work/mesa-harness/runs/gl-query-order-<builddir name>.
# Runs gl-query-order (built from gl-query-order.c here into
# ~/work/mesa-harness/bin/perf-batch) with PAN_MESA_DEBUG=trace,
# which decodes every job chain when it is submitted, and turns the decoded
# chains into one line per scenario: T = timestamp write, C = compute job,
# D = vertex/tiler job, F = fragment job, I = the job of an indirect
# dispatch that the indirect-dispatch job (C) patches, one word per
# submitted chain.
# Checks:
#   - the timestamps and compute work of the query scenarios are submitted
#     in the order the GL calls asked for (elapsed: T C T C T, before:
#     C T C T, draws: T C T with the draws between the timestamps, copy:
#     T C T)
#   - the "chain" scenario (CHAIN dispatches without a barrier, default 300)
#     submits all of them, at most MAX_CHAIN (default 64) per job chain;
#     MAX_CHAIN=0 skips that check
#   - the "sizes" scenario (10 dispatches of 2^18 invocations, 2 indirect
#     dispatches, 2 small ones) is submitted as the chains in SIZES (default
#     "CCCC CCCC CC CI CI CC": at most 2^20 invocations per chain, an
#     indirect dispatch alone); SIZES= skips that check
# The shim executes nothing: the query results are not checked, only the
# order of submission. PAN_SHIM_DRIVER_MINOR=5 makes the shim report a
# kernel with the GPU timestamp, so that GL_EXT_disjoint_timer_query is
# exposed. PAN_MESA_DEBUG is passed on (trace,perf are added): with
# barrierflush, which submits every dispatch alone, set SIZES= as well.
# Exit status 0 only if every check holds.
set -uo pipefail
HERE=$(cd "$(dirname "$(readlink -f "$0")")" && pwd)
ROOT=$(dirname "$HERE")
WORK=${MESA_HARNESS_WORK:-$HOME/work/mesa-harness}
BIN=$WORK/bin/perf-batch
[ $# -ge 1 ] || { sed -n '2,32p' "$0" >&2; exit 2; }
B=$(readlink -f "$1")
OUT=${2:-$WORK/runs/gl-query-order-$(basename "$1")}
CHAIN=${CHAIN:-300}
MAX_CHAIN=${MAX_CHAIN:-64}
SIZES=${SIZES-CCCC CCCC CC CI CI CC}
mkdir -p "$OUT"
OUT=$(readlink -f "$OUT")

if ! [ -x "$BIN/gl-query-order" ] || [ "$HERE/gl-query-order.c" -nt "$BIN/gl-query-order" ]; then
   mkdir -p "$BIN" || exit 2
   gcc -O1 -g -Wall -Wextra -Wno-unused-parameter -o "$BIN/.gl-query-order.$$" \
      "$HERE/gl-query-order.c" -lEGL -lGLESv2 || exit 2
   mv -f "$BIN/.gl-query-order.$$" "$BIN/gl-query-order"
fi

# shellcheck disable=SC1091
PAN_GPU_ID=9093 . "$ROOT/shim-gl-env.sh" "$B"
export PAN_GPU_ID=9093 PAN_SHIM_DRIVER_MINOR=5
(cd "$OUT" && PAN_MESA_DEBUG=${PAN_MESA_DEBUG:+$PAN_MESA_DEBUG,}trace,perf \
   PANDECODE_DUMP_FILE=stderr LD_PRELOAD=$SHIM_LIB \
   timeout 300 "$BIN/gl-query-order" "$CHAIN" > "$OUT/stdout.log" 2> "$OUT/trace.log")
rc=$?
if [ $rc -ne 0 ] || ! grep -q '^gl-query-order: done' "$OUT/trace.log"; then
   echo "check-gl-query-order: the probe FAILED (exit $rc)"
   grep -v 'Unknown DRM_IOCTL_PANFROST_GET_PARAM' "$OUT/trace.log" | grep -v '^ ' | tail -5
   exit 1
fi

# One line per scenario: "<name> <chain> <chain> ...", a chain being the
# letters of its jobs.
awk '
   function flush_job() {
      if (type == "") return
      t = (type == "Compute") ? "C" : (type == "Write value") ? "T" :
          (type == "Fragment") ? "F" : (type == "Not started") ? "I" : "D"
      if (index_ == 1 || line == "") line = line (line == "" ? "" : " ") t
      else line = line t
      type = ""
   }
   /^@@ done / { flush_job(); print $3, line; line = ""; next }
   /^Job Header/ { flush_job(); inhdr = 1; next }
   inhdr && /^  Type: / { sub(/^  Type: /, ""); type = $0; next }
   inhdr && /^  Index: / { index_ = $2 + 0; inhdr = 0; next }
' "$OUT/trace.log" > "$OUT/order.txt"

fail=0
show() { printf '  %-8s %s\n' "$1" "$2"; }
while read -r name chains; do
   tc=$(tr -cd 'TC' <<< "$chains" | sed 's/./& /g; s/ $//')
   case $name in
      elapsed) want="T C T C T" ;;
      before)  want="C T C T" ;;
      draws)   want="T C T" ;;
      copy)    want="T C T" ;;
      chain)   want="" ;;
      setup)   show "$name" "$chains"; continue ;;
      sizes)   show "$name" "$chains"
               if [ -n "$SIZES" ] && [ "$chains" != "$SIZES" ]; then
                  echo "  FAIL sizes: submitted as '$chains', expected '$SIZES'"; fail=1
               fi
               continue ;;
      *)       want="?" ;;
   esac
   show "$name" "$chains"
   if [ "$name" = chain ]; then
      total=$(tr -cd 'C' <<< "$chains" | wc -c)
      longest=0
      for c in $chains; do [ ${#c} -gt "$longest" ] && longest=${#c}; done
      if [ "$total" -ne "$CHAIN" ]; then
         echo "  FAIL chain: $total compute jobs submitted, $CHAIN dispatched"; fail=1
      elif [ "$MAX_CHAIN" -gt 0 ] && [ "$longest" -gt "$MAX_CHAIN" ]; then
         echo "  FAIL chain: a job chain has $longest dispatches, more than $MAX_CHAIN"; fail=1
      fi
      continue
   fi
   if [ "$tc" != "$want" ]; then
      echo "  FAIL $name: timestamps and compute submitted as '$tc', the calls ask for '$want'"; fail=1
   fi
   if [ "$name" = draws ]; then
      # Vertex/tiler jobs between the first and the last timestamp.
      jobs=$(tr -d ' ' <<< "$chains")
      inner=${jobs#*T}; inner=${inner%T*}
      if [ "$(tr -cd 'D' <<< "$jobs")" != "$(tr -cd 'D' <<< "$inner")" ]; then
         echo "  FAIL draws: draws submitted outside the timestamps"; fail=1
      fi
   fi
done < "$OUT/order.txt"
[ "$(wc -l < "$OUT/order.txt")" -eq 7 ] || { echo "  FAIL: expected 7 scenarios"; fail=1; }

if [ $fail -eq 0 ]; then
   echo "check-gl-query-order: OK"
else
   echo "check-gl-query-order: FAILED (trace: $OUT/trace.log)"
fi
exit $fail
