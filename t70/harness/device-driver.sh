#!/bin/bash
# Put the PanVK driver of a build.sh build into the device bundle, so the
# tablet can test it without a Debian package:
#
#   device-driver.sh <builddir> [name]
#   GL=1 device-driver.sh <builddir> [name]     also the GL driver
#
# writes ~/out/panvk-device-tests/drivers/<name>/
#   libvulkan_panfrost.so   (debug info stripped unless KEEP_DEBUG=1; ~190 MB with)
#   panfrost_icd.json       (library_path relative to the json)
#   INFO                    (commit, branch, build options)
# and with GL=1 (for branches that change the gallium driver, libpan,
# genxml, the compiler or src/poly) drivers/<name>/gl/:
#   libgallium-*.so, libEGL_mesa.so.0   (debug info stripped; about 27 MB)
#   egl_vendor.json         glvnd vendor file; run-on-device.sh finds it next
#                           to the ICD json and puts gl/ first in
#                           LD_LIBRARY_PATH, so library_path is a bare name
# <name> defaults to "<branch>-<short sha>" of the build's source tree (the
# "source" directory of <builddir>/meson-info/meson-info.json).
#
# The driver only links libdrm, zlib, zstd, libudev, expat, libstdc++ and
# glibc in an offscreen-only build. Wayland builds also use the system's
# Wayland libraries. The INFO file records the actual build configuration.
# On the tablet:  sudo ./run-on-device.sh drivers/<name>/panfrost_icd.json
# (the GL stages run when drivers/<name>/gl/egl_vendor.json exists)
set -euo pipefail
B=$(readlink -f "${1:?usage: device-driver.sh <builddir> [name]}")
SRC=$(sed -n 's/.*"source": *"\([^"]*\)".*/\1/p' "$B/meson-info/meson-info.json" 2>/dev/null | head -1 || true)
[ -n "$SRC" ] || { echo "device-driver.sh: $B is not a meson build directory" >&2; exit 2; }
OUT=${BUNDLE:-$HOME/out/panvk-device-tests}
LIB=$B/src/panfrost/vulkan/libvulkan_panfrost.so
GBM=
[ -e "$LIB" ] || { echo "no $LIB" >&2; exit 2; }
config=$(python3 -c '
import json
import sys

options = {option["name"]: option["value"] for option in json.load(sys.stdin)}
for name in ("buildtype", "b_ndebug", "platforms", "gbm", "gallium-drivers", "vulkan-drivers"):
    value = options[name]
    if isinstance(value, list):
        value = ",".join(value)
    print(f"{name}: {value}")
' < "$B/meson-info/intro-buildoptions.json")
commit=$(git -C "$SRC" rev-parse HEAD)
sha=$(git -C "$SRC" rev-parse --short "$commit")
version_tag="(git-${commit:0:10})"
if ! strings "$LIB" | grep -F "$version_tag" >/dev/null; then
   echo "device-driver.sh: $LIB does not identify source commit $commit; rebuild it first" >&2
   exit 2
fi
if [ -n "${GL:-}" ]; then
   GLLIB=$(ls "$B"/src/gallium/targets/dri/libgallium-*.so 2>/dev/null | head -1)
   [ -n "$GLLIB" ] && [ -e "$B/src/egl/libEGL_mesa.so.0" ] || { echo "no GL driver in $B" >&2; exit 2; }
   if ! strings "$GLLIB" | grep -F "$version_tag" >/dev/null; then
      echo "device-driver.sh: $GLLIB does not identify source commit $commit; rebuild it first" >&2
      exit 2
   fi
   if readelf -d "$B/src/egl/libEGL_mesa.so.0" | grep -F '[libgbm.so.1]' >/dev/null; then
      GBM=$B/src/gbm/libgbm.so.1
      GBM_BACKEND=$B/src/gbm/backends/dri/dri_gbm.so
      [ -f "$GBM" ] && [ -f "$GBM_BACKEND" ] || {
         echo "device-driver.sh: missing matching GBM library or backend in $B" >&2
         exit 2
      }
   fi
fi
branch=$(git -C "$SRC" rev-parse --abbrev-ref HEAD | tr '/' '-')
NAME=${2:-$branch-$sha}
DST=$OUT/drivers/$NAME
mkdir -p "$DST"
if [ -n "${KEEP_DEBUG:-}" ]; then
   cp "$LIB" "$DST/libvulkan_panfrost.so"
else
   strip --strip-debug -o "$DST/libvulkan_panfrost.so" "$LIB"
fi
api=$(sed -n 's/.*"api_version"[^"]*"\([^"]*\)".*/\1/p' "$B/src/panfrost/vulkan/panfrost_devenv_icd.aarch64.json")
cat > "$DST/panfrost_icd.json" <<JSON
{
    "ICD": {
        "api_version": "$api",
        "library_arch": "64",
        "library_path": "./libvulkan_panfrost.so"
    },
    "file_format_version": "1.0.1"
}
JSON
if [ -n "${GL:-}" ]; then
   mkdir -p "$DST/gl"
   strip --strip-debug -o "$DST/gl/$(basename "$GLLIB")" "$GLLIB"
   strip --strip-debug -o "$DST/gl/libEGL_mesa.so.0" "$B/src/egl/libEGL_mesa.so.0"
   if [ -n "${GBM:-}" ]; then
      mkdir -p "$DST/gl/gbm"
      strip --strip-debug -o "$DST/gl/libgbm.so.1" "$GBM"
      strip --strip-debug -o "$DST/gl/gbm/dri_gbm.so" "$GBM_BACKEND"
   fi
   cat > "$DST/gl/egl_vendor.json" <<JSON
{
    "file_format_version" : "1.0.0",
    "ICD" : {
        "library_path" : "libEGL_mesa.so.0"
    }
}
JSON
fi
{
   echo "branch: $(git -C "$SRC" rev-parse --abbrev-ref HEAD)"
   echo "commit: $(git -C "$SRC" log -1 --format='%H %s' "$commit")"
   echo "dirty:  $(git -C "$SRC" status --porcelain --untracked-files=no | wc -l) modified tracked file(s)"
   echo "built:  $(date -r "$LIB" '+%F %T')"
   printf '%s\n' "$config"
   echo "sha256: $(sha256sum "$DST/libvulkan_panfrost.so" | cut -d' ' -f1)"
   if [ -d "$DST/gl" ]; then
      echo "gl:     $(cd "$DST/gl" && ls lib*.so* | tr '\n' ' ')$version_tag"
      (cd "$DST/gl" && sha256sum lib*.so*) | sed 's/^/sha256: /'
      if [ -n "${GBM:-}" ]; then
         (cd "$DST/gl" && sha256sum gbm/dri_gbm.so) | sed 's/^/sha256: /'
      fi
   fi
} > "$DST/INFO"
cat "$DST/INFO"
du -sh "$DST"
