#!/bin/bash
# Job ordering round for PanVK on the T70 Pro (Mali-G57, panfrost kernel
# driver). Lives next to a driver in the device test bundle:
#
#   <bundle>/drivers/<driver>/hw-round.sh      this script
#   <bundle>/drivers/<driver>/panfrost_icd.json
#   <bundle>/drivers/<driver>/hw/              pvk-resubmit, pvk-idvs + idvs/,
#                                              pan-params
#   <bundle>/bin/pvk-tri, pvk-smoke, <bundle>/smoke/*.spv, <bundle>/lib/
#
#   sudo ./hw-round.sh [--out DIR] [--sets "a b"] [--timeout S] [--base FLAGS]
#
# What it records, under /var/log/panvk-device-tests/<time>-hw-round/:
#   info/       pan-params (every DRM_PANFROST_PARAM, TEXTURE_FEATURES
#               included), vulkaninfo (summary and full), uname, kernel
#               panfrost messages
#   <set>/<test>/  stdout, stderr, exit status, kernel messages of the run,
#               for each test under each set of PANVK_DEBUG job ordering
#               switches (jm/panvk_cmd_jobs.h):
#                  plain                          none
#                  jm_no_prefetch                 Suppress Prefetch on every job
#                  jm_flush                       cache flush before each waiting job
#                  jm_split                       patched jobs in the next batch
#                  jm_no_prefetch,jm_flush,jm_split
#               always with PANVK_DEBUG=sync (wait for every submission, so a
#               fault is reported by the submission that caused it; --base
#               replaces "sync", e.g. --base "" on the drm-shim, where sync
#               aborts because no job ever completes)
#   trace/<test>/  pandecode dumps of one run with sync,trace
#   SUMMARY.txt one line per set and test; PROGRESS (last thing started)
#
# Tests: pvk-tri clear, tri, compute; pvk-resubmit (indirect draws with
# firstInstance and an indirect dispatch, one command buffer submitted three
# times); pvk-smoke; pvk-idvs (varying layouts, points, lines).
#
# Reading it: see HW-ROUND.md next to this script.
set -u

HERE=$(cd "$(dirname "$(readlink -f "$0")")" && pwd)
BUNDLE=$(cd "$HERE/../.." && pwd)
ICD=$HERE/panfrost_icd.json
SETS="plain jm_no_prefetch jm_flush jm_split jm_no_prefetch,jm_flush,jm_split"
TIMEOUT=60
BASE=sync
OUT=
ARGS=("$@")
while [ $# -gt 0 ]; do
   case "$1" in
   --out) OUT=$2; shift 2 ;;
   --sets) SETS=$2; shift 2 ;;
   --timeout) TIMEOUT=$2; shift 2 ;;
   --base) BASE=$2; shift 2 ;;
   *) sed -n '2,38p' "$0" >&2; exit 2 ;;
   esac
done

[ -f "$ICD" ] || { echo "hw-round.sh: no $ICD" >&2; exit 2; }
[ -n "$OUT" ] || OUT=/var/log/panvk-device-tests/$(date +%Y%m%d-%H%M%S)-hw-round
if ! mkdir -p "$OUT" 2>/dev/null; then
   if [ "$(id -u)" != 0 ]; then
      exec sudo "$0" "${ARGS[@]}"
   fi
   echo "hw-round.sh: cannot create $OUT" >&2
   exit 2
fi
OUT=$(readlink -f "$OUT")

export LD_LIBRARY_PATH=$BUNDLE/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}
export VK_ICD_FILENAMES=$ICD
export VK_DRIVER_FILES=$ICD
export VK_LOADER_LAYERS_DISABLE='~implicit~'
export PAN_I_WANT_A_BROKEN_VULKAN_DRIVER=1
export MESA_SHADER_CACHE_DISABLE=true
export TRI_TIMEOUT_S=20

SUMMARY=$OUT/SUMMARY.txt
PROGRESS=$OUT/PROGRESS
kmsg_lines=0
kmsg_mark() { kmsg_lines=$(dmesg 2>/dev/null | wc -l); }
kmsg_since() {
   dmesg 2>/dev/null | tail -n +$((kmsg_lines + 1)) > "$1"
   grep -iE 'panfrost|mali|gpu|js fault|page fault|mmu|timeout|reset' "$1" > "$1.gpu" || true
   [ -s "$1.gpu" ] || rm -f "$1.gpu"
}
note() { echo "$*" | tee -a "$SUMMARY"; }

# run <dir> <PANVK_DEBUG> <command...>: prints a verdict
run() {
   local dir=$1 dbg=$2
   shift 2
   mkdir -p "$dir"
   echo "START $dir $(date '+%T')" >> "$PROGRESS"
   kmsg_mark
   sync
   (cd "$dir" && PANVK_DEBUG=$dbg PANDECODE_DUMP_FILE=$dir/pandecode.dump \
      timeout -k 10 "$TIMEOUT" "$@") > "$dir/stdout.log" 2> "$dir/stderr.log"
   local rc=$?
   echo "$rc" > "$dir/exit-status"
   kmsg_since "$dir/dmesg.txt"
   echo "END   $dir rc=$rc $(date '+%T')" >> "$PROGRESS"
   sync
   local v
   case $rc in
   0) v=OK ;;
   1) v="WRONG RESULT" ;;
   2) v="GPU TIMEOUT" ;;
   124 | 137) v="HUNG" ;;
   *) [ $rc -ge 129 ] && v="CRASH (signal $((rc - 128)))" || v="ERROR (exit $rc)" ;;
   esac
   [ -s "$dir/dmesg.txt.gpu" ] && v="$v, $(wc -l < "$dir/dmesg.txt.gpu") kernel GPU message(s)"
   echo "$v"
}

TESTS="tri-clear tri-tri tri-compute resubmit smoke idvs"
test_cmd() {
   case $1 in
   tri-clear) echo "$BUNDLE/bin/pvk-tri clear $2/pvk-tri" ;;
   tri-tri) echo "$BUNDLE/bin/pvk-tri tri $2/pvk-tri" ;;
   tri-compute) echo "$BUNDLE/bin/pvk-tri compute $2/pvk-tri" ;;
   resubmit) echo "$HERE/hw/pvk-resubmit $2/pvk-resubmit" ;;
   smoke) echo "$BUNDLE/bin/pvk-smoke $BUNDLE/smoke" ;;
   idvs) echo "$HERE/hw/pvk-idvs $HERE/hw/idvs" ;;
   esac
}

{
   echo "PanVK job ordering round  $(date '+%F %T')"
   echo "driver: $HERE"
   echo "sets:   $SETS"
   echo
} | tee "$SUMMARY"

mkdir -p "$OUT/info"
{
   uname -a
   "$HERE/hw/pan-params" 2>&1
   echo "== kernel panfrost messages"
   dmesg 2>/dev/null | grep -iE 'panfrost|mali' | tail -40
} > "$OUT/info/system.txt" 2>&1
note "info: $(grep -E '^(GPU_PROD_ID|TEXTURE_FEATURES0)' "$OUT/info/system.txt" | tr -s ' ' | tr '\n' ' ')"
if command -v vulkaninfo > /dev/null; then
   timeout -k 5 60 vulkaninfo --summary > "$OUT/info/vulkaninfo-summary.txt" 2>&1
   timeout -k 5 60 vulkaninfo > "$OUT/info/vulkaninfo.txt" 2>&1
fi

for set in $SETS; do
   dbg=$BASE
   [ "$set" = plain ] || dbg=${BASE:+$BASE,}$set
   for t in $TESTS; do
      d=$OUT/${set//,/+}/$t
      # shellcheck disable=SC2046
      note "$(printf '%-34s %-12s %s' "$set" "$t" "$(run "$d" "$dbg" $(test_cmd "$t" "$d"))")"
   done
done

note ""
note "pandecode dumps (${BASE:+$BASE,}trace):"
for t in tri-tri resubmit; do
   d=$OUT/trace/$t
   # shellcheck disable=SC2046
   note "$(printf '%-34s %-12s %s' "trace" "$t" "$(run "$d" "${BASE:+$BASE,}trace" $(test_cmd "$t" "$d"))")"
done
echo "results: $OUT"
