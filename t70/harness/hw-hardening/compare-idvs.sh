#!/bin/bash
# Run the draws of idvs/cases.txt through the panfrost gallium driver
# (gl-idvs) and through PanVK (pvk-idvs) of one build on the shim (G57),
# decode both with pandecode and print the MALLOC_VERTEX fields that decide
# the vertex packet layout and the point size, case by case, side by side:
# Draw mode, Point size array format, Secondary Shader, Allocation (vertex
# packet and attribute strides), Primitive Size, and the vertex packet
# attribute descriptors of the fragment shader.
#
#   compare-idvs.sh <builddir> <outdir>
#
# The gallium driver is what runs on the G57 with Mesa CI, so a difference
# is where PanVK's choice has to be justified. Rules checked on both sides:
#   - secondary shader: packet stride = attribute stride + 16, otherwise
#     16 and 0;
#   - every vertex packet attribute descriptor has the strides of the job
#     and an offset inside the attribute part (1024 + offset < 1024 +
#     attribute stride);
#   - the stores of the varying shader stay inside the attribute stride,
#     and every load of the fragment shader reads bytes they write;
#   - FP16 point size array only with points.
# Exit status 1 if a rule is broken. The programs are built by build.sh into
# ~/work/mesa-harness/bin/hw-hardening (MESA_HARNESS_WORK) when missing.
set -uo pipefail
H=$(cd "$(dirname "$(readlink -f "$0")")" && pwd)
ROOT=$(dirname "$H")
HB=${MESA_HARNESS_WORK:-$HOME/work/mesa-harness}/bin/hw-hardening
B=${1:?usage: compare-idvs.sh <builddir> <outdir>}
OUT=${2:?usage: compare-idvs.sh <builddir> <outdir>}
mkdir -p "$OUT/gl" "$OUT/vk"
OUT=$(readlink -f "$OUT")
[ -x "$HB/pvk-idvs" ] && [ -x "$HB/gl-idvs" ] || "$H/build.sh" "$HB" > /dev/null || exit 2

(
   # shellcheck disable=SC1091
   . "$ROOT/shim-gl-env.sh" "$B"
   rm -f "$OUT"/gl/pandecode.dump*
   LD_PRELOAD=$SHIM_LIB PAN_MESA_DEBUG=trace PANDECODE_DUMP_FILE=$OUT/gl/pandecode.dump \
      timeout 300 "$HB/gl-idvs" "$H/idvs" > "$OUT/gl/stdout.log" 2> "$OUT/gl/stderr.log"
   echo "gl-idvs exit $?"
)
(
   # shellcheck disable=SC1091
   . "$ROOT/shim-env.sh" "$B"
   rm -f "$OUT"/vk/pandecode.dump*
   LD_PRELOAD=$SHIM_LIB PANVK_DEBUG=trace PANDECODE_DUMP_FILE=$OUT/vk/pandecode.dump \
      timeout 300 "$HB/pvk-idvs" "$HB/idvs" > "$OUT/vk/stdout.log" 2> "$OUT/vk/stderr.log"
   echo "pvk-idvs exit $?"
)

for s in gl vk; do
   awk -f "$H/idvs.awk" $(ls "$OUT/$s"/pandecode.dump* | sort -t. -k5) > "$OUT/$s/jobs.txt"
done

bad=0
check() {
   awk -v who="$1" '
   function fail(m) { printf "  %s job %d: %s\n", who, NR, m; bad = 1 }
   function field(name,   r) {
      if (!match($0, name "=[^ ]*")) return ""
      return substr($0, RSTART + length(name) + 1, RLENGTH - length(name) - 1)
   }
   function list(name,   r) {
      if (!match($0, name "=\\[[^]]*\\]")) return ""
      return substr($0, RSTART + length(name) + 2, RLENGTH - length(name) - 3)
   }
   function hex(s) { return strtonum(s) }
   {
      sec = field("secondary"); pkt = field("packet") + 0; att = field("attrib") + 0
      if (sec == "true" && pkt != att + 16) fail("packet stride " pkt " != attribute stride " att " + 16")
      if (sec == "false" && (pkt != 16 || att != 0)) fail("no secondary shader but strides " pkt "/" att)
      if ($0 ~ /psz=FP16/ && $0 !~ /mode=Points/) fail("FP16 point size array without points")

      n = split(list("descs"), d, " ")
      for (i = 1; i <= n; i++) {
         split(d[i], kv, /[=,]/)
         off = kv[2]; va = kv[6]; vp = kv[8]
         if (va != att || vp != pkt) fail("varying descriptor strides " va "/" vp " vs job " att "/" pkt)
         if (off < 1024 || off >= 1024 + att) fail("varying descriptor offset " off " outside the attribute part")
      }

      delete written
      n = split(list("vs_stores"), st, " ")
      for (i = 1; i <= n; i++) {
         split(st[i], a, "@"); sz = a[1]; off = hex(a[2])
         if (off + sz > att) fail("varying store " st[i] " beyond the attribute stride " att)
         for (b = off; b < off + sz; b++) written[b] = 1
      }
      n = split(list("fs_loads"), ld, " ")
      for (i = 1; i <= n; i++) {
         split(ld[i], a, "@"); split(a[1], c, "x"); off = hex(a[2])
         sz = c[1] * c[2] / 8
         for (b = off; b < off + sz; b++)
            if (!(b in written)) { fail("fragment load " ld[i] " reads bytes the varying shader does not store"); break }
      }
   }
   END { exit bad }' "$2" || bad=1
}

cases=$(grep -v '^#' "$H/idvs/cases.txt")
ngl=$(wc -l < "$OUT/gl/jobs.txt")
nvk=$(wc -l < "$OUT/vk/jobs.txt")
echo "MALLOC_VERTEX jobs: gallium $ngl, PanVK $nvk, cases $(echo "$cases" | wc -l)"
i=0
while read -r name rest; do
   i=$((i + 1))
   g=$(sed -n "${i}p" "$OUT/gl/jobs.txt")
   v=$(sed -n "${i}p" "$OUT/vk/jobs.txt")
   echo "== $name: $rest"
   if [ "$g" = "$v" ]; then
      echo "   same:    $g"
   else
      echo "   gallium: $g"
      echo "   PanVK:   $v"
   fi
done <<< "$cases"
echo "rules:"
check gallium "$OUT/gl/jobs.txt"
check PanVK "$OUT/vk/jobs.txt"
[ $bad -eq 0 ] && echo "  all hold on both sides"
exit $bad
