/*
 * Copyright © 2024 Collabora Ltd.
 * Copyright © 2026 lexia lim
 *
 * Derived from csf/panvk_vX_cmd_draw.c (prepare_poly(), launch_gfx_cs(),
 * unroll_restart(), launch_gs() and the prepare_*_desc() helpers).
 *
 * SPDX-License-Identifier: MIT
 */

/*
 * Geometry shader emulation for Valhall GPUs with a Job Manager frontend
 * (v9), through src/poly. The design, the job chain and the helper API are
 * described in jm/panvk_cmd_poly.h; the CSF backend is the reference for what
 * the stages compute.
 */

#include "genxml/gen_macros.h"

#include "panvk_cmd_alloc.h"
#include "panvk_cmd_buffer.h"
#include "panvk_cmd_desc_state.h"
#include "panvk_cmd_draw.h"
#include "panvk_cmd_jobs.h"
#include "panvk_cmd_poly.h"
#include "panvk_cmd_precomp.h"
#include "panvk_cmd_push_constant.h"
#include "panvk_device.h"
#include "panvk_priv_bo.h"
#include "panvk_shader.h"

#include "draw_helper.h"
#include "pan_desc.h"
#include "pan_encoder.h"
#include "pan_jc.h"
#include "pan_shader.h"

#include "poly/geometry.h"

/*
 * Compute jobs of a render batch
 */

VkResult
panvk_per_arch(jm_prepare_gfx_cs)(struct panvk_cmd_buffer *cmdbuf,
                                  const struct panvk_jm_gfx_cs_info *info,
                                  struct pan_ptr *job)
{
   const struct panvk_shader_variant *cs = info->cs;
   uint64_t push_uniforms = info->push_uniforms;

   assert(cmdbuf->cur_batch);
   assert(panvk_priv_mem_check_alloc(cs->spd));

   /* These shaders basically always read draw parameters, which change with
    * every draw, so there's no point in tracking whether their FAUs are
    * dirty (the CSF backend came to the same conclusion). */
   if (!push_uniforms) {
      struct pan_ptr ptr;
      VkResult result =
         panvk_per_arch(cmd_prepare_gfx_push_uniforms)(cmdbuf, cs, &ptr, 1);
      if (result != VK_SUCCESS)
         return result;

      push_uniforms = ptr.gpu;
   }

   /* One local storage descriptor serves the whole batch, draws included.
    * This raises its sizes to what the shader needs. */
   const uint64_t tsd = panvk_per_arch(cmd_dispatch_prepare_tls)(
      cmdbuf, cs, &info->wg_count, info->gpu_wg_count);
   if (!tsd)
      return VK_ERROR_OUT_OF_DEVICE_MEMORY;

   *job = panvk_cmd_alloc_desc(cmdbuf, COMPUTE_JOB);
   if (!job->gpu)
      return VK_ERROR_OUT_OF_DEVICE_MEMORY;

   const struct panvk_jm_compute_job_info job_info = {
      .shader = cs,
      .wg_count = info->wg_count,
      .gpu_wg_count = info->gpu_wg_count,
      .res_table = info->desc->res_table,
      .tsd = tsd,
      .fau = push_uniforms,
      .fau_count = cs->fau.total_count,
   };

   panvk_jm_fill_compute_job(
      to_panvk_physical_device(cmdbuf->vk.base.device->physical), &job_info,
      job->cpu);
   return VK_SUCCESS;
}

unsigned
panvk_per_arch(jm_launch_gfx_cs)(struct panvk_cmd_buffer *cmdbuf,
                                 const struct panvk_jm_gfx_cs_info *info,
                                 unsigned dep)
{
   struct pan_ptr job;

   /* A job whose size comes from the GPU has a patcher, which the caller
    * must put between jm_prepare_gfx_cs() and the queueing of the job. */
   assert(!info->gpu_wg_count);

   if (panvk_per_arch(jm_prepare_gfx_cs)(cmdbuf, info, &job) != VK_SUCCESS)
      return 0;

   return panvk_jm_add_job(cmdbuf->cur_batch, MALI_JOB_TYPE_COMPUTE, 0, 0, dep,
                           &job);
}

/*
 * Descriptors
 */

/* The driver set of a stage without vertex attributes or varyings: a dummy
 * sampler followed by the dynamic buffers. The layout is what
 * panvk_vX_nir_lower_descriptors.c expects, as on CSF. */
static VkResult
prepare_poly_shader_driver_set(struct panvk_cmd_buffer *cmdbuf,
                               const struct panvk_shader *shader,
                               struct panvk_shader_desc_state *shader_desc_state)
{
   const struct panvk_shader_desc_info *desc_info = &shader->desc_info;
   const struct panvk_descriptor_state *desc_state =
      &cmdbuf->state.gfx.desc_state;
   uint32_t desc_count = desc_info->dyn_bufs.count + 1;

   struct pan_ptr driver_set = panvk_cmd_alloc_dev_mem(
      cmdbuf, desc, desc_count * PANVK_DESCRIPTOR_SIZE, PANVK_DESCRIPTOR_SIZE);
   struct panvk_opaque_desc *descs = driver_set.cpu;

   if (!driver_set.gpu)
      return VK_ERROR_OUT_OF_DEVICE_MEMORY;

   /* Dummy sampler always comes first */
   pan_cast_and_pack(&descs[0], SAMPLER, cfg) {
      cfg.clamp_integer_array_indices = false;
   }

   panvk_per_arch(cmd_fill_dyn_bufs)(desc_state, desc_info,
                                     (struct mali_buffer_packed *)(&descs[1]));

   shader_desc_state->driver_set.dev_addr = driver_set.gpu;
   shader_desc_state->driver_set.size = desc_count * PANVK_DESCRIPTOR_SIZE;
   return VK_SUCCESS;
}

/* shader_dirty: the shader changed. Otherwise the bound descriptor sets did,
 * which only touches the driver set through the dynamic buffers. */
static VkResult
prepare_poly_shader_desc(struct panvk_cmd_buffer *cmdbuf,
                         const struct panvk_shader *shader, bool shader_dirty,
                         struct panvk_shader_desc_state *shader_desc_state)
{
   if (!shader) {
      memset(shader_desc_state, 0, sizeof(*shader_desc_state));
      return VK_SUCCESS;
   }

   if (shader_dirty || !shader_desc_state->driver_set.dev_addr ||
       shader->desc_info.dyn_bufs.count > 0) {
      VkResult result =
         prepare_poly_shader_driver_set(cmdbuf, shader, shader_desc_state);
      if (result != VK_SUCCESS)
         return result;
   }

   return panvk_per_arch(cmd_prepare_shader_res_table)(
      cmdbuf, &cmdbuf->state.gfx.desc_state, &shader->desc_info,
      shader_desc_state, 1);
}

static VkResult
prepare_gs_desc(struct panvk_cmd_buffer *cmdbuf)
{
   if (!gfx_state_dirty(cmdbuf, GS) && !gfx_state_dirty(cmdbuf, DESC_STATE))
      return VK_SUCCESS;

   return prepare_poly_shader_desc(cmdbuf, cmdbuf->state.gfx.gs.shader,
                                   gfx_state_dirty(cmdbuf, GS),
                                   &cmdbuf->state.gfx.gs.desc);
}

static VkResult
prepare_tcs_desc(struct panvk_cmd_buffer *cmdbuf)
{
   if (!gfx_state_dirty(cmdbuf, TCS) && !gfx_state_dirty(cmdbuf, DESC_STATE))
      return VK_SUCCESS;

   return prepare_poly_shader_desc(cmdbuf, cmdbuf->state.gfx.tcs.shader,
                                   gfx_state_dirty(cmdbuf, TCS),
                                   &cmdbuf->state.gfx.tcs.desc);
}

static VkResult
prepare_tes_desc(struct panvk_cmd_buffer *cmdbuf)
{
   if (!gfx_state_dirty(cmdbuf, TES) && !gfx_state_dirty(cmdbuf, DESC_STATE))
      return VK_SUCCESS;

   return prepare_poly_shader_desc(cmdbuf, cmdbuf->state.gfx.tes.shader,
                                   gfx_state_dirty(cmdbuf, TES),
                                   &cmdbuf->state.gfx.tes.desc);
}

VkResult
panvk_per_arch(jm_poly_prepare_descs)(struct panvk_cmd_buffer *cmdbuf)
{
   VkResult result;

   /* Same order as the CSF backend. */
   result = prepare_tes_desc(cmdbuf);
   if (result != VK_SUCCESS)
      return result;

   result = prepare_tcs_desc(cmdbuf);
   if (result != VK_SUCCESS)
      return result;

   return prepare_gs_desc(cmdbuf);
}

/*
 * The poly chain
 */

/* Whether primitive restart has to be unrolled: the geometry kernels walk
 * the primitives of a list or strip by index and know nothing about restart
 * indices. */
static bool
poly_needs_unroll(const struct panvk_draw_info *api)
{
   return api->index.index_size != 0 && api->index.restart_enable;
}

/* What the pre-GS kernel of src/poly works from (chain->pre_gs), in the
 * sysvals and in the geometry parameters:
 *
 *  - The statistics sysvals, which it reads the report addresses of the
 *    geometry shader and clipping statistics from
 *    (load_stat_query_address_poly).
 *  - The count buffer, where the count variant of the geometry shader leaves
 *    the number of primitives each vertex stream gets, for the streams whose
 *    count is not static.
 *  - The transform feedback buffers and the offsets capture has reached in
 *    them. The kernel clamps the primitives of the draw to what fits,
 *    leaves the result in the parameters for the transform feedback variant
 *    and advances the offsets.
 *  - The reports of the queries that count primitives, per vertex stream:
 *    primitives generated, and for a transform feedback query the primitives
 *    that were written and those that were needed.
 *
 * The kernel adds to every address it is given. What nothing reads goes to
 * PAN_SHADER_OOB_ADDRESS, which the code assumes drops writes and reads as
 * anything on v9.
 *
 * The kernel adds to 32-bit words. A primitive counter it is given the
 * report of is assumed to stay below 2^32 over the life of its query: the
 * carry into the high word of the report is not propagated. */
static VkResult
poly_prepare_pre_gs(struct panvk_cmd_buffer *cmdbuf,
                    struct panvk_jm_poly_chain *chain,
                    struct poly_geometry_params *gp)
{
   const struct poly_gs_info *gsi = &chain->gs->gs_info;
   struct panvk_jm_query_state *queries = &cmdbuf->state.queries;
   BITSET_DECLARE(dirty_sysvals, MAX_SYSVAL_FAUS) = {0};
   uint64_t first_report;
   const VkQueryPipelineStatisticFlags stats =
      panvk_jm_query_stats_counted(queries, &first_report);

   /* Only the variants of the geometry shader read these. A geometry shader
    * that only passes the outputs of the vertex shader through is not a
    * stage of the application, and is not counted as one. */
   set_gfx_sysval(cmdbuf, dirty_sysvals, poly.pipeline_stats, first_report);
   set_gfx_sysval(cmdbuf, dirty_sysvals, poly.pipeline_stats_flags, stats);
   set_gfx_sysval(cmdbuf, dirty_sysvals, poly.is_api_gs,
                  !chain->gs->is_passthrough_gs);

   if (!BITSET_IS_EMPTY(dirty_sysvals))
      gfx_state_set_dirty(cmdbuf, GS_PUSH_UNIFORMS);

   chain->count_buffer = 0;
   chain->prims_scratch = 0;
   chain->prims_shared = 0;
   if (!chain->pre_gs)
      return VK_SUCCESS;

   if (gsi->prefix_sum) {
      /* One entry per input primitive, which the count variant stores and
       * panlib_gs_prefix_sum then sums. With gpu_params the setup kernel
       * takes the buffer from the heap. */
      gp->count_buffer_stride = gsi->count_words * 4;

      if (!chain->gpu_params) {
         const struct pan_ptr counts = panvk_cmd_alloc_dev_mem(
            cmdbuf, varying,
            (size_t)gp->input_primitives * gp->count_buffer_stride, 16);
         if (gp->input_primitives && !counts.gpu)
            return VK_ERROR_OUT_OF_DEVICE_MEMORY;

         gp->count_buffer = counts.gpu;
      }
   } else if (gsi->count_words) {
      /* One word per stream whose count is not static, zeroed by
       * poly_stage_pre_gs() every time the batch runs: the count variant
       * adds to it. */
      const struct pan_ptr counts =
         panvk_cmd_alloc_dev_mem(cmdbuf, desc, POLY_MAX_VERTEX_STREAMS * 4, 8);
      if (!counts.gpu)
         return VK_ERROR_OUT_OF_DEVICE_MEMORY;

      assert(gsi->count_words <= POLY_MAX_VERTEX_STREAMS);
      gp->count_buffer = counts.gpu;
      gp->count_buffer_stride = gsi->count_words * 4;
      chain->count_buffer = counts.gpu;
   }

   if (chain->xfb) {
      for (unsigned i = 0; i < POLY_MAX_SO_BUFFERS; i++) {
         /* A buffer the shader captures to and that is not bound has no
          * room for anything. */
         gp->xfb_base_original[i] = cmdbuf->state.xfb.bufs[i].dev_addr;
         gp->xfb_size[i] = MIN2(cmdbuf->state.xfb.bufs[i].size, UINT32_MAX);
         gp->xfb_offs_ptrs[i] =
            cmdbuf->state.xfb.offsets + (i * sizeof(uint32_t));
      }
   } else if (gsi->xfb) {
      /* The kernel goes through the buffers of the shader whether or not
       * anything is captured: give it empty ones, whose offsets stay at
       * zero. */
      static const uint32_t zeros[POLY_MAX_SO_BUFFERS] = {0};
      const struct pan_ptr offsets =
         panvk_cmd_upload_dev_mem(cmdbuf, desc, zeros, sizeof(zeros), 4);
      if (!offsets.gpu)
         return VK_ERROR_OUT_OF_DEVICE_MEMORY;

      for (unsigned i = 0; i < POLY_MAX_SO_BUFFERS; i++)
         gp->xfb_offs_ptrs[i] = offsets.gpu + (i * sizeof(uint32_t));
   }

   gp->xfb_any_overflow = PAN_SHADER_OOB_ADDRESS;

   for (unsigned i = 0; i < POLY_MAX_VERTEX_STREAMS; i++) {
      const struct panvk_query_counter *generated =
         &queries->prims_generated[i];
      const struct panvk_query_counter *written =
         &queries->xfb[i][PANVK_QUERY_XFB_COUNTER_WRITTEN];
      const struct panvk_query_counter *needed =
         &queries->xfb[i][PANVK_QUERY_XFB_COUNTER_NEEDED];

      /* A transform feedback query only counts while primitives are being
       * captured. */
      const bool count_generated = panvk_query_counter_active(generated);
      const bool count_written =
         chain->xfb && panvk_query_counter_active(written);
      const bool count_needed =
         chain->xfb && panvk_query_counter_active(needed);

      gp->xfb_overflow[i] = PAN_SHADER_OOB_ADDRESS;
      gp->xfb_prims_generated_counter[i] =
         count_written ? written->gpu_report : PAN_SHADER_OOB_ADDRESS;

      if (count_generated && count_needed)
         chain->prims_shared |= BITFIELD_BIT(i);
      else if (count_generated)
         gp->prims_generated_counter[i] = generated->gpu_report;
      else if (count_needed)
         gp->prims_generated_counter[i] = needed->gpu_report;
      else
         gp->prims_generated_counter[i] = PAN_SHADER_OOB_ADDRESS;
   }

   if (chain->prims_shared) {
      const struct pan_ptr scratch = panvk_cmd_alloc_dev_mem(
         cmdbuf, desc, POLY_MAX_VERTEX_STREAMS * sizeof(uint32_t), 8);
      if (!scratch.gpu)
         return VK_ERROR_OUT_OF_DEVICE_MEMORY;

      chain->prims_scratch = scratch.gpu;

      u_foreach_bit(i, chain->prims_shared) {
         gp->prims_generated_counter[i] =
            scratch.gpu + (i * sizeof(uint32_t));
      }
   }

   return VK_SUCCESS;
}

/* Vertex and geometry parameters of the draw, uploaded for the shaders and
 * the kernels to read (and, with gpu_params, for the setup kernel to
 * complete), along with the buffers a direct draw can size on the CPU.
 *
 * This is prepare_poly() of the CSF backend, minus the heap initialization
 * which is a job here (poly_stage_heap_init()). It runs before
 * jm_draw_prepare() because the addresses end up in sysvals.
 *
 * There are no dirty checks: the buffers are written by the compute jobs of
 * the chain, each draw needs its own. */
static VkResult
poly_prepare_params(struct panvk_cmd_buffer *cmdbuf,
                    struct panvk_jm_poly_chain *chain)
{
   const struct panvk_draw_info *api = &chain->api;
   const struct panvk_shader_variant *vs = chain->sw_vs;

   /* We use 1x1x1 workgroups, and require workgroup merging on all libpoly
    * shaders, validated after shader compilation. */
   const uint32_t wg_size[3] = {1, 1, 1};

   struct poly_vertex_params *vp = &cmdbuf->state.gfx.poly.vp;
   poly_vertex_params_init(vp, vs->info.outputs_written, wg_size);

   /* Unrolling restarts keeps the index size. */
   vp->index_size_B = api->index.index_size;

   if (!chain->gpu_params) {
      if (api->index.index_size) {
         const uint32_t range_el =
            api->index.buffer_size / api->index.index_size;

         /* A null or too short index buffer reads as zeros from the sink. */
         vp->index_buffer = poly_index_buffer(
            api->index.buffer_dev_addr, range_el, api->index.offset,
            api->index.index_size, PAN_SHADER_OOB_ADDRESS);
         vp->index_buffer_range_el =
            poly_index_buffer_range_el(range_el, api->index.offset);
      }

      poly_vertex_params_set_draw(vp, api->vertex.count, api->instance.count);

      const uint32_t vb_size = poly_tcs_in_size(
         api->vertex.count * api->instance.count, vs->info.outputs_written);
      struct pan_ptr vb = panvk_cmd_alloc_dev_mem(cmdbuf, varying, vb_size, 16);
      if (vb_size && !vb.gpu)
         return VK_ERROR_OUT_OF_DEVICE_MEMORY;

      /* Allocate if there are any outputs, or use the null sink to trap
       * reads if there aren't. Those reads are undefined but should not
       * fault. */
      vp->output_buffer = vb_size ? vb.gpu : PAN_SHADER_OOB_ADDRESS;
   }

   struct pan_ptr vp_mem =
      panvk_cmd_upload_dev_mem(cmdbuf, desc, vp, sizeof(*vp), 8);
   if (!vp_mem.gpu)
      return VK_ERROR_OUT_OF_DEVICE_MEMORY;

   cmdbuf->state.gfx.poly.vp_addr = vp_mem.gpu;

   /* The geometry shader sees lists once restarts are unrolled. */
   enum mesa_prim prim = api->prim;
   if (poly_needs_unroll(api))
      prim = u_decomposed_prim(prim);

   struct poly_geometry_params *gp = &cmdbuf->state.gfx.poly.gp;
   VkResult result = panvk_per_arch(jm_poly_init_gs_params)(
      cmdbuf, chain, prim, chain->gpu_params, gp);
   if (result != VK_SUCCESS)
      return result;

   struct pan_ptr gp_mem =
      panvk_cmd_upload_dev_mem(cmdbuf, desc, gp, sizeof(*gp), 8);
   if (!gp_mem.gpu)
      return VK_ERROR_OUT_OF_DEVICE_MEMORY;

   cmdbuf->state.gfx.poly.gp_addr = gp_mem.gpu;
   return VK_SUCCESS;
}

VkResult
panvk_per_arch(jm_poly_init_gs_params)(struct panvk_cmd_buffer *cmdbuf,
                                       struct panvk_jm_poly_chain *chain,
                                       enum mesa_prim prim, bool gpu_params,
                                       struct poly_geometry_params *gp)
{
   const struct panvk_draw_info *api = &chain->api;
   const struct poly_gs_info *gsi = &chain->gs->gs_info;
   const uint32_t wg_size[3] = {1, 1, 1};

   poly_geometry_params_init(gp, prim, wg_size);

   if (gpu_params) {
      /* The setup kernel computes the draw and, for dynamic topologies,
       * takes the index buffer from the heap. */
      if (gsi->shape != POLY_GS_SHAPE_DYNAMIC_INDEXED) {
         gp->draw.index_count =
            poly_gs_rast_vertices(gsi->shape, gsi->max_indices, 1, 0);
      }
   } else {
      poly_geometry_params_set_draw(gp, prim, gsi->shape, gsi->max_indices,
                                    api->vertex.count, api->instance.count);

      if (gsi->shape == POLY_GS_SHAPE_DYNAMIC_INDEXED) {
         const uint32_t index_size = poly_gs_index_size(gsi->shape);
         struct pan_ptr gs_index_buffer = panvk_cmd_alloc_dev_mem(
            cmdbuf, varying, gp->draw.index_count * index_size, index_size);
         if (gp->draw.index_count && !gs_index_buffer.gpu)
            return VK_ERROR_OUT_OF_DEVICE_MEMORY;

         gp->output_index_buffer = gs_index_buffer.gpu;
      }
   }

   if (gsi->shape == POLY_GS_SHAPE_STATIC_INDEXED) {
      const uint32_t index_size = poly_gs_index_size(gsi->shape);
      struct pan_ptr gs_index_buffer =
         panvk_cmd_upload_dev_mem(cmdbuf, desc, gsi->topology,
                                  gsi->max_indices * index_size, index_size);
      if (!gs_index_buffer.gpu)
         return VK_ERROR_OUT_OF_DEVICE_MEMORY;

      gp->output_index_buffer = gs_index_buffer.gpu;
   }

   return poly_prepare_pre_gs(cmdbuf, chain, gp);
}

/* The draw that the rasterizer gets: what the rasterization variant of the
 * geometry shader is run on. For a direct draw everything is known here.
 * With gpu_params it is an indirect draw whose command is
 * poly_geometry_params::draw, written by the setup stage.
 *
 * This is what launch_gs() returns on CSF, with one difference: an indirect
 * draw with a static index buffer (POLY_GS_SHAPE_STATIC_INDEXED) reads its
 * indices from the topology that poly_prepare_params() uploaded, not from the
 * heap, which only holds the indices of dynamic topologies. */
static void
poly_init_raster_draw(struct panvk_cmd_buffer *cmdbuf,
                      struct panvk_jm_poly_chain *chain)
{
   struct panvk_device *dev = to_panvk_device(cmdbuf->vk.base.device);
   const struct poly_gs_info *gsi = &chain->gs->gs_info;
   const struct poly_geometry_params *gp = &cmdbuf->state.gfx.poly.gp;
   const uint32_t index_size = poly_gs_index_size(gsi->shape);
   struct panvk_draw_info *info = &chain->draw.info;

   *info = (struct panvk_draw_info){
      .prim = gsi->mode,
   };

   if (poly_gs_indexed(gsi->shape)) {
      info->index.index_size = index_size;
      info->index.restart_enable = true;

      if (gsi->shape == POLY_GS_SHAPE_STATIC_INDEXED) {
         info->index.buffer_dev_addr = (uint64_t)gp->output_index_buffer;
         info->index.buffer_size = gsi->max_indices * index_size;
      } else if (chain->gpu_params) {
         /* poly_geometry_params::draw::first_index is an offset in the
          * heap. */
         info->index.buffer_dev_addr = dev->poly_heap.buffer->addr.dev;
         info->index.buffer_size = pan_kmod_bo_size(dev->poly_heap.buffer->bo);
      } else {
         info->index.buffer_dev_addr = (uint64_t)gp->output_index_buffer;
         info->index.buffer_size = gp->draw.index_count * index_size;
      }
   }

   if (chain->gpu_params) {
      /* The counts come from the GPU, see struct panvk_jm_draw. */
      info->vertex.count = 1;
      info->instance.count = 1;
      info->indirect.buffer_dev_addr =
         cmdbuf->state.gfx.poly.gp_addr +
         offsetof(struct poly_geometry_params, draw);
      info->indirect.draw_count = 1;
   } else if (poly_gs_indexed(gsi->shape)) {
      info->index.offset = gp->draw.first_index;
      info->vertex.count = gp->draw.index_count;
      info->instance.count = gp->draw.instance_count;
   } else {
      info->vertex.base = gp->draw.first_vertex;
      info->vertex.count = gp->draw.vertex_count;
      info->instance.count = gp->draw.instance_count;
   }
}

/* Stage: reset the poly heap. The first chain of a batch that takes memory
 * from the heap starts with a WRITE_VALUE job that rewinds it, see the
 * memory notes in jm/panvk_cmd_poly.h. */
static VkResult
poly_stage_heap_init(struct panvk_cmd_buffer *cmdbuf,
                     struct panvk_jm_poly_chain *chain)
{
   struct panvk_batch *batch = cmdbuf->cur_batch;

   if (!chain->uses_heap)
      return VK_SUCCESS;

   /* A tessellated draw has the heap for itself, and so does what follows
    * it, see jm/panvk_cmd_tess.h. */
   if (chain->tess.tcs || batch->poly.heap_tess)
      return panvk_per_arch(jm_tess_reset_heap)(cmdbuf, chain);

   /* cmd_init_poly_heap() only resets the heap the first time a command
    * buffer uses it, which suits Bifrost (its fragment jobs read varyings
    * from the heap). Here each batch can start over. */
   if (!batch->poly.heap_ready)
      cmdbuf->state.uses_poly_heap = false;

   unsigned job_id;
   VkResult result = panvk_per_arch(cmd_init_poly_heap)(cmdbuf, &job_id);
   if (result != VK_SUCCESS)
      return result;

   batch->poly.heap_ready = true;
   batch->poly.heap_draws++;

   if (job_id) {
      /* First user of the heap in this batch: nothing of this chain is
       * queued yet, and whatever chain came before didn't use the heap. The
       * reset doesn't wait for it, the kernel that follows does. */
      const unsigned prev_job = chain->last_job;

      assert(prev_job == batch->poly.last_job);
      panvk_jm_poly_job_queued(cmdbuf, chain);
      chain->heap_reset_dep = prev_job;
   }

   return VK_SUCCESS;
}

/* Stage: resolve the draw count. A draw of vkCmdDraw*IndirectCount only
 * happens if its index is below the count in the count buffer, which is for
 * the GPU to read. The stages below size their jobs and take heap memory
 * from the command of the draw, so they are given a copy of it that a
 * kernel leaves empty when the draw doesn't happen: an empty command runs
 * no shader and rasterizes nothing. From here on the chain has an ordinary
 * indirect draw, without a count buffer. */
static VkResult
poly_stage_draw_count(struct panvk_cmd_buffer *cmdbuf,
                      struct panvk_jm_poly_chain *chain)
{
   struct panvk_draw_info *api = &chain->api;

   if (!api->indirect.count_buffer_dev_addr)
      return VK_SUCCESS;

   assert(api->indirect.buffer_dev_addr && chain->gpu_params);

   struct pan_ptr cmd = panvk_cmd_alloc_dev_mem(
      cmdbuf, desc, sizeof(VkDrawIndexedIndirectCommand), 4);
   if (!cmd.gpu)
      return VK_ERROR_OUT_OF_DEVICE_MEMORY;

   const struct panvk_jm_predicate pred = panvk_jm_cmd_predicate(cmdbuf);
   const struct panlib_resolve_indirect_draws_args args = {
      .out_cmds = cmd.gpu,
      .cmds = api->indirect.buffer_dev_addr,

      /* The one draw of the chain, which is draw first_draw of its draw
       * call. */
      .cmd_stride = 0,
      .max_draw_count = chain->first_draw + 1,
      .draw_count_addr = api->indirect.count_buffer_dev_addr,
      .first_draw = chain->first_draw,

      .pred_addr = pred.addr,
      .pred_inverted = pred.inverted,
   };

   struct panvk_precomp_ctx ctx = panvk_per_arch(precomp_cs)(cmdbuf);
   panlib_resolve_indirect_draws_struct(&ctx,
                                        panvk_jm_poly_kernel_grid(chain, 1),
                                        panvk_jm_poly_kernel_barrier(chain),
                                        args, api->index.index_size != 0);
   panvk_jm_poly_job_queued(cmdbuf, chain);

   /* The stages that follow read the command through chain->api and
    * chain->ia, which are the same draw at this point. */
   api->indirect.buffer_dev_addr = cmd.gpu;
   api->indirect.count_buffer_dev_addr = 0;
   chain->ia = *api;

   return VK_SUCCESS;
}

/* Stage: unroll primitive restart. The input assembly draw becomes an
 * indexed indirect draw of lists whose indices are in the heap. */
static VkResult
poly_stage_unroll_restart(struct panvk_cmd_buffer *cmdbuf,
                          struct panvk_jm_poly_chain *chain)
{
   struct panvk_device *dev = to_panvk_device(cmdbuf->vk.base.device);
   const struct vk_dynamic_graphics_state *dyns =
      &cmdbuf->vk.dynamic_graphics_state;
   const struct panvk_draw_info *api = &chain->api;

   if (!poly_needs_unroll(api))
      return VK_SUCCESS;

   assert(chain->gpu_params && chain->uses_heap);

   uint64_t in_draw = api->indirect.buffer_dev_addr;

   if (!in_draw) {
      /* If it's not indirect yet, make it indirect */
      const VkDrawIndexedIndirectCommand cmd = {
         .indexCount = api->vertex.count,
         .instanceCount = api->instance.count,
         .firstIndex = api->index.offset,
         .vertexOffset = api->vertex.base,
         .firstInstance = api->instance.base,
      };

      in_draw =
         panvk_cmd_upload_dev_mem(cmdbuf, desc, &cmd, sizeof(cmd), 4).gpu;
      if (!in_draw)
         return VK_ERROR_OUT_OF_DEVICE_MEMORY;
   }

   struct pan_ptr out_draw = panvk_cmd_alloc_dev_mem(
      cmdbuf, desc, sizeof(VkDrawIndexedIndirectCommand), 4);
   if (!out_draw.gpu)
      return VK_ERROR_OUT_OF_DEVICE_MEMORY;

   /* A null index buffer has no range: every index reads as zero from the
    * sink. */
   const struct panlib_unroll_restart_args unroll = {
      .out_draw = out_draw.gpu,
      .heap = panvk_priv_mem_dev_addr(dev->poly_heap.state),
      .in_draw = in_draw,
      .index_buffer = api->index.buffer_dev_addr,
      .index_buffer_range_el = api->index.buffer_size / api->index.index_size,
      .index_size_log2 = util_logbase2(api->index.index_size),
      .restart_index = u_uintN_max(api->index.index_size * 8),
      .flatshade_first =
         dyns->rs.provoking_vertex == VK_PROVOKING_VERTEX_MODE_FIRST_VERTEX_EXT,
   };

   struct panvk_precomp_ctx ctx = panvk_per_arch(precomp_cs)(cmdbuf);
   panlib_unroll_restart_struct(&ctx, panvk_jm_poly_kernel_grid(chain, 1),
                                panvk_jm_poly_kernel_barrier(chain), unroll,
                                poly_compact_prim(api->prim));
   panvk_jm_poly_job_queued(cmdbuf, chain);

   chain->ia = (struct panvk_draw_info){
      .index.index_size = api->index.index_size,
      .index.buffer_dev_addr = dev->poly_heap.buffer->addr.dev,
      .index.buffer_size = pan_kmod_bo_size(dev->poly_heap.buffer->bo),
      .indirect.buffer_dev_addr = out_draw.gpu,
      .indirect.draw_count = 1,
      .prim = u_decomposed_prim(api->prim),
   };

   return VK_SUCCESS;
}

/* Stage: the draw parameters of the software vertex shader when the
 * application's draw is indirect. gl_BaseVertex, gl_BaseInstance and
 * gl_DrawID are FAUs, and the base instance is also folded in the offsets of
 * the per-instance attributes: one invocation of the indirect draw helper
 * writes all of that, without any job to patch. */
static VkResult
poly_stage_vs_params(struct panvk_cmd_buffer *cmdbuf,
                     struct panvk_jm_poly_chain *chain)
{
   const struct panvk_shader_variant *vs = chain->sw_vs;
   const struct panvk_draw_info *api = &chain->api;
   const struct panvk_shader_desc_state *vs_desc_state =
      &cmdbuf->state.gfx.vs.desc;

   if (!api->indirect.buffer_dev_addr || !vs->bin_size)
      return VK_SUCCESS;

   /* The FAUs are allocated here, for the helper to have their address, and
    * handed to the job in jm_poly_prepare_sw_vs_job(). */
   struct pan_ptr faus;
   VkResult result =
      panvk_per_arch(cmd_prepare_gfx_push_uniforms)(cmdbuf, vs, &faus, 1);
   if (result != VK_SUCCESS)
      return result;

   chain->sw_vs_faus = faus.gpu;

   const uint32_t first_vertex_offset =
      shader_sysval_fau_offset(vs, vs.first_vertex);
   const uint32_t base_instance_offset =
      shader_sysval_fau_offset(vs, vs.base_instance);
   const uint32_t draw_id_offset = shader_sysval_fau_offset(vs, vs.draw_id);
   const bool patch_faus =
      faus.gpu && (first_vertex_offset != PANLIB_JM_NO_SYSVAL ||
                   base_instance_offset != PANLIB_JM_NO_SYSVAL ||
                   draw_id_offset != PANLIB_JM_NO_SYSVAL);
   const bool patch_attribs = chain->draw.instance_attribs != 0;

   if (!patch_faus && !patch_attribs)
      return VK_SUCCESS;

   const bool indexed = api->index.index_size != 0;
   const struct panvk_jm_predicate pred = panvk_jm_cmd_predicate(cmdbuf);
   const struct panlib_draw_indirect_array_helper_args args = {
      /* No job: the draw this command leads to is patched later, from the
       * command the setup stage writes. */
      .jobs_per_draw = 0,

      .cmds = api->indirect.buffer_dev_addr,
      .cmd_stride = 0,
      .max_draw_count = chain->first_draw + 1,
      .first_draw = chain->first_draw,

      /* Whether the command is indexed only tells where the vertex offset
       * and the base instance are in it, which unrolling restarts doesn't
       * change. There is no job to keep inside the index buffer here, so
       * don't let the helper clamp anything: a draw whose firstIndex is out
       * of range still runs its vertex shader (on zero indices), and that
       * one wants its parameters. */
      .index_range_el = indexed ? UINT32_MAX : 0,

      .faus = patch_faus ? faus.gpu : 0,
      .fau_stride = vs->fau.total_count * sizeof(uint64_t),
      .faus_per_draw = patch_faus ? 1 : 0,
      .first_vertex_offset = first_vertex_offset,
      .base_instance_offset = base_instance_offset,
      .draw_id_offset = draw_id_offset,

      .attribs_stride = patch_attribs ? vs_desc_state->driver_set.size : 0,
      .attribs = patch_attribs ? vs_desc_state->driver_set.dev_addr : 0,
      .instance_attribs = chain->draw.instance_attribs,
      .instance_attribs_mask =
         patch_attribs ? cmdbuf->state.gfx.vi.attribs_changing_on_base_instance
                       : 0,

      .pred_addr = pred.addr,
      .pred_inverted = pred.inverted,
   };

   /* Only things that shaders read are written: the dependency is enough
    * (rule 4e of jm/panvk_cmd_jobs.h). */
   struct panvk_precomp_ctx ctx = panvk_per_arch(precomp_cs)(cmdbuf);
   panlib_draw_indirect_array_helper_struct(
      &ctx, panvk_jm_poly_kernel_grid(chain, 1),
      panvk_jm_poly_kernel_barrier(chain), args, indexed);
   panvk_jm_poly_job_queued(cmdbuf, chain);

   return VK_SUCCESS;
}

/* The COMPUTE job of the software vertex shader: one workgroup per vertex and
 * instance (vp->grid), with the descriptors of its stage, which for the API
 * vertex shader include the vertex attributes. */
VkResult
panvk_per_arch(jm_poly_prepare_sw_vs_job)(struct panvk_cmd_buffer *cmdbuf,
                                          struct panvk_jm_poly_chain *chain)
{
   const struct poly_vertex_params *vp = &cmdbuf->state.gfx.poly.vp;

   chain->vs_job = (struct pan_ptr){0};
   if (!chain->sw_vs->bin_size)
      return VK_SUCCESS;

   assert(vp->grid[2] == 1);

   const struct panvk_jm_gfx_cs_info info = {
      .cs = chain->sw_vs,
      .desc = chain->sw_vs_desc,
      .push_uniforms = chain->sw_vs_faus,
      .wg_count = {vp->grid[0], vp->grid[1], vp->grid[2]},
      .gpu_wg_count = chain->gpu_params,
   };

   return panvk_per_arch(jm_prepare_gfx_cs)(cmdbuf, &info, &chain->vs_job);
}

/* The COMPUTE job of the main variant of the geometry shader: one workgroup
 * per input primitive and instance (gp->grid). */
static VkResult
poly_prepare_gs_main_job(struct panvk_cmd_buffer *cmdbuf,
                         struct panvk_jm_poly_chain *chain)
{
   const struct poly_geometry_params *gp = &cmdbuf->state.gfx.poly.gp;

   chain->gs_job = (struct pan_ptr){0};
   if (!chain->gs_main->bin_size)
      return VK_SUCCESS;

   assert(gp->grid[2] == 1);

   const struct panvk_jm_gfx_cs_info info = {
      .cs = chain->gs_main,
      .desc = &cmdbuf->state.gfx.gs.desc,
      .wg_count = {gp->grid[0], gp->grid[1], gp->grid[2]},
      .gpu_wg_count = chain->gpu_params,
   };

   return panvk_per_arch(jm_prepare_gfx_cs)(cmdbuf, &info, &chain->gs_job);
}

/* The COMPUTE job of the transform feedback variant of the geometry shader:
 * one workgroup per vertex (or index) and instance of the draw that gets
 * rasterized. */
static VkResult
poly_prepare_xfb_job(struct panvk_cmd_buffer *cmdbuf,
                     struct panvk_jm_poly_chain *chain)
{
   const struct poly_geometry_params *gp = &cmdbuf->state.gfx.poly.gp;
   const struct panvk_shader_variant *xfb = panvk_xfb_gs_variant(chain->gs);

   chain->xfb_job = (struct pan_ptr){0};
   if (!chain->xfb || !xfb->bin_size)
      return VK_SUCCESS;

   /* A direct draw that leaves the rasterizer nothing captures nothing. */
   if (!chain->gpu_params &&
       (gp->draw.vertex_count == 0 || gp->draw.instance_count == 0))
      return VK_SUCCESS;

   const struct panvk_jm_gfx_cs_info info = {
      .cs = xfb,
      .desc = &cmdbuf->state.gfx.gs.desc,
      .wg_count = {gp->draw.vertex_count, gp->draw.instance_count, 1},
      .gpu_wg_count = chain->gpu_params,
   };

   return panvk_per_arch(jm_prepare_gfx_cs)(cmdbuf, &info, &chain->xfb_job);
}

/* The COMPUTE jobs of the count variant of the geometry shader, one
 * workgroup per input primitive and instance like the main variant, and of
 * the pre-GS kernel, a single workgroup. Only for chain->pre_gs. */
static VkResult
poly_prepare_pre_gs_jobs(struct panvk_cmd_buffer *cmdbuf,
                         struct panvk_jm_poly_chain *chain)
{
   const struct poly_geometry_params *gp = &cmdbuf->state.gfx.poly.gp;
   const struct poly_gs_info *gsi = &chain->gs->gs_info;
   VkResult result;

   chain->count_job = (struct pan_ptr){0};
   chain->pre_gs_job = (struct pan_ptr){0};
   if (!chain->pre_gs)
      return VK_SUCCESS;

   if (gsi->count_words) {
      const struct panvk_jm_gfx_cs_info info = {
         .cs = panvk_count_gs_variant(chain->gs),
         .desc = &cmdbuf->state.gfx.gs.desc,
         .wg_count = {gp->grid[0], gp->grid[1], gp->grid[2]},
         .gpu_wg_count = chain->gpu_params,
      };

      result = panvk_per_arch(jm_prepare_gfx_cs)(cmdbuf, &info,
                                                 &chain->count_job);
      if (result != VK_SUCCESS)
         return result;
   }

   const struct panvk_jm_gfx_cs_info info = {
      .cs = panvk_pre_gs_variant(chain->gs),
      .desc = &cmdbuf->state.gfx.gs.desc,
      .wg_count = {1, 1, 1},
   };

   return panvk_per_arch(jm_prepare_gfx_cs)(cmdbuf, &info, &chain->pre_gs_job);
}

/* Stage: fill the vertex and geometry parameters on the GPU, from the
 * command of the input assembly draw, and complete the compute jobs whose
 * size depends on it. Those jobs are prepared here, for the kernel to have
 * their address, and queued by their own stages. */
static VkResult
poly_stage_setup_indirect(struct panvk_cmd_buffer *cmdbuf,
                          struct panvk_jm_poly_chain *chain)
{
   struct panvk_device *dev = to_panvk_device(cmdbuf->vk.base.device);
   const struct poly_gs_info *gsi = &chain->gs->gs_info;
   const struct panvk_draw_info *ia = &chain->ia;
   VkResult result;

   if (!chain->gpu_params)
      return VK_SUCCESS;

   assert(ia->indirect.buffer_dev_addr && chain->uses_heap);

   result = panvk_per_arch(jm_poly_prepare_sw_vs_job)(cmdbuf, chain);
   if (result != VK_SUCCESS)
      return result;

   result = poly_prepare_gs_main_job(cmdbuf, chain);
   if (result != VK_SUCCESS)
      return result;

   result = poly_prepare_pre_gs_jobs(cmdbuf, chain);
   if (result != VK_SUCCESS)
      return result;

   result = poly_prepare_xfb_job(cmdbuf, chain);
   if (result != VK_SUCCESS)
      return result;

   const struct panvk_jm_predicate pred = panvk_jm_cmd_predicate(cmdbuf);
   struct panlib_gs_setup_indirect_jm_args setup = {
      .vp = cmdbuf->state.gfx.poly.vp_addr,
      .gp = cmdbuf->state.gfx.poly.gp_addr,
      .heap = panvk_priv_mem_dev_addr(dev->poly_heap.state),
      .draw = ia->indirect.buffer_dev_addr,
      .vs_outputs = chain->sw_vs->info.outputs_written,
      .prim = ia->prim,
      .is_prefix_summing = gsi->prefix_sum,
      .max_indices = gsi->max_indices,
      .shape = gsi->shape,
      .vs_job = chain->vs_job.gpu,
      .gs_job = chain->gs_job.gpu,
      .count_job = chain->count_job.gpu,
      .pre_gs_job = chain->pre_gs_job.gpu,
      .xfb_job = chain->xfb_job.gpu,
      .pred_addr = pred.addr,
      .pred_inverted = pred.inverted,
   };

   if (ia->index.index_size) {
      setup.index_buffer = ia->index.buffer_dev_addr;
      setup.index_size_B = ia->index.index_size;
      setup.index_buffer_range_el =
         ia->index.buffer_size / ia->index.index_size;
   }

   /* From here on, and until the last of them is queued, the jobs this
    * kernel patches must not be fetched early. */
   chain->patched_jobs_left =
      (chain->vs_job.gpu ? 1 : 0) + (chain->gs_job.gpu ? 1 : 0) +
      (chain->count_job.gpu ? 1 : 0) + (chain->pre_gs_job.gpu ? 1 : 0) +
      (chain->xfb_job.gpu ? 1 : 0);

   struct panvk_precomp_ctx ctx = panvk_per_arch(precomp_cs)(cmdbuf);
   panlib_gs_setup_indirect_jm_struct(&ctx, panvk_jm_poly_kernel_grid(chain, 1),
                                      panvk_jm_poly_kernel_barrier(chain),
                                      setup);
   panvk_jm_poly_job_queued(cmdbuf, chain);
   chain->setup_job = chain->last_job;

   return VK_SUCCESS;
}

/* Stage: run the vertex shader as a compute job. It writes its outputs to
 * poly_vertex_params::output_buffer for the next stages to read. */
static VkResult
poly_stage_sw_vs(struct panvk_cmd_buffer *cmdbuf,
                 struct panvk_jm_poly_chain *chain)
{
   if (!chain->gpu_params) {
      VkResult result =
         panvk_per_arch(jm_poly_prepare_sw_vs_job)(cmdbuf, chain);
      if (result != VK_SUCCESS)
         return result;
   }

   if (chain->vs_job.gpu) {
      panvk_jm_poly_add_compute_job(cmdbuf, chain, &chain->vs_job,
                                    chain->gpu_params);
   }

   return VK_SUCCESS;
}

/* Queue a WRITE_VALUE job of the chain that zeroes 64 bits at addr. Unlike
 * the other jobs of a direct chain it is not predicated: it writes memory
 * the chain owns, which the jobs that follow may read whether or not the
 * ones in between ran. */
static VkResult
poly_add_zero_job(struct panvk_cmd_buffer *cmdbuf,
                  struct panvk_jm_poly_chain *chain, uint64_t addr)
{
   struct pan_ptr job = panvk_cmd_alloc_desc(cmdbuf, WRITE_VALUE_JOB);
   if (!job.gpu)
      return VK_ERROR_OUT_OF_DEVICE_MEMORY;

   pan_section_pack(job.cpu, WRITE_VALUE_JOB, PAYLOAD, payload) {
      payload.type = MALI_WRITE_VALUE_TYPE_IMMEDIATE_64;
      payload.address = addr;
      payload.immediate_value = 0;
   }

   chain->last_job = panvk_jm_add_job(
      cmdbuf->cur_batch, MALI_JOB_TYPE_WRITE_VALUE,
      chain->patched_jobs_left > 0 ? PANVK_JM_JOB_SUPPRESS_PREFETCH : 0, 0,
      chain->last_job, &job);
   return VK_SUCCESS;
}

/* Stage: work out what the geometry shader stage emits, for transform
 * feedback and for the queries that count it (poly_prepare_pre_gs()). The
 * count variant of the geometry shader counts the primitives each vertex
 * stream gets, if that is not static, and the pre-GS kernel of src/poly
 * turns that into the transform feedback parameters and adds to the query
 * reports.
 *
 * The pre-GS kernel reads memory other jobs of the batch write, which are
 * not part of this chain, and writes it back: the offsets of the transform
 * feedback buffers (jm/panvk_vX_cmd_xfb.c), and the query reports the jobs
 * that count other draws add to (jm_query_count_draw()). It is queued with a
 * job barrier, like they are. */
static VkResult
poly_stage_pre_gs(struct panvk_cmd_buffer *cmdbuf,
                  struct panvk_jm_poly_chain *chain)
{
   const struct poly_gs_info *gsi = &chain->gs->gs_info;
   VkResult result;

   if (!chain->pre_gs)
      return VK_SUCCESS;

   if (!chain->gpu_params) {
      result = poly_prepare_pre_gs_jobs(cmdbuf, chain);
      if (result != VK_SUCCESS)
         return result;
   }

   /* The count variant adds to the counts with atomics, they start from
    * zero every time the batch runs. */
   if (chain->count_buffer) {
      for (unsigned i = 0; i < DIV_ROUND_UP(gsi->count_words, 2); i++) {
         result = poly_add_zero_job(
            cmdbuf, chain, chain->count_buffer + (i * sizeof(uint64_t)));
         if (result != VK_SUCCESS)
            return result;
      }
   }

   if (chain->count_job.gpu) {
      panvk_jm_poly_add_compute_job(cmdbuf, chain, &chain->count_job,
                                    chain->gpu_params);
   }

   if (gsi->prefix_sum) {
      /* One workgroup per word of a count. The kernel reads the buffer and
       * its size from the geometry parameters when it runs. */
      const struct panlib_gs_prefix_sum_args args = {
         .gp = cmdbuf->state.gfx.poly.gp_addr,
      };
      struct panvk_precomp_ctx ctx = panvk_per_arch(precomp_cs)(cmdbuf);

      panlib_gs_prefix_sum_struct(
         &ctx, panvk_jm_poly_kernel_grid(chain, gsi->count_words),
         panvk_jm_poly_kernel_barrier(chain), args);
      panvk_jm_poly_job_queued(cmdbuf, chain);
   }

   if (chain->prims_scratch) {
      for (unsigned i = 0; i < POLY_MAX_VERTEX_STREAMS / 2; i++) {
         if (!(chain->prims_shared & (0x3 << (i * 2))))
            continue;

         result = poly_add_zero_job(
            cmdbuf, chain, chain->prims_scratch + (i * sizeof(uint64_t)));
         if (result != VK_SUCCESS)
            return result;
      }
   }

   panvk_jm_poly_add_job(cmdbuf, chain, MALI_JOB_TYPE_COMPUTE,
                         &chain->pre_gs_job, chain->gpu_params,
                         PANVK_JM_JOB_BARRIER);
   return VK_SUCCESS;
}

/* Stage: run the main variant of the geometry shader. It reads the vertex
 * outputs, and writes what the rasterization variant will fetch: its own
 * outputs and, for dynamic topologies, the index buffer of the draw. */
static VkResult
poly_stage_gs_main(struct panvk_cmd_buffer *cmdbuf,
                   struct panvk_jm_poly_chain *chain)
{
   if (!chain->gpu_params) {
      VkResult result = poly_prepare_gs_main_job(cmdbuf, chain);
      if (result != VK_SUCCESS)
         return result;
   }

   if (chain->gs_job.gpu) {
      panvk_jm_poly_add_compute_job(cmdbuf, chain, &chain->gs_job,
                                    chain->gpu_params);
   }

   return VK_SUCCESS;
}

/* Stage: capture transform feedback. The transform feedback variant of the
 * geometry shader shades the vertices the rasterizer is about to get once
 * more, and stores what is captured of those the pre-GS kernel found room
 * for. For an indexed rasterization draw it reads the index buffer the main
 * variant wrote. */
static VkResult
poly_stage_xfb(struct panvk_cmd_buffer *cmdbuf,
               struct panvk_jm_poly_chain *chain)
{
   if (!chain->gpu_params) {
      VkResult result = poly_prepare_xfb_job(cmdbuf, chain);
      if (result != VK_SUCCESS)
         return result;
   }

   if (chain->xfb_job.gpu) {
      panvk_jm_poly_add_compute_job(cmdbuf, chain, &chain->xfb_job,
                                    chain->gpu_params);
   }

   return VK_SUCCESS;
}

/* Stage: add the primitives the pre-GS kernel left in
 * chain->prims_scratch to the two query counters that count them. */
static VkResult
poly_stage_query_counters(struct panvk_cmd_buffer *cmdbuf,
                          struct panvk_jm_poly_chain *chain)
{
   struct panvk_jm_query_state *queries = &cmdbuf->state.queries;

   /* These jobs come after every job the setup stage patches. */
   assert(!chain->prims_shared || chain->patched_jobs_left == 0);

   u_foreach_bit(i, chain->prims_shared) {
      const uint64_t prims = chain->prims_scratch + (i * sizeof(uint32_t));

      panvk_per_arch(jm_query_counter_add_gpu)(
         cmdbuf, &queries->prims_generated[i], prims, 0, 1, 1);
      panvk_per_arch(jm_query_counter_add_gpu)(
         cmdbuf, &queries->xfb[i][PANVK_QUERY_XFB_COUNTER_NEEDED], prims, 0, 1,
         1);
      panvk_jm_poly_job_queued(cmdbuf, chain);
   }

   return VK_SUCCESS;
}

/* Whether the rasterizer gets nothing from a direct draw. */
static bool
poly_raster_draw_empty(const struct panvk_jm_poly_chain *chain)
{
   assert(!chain->gpu_params);

   return chain->draw.info.vertex.count == 0 ||
          chain->draw.info.instance.count == 0;
}

/* Stage: rasterize. The draw waits for the last compute job of the chain,
 * through its helper if it is indirect. */
static VkResult
poly_stage_draw(struct panvk_cmd_buffer *cmdbuf,
                struct panvk_jm_poly_chain *chain)
{
   /* Nothing may be left for the setup stage to patch: the draw has its own
    * patcher. */
   assert(chain->patched_jobs_left == 0);

   /* Nothing is rasterized: the stages run only to be counted. */
   if (!chain->gpu_params && poly_raster_draw_empty(chain))
      return VK_SUCCESS;

   chain->draw.indirect_dep = chain->last_job;

   return panvk_per_arch(jm_draw_emit)(cmdbuf, &chain->draw);
}

VkResult
panvk_per_arch(jm_poly_prepare_gs_jobs)(struct panvk_cmd_buffer *cmdbuf,
                                        struct panvk_jm_poly_chain *chain)
{
   VkResult result = poly_prepare_gs_main_job(cmdbuf, chain);
   if (result != VK_SUCCESS)
      return result;

   result = poly_prepare_pre_gs_jobs(cmdbuf, chain);
   if (result != VK_SUCCESS)
      return result;

   return poly_prepare_xfb_job(cmdbuf, chain);
}

VkResult
panvk_per_arch(jm_poly_queue_gs_stages)(struct panvk_cmd_buffer *cmdbuf,
                                        struct panvk_jm_poly_chain *chain)
{
   VkResult result = poly_stage_sw_vs(cmdbuf, chain);
   if (result != VK_SUCCESS)
      return result;

   result = poly_stage_pre_gs(cmdbuf, chain);
   if (result != VK_SUCCESS)
      return result;

   result = poly_stage_gs_main(cmdbuf, chain);
   if (result != VK_SUCCESS)
      return result;

   result = poly_stage_xfb(cmdbuf, chain);
   if (result != VK_SUCCESS)
      return result;

   return poly_stage_query_counters(cmdbuf, chain);
}

void
panvk_per_arch(jm_poly_init_gs_raster_draw)(struct panvk_cmd_buffer *cmdbuf,
                                            struct panvk_jm_poly_chain *chain)
{
   poly_init_raster_draw(cmdbuf, chain);
}

static bool
poly_chain_init(struct panvk_cmd_buffer *cmdbuf,
                const struct panvk_draw_info *info, uint32_t first_draw,
                struct panvk_jm_poly_chain *chain)
{
   const struct panvk_shader *gs = cmdbuf->state.gfx.gs.shader;
   const bool tess = cmdbuf->state.gfx.tes.shader != NULL;
   const bool indirect = info->indirect.buffer_dev_addr != 0;
   const struct panvk_jm_query_state *queries = &cmdbuf->state.queries;
   uint64_t first_report;

   /* multiviewGeometryShader is not supported: the stages below run once,
    * only the hardware vertex stage would be replayed for each view.
    * compile_shaders() refuses pipelines that combine a geometry shader with
    * a view mask, and a draw that gets here with one regardless draws
    * nothing. */
   if (cmdbuf->state.gfx.render.view_mask != 0)
      return false;

   /* panvk_cmd_draw() hands the draws of an indirect draw call over one at a
    * time, each with its index in its draw call as first_draw. */
   assert(!indirect || info->indirect.draw_count == 1);

   *chain = (struct panvk_jm_poly_chain){
      .api = *info,
      .first_draw = first_draw,
      .ia = *info,
      /* Patch lists have no primitive restart. */
      .gpu_params = indirect || (!tess && poly_needs_unroll(info)),
      .sw_vs = panvk_sw_vs_variant(cmdbuf->state.gfx.vs.shader),
      .sw_vs_desc = &cmdbuf->state.gfx.vs.desc,
      .gs = gs,
      .gs_main = gs ? panvk_main_gs_variant(gs) : NULL,
      .gs_stats = gs && (panvk_jm_query_stats_counted(queries, &first_report) &
                         PANVK_QUERY_GS_STATS) != 0,
      /* The setup kernel of the geometry shader stages of a tessellated
       * draw has no transform feedback job to size. */
      .xfb = !tess && panvk_jm_xfb_capturing(cmdbuf),
   };

   chain->pre_gs = chain->gs_stats || chain->xfb;
   for (unsigned i = 0; i < POLY_MAX_VERTEX_STREAMS; i++) {
      if (gs && panvk_query_counter_active(&queries->prims_generated[i]))
         chain->pre_gs = true;
   }

   /* With gpu_params the setup kernel takes the vertex outputs and the
    * indices of dynamic topologies from the heap, and so do unrolled
    * indices. A direct draw doesn't touch it: its buffers are sized on the
    * CPU (the CSF backend still initializes the heap for direct draws with a
    * dynamic topology, which nothing reads). */
   chain->uses_heap = chain->gpu_params;

   chain->draw = (struct panvk_jm_draw){
      .api_info = &chain->api,
      .first_draw = first_draw,
      .extra_jobs = PANVK_JM_POLY_MAX_PRE_RASTER_JOBS,
   };

   if (tess) {
      /* The tessellator always allocates from the heap. */
      chain->uses_heap = true;

      return panvk_per_arch(jm_tess_chain_init)(cmdbuf, chain);
   }

   return true;
}

void
panvk_per_arch(jm_poly_draw)(struct panvk_cmd_buffer *cmdbuf,
                             const struct panvk_draw_info *info,
                             uint32_t first_draw)
{
   struct panvk_jm_poly_chain chain;
   VkResult result;

   assert(panvk_jm_poly_needed(cmdbuf));

   if (!poly_chain_init(cmdbuf, info, first_draw, &chain))
      return;

   const bool tess = chain.tess.tcs != NULL;

   result = tess ? panvk_per_arch(jm_tess_prepare_params)(cmdbuf, &chain)
                 : poly_prepare_params(cmdbuf, &chain);
   if (result != VK_SUCCESS) {
      vk_command_buffer_set_error(&cmdbuf->vk, result);
      return;
   }

   if (tess)
      panvk_per_arch(jm_tess_init_raster_draw)(cmdbuf, &chain);
   else
      poly_init_raster_draw(cmdbuf, &chain);

   /* A direct draw that leaves the rasterizer nothing has no effect at all,
    * as long as nothing observes the stages in front of it: a geometry
    * shader that emits nothing is still invoked, and counted. */
   if (!chain.gpu_params && poly_raster_draw_empty(&chain) &&
       !(chain.pre_gs && cmdbuf->state.gfx.poly.gp.input_primitives))
      return;

   /* The FAUs of the hardware vertex stage (the rasterization variant of
    * the geometry shader, or the tessellation evaluation shader) hold the
    * addresses of the parameters, which are new for every draw. */
   if (tess)
      gfx_state_set_dirty(cmdbuf, TES_PUSH_UNIFORMS);
   else
      gfx_state_set_dirty(cmdbuf, GS_PUSH_UNIFORMS);

   /* Reserves the job indices of the whole chain, may start a new batch,
    * and prepares the descriptors and sysvals of all the stages. */
   if (!panvk_per_arch(jm_draw_prepare)(cmdbuf, &chain.draw))
      return;

   struct panvk_batch *batch = cmdbuf->cur_batch;
   const unsigned first_job = panvk_jm_last_job(batch);

   /* The chains of a batch run one after the other. */
   chain.last_job = batch->poly.last_job;

   /* The stages, in the order their jobs are queued. Each returns early if
    * the draw doesn't need it. Other features add their stages here, see the
    * slots in jm/panvk_cmd_poly.h. */
   typedef VkResult (*poly_stage)(struct panvk_cmd_buffer *,
                                  struct panvk_jm_poly_chain *);
   static const poly_stage gs_stages[] = {
      poly_stage_heap_init,
      poly_stage_draw_count,
      poly_stage_unroll_restart,
      poly_stage_vs_params,
      poly_stage_setup_indirect,
      poly_stage_sw_vs,
      poly_stage_pre_gs,
      poly_stage_gs_main,
      poly_stage_xfb,
      poly_stage_query_counters,
   };

   /* The stages of a tessellated draw, see jm/panvk_cmd_tess.h. */
   static const poly_stage tess_stages[] = {
      poly_stage_heap_init,
      poly_stage_draw_count,
      poly_stage_vs_params,
      panvk_per_arch(jm_tess_stage_setup_indirect),
      poly_stage_sw_vs,
      panvk_per_arch(jm_tess_stage_tcs),
      panvk_per_arch(jm_tess_stage_tessellate),
   };

   const poly_stage *stages = tess ? tess_stages : gs_stages;
   const unsigned stage_count =
      tess ? ARRAY_SIZE(tess_stages) : ARRAY_SIZE(gs_stages);

   for (unsigned i = 0; i < stage_count; i++) {
      result = stages[i](cmdbuf, &chain);
      if (result != VK_SUCCESS) {
         /* Out of memory. The jobs that are queued already are harmless:
          * nothing draws from what they write. If the setup stage is among
          * them, the jobs it patches that didn't get queued are only memory
          * it writes to. */
         vk_command_buffer_set_error(&cmdbuf->vk, result);
         batch->poly.last_job = chain.last_job;
         return;
      }
   }

   /* What jm_draw_prepare() reserved for the stages: their jobs, and the
    * predicate patchers that may come with them. */
   assert(panvk_jm_last_job(batch) - first_job <=
          panvk_jm_job_slots(PANVK_JM_POLY_MAX_PRE_RASTER_JOBS +
                             panvk_jm_predicate_patcher_count(
                                cmdbuf, PANVK_JM_POLY_MAX_PRE_RASTER_JOBS)));
   batch->poly.last_job = chain.last_job;

   result = tess ? panvk_per_arch(jm_tess_stage_draws)(cmdbuf, &chain)
                 : poly_stage_draw(cmdbuf, &chain);
   if (result != VK_SUCCESS)
      return;

   panvk_per_arch(jm_draw_finish)(cmdbuf, &chain.draw);

   /* Bound what a batch takes from the heap (it doesn't grow, and a kernel
    * that runs out of it aborts), like the Bifrost indirect draws do. The
    * next batch starts with an empty heap. */
   if (batch->poly.heap_draws >= PANVK_JM_POLY_MAX_HEAP_DRAWS_PER_BATCH) {
      panvk_per_arch(cmd_close_batch)(cmdbuf);
      panvk_per_arch(cmd_open_batch)(cmdbuf);
      cmdbuf->state.uses_poly_heap = false;
   }
}
