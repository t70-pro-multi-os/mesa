#!/bin/bash
# Why did each Crash/Timeout case of a run-shim.sh run crash?
#
#   crash-reasons.sh <run-shim outdir>        (reads <outdir>/deqp-runner/*.log)
#   crash-reasons.sh <dir with deqp-runner logs> <Crash.txt>
#
# Prints "<class>\t<case>\t<detail>" sorted by class, then a count per class.
# Classes:
#   shim:query-never-available   VK_ERROR_DEVICE_LOST while waiting for query
#                                results (nothing executes on the shim)
#   shim:device-lost             other VK_ERROR_DEVICE_LOST (same reason)
#   shim:no-dmabuf-export        getMemoryFdKHR fails on the shim, CTS aborts
#                                and then crashes in its own cleanup
#   shim:heap                    util_vma_heap assert of the shim's fake heap
#   runner:unparsed-result       the case did finish (usually Fail) but printed
#                                text in front of its result line, so
#                                deqp-runner saw no result; not a crash
#   DRIVER:assert                assertion / UNREACHABLE in Mesa -> look at it
#   DRIVER:rust-panic            panic in Kraid (Rust compiler)   -> look at it
#   DRIVER:signal                SIGSEGV/SIGBUS/... without a known reason
#   timeout                      killed by the per-case timeout
#   unknown                      no log found / nothing recognised
# Only the "shim:" classes are safe to ignore.
set -uo pipefail
DIR=${1:?usage: crash-reasons.sh <run outdir> | <logdir> <Crash.txt>}
if [ $# -ge 2 ]; then
   LOGS=$DIR
   LIST=$2
else
   LOGS=$DIR/deqp-runner
   LIST=$(mktemp)
   trap 'rm -f "$LIST"' EXIT
   cat "$DIR/Crash.txt" "$DIR/Timeout.txt" 2>/dev/null | sort -u > "$LIST"
fi
[ -s "$LIST" ] || { echo "crash-reasons: no crashes or timeouts"; exit 0; }

while IFS= read -r t; do
   [ -n "$t" ] || continue
   # One log = one deqp-vk process running many cases; its exit status and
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
   # What deqp printed for this case, and the stderr part of the log.
   body=$(awk -v t="Test case '$t'.." 'index($0, t) == 1 {on = 1; next} on && /^Test case / {exit} on && /^stderr:/ {exit} on' "$f" | tr -d '\r')
   err=$(awk '/^stderr:/ {on = 1; next} on' "$f" | grep -avE 'Unknown DRM_IOCTL_PANFROST_GET_PARAM|not a conformant Vulkan' | tr -d '\r')
   status=$(grep -am1 'exit status' "$f" | sed 's/.*exit status: *//')
   detail=$(printf '%s\n%s\n' "$err" "$body" | grep -aE 'Assertion|panicked|assertion failed|DeviceLost|ResourceError|UNREACHABLE|util_vma' | head -2 | tr '\n' ' ' | sed -E 's/thread .<unnamed>. \([0-9]+\) //; s/  +/ /g' | cut -c1-230)
   if grep -aqE 'util_vma_heap' <<< "$err"; then class=shim:heap
   elif grep -aqE 'panicked at' <<< "$err"; then class=DRIVER:rust-panic
   elif grep -aqE 'Assertion .* failed|UNREACHABLE' <<< "$err"; then class=DRIVER:assert
   elif grep -aqE 'DeviceLost .*(getQueryPoolResults|queryResult)' <<< "$body"; then class=shim:query-never-available
   elif grep -aqE 'DeviceLost' <<< "$body"; then class=shim:device-lost
   elif grep -aqE 'getMemoryFdKHR.*VK_ERROR_OUT_OF_DEVICE_MEMORY' <<< "$body"; then class=shim:no-dmabuf-export
   elif grep -aqE '[^ ] +(Pass|Fail|NotSupported|QualityWarning|CompatibilityWarning) \(' <<< "$body"; then
      # The case printed text without a newline in front of its result line;
      # deqp-runner does not recognise the result and calls it a crash.
      class=runner:unparsed-result
      detail=$(grep -aoE '(Pass|Fail|NotSupported|QualityWarning|CompatibilityWarning) \(.*' <<< "$body" | head -1)
   elif grep -aqE 'SIGKILL' <<< "$status"; then class=timeout
   elif grep -aqE 'signal' <<< "$status"; then class=DRIVER:signal
   else class=unknown
   fi
   printf '%s\t%s\t%s\n' "$class" "$t" "${detail:-$status}"
done < "$LIST" | sort > "${TMPDIR:-/tmp}/crash-reasons.$$"
cat "${TMPDIR:-/tmp}/crash-reasons.$$"
echo
echo "per class:"
cut -f1 "${TMPDIR:-/tmp}/crash-reasons.$$" | sort | uniq -c | sed 's/^/  /'
rm -f "${TMPDIR:-/tmp}/crash-reasons.$$"
