#!/bin/bash
# Offscreen GLES smoke test of the panfrost gallium driver on the drm-shim.
#
#   smoke-gl.sh <builddir> [outdir]
#
# Runs smoke/gles-smoke (texture uploads of 15 formats incl. ETC2/ASTC,
# direct / indexed u8-u16-u32 / primitive restart / instanced / indirect
# draws with base vertex, first vertex and count 0, an indirect draw whose
# command a compute shader writes, EXT_multi_draw_indirect, compute with
# shared memory, SSBO, image store and atomic counter, direct and indirect
# dispatch, 4x MSAA texture + renderbuffer + resolve,
# EXT_multisampled_render_to_texture, transform feedback, occlusion query,
# PBO readback, blits, a fence; two frames):
#   0. on the system's llvmpipe with --strict (reference): every readback
#      check must match, which proves the expected values of the test
#      itself (skipped when the system Mesa has no llvmpipe)
#   1. on the shim as Mali-G57 (0x9093, v9 JM) - must print "gles-smoke: OK"
#      and load the libgallium of <builddir>
#   2. same with PAN_MESA_DEBUG=trace,perf - pandecode-check.sh must be
#      clean; prints the driver's performance warnings
#   3. as G52 (0x7212, v7) and G610 (0xa867, v10) - must still be OK
# Exit status 0 only if all of that holds. Nothing executes on the shim, so
# every readback check reports MISMATCH there (they count only with
# gles-smoke --strict, which is for the tablet); pixels are "to verify on
# device".
#
# smoke/build-gl.sh builds gles-smoke into ~/work/mesa-harness/bin/smoke on
# first use; outdir defaults to ~/work/mesa-harness/runs/smoke-gl-<build>-<time>.
#
# Environment: GPUS="9093 7212 a867" (first one is the traced one),
# REFERENCE=0 skips step 0, MESA_HARNESS_WORK=~/work/mesa-harness.
set -uo pipefail
ROOT=$(cd "$(dirname "$(readlink -f "$0")")" && pwd)
WORK=${MESA_HARNESS_WORK:-$HOME/work/mesa-harness}
[ $# -ge 1 ] || { sed -n '2,31p' "$0" >&2; exit 2; }
B=$(readlink -f "$1")
OUT=${2:-$WORK/runs/smoke-gl-$(basename "$1")-$(date +%m%d-%H%M%S)}
GPUS=${GPUS:-9093 7212 a867}
SM=$ROOT/smoke
SB=$WORK/bin/smoke

[ -x "$SB/gles-smoke" ] && [ "$SB/gles-smoke" -nt "$SM/gles-smoke.c" ] || "$SM/build-gl.sh" "$SB" > /dev/null || exit 2
mkdir -p "$OUT"
OUT=$(readlink -f "$OUT")
fail=0
first=1
if [ "${REFERENCE:-1}" != 0 ]; then
   echo "== reference: system Mesa, llvmpipe, --strict"
   env -u LD_LIBRARY_PATH -u __EGL_VENDOR_LIBRARY_FILENAMES -u LD_PRELOAD -u DRIRC_CONFIGDIR \
      EGL_PLATFORM=surfaceless LIBGL_ALWAYS_SOFTWARE=1 \
      timeout 300 "$SB/gles-smoke" --strict > "$OUT/reference.log" 2>&1
   rc=$?
   if grep -q '^gles-smoke: llvmpipe' "$OUT/reference.log"; then
      grep -E 'MISMATCH|GL error|readback checks|^gles-smoke: (OK|FAILED)' "$OUT/reference.log"
      if [ $rc -ne 0 ]; then
         echo "smoke-gl.sh: the reference run FAILED (exit $rc): gles-smoke expects a wrong value"
         fail=1
      fi
   else
      echo "  no llvmpipe in the system Mesa, reference skipped: $(head -1 "$OUT/reference.log")"
   fi
fi
for gpu in $GPUS; do
   # shellcheck disable=SC1091
   PAN_GPU_ID=$gpu . "$ROOT/shim-gl-env.sh" "$B"
   export PAN_GPU_ID=$gpu
   [ -e "$SHIM_LIB" ] || exit 2
   echo "== GPU id $gpu"
   LD_PRELOAD=$SHIM_LIB "$SB/gles-smoke" --info > "$OUT/info-$gpu.txt" 2>&1
   drv=$(sed -n 's/^driver: //p' "$OUT/info-$gpu.txt")
   case "$drv" in
      "$B"/*) ;;
      *) echo "smoke-gl.sh: the GL driver loaded is '${drv:-none}', not one of $B"
         cat "$OUT/info-$gpu.txt"
         fail=1
         continue ;;
   esac
   LD_PRELOAD=$SHIM_LIB timeout 300 "$SB/gles-smoke" > "$OUT/smoke-$gpu.log" 2>&1
   rc=$?
   grep -v 'Unknown DRM_IOCTL_PANFROST_GET_PARAM\|^  check ' "$OUT/smoke-$gpu.log"
   if [ $rc -ne 0 ] || ! grep -q 'gles-smoke: OK' "$OUT/smoke-$gpu.log"; then
      echo "smoke-gl.sh: FAILED on $gpu (exit $rc)"
      fail=1
   fi
   if [ -n "$first" ]; then
      first=
      echo "== GPU id $gpu, PAN_MESA_DEBUG=trace,perf"
      T=$OUT/trace-$gpu
      mkdir -p "$T"
      rm -f "$T"/pandecode.dump*
      LD_PRELOAD=$SHIM_LIB PAN_MESA_DEBUG=trace,perf PANDECODE_DUMP_FILE=$T/pandecode.dump \
         timeout 300 "$SB/gles-smoke" > "$T/stdout.log" 2> "$T/stderr.log"
      rc=$?
      if [ $rc -ne 0 ]; then
         echo "smoke-gl.sh: traced run FAILED (exit $rc)"
         grep -v 'MESA: warning: ' "$T/stderr.log" | tail -5
         fail=1
      fi
      echo "perf warnings:"
      grep -a 'MESA: warning: ' "$T/stderr.log" | sed 's/.*MESA: warning: //' | sort | uniq -c | sort -rn | sed 's/^/  /'
      "$ROOT/pandecode-check.sh" "$T" "$T/stderr.log" || fail=1
   fi
done
echo "output: $OUT ($(du -sh "$OUT" | cut -f1))"
[ $fail -eq 0 ] && echo "smoke-gl.sh: ALL OK" || echo "smoke-gl.sh: FAILED"
exit $fail
