#!/bin/bash
# Assemble the offline test bundle for the tablet into ~/out/panvk-device-tests
# (or the given directory). Sources: device-bundle/ (run-on-device.sh,
# README.md), smoke/ (its programs built into ~/work/mesa-harness/bin/smoke),
# caselists/device/, caselists/gl-baseline.txt, the deqp-vk built by
# build-cts.sh, the glcts built by build-cts-gles.sh (both in DEQP_DIR,
# default ~/work/mesa-harness/deqp), deqp-runner, and the Khronos Vulkan
# loader and libglvnd of this builder (same Ubuntu 26.04 arm64 as the
# tablet's rootfs: glibc 2.43-2ubuntu2.7, libstdc++ 16, libglvnd 1.7.0 on
# both).
#
#   make-device-bundle.sh [dir]             everything
#   make-device-bundle.sh --gl-only [dir]   only the GL part (bin/glcts,
#                                           bin/gles-smoke, data/gl, lib/gl,
#                                           caselists/gl) and run-on-device.sh,
#                                           README.md, VERSION, SHA256SUMS of
#                                           an existing bundle; nothing else
#                                           is touched
#
# The bundle contains NO driver: the Mesa/PanVK build to test is passed to
# run-on-device.sh as an ICD json (device-driver.sh, with GL=1 also the GL
# driver next to it).
set -euo pipefail
ROOT=$(cd "$(dirname "$(readlink -f "$0")")" && pwd)
WORK=${MESA_HARNESS_WORK:-$HOME/work/mesa-harness}
SB=$WORK/bin/smoke
GL_ONLY=
if [ "${1:-}" = "--gl-only" ]; then
   GL_ONLY=1
   shift
fi
OUT=${1:-$HOME/out/panvk-device-tests}
DEQP=${DEQP_DIR:-$WORK/deqp}
CTS=$DEQP/build/external/vulkancts/modules/vulkan
GLCTS_DIR=$DEQP/build-gles/external/openglcts/modules

# GL part: glcts (dEQP-GLES2/3/31 and KHR-GLES* in one binary) with its
# archive dir, gles-smoke, libglvnd (the rootfs' libEGL.so.1 may resolve to
# the libhybris wrapper around the Android blob), and the case lists.
gl_part() {
   [ -x "$GLCTS_DIR/glcts" ] || { echo "no $GLCTS_DIR/glcts (run build-cts-gles.sh)" >&2; exit 2; }
   "$ROOT/smoke/build-gl.sh" "$SB" > /dev/null
   rm -rf "$OUT/bin/glcts" "$OUT/bin/gles-smoke" "$OUT/data/gl" "$OUT/lib/gl" "$OUT/caselists/gl" \
      "$OUT/src/gles-smoke.c"
   mkdir -p "$OUT/bin" "$OUT/data/gl" "$OUT/lib/gl" "$OUT/caselists/gl" "$OUT/src"
   strip -o "$OUT/bin/glcts" "$GLCTS_DIR/glcts"
   strip -o "$OUT/bin/gles-smoke" "$SB/gles-smoke"
   cp "$ROOT/smoke/gles-smoke.c" "$OUT/src/"
   mkdir -p "$OUT/data/gl/gl_cts"
   (cd "$GLCTS_DIR/gl_cts" && tar --exclude=data/mustpass -cf - data) | tar -xf - -C "$OUT/data/gl/gl_cts"
   for m in gles2 gles3 gles31; do
      (cd "$GLCTS_DIR" && tar --exclude=CMakeFiles --exclude=cmake_install.cmake -cf - "$m") | tar -xf - -C "$OUT/data/gl"
   done
   for l in libEGL.so.1 libGLESv2.so.2 libGLdispatch.so.0; do
      cp -L "/usr/lib/aarch64-linux-gnu/$l" "$OUT/lib/gl/$l"
   done
   # dEQP dlopens these names; run-on-device.sh recreates them if lost
   ln -s libEGL.so.1 "$OUT/lib/gl/libEGL.so"
   ln -s libGLESv2.so.2 "$OUT/lib/gl/libGLESv2.so"
   # gl-main: the shim's GL baseline list; gl-smoke: a few hundred of its
   # cases (info, draws, indirect draws, compute, MSAA, FBOs, compressed
   # textures, API groups) for a first contact.
   cp "$ROOT/caselists/gl-baseline.txt" "$OUT/caselists/gl/gl-main.txt"
   sel() { grep -E "$1" "$ROOT/caselists/gl-baseline.txt" | awk -v n="${2:-1}" '(NR - 1) % n == 0' || true; }
   {
      sel '^dEQP-GLES(2|3|31)\.info\.'
      sel '^dEQP-GLES(2|3)\.functional\.draw\.' 8
      sel '^dEQP-GLES31\.functional\.draw_indirect\.' 4
      sel '^dEQP-GLES31\.functional\.compute\.basic\.'
      sel '^dEQP-GLES3\.functional\.multisample\.fbo_4_samples\.'
      sel '^dEQP-GLES3\.functional\.fbo\.' 4
      sel '^dEQP-GLES3\.functional\.texture\.compressed\.' 8
      sel '^dEQP-GLES(3|31)\.functional\.(state_query|negative_api|implementation_limits)\.' 10
      sel '^KHR-GLES31\.core\.compute_shader\.'
   } > "$OUT/caselists/gl/gl-smoke.txt"
   # renamed into place: a run-on-device.sh that is running keeps its file
   for f in run-on-device.sh README.md; do
      cp "$ROOT/device-bundle/$f" "$OUT/.$f.$$"
      mv -f "$OUT/.$f.$$" "$OUT/$f"
   done
   chmod +x "$OUT/run-on-device.sh" "$OUT/bin/glcts" "$OUT/bin/gles-smoke"
}

version_gl() {
   echo "glcts: VK-GL-CTS $(git -C "$DEQP/src" describe --tags 2>/dev/null) (dEQP-GLES2/3/31, KHR-GLES*)"
   echo "libglvnd: $(dpkg-query -W -f='${Version}' libglvnd0)"
}

checksums() {
   (cd "$OUT" && find . -path ./drivers -prune -o -type f ! -name SHA256SUMS -print0 | sort -z | xargs -0 sha256sum > SHA256SUMS)
   du -sh "$OUT"
   du -sh "$OUT"/* | sort -rh
}

if [ -n "$GL_ONLY" ]; then
   [ -s "$OUT/VERSION" ] || { echo "no bundle in $OUT (run make-device-bundle.sh first)" >&2; exit 2; }
   gl_part
   { grep -vE '^(glcts|libglvnd): ' "$OUT/VERSION"; version_gl; } > "$OUT/VERSION.tmp"
   mv "$OUT/VERSION.tmp" "$OUT/VERSION"
   checksums
   exit 0
fi

[ -x "$CTS/deqp-vk" ] || { echo "no $CTS/deqp-vk (run build-cts.sh)" >&2; exit 2; }
"$ROOT/smoke/build.sh" "$SB" > /dev/null

rm -rf "$OUT/bin" "$OUT/lib" "$OUT/data" "$OUT/caselists" "$OUT/smoke" "$OUT/src"
mkdir -p "$OUT/bin" "$OUT/lib" "$OUT/data" "$OUT/caselists" "$OUT/smoke" "$OUT/src"

strip -o "$OUT/bin/deqp-vk" "$CTS/deqp-vk"
strip -o "$OUT/bin/deqp-runner" "$HOME/.cargo/bin/deqp-runner"
strip -o "$OUT/bin/pvk-tri" "$SB/pvk-tri"
strip -o "$OUT/bin/pvk-smoke" "$SB/pvk-smoke"

# Khronos loader (the tablet's libvulkan.so.1 is the libhybris wrapper).
cp -L /usr/lib/aarch64-linux-gnu/libvulkan.so.1 "$OUT/lib/libvulkan.so.1"
# Anything else deqp-vk links that is not part of the tablet's base system.
ldd "$OUT/bin/deqp-vk" | awk '$3 ~ /^\// {print $1, $3}' > "$OUT/lib/deqp-vk-needs.txt"

# deqp-vk data (archive dir): <data>/vulkan/...
cp -rL "$CTS/vulkan" "$OUT/data/vulkan"
find "$OUT/data" \( -name CMakeFiles -o -name '*.cmake' -o -name Makefile \) -prune -exec rm -rf {} +

cp "$ROOT"/caselists/device/*.txt "$OUT/caselists/"
cp "$SB"/*.spv "$OUT/smoke/"
cp "$ROOT"/smoke/{pvk-tri.c,pvk-smoke.c,pvk_tri.vert,pvk_tri.frag,pvk_tri.comp,tri.vert,tri.frag,mv.vert,mv.frag,fill.comp,build.sh} "$OUT/src/"
cp "$ROOT/device-bundle/run-on-device.sh" "$ROOT/device-bundle/README.md" "$OUT/"
chmod +x "$OUT/run-on-device.sh" "$OUT"/bin/*
gl_part

{
   echo "panvk-device-tests $(date '+%F %T')"
   echo "deqp-vk: VK-GL-CTS $(git -C "$DEQP/src" describe --tags 2>/dev/null)"
   echo "deqp-runner: $("$HOME/.cargo/bin/deqp-runner" --version 2>/dev/null | head -1)"
   echo "loader: $(dpkg-query -W -f='${Package} ${Version}' libvulkan1)"
   echo "built on: $(. /etc/os-release; echo "$PRETTY_NAME"), glibc $(dpkg-query -W -f='${Version}' libc6)"
   version_gl
} > "$OUT/VERSION"
checksums
