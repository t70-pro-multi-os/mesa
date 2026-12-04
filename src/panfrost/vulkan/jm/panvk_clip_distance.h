/*
 * Copyright © 2026 lexia lim
 * SPDX-License-Identifier: MIT
 */

#ifndef PANVK_CLIP_DISTANCE_H
#define PANVK_CLIP_DISTANCE_H

#ifndef PAN_ARCH
#error "PAN_ARCH must be defined"
#endif

#if PAN_ARCH == 9

#include <stdbool.h>

#include "nir.h"

#include "panvk_macros.h"

struct panvk_cmd_buffer;
struct panvk_shader_variant;

/* shaderClipDistance on v9.
 *
 * The hardware has no user clip planes. The last pre-rasterization stage
 * writes its clip distances as ordinary varyings, in VARYING_SLOT_CLIP_DIST0
 * and VARYING_SLOT_CLIP_DIST1, and the fragment shader removes the samples
 * for which one of the interpolated distances is negative. A clip distance
 * is linear over the primitive, so this removes exactly the part of the
 * primitive that lies outside of the half-space, and a point, whose
 * distances are those of its only vertex, goes away as a whole.
 *
 * The clip edge is an edge of the primitive, so each sample is tested on its
 * own. A shader that runs once per fragment interpolates the distances at
 * each sample the rasterizer covers and clears the bits of the clipped ones
 * in the sample mask it outputs. A shader that knows the draw has one
 * sample, or that runs for each sample, discards instead.
 *
 * A fragment shader that is compiled together with the stage in front of it
 * tests the distances that stage writes, and none if it writes none. A
 * fragment shader compiled alone doesn't know them: it tests the distances
 * whose bit is set in the fs.clip_distance_mask sysval, which a draw fills
 * from the stage it runs with (struct panvk_shader_variant::vs). It only
 * loads a varying slot if a bit of that slot is set, so it never reads a
 * slot the vertex stage doesn't write.
 *
 * A draw without fragment shader still has to be clipped: it runs with a
 * fragment shader that does nothing else, see jm_clip_distance_bind_fs().
 *
 * A fragment shader compiled alone carries the test whatever it is paired
 * with. If it has no discard and no sample mask of its own, the test is the
 * only reason for it to count as a shader that changes coverage, with what
 * that costs: it runs when nothing else requires it, depth and stencil are
 * updated late and forward pixel kill is off. None of that is needed with a
 * vertex stage that writes no clip distance, as the mask is zero then and
 * the shader leaves the coverage as the rasterizer made it: such a draw
 * treats the shader as the one it was before the pass, see
 * panvk_fs_clip_is_inert() and struct panvk_shader_variant::fs. This assumes
 * the hardware accepts a shader that outputs its coverage unchanged in a
 * draw that says the shader doesn't modify it.
 *
 * A change of coverage makes the depth/stencil update late. A fragment
 * shader that asks for early fragment tests keeps its tests early, but its
 * update is late too while it clips, as a clipped sample must not reach the
 * depth and stencil buffers nor be counted by an occlusion query. The
 * hardware has one coverage for the fragment: while such a shader clips, a
 * discard of its own withholds the update and the count as well, where the
 * specification wants them unaffected by the discard.
 */

/* The fragment shader is compiled alone, the clip distances come from
 * fs.clip_distance_mask. */
#define PANVK_FS_CLIP_DISTANCES_DYNAMIC 0xff

#define PANVK_MAX_CLIP_DISTANCES 8

/* Make a fragment shader remove the samples that have a negative clip
 * distance. count is the number of clip distances of the stage in front, or
 * PANVK_FS_CLIP_DISTANCES_DYNAMIC. single_sample tells that the shader is
 * only used by draws that have one sample. Runs on input and output
 * variables. only_kill tells whether the shader has no discard and no
 * sample mask output besides those of the pass. */
bool panvk_per_arch(nir_lower_fs_clip_distance)(nir_shader *nir,
                                                unsigned count,
                                                bool single_sample,
                                                bool *only_kill);

/* Whether fs clips the primitives hw_vs produces. */
bool panvk_per_arch(jm_clip_distance_active)(
   const struct panvk_shader_variant *hw_vs,
   const struct panvk_shader_variant *fs);

/* Give a draw whose hardware vertex stage writes clip distances a fragment
 * shader when the application bound none, and take it back when it is no
 * longer needed. Must be called before the fragment shader of a draw that
 * rasterizes is looked at. */
VkResult panvk_per_arch(jm_clip_distance_bind_fs)(
   struct panvk_cmd_buffer *cmdbuf, const struct panvk_shader_variant *hw_vs);

#endif /* PAN_ARCH == 9 */

#endif /* PANVK_CLIP_DISTANCE_H */
