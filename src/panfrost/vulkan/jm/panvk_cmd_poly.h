/*
 * Copyright © 2026 lexia lim
 * SPDX-License-Identifier: MIT
 */

#ifndef PANVK_CMD_POLY_H
#define PANVK_CMD_POLY_H

#ifndef PAN_ARCH
#error "PAN_ARCH must be defined"
#endif

#if PAN_ARCH != 9
#error "Only Valhall GPUs with a JM frontend emulate stages with job chains"
#endif

#include "panvk_cmd_buffer.h"
#include "panvk_cmd_jobs.h"
#include "panvk_cmd_precomp.h"

/*
 * Compute jobs inside a render batch (v9)
 * =======================================
 *
 * The hardware has a vertex stage and nothing else in front of the
 * rasterizer. Stages it doesn't have (geometry shaders) are
 * emulated the way the CSF backend does it, with the shader lowering and the
 * kernels of src/poly: they run as compute jobs that write their output to
 * memory, queued in the vertex/tiler/compute chain of the render batch in
 * front of the draw that consumes it.
 *
 * panvk_per_arch(jm_prepare_gfx_cs)() and panvk_per_arch(jm_launch_gfx_cs)()
 * build such jobs: they run a compute variant of a graphics stage with the
 * descriptors and sysvals of the graphics pipeline.
 */

/* A compute job that runs a compute variant of a graphics stage (the software
 * vertex shader, the variants of a geometry shader) in a render batch. */
struct panvk_jm_gfx_cs_info {
   /* The shader variant, and the descriptor state of the stage it belongs
    * to (cmdbuf->state.gfx.{vs,gs,...}.desc, prepared by the draw). */
   const struct panvk_shader_variant *cs;
   const struct panvk_shader_desc_state *desc;

   /* FAUs of the job. Zero to get a fresh copy made from the graphics
    * sysvals and push constants as they are now, which is what most callers
    * want: these shaders read per-draw parameters. */
   uint64_t push_uniforms;

   /* Number of workgroups, or gpu_wg_count if an earlier job of the chain
    * writes it in the job, see struct panvk_jm_compute_job_info. */
   struct pan_compute_dim wg_count;
   bool gpu_wg_count;
};

/* Allocate and fill the COMPUTE job described by info, without queueing it:
 * a GPU-patched job has to exist before its patcher is dispatched and to be
 * queued after it. Queue it with panvk_jm_add_job() or
 * panvk_jm_add_patched_job() on cmdbuf->cur_batch, which must be the batch of
 * the draw (call this between jm_draw_prepare() and jm_draw_finish(), and
 * count the job in panvk_jm_draw::extra_jobs).
 *
 * The job uses the local storage descriptor of the batch, whose thread and
 * workgroup storage sizes are raised to what the shader needs. */
VkResult panvk_per_arch(jm_prepare_gfx_cs)(
   struct panvk_cmd_buffer *cmdbuf, const struct panvk_jm_gfx_cs_info *info,
   struct pan_ptr *job);

/* jm_prepare_gfx_cs() and queue the job right away, waiting for the job
 * whose index is dep (zero for none). For jobs whose size the CPU knows.
 * Returns the index of the job, zero if it could not be allocated (the error
 * is recorded on the command buffer). */
unsigned panvk_per_arch(jm_launch_gfx_cs)(
   struct panvk_cmd_buffer *cmdbuf, const struct panvk_jm_gfx_cs_info *info,
   unsigned dep);

/* Driver sets and resource tables of the stages that only exist as compute
 * jobs or behind the hardware vertex stage: tessellation control,
 * tessellation evaluation, geometry. Called by the draw path when it prepares
 * the descriptors of a draw, after those of the vertex shader. */
VkResult panvk_per_arch(jm_poly_prepare_descs)(struct panvk_cmd_buffer *cmdbuf);

#endif
