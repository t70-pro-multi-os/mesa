#!/bin/bash
# Build the panfrost measurement tools of this directory into <outdir>
# (needs gcc, glslangValidator, libvulkan-dev, libegl-dev, libgles-dev):
#
#   build.sh <outdir>
#
#   libpan_ioctl_count.so  LD_PRELOAD counter of DRM ioctls and mmaps
#   pvk-recbench           Vulkan command recording cost
#   pgl-frames             GL frame workloads: flush reasons, blits and
#                          ioctls per frame
#   pan-shaderdb           shader statistics and compile time of
#                          .shader_test files through the GL driver
#
# capture-shaders.sh, shaderdb-compare.py and bench-table.py run from here.
#
# The programs link the system's loaders (libvulkan, libglvnd); the Mesa
# build they run on is chosen at run time (see README.md).
set -euo pipefail
D=$(cd "$(dirname "$0")" && pwd)
OUT=${1:?usage: build.sh <outdir>}
mkdir -p "$OUT"
OUT=$(cd "$OUT" && pwd)

CFLAGS=(-O2 -g -Wall -Wextra -Wno-unused-parameter -I"$D" -I"$OUT")

gcc "${CFLAGS[@]}" -fPIC -shared -fvisibility=hidden \
   -o "$OUT/libpan_ioctl_count.so" "$D/pan_ioctl_count.c" -ldl -lpthread

for s in vert frag; do
   glslangValidator -V --target-env vulkan1.1 --vn "pvk_recbench_$s" \
      -o "$OUT/pvk_recbench_$s.h" "$D/pvk_recbench.$s" > /dev/null
done
gcc "${CFLAGS[@]}" -o "$OUT/pvk-recbench" "$D/pvk_recbench.c" -lvulkan -ldl

gcc "${CFLAGS[@]}" -o "$OUT/pgl-frames" "$D/pgl_frames.c" \
   -lEGL -lGLESv2 -ldl -lm
gcc "${CFLAGS[@]}" -o "$OUT/pan-shaderdb" "$D/pan_shaderdb.c" -lEGL -lGLESv2
echo "built in $OUT"
