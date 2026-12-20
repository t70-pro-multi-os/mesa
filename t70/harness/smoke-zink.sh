#!/usr/bin/env bash
# Zink on PanVK on the Mali-G57 drm-shim: which GL / GLES version it reaches
# and what holds the next ones back.
#
#   smoke-zink.sh <builddir> [outdir]      (a build with -Dgallium-drivers=panfrost,zink)
#
# 1. smoke/egl-info with MESA_LOADER_DRIVER_OVERRIDE=zink, ES and desktop
#    contexts, with PanVK's defaults and with panvk_enable_gs_xfb=true (the
#    driconf that holds PanVK's experimental v9 features): renderer must be
#    Zink on PanVK, a small FBO clear must go through without a GL error.
# 2. smoke/zink-req.py: the same contexts with the version forced to GL 4.6 /
#    ES 3.2, compared with the requirements of src/mesa/main/version.c: the
#    extensions and limits each version still lacks, and the PanVK feature
#    behind each.
# 3. smoke/gl21-zink (desktop GL 2.1 compatibility scene: the legacy paths
#    Zink converts or lowers) on the system llvmpipe as reference, through
#    Zink with both settings, and once more with PANVK_DEBUG=trace and
#    pandecode-check.sh on the dumps. Zink's "Incorrect rendering will
#    happen" warnings (Vulkan features it has no fallback for) are listed.
# 4. When the ES context reaches 3.1, smoke/gles-smoke (the GLES 3.1 scene of
#    smoke-gl.sh) through Zink, then once more with PANVK_DEBUG=trace and
#    pandecode-check.sh on the dumps.
# Ends with "smoke-zink.sh: ALL OK" or the list of what failed.
# The shim executes nothing: versions, extension lists, GL errors, crashes
# and pandecode are the signal, pixels are not.
# outdir defaults to ~/work/mesa-harness/runs/smoke-zink-<build>-<time>
# (MESA_HARNESS_WORK); gles-smoke is built into its bin/smoke on first use.
set -uo pipefail

ROOT=$(cd "$(dirname "$(readlink -f "$0")")" && pwd)
WORK=${MESA_HARNESS_WORK:-$HOME/work/mesa-harness}
B=$(readlink -f "${1:?usage: smoke-zink.sh <builddir> [outdir]}")
OUT=${2:-$WORK/runs/smoke-zink-$(basename "$1")-$(date +%m%d-%H%M%S)}
mkdir -p "$OUT"
OUT=$(readlink -f "$OUT")
SRC=$(sed -n 's/.*"source": *"\([^"]*\)".*/\1/p' "$B/meson-info/meson-info.json" | head -1)

[ -d "$B/src/gallium/drivers/zink" ] ||
   { echo "smoke-zink.sh: $B has no Zink (MESON_ARGS='-Dgallium-drivers=panfrost,zink' at the first build.sh)" >&2; exit 2; }
gcc -Wall -Wextra -o "$OUT/egl-info" "$ROOT/smoke/egl-info.c" -lEGL -lGLESv2 || exit 2
export PAN_GPU_ID=${PAN_GPU_ID:-9093}
# The shim poses as panfrost 1.1 unless told otherwise; the tablet's kernel
# has 1.6, whose two extra parameters the shim does not answer (GPU timestamps from 1.3, JM contexts from 1.5).
export PAN_SHIM_DRIVER_MINOR=${PAN_SHIM_DRIVER_MINOR:-5}
# shellcheck disable=SC1091
. "$ROOT/shim-gl-env.sh" "$B"
export LIBGL_DRIVERS_PATH=$B/src/gallium/targets/dri
export MESA_LOADER_DRIVER_OVERRIDE=zink
export DRIRC_CONFIGDIR=$DRIRC_CONFIGDIR:$SRC/src/panfrost/vulkan

bad=
fail() { echo "  FAILED: $*"; bad="$bad
  $*"; }
info() { # <tag> <api> [VAR=value...]
   local tag=$1 api=$2
   shift 2
   env "$@" LD_PRELOAD="$SHIM_LIB" timeout 60 "$OUT/egl-info" "$api" > "$OUT/$tag.log" 2> "$OUT/$tag.stderr"
   local rc=$?
   [ $rc -eq 0 ] || { fail "$tag: egl-info exit status $rc ($(tail -1 "$OUT/$tag.stderr"))"; return 1; }
   grep -E '^GL_RENDERER: zink .*MESA_PANVK' "$OUT/$tag.log" > /dev/null ||
      fail "$tag: the renderer is not Zink on PanVK: $(grep '^GL_RENDERER' "$OUT/$tag.log")"
   grep -x 'FBO smoke: OK' "$OUT/$tag.log" > /dev/null || fail "$tag: FBO smoke"
}
# decode <dir with stderr.log and dumps>: pandecode-check.sh, minus three
# prints of bits that mean something else in the descriptor at hand: the
# equation words (A, C) of a blend descriptor in shader or off mode, the
# fixed-function conversion word of a shader-mode blend descriptor
# ("Format (v7): <format> XXX: INVALID"), and "Writeback Float Format",
# which shares its bits with "Writeback Format". Keeps the dumps only when
# something is wrong.
decode() {
   "$ROOT/pandecode-check.sh" "$1" "$1/stderr.log" > "$1/pandecode-check.txt"
   [ $? -ne 2 ] || { echo "    no pandecode dumps"; return 1; }
   sed -n '1,/^suppress-prefetch/p' "$1/pandecode-check.txt" | sed 's/^/    /'
   local other
   other=$(sed -n '/^INVALID ENUM VALUES/,/^STDERR ERRORS/p' "$1/pandecode-check.txt" | grep 'XXX: INVALID' |
           grep -vE '^ *[0-9]+ ([AC]: XXX: INVALID|Writeback Float Format: XXX: INVALID|Format \(v7\): .*XXX: INVALID.*)$')
   if grep -E '^(DECODE ERRORS|STDERR ERRORS):' "$1/pandecode-check.txt" > /dev/null || [ -n "$other" ]; then
      grep -A8 -E '^(DECODE ERRORS|STDERR ERRORS):' "$1/pandecode-check.txt" | sed 's/^/    /'
      [ -n "$other" ] && printf '    unexpected enum values:\n%s\n' "$other"
      return 1
   fi
   echo "    pandecode: no decode error"
   rm -f "$1"/pandecode.dump*
}
ver() { sed -n 's/^GL_VERSION: \(.*\) Mesa .*/\1/p' "$OUT/$1.log"; }

echo "== versions (GPU id $PAN_GPU_ID, panfrost 1.$PAN_SHIM_DRIVER_MINOR, $(sed -n 's/.*(git-\([0-9a-f]*\)).*/\1/p' "$B/src/git_sha1.h"))"
for gs in false true; do
   for api in es gl; do
      info "$api-gsxfb-$gs" "$api" panvk_enable_gs_xfb=$gs
   done
   printf '  panvk_enable_gs_xfb=%-5s  %s | %s\n' "$gs" "$(ver "es-gsxfb-$gs")" "OpenGL $(ver "gl-gsxfb-$gs")"
done
grep -h '^GL_RENDERER' "$OUT/es-gsxfb-false.log" | sed 's/^/  /'

for gs in false true; do
   echo "== requirements, panvk_enable_gs_xfb=$gs"
   info "gl46-gsxfb-$gs" gl panvk_enable_gs_xfb=$gs MESA_GL_VERSION_OVERRIDE=4.6COMPAT MESA_GLSL_VERSION_OVERRIDE=460
   info "es32-gsxfb-$gs" es panvk_enable_gs_xfb=$gs MESA_GLES_VERSION_OVERRIDE=3.2
   python3 "$ROOT/smoke/zink-req.py" "$SRC" "$OUT/gl46-gsxfb-$gs.log" "$OUT/es32-gsxfb-$gs.log" |
      tee "$OUT/requirements-gsxfb-$gs.txt" | sed 's/^/  /'
done

echo "== desktop GL 2.1 scene"
gcc -O1 -g -Wall -Wextra -o "$OUT/gl21-zink" "$ROOT/smoke/gl21-zink.c" -lEGL -lGL || exit 2
if [ "${REFERENCE:-1}" != 0 ]; then
   ref=$(env -u LD_LIBRARY_PATH -u __EGL_VENDOR_LIBRARY_FILENAMES -u MESA_LOADER_DRIVER_OVERRIDE \
         -u LIBGL_DRIVERS_PATH LIBGL_ALWAYS_SOFTWARE=1 "$OUT/gl21-zink" 2> "$OUT/gl21-reference.stderr" | tail -1)
   echo "  reference (system llvmpipe): $ref"
   [ "$ref" = "gl21-zink: OK" ] || fail "gl21-zink on the reference driver: $(tail -1 "$OUT/gl21-reference.stderr")"
fi
for gs in false true; do
   mkdir -p "$OUT/gl21-$gs"
   (cd "$OUT/gl21-$gs" && panvk_enable_gs_xfb=$gs PANVK_DEBUG=trace LD_PRELOAD=$SHIM_LIB \
      timeout 600 "$OUT/gl21-zink" > stdout.log 2> stderr.log)
   rc=$?
   [ $rc -eq 0 ] && grep -E '^GL_RENDERER: zink .*MESA_PANVK' "$OUT/gl21-$gs/stdout.log" > /dev/null ||
      fail "gl21-zink (panvk_enable_gs_xfb=$gs): exit status $rc, $(grep -av 'DRM_IOCTL\|warning' "$OUT/gl21-$gs/stderr.log" | tail -1)"
   echo "  panvk_enable_gs_xfb=$gs: $(tail -1 "$OUT/gl21-$gs/stdout.log")"
   decode "$OUT/gl21-$gs" || fail "pandecode of gl21-zink (panvk_enable_gs_xfb=$gs): $OUT/gl21-$gs/pandecode-check.txt"
   sed -n "s/.*doesn't support the '\(.*\)' feature.*/\1/p" "$OUT/gl21-$gs/stderr.log" | sort -u | tr '\n' ' ' |
      sed 's/^/    Zink has no fallback for: /; s/$/\n/'
done
rm -f "$OUT/gl21-zink"

echo "== GLES 3.1 scene"
gles31() { grep -E '^GL_VERSION: OpenGL ES (3\.[1-9]|[4-9])' "$OUT/$1.log" > /dev/null; }
ran=
for gs in false true; do
   gles31 "es-gsxfb-$gs" || continue
   ran=1
   [ -x "$WORK/bin/smoke/gles-smoke" ] && [ "$WORK/bin/smoke/gles-smoke" -nt "$ROOT/smoke/gles-smoke.c" ] ||
      "$ROOT/smoke/build-gl.sh" "$WORK/bin/smoke" > /dev/null || exit 2
   panvk_enable_gs_xfb=$gs LD_PRELOAD=$SHIM_LIB timeout 300 "$WORK/bin/smoke/gles-smoke" > "$OUT/gles-smoke-$gs.log" 2>&1
   grep -x 'gles-smoke: OK' "$OUT/gles-smoke-$gs.log" > /dev/null ||
      fail "gles-smoke (panvk_enable_gs_xfb=$gs): $(tail -1 "$OUT/gles-smoke-$gs.log")"
   mkdir -p "$OUT/trace-$gs"
   (cd "$OUT/trace-$gs" && panvk_enable_gs_xfb=$gs PANVK_DEBUG=trace LD_PRELOAD=$SHIM_LIB \
      timeout 600 "$WORK/bin/smoke/gles-smoke" > stdout.log 2> stderr.log)
   decode "$OUT/trace-$gs" || fail "pandecode of gles-smoke (panvk_enable_gs_xfb=$gs): $OUT/trace-$gs/pandecode-check.txt"
   echo "  panvk_enable_gs_xfb=$gs: $(tail -1 "$OUT/gles-smoke-$gs.log")"
done
[ -n "$ran" ] || echo "  not run: no ES context reaches 3.1"

rm -f "$OUT/egl-info"
echo "output: $OUT"
if [ -n "$bad" ]; then
   echo "smoke-zink.sh: FAILED:$bad"
   exit 1
fi
echo "smoke-zink.sh: ALL OK"
