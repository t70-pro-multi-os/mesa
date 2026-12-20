#!/bin/bash
# Build the test programs of this folder (needs glslangValidator,
# libvulkan-dev, libegl-dev, libgles-dev):
#   pvk-resubmit  one command buffer with indirect draws, per-instance
#                 attributes and an indirect dispatch, submitted three times
#                 (SPIR-V compiled in, standalone)
#   pvk-idvs      the draws of idvs/cases.txt through Vulkan
#   gl-idvs       the same draws through GLES 3.1 (EGL surfaceless)
#   pan-params    what the panfrost kernel driver reports about the GPU
#                 (uAPI headers from a Mesa tree: MESA_SRC, default ~/src/mesa)
#
#   build.sh [outdir]      default ~/work/mesa-harness/bin/hw-hardening
#
# The programs and the SPIR-V headers of pvk-resubmit go to <outdir>; the
# SPIR-V of the idvs shaders and a copy of idvs/cases.txt to <outdir>/idvs,
# the directory pvk-idvs reads. gl-idvs reads the GLSL of idvs/ here.
set -euo pipefail
D=$(cd "$(dirname "$0")" && pwd)
WORK=${MESA_HARNESS_WORK:-$HOME/work/mesa-harness}
O=${1:-$WORK/bin/hw-hardening}
MESA_SRC=${MESA_SRC:-$HOME/src/mesa}
mkdir -p "$O/idvs"
for s in vert frag comp; do
   glslangValidator -V --target-env vulkan1.1 --vn pvk_resubmit_$s \
      -o "$O/pvk_resubmit_$s.h" "$D/pvk_resubmit.$s" > /dev/null
done
gcc -O1 -g -Wall -Wextra -Wno-unused-parameter -I"$O" -o "$O/pvk-resubmit" "$D/pvk-resubmit.c" -lvulkan

# The idvs shaders have no #version line: GLES gets "#version 310 es" at run
# time, Vulkan gets "#version 450" here. VID is the vertex index.
tmp=$(mktemp -d)
for f in "$D"/idvs/c*.vert "$D"/idvs/c*.frag; do
   ext=${f##*.}
   { echo '#version 450'; echo '#define VID gl_VertexIndex'; cat "$f"; } > "$tmp/s.$ext"
   glslangValidator -V --target-env vulkan1.1 -o "$O/idvs/$(basename "$f").spv" "$tmp/s.$ext" > /dev/null
done
rm -rf "$tmp"
cp "$D/idvs/cases.txt" "$O/idvs/cases.txt"
gcc -O1 -g -Wall -Wextra -Wno-unused-parameter -o "$O/pvk-idvs" "$D/pvk-idvs.c" -lvulkan
gcc -O1 -g -Wall -Wextra -Wno-unused-parameter -o "$O/gl-idvs" "$D/gl-idvs.c" -lEGL -lGLESv2
gcc -O1 -g -Wall -Wextra -I"$MESA_SRC/include" -I"$MESA_SRC/include/drm-uapi" \
   -o "$O/pan-params" "$D/pan-params.c"
echo built
