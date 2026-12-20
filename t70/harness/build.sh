#!/bin/bash
# Mesa build for the drm-shim harness (panfrost GL + PanVK + Kraid + panfrost
# drm-shim + pandecode + src/panfrost tests).
#
#   build.sh <srcdir> <builddir> [ninja targets...]
#   e.g. build.sh ~/src/mesa ~/work/mesa-harness/build/<name>
#
# - meson setup on first use, then `nice -n 10 ninja -j4`.
# - <builddir> is the real build directory and lies outside <srcdir>; the
#   build writes nothing into <srcdir> (PYTHONDONTWRITEBYTECODE=1 keeps
#   Mesa's Python generators from leaving __pycache__ there).
# - ccache in ~/work/mesa-harness/ccache (20G cap) with CCACHE_BASEDIR=<srcdir>
#   and CCACHE_NOHASHDIR: builds of one tree in different directories of
#   ~/work/mesa-harness/build share the cache.
# - meson unpacks the Rust crates of Kraid (subprojects/*.wrap) into
#   <srcdir>/subprojects. So meson and ninja run in a private mount namespace
#   in which <srcdir>/subprojects is an overlay whose upper layer is
#   <builddir>/subprojects-overlay: the crates stay with the build. Build only
#   through this script; a plain `ninja -C <builddir>` does not see them.
# - at most $SLOTS (4) builds run at once on the builder; extra ones wait.
#
# Environment:
#   JOBS=4          ninja jobs (do not raise while others build)
#   MESON_ARGS=...  extra `meson setup` arguments, only used at first setup
#                   (later: meson configure <builddir> -D..., applied by the
#                   next build.sh call)
#   NO_SLOT=1       skip the slot lock (only for a tiny incremental rebuild)
#   MESA_HARNESS_WORK=~/work/mesa-harness   where ccache/ and locks/ are
set -euo pipefail

ROOT=$(cd "$(dirname "$(readlink -f "$0")")" && pwd)
WORK=${MESA_HARNESS_WORK:-$HOME/work/mesa-harness}

if [ $# -lt 2 ]; then
   sed -n '2,28p' "$0" >&2
   exit 2
fi

SRC=$(readlink -f "$1")
BUILD_ARG=$2
shift 2

[ -f "$SRC/meson.build" ] && [ -d "$SRC/subprojects" ] || { echo "build.sh: $SRC is not a Mesa tree" >&2; exit 2; }

export CCACHE_DIR=$WORK/ccache
export CCACHE_MAXSIZE=20G
export CCACHE_NOHASHDIR=1
export CCACHE_BASEDIR=$SRC
export CC='ccache gcc'
export CXX='ccache g++'
export PYTHONDONTWRITEBYTECODE=1

# The build directory is where it is given: a real directory, outside the
# source tree. One that is not (yet) a build directory must be empty.
if [ -L "$BUILD_ARG" ]; then
   echo "build.sh: $BUILD_ARG is a symlink; give the real build directory" >&2
   exit 2
fi
if [ -d "$BUILD_ARG" ] && [ ! -d "$BUILD_ARG/meson-private" ] &&
   [ -n "$(ls -A "$BUILD_ARG" | grep -vx subprojects-overlay || true)" ]; then
   echo "build.sh: $BUILD_ARG exists, is not empty and is not a build directory" >&2
   exit 2
fi
mkdir -p "$BUILD_ARG"
BUILD=$(readlink -f "$BUILD_ARG")
case "$BUILD/" in
   "$SRC"/*) echo "build.sh: $BUILD is inside $SRC; build outside the source tree" >&2; exit 2 ;;
esac

# in_view <command...>: runs the command with $SRC/subprojects overlaid by
# $OVL/upper, so that what meson adds there (unpacked crates, its lock file)
# lands in the build directory.
OVL=$BUILD/subprojects-overlay
mkdir -p "$OVL/upper" "$OVL/work"
in_view() {
   unshare --user --map-root-user --mount -- /bin/bash -c '
      mount -t overlay overlay -o "lowerdir=$1/subprojects,upperdir=$2/upper,workdir=$2/work" "$1/subprojects" ||
         { echo "build.sh: cannot mount the overlay on $1/subprojects" >&2; exit 2; }
      shift 2
      exec "$@"' in_view "$SRC" "$OVL" "$@"
}

# One of $SLOTS build slots (released when this shell exits).
if [ -z "${NO_SLOT:-}" ]; then
   mkdir -p "$WORK/locks"
   SLOTS=${SLOTS:-4}
   told=
   while :; do
      for i in $(seq 1 "$SLOTS"); do
         exec {slot_fd}> "$WORK/locks/build-slot-$i"
         if flock -n "$slot_fd"; then
            echo "$$ $BUILD_ARG $(date +%T)" >&"$slot_fd"
            break 2
         fi
         exec {slot_fd}>&-
      done
      [ -n "$told" ] || { echo "build.sh: all $SLOTS build slots busy, waiting..." >&2; told=1; }
      sleep 5
   done
fi

if [ ! -e "$BUILD/build.ninja" ]; then
   # shellcheck disable=SC2086
   in_view meson setup "$BUILD" "$SRC" \
      -Dbuildtype=debugoptimized -Db_ndebug=false \
      -Dvulkan-drivers=panfrost -Dgallium-drivers=panfrost \
      -Dplatforms= -Dglx=disabled -Dgbm=disabled -Degl=enabled \
      -Dtools=drm-shim,panfrost \
      -Dbuild-tests=true \
      -Dvulkan-beta=true \
      -Dllvm=enabled -Dmesa-clc=enabled \
      ${MESON_ARGS:-}
fi

LOG=$BUILD/build-last.log
set +e
in_view nice -n 10 ninja -C "$BUILD" -j"${JOBS:-4}" "$@" 2>&1 | tee "$LOG"
rc=${PIPESTATUS[0]}
set -e

# Warnings printed by this run (ninja only shows them for what it rebuilt;
# ccache replays them for cached objects). Compare with
# $ROOT/logs/base-warnings.txt, the list of the untouched base build.
grep -E '(^|[ :])warning(:|\[| emitted)' "$LOG" | grep -v 'warning emitted\|warnings emitted' \
   | sort -u > "$BUILD/build-last-warnings.txt" || true
n=$(wc -l < "$BUILD/build-last-warnings.txt")
echo "build.sh: ninja exit $rc, $n distinct warning line(s) in this run ($BUILD/build-last-warnings.txt)"
if [ -s "$ROOT/logs/base-warnings.txt" ] && [ "$n" -gt 0 ]; then
   new=$(grep -vxF -f "$ROOT/logs/base-warnings.txt" "$BUILD/build-last-warnings.txt" || true)
   if [ -n "$new" ]; then
      echo "build.sh: warnings not in the base build:"
      echo "$new" | head -40
   else
      echo "build.sh: all of them are also in the base build"
   fi
fi
exit "$rc"
