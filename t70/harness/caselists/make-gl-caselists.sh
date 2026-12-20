#!/bin/bash
# Regenerate gl-baseline.txt, the GLES shim baseline list, from the mustpass
# lists of VK-GL-CTS 1.4.7.1: aosp gles2-main + gles3-main + gles31-main
# (dEQP-GLES*, <deqp>/gles-master.txt, 99 745 cases) and the
# khronos gles*-khr-main, gles32-khr-glesext and noctx lists (KHR-*, glcts;
# <deqp>/gl-master.txt holds both, as run-shim-gl.sh makes it). <deqp> =
# DEQP_DIR, default ~/work/mesa-harness/deqp (build-cts.sh).
# Sampling is deterministic ("every Nth case of the group").
#
# Complete: info, draw (GLES2, GLES3), instanced, draw_indirect,
# draw_base_vertex, vertex_attribute_binding, rasterizer_discard,
# geometry_shading, tessellation, tessellation_geometry_interaction,
# primitive_bounding_box, android_extension_pack, compute, synchronization,
# occlusion_query, fence_sync, texture.format (all three), texture.compressed,
# GLES31 fbo, multisample groups, sample_shading, draw_buffers_indexed,
# blend_equation_advanced, shaders.framebuffer_fetch, pbo.
# API-only groups, the cases whose result means something on the drm-shim
# (they change with every exposed limit, extension, stage or version):
# state_query, negative_api, debug, implementation_limits, layout_binding,
# default_vertex_attrib complete; program_interface_query and uniform_api
# every 4th case, separate_shader every 2nd.
# KHR: KHR-GLES2, KHR-GLESEXT, KHR-NoContext and KHR-GLES32 complete (the
# last one only runs on a driver that exposes ES 3.2), KHR-GLES3 and
# KHR-GLES31 every 4th case, KHR-GLES2.texture_3d.filtering every 20th (its
# CPU reference images take 10-30 s per case on the builder).
# Samples of everything else that touches draws, textures, FBOs and shaders.
set -euo pipefail
D=$(cd "$(dirname "$0")" && pwd)
DEQP=${DEQP_DIR:-${MESA_HARNESS_WORK:-$HOME/work/mesa-harness}/deqp}
M=$DEQP/gles-master.txt
K=$DEQP/gl-master.txt
MP=$DEQP/src/external/openglcts/data/gl_cts/data/mustpass/gles
if [ ! -s "$M" ]; then
   cat "$MP"/aosp_mustpass/main/gles{2,3,31}-main.txt > "$M"
fi
if [ ! -s "$K" ]; then
   cat "$MP"/aosp_mustpass/main/gles{2,3,31}-main.txt \
       "$MP"/khronos_mustpass/main/gles{2,3,31,32}-khr-main.txt \
       "$MP"/khronos_mustpass/main/gles32-khr-glesext.txt \
       "$MP"/khronos_mustpass_noctx/main/gles{2,32}-khr-noctx-main.txt \
       "$MP"/khronos_mustpass_single/main/gles{31,32}-khr-single.txt > "$K"
fi

# pick <regex after "dEQP-"> [every-Nth]
pick() {
   grep -E "^dEQP-$1" "$M" | awk -v n="${2:-1}" '(NR - 1) % n == 0' || true
}
# khr <regex after "KHR-"> [every-Nth]
khr() {
   grep -E "^KHR-$1" "$K" | awk -v n="${2:-1}" '(NR - 1) % n == 0' || true
}

{
   pick 'GLES(2|3|31)\.info\.'
   # draws
   pick 'GLES2\.functional\.draw\.'
   pick 'GLES3\.functional\.draw\.'
   pick 'GLES3\.functional\.instanced\.'
   pick 'GLES3\.functional\.primitive_restart\.' 4
   pick 'GLES3\.functional\.rasterizer_discard\.'
   pick 'GLES3\.functional\.vertex_arrays\.' 10
   pick 'GLES3\.functional\.transform_feedback\.' 10
   pick 'GLES31\.functional\.draw_indirect\.'
   pick 'GLES31\.functional\.draw_base_vertex\.'
   pick 'GLES31\.functional\.vertex_attribute_binding\.'
   # geometry and tessellation (GLES 3.2 / AEP)
   pick 'GLES31\.functional\.geometry_shading\.'
   pick 'GLES31\.functional\.tessellation\.'
   pick 'GLES31\.functional\.tessellation_geometry_interaction\.'
   pick 'GLES31\.functional\.primitive_bounding_box\.'
   pick 'GLES31\.functional\.android_extension_pack\.'
   # compute, synchronization, queries
   pick 'GLES31\.functional\.compute\.'
   pick 'GLES31\.functional\.synchronization\.'
   pick 'GLES31\.functional\.ssbo\.' 20
   pick 'GLES31\.functional\.image_load_store\.' 10
   pick 'GLES31\.functional\.atomic_counter\.' 5
   pick 'GLES3\.functional\.occlusion_query\.'
   pick 'GLES3\.functional\.fence_sync\.'
   # textures
   pick 'GLES2\.functional\.texture\.format\.'
   pick 'GLES3\.functional\.texture\.format\.'
   pick 'GLES31\.functional\.texture\.format\.'
   pick 'GLES3\.functional\.texture\.compressed\.'
   pick 'GLES2\.functional\.texture\.(specification|mipmap|size)\.' 6
   pick 'GLES3\.functional\.texture\.specification\.' 8
   pick 'GLES3\.functional\.texture\.(filtering|mipmap|vertex|units|swizzle)\.' 12
   pick 'GLES3\.functional\.texture\.(wrap|shadow)\.' 20
   pick 'GLES31\.functional\.texture\.(multisample|texture_buffer)\.' 4
   pick 'GLES31\.functional\.texture\.(gather|border_clamp|filtering|specification)\.' 12
   pick 'GLES31\.functional\.copy_image\.' 100
   pick 'GLES3\.functional\.pbo\.'
   pick 'GLES3\.functional\.read_pixels\.' 2
   # framebuffers
   pick 'GLES2\.functional\.fbo\.' 6
   pick 'GLES3\.functional\.fbo\.' 6
   pick 'GLES31\.functional\.fbo\.'
   pick 'GLES3\.functional\.fragment_out\.' 10
   pick 'GLES3\.functional\.draw_buffers_indexed\.'
   pick 'GLES31\.functional\.blend_equation_advanced\.'
   pick 'GLES2\.functional\.(multisample|multisampled_render_to_texture)\.'
   pick 'GLES3\.functional\.multisample\.'
   pick 'GLES31\.functional\.(multisample|sample_shading)\.'
   pick 'GLES3\.functional\.fragment_ops\.' 25
   # shaders
   pick 'GLES2\.functional\.shaders\.' 60
   pick 'GLES3\.functional\.shaders\.' 60
   pick 'GLES31\.functional\.shaders\.framebuffer_fetch\.'
   pick 'GLES31\.functional\.shaders\.' 25
   pick 'GLES3\.functional\.ubo\.' 25
   # API only
   pick 'GLES(2|3|31)\.functional\.state_query\.'
   pick 'GLES(2|3|31)\.functional\.negative_api\.'
   pick 'GLES31\.functional\.debug\.'
   pick 'GLES(2|3|31)\.functional\.implementation_limits\.'
   pick 'GLES31\.functional\.layout_binding\.'
   pick 'GLES3\.functional\.default_vertex_attrib\.'
   pick 'GLES31\.functional\.program_interface_query\.' 4
   pick 'GLES(2|3|31)\.functional\.uniform_api\.' 4
   pick 'GLES31\.functional\.separate_shader\.' 2
   # Khronos conformance (glcts)
   khr 'GLES2\.' | grep -v '^KHR-GLES2\.texture_3d\.filtering\.'
   khr 'GLES2\.texture_3d\.filtering\.' 20
   khr 'GLES3\.' 4
   khr 'GLES31\.' 4
   khr 'GLES32\.'
   khr 'GLESEXT\.'
   khr 'NoContext\.'
} | sort -u > "$D/gl-baseline.txt"

wc -l "$D/gl-baseline.txt"
cut -d. -f1-3 "$D/gl-baseline.txt" | sort | uniq -c | sort -rn | head -80
