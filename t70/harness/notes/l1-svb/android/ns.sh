#!/usr/bin/env bash
# Runs a command as builder in a private mount namespace where the snapshot
# tree is bound on ~/halium-16. usage: ns.sh <command...>
set -euo pipefail
exec sudo unshare -m --propagation private bash -c '
mount --bind /home/builder/src/wt/halium-16-svb /home/builder/halium-16
p=$1; shift
exec sudo -u builder -H env PATH="$p" "$@"' sh "$PATH" "$@"
