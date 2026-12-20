#!/bin/bash
# run.sh <builddir> [gpu id] : pvk-clip on the shim under pandecode
# (pvk-clip from build.sh, in ~/work/mesa-harness/bin/notes/wave2/raster-clip-test;
# the dumps go to a new directory ~/work/mesa-harness/runs/pvk-clip.*)
set -uo pipefail
D=$(cd "$(dirname "$(readlink -f "$0")")" && pwd)
R=$(cd "$D/../../.." && pwd)
WORK=${MESA_HARNESS_WORK:-$HOME/work/mesa-harness}
O=$WORK/bin/notes/wave2/raster-clip-test
[ $# -ge 2 ] && export PAN_GPU_ID=$2
# shellcheck disable=SC1091
. "$R/shim-env.sh" "$1"
mkdir -p "$WORK/runs"
out=$(mktemp -d "$WORK/runs/pvk-clip.XXXXXX")
(cd "$out" && PANVK_DEBUG=trace PANDECODE_DUMP_FILE=$out/pandecode.dump shim "$O/pvk-clip") 2>&1 | grep -v GET_PARAM
echo "exit ${PIPESTATUS[0]}"
"$R/pandecode-check.sh" "$out" 2>&1 | tail -15
echo "dumps: $out"
