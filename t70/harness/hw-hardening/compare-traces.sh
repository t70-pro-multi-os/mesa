#!/bin/bash
# Trace the same dEQP cases on two builds (run-shim.sh --trace) and compare
# what the job chains contain, GPU addresses left out: descriptor contents,
# FAU values, job fields. For changes that must not change what the GPU is
# given, only how often the CPU builds it.
#
#   compare-traces.sh <build A> <build B> <outdir> <case list file>
#
# Prints one line per case: "same" or the number of differing lines (the
# normalised dumps are kept in <outdir>/<case>/{a,b}.norm). Exit status 1 if
# a case differs or a trace failed to decode.
set -uo pipefail
H=$(cd "$(dirname "$(readlink -f "$0")")" && pwd)
ROOT=$(dirname "$H")
A=$1 B=$2 OUT=$3 LIST=$4
mkdir -p "$OUT"

norm() {
   for f in $(ls "$1"/pandecode.dump.* 2>/dev/null | sort -t. -k5); do
      sed -E -e 's/0x[0-9a-f]{5,}/A/g' -e 's/@ ?[0-9a-f]{5,}/@A/g' \
             -e 's/GPU VA [0-9a-f]+/GPU VA A/g' -e 's/0x[0-9a-f]{12} \(GPU/A (GPU/g' \
             -e 's/Shader 0x[0-9a-f]+/Shader A/' -e 's/\(([0-9a-f]{5,})\)/(A)/g' \
             -e 's/ [EF][0-9A-F]{7} 00000000/ A 00000000/g' "$f"
   done
}

bad=0
while read -r c; do
   [ -n "$c" ] || continue
   d=$OUT/$c
   mkdir -p "$d"
   "$ROOT/run-shim.sh" --trace "$A" "$c" "$d/a" > "$d/a.log" 2>&1
   ra=$?
   "$ROOT/run-shim.sh" --trace "$B" "$c" "$d/b" > "$d/b.log" 2>&1
   rb=$?
   norm "$d/a" > "$d/a.norm"
   norm "$d/b" > "$d/b.norm"
   n=$(diff "$d/a.norm" "$d/b.norm" | grep -c '^[<>]')
   jobs=$(grep -c 'Malloc vertex' "$d/b.norm")
   if [ "$n" -eq 0 ]; then
      v=same
   else
      v="DIFFERENT ($n lines)"
      bad=1
   fi
   [ $ra -eq 0 ] && [ $rb -eq 0 ] || { v="$v, trace check failed (a $ra, b $rb)"; bad=1; }
   printf '%-110s %s, %d MALLOC_VERTEX\n' "$c" "$v" "$jobs"
   rm -rf "$d/a" "$d/b"
done < "$LIST"
exit $bad
