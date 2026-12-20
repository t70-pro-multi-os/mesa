#!/bin/bash
# Offscreen PanVK smoke test on the panfrost drm-shim.
#
#   smoke.sh <builddir> [outdir]
#
# Runs smoke/pvk-smoke (texture upload, fill, compute direct/indirect, direct/
# indexed/indirect/instanced draws, points, lines, occlusion queries, 4x MSAA
# + resolve, 2-view multiview, layered clear, blit, clear, readback, two
# submits) three times on the shim:
#   1. as Mali-G57 (0x9093, v9 JM)           - must print "pvk-smoke: OK"
#   2. same with PANVK_DEBUG=trace           - pandecode-check.sh must be clean
#   3. as G52 (0x7212, v7) and G610 (0xa867, v10) - must still be OK (the v9
#      work shares files with Bifrost JM and CSF)
# Exit status 0 only if all of that holds. Nothing executes on the shim, so
# the printed readback values are zero; pixels are "to verify on device".
# smoke/build.sh builds pvk-smoke and its SPIR-V into ~/work/mesa-harness/bin/smoke
# on first use; outdir defaults to ~/work/mesa-harness/runs/smoke-<build>-<time>.
#
# Environment: GPUS="9093 7212 a867" (first one is the traced one),
# MESA_HARNESS_WORK=~/work/mesa-harness.
set -uo pipefail
ROOT=$(cd "$(dirname "$(readlink -f "$0")")" && pwd)
WORK=${MESA_HARNESS_WORK:-$HOME/work/mesa-harness}
[ $# -ge 1 ] || { sed -n '2,20p' "$0" >&2; exit 2; }
B=$1
OUT=${2:-$WORK/runs/smoke-$(basename "$B")-$(date +%m%d-%H%M%S)}
GPUS=${GPUS:-9093 7212 a867}
SM=$ROOT/smoke
SB=$WORK/bin/smoke

[ -x "$SB/pvk-smoke" ] && [ "$SB/pvk-smoke" -nt "$SM/pvk-smoke.c" ] || "$SM/build.sh" "$SB" > /dev/null || exit 2
mkdir -p "$OUT"
OUT=$(readlink -f "$OUT")
fail=0
first=1
for gpu in $GPUS; do
   # shellcheck disable=SC1091
   PAN_GPU_ID=$gpu . "$ROOT/shim-env.sh" "$B"
   export PAN_GPU_ID=$gpu
   [ -e "$SHIM_LIB" ] || exit 2
   echo "== GPU id $gpu"
   LD_PRELOAD=$SHIM_LIB timeout 300 "$SB/pvk-smoke" "$SB" > "$OUT/smoke-$gpu.log" 2>&1
   rc=$?
   cat "$OUT/smoke-$gpu.log"
   if [ $rc -ne 0 ] || ! grep -q 'pvk-smoke: OK' "$OUT/smoke-$gpu.log"; then
      echo "smoke.sh: FAILED on $gpu (exit $rc)"
      fail=1
   fi
   if [ -n "$first" ]; then
      first=
      echo "== GPU id $gpu, PANVK_DEBUG=trace"
      mkdir -p "$OUT/trace-$gpu"
      rm -f "$OUT/trace-$gpu"/pandecode.dump*
      LD_PRELOAD=$SHIM_LIB PANVK_DEBUG=trace PANDECODE_DUMP_FILE=$OUT/trace-$gpu/pandecode.dump \
         timeout 300 "$SB/pvk-smoke" "$SB" > "$OUT/trace-$gpu/stdout.log" 2> "$OUT/trace-$gpu/stderr.log"
      rc=$?
      if [ $rc -ne 0 ]; then
         echo "smoke.sh: traced run FAILED (exit $rc)"
         tail -5 "$OUT/trace-$gpu/stderr.log"
         fail=1
      fi
      "$ROOT/pandecode-check.sh" "$OUT/trace-$gpu" "$OUT/trace-$gpu/stderr.log" || fail=1
   fi
done
echo "output: $OUT"
[ $fail -eq 0 ] && echo "smoke.sh: ALL OK" || echo "smoke.sh: FAILED"
exit $fail
