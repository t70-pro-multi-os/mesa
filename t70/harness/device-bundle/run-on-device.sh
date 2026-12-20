#!/bin/bash
# PanVK and panfrost GL first-hardware test round for the T70 Pro (Mali-G57,
# panfrost kernel driver). Offline: needs nothing but this folder and a
# PanVK ICD json (and for the GL stages a GL driver next to it).
#
#   sudo ./run-on-device.sh <path/to/panfrost_icd.json> [options]
#
# Options:
#   --stages "a b c"  stages to run, in the order given. Default:
#                     "info clear tri compute smoke deqp-smoke deqp-draw
#                      deqp-compute deqp-pipeline deqp-misc
#                      gl-info gl-smoke deqp-gl-smoke deqp-gl"
#                     Extra, not in the default: vkcube
#   --quick           only "info clear tri compute smoke deqp-smoke gl-info
#                     gl-smoke"
#   --gl JSON         glvnd vendor json of the GL driver to test. Default:
#                     gl/egl_vendor.json next to the ICD json (device-driver.sh
#                     with GL=1 puts it there); "system" = the rootfs' Mesa.
#                     Without one the gl-* stages are skipped.
#   --gl-debug FLAGS  PAN_MESA_DEBUG for the GL stages (e.g. sync or
#                     sync,trace; trace writes pandecode dumps)
#   --debug FLAGS     PANVK_DEBUG for every stage (e.g. sync or sync,trace;
#                     trace writes pandecode dumps into the stage folder)
#   --jobs N          dEQP processes in parallel (default 2)
#   --timeout S       seconds per dEQP case (default 60; GL stages: 3 times
#                     that, some KHR cases compute big reference images)
#   --stage-limit S   wall-clock limit of one dEQP stage (default 1200;
#                     deqp-gl: twice that)
#   --force           keep going after a GPU timeout in clear/tri/compute
#   --out DIR         results folder (default /var/log/panvk-device-tests/<time>)
#
# Every stage writes its own log, the kernel messages it caused and a line in
# PROGRESS, and the script syncs to storage before and after each stage, so a
# reset or a hang still leaves a record of how far it got.
#
# Exit status: 0 = all stages ran and none failed, 1 = something failed.
set -u

HERE=$(cd "$(dirname "$(readlink -f "$0")")" && pwd)

usage() { sed -n '2,24p' "$0" >&2; exit 2; }
[ $# -ge 1 ] || usage
case "$1" in -h|--help) usage ;; esac

ICD=$(readlink -f "$1") || usage
shift
[ -f "$ICD" ] || { echo "run-on-device.sh: ICD json $ICD not found" >&2; exit 2; }

STAGES="info clear tri compute smoke deqp-smoke deqp-draw deqp-compute deqp-pipeline deqp-misc gl-info gl-smoke deqp-gl-smoke deqp-gl"
DEBUG=
GLJSON=
GLDEBUG=
JOBS=2
CASE_TIMEOUT=60
STAGE_LIMIT=1200
FORCE=
OUT=
ARGS=("$@")
while [ $# -gt 0 ]; do
   case "$1" in
   --stages) STAGES=$2; shift 2 ;;
   --quick) STAGES="info clear tri compute smoke deqp-smoke gl-info gl-smoke"; shift ;;
   --gl) GLJSON=$2; shift 2 ;;
   --gl-debug) GLDEBUG=$2; shift 2 ;;
   --debug) DEBUG=$2; shift 2 ;;
   --jobs) JOBS=$2; shift 2 ;;
   --timeout) CASE_TIMEOUT=$2; shift 2 ;;
   --stage-limit) STAGE_LIMIT=$2; shift 2 ;;
   --force) FORCE=1; shift ;;
   --out) OUT=$2; shift 2 ;;
   *) usage ;;
   esac
done

[ -n "$OUT" ] || OUT=/var/log/panvk-device-tests/$(date +%Y%m%d-%H%M%S)
if ! mkdir -p "$OUT" 2>/dev/null; then
   if [ "$(id -u)" != 0 ]; then
      echo "run-on-device.sh: cannot write $OUT, re-running through sudo" >&2
      exec sudo "$0" "$ICD" "${ARGS[@]}"
   fi
   echo "run-on-device.sh: cannot create $OUT" >&2
   exit 2
fi
OUT=$(readlink -f "$OUT")

# The rootfs' libvulkan.so.1 is the libhybris wrapper around the Android blob.
# These tests must go through the Khronos loader shipped in lib/ instead.
export LD_LIBRARY_PATH=$HERE/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}
export VK_ICD_FILENAMES=$ICD
export VK_DRIVER_FILES=$ICD
export VK_LOADER_LAYERS_DISABLE='~implicit~'
export PAN_I_WANT_A_BROKEN_VULKAN_DRIVER=1
export MESA_SHADER_CACHE_DISABLE=true
[ -n "$DEBUG" ] && export PANVK_DEBUG=$DEBUG

# GL driver: a glvnd vendor json. Its directory goes first in
# LD_LIBRARY_PATH (the bundle's drivers keep libEGL_mesa.so.0 and
# libgallium-*.so there), then lib/gl (libglvnd: the rootfs' libEGL.so.1 may
# be the libhybris wrapper around the Android blob).
case "$GLJSON" in
   "") [ -f "$(dirname "$ICD")/gl/egl_vendor.json" ] && GLJSON=$(dirname "$ICD")/gl/egl_vendor.json ;;
   system) GLJSON=/usr/share/glvnd/egl_vendor.d/50_mesa.json ;;
esac
[ -n "$GLJSON" ] && GLJSON=$(readlink -f "$GLJSON")
GLDIR=${GLJSON:+$(dirname "$GLJSON")}
GLVER=
GL_PROBED=
# dEQP dlopens libEGL.so and libGLESv2.so: they must be the very files of
# the libEGL.so.1 it links, or the process ends up with two libglvnd
# instances and finds no EGL config. Symlinks next to them (recreated here
# when the copy to the tablet lost them).
GLLIB=$HERE/lib/gl
if [ ! -e "$GLLIB/libEGL.so" ] || [ ! -e "$GLLIB/libGLESv2.so" ]; then
   if ! { ln -sf libEGL.so.1 "$GLLIB/libEGL.so" && ln -sf libGLESv2.so.2 "$GLLIB/libGLESv2.so"; } 2> /dev/null; then
      GLLIB=$OUT/gl-lib
      mkdir -p "$GLLIB"
      cp "$HERE"/lib/gl/libEGL.so.1 "$HERE"/lib/gl/libGLESv2.so.2 "$HERE"/lib/gl/libGLdispatch.so.0 "$GLLIB/"
      ln -sf libEGL.so.1 "$GLLIB/libEGL.so"
      ln -sf libGLESv2.so.2 "$GLLIB/libGLESv2.so"
   fi
fi
GLENV=(env "LD_LIBRARY_PATH=$GLDIR:$GLLIB:$LD_LIBRARY_PATH"
       "__EGL_VENDOR_LIBRARY_FILENAMES=$GLJSON" EGL_PLATFORM=surfaceless)
[ ! -f "$GLDIR/gbm/dri_gbm.so" ] || GLENV+=("GBM_BACKENDS_PATH=$GLDIR/gbm")
[ -n "$GLDEBUG" ] && GLENV+=("PAN_MESA_DEBUG=$GLDEBUG")

PROGRESS=$OUT/PROGRESS
SUMMARY=$OUT/SUMMARY.txt
overall=0
gpu_stuck=

kmsg() { dmesg 2>/dev/null || true; }
kmsg_lines=0
kmsg_mark() { kmsg_lines=$(kmsg | wc -l); }
# Kernel messages since the last mark -> $1; echoes the suspicious ones.
kmsg_since() {
   kmsg | tail -n +$((kmsg_lines + 1)) > "$1"
   grep -iE 'panfrost|mali|gpu|drm|js fault|page fault|oom|segfault|watchdog|BUG|Oops' "$1" > "$1.gpu" || true
   [ -s "$1.gpu" ] || rm -f "$1.gpu"
}

note() { echo "$*" | tee -a "$SUMMARY"; }

# run_stage <name> <wall limit s> <command...>; sets $rc
run_stage() {
   local name=$1 limit=$2
   shift 2
   local dir=$OUT/$name
   mkdir -p "$dir"
   echo "START $name $(date '+%F %T')" >> "$PROGRESS"
   kmsg_mark
   sync
   echo "== $name"
   (cd "$dir" && PANDECODE_DUMP_FILE=$dir/pandecode.dump timeout -k 10 "$limit" "$@") > "$dir/stdout.log" 2> "$dir/stderr.log"
   rc=$?
   kmsg_since "$dir/dmesg.txt"
   echo "END   $name rc=$rc $(date '+%F %T')" >> "$PROGRESS"
   sync
   local verdict=PASS
   [ $rc -ne 0 ] && verdict="FAIL (exit $rc)"
   [ $rc -eq 124 ] || [ $rc -eq 137 ] && verdict="HUNG (killed after ${limit}s)"
   [ $rc -ge 129 ] && [ $rc -ne 137 ] && verdict="CRASH (signal $((rc - 128)))"
   note "$(printf '%-14s %s' "$name" "$verdict")"
   if [ -s "$dir/dmesg.txt.gpu" ]; then
      note "               kernel messages during $name: $(wc -l < "$dir/dmesg.txt.gpu") line(s), first: $(head -1 "$dir/dmesg.txt.gpu" | cut -c1-150)"
   fi
   [ $rc -ne 0 ] && overall=1
   return 0
}

deqp_stage() {
   local name=$1 list=$HERE/caselists/$2
   local dir=$OUT/$name
   mkdir -p "$dir"
   if [ -n "$gpu_stuck" ] && [ -z "$FORCE" ]; then
      note "$(printf '%-14s %s' "$name" "SKIPPED (GPU timed out in an earlier stage; --force to run anyway)")"
      overall=1
      return
   fi
   run_stage "$name" "$STAGE_LIMIT" "$HERE/bin/deqp-runner" run \
      --deqp "$HERE/bin/deqp-vk" --caselist "$list" --output "$dir/deqp-runner" \
      --jobs "$JOBS" --timeout "$CASE_TIMEOUT" --tests-per-group 50 -- \
      --deqp-archive-dir="$HERE/data" --deqp-log-images=disable \
      --deqp-log-shader-sources=disable
   pkill -KILL -f "$HERE/bin/deqp-vk" 2>/dev/null
   local res=$dir/deqp-runner/results.csv
   if [ -s "$res" ]; then
      local counts
      counts=$(cut -d, -f2 "$res" | sort | uniq -c | awk '{printf "%s %d  ", $2, $1}')
      note "               $(wc -l < "$list") cases: $counts"
      awk -F, '$2 != "Pass" && $2 != "Skip" {print $1 "," $2}' "$res" > "$dir/not-passed.csv"
   else
      note "               no results.csv (see $dir/stdout.log)"
      tail -3 "$dir/stdout.log" | sed 's/^/               /' | tee -a "$SUMMARY"
   fi
   sync
}

# gles-smoke --info with the GL driver: records the GL strings, limits and
# extensions, checks that the bundled libgallium is the one loaded, sets
# GLVER (GLES version x10). Runs once, for the first GL stage.
gl_info_run() {
   local rc drv verdict
   GL_PROBED=1
   mkdir -p "$OUT/gl-info"
   echo "START gl-info $(date '+%F %T')" >> "$PROGRESS"
   "${GLENV[@]}" timeout -k 5 60 "$HERE/bin/gles-smoke" --info > "$OUT/gl-info/gl-info.txt" 2> "$OUT/gl-info/stderr.log"
   rc=$?
   echo "END   gl-info rc=$rc $(date '+%F %T')" >> "$PROGRESS"
   drv=$(sed -n 's/^driver: //p' "$OUT/gl-info/gl-info.txt")
   verdict="driver ${drv:-NOT LOADED}"
   case "$GLDIR" in
      "$HERE"/*|"$(dirname "$ICD")"/*)
         # a bundled driver: its libgallium must be the one in use
         case "$drv" in "$GLDIR"/*) ;; *) verdict="expected the libgallium of $GLDIR, got '${drv:-none}'"; drv= ;; esac ;;
   esac
   if [ $rc -eq 0 ] && [ -n "$drv" ]; then
      GLVER=$(( $(sed -n 's/^limit MAJOR_VERSION: //p' "$OUT/gl-info/gl-info.txt") * 10 + $(sed -n 's/^limit MINOR_VERSION: //p' "$OUT/gl-info/gl-info.txt") ))
      note "$(printf '%-14s %s' gl-info "$(sed -n 's/^GL_RENDERER: //p' "$OUT/gl-info/gl-info.txt"), $(sed -n 's/^GL_VERSION: //p' "$OUT/gl-info/gl-info.txt")")"
      note "               $verdict; $(grep -c '^gl-ext ' "$OUT/gl-info/gl-info.txt") GL extensions (gl-info/gl-info.txt)"
   else
      note "$(printf '%-14s %s' gl-info "FAIL (exit $rc) $verdict")"
      tail -n 3 "$OUT/gl-info/stderr.log" | sed 's/^/               stderr: /' | tee -a "$SUMMARY"
      overall=1
   fi
   sync
}

gl_skip() {
   if [ -z "$GLJSON" ]; then
      note "$(printf '%-14s %s' "$1" "SKIPPED (no GL driver: none next to the ICD json, no --gl)")"
      return 0
   fi
   [ -n "$GL_PROBED" ] || gl_info_run
   [ "$1" = gl-info ] && return 0
   if [ -z "$GLVER" ]; then
      note "$(printf '%-14s %s' "$1" "SKIPPED (gl-info did not load the GL driver)")"
      overall=1
      return 0
   fi
   if [ -n "$gpu_stuck" ] && [ -z "$FORCE" ]; then
      note "$(printf '%-14s %s' "$1" "SKIPPED (GPU timed out in an earlier stage; --force to run anyway)")"
      overall=1
      return 0
   fi
   return 1
}

# dEQP-GLES2/3/31 and KHR-GLES* through glcts, one deqp-runner suite entry
# per test package: glcts makes one context per package and exits on the
# first it cannot create, so a package that needs a newer GLES than the
# driver exposes is left out (listed in not-run.txt).
deqp_gl_stage() {
   local name=$1 list=$HERE/caselists/gl/$2 limit=$3
   local dir=$OUT/$name e m pre ver
   gl_skip "$name" && return
   mkdir -p "$dir"
   : > "$dir/suite.toml"
   : > "$dir/not-run.txt"
   for e in "gles2 dEQP-GLES2. 20" "gles3 dEQP-GLES3. 30" "gles31 dEQP-GLES31. 31" \
            "khr-gles2 KHR-GLES2. 20" "khr-gles3 KHR-GLES3. 30" "khr-gles31 KHR-GLES31. 31" \
            "khr-gles32 KHR-GLES32. 32" "khr-glesext KHR-GLESEXT. 31" "khr-noctx KHR-NoContext. 20"; do
      read -r m pre ver <<< "$e"
      awk -v p="$pre" 'index($0, p) == 1' "$list" > "$dir/caselist-$m.txt"
      [ -s "$dir/caselist-$m.txt" ] || { rm -f "$dir/caselist-$m.txt"; continue; }
      if [ "$ver" -gt "$GLVER" ]; then
         cat "$dir/caselist-$m.txt" >> "$dir/not-run.txt"
         rm -f "$dir/caselist-$m.txt"
         continue
      fi
      cat >> "$dir/suite.toml" <<TOML
[[deqp]]
deqp = "$HERE/bin/glcts"
caselists = ["$dir/caselist-$m.txt"]
deqp_args = ["--deqp-surface-width=256", "--deqp-surface-height=256", "--deqp-surface-type=pbuffer", "--deqp-gl-config-name=rgba8888d24s8ms0", "--deqp-visibility=hidden", "--deqp-log-images=disable", "--deqp-log-shader-sources=disable", "--deqp-archive-dir=$HERE/data/gl"]
tests_per_group = 100

TOML
   done
   run_stage "$name" "$limit" "${GLENV[@]}" "$HERE/bin/deqp-runner" suite --suite "$dir/suite.toml" \
      --output "$dir/deqp-runner" --jobs "$JOBS" --timeout "$((CASE_TIMEOUT * 3))"
   pkill -KILL -f "$HERE/bin/glcts" 2>/dev/null
   local res=$dir/deqp-runner/results.csv
   if [ -s "$res" ]; then
      local counts
      counts=$(cut -d, -f2 "$res" | sort | uniq -c | awk '{printf "%s %d  ", $2, $1}')
      note "               $(wc -l < "$list") cases: $counts"
      [ -s "$dir/not-run.txt" ] && note "               $(wc -l < "$dir/not-run.txt") not run (their package needs a newer GLES than the driver's): not-run.txt"
      awk -F, '$2 != "Pass" && $2 != "Skip" {print $1 "," $2}' "$res" > "$dir/not-passed.csv"
      note "               Mesa CI runs gles2/3/31-main and gles2/3/31-khr-main on a Mali-G57 with no expected failure: a dEQP-GLES* or KHR-GLES2/3/31 line of not-passed.csv is a regression or a fault of this tablet"
   else
      note "               no results.csv (see $dir/stdout.log)"
      tail -n 3 "$dir/stdout.log" | sed 's/^/               /' | tee -a "$SUMMARY"
   fi
   sync
}

{
   echo "PanVK device test round  $(date '+%F %T')"
   echo "bundle: $HERE ($(head -1 "$HERE/VERSION" 2>/dev/null))"
   echo "ICD:    $ICD"
   echo "stages: $STAGES"
   echo "GL:     ${GLJSON:-<none, gl-* stages skipped>}"
   echo "PANVK_DEBUG=${DEBUG:-<unset>}  PAN_MESA_DEBUG=${GLDEBUG:-<unset>}  jobs=$JOBS  case timeout=${CASE_TIMEOUT}s"
   echo
} | tee "$SUMMARY"
kmsg > "$OUT/dmesg-before.txt"
sync

for stage in $STAGES; do
   case "$stage" in
   info)
      mkdir -p "$OUT/info"
      echo "START info $(date '+%F %T')" >> "$PROGRESS"
      (
         echo "== uname";          uname -a
         echo "== os-release";     cat /etc/os-release 2>/dev/null | head -4
         echo "== id";             id
         echo "== ICD json";       cat "$ICD"
         lib=$(sed -n 's/.*"library_path"[^"]*"\([^"]*\)".*/\1/p' "$ICD" | head -1)
         case "$lib" in /*) ;; *) lib=$(dirname "$ICD")/$lib ;; esac
         echo "== driver library $lib"
         ls -la "$lib" 2>&1
         ldd "$lib" 2>&1
         echo "== loader used by the tests"
         ldd "$HERE/bin/pvk-tri" 2>&1
         ldd "$HERE/bin/deqp-vk" 2>&1 | grep -E 'not found|vulkan'
         echo "== /dev/dri";       ls -la /dev/dri 2>&1
         echo "== panfrost in sysfs"
         ls -d /sys/bus/platform/drivers/panfrost/* 2>&1
         cat /sys/kernel/debug/dri/*/name 2>/dev/null
         echo "== kernel panfrost messages"
         kmsg | grep -iE 'panfrost|mali' | tail -40
         echo "== memory";         free -m 2>/dev/null
      ) > "$OUT/info/system.txt" 2>&1
      if command -v vulkaninfo > /dev/null; then
         timeout -k 5 60 vulkaninfo --summary > "$OUT/info/vulkaninfo-summary.txt" 2> "$OUT/info/vulkaninfo-summary.err"
         rc=$?
         timeout -k 5 60 vulkaninfo > "$OUT/info/vulkaninfo.txt" 2> "$OUT/info/vulkaninfo.err"
         note "$(printf '%-14s %s' info "vulkaninfo exit $rc: $(grep -m1 deviceName "$OUT/info/vulkaninfo-summary.txt" | sed 's/^[ \t]*//')")"
         [ $rc -ne 0 ] && overall=1
      else
         note "$(printf '%-14s %s' info "no vulkaninfo on this system (not an error)")"
      fi
      echo "END   info $(date '+%F %T')" >> "$PROGRESS"
      sync
      ;;
   clear|tri|compute)
      if [ -n "$gpu_stuck" ] && [ -z "$FORCE" ]; then
         note "$(printf '%-14s %s' "$stage" "SKIPPED (GPU timed out in an earlier stage)")"
         overall=1
         continue
      fi
      run_stage "$stage" 120 "$HERE/bin/pvk-tri" "$stage" "$OUT/$stage/pvk-tri"
      grep -E 'PASS|WRONG RESULT|TIMEOUT|corner=|wrong|covered' "$OUT/$stage/stdout.log" | sed 's/^/               /' | tee -a "$SUMMARY"
      tail -2 "$OUT/$stage/stderr.log" | grep -v 'not a conformant' | sed 's/^/               stderr: /' | tee -a "$SUMMARY"
      [ $rc -eq 2 ] || [ $rc -eq 124 ] || [ $rc -eq 137 ] && gpu_stuck=1
      ;;
   smoke)
      if [ -n "$gpu_stuck" ] && [ -z "$FORCE" ]; then
         note "$(printf '%-14s %s' smoke "SKIPPED (GPU timed out in an earlier stage)")"
         overall=1
         continue
      fi
      SMOKE_PPM=$OUT/smoke/pvk-smoke run_stage smoke 180 "$HERE/bin/pvk-smoke" "$HERE/smoke"
      grep -E 'readback|pvk-smoke|TIMEOUT' "$OUT/smoke/stdout.log" "$OUT/smoke/stderr.log" | sed 's/^[^:]*:/               /' | tee -a "$SUMMARY"
      note "               nothing is checked automatically here. All zero = nothing executed (that is what the drm-shim prints). On working hardware expect: readback[0] = a drawn pixel or the clear colour (about ff4d331a), ssbo[0] a computed value (not 00000000, not deadbeef), occlusion counts above 0. Look at smoke/pvk-smoke-color.ppm."
      [ $rc -eq 2 ] || [ $rc -eq 124 ] || [ $rc -eq 137 ] && gpu_stuck=1
      ;;
   deqp-smoke)    deqp_stage deqp-smoke 01-smoke.txt ;;
   deqp-draw)     deqp_stage deqp-draw 02-draw.txt ;;
   deqp-compute)  deqp_stage deqp-compute 03-compute.txt ;;
   deqp-pipeline) deqp_stage deqp-pipeline 04-pipeline-texture-renderpass.txt ;;
   deqp-misc)     deqp_stage deqp-misc 05-misc.txt ;;
   gl-info)
      # the first GL stage runs gles-smoke --info (gl_info_run)
      gl_skip gl-info
      ;;
   gl-smoke)
      gl_skip gl-smoke && continue
      run_stage gl-smoke 180 "${GLENV[@]}" "$HERE/bin/gles-smoke" --strict
      grep -E 'MISMATCH|GL error|readback checks|^gles-smoke: (OK|FAILED)' "$OUT/gl-smoke/stdout.log" "$OUT/gl-smoke/stderr.log" | sed 's/^[^:]*:/               /' | tee -a "$SUMMARY"
      note "               every readback check must match (they match on the builder's llvmpipe); a MISMATCH names the draw or upload that went wrong"
      [ $rc -eq 124 ] || [ $rc -eq 137 ] && gpu_stuck=1
      ;;
   deqp-gl-smoke) deqp_gl_stage deqp-gl-smoke gl-smoke.txt "$STAGE_LIMIT" ;;
   deqp-gl)       deqp_gl_stage deqp-gl gl-main.txt "$((STAGE_LIMIT * 2))" ;;
   vkcube)
      # Needs a Mesa build with a window system (Wayland under Lomiri, or
      # VK_KHR_display on a free KMS device) and vulkan-tools on the system.
      if command -v vkcube > /dev/null; then
         run_stage vkcube 60 vkcube --c 300 ${VKCUBE_ARGS:-}
      else
         note "$(printf '%-14s %s' vkcube "SKIPPED (no vkcube on this system)")"
      fi
      ;;
   *)
      note "$(printf '%-14s %s' "$stage" "unknown stage")"
      overall=1
      ;;
   esac
done

kmsg > "$OUT/dmesg-after.txt"
echo "DONE overall=$overall $(date '+%F %T')" >> "$PROGRESS"
echo | tee -a "$SUMMARY"
note "results: $OUT"
note "overall: $([ $overall -eq 0 ] && echo PASS || echo 'FAIL (see above)')"
sync
exit $overall
