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
#include "panvk_cmd_tess.h"

/*
 * Geometry shaders on the Job Manager (v9)
 * ========================================
 *
 * The hardware has a vertex stage and nothing else in front of the
 * rasterizer. Geometry shaders are emulated the way the CSF backend does it,
 * with the shader lowering and the kernels of src/poly: the stages run as
 * compute jobs that write their output to memory, and the hardware vertex
 * stage of the draw that follows only fetches it (the "rasterization"
 * variant of the geometry shader, see get_hw_vs()).
 *
 * This header has two layers:
 *
 *  1. Compute jobs inside a render batch: panvk_per_arch(jm_prepare_gfx_cs)()
 *     and panvk_per_arch(jm_launch_gfx_cs)(). They run a compute variant of
 *     a graphics stage with the descriptors and sysvals of the graphics
 *     pipeline, in the vertex/tiler/compute chain of the current batch.
 *
 *  2. The poly chain, panvk_per_arch(jm_poly_draw)(): what a draw becomes
 *     when a geometry shader is bound. It is laid out as a list of stages in
 *     jm/panvk_vX_cmd_draw_poly.c, each of which queues at most a couple of
 *     jobs, and ends with the three stages of an ordinary draw
 *     (jm_draw_prepare/emit/finish in jm/panvk_cmd_buffer.h).
 *
 * Tessellation shaders are emulated the same way and their draws go through
 * the poly chain too, with a list of stages of their own, which the stages
 * of a geometry shader follow if there is one: see jm/panvk_cmd_tess.h. The
 * rest of this comment is about geometry shaders.
 *
 * The chain, in queueing order. "SP" is Suppress Prefetch, "d1"/"d2" the
 * dependency slots (jm/panvk_cmd_jobs.h). Stages in brackets only run when
 * needed, slots are where other features plug in:
 *
 *    direct draw (everything is known to the CPU):
 *
 *       [heap init]      WRITE_VALUE, once per batch
 *       SW VS            COMPUTE, d2 = previous job of the chain
 *       [pre-GS]         for transform feedback and queries: WRITE_VALUE
 *                        zeroing the counts, COMPUTE count variant (if the
 *                        GS has dynamic counts), COMPUTE
 *                        panlib_gs_prefix_sum (if transform feedback needs
 *                        the count of each primitive), then COMPUTE pre-GS
 *                        kernel with a job barrier, each with d2 = previous
 *                        job
 *       GS main          COMPUTE, d2 = previous job
 *       [XFB]            COMPUTE transform feedback variant, d2 = GS main
 *       [query counters] COMPUTE panlib_query_add, see
 *                        struct panvk_jm_poly_chain::prims_scratch
 *       draw             MALLOC_VERTEX per layer, d1 = previous job
 *
 *    indirect draw, or anything else whose vertex count only the GPU knows
 *    (primitive restart is unrolled on the GPU first):
 *
 *       [heap init]      WRITE_VALUE, once per batch
 *       [draw count]     COMPUTE panlib_resolve_indirect_draws: the command
 *                        of a draw with a count buffer, emptied if the draw
 *                        is past the count
 *       [unroll restart] COMPUTE panlib_unroll_restart
 *       [VS parameters]  COMPUTE panlib_draw_indirect_array_helper without
 *                        jobs: gl_BaseVertex/gl_BaseInstance/gl_DrawID and
 *                        the per-instance attributes of the SW VS
 *       setup            COMPUTE panlib_gs_setup_indirect_jm (SP): fills the
 *                        vertex and geometry parameters, patches the
 *                        compute jobs below
 *       SW VS            COMPUTE (SP), d1 = setup
 *       [pre-GS]         as above, all SP, the count variant and the
 *                        pre-GS kernel with d1 = setup
 *       GS main          COMPUTE, d1 = setup, d2 = previous job
 *       [XFB]            COMPUTE, d1 = setup, d2 = GS main
 *       [query counters] as above
 *       draw             COMPUTE panlib_draw_indirect_array_helper (SP),
 *                        d1 = previous job, reading
 *                        poly_geometry_params::draw
 *                        MALLOC_VERTEX per layer, d1 = helper
 *
 * Compute jobs are chained one after the other through slot 2 (slot 1 is
 * taken by the patcher when there is one), and the chains of consecutive
 * draws are chained too (panvk_batch::poly.last_job): the jobs of a chain
 * share the poly heap and the parameter buffers, and nothing says the job
 * manager runs independent jobs in the order they were queued.
 *
 * Conditional rendering (rule 6 of jm/panvk_cmd_jobs.h): in a GPU-sized
 * chain the setup kernel and the draw helper take the predicate and leave
 * Null jobs behind when it fails. In a direct chain, the compute jobs and the
 * draw are predicated like any job the CPU emits complete (rule 6b). Heap
 * reset and restart unrolling run either way: they only write memory the
 * chain owns.
 *
 * Memory:
 *
 *  - struct poly_vertex_params and struct poly_geometry_params are uploaded
 *    for each draw (the kernels write to them) and reach the shaders through
 *    the poly.vertex_params and poly.geometry_params sysvals.
 *  - A direct draw gets its vertex output buffer and, for dynamic
 *    topologies, its index buffer from the varying pool of the command
 *    buffer: GPU-only memory that lives as long as the command buffer.
 *  - Everything whose size only the GPU knows comes from the poly heap of
 *    the device (128 MiB, allocated on fault, doesn't grow). The first chain
 *    of a batch that needs it resets it: nothing on v9 reads the heap after
 *    the vertex/tiler/compute chain of its batch has run (the hardware
 *    vertex stage leaves what it fetched in vertex packets, which live in
 *    the tiler heap). To bound what a batch takes from it, the batch is
 *    split every PANVK_JM_POLY_MAX_HEAP_DRAWS_PER_BATCH draws that use the
 *    heap. Tessellated draws are not bounded that way: each resets the heap,
 *    see jm/panvk_cmd_tess.h.
 */

/* How many jobs the stages of a chain may queue in front of the jobs of the
 * draw itself. Only used to reserve job indices, so it is generous: the
 * longest chain queues twenty-three, and the slots above need room for a few
 * more.
 * Under conditional rendering, panvk_jm_add_predicated_job() may queue a
 * predicate patcher in front of a stage's job: those patchers are not part
 * of this bound, jm_draw_prepare() reserves one for each of the jobs on top
 * (struct panvk_jm_draw::extra_jobs). */
#define PANVK_JM_POLY_MAX_PRE_RASTER_JOBS 32

/* The batch is split when this many of its draws took memory from the poly
 * heap, which is then reset. Same order of magnitude as the split of
 * Bifrost indirect draws, which use the heap for their varyings. */
#define PANVK_JM_POLY_MAX_HEAP_DRAWS_PER_BATCH 1024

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

/* Whether draws have to go through panvk_per_arch(jm_poly_draw)() with the
 * shaders that are bound now. */
static inline bool
panvk_jm_poly_needed(const struct panvk_cmd_buffer *cmdbuf)
{
   return cmdbuf->state.gfx.gs.shader != NULL ||
          cmdbuf->state.gfx.tes.shader != NULL;
}

/* State of one chain: one draw of the application going through the stages
 * listed at the top of this file. Stages read what the previous ones left
 * here, and add what the next ones need. */
struct panvk_jm_poly_chain {
   /* The draw the application asked for. If it is indirect, it is a single
    * draw: indirect.draw_count is 1. A count buffer only lives until the
    * draw count stage, which replaces the command by one that carries the
    * outcome. */
   struct panvk_draw_info api;

   /* Index of the draw in its draw call (gl_DrawID). */
   uint32_t first_draw;

   /* The draw that input assembly works from: api, or the indexed indirect
    * draw that unrolling primitive restart produced. */
   struct panvk_draw_info ia;

   /* The vertex and geometry parameters are filled by the GPU (setup
    * stage), because the draw is indirect or had its restarts unrolled. The
    * sizes of the compute jobs and the draw that gets rasterized are only
    * known there. */
   bool gpu_params;

   /* Something in the chain allocates from the poly heap. */
   bool uses_heap;

   /* Shaders: compute variant of the vertex shader with the descriptor
    * state of its stage, geometry shader (NULL if there is none, in a
    * tessellated draw) and its main compute variant. Once the tessellator
    * has run, the geometry shader stages of a tessellated draw find the
    * compute variant of the evaluation shader in sw_vs. */
   const struct panvk_shader_variant *sw_vs;
   const struct panvk_shader_desc_state *sw_vs_desc;
   const struct panvk_shader *gs;
   const struct panvk_shader_variant *gs_main;

   /* A pipeline statistics query counts what the geometry shader stage does
    * (PANVK_QUERY_GS_STATS): the pre-GS kernel of src/poly runs, after the
    * count variant of the geometry shader if the number of primitives it
    * emits is only known by running it. count_buffer is where that variant
    * adds them up, zero if it doesn't run. */
   bool gs_stats;

   /* The draw captures transform feedback (panvk_jm_xfb_capturing()): after
    * the pre-GS kernel has worked out where in the buffers its primitives
    * go and how many fit, and the main variant has written the index buffer
    * of the draw, the transform feedback variant of the geometry shader
    * writes them, one invocation per vertex of the rasterization draw. */
   bool xfb;

   /* The pre-GS kernel of src/poly runs: for gs_stats, for xfb, or for a
    * primitives generated query, which it counts. It reads how many
    * primitives the geometry shader emits to each vertex stream from the
    * count buffer if that is not static.
    *
    * count_buffer is the buffer when the count variant adds all the input
    * primitives up in a single entry, which a job zeroes first; zero if it
    * doesn't run, or if the geometry shader wants an entry per input
    * primitive (poly_gs_info::prefix_sum, see poly_prepare_pre_gs()). */
   bool pre_gs;
   uint64_t count_buffer;

   /* Device address of POLY_MAX_VERTEX_STREAMS 32-bit words that a job
    * zeroes and the pre-GS kernel then adds the primitives of each stream
    * to, for the streams of prims_shared: those have two query counters that
    * both want the number (primitives generated, and the primitives needed
    * of a transform feedback query), and the kernel knows one address per
    * stream. */
   uint64_t prims_scratch;
   uint8_t prims_shared;

   /* The draw that gets rasterized, see struct panvk_jm_draw. draw.api_info
    * points to api. */
   struct panvk_jm_draw draw;

   /* Index of the last job the chain queued, zero if none yet. The next job
    * waits for it. Use the helpers below to queue jobs. */
   unsigned last_job;

   /* The job the chain was waiting for when the heap reset, which waits for
    * nothing, became its last job: the next job of the chain, a kernel,
    * waits for both. Zero otherwise. */
   unsigned heap_reset_dep;

   /* With gpu_params: the setup job, which is the patcher of the compute
    * jobs of the stages, how many of those are still to be queued, and the
    * jobs it knows about. */
   unsigned setup_job;
   unsigned patched_jobs_left;
   struct pan_ptr vs_job;
   struct pan_ptr gs_job;
   struct pan_ptr count_job;
   struct pan_ptr pre_gs_job;
   struct pan_ptr xfb_job;

   /* FAUs of the software vertex shader, for the job that writes its draw
    * parameters. */
   uint64_t sw_vs_faus;

   /* Tessellation, see jm/panvk_cmd_tess.h. tess.tcs is NULL when the draw
    * is not tessellated. */
   struct panvk_jm_tess_chain tess;
};

/* Prepare the COMPUTE job of the software vertex shader in chain->vs_job,
 * sized by the vertex parameters of the draw, or by the setup stage with
 * chain->gpu_params. The job is left null if the shader has nothing to
 * run. For the setup stages, which need the address of the job. */
VkResult panvk_per_arch(jm_poly_prepare_sw_vs_job)(
   struct panvk_cmd_buffer *cmdbuf, struct panvk_jm_poly_chain *chain);

/* The pieces of the geometry shader chain that the chain of a tessellated
 * draw runs behind the tessellator, see jm/panvk_cmd_tess.h. */

/* Fill the geometry parameters of a draw whose input primitives are prim, for
 * the caller to upload: everything the CPU knows if the geometry shader
 * stages are sized by a setup kernel (gpu_params), the direct draw of
 * chain->api otherwise. */
VkResult panvk_per_arch(jm_poly_init_gs_params)(
   struct panvk_cmd_buffer *cmdbuf, struct panvk_jm_poly_chain *chain,
   enum mesa_prim prim, bool gpu_params, struct poly_geometry_params *gp);

/* Prepare the COMPUTE jobs of the geometry shader stages (chain->gs_job,
 * count_job, pre_gs_job, xfb_job), sized like jm_poly_prepare_sw_vs_job()
 * sizes the job of the vertex shader. */
VkResult panvk_per_arch(jm_poly_prepare_gs_jobs)(
   struct panvk_cmd_buffer *cmdbuf, struct panvk_jm_poly_chain *chain);

/* Queue the stages from the software vertex shader to the last one in front
 * of the rasterization draw: the pre-GS stage, the main variant of the
 * geometry shader, transform feedback capture and the query counters. With
 * chain->gpu_params, the jobs were prepared and their setup kernel is
 * queued. */
VkResult panvk_per_arch(jm_poly_queue_gs_stages)(
   struct panvk_cmd_buffer *cmdbuf, struct panvk_jm_poly_chain *chain);

/* Fill chain->draw.info with the draw the rasterization variant of the
 * geometry shader runs on, from the geometry parameters in
 * cmdbuf->state.gfx.poly. */
void panvk_per_arch(jm_poly_init_gs_raster_draw)(
   struct panvk_cmd_buffer *cmdbuf, struct panvk_jm_poly_chain *chain);

/* Barrier and grid for a precompiled kernel queued as the next job of the
 * chain (panlib_*_struct(&precomp_ctx, grid, barrier, args)): it waits for
 * the previous job of the chain, and keeps the job manager from fetching
 * what follows if jobs patched by the setup stage are still to come (rule 4b
 * of jm/panvk_cmd_jobs.h). Call panvk_jm_poly_job_queued() afterwards. */
static inline enum panlib_barrier
panvk_jm_poly_kernel_barrier(const struct panvk_jm_poly_chain *chain)
{
   return chain->patched_jobs_left > 0 ? PANVK_JM_PATCHER_BARRIER
                                       : PANLIB_BARRIER_NONE;
}

static inline struct panlib_precomp_grid
panvk_jm_poly_kernel_grid(const struct panvk_jm_poly_chain *chain, uint32_t x)
{
   return panlib_1d_with_jm_deps(x, chain->heap_reset_dep, chain->last_job);
}

/* Record that the last job on the chain of the batch belongs to this poly
 * chain. */
static inline void
panvk_jm_poly_job_queued(struct panvk_cmd_buffer *cmdbuf,
                         struct panvk_jm_poly_chain *chain)
{
   chain->last_job = panvk_jm_last_job(cmdbuf->cur_batch);
   chain->heap_reset_dep = 0;
}

/* Queue a job of the chain of the given type: it waits for the previous job
 * of the chain. patched says whether it is one of the jobs the setup stage
 * completes. flags may ask for PANVK_JM_JOB_BARRIER; Suppress Prefetch is
 * taken care of. Returns its index. */
static inline unsigned
panvk_jm_poly_add_job(struct panvk_cmd_buffer *cmdbuf,
                      struct panvk_jm_poly_chain *chain,
                      enum mali_job_type type, const struct pan_ptr *job,
                      bool patched, unsigned flags)
{
   struct panvk_batch *batch = cmdbuf->cur_batch;

   assert(!(flags & PANVK_JM_JOB_SUPPRESS_PREFETCH));

   if (patched) {
      assert(chain->setup_job != 0 && chain->patched_jobs_left > 0);
      chain->patched_jobs_left--;
   }

   /* Every job between the setup stage and the last job it patches keeps
    * the job manager from looking ahead, whether it is patched itself or
    * not. */
   if (chain->patched_jobs_left > 0)
      flags |= PANVK_JM_JOB_SUPPRESS_PREFETCH;

   if (patched) {
      /* The patcher takes slot 1. The chain is linear, so the setup job
       * already waited for everything before it. */
      const unsigned dep2 =
         chain->last_job != chain->setup_job ? chain->last_job : 0;

      chain->last_job = panvk_jm_add_patched_job(batch, type, flags,
                                                 chain->setup_job, dep2, job);
   } else if (chain->gpu_params) {
      /* In a GPU-sized chain the setup stage predicates the compute jobs,
       * and unpatched jobs only write memory owned by the chain. */
      chain->last_job =
         panvk_jm_add_job(batch, type, flags, 0, chain->last_job, job);
   } else {
      /* Nothing else completes the job, so conditional rendering predicates
       * it on its own (rule 6b of jm/panvk_cmd_jobs.h): the stages of a draw
       * that is discarded must not have side effects either. */
      chain->last_job = panvk_jm_add_predicated_job(
         cmdbuf, type, flags, 0, chain->last_job, job);
   }

   return chain->last_job;
}

/* Queue a compute job of the chain that was prepared with
 * jm_prepare_gfx_cs(). patched says whether it is one of the jobs the setup
 * stage completes (info.gpu_wg_count). Returns its index. */
static inline unsigned
panvk_jm_poly_add_compute_job(struct panvk_cmd_buffer *cmdbuf,
                              struct panvk_jm_poly_chain *chain,
                              const struct pan_ptr *job, bool patched)
{
   return panvk_jm_poly_add_job(cmdbuf, chain, MALI_JOB_TYPE_COMPUTE, job,
                                patched, 0);
}

/* Transform feedback is captured by the geometry shader stage. Call this
 * before a draw of prim primitives looks at the bound shaders: while
 * transform feedback is active and the last stage is a vertex shader or a
 * tessellation evaluation shader that captures, a geometry shader that
 * passes its outputs through is bound behind it
 * (panvk_per_arch(get_passthrough_gs)()), and unbound again when no draw
 * needs it anymore. A geometry shader of the application is left alone. */
void panvk_per_arch(jm_xfb_bind_passthrough_gs)(struct panvk_cmd_buffer *cmdbuf,
                                                enum mesa_prim prim);

/* Whether the draws capture transform feedback with the shaders that are
 * bound now. */
static inline bool
panvk_jm_xfb_capturing(const struct panvk_cmd_buffer *cmdbuf)
{
   const struct panvk_shader *gs = cmdbuf->state.gfx.gs.shader;

   return cmdbuf->state.xfb.active && gs && gs->gs_info.xfb;
}

/* A draw whose vertex count is what a transform feedback buffer captured
 * (vkCmdDrawIndirectByteCountEXT()). */
struct panvk_jm_xfb_byte_count {
   /* Device address of the counter of the buffer: a 32-bit byte count. */
   uint64_t counter;

   /* The draw has (byte count - counter_offset) / vertex_stride vertices. */
   uint32_t counter_offset;
   uint32_t vertex_stride;

   uint32_t instance_count;
   uint32_t first_instance;
};

/* Queue the job that turns a byte count into a VkDrawIndirectCommand, behind
 * everything queued so far, and return the device address of the command,
 * zero on allocation failure (the error is recorded on the command buffer).
 * An indirect draw that reads the command must wait for the last job of
 * cmdbuf->cur_batch as it is when this returns, if it ends up in the same
 * batch. */
uint64_t panvk_per_arch(jm_xfb_byte_count_draw)(
   struct panvk_cmd_buffer *cmdbuf,
   const struct panvk_jm_xfb_byte_count *byte_count);

/* Draw with the current state, which has a geometry shader or tessellation
 * shaders bound (panvk_jm_poly_needed()). info is the draw of the
 * application: direct, or a single indirect draw (indirect.draw_count == 1)
 * whose index in its draw call is first_draw. If it has a count buffer, the
 * draw only happens when first_draw is below the count. */
void panvk_per_arch(jm_poly_draw)(struct panvk_cmd_buffer *cmdbuf,
                                  const struct panvk_draw_info *info,
                                  uint32_t first_draw);

#endif
