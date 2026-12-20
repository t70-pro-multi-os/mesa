#!/bin/bash
# run.sh <builddir> [gpu id] [extra heap draws]: build pvk-gs, run it on the shim under PANVK_DEBUG=trace with panvk_enable_gs_xfb=true, check the dumps. Summary of a chain: awk -f chain.awk <dump>
# pvk-gs and its SPIR-V are built into ~/work/mesa-harness/bin/foundation/jm-poly-chain-gs-test; OUT defaults to ~/work/mesa-harness/runs/jm-poly-chain-gs-test-<gpu> (MESA_HARNESS_WORK).
set -uo pipefail
D=$(cd "$(dirname "$(readlink -f "$0")")" && pwd)
R=$(cd "$D/../.." && pwd)
WORK=${MESA_HARNESS_WORK:-$HOME/work/mesa-harness}
O=$WORK/bin/foundation/jm-poly-chain-gs-test
B=$1; GPU=${2:-9093}; shift; shift || true
mkdir -p "$O" || exit 2
for s in gs.vert gs_static.geom gs_dyn.geom gs_layer.geom gs.frag plain.vert; do
   [ "$O/$s.spv" -nt "$D/$s" ] || glslangValidator -V --target-env vulkan1.1 -o "$O/$s.spv" "$D/$s" > /dev/null || exit 2
done
[ "$O/pvk-gs" -nt "$D/pvk-gs.c" ] || gcc -O1 -g -Wall -o "$O/pvk-gs" "$D/pvk-gs.c" -lvulkan || exit 2
# shellcheck disable=SC1091
PAN_GPU_ID=$GPU . "$R/shim-env.sh" "$B"
export PAN_GPU_ID=$GPU panvk_enable_gs_xfb=true
OUT=${OUT:-$WORK/runs/jm-poly-chain-gs-test-$GPU}
rm -rf "$OUT"; mkdir -p "$OUT"
LD_PRELOAD=$SHIM_LIB PANVK_DEBUG=trace${PANVK_DEBUG_EXTRA:+,$PANVK_DEBUG_EXTRA} PANDECODE_DUMP_FILE=$OUT/pandecode.dump \
   timeout 300 "$O/pvk-gs" "$O" "$@" > "$OUT/stdout.log" 2> "$OUT/stderr.log"
echo "exit $?"; cat "$OUT/stdout.log"; grep -v 'GET_PARAM 43\|not a conformant\|overridden by env' "$OUT/stderr.log" | tail -8
"$R/pandecode-check.sh" "$OUT" "$OUT/stderr.log"
