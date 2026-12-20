#!/bin/bash
# Run the panfrost unit tests of a build (genxml/pack, tiling, blend, clear,
# attribute, CS builder, Bifrost/Valhall compiler tests, Valhall asm/disasm,
# Kraid, PanVK symbols check). All must pass; t70pro has 14.
#
#   test.sh <builddir>
#
# Build everything first with build.sh (no ninja targets); this script does
# not rebuild, so it never starts a second build by accident.
set -uo pipefail
B=${1:?usage: test.sh <builddir>}
# Tests written in Python import modules of the Mesa tree: no __pycache__ there.
export PYTHONDONTWRITEBYTECODE=1
nice -n 10 meson test -C "$B" --no-rebuild --suite panfrost --num-processes 4 --print-errorlogs 2>&1 | tee "$(readlink -f "$B")/test-last.log" | grep -vE '^$'
exit "${PIPESTATUS[0]}"
