#!/bin/bash
# Build deqp-vk from VK-GL-CTS vulkan-cts-1.4.7.1 (the version Mesa CI pins in
# .gitlab-ci/container/build-deqp.sh) into ~/work/mesa-harness/deqp/build.
#
#   build-cts.sh            fetch (if missing) + configure + build deqp-vk
#
# Source:  ~/work/mesa-harness/deqp/src   (git tag vulkan-cts-1.4.7.1 + external/fetch_sources.py)
# Binary:  ~/work/mesa-harness/deqp/build/external/vulkancts/modules/vulkan/deqp-vk
# Build environment, not in any repository: DEQP_DIR (default
# ~/work/mesa-harness/deqp, MESA_HARNESS_WORK) is made again by this script.
set -euo pipefail
WORK=${MESA_HARNESS_WORK:-$HOME/work/mesa-harness}
DEQP=${DEQP_DIR:-$WORK/deqp}
TAG=vulkan-cts-1.4.7.1

export CCACHE_DIR=$WORK/ccache
export CCACHE_MAXSIZE=20G

if [ ! -d "$DEQP/src/.git" ]; then
   mkdir -p "$DEQP"
   git clone --branch "$TAG" --depth 1 https://github.com/KhronosGroup/VK-GL-CTS.git "$DEQP/src"
   (cd "$DEQP/src" && python3 external/fetch_sources.py)
fi

if [ ! -e "$DEQP/build/build.ninja" ]; then
   cmake -S "$DEQP/src" -B "$DEQP/build" -G Ninja -DCMAKE_BUILD_TYPE=Release \
      -DDEQP_TARGET=default -DSELECTED_BUILD_TARGETS=deqp-vk \
      -DCMAKE_C_COMPILER_LAUNCHER=ccache -DCMAKE_CXX_COMPILER_LAUNCHER=ccache \
      -DCMAKE_C_FLAGS=-w -DCMAKE_CXX_FLAGS=-w
fi

nice -n 10 ninja -C "$DEQP/build" -j"${JOBS:-4}" deqp-vk
ls -la "$DEQP/build/external/vulkancts/modules/vulkan/deqp-vk"
