#!/bin/sh
# Copyright © 2026 lexia lim
# SPDX-License-Identifier: MIT
#
# Collects the GLSL programs a GL application links, as .shader_test files
# for pan-shaderdb:
#
#    capture-shaders.sh OUTDIR COMMAND [ARGS...]
#
# Runs COMMAND with MESA_SHADER_CAPTURE_PATH pointing at a temporary
# directory, then moves every captured program into OUTDIR under the name
# <sha1 of its text>.shader_test, so a program linked many times (or by
# several runs into the same OUTDIR) is kept once. Prints the number of new
# and already known programs. The exit status is COMMAND's.
#
# Mesa writes the file before it links the program, when the GLSL version is
# not known yet ("GLSL >= 0.00"). The version is then taken from the
# #version directive of the first shader: "#version 300 es" gives
# "GLSL ES >= 3.00", "#version 330" gives "GLSL >= 3.30", and a shader
# without one gives "GLSL ES >= 1.00", or "GLSL >= 1.10" with
# CAPTURE_API=gl.
#
# The files hold the shader sources only (no uniforms, vertex data or
# textures): pan-shaderdb compiles them but cannot run them meaningfully.
set -u

[ $# -ge 2 ] || { sed -n '5,24p' "$0" >&2; exit 2; }
out=$1
shift
mkdir -p "$out" || exit 2

tmp=$(mktemp -d "${TMPDIR:-/tmp}/capture-shaders.XXXXXX") || exit 2
trap 'rm -rf "$tmp"' EXIT INT TERM

MESA_SHADER_CAPTURE_PATH=$tmp "$@"
rc=$?

fix_version() {
   awk -v api="${CAPTURE_API:-es}" '
      { line[NR] = $0 }
      /^GLSL >= 0\.00$/ && !fix { fix = NR }
      /^#version/ && !ver { ver = $0 }
      END {
         if (fix) {
            n = split(ver, w, /[ \t]+/)
            v = w[2] + 0
            if (ver == "")
               req = api == "gl" ? "GLSL >= 1.10" : "GLSL ES >= 1.00"
            else if (w[3] == "es" || v == 100)
               req = sprintf("GLSL ES >= %d.%02d", v / 100, v % 100)
            else
               req = sprintf("GLSL >= %d.%02d", v / 100, v % 100)
            line[fix] = req
         }
         for (i = 1; i <= NR; i++)
            print line[i]
      }' "$1"
}

new=0
known=0
for f in "$tmp"/*.shader_test; do
   [ -e "$f" ] || continue
   fix_version "$f" > "$tmp/fixed" || continue
   sum=$(sha1sum "$tmp/fixed" | cut -c1-40)
   if [ -e "$out/$sum.shader_test" ]; then
      known=$((known + 1))
   else
      mv "$tmp/fixed" "$out/$sum.shader_test"
      new=$((new + 1))
   fi
   rm -f "$f"
done
echo "capture-shaders: $new new program(s), $known already in $out" >&2
exit $rc
