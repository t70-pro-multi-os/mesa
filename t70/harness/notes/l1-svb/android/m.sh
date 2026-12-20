#!/usr/bin/env bash
# Inside ns.sh: the private source pinned as host/build-halium.sh does, then m <args>.
set -euo pipefail
port=/home/builder/src/wt/port-svb-android
tree=/home/builder/halium-16
[ -e "$tree/.svb-snapshot" ] || { echo "not the snapshot" >&2; exit 1; }
url=$("$port/host/private-sources.sh" path secure-video-blit)
rev=${SVB_REV:-$("$port/host/private-sources.sh" rev secure-video-blit)}
url=${SVB_URL:-$url}
dir=$tree/vendor/securevideoblit
[ -d "$dir/.git" ] || git clone -q -b main "$url" "$dir"
git -C "$dir" cat-file -e "$rev^{commit}" 2>/dev/null || git -C "$dir" fetch -q "$url" "$rev"
git -C "$dir" checkout -q --detach "$rev"
git -C "$dir" log --oneline -1
cd "$tree"
export LLVM_PREBUILTS_VERSION=clang-r584948b LLVM_RELEASE_VERSION=22 \
    LLVM_BINDGEN_PREBUILTS_VERSION=clang-r584948b SKIP_ABI_CHECKS=true \
    THINLTO_USE_MLGO=false ALLOW_MISSING_DEPENDENCIES=true
set +u
source build/envsetup.sh > /dev/null
lunch lineage_halium_arm64-bp4a-userdebug > /dev/null
set -u
"$@"
