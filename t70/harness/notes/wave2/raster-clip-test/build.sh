#!/bin/bash
# Build pvk-clip and its SPIR-V headers into
# ~/work/mesa-harness/bin/notes/wave2/raster-clip-test (MESA_HARNESS_WORK).
set -euo pipefail
D=$(cd "$(dirname "$0")" && pwd)
O=${MESA_HARNESS_WORK:-$HOME/work/mesa-harness}/bin/notes/wave2/raster-clip-test
mkdir -p "$O"
for s in clip0.vert clip2.vert clip5.vert clip8.vert col.frag early.frag read.frag mask.frag; do
   glslangValidator -V --target-env vulkan1.3 --vn ${s/./_} -o "$O/${s/./_}.h" "$D/$s" > /dev/null
done
gcc -O1 -g -Wall -I"$O" -o "$O/pvk-clip" "$D/pvk-clip.c" -lvulkan
echo built
