#!/bin/bash
# Summarise PANVK_DEBUG=trace (pandecode) dumps and report decode errors.
#
#   pandecode-check.sh <dir-with-pandecode.dump.*> [stderr-log]
#
# Exit status: 0 = no decode error, 1 = decode errors found, 2 = no dumps.
#
# What counts as an error:
#   - "// XXX: ..." lines (null pointer deref, invalid memory dereference,
#     buffer overrun, missing shader descriptor, bad index size, UBOs/uniforms
#     referenced but not specified), "invalid FBD tag"
#   - "Access to unknown memory" / "Incomplete job or timeout" / assertion
#     failures on stderr (pass the stderr log as 2nd argument)
#   - "XXX: INVALID" enum values in descriptors, except the two that the base
#     driver emits on purpose:
#       "Attribute type: XXX: INVALID"  unused vertex attribute slots (same
#                                       trick as the CSF backend)
#       "Format (v7): XXX: INVALID"     the conversion word of buffer
#                                       descriptors shown through the
#                                       attribute-buffer union
#       "Write Format: XXX: INVALID" followed by "Block Format: No Write"
#                                       unused Z/S target of a ZS/CRC
#                                       extension (pandecode prints both)
set -uo pipefail
DIR=${1:?usage: pandecode-check.sh <dir> [stderr-log]}
ERRLOG=${2:-}

shopt -s nullglob
dumps=("$DIR"/pandecode.dump*)
if [ ${#dumps[@]} -eq 0 ]; then
   echo "pandecode-check: no pandecode.dump* files in $DIR (did anything get submitted?)"
   exit 2
fi

echo "pandecode-check: ${#dumps[@]} dump file(s), $(cat "${dumps[@]}" | wc -l) lines"
echo "job headers by type:"
cat "${dumps[@]}" | grep -A12 '^ *Job Header' | grep ' Type: ' | sed 's/^ *//' | sort | uniq -c | sed 's/^/  /'
echo "suppress-prefetch jobs: $(cat "${dumps[@]}" | grep -c 'Suppress Prefetch: true')"

bad=0

hard=$(cat "${dumps[@]}" | grep -E '// XXX:|invalid FBD tag' | sed 's/^ *//' | sort | uniq -c)
if [ -n "$hard" ]; then
   echo "DECODE ERRORS:"
   echo "$hard" | sed 's/^/  /'
   bad=1
fi

# Drop "Write Format: XXX: INVALID" when the same target says "No Write".
nowrite=$(cat "${dumps[@]}" | grep -A1 'Write Format: XXX: INVALID' | grep -c 'Block Format: No Write')
inv=$(cat "${dumps[@]}" | awk '
   pending != "" { if ($0 !~ /Block Format: No Write/) print pending; pending = "" }
   /Write Format: XXX: INVALID/ { pending = $0; next }
   /XXX: INVALID/ { print }
   END { if (pending != "") print pending }' | sed 's/^ *//' | sort | uniq -c)
known=$(echo "$inv" | grep -E 'Attribute type: XXX: INVALID|Format \(v7\): XXX: INVALID' || true)
other=$(echo "$inv" | grep -vE 'Attribute type: XXX: INVALID|Format \(v7\): XXX: INVALID' | grep -v '^$' || true)
if [ -n "$known" ] || [ "$nowrite" -gt 0 ]; then
   echo "invalid enum values known from the base driver (not errors):"
   [ -n "$known" ] && echo "$known" | sed 's/^/  /'
   [ "$nowrite" -gt 0 ] && printf '  %7d Write Format: XXX: INVALID (target with Block Format: No Write)\n' "$nowrite"
fi
if [ -n "$other" ]; then
   echo "INVALID ENUM VALUES (compare with the base build before blaming your change):"
   echo "$other" | sed 's/^/  /'
   bad=1
fi

if [ -n "$ERRLOG" ] && [ -s "$ERRLOG" ]; then
   e=$(grep -E 'Access to unknown memory|Incomplete job or timeout|Assertion .* failed|assert' "$ERRLOG" | sort | uniq -c | head -20)
   if [ -n "$e" ]; then
      echo "STDERR ERRORS:"
      echo "$e" | sed 's/^/  /'
      bad=1
   fi
fi

[ $bad -eq 0 ] && echo "pandecode-check: clean"
exit $bad
