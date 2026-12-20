#!/bin/bash
# Why did each Crash/Timeout case of a run-shim-gl.sh run crash?
#
#   crash-reasons-gl.sh <run-shim-gl outdir>   (reads <outdir>/deqp-runner/*.log)
#   crash-reasons-gl.sh <dir with deqp-runner logs> <Crash.txt>
#
# Prints "<class>\t<case>\t<detail>" sorted by class, then a count per class.
# Same idea as crash-reasons.sh (dEQP-VK), with the GL driver's patterns:
#   shim:heap                    util_vma_heap assert of the shim's fake heap
#   shim:gpu-written-indirect    draw_indirect.compute_interop.*compute_cmd*
#                                that asserted in util_bitpack_sint or
#                                pipe_buffer_map_range AND returned Fail when
#                                this script reran it alone (deqp -n <case>,
#                                same environment). The draw command is
#                                written by a compute shader that never runs
#                                on the shim; util_draw_indirect (the CPU
#                                emulation of indirect draws) reads what
#                                earlier cases of the same process left in
#                                that memory. v9: a DrawArraysIndirect
#                                `first` above INT32_MAX goes into the signed
#                                PRIMITIVE.base_vertex_offset
#                                (jm_emit_primitive, pan_jm.c) and
#                                util_bitpack_sint asserts; that is a debug
#                                assert on a legal command, not only a shim
#                                artifact. v7: pipe_buffer_map_range asserts
#                                on the index range. Without the rerun (no
#                                environment, or it also crashes alone) the
#                                case stays DRIVER:assert.
#   runner:unparsed-result       the case did finish but printed text in
#                                front of its result line, so deqp-runner saw
#                                no result; not a crash
#   DRIVER:assert                assertion / UNREACHABLE in Mesa -> look at it
#   DRIVER:rust-panic            panic in Kraid (Rust compiler)   -> look at it
#   DRIVER:signal                SIGSEGV/SIGBUS/... without a known reason
#   timeout                      killed by the per-case timeout
#   missing                      no result: the deqp process of its group
#                                died at an earlier case (look at that one)
#   unknown                      no log found / nothing recognised
# Only the "shim:" and "runner:" classes are safe to ignore.
#
# Environment (set by run-shim-gl.sh; the shim environment of
# shim-gl-env.sh must be exported too) for the reruns:
#   CR_BUILD_GLES=~/work/mesa-harness/deqp/build-gles   CR_DEQP_ARGS="--deqp-..."
#   CR_TIMEOUT=120
set -uo pipefail

# rerun_alone <case>: prints the deqp result of the case run alone ("Fail",
# "Pass", "crash", ...), or nothing when it cannot be rerun here.
rerun_alone() {
   local t=$1 bin dir tmp rc res
   [ -n "${CR_BUILD_GLES:-}" ] && [ -n "${SHIM_LIB:-}" ] || return 0
   case "$t" in
      dEQP-GLES2.*) bin=$CR_BUILD_GLES/modules/gles2/deqp-gles2 ;;
      dEQP-GLES3.*) bin=$CR_BUILD_GLES/modules/gles3/deqp-gles3 ;;
      dEQP-GLES31.*) bin=$CR_BUILD_GLES/modules/gles31/deqp-gles31 ;;
      *) return 0 ;;
   esac
   dir=$(dirname "$bin")
   tmp=$(mktemp -d)
   # shellcheck disable=SC2086
   (cd "$dir" && LD_PRELOAD=$SHIM_LIB timeout -k 5 "${CR_TIMEOUT:-120}" "$bin" -n "$t" \
      --deqp-archive-dir="$dir" ${CR_DEQP_ARGS:-} --deqp-log-filename="$tmp/r.qpa" \
      > "$tmp/out" 2>&1)
   rc=$?
   res=$(grep -aoE '^ *(Pass|Fail|NotSupported|QualityWarning|CompatibilityWarning|InternalError|ResourceError) \(' "$tmp/out" | head -1 | tr -d ' (')
   rm -rf "$tmp"
   # deqp exits 1 when a case does not pass; 124 and up = timeout or signal
   if [ $rc -ge 124 ]; then echo "crash-or-timeout"
   elif [ -n "$res" ]; then echo "$res"
   else echo "exit-$rc"
   fi
}
DIR=${1:?usage: crash-reasons-gl.sh <run outdir> | <logdir> <Crash.txt>}
if [ $# -ge 2 ]; then
   LOGS=$DIR
   LIST=$2
else
   LOGS=$DIR/deqp-runner
   LIST=$(mktemp)
   trap 'rm -f "$LIST"' EXIT
   cat "$DIR/Crash.txt" "$DIR/Timeout.txt" "$DIR/Missing.txt" 2>/dev/null | sort -u > "$LIST"
fi
[ -s "$LIST" ] || { echo "crash-reasons-gl: no crashes or timeouts"; exit 0; }

TMP=$(mktemp)
while IFS= read -r t; do
   [ -n "$t" ] || continue
   alone=
   if [ -s "$DIR/Missing.txt" ] && grep -qxF "$t" "$DIR/Missing.txt"; then
      printf 'missing\t%s\tno result, its process died at an earlier case\n' "$t"
      continue
   fi
   # One log = one deqp process running many cases; its exit status and
   # stderr belong to the last case it started. Prefer the log that ends
   # with this case.
   f=
   for c in $(grep -laF "Test case '$t'.." "$LOGS"/*.log 2>/dev/null); do
      [ -n "$f" ] || f=$c
      if [ "$(grep -a '^Test case ' "$c" | tail -1 | tr -d '\r')" = "Test case '$t'.." ]; then
         f=$c
         break
      fi
   done
   if [ -z "$f" ]; then
      printf 'unknown\t%s\tno log\n' "$t"
      continue
   fi
   body=$(awk -v t="Test case '$t'.." 'index($0, t) == 1 {on = 1; next} on && /^Test case / {exit} on && /^stderr:/ {exit} on' "$f" | tr -d '\r')
   err=$(awk '/^stderr:/ {on = 1; next} on' "$f" | grep -avE 'Unknown DRM_IOCTL_PANFROST_GET_PARAM|MESA: warning: ' | tr -d '\r')
   status=$(grep -am1 'exit status' "$f" | sed 's/.*exit status: *//')
   detail=$(printf '%s\n%s\n' "$err" "$body" | grep -aE 'Assertion|panicked|assertion failed|UNREACHABLE|util_vma' | head -2 | tr '\n' ' ' | sed -E 's/thread .<unnamed>. \([0-9]+\) //; s/  +/ /g' | cut -c1-230)
   if grep -aqE 'util_vma_heap' <<< "$err"; then class=shim:heap
   elif [[ $t == *.draw_indirect.compute_interop.*compute_cmd* ]] &&
        grep -aqE 'util_bitpack_(s|u)int: Assertion|pipe_buffer_map_range: Assertion' <<< "$err" &&
        alone=$(rerun_alone "$t") && [ "$alone" = Fail ]; then
      class=shim:gpu-written-indirect
      detail="$detail (alone: Fail)"
   elif grep -aqE 'panicked at' <<< "$err"; then class=DRIVER:rust-panic
   elif grep -aqE 'Assertion .* failed|UNREACHABLE' <<< "$err"; then
      class=DRIVER:assert
      [[ $t == *.draw_indirect.compute_interop.*compute_cmd* ]] && detail="$detail (alone: ${alone:-not rerun})"
   elif grep -aqE '[^ ] +(Pass|Fail|NotSupported|QualityWarning|CompatibilityWarning|InternalError|ResourceError) \(' <<< "$body"; then
      # The case printed text without a newline in front of its result line;
      # deqp-runner does not recognise the result and calls it a crash.
      class=runner:unparsed-result
      detail=$(grep -aoE '(Pass|Fail|NotSupported|QualityWarning|CompatibilityWarning|InternalError|ResourceError) \(.*' <<< "$body" | head -1)
   elif grep -aqE 'SIGKILL' <<< "$status"; then class=timeout
   elif grep -aqE 'signal' <<< "$status"; then class=DRIVER:signal
   else class=unknown
   fi
   printf '%s\t%s\t%s\n' "$class" "$t" "${detail:-$status}"
done < "$LIST" | sort > "$TMP"
cat "$TMP"
echo
echo "per class:"
cut -f1 "$TMP" | sort | uniq -c | sed 's/^/  /'
rm -f "$TMP"
