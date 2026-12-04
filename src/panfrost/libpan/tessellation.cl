/*
 * Copyright © 2026 lexia lim
 *
 * Derived from src/asahi/libagx/tessellation.cl and geometry.cl
 * (libagx_tess_setup_indirect, libagx_prefix_sum_tess, libagx_tess_*), which
 * are:
 * Copyright 2023 Alyssa Rosenzweig
 *
 * SPDX-License-Identifier: MIT
 */

#include "poly/cl/tessellator.h"
#include "poly/geometry.h"
#include "poly/tessellator.h"
#include "jm_patch.h"

/* Tessellation is emulated with compute jobs through src/poly, on the
 * Valhall GPUs with a Job Manager frontend: the tessellation control shader
 * runs as a compute job, the kernels below turn the tessellation levels it
 * wrote into domain points and indices, and the tessellation evaluation
 * shader is the vertex shader of the indexed draws they generate. The
 * tessellator itself is the one of src/poly, shared with the other drivers
 * that emulate the stage (see libagx_tess_* and libagx_prefix_sum_tess in
 * src/asahi/libagx, which these kernels follow).
 *
 * A patch is tessellated in two passes, with a prefix sum in between:
 *
 *    panlib_tess_<domain>(POLY_TESS_MODE_COUNT)        indices of each patch
 *    panlib_tess_prefix_sum                            where they go, and
 *                                                      the draws
 *    panlib_tess_<domain>(POLY_TESS_MODE_WITH_COUNTS)  domain points and
 *                                                      indices
 *
 * The domain points and the indices live in the poly heap. The parameters
 * are an array of struct poly_tess_params that the kernels read and
 * complete, one for each draw the rasterizer gets: the vertex IDs of
 * POLY_TES_MAX_PATCHES_PER_DRAW patches fit in the 32 bits of an index, so
 * that is how many patches a generated draw has at most (see
 * poly_tess_params::first_patch). The first element of the array is the one
 * the tessellator works from, and holds all the patches.
 *
 * The heap doesn't grow. A draw that doesn't fit in what is left of it is
 * dropped: the kernels that allocate check first, write empty draws and
 * leave nothing for the jobs behind them to do. For that to be exact nothing
 * else may allocate from the heap between a check and the allocations it
 * covers, which holds because the jobs that use the heap run one after the
 * other. */

#if PAN_ARCH == 9
/* What an allocation takes from the heap on top of its size, see
 * poly_heap_alloc_offs(). */
#define TESS_HEAP_ALLOC_PAD_B 16

/* Whether allocations that take size_B bytes from the heap in total,
 * TESS_HEAP_ALLOC_PAD_B of each included, leave it valid. */
static inline bool
tess_heap_fits(global struct poly_heap *heap, uint64_t size_B)
{
   return (uint64_t)heap->bottom + size_B < (uint64_t)heap->size;
}

static inline void
tess_write_empty_draws(global uint32_t *draws, uint32_t nr_draws)
{
   const uint32_t draw_words = sizeof(struct poly_indirect_draw) / 4;

   for (uint32_t i = 0; i < nr_draws * draw_words; i++)
      draws[i] = 0;
}

/* Tessellate one patch per workgroup: dispatch with
 * panlib_1d(poly_tess_params::nr_patches). The second pass has nothing to do
 * when the prefix sum found no room for the draw. */
KERNEL(1)
panlib_tess_isoline(constant struct poly_tess_params *p,
                    enum poly_tess_mode mode__2)
{
   if (mode__2 == POLY_TESS_MODE_WITH_COUNTS && !p->index_buffer)
      return;

   poly_tess_isoline_process(p, cl_global_id.x, mode__2);
}

KERNEL(1)
panlib_tess_tri(constant struct poly_tess_params *p,
                enum poly_tess_mode mode__2)
{
   if (mode__2 == POLY_TESS_MODE_WITH_COUNTS && !p->index_buffer)
      return;

   poly_tess_tri_process(p, cl_global_id.x, mode__2);
}

KERNEL(1)
panlib_tess_quad(constant struct poly_tess_params *p,
                 enum poly_tess_mode mode__2)
{
   if (mode__2 == POLY_TESS_MODE_WITH_COUNTS && !p->index_buffer)
      return;

   poly_tess_quad_process(p, cl_global_id.x, mode__2);
}

#define TESS_PREFIX_SUM_WG_SIZE 64

/* Turn the index counts of the patches (poly_tess_params::counts, written by
 * the counting pass) into their inclusive prefix sum, which is where the
 * second pass finds the indices of each patch, then allocate the index
 * buffer and write the draws the rasterizer gets to out_draws: nr_draws
 * VkDrawIndexedIndirectCommand whose firstIndex is an offset in the heap, in
 * 32-bit indices. Draw i has the patches from i *
 * POLY_TES_MAX_PATCHES_PER_DRAW on, and is empty if there are none. p is an
 * array of nr_draws parameters: the first element is the input, and is
 * copied to the others with the patch their draw starts from and, for a
 * shader that walks the indices of the draw itself (see
 * poly_load_tes_index()), where its indices start.
 *
 * The threads of the workgroup each take a contiguous share of the patches.
 * A thread adds its share up, and after all have, starts from what the shares
 * in front of it add up to. The sums saturate: a total that doesn't fit in
 * 32 bits doesn't fit in the heap either.
 *
 * The second pass takes memory for the domain points of each patch that has
 * indices. A patch has no more points than indices (each point is referenced
 * at least once), which bounds what the second pass takes from the heap
 * before any of it is allocated: if that doesn't fit, the draws are left
 * empty and the index buffer null, which the second pass takes as nothing to
 * do.
 *
 * Dispatch with panlib_1d(1). */
KERNEL(TESS_PREFIX_SUM_WG_SIZE)
panlib_tess_prefix_sum(global struct poly_tess_params *p, uint32_t nr_draws)
{
   local uint32_t shares[TESS_PREFIX_SUM_WG_SIZE];
   global uint32_t *counts = p->counts;
   const uint32_t nr_patches = p->nr_patches;
   const uint32_t tid = cl_local_id.x;
   const uint32_t per_thread =
      nr_patches / TESS_PREFIX_SUM_WG_SIZE +
      (nr_patches % TESS_PREFIX_SUM_WG_SIZE != 0 ? 1 : 0);
   const uint32_t start = min(tid * per_thread, nr_patches);
   const uint32_t end = min(start + per_thread, nr_patches);
   uint32_t sum = 0;

   for (uint32_t i = start; i < end; i++)
      sum = add_sat(sum, counts[i]);

   shares[tid] = sum;

   barrier(CLK_LOCAL_MEM_FENCE);

   sum = 0;
   for (uint32_t t = 0; t < tid; t++)
      sum = add_sat(sum, shares[t]);

   for (uint32_t i = start; i < end; i++) {
      sum = add_sat(sum, counts[i]);
      counts[i] = sum;
   }

   /* The draws are cut out of the sums of all the threads. */
   barrier(CLK_GLOBAL_MEM_FENCE);

   /* The last thread ends on the total. */
   if (tid != TESS_PREFIX_SUM_WG_SIZE - 1)
      return;

   global struct poly_heap *heap = p->heap;
   const uint32_t total = sum;
   const uint32_t index_size_B = sizeof(uint32_t);
   const uint64_t index_B = (uint64_t)total * index_size_B;
   const uint64_t points_B = (uint64_t)total * sizeof(struct poly_tess_point);
   const uint64_t allocs = (uint64_t)min(total, nr_patches) + 1;
   const bool fits =
      tess_heap_fits(heap, index_B + points_B + (allocs * TESS_HEAP_ALLOC_PAD_B));

   global uint32_t *index_buffer = NULL;
   uint32_t first_index = 0;

   if (fits) {
      const uint32_t alloc_B = poly_heap_alloc_offs(heap, index_B, 16);

      index_buffer = (global uint32_t *)(heap->base + alloc_B);
      first_index = alloc_B / index_size_B;
   }

   p->index_buffer = index_buffer;

   global uint32_t *draws = p->out_draws;
   const uint32_t draw_words = sizeof(struct poly_indirect_draw) / 4;

   for (uint32_t d = 0; d < nr_draws; d++) {
      const uint32_t first_patch = d * POLY_TES_MAX_PATCHES_PER_DRAW;
      uint32_t first_el = 0, end_el = 0;

      if (fits && first_patch < nr_patches) {
         const uint32_t patches =
            min(nr_patches - first_patch, POLY_TES_MAX_PATCHES_PER_DRAW);

         if (first_patch > 0)
            first_el = counts[first_patch - 1];

         end_el = counts[first_patch + patches - 1];
      }

      global uint32_t *draw = &draws[d * draw_words];

      draw[0] = end_el - first_el;       /* indexCount */
      draw[1] = 1;                       /* instanceCount */
      draw[2] = first_index + first_el;  /* firstIndex */
      draw[3] = 0;                       /* vertexOffset */
      draw[4] = 0;                       /* firstInstance */

      if (d > 0) {
         global uint32_t *src = (global uint32_t *)p;
         global uint32_t *dst = (global uint32_t *)&p[d];

         for (uint32_t w = 0; w < sizeof(struct poly_tess_params) / 4; w++)
            dst[w] = src[w];

         p[d].first_patch = first_patch;
         if (fits)
            p[d].index_buffer = index_buffer + first_el;
      }
   }
}

/* Size a tessellated draw on the GPU: the draw is indirect, so how many
 * patches it has is only known here. This fills what depends on it in the
 * vertex and tessellation parameters, takes the buffers of the stages from
 * the heap, and completes their compute jobs:
 *
 *    vs_job          COMPUTE job of the vertex shader, one workgroup per
 *                    vertex and instance
 *    tcs_job         COMPUTE job of the tessellation control shader, one
 *                    workgroup per patch and instance
 *    count_job       COMPUTE jobs of the two passes of the tessellator, one
 *    tess_job        workgroup per patch of all the instances
 *    prefix_sum_job  COMPUTE job of panlib_tess_prefix_sum, whose size is
 *                    fixed: it is only enabled or disabled
 *
 * draw is the VkDraw[Indexed]IndirectCommand of the application, indexed if
 * index_size_B is not zero. Vertices that don't make a whole patch are
 * dropped. A job with no workgroup is turned into a Null job, and so are all
 * the jobs if the predicate fails (see panlib_jm_predicate_pass()); the
 * parameters are left alone then, and whoever draws from
 * poly_tess_params::out_draws is given the same predicate.
 *
 * nr_draws is how many draws the prefix sum writes, and bounds the patches
 * the draw may have. A draw with more, or whose buffers don't fit in the
 * heap, is dropped: all the jobs are turned into Null jobs and the nr_draws
 * draws are written empty here.
 *
 * The prefix sum runs even when there is no patch: it is what writes the
 * (empty) draws.
 *
 * The CPU side of the contract is rule 4 of
 * src/panfrost/vulkan/jm/panvk_cmd_jobs.h: this kernel is queued with
 * Suppress Prefetch, the jobs it patches come right after it, depend on it
 * through slot 1, and all but the last have Suppress Prefetch too.
 * Everything is written, nothing accumulated but the heap bottom, which the
 * chain resets before it gets here: the kernel can run again when the batch
 * is submitted again.
 *
 * Dispatch with panlib_1d(1). */
KERNEL(1)
panlib_tess_setup_indirect_jm(global struct poly_tess_params *p /* output */,
                              global struct poly_vertex_params *vp /* output */,
                              constant uint *draw,
                              uint64_t index_buffer,
                              uint32_t index_size_B /* 0 if no index buffer */,
                              uint32_t index_buffer_range_el,
                              uint64_t vs_outputs /* Vertex output mask */,
                              uint32_t nr_draws,
                              global uint8_t *vs_job,
                              global uint8_t *tcs_job,
                              global uint8_t *count_job,
                              global uint8_t *prefix_sum_job,
                              global uint8_t *tess_job,
                              uint64_t pred_addr, uint32_t pred_inverted)
{
   const bool pass = panlib_jm_predicate_pass(pred_addr, pred_inverted);
   const uint32_t instance_count = draw[1];
   const uint32_t first_vertex = draw[2];
   const uint32_t in_patches = draw[0] / p->input_patch_size;
   const uint32_t vertex_count = in_patches * p->input_patch_size;
   const uint64_t unrolled_patches = (uint64_t)in_patches * instance_count;
   const uint64_t max_patches =
      (uint64_t)nr_draws * POLY_TES_MAX_PATCHES_PER_DRAW;

   /* Everything whose size depends on the number of patches, in one
    * allocation: the outputs of the control shader, then for each patch
    * where its domain points are and how many indices it has, and the
    * outputs of the vertex shader. The sizes are 64 bits wide until they
    * are known to fit in the heap. */
   const uint64_t patches = min(unrolled_patches, max_patches);
   const uint64_t tcs_out_offs = 0;
   const uint64_t coord_allocs_offs =
      tcs_out_offs + (patches * p->tcs_stride_el * 4);
   const uint64_t counts_offs = coord_allocs_offs + (patches * 4);
   const uint64_t vb_offs = (counts_offs + (patches * 4) + 15) & ~(uint64_t)15;
   const uint64_t alloc_B =
      vb_offs +
      (patches * p->input_patch_size * poly_tcs_in_size(1, vs_outputs));

   const bool fits = unrolled_patches <= max_patches &&
                     tess_heap_fits(p->heap, alloc_B + TESS_HEAP_ALLOC_PAD_B);

   if (!pass || !fits) {
      if (vs_job)
         panlib_jm_job_set_enabled(vs_job, MALI_JOB_TYPE_COMPUTE, false);
      panlib_jm_job_set_enabled(tcs_job, MALI_JOB_TYPE_COMPUTE, false);
      panlib_jm_job_set_enabled(count_job, MALI_JOB_TYPE_COMPUTE, false);
      panlib_jm_job_set_enabled(prefix_sum_job, MALI_JOB_TYPE_COMPUTE, false);
      panlib_jm_job_set_enabled(tess_job, MALI_JOB_TYPE_COMPUTE, false);

      if (pass)
         tess_write_empty_draws(p->out_draws, nr_draws);

      return;
   }

   global uchar *blob = poly_heap_alloc(p->heap, alloc_B, 16);

   p->tcs_buffer = (global float *)(blob + tcs_out_offs);
   p->coord_allocs = (global uint32_t *)(blob + coord_allocs_offs);
   p->counts = (global uint32_t *)(blob + counts_offs);
   p->patches_per_instance = in_patches;
   p->nr_patches = unrolled_patches;

   poly_vertex_params_set_draw(vp, vertex_count, instance_count);
   vp->output_buffer = (uintptr_t)(blob + vb_offs);
   vp->outputs = vs_outputs;

   /* The third word of an indexed command is the offset into the index
    * buffer in elements. Input assembly is done in software here, so it is
    * applied now. */
   if (index_size_B) {
      vp->index_buffer =
         poly_index_buffer(index_buffer, index_buffer_range_el, first_vertex,
                           index_size_B, nir_load_ro_sink_address_poly());
      vp->index_buffer_range_el =
         poly_index_buffer_range_el(index_buffer_range_el, first_vertex);
   }

   if (vs_job) {
      panlib_jm_patch_compute_job(vs_job, vp->grid[0], vp->grid[1],
                                  vp->grid[2]);
   }

   panlib_jm_patch_compute_job(tcs_job, in_patches, instance_count, 1);
   panlib_jm_patch_compute_job(count_job, unrolled_patches, 1, 1);
   panlib_jm_job_set_enabled(prefix_sum_job, MALI_JOB_TYPE_COMPUTE, true);
   panlib_jm_patch_compute_job(tess_job, unrolled_patches, 1, 1);
}

/* Count what a tessellated draw without a geometry shader sends to the
 * rasterizer: the primitives of the nr_draws draws the prefix sum wrote
 * (draws, poly_tess_params::out_draws), lists of verts_per_prim vertices
 * each. The sum is added to the reports of the counters that count them, null
 * for those that are not counting: the primitives generated, and the
 * clipping statistics, the clipper being given every primitive. Nothing is
 * counted when the predicate fails: the draws are not written then.
 *
 * The reports are read, added to and written back without any protection:
 * the job is queued with a job barrier, like the others that add to them.
 *
 * Dispatch with panlib_1d(1). */
KERNEL(1)
panlib_tess_count_prims(constant uint *draws, uint32_t nr_draws,
                        uint32_t verts_per_prim,
                        global uint64_t *prims_generated,
                        global uint64_t *clipping_invocations,
                        global uint64_t *clipping_primitives,
                        uint64_t pred_addr, uint32_t pred_inverted)
{
   if (!panlib_jm_predicate_pass(pred_addr, pred_inverted))
      return;

   const uint32_t draw_words = sizeof(struct poly_indirect_draw) / 4;
   uint64_t prims = 0;

   for (uint32_t d = 0; d < nr_draws; d++) {
      const uint32_t index_count = draws[d * draw_words];
      const uint32_t instance_count = draws[(d * draw_words) + 1];

      prims += (uint64_t)(index_count / verts_per_prim) * instance_count;
   }

   if (prims_generated)
      *prims_generated += prims;
   if (clipping_invocations)
      *clipping_invocations += prims;
   if (clipping_primitives)
      *clipping_primitives += prims;
}

/* Size the geometry shader stages of a tessellated draw: what
 * panlib_gs_setup_indirect_jm does for an indirect draw, for one of the
 * draws the tessellator generated (draw, an element of
 * poly_tess_params::out_draws). The evaluation shader takes the place of the
 * vertex shader: vs_job is its COMPUTE job, one workgroup per index of the
 * draw, and it finds its indices through its tessellation parameters, so
 * there is no index buffer to set up in the vertex parameters. xfb_job is
 * the COMPUTE job of the transform feedback variant of the geometry shader,
 * one workgroup per vertex and instance of gp->draw.
 *
 * The buffers of the stages come from the heap, behind what the tessellator
 * took. If they don't fit, the draw is dropped: the jobs are turned into
 * Null jobs and gp->draw is left empty. So it is when the predicate fails,
 * except that gp->draw is left alone then. gp->input_primitives is zeroed
 * either way. */
KERNEL(1)
panlib_tess_gs_setup_jm(global struct poly_vertex_params *vp /* output */,
                        global struct poly_geometry_params *gp /* output */,
                        global struct poly_heap *heap,
                        constant uint *draw,
                        uint64_t vs_outputs /* TES output mask */,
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
   const bool pass = panlib_jm_predicate_pass(pred_addr, pred_inverted);
   const uint32_t vertex_count = draw[0];
   const uint32_t instance_count = draw[1];
   const uint64_t vertices = (uint64_t)vertex_count * instance_count;
   const uint64_t prims =
      (uint64_t)u_decomposed_prims_for_vertices(prim, vertex_count) *
      instance_count;

   /* What poly_gs_setup_indirect() allocates. */
   uint64_t heap_B =
      (vertices * poly_tcs_in_size(1, vs_outputs)) + TESS_HEAP_ALLOC_PAD_B;

   if (is_prefix_summing)
      heap_B += (prims * gp->count_buffer_stride) + TESS_HEAP_ALLOC_PAD_B;

   if (shape == POLY_GS_SHAPE_DYNAMIC_INDEXED)
      heap_B += (prims * max_indices * 4) + TESS_HEAP_ALLOC_PAD_B;

   const bool fits = vertices <= UINT32_MAX && tess_heap_fits(heap, heap_B);

   if (!pass || !fits) {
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

      /* panlib_gs_prefix_sum is not patched: it must find nothing to sum. */
      gp->input_primitives = 0;

      if (pass) {
         gp->draw.index_count = 0;
         gp->draw.instance_count = 0;
      }

      return;
   }

   poly_gs_setup_indirect(0, draw, vp, gp, heap, vs_outputs, 0, 0, prim,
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
#endif
