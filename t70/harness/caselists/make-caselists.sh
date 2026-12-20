#!/bin/bash
# Regenerate the case lists in this folder from the vk-default mustpass of
# VK-GL-CTS 1.4.7.1 (<deqp>/vk-master.txt, 3.2 M cases; <deqp> = DEQP_DIR,
# default ~/work/mesa-harness/deqp, made by build-cts.sh). Sampling is
# deterministic ("every Nth case of the group"), so lists are reproducible.
#
#   baseline.txt            the shim baseline (see ../baseline.txt)
#   device/01-smoke.txt ... the staged lists of the device bundle
set -euo pipefail
D=$(cd "$(dirname "$0")" && pwd)
DEQP=${DEQP_DIR:-${MESA_HARNESS_WORK:-$HOME/work/mesa-harness}/deqp}
M=$DEQP/vk-master.txt
MP=$DEQP/src/external/vulkancts/mustpass/main
if [ ! -s "$M" ]; then
   (cd "$MP" && sed 's/^/.\//' vk-default.txt | xargs cat) > "$M"
fi

# pick <regex after "dEQP-VK."> [every-Nth]
pick() {
   grep -E "^dEQP-VK\.$1" "$M" | awk -v n="${2:-1}" '(NR - 1) % n == 0' || true
}

{
   # everything
   pick 'info\.'
   pick 'api\.smoke\.'
   pick 'api\.version_check\.'
   pick 'api\.device_init\.'
   pick 'api\.command_buffers\.'
   pick 'draw\.renderpass\.' | grep -vE '\.renderpass\.(multi_draw|ahb|ahb_external_format_resolve)\.'
   pick 'conditional_rendering\.'
   pick 'geometry\.'
   pick 'tessellation\.'
   pick 'clipping\.'
   pick 'dynamic_state\.'
   pick 'fragment_operations\.'
   pick 'descriptor_indexing\.'
   pick 'depth\.'
   pick 'query_pool\.(occlusion_query|discard|frag_invocations|concurrent_queries|maintenance7)\.'
   # samples
   pick 'draw\.renderpass\.multi_draw\.' 12
   pick 'draw\.dynamic_rendering\.' 60
   pick 'multiview\.' 2
   pick 'pipeline\.monolithic\.' 200
   pick 'compute\.pipeline\.' 30
   pick 'query_pool\.statistics_query\.' 40
   pick 'transform_feedback\.' 200
   pick 'rasterization\.' 25
   pick 'texture\.' 40
   pick 'renderpasses\.renderpass1\.' 40
   pick 'renderpasses\.dynamic_rendering\.' 80
   pick 'glsl\.' 50
   pick 'binding_model\.' 250
   pick 'image\.' 250
   pick 'robustness\.' 250
   pick 'ssbo\.' 50
   pick 'ubo\.' 60
   pick 'spirv_assembly\.' 150
   pick 'memory\.' 30
   pick 'synchronization2\.' 300
   pick 'subgroups\.' 150
   pick 'api\.copy_and_blit\.' 400
   pick 'api\.image_clearing\.' 150
   pick 'api\.buffer\.' 15
} | sort -u > "$D/baseline.txt"

mkdir -p "$D/device"
{
   pick 'info\.'
   pick 'api\.smoke\.'
   pick 'api\.version_check\.'
} | sort -u > "$D/device/01-smoke.txt"

{
   pick 'draw\.renderpass\.simple_draw\.'
   pick 'draw\.renderpass\.basic_draw\.' 3
   pick 'draw\.renderpass\.indexed_draw\.' 2
   pick 'draw\.renderpass\.indirect_draw\.' 4
   pick 'draw\.renderpass\.instanced\.' 10
   pick 'draw\.renderpass\.vertex_attribute_divisor\.' 8
   pick 'draw\.renderpass\.(scissor|depth_bias|inverted_depth_ranges|shader_draw_parameters|linear_interpolation|zero_viewport_height|negative_viewport_height|large_viewport|offscreen_viewport|differing_interpolation)\.'
   pick 'draw\.renderpass\.(depth_clamp|multiple_clears_within_render_pass)\.' 4
} | sort -u > "$D/device/02-draw.txt"

{
   pick 'compute\.pipeline\.basic\.'
   pick 'compute\.pipeline\.(builtin_var|indirect_dispatch|shader_builtin_var)\.' 4
   pick 'compute\.pipeline\.' 400
   pick 'ssbo\.' 200
   pick 'ubo\.' 200
} | sort -u > "$D/device/03-compute.txt"

{
   pick 'pipeline\.monolithic\.' 1500
   pick 'texture\.filtering\.' 60
   pick 'texture\.mipmap\.' 10
   pick 'renderpasses\.renderpass1\.' 100
   pick 'api\.copy_and_blit\.' 2000
   pick 'api\.image_clearing\.' 500
} | sort -u > "$D/device/04-pipeline-texture-renderpass.txt"

{
   pick 'glsl\.' 400
   pick 'binding_model\.' 2000
   pick 'multiview\.masks\.'
   pick 'query_pool\.occlusion_query\.' 10
   pick 'memory\.allocation\.basic\.' 10
   pick 'rasterization\.' 150
   pick 'clipping\.' 6
   pick 'dynamic_state\.' 10
   pick 'fragment_operations\.' 3
   pick 'image\.' 1500
   pick 'spirv_assembly\.' 1000
   pick 'synchronization2\.' 2000
   pick 'api\.command_buffers\.' 3
   pick 'descriptor_indexing\.' 4
} | sort -u > "$D/device/05-misc.txt"

wc -l "$D/baseline.txt" "$D"/device/*.txt
