/*
 * Copyright 2026 Collabora Ltd.
 * SPDX-License-Identifier: MIT
 */

#include "poly/cl/restart.h"
#include "poly/geometry.h"
#include "jm_patch.h"

/* Geometry and tessellation shaders are emulated with compute through
 * src/poly. Bifrost (v6/v7) doesn't go there, the kernels below are for
 * Valhall and later. */

#if PAN_ARCH >= 9
/* Turn an indexed draw with primitive restart into a list draw without. The
 * new indices are allocated from the heap and the new draw is written to
 * out_draw as a VkDrawIndexedIndirectCommand whose firstIndex is an offset in
 * the heap, in indices of the same size as the input.
 *
 * Dispatch with panlib_1d(1): the workgroup is one subgroup wide, which is
 * what poly_unroll_restart() expects when it is given no scratch memory. */
KERNEL(16)
panlib_unroll_restart(global uint32_t *out_draw,
                      global struct poly_heap *heap,
                      constant uint *in_draw,
                      uint64_t index_buffer,
                      uint32_t index_buffer_range_el,
                      uint32_t index_size_log2,
                      uint32_t restart_index,
                      uint32_t flatshade_first,
                      uint mode__11)
{
   const uint32_t index_size_B = 1 << index_size_log2;
   const enum mesa_prim mode = poly_uncompact_prim(mode__11);

   poly_unroll_restart(out_draw, heap, in_draw, index_buffer,
                       index_buffer_range_el, index_size_B, restart_index,
                       flatshade_first, mode, NULL);
}
#endif

#if PAN_ARCH >= 10
KERNEL(1)
panlib_gs_setup_indirect(global struct poly_vertex_params *vp /* output */,
                         global struct poly_geometry_params *gp /* output */,
                         global struct poly_heap *heap,
                         uint64_t index_buffer,
                         uint32_t index_size_B /* 0 if no index bffer */,
                         uint32_t index_buffer_range_el,
                         constant uint *draw,
                         uint64_t vs_outputs /* Vertex (TES) output mask */,
                         uint prim /* Input primitive type, mesa_prim */,
                         uint is_prefix_summing,
                         uint max_indices,
                         uint shape /* poly_gs_shape */)
{
   poly_gs_setup_indirect(index_buffer, draw, vp, gp, heap, vs_outputs,
                          index_size_B, index_buffer_range_el, prim,
                          is_prefix_summing, max_indices, shape);
}
#endif

#if PAN_ARCH == 9
/* Job Manager flavour of panlib_gs_setup_indirect. On top of filling the
 * vertex and geometry parameters of an indirect draw (see
 * poly_gs_setup_indirect()), it completes the compute jobs that run the
 * vertex shader and the geometry shader for that draw: a command stream reads
 * their size from the parameters when it gets there, a job chain has to be
 * patched before it does. This saves one patcher per job.
 *
 *    vs_job      COMPUTE job of the vertex (or tessellation evaluation)
 *                shader, dispatched as vp->grid[0..2] workgroups
 *    gs_job      COMPUTE job of the geometry shader, dispatched as
 *                gp->grid[0..2] workgroups
 *    count_job   COMPUTE job of the count variant of the geometry shader,
 *                dispatched as gp->grid[0..2] workgroups too
 *    pre_gs_job  COMPUTE job of the pre-GS kernel, whose size is fixed: it
 *                is only enabled or disabled
 *    xfb_job     COMPUTE job of the transform feedback variant of the
 *                geometry shader, dispatched as one workgroup per vertex
 *                and instance of gp->draw
 *
 * Any can be null if the stage has nothing to run. A job with no workgroup
 * is turned into a Null job, and so are all the jobs if the predicate fails
 * (see panlib_jm_predicate_pass()). The parameters are left alone then, but
 * for gp->input_primitives, which is zeroed: panlib_gs_prefix_sum is not
 * patched, and the count buffer the parameters name belongs to an earlier
 * run of the batch. Whoever draws from gp->draw is given the same predicate.
 *
 * The draw itself is not patched here: gp->draw is a draw command for
 * panlib_draw_indirect_array_helper, which has to wait for the job that runs
 * last before the draw anyway.
 *
 * The CPU side of the contract is rule 4 of
 * src/panfrost/vulkan/jm/panvk_cmd_jobs.h: this kernel is queued with
 * Suppress Prefetch, the jobs it patches come right after it, depend on it
 * through slot 1, and all but the last have Suppress Prefetch too.
 * Everything is written, nothing accumulated but the heap bottom, which the
 * chain resets before it gets here: the kernel can run again when the batch
 * is submitted again. */
KERNEL(1)
panlib_gs_setup_indirect_jm(global struct poly_vertex_params *vp /* output */,
                            global struct poly_geometry_params *gp /* output */,
                            global struct poly_heap *heap,
                            uint64_t index_buffer,
                            uint32_t index_size_B /* 0 if no index buffer */,
                            uint32_t index_buffer_range_el,
                            constant uint *draw,
                            uint64_t vs_outputs /* Vertex (TES) output mask */,
                            uint prim /* Input primitive type, mesa_prim */,
                            uint is_prefix_summing,
                            uint max_indices,
                            uint shape /* poly_gs_shape */,
                            global uint8_t *vs_job,
                            global uint8_t *gs_job,
                            global uint8_t *count_job,
                            global uint8_t *pre_gs_job,
                            global uint8_t *xfb_job,
                            uint64_t pred_addr, uint32_t pred_inverted)
{
   if (!panlib_jm_predicate_pass(pred_addr, pred_inverted)) {
      if (vs_job)
         panlib_jm_job_set_enabled(vs_job, MALI_JOB_TYPE_COMPUTE, false);
      if (gs_job)
         panlib_jm_job_set_enabled(gs_job, MALI_JOB_TYPE_COMPUTE, false);
      if (count_job)
         panlib_jm_job_set_enabled(count_job, MALI_JOB_TYPE_COMPUTE, false);
      if (pre_gs_job)
         panlib_jm_job_set_enabled(pre_gs_job, MALI_JOB_TYPE_COMPUTE, false);
      if (xfb_job)
         panlib_jm_job_set_enabled(xfb_job, MALI_JOB_TYPE_COMPUTE, false);
      gp->input_primitives = 0;
      return;
   }

   poly_gs_setup_indirect(index_buffer, draw, vp, gp, heap, vs_outputs,
                          index_size_B, index_buffer_range_el, prim,
                          is_prefix_summing, max_indices, shape);

   if (vs_job) {
      panlib_jm_patch_compute_job(vs_job, vp->grid[0], vp->grid[1],
                                  vp->grid[2]);
   }

   if (gs_job) {
      panlib_jm_patch_compute_job(gs_job, gp->grid[0], gp->grid[1],
                                  gp->grid[2]);
   }

   if (count_job) {
      panlib_jm_patch_compute_job(count_job, gp->grid[0], gp->grid[1],
                                  gp->grid[2]);
   }

   if (pre_gs_job)
      panlib_jm_job_set_enabled(pre_gs_job, MALI_JOB_TYPE_COMPUTE, true);

   if (xfb_job) {
      panlib_jm_patch_compute_job(xfb_job, gp->draw.vertex_count,
                                  gp->draw.instance_count, 1);
   }
}

/* Workgroup size of panlib_gs_prefix_sum: as many subgroups as a subgroup
 * has lanes, which is the most poly_work_group_scan_inclusive_add() can
 * take. */
#define PANLIB_GS_PREFIX_SUM_WG_SIZE 256

/* Prefix sum of the count buffer of a geometry shader: the count variant
 * leaves the number of primitives each input primitive emits, the pre-GS
 * kernel and the transform feedback variant want the number emitted up to
 * and including each input primitive. Dispatch with one workgroup per word
 * of a count (poly_gs_info::count_words). An empty draw has no count buffer
 * and nothing is read; the setup kernel of a draw sized by the GPU makes
 * the draw empty when its predicate fails. */
KERNEL(PANLIB_GS_PREFIX_SUM_WG_SIZE)
panlib_gs_prefix_sum(constant struct poly_geometry_params *gp)
{
   local uint scratch[PANLIB_GS_PREFIX_SUM_WG_SIZE / 16];

   poly_prefix_sum(scratch, gp->count_buffer, gp->input_primitives,
                   gp->count_buffer_stride / 4, cl_group_id.x,
                   PANLIB_GS_PREFIX_SUM_WG_SIZE);
}
#endif
