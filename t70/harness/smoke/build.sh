#!/bin/bash
# Build the offscreen PanVK tests (needs glslangValidator, libvulkan-dev):
#   pvk-smoke  many command types in one frame (reads *.spv from a directory)
#   pvk-tri    clear / triangle / compute with self-checks (SPIR-V compiled in)
#
#   build.sh [outdir]      default ~/work/mesa-harness/bin/smoke
#
# The programs, the *.spv files pvk-smoke reads (run it as
# `pvk-smoke <outdir>`) and the SPIR-V headers of pvk-tri go to <outdir>.
set -euo pipefail
D=$(cd "$(dirname "$0")" && pwd)
WORK=${MESA_HARNESS_WORK:-$HOME/work/mesa-harness}
O=${1:-$WORK/bin/smoke}
mkdir -p "$O"
for s in tri.vert tri.frag mv.vert mv.frag fill.comp; do
   glslangValidator -V --target-env vulkan1.1 -o "$O/$s.spv" "$D/$s" > /dev/null
done
gcc -O1 -g -Wall -o "$O/pvk-smoke" "$D/pvk-smoke.c" -lvulkan
for s in vert frag comp; do
   glslangValidator -V --target-env vulkan1.1 --vn pvk_tri_$s -o "$O/pvk_tri_$s.h" "$D/pvk_tri.$s" > /dev/null
done
gcc -O1 -g -Wall -I"$O" -o "$O/pvk-tri" "$D/pvk-tri.c" -lvulkan
echo built
