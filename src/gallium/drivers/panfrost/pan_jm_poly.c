/*
 * Copyright © 2024 Collabora Ltd.
 * Copyright © 2026 lexia lim
 *
 * Derived from src/panfrost/vulkan/jm/panvk_vX_cmd_draw_poly.c, which follows
 * csf/panvk_vX_cmd_draw.c (prepare_poly(), launch_gs()).
 *
 * SPDX-License-Identifier: MIT
 */

/*
 * Geometry shaders on Valhall GPUs with a Job Manager frontend (v9), see
 * pan_poly.h for the shaders. A draw with a geometry shader becomes a chain
 * of jobs in the vertex/tiler/compute chain of the batch:
 *
 *    compute VS     COMPUTE, one workgroup per vertex and instance, writes
 *                   the vertex outputs to poly_vertex_params::output_buffer
 *    GS main        COMPUTE, one workgroup per input primitive and instance,
 *                   writes the index buffer of dynamic topologies
 *    draw           MALLOC_VERTEX running the rasterization variant
 *
 * Each job waits for the one before it (dependency slot 2 for the compute
 * jobs, slot 1 for the MALLOC_VERTEX job, whose slot 2 chains the tiler
 * jobs), and the first job of a chain waits for the last compute job queued
 * before it in the batch (panfrost_jm_batch::last_compute_job): the job
 * manager doesn't promise to run independent jobs in the order they were
 * queued, and the chain may read what a transform feedback or compute job
 * wrote.
 *
 * Memory: the CPU sizes every buffer of a draw with 64 bits and takes it
 * from the invisible pool of the batch, the parameters from its pool. The
 * shaders and kernels of src/poly compute these sizes and offsets with 32
 * bits, and a draw that doesn't fit in them is left out (poly_size_draw()).
 */

#include "genxml/gen_macros.h"

#include "pan_cmdstream.h"
#include "pan_context.h"
#include "pan_desc.h"
#include "pan_jm.h"
#include "pan_job.h"
#include "pan_pool.h"
#include "pan_poly.h"

#include "util/u_math.h"

#if PAN_ARCH != 9
#error "Only Valhall with a Job Manager emulates geometry shaders with job chains"
#endif

/* The shaders of the emulated stages run as 1x1x1 workgroups and rely on
 * workgroup merging, which poly_nir_lower_gs() and the compute variant of the
 * vertex shader allow by construction. */
static const uint32_t poly_wg_size[3] = {1, 1, 1};

/* What the emulation of a draw allocates, in bytes */
struct poly_draw_size {
   uint64_t vertex_outputs;

   /* Index buffer the main variant writes for a dynamic topology */
   uint64_t gs_indices;
};

/* Size what the emulation of a draw allocates, with 64 bits. The shaders
 * and kernels of src/poly compute these sizes and the offsets in the
 * buffers, the number of input primitives and the vertex IDs and instances
 * of the rasterized draw with 32 bits: returns false when one of them
 * doesn't fit. */
static bool
poly_size_draw(const struct panfrost_poly_draw *pd, uint64_t vs_outputs,
               struct poly_draw_size *size)
{
   const struct pipe_draw_info *info = pd->info;
   const struct poly_gs_info *gsi = &pd->gs->info;
   const uint64_t limit = UINT32_MAX;
   const uint64_t alloc_limit = INT32_MAX;

   *size = (struct poly_draw_size){0};

   if (pd->draw->count > INT32_MAX)
      return false;

   /* Primitives of an instance, and vertices the vertex shader runs for */
   const uint64_t prims =
      u_decomposed_prims_for_vertices(info->mode, pd->draw->count);
   const uint64_t instances = info->instance_count;
   const uint64_t vertices = pd->draw->count;

   if ((prims && instances > limit / prims) ||
       (vertices && instances > limit / vertices))
      return false;

   const uint64_t total_prims = prims * instances;
   const uint64_t total_verts = vertices * instances;

   size->vertex_outputs = total_verts * util_bitcount64(vs_outputs) * 16;

   uint64_t rast_vertices = 0, rast_instances = 1;

   switch (gsi->shape) {
   case POLY_GS_SHAPE_DYNAMIC_INDEXED:
      size->gs_indices = total_prims * gsi->max_indices * sizeof(uint32_t);

      /* The largest vertex ID the main variant writes, see
       * calc_unrolled_index_id() in poly_nir_lower_gs.c */
      if (prims && gsi->max_indices) {
         const uint64_t per_instance =
            util_next_power_of_two64(prims) *
            util_next_power_of_two64(gsi->max_indices);

         if (per_instance >= limit || instances > (limit - 1) / per_instance)
            return false;

         rast_vertices = instances * per_instance;
      }
      break;
   case POLY_GS_SHAPE_STATIC_INDEXED:
   case POLY_GS_SHAPE_STATIC_PER_PRIM:
      rast_instances = total_prims;
      break;
   case POLY_GS_SHAPE_STATIC_PER_INSTANCE:
      rast_vertices = prims * gsi->max_indices;
      break;
   }

   return size->vertex_outputs <= alloc_limit &&
          size->gs_indices <= alloc_limit && rast_vertices < limit &&
          rast_instances <= limit;
}

static bool
poly_prepare_vertex_params(struct panfrost_batch *batch,
                           struct panfrost_poly_draw *pd, uint64_t vs_outputs,
                           const struct poly_draw_size *size)
{
   const struct pipe_draw_info *info = pd->info;
   const struct pipe_draw_start_count_bias *draw = pd->draw;
   struct poly_vertex_params *vp = &pd->vp;

   poly_vertex_params_init(vp, vs_outputs, poly_wg_size);

   if (info->index_size) {
      /* The address is that of the first index of the draw */
      vp->index_buffer = panfrost_get_index_buffer(batch, info, draw);
      vp->index_size_B = info->index_size;
      vp->index_buffer_range_el = draw->count;
   }

   poly_vertex_params_set_draw(vp, draw->count, info->instance_count);

   if (size->vertex_outputs) {
      vp->output_buffer =
         pan_pool_alloc_aligned(&batch->invisible_pool.base,
                                size->vertex_outputs, 16)
            .gpu;
      if (!vp->output_buffer)
         return false;
   } else {
      /* Nothing to write, and whatever reads it reads from the sink */
      vp->output_buffer = PAN_SHADER_OOB_ADDRESS;
   }

   return true;
}

static bool
poly_prepare_geometry_params(struct panfrost_batch *batch,
                             struct panfrost_poly_draw *pd,
                             const struct poly_draw_size *size)
{
   const struct poly_gs_info *gsi = &pd->gs->info;
   const struct pipe_draw_info *info = pd->info;
   const struct pipe_draw_start_count_bias *draw = pd->draw;
   struct poly_geometry_params *gp = &pd->gp;
   const unsigned index_size = poly_gs_index_size(gsi->shape);

   poly_geometry_params_init(gp, info->mode, poly_wg_size);

   /* What nothing provides goes to the sink: transform feedback captures
    * nothing from geometry shaders (panfrost_create_gs_variants()). */
   gp->count_buffer = PAN_SHADER_OOB_ADDRESS;

   for (unsigned i = 0; i < POLY_MAX_VERTEX_STREAMS; i++) {
      gp->prims_generated_counter[i] = PAN_SHADER_OOB_ADDRESS;
      gp->xfb_prims_generated_counter[i] = PAN_SHADER_OOB_ADDRESS;
      gp->xfb_overflow[i] = PAN_SHADER_OOB_ADDRESS;
   }
   gp->xfb_any_overflow = PAN_SHADER_OOB_ADDRESS;

   for (unsigned i = 0; i < POLY_MAX_SO_BUFFERS; i++) {
      gp->xfb_offs_ptrs[i] = PAN_SHADER_OOB_ADDRESS;
      gp->xfb_base_original[i] = PAN_SHADER_OOB_ADDRESS;
      gp->xfb_base[i] = PAN_SHADER_OOB_ADDRESS;
   }

   poly_geometry_params_set_draw(gp, info->mode, gsi->shape, gsi->max_indices,
                                 draw->count, info->instance_count);

   if (gsi->shape == POLY_GS_SHAPE_STATIC_INDEXED) {
      gp->output_index_buffer =
         pan_pool_upload_aligned(&batch->pool.base, gsi->topology,
                                 gsi->max_indices * index_size, index_size);
      if (!gp->output_index_buffer)
         return false;
   } else if (gsi->shape == POLY_GS_SHAPE_DYNAMIC_INDEXED && size->gs_indices) {
      /* Written by the main variant, padded with restart indices */
      gp->output_index_buffer =
         pan_pool_alloc_aligned(&batch->invisible_pool.base, size->gs_indices,
                                index_size)
            .gpu;
      if (!gp->output_index_buffer)
         return false;
   }

   return true;
}

/* The draw the rasterization variant runs on. It is the draw that
 * launch_gs() makes on CSF, see poly_gs_shape for what the vertex and
 * instance IDs of each shape stand for. */
static void
poly_prepare_rast_draw(struct panfrost_poly_draw *pd)
{
   const struct poly_gs_info *gsi = &pd->gs->info;
   const struct poly_geometry_params *gp = &pd->gp;
   const unsigned index_size = poly_gs_index_size(gsi->shape);
   const bool indexed = poly_gs_indexed(gsi->shape);

   pd->rast_info = (struct pipe_draw_info){
      .mode = gsi->mode,
      .index_size = index_size,
      .instance_count = gp->draw.instance_count,
   };

   if (indexed) {
      /* Strips are separated by restart indices */
      pd->rast_info.primitive_restart = true;
      pd->rast_info.restart_index = u_uintN_max(index_size * 8);

      pd->rast_draw = (struct pipe_draw_start_count_bias){
         .count = gp->draw.index_count,
      };
      pd->rast_indices = (uint64_t)gp->output_index_buffer +
                         (uint64_t)gp->draw.first_index * index_size;
   } else {
      pd->rast_draw = (struct pipe_draw_start_count_bias){
         .start = gp->draw.first_vertex,
         .count = gp->draw.vertex_count,
      };
      pd->rast_indices = 0;
   }
}

bool
GENX(jm_poly_prepare)(struct panfrost_batch *batch,
                      const struct pipe_draw_info *info,
                      const struct pipe_draw_start_count_bias *draw,
                      struct panfrost_poly_draw *pd)
{
   struct panfrost_context *ctx = batch->ctx;

   *pd = (struct panfrost_poly_draw){
      .info = info,
      .draw = draw,
      .gs = ctx->uncompiled[MESA_SHADER_GEOMETRY]->gs,
   };

   /* The compute variant of the vertex shader writes the outputs the vertex
    * shader writes, packed in location order (poly_vertex_output_address()).
    */
   const uint64_t vs_outputs =
      ctx->uncompiled[MESA_SHADER_VERTEX]->nir->info.outputs_written;

   struct poly_draw_size size;
   if (!poly_size_draw(pd, vs_outputs, &size)) {
      mesa_loge("jm_poly_prepare: draw too large for the geometry shader "
                "emulation, skipped");
      return false;
   }

   if (!poly_prepare_vertex_params(batch, pd, vs_outputs, &size) ||
       !poly_prepare_geometry_params(batch, pd, &size)) {
      mesa_loge("jm_poly_prepare: out of memory for the geometry shader "
                "emulation");
      return false;
   }

   poly_prepare_rast_draw(pd);

   if (pd->rast_draw.count == 0 || pd->rast_info.instance_count == 0)
      return false;

   pd->vp_addr = pan_pool_upload_aligned(&batch->pool.base, &pd->vp,
                                         sizeof(pd->vp), 8);
   pd->gp_addr = pan_pool_upload_aligned(&batch->pool.base, &pd->gp,
                                         sizeof(pd->gp), 8);

   ctx->poly.vertex_params = pd->vp_addr;
   ctx->poly.geometry_params = pd->gp_addr;

   return true;
}

/* Fill the COMPUTE job of a compute variant: one 1x1x1 workgroup per item.
 * The resources, FAUs and shader program descriptor are emitted for the
 * variant (see panfrost_emit_variant_env()). */
static void
poly_fill_compute_job(struct panfrost_batch *batch,
                      const struct panfrost_compiled_shader *cs,
                      const struct panfrost_variant_env *env,
                      struct pan_compute_dim grid, void *job)
{
   struct panfrost_device *dev = pan_device(batch->ctx->base.screen);
   const struct pan_compute_dim local_size = {1, 1, 1};

   pan_section_pack(job, COMPUTE_JOB, PAYLOAD, cfg) {
      cfg.workgroup_size_x = poly_wg_size[0];
      cfg.workgroup_size_y = poly_wg_size[1];
      cfg.workgroup_size_z = poly_wg_size[2];
      cfg.allow_merging_workgroups = cs->info.cs.allow_merging_workgroups;

      /* Split along X, the vertices or primitives of an instance, in tasks
       * of as many workgroups as a task can run threads. */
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

/* Allocate and fill the job of the compute variant of the vertex shader. Its
 * descriptors are those of the vertex stage, attributes included, which the
 * draw prepared. Returns a null pointer if the variant does nothing. */
static struct pan_ptr
poly_prepare_vs_job(struct panfrost_batch *batch,
                    struct panfrost_poly_draw *pd)
{
   struct panfrost_compiled_shader *vs = batch->ctx->prog[MESA_SHADER_VERTEX];
   assert(vs->key.vs.compute);

   if (!vs->bin.gpu)
      return (struct pan_ptr){0};

   const struct panfrost_variant_env env = {
      .resources = panfrost_emit_resources(batch, MESA_SHADER_VERTEX),
      .shader = batch->rsd[MESA_SHADER_VERTEX],
      .fau = batch->push_uniforms[MESA_SHADER_VERTEX],
      .fau_count = DIV_ROUND_UP(batch->nr_push_uniforms[MESA_SHADER_VERTEX], 2),
   };

   const struct pan_compute_dim grid = {pd->vp.grid[0], pd->vp.grid[1],
                                        pd->vp.grid[2]};

   struct pan_ptr job = pan_pool_alloc_desc(&batch->pool.base, COMPUTE_JOB);
   poly_fill_compute_job(batch, vs, &env, grid, job.cpu);
   return job;
}

/* Same for a compute variant of the geometry shader, which shares the
 * resources of the geometry stage. */
static struct pan_ptr
poly_prepare_gs_job(struct panfrost_batch *batch,
                    struct panfrost_poly_draw *pd,
                    enum panfrost_gs_variant variant)
{
   struct panfrost_compiled_shader *cs =
      panfrost_gs_compute_variant(pd->gs, variant);

   if (!cs || !cs->bin.gpu)
      return (struct pan_ptr){0};

   struct panfrost_variant_env env;
   GENX(panfrost_emit_variant_env)(batch, MESA_SHADER_GEOMETRY, cs, &env);

   const struct pan_compute_dim grid = {pd->gp.grid[0], pd->gp.grid[1],
                                        pd->gp.grid[2]};

   struct pan_ptr job = pan_pool_alloc_desc(&batch->pool.base, COMPUTE_JOB);
   poly_fill_compute_job(batch, cs, &env, grid, job.cpu);
   return job;
}

void
GENX(jm_poly_launch)(struct panfrost_batch *batch,
                     struct panfrost_poly_draw *pd)
{
   struct pan_jc *jc = &batch->jm.jobs.vtc_jc;
   unsigned dep = batch->jm.last_compute_job;

   struct pan_ptr jobs[] = {
      poly_prepare_vs_job(batch, pd),
      poly_prepare_gs_job(batch, pd, PANFROST_GS_VARIANT_MAIN),
   };

   for (unsigned i = 0; i < ARRAY_SIZE(jobs); i++) {
      if (jobs[i].gpu) {
         dep = pan_jc_add_job(jc, MALI_JOB_TYPE_COMPUTE, false, false, 0, dep,
                              &jobs[i], false);
      }
   }

   batch->jm.last_compute_job = dep;

   struct panfrost_compiled_shader *rast =
      batch->ctx->prog[MESA_SHADER_GEOMETRY];
   struct pan_ptr job =
      pan_pool_alloc_desc(&batch->pool.base, MALLOC_VERTEX_JOB);

   batch->indices = pd->rast_indices;
   GENX(jm_emit_malloc_vertex_job)(batch, &pd->rast_info, &pd->rast_draw,
                                   rast->info.vs.secondary_enable, job.cpu);

   pan_jc_add_job(jc, MALI_JOB_TYPE_MALLOC_VERTEX, false, false, dep, 0, &job,
                  false);
}
