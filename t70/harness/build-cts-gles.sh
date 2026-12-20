#!/bin/bash
# Build the GLES/EGL modules of VK-GL-CTS vulkan-cts-1.4.7.1 (the checkout of
# build-cts.sh, ~/work/mesa-harness/deqp/src) for the surfaceless EGL target:
#
#   build-cts-gles.sh                  configure (first time) + build + drop objects
#   TARGETS=glcts build-cts-gles.sh    build only some of them
#
#   <deqp>/build-gles/modules/gles2/deqp-gles2     dEQP-GLES2.*
#   <deqp>/build-gles/modules/gles3/deqp-gles3     dEQP-GLES3.*
#   <deqp>/build-gles/modules/gles31/deqp-gles31   dEQP-GLES31.*
#   <deqp>/build-gles/external/openglcts/modules/glcts
#                                   KHR-GLES2/3/31/32, KHR-GLESEXT (the Khronos
#                                   conformance suite; also contains the dEQP
#                                   packages, but run-shim-gl.sh uses the
#                                   deqp-* binaries for those, as Mesa CI does)
#
# No deqp-egl: dEQP-EGL needs a window-system target of dEQP, the
# surfaceless target has no EGL platform ("EGL is not supported").
#
# The binaries link against the system's libglvnd (libEGL.so.1,
# libGLESv2.so.2); the Mesa build is picked at run time by
# __EGL_VENDOR_LIBRARY_FILENAMES (shim-gl-env.sh). Their data is copied next
# to each binary by the build; run them with --deqp-archive-dir=<the
# binary's directory> (run-shim-gl.sh does).
#
# Disk: no ccache (the shared Mesa cache stays warm for the Mesa builds), and
# object files, static libraries and precompiled headers are deleted after a
# successful link unless KEEP_OBJECTS=1, so only binaries + data +
# build.ninja stay. The deqp-gles* part alone: 976 steps, 5.5 min at -j4,
# 0.39 GB while building, 0.07 GB kept; glcts after that: 9 min, 0.61 GB
# while building, 0.3 GB kept (half of it the case lists in
# gl_cts/data/mustpass). A later run recompiles everything it
# builds. Binaries that are not in TARGETS are not relinked, so runs that use
# them are not disturbed.
#
# Takes one of the build slots of build.sh (~/work/mesa-harness/locks/build-slot-N) so that it
# never runs beside three Mesa builds. JOBS=4 (do not raise).
# <deqp> = DEQP_DIR, default ~/work/mesa-harness/deqp (MESA_HARNESS_WORK).
set -euo pipefail
WORK=${MESA_HARNESS_WORK:-$HOME/work/mesa-harness}
DEQP=${DEQP_DIR:-$WORK/deqp}
SRC=$DEQP/src
OUT=$DEQP/build-gles
ALL_TARGETS="deqp-gles2 deqp-gles3 deqp-gles31 glcts"
TARGETS=${TARGETS:-$ALL_TARGETS}

[ -d "$SRC/.git" ] || { echo "build-cts-gles.sh: no $SRC (run build-cts.sh first)" >&2; exit 2; }

if [ -z "${NO_SLOT:-}" ]; then
   mkdir -p "$WORK/locks"
   told=
   while :; do
      for i in 1 2 3 4; do
         exec {slot_fd}> "$WORK/locks/build-slot-$i"
         if flock -n "$slot_fd"; then
            echo "$$ cts-gles $(date +%T)" >&"$slot_fd"
            break 2
         fi
         exec {slot_fd}>&-
      done
      [ -n "$told" ] || { echo "build-cts-gles.sh: all build slots busy, waiting..." >&2; told=1; }
      sleep 5
   done
fi

# Configure with every target selected, so building a subset later never
# reconfigures.
if [ ! -e "$OUT/build.ninja" ] ||
   ! grep -qx "SELECTED_BUILD_TARGETS:STRING=$ALL_TARGETS" "$OUT/CMakeCache.txt"; then
   cmake -S "$SRC" -B "$OUT" -G Ninja -DCMAKE_BUILD_TYPE=Release \
      -DDEQP_TARGET=surfaceless -DSELECTED_BUILD_TARGETS="$ALL_TARGETS" \
      -DCMAKE_C_FLAGS=-w -DCMAKE_CXX_FLAGS=-w
fi

start=$(date +%s)
# shellcheck disable=SC2086
nice -n 10 ninja -C "$OUT" -j"${JOBS:-4}" $TARGETS
echo "build-cts-gles.sh: built $TARGETS in $(( $(date +%s) - start )) s, $(du -sh "$OUT" | cut -f1) with objects"

if [ -z "${KEEP_OBJECTS:-}" ]; then
   find "$OUT" -name '*.o' -path '*/CMakeFiles/*' -delete
   find "$OUT" -name '*.a' -delete
   find "$OUT" -name '*.gch' -delete
   echo "build-cts-gles.sh: objects, static libraries and precompiled headers removed, $(du -sh "$OUT" | cut -f1) left"
fi
ls -la "$OUT"/modules/gles2/deqp-gles2 "$OUT"/modules/gles3/deqp-gles3 "$OUT"/modules/gles31/deqp-gles31 \
   "$OUT"/external/openglcts/modules/glcts 2>&1
