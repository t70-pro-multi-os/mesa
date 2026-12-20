#!/bin/bash
# Build the offscreen GLES test (needs libegl-dev, libgles-dev; links the
# system's libglvnd, the Mesa build is chosen at run time by shim-gl-env.sh):
#   gles-smoke  direct/indexed/instanced/indirect draws, compute, MSAA FBOs,
#               texture uploads, readbacks (see the comment at its top)
#
#   build-gl.sh [outdir]   default ~/work/mesa-harness/bin/smoke
#
# The binary is linked under a temporary name and renamed, so a run that is
# using the old one is never disturbed.
set -euo pipefail
D=$(cd "$(dirname "$0")" && pwd)
WORK=${MESA_HARNESS_WORK:-$HOME/work/mesa-harness}
O=${1:-$WORK/bin/smoke}
mkdir -p "$O"
gcc -O1 -g -Wall -Wextra -Wno-unused-parameter -o "$O/.gles-smoke.$$" "$D/gles-smoke.c" -lEGL -lGLESv2
mv -f "$O/.gles-smoke.$$" "$O/gles-smoke"
echo built
