#!/bin/bash
# Build pvk-tess-xfb and its SPIR-V headers into
# ~/work/mesa-harness/bin/notes/wave2/tess-xfb-test (MESA_HARNESS_WORK).
set -euo pipefail
D=$(cd "$(dirname "$0")" && pwd)
O=${MESA_HARNESS_WORK:-$HOME/work/mesa-harness}/bin/notes/wave2/tess-xfb-test
mkdir -p "$O"
G="glslangValidator -V --target-env vulkan1.3"
$G --vn t_vert -o "$O/t_vert.h" "$D/t.vert" > /dev/null
$G --vn t_tesc -o "$O/t_tesc.h" "$D/t.tesc" > /dev/null
$G --vn t_frag -o "$O/t_frag.h" "$D/t.frag" > /dev/null
for d in tri iso pt; do
   tri=1; [ $d = iso ] && tri=0
   $G -DTRI=$tri --vn ${d}_tese -o "$O/${d}_tese.h" "$D/$d.tese" > /dev/null
   $G -DTRI=$tri -DXFB --vn ${d}_xfb_tese -o "$O/${d}_xfb_tese.h" "$D/$d.tese" > /dev/null
done
gcc -O1 -g -Wall -I"$O" -o "$O/pvk-tess-xfb" "$D/pvk-tess-xfb.c" -lvulkan
echo built
