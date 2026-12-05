/*
 * Copyright © 2026 lexia lim
 *
 * Derived from src/panfrost/vulkan/jm/panvk_vX_cmd_tess.c, which follows
 * src/asahi/vulkan/hk_cmd_draw.c (hk_upload_tess_params(),
 * hk_launch_tess()), which is:
 * Copyright 2024 Valve Corporation
 * Copyright 2024 Alyssa Rosenzweig
 * Copyright 2022-2023 Collabora Ltd. and Red Hat Inc.
 *
 * SPDX-License-Identifier: MIT
 */

/*
 * Tessellation on Valhall GPUs with a Job Manager frontend (v9), see
 * pan_poly.h for the shaders. A tessellated draw becomes a chain of jobs in
 * the vertex/tiler/compute chain of the batch ("SP" is Suppress Prefetch,
 * "d1"/"d2" are the dependency slots of the job header, as in
 * pan_jm_poly.c):
 *
 *    compute VS     COMPUTE, one workgroup per vertex and instance, writes
 *                   the vertex outputs, d2 = last compute job
 *    TCS            COMPUTE, one workgroup per patch and instance, one
 *                   invocation per output vertex, writes the outputs of the
 *                   control shader, d2 = previous job
 *    count          COMPUTE panlib_tess_<domain>(COUNT), one workgroup per
 *                   patch: how many indices each patch gets
 *    prefix sum     COMPUTE panlib_tess_prefix_sum: where the indices of
 *                   each patch go, allocates the index buffer from the poly
 *                   heap and writes the draws, d1 = last tiler job
 *    tessellate     COMPUTE panlib_tess_<domain>(WITH_COUNTS), one workgroup
 *                   per patch: domain points (in the heap) and indices
 *    [count prims]  COMPUTE panlib_tess_count_prims with a job barrier, while
 *                   a PIPE_QUERY_PRIMITIVES_GENERATED query counts primitives
 *
 *    then for each draw the prefix sum wrote:
 *
 *       helper      COMPUTE panlib_draw_indirect_array_helper (SP),
 *                   completes the draw from the command
 *       draw        MALLOC_VERTEX running the hardware variant of the
 *                   evaluation shader, d1 = helper
 *
 * The CPU knows how many patches there are, and sizes the buffers of the
 * stages in front of the tessellator. What the tessellator generates is only
 * known by the GPU, and goes to the poly heap of the context: a growable
 * buffer the kernels allocate from, through a struct poly_heap that each
 * draw gets empty. The draws of a batch use the heap one after the other:
 * the prefix sum, which allocates first, waits for the last tiler job queued
 * before it, so the jobs of the draws in front are done with the heap, and
 * the batches that use it are serialized by the kernel on its BO.
 *
 * The vertex IDs of POLY_TES_MAX_PATCHES_PER_DRAW patches fit in the 32 bits
 * of an index: a draw with more patches is drawn in as many draws, each with
 * a copy of the tessellation parameters (see panlib_tess_prefix_sum).
 */

#include "genxml/gen_macros.h"

#include "pan_bo.h"
#include "pan_cmdstream.h"
#include "pan_context.h"
#include "pan_desc.h"
#include "pan_jm.h"
#include "pan_job.h"
#include "pan_pool.h"
#include "pan_poly.h"
#include "pan_precomp.h"

#include "draw_helper.h"

#include "poly/tessellator.h"
#include "util/u_math.h"

#if PAN_ARCH != 9
#error "Only Valhall with a Job Manager emulates tessellation with job chains"
#endif

static_assert((uint64_t)POLY_TES_MAX_PATCHES_PER_DRAW *
                    POLY_TES_PATCH_ID_STRIDE == (1ull << 32),
              "the vertex IDs of the patches of a generated draw fill 32 bits");

/* The poly heap, as large as the one of PanVK. It is growable: only what the
 * tessellator writes is backed by memory. */
#define PAN_TESS_HEAP_SIZE (128u * 1024 * 1024)

/* How many draws a tessellated draw may become: they all have to fit in the
 * job chain of a batch, see prepare_draw(). That makes for 8M patches. */
#define PAN_TESS_MAX_DRAWS 16

static const uint32_t tess_vs_wg_size[3] = {1, 1, 1};

static struct panfrost_bo *
tess_get_heap(struct panfrost_context *ctx)
{
   struct panfrost_device *dev = pan_device(ctx->base.screen);

   if (!ctx->poly.heap) {
      ctx->poly.heap =
         panfrost_bo_create(dev, PAN_TESS_HEAP_SIZE,
                            PAN_BO_INVISIBLE | PAN_BO_GROWABLE, "Poly heap");
   }

   return ctx->poly.heap;
}

static enum poly_tess_partitioning
tess_partitioning(enum gl_tess_spacing spacing)
{
   switch (spacing) {
   case TESS_SPACING_EQUAL:
      return POLY_TESS_PARTITIONING_INTEGER;
   case TESS_SPACING_FRACTIONAL_ODD:
      return POLY_TESS_PARTITIONING_FRACTIONAL_ODD;
   case TESS_SPACING_FRACTIONAL_EVEN:
      return POLY_TESS_PARTITIONING_FRACTIONAL_EVEN;
   default:
      UNREACHABLE("Tessellation spacing is specified by one of the shaders");
   }
}

bool
GENX(jm_tess_prepare)(struct panfrost_batch *batch,
                      const struct pipe_draw_info *info,
                      const struct pipe_draw_start_count_bias *draw,
                      struct panfrost_tess_draw *td)
{
   struct panfrost_context *ctx = batch->ctx;
   const struct panfrost_tess_shader *tcs =
      ctx->uncompiled[MESA_SHADER_TESS_CTRL]->tess;
   const struct panfrost_tess_shader *tes =
      ctx->uncompiled[MESA_SHADER_TESS_EVAL]->tess;
   const uint32_t patch_size = ctx->tess.patch_vertices;

   *td = (struct panfrost_tess_draw){
      .info = info,
      .draw = draw,
      .mode = MAX2(tcs->mode, tes->mode),
      .out_prim = panfrost_tess_output_prim(tcs, tes),
      .output_patch_size = tcs->output_patch_size,
      .count_prims = ctx->active_queries && ctx->prims_generated_query,
   };

   /* Vertices that don't make a whole patch are dropped. */
   if (patch_size == 0 || draw->count < patch_size || !info->instance_count)
      return false;

   assert(td->mode != TESS_PRIMITIVE_UNSPECIFIED);

   struct panfrost_bo *heap = tess_get_heap(ctx);
   if (!heap) {
      mesa_loge("jm_tess_prepare: could not allocate the poly heap");
      return false;
   }

   const uint32_t in_patches = draw->count / patch_size;
   const uint32_t vertex_count = in_patches * patch_size;
   const uint64_t unrolled_patches = (uint64_t)in_patches * info->instance_count;

   /* The compute variant of the vertex shader writes the outputs the vertex
    * shader writes, packed in location order. */
   const uint64_t vs_outputs =
      ctx->uncompiled[MESA_SHADER_VERTEX]->nir->info.outputs_written;
   const uint64_t vb_size = (uint64_t)vertex_count * info->instance_count *
                            util_bitcount64(vs_outputs) * 16;

   /* The outputs of the control shader, then for each patch where its domain
    * points are and how many indices it has. */
   const uint64_t tcs_out_size = unrolled_patches * tcs->output_stride;
   const uint64_t patch_arrays_size = unrolled_patches * 2 * sizeof(uint32_t);
   const uint64_t draw_count =
      DIV_ROUND_UP(unrolled_patches, POLY_TES_MAX_PATCHES_PER_DRAW);

   /* The kernels and the shaders compute offsets in these buffers with 32
    * bits, and the draws have to fit in a job chain. */
   if (vb_size > INT32_MAX || tcs_out_size + patch_arrays_size > INT32_MAX ||
       draw_count > PAN_TESS_MAX_DRAWS) {
      mesa_loge("jm_tess_prepare: draw too large for the tessellation "
                "emulation, skipped");
      return false;
   }

   struct poly_vertex_params *vp = &td->vp;
   poly_vertex_params_init(vp, vs_outputs, tess_vs_wg_size);
   vp->index_size_B = info->index_size;

   if (info->index_size) {
      /* The address is that of the first index of the draw */
      vp->index_buffer = panfrost_get_index_buffer(batch, info, draw);
      vp->index_buffer_range_el = draw->count;
   }

   poly_vertex_params_set_draw(vp, vertex_count, info->instance_count);

   if (vb_size) {
      vp->output_buffer =
         pan_pool_alloc_aligned(&batch->invisible_pool.base, vb_size, 16).gpu;
   } else {
      /* Nothing to write, and whatever reads it reads from the sink */
      vp->output_buffer = PAN_SHADER_OOB_ADDRESS;
   }

   const uint64_t blob =
      pan_pool_alloc_aligned(&batch->invisible_pool.base,
                             tcs_out_size + patch_arrays_size, 16)
         .gpu;

   /* The heap starts empty for each draw. */
   const struct poly_heap heap_state = {
      .base = heap->ptr.gpu,
      .size = panfrost_bo_size(heap),
   };

   const uint64_t heap_addr = pan_pool_upload_aligned(
      &batch->pool.base, &heap_state, sizeof(heap_state), 16);

   /* The draws the prefix sum kernel writes for the rasterizer,
    * VkDrawIndexedIndirectCommand, and the parameters of each draw: the
    * tessellator works from the first element, which the prefix sum kernel
    * copies to the others. */
   const struct pan_ptr out_draws = pan_pool_alloc_aligned(
      &batch->pool.base, draw_count * sizeof(struct poly_indirect_draw), 4);
   const struct pan_ptr tp_mem = pan_pool_alloc_aligned(
      &batch->pool.base, draw_count * sizeof(struct poly_tess_params), 8);

   if ((vb_size && !vp->output_buffer) || !blob || !heap_addr ||
       !out_draws.gpu || !tp_mem.gpu) {
      mesa_loge("jm_tess_prepare: out of memory for the tessellation "
                "emulation");
      return false;
   }

   struct poly_tess_params *tp = &td->tp;
   *tp = (struct poly_tess_params){
      .heap = heap_addr,

      /* poly_tess_params::coord_allocs holds offsets in the heap. */
      .patch_coord_buffer = heap->ptr.gpu,
      .coord_allocs = blob + tcs_out_size,
      .out_draws = out_draws.gpu,
      .tcs_buffer = blob,
      .counts = blob + tcs_out_size + (unrolled_patches * sizeof(uint32_t)),

      .tcs_per_vertex_outputs = tcs->per_vertex_outputs,
      .input_patch_size = patch_size,
      .output_patch_size = tcs->output_patch_size,
      .tcs_patch_constants = tcs->nr_patch_outputs,
      .patches_per_instance = in_patches,
      .tcs_stride_el = tcs->output_stride / 4,
      .nr_patches = unrolled_patches,
      .partitioning = tess_partitioning(MAX2(tcs->spacing, tes->spacing)),
      .points_mode = tcs->point_mode || tes->point_mode,
      .isolines = td->mode == TESS_PRIMITIVE_ISOLINES,

      /* Without a geometry shader the winding is the tessellator's, and the
       * rasterizer is told (jm_tess_flips_front_face()). */
      .ccw = false,
   };

   assert((tcs->output_stride % 4) == 0 && "must be aligned");

   memcpy(tp->tess_level_outer_default, ctx->tess.default_outer_level,
          sizeof(tp->tess_level_outer_default));
   memcpy(tp->tess_level_inner_default, ctx->tess.default_inner_level,
          sizeof(tp->tess_level_inner_default));

   memset(tp_mem.cpu, 0, draw_count * sizeof(*tp));
   memcpy(tp_mem.cpu, tp, sizeof(*tp));

   td->vp_addr =
      pan_pool_upload_aligned(&batch->pool.base, vp, sizeof(*vp), 8);
   if (!td->vp_addr) {
      mesa_loge("jm_tess_prepare: out of memory for the tessellation "
                "emulation");
      return false;
   }

   td->tp_addr = tp_mem.gpu;
   td->out_draws = out_draws.gpu;
   td->draw_count = draw_count;
   td->heap_base = heap->ptr.gpu;
   td->heap_size = panfrost_bo_size(heap);

   /* The kernels write the heap and the tiler jobs read it. */
   panfrost_batch_write_bo(batch, heap);

   if (td->count_prims) {
      struct panfrost_resource *rsrc =
         pan_resource(ctx->prims_generated_query->rsrc);

      panfrost_batch_write_rsrc(batch, rsrc);
      td->prims_generated = rsrc->plane.base + PAN_QUERY_TESS_PRIMS_OFFSET;
   }

   ctx->poly.vertex_params = td->vp_addr;
   ctx->poly.tess_params = td->tp_addr;

   return true;
}

/* Fill the COMPUTE job of a compute variant of a graphics stage. The
 * resources, FAUs and shader program descriptor are given in env. */
static void
tess_fill_compute_job(struct panfrost_batch *batch,
                      const struct panfrost_compiled_shader *cs,
                      const struct panfrost_variant_env *env,
                      struct pan_compute_dim local_size,
                      struct pan_compute_dim grid, void *job)
{
   struct panfrost_device *dev = pan_device(batch->ctx->base.screen);

   /* The local storage descriptor of the batch has no workgroup local
    * storage, and the graphics stages need none. */
   assert(cs->info.wls_size == 0);

   pan_section_pack(job, COMPUTE_JOB, PAYLOAD, cfg) {
      cfg.workgroup_size_x = local_size.x;
      cfg.workgroup_size_y = local_size.y;
      cfg.workgroup_size_z = local_size.z;
      cfg.allow_merging_workgroups = cs->info.cs.allow_merging_workgroups;

      /* Split along X, the vertices or patches of an instance, in tasks of
       * as many workgroups as a task can run threads. */
      cfg.task_axis = MALI_TASK_AXIS_X;
      cfg.task_increment =
         pan_calc_workgroups_per_task(&local_size, &dev->kmod.dev->props);

      cfg.workgroup_count_x = grid.x;
      cfg.workgroup_count_y = grid.y;
      cfg.workgroup_count_z = grid.z;

      cfg.compute.resources = env->resources;
      cfg.compute.shader = env->shader;
      cfg.compute.thread_storage = batch->tls.gpu;
      cfg.compute.fau = env->fau;
      cfg.compute.fau_count = env->fau_count;
   }

   /* The local storage descriptor of the batch serves these jobs too */
   batch->stack_size = MAX2(batch->stack_size, cs->info.tls_size);
   batch->compute_count++;
}

/* The job of a compute variant of the stage, with the descriptors the draw
 * emitted for the stage. Returns a null pointer if the variant does nothing.
 */
static struct pan_ptr
tess_prepare_stage_job(struct panfrost_batch *batch, mesa_shader_stage stage,
                       struct pan_compute_dim local_size,
                       struct pan_compute_dim grid)
{
   struct panfrost_compiled_shader *cs = batch->ctx->prog[stage];

   if (!cs->bin.gpu)
      return (struct pan_ptr){0};

   const struct panfrost_variant_env env = {
      .resources = panfrost_emit_resources(batch, stage),
      .shader = batch->rsd[stage],
      .fau = batch->push_uniforms[stage],
      .fau_count = DIV_ROUND_UP(batch->nr_push_uniforms[stage], 2),
   };

   struct pan_ptr job = pan_pool_alloc_desc(&batch->pool.base, COMPUTE_JOB);
   if (job.cpu)
      tess_fill_compute_job(batch, cs, &env, local_size, grid, job.cpu);

   return job;
}

static void
tess_kernel_programs(enum tess_primitive_mode mode,
                     enum libpan_shaders_program *count,
                     enum libpan_shaders_program *tess)
{
   switch (mode) {
   case TESS_PRIMITIVE_ISOLINES:
      *count = PANLIB_TESS_ISOLINE(POLY_TESS_MODE_COUNT);
      *tess = PANLIB_TESS_ISOLINE(POLY_TESS_MODE_WITH_COUNTS);
      break;
   case TESS_PRIMITIVE_TRIANGLES:
      *count = PANLIB_TESS_TRI(POLY_TESS_MODE_COUNT);
      *tess = PANLIB_TESS_TRI(POLY_TESS_MODE_WITH_COUNTS);
      break;
   case TESS_PRIMITIVE_QUADS:
      *count = PANLIB_TESS_QUAD(POLY_TESS_MODE_COUNT);
      *tess = PANLIB_TESS_QUAD(POLY_TESS_MODE_WITH_COUNTS);
      break;
   default:
      UNREACHABLE("Tessellation domain is specified by one of the shaders");
   }
}

static unsigned
tess_last_job(const struct panfrost_batch *batch)
{
   return batch->jm.jobs.vtc_jc.job_index;
}

/* Queue the helper and the MALLOC_VERTEX job of generated draw i, whose
 * command the prefix sum kernel wrote. The hardware variant of the
 * evaluation shader reads the parameters of that draw. */
static void
tess_queue_draw(struct panfrost_batch *batch, struct panfrost_tess_draw *td,
                unsigned i, unsigned dep)
{
   struct panfrost_context *ctx = batch->ctx;
   const mesa_shader_stage hw_stage = MESA_SHADER_TESS_EVAL;
   struct panfrost_compiled_shader *tes = ctx->prog[hw_stage];

   if (i > 0) {
      ctx->poly.tess_params =
         td->tp_addr + ((uint64_t)i * sizeof(struct poly_tess_params));
      GENX(panfrost_emit_stage_uniforms)(batch, hw_stage);
   }

   struct pan_ptr job =
      pan_pool_alloc_desc(&batch->pool.base, MALLOC_VERTEX_JOB);

   /* VkDrawIndexedIndirectCommand::firstIndex is an offset in the heap, see
    * panlib_tess_prefix_sum. */
   const struct panlib_draw_indirect_array_helper_args args = {
      .jobs = job.gpu,
      .job_stride = pan_size(MALLOC_VERTEX_JOB),
      .jobs_per_draw = 1,
      .cmds = td->out_draws + ((uint64_t)i * sizeof(struct poly_indirect_draw)),
      .cmd_stride = 0,
      .max_draw_count = 1,
      .index_size_log2 = util_logbase2(sizeof(uint32_t)),
      .index_buffer = td->heap_base,
      .index_range_el = td->heap_size / sizeof(uint32_t),

      /* The hardware variant reads no draw parameter */
      .first_vertex_offset = PANLIB_JM_NO_SYSVAL,
      .base_instance_offset = PANLIB_JM_NO_SYSVAL,
      .draw_id_offset = PANLIB_JM_NO_SYSVAL,
   };

   panlib_draw_indirect_array_helper_struct(
      batch, panlib_1d_with_jm_deps(1, 0, dep),
      PANLIB_BARRIER_JM_SUPPRESS_PREFETCH, args, true);
   const unsigned helper = tess_last_job(batch);

   /* Placeholders, the helper writes the real counts and indices */
   const struct pipe_draw_info rast_info = {
      .mode = td->out_prim,
      .index_size = sizeof(uint32_t),
      .instance_count = 1,
   };
   const struct pipe_draw_start_count_bias rast_draw = {.count = 1};

   batch->indices = td->heap_base;
   GENX(jm_emit_malloc_vertex_job)(batch, &rast_info, &rast_draw,
                                   tes->info.vs.secondary_enable, job.cpu);

   pan_jc_add_job(&batch->jm.jobs.vtc_jc, MALI_JOB_TYPE_MALLOC_VERTEX, false,
                  false, helper, 0, &job, false);
}

void
GENX(jm_tess_launch)(struct panfrost_batch *batch,
                     struct panfrost_tess_draw *td, bool rasterize)
{
   struct pan_jc *jc = &batch->jm.jobs.vtc_jc;
   const struct poly_vertex_params *vp = &td->vp;
   const struct poly_tess_params *tp = &td->tp;
   unsigned dep = batch->jm.last_compute_job;

   enum libpan_shaders_program count_program, tess_program;
   tess_kernel_programs(td->mode, &count_program, &tess_program);

   const struct pan_compute_dim per_patch = {tp->nr_patches, 1, 1};
   const struct pan_compute_dim once = {1, 1, 1};

   const struct panlib_tess_quad_args tess_args = {.p = td->tp_addr};
   static_assert(sizeof(struct panlib_tess_isoline_args) == sizeof(tess_args),
                 "the tessellator kernels take the same arguments");
   static_assert(sizeof(struct panlib_tess_tri_args) == sizeof(tess_args),
                 "the tessellator kernels take the same arguments");

   const struct panlib_tess_prefix_sum_args sum_args = {
      .p = td->tp_addr,
      .nr_draws = td->draw_count,
   };

   enum { VS, TCS, COUNT, PREFIX_SUM, TESS, NUM_JOBS };
   struct pan_ptr jobs[NUM_JOBS] = {
      [VS] = tess_prepare_stage_job(
         batch, MESA_SHADER_VERTEX, (struct pan_compute_dim){1, 1, 1},
         (struct pan_compute_dim){vp->grid[0], vp->grid[1], vp->grid[2]}),
      [TCS] = tess_prepare_stage_job(
         batch, MESA_SHADER_TESS_CTRL,
         (struct pan_compute_dim){td->output_patch_size, 1, 1},
         (struct pan_compute_dim){tp->patches_per_instance, vp->grid[1], 1}),
      [COUNT] = GENX(panfrost_prepare_precomp_job)(
         batch, count_program, &tess_args, sizeof(tess_args), per_patch,
         false),
      [PREFIX_SUM] = GENX(panfrost_prepare_precomp_job)(
         batch, PANLIB_TESS_PREFIX_SUM, &sum_args, sizeof(sum_args), once,
         false),
      [TESS] = GENX(panfrost_prepare_precomp_job)(
         batch, tess_program, &tess_args, sizeof(tess_args), per_patch,
         false),
   };

   for (unsigned i = 0; i < NUM_JOBS; i++) {
      if (!jobs[i].gpu) {
         /* The stages that do nothing have no job, the kernels always do. */
         if (i >= COUNT || (i == TCS && batch->ctx->prog[MESA_SHADER_TESS_CTRL]
                                            ->bin.gpu)) {
            mesa_loge("jm_tess_launch: out of memory, draw skipped");
            return;
         }

         continue;
      }

      /* The prefix sum allocates from the heap, which the tiler jobs queued
       * in front of it may still read. */
      const unsigned dep1 = i == PREFIX_SUM ? jc->tiler_dep : 0;

      dep = pan_jc_add_job(jc, MALI_JOB_TYPE_COMPUTE, false, false, dep1, dep,
                           &jobs[i], false);
   }

   if (td->count_prims) {
      const struct panlib_tess_count_prims_args count_args = {
         .draws = td->out_draws,
         .nr_draws = td->draw_count,
         .verts_per_prim = mesa_vertices_per_prim(td->out_prim),
         .prims_generated = td->prims_generated,
      };

      struct pan_ptr job = GENX(panfrost_prepare_precomp_job)(
         batch, PANLIB_TESS_COUNT_PRIMS, &count_args, sizeof(count_args), once,
         false);
      if (!job.gpu) {
         mesa_loge("jm_tess_launch: out of memory, draw skipped");
         return;
      }

      /* The kernel adds to the counter without any protection: the job
       * barrier keeps it apart from the other jobs that add to it. */
      dep = pan_jc_add_job(jc, MALI_JOB_TYPE_COMPUTE, true, false, 0, dep, &job,
                           false);
   }

   batch->jm.last_compute_job = dep;

   if (!rasterize)
      return;

   for (unsigned i = 0; i < td->draw_count; i++)
      tess_queue_draw(batch, td, i, dep);

   batch->ctx->poly.tess_params = td->tp_addr;
}
