#!/usr/bin/env bash
# imghash.sh <ext image> <work dir>: sha256 of every regular file and the
# target of every symlink, read with debugfs rdump (no mount).
set -euo pipefail
img=$(realpath "$1"); w=$2
rm -rf "$w"; mkdir -p "$w"
debugfs -R "rdump / $w" "$img" > /dev/null 2>&1 || true
cd "$w"
{ find . -type f -print0 | sort -z | xargs -0 sha256sum; find . -type l -printf "%l  %p\n" | sort -k2; }
