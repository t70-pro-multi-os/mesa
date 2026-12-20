#!/bin/bash
# run.sh <builddir> <outdir> <pvk-tess-xfb arguments> : one draw on the shim
# under pandecode, with panvk_enable_gs_xfb=true (pvk-tess-xfb from build.sh,
# in ~/work/mesa-harness/bin/notes/wave2/tess-xfb-test)
set -uo pipefail
D=$(cd "$(dirname "$(readlink -f "$0")")" && pwd)
R=$(cd "$D/../../.." && pwd)
O=${MESA_HARNESS_WORK:-$HOME/work/mesa-harness}/bin/notes/wave2/tess-xfb-test
B=$1; out=$2; shift 2
# shellcheck disable=SC1091
. "$R/shim-env.sh" "$B"
mkdir -p "$out"
(cd "$out" && panvk_enable_gs_xfb=true PANVK_DEBUG=trace PANDECODE_DUMP_FILE=$out/pandecode.dump \
   shim "$O/pvk-tess-xfb" "$@" 2> stderr.log)
echo "exit $?"
grep -v GET_PARAM "$out/stderr.log" | head -5
"$R/pandecode-check.sh" "$out" "$out/stderr.log" 2>&1 | tail -15
