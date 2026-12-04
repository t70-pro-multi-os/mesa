/*
 * Copyright © 2026 lexia lim
 *
 * Derived from src/asahi/vulkan/hk_cmd_draw.c (hk_upload_tess_params(),
 * hk_launch_tess(), hk_launch_gs_prerast()), which is:
 * Copyright 2024 Valve Corporation
 * Copyright 2024 Alyssa Rosenzweig
 * Copyright 2022-2023 Collabora Ltd. and Red Hat Inc.
 *
 * SPDX-License-Identifier: MIT
 */

/*
 * Tessellation for Valhall GPUs with a Job Manager frontend (v9), through
 * src/poly. The design and the job chain are described in
 * jm/panvk_cmd_tess.h, the chain these stages plug in in
 * jm/panvk_cmd_poly.h.
 */

#include "genxml/gen_macros.h"

#include "bifrost/bifrost_compile.h"

#include "panvk_cmd_alloc.h"
#include "panvk_cmd_buffer.h"
#include "panvk_cmd_draw.h"
#include "panvk_cmd_jobs.h"
#include "panvk_cmd_poly.h"
#include "panvk_cmd_precomp.h"
#include "panvk_cmd_tess.h"
#include "panvk_device.h"
#include "panvk_physical_device.h"
#include "panvk_precomp_cache.h"
#include "panvk_priv_bo.h"
#include "panvk_shader.h"

#include "pan_desc.h"
#include "pan_encoder.h"
#include "pan_jc.h"
#include "pan_shader.h"

#include "poly/geometry.h"
#include "poly/tessellator.h"

static_assert((uint64_t)POLY_TES_MAX_PATCHES_PER_DRAW *
                    POLY_TES_PATCH_ID_STRIDE == (1ull << 32),
              "the vertex IDs of the patches of a generated draw fill 32 bits");

bool
panvk_per_arch(jm_tess_flips_front_face)(const struct panvk_cmd_buffer *cmdbuf)
{
   const struct panvk_shader *tcs = cmdbuf->state.gfx.tcs.shader;
   const struct panvk_shader *tes = cmdbuf->state.gfx.tes.shader;
   const struct vk_dynamic_graphics_state *dyns =
      &cmdbuf->vk.dynamic_graphics_state;

   if (!tcs || !tes || cmdbuf->state.gfx.gs.shader)
      return false;

   return panvk_shader_merged_tess_info(tcs, tes).ccw ^
          (dyns->ts.domain_origin == VK_TESSELLATION_DOMAIN_ORIGIN_LOWER_LEFT);
}

bool
panvk_per_arch(jm_tess_chain_init)(struct panvk_cmd_buffer *cmdbuf,
                                   struct panvk_jm_poly_chain *chain)
{
   const struct panvk_shader *tcs = cmdbuf->state.gfx.tcs.shader;
   const struct panvk_shader *tes = cmdbuf->state.gfx.tes.shader;
   const struct vk_dynamic_graphics_state *dyns =
      &cmdbuf->vk.dynamic_graphics_state;
   const struct panvk_draw_info *api = &chain->api;

   /* A pipeline has both tessellation stages or none, and only draws patch
    * lists if it has them. */
   assert(tcs && tes && api->prim == MESA_PRIM_PATCHES);

   chain->tess = (struct panvk_jm_tess_chain){
      .tcs = tcs,
      .info = panvk_shader_merged_tess_info(tcs, tes),
      .patch_size = dyns->ts.patch_control_points,
   };

   assert(chain->tess.patch_size > 0);
   assert(chain->tess.info.mode != TESS_PRIMITIVE_UNSPECIFIED);

   /* A direct draw without a whole patch draws nothing. */
   if (!chain->gpu_params &&
       (api->vertex.count < chain->tess.patch_size ||
        api->instance.count == 0))
      return false;

   return true;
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

/* How many draws the tessellator of a chain may generate: each takes a
 * helper and a job per layer and viewport, and with a geometry shader the
 * jobs of its stages, any of which may come with a predicate patcher. All of
 * them have to fit in the job chain of a batch along with the stages in
 * front of them, so they get half of it. */
static uint32_t
tess_max_draws(const struct panvk_cmd_buffer *cmdbuf,
               const struct panvk_jm_poly_chain *chain)
{
   const struct vk_dynamic_graphics_state *dyns =
      &cmdbuf->vk.dynamic_graphics_state;
   const uint32_t jobs_per_draw =
      MAX2(cmdbuf->state.gfx.render.layer_count, 1) *
      MAX2(dyns->vp.viewport_count, 1);
   const uint32_t per_draw =
      1 + jobs_per_draw + (chain->gs ? PANVK_JM_TESS_GS_JOBS_PER_DRAW : 0);

   return MAX2(panvk_jm_max_job_group() / (4 * per_draw), 1);
}

/* The parameters of the geometry shader stages behind the tessellator, one
 * set for each generated draw: the vertex parameters of the evaluation
 * shader, which runs in the place of the vertex shader there, and the
 * geometry parameters. The setup kernel of each draw completes its own. */
static VkResult
tess_prepare_gs_params(struct panvk_cmd_buffer *cmdbuf,
                       struct panvk_jm_poly_chain *chain)
{
   const struct panvk_shader_variant *tes =
      panvk_sw_tes_variant(cmdbuf->state.gfx.tes.shader);
   struct panvk_jm_tess_chain *tess = &chain->tess;
   const uint32_t wg_size[3] = {1, 1, 1};

   /* The evaluation shader reads its indices through the tessellation
    * parameters: there is no index buffer here. */
   struct poly_vertex_params vp;
   poly_vertex_params_init(&vp, tes->info.outputs_written, wg_size);

   struct poly_geometry_params *gp = &cmdbuf->state.gfx.poly.gp;
   VkResult result = panvk_per_arch(jm_poly_init_gs_params)(
      cmdbuf, chain, panvk_tess_output_prim(&tess->info), true, gp);
   if (result != VK_SUCCESS)
      return result;

   const struct pan_ptr vp_mem = panvk_cmd_alloc_dev_mem(
      cmdbuf, desc, tess->draw_count * sizeof(vp), 8);
   const struct pan_ptr gp_mem = panvk_cmd_alloc_dev_mem(
      cmdbuf, desc, tess->draw_count * sizeof(*gp), 8);
   if (!vp_mem.gpu || !gp_mem.gpu)
      return VK_ERROR_OUT_OF_DEVICE_MEMORY;

   for (uint32_t i = 0; i < tess->draw_count; i++) {
      memcpy((uint8_t *)vp_mem.cpu + (i * sizeof(vp)), &vp, sizeof(vp));
      memcpy((uint8_t *)gp_mem.cpu + (i * sizeof(*gp)), gp, sizeof(*gp));
   }

   tess->gs_vertex_params = vp_mem.gpu;
   tess->gs_geometry_params = gp_mem.gpu;

   /* What jm_draw_prepare() puts in the sysvals: the first set, for the
    * hardware vertex stage to have its FAUs laid out. Each draw selects its
    * own, see tess_select_draw(). */
   cmdbuf->state.gfx.poly.gp_addr = gp_mem.gpu;
   return VK_SUCCESS;
}

VkResult
panvk_per_arch(jm_tess_prepare_params)(struct panvk_cmd_buffer *cmdbuf,
                                       struct panvk_jm_poly_chain *chain)
{
   struct panvk_device *dev = to_panvk_device(cmdbuf->vk.base.device);
   const struct vk_dynamic_graphics_state *dyns =
      &cmdbuf->vk.dynamic_graphics_state;
   const struct panvk_draw_info *api = &chain->api;
   const struct panvk_shader_variant *vs = chain->sw_vs;
   struct panvk_jm_tess_chain *tess = &chain->tess;
   const struct panvk_shader_tess_info *tcs_info = &tess->tcs->tess_info;
   const uint32_t max_draws = tess_max_draws(cmdbuf, chain);
   const uint32_t vs_out_size =
      util_bitcount64(vs->info.outputs_written) * 16;

   /* The vertex shader is dispatched with 1x1x1 workgroups, like in front
    * of a geometry shader. */
   const uint32_t wg_size[3] = {1, 1, 1};

   struct poly_vertex_params *vp = &cmdbuf->state.gfx.poly.vp;
   poly_vertex_params_init(vp, vs->info.outputs_written, wg_size);
   vp->index_size_B = api->index.index_size;

   struct poly_tess_params *tp = &cmdbuf->state.gfx.poly.tp;
   *tp = (struct poly_tess_params){
      .heap = panvk_priv_mem_dev_addr(dev->poly_heap.state),

      /* poly_tess_params::coord_allocs holds offsets in the heap. */
      .patch_coord_buffer = dev->poly_heap.buffer->addr.dev,

      .tcs_per_vertex_outputs = tcs_info->tcs_per_vertex_outputs,
      .input_patch_size = tess->patch_size,
      .output_patch_size = tcs_info->tcs_output_patch_size,
      .tcs_patch_constants = tcs_info->tcs_nr_patch_outputs,
      .tcs_stride_el = tcs_info->tcs_output_stride / 4,
      .partitioning = tess_partitioning(tess->info.spacing),
      .points_mode = tess->info.points,
      .isolines = tess->info.mode == TESS_PRIMITIVE_ISOLINES,
   };

   /* A geometry shader is fed triangles with the winding the application
    * asked for: the evaluation shader swaps two vertices of each when the
    * tessellator has it the other way around. Without one, the rasterizer
    * is told instead, see jm_tess_flips_front_face(). */
   if (chain->gs &&
       panvk_tess_output_prim(&tess->info) == MESA_PRIM_TRIANGLES) {
      tp->ccw = tess->info.ccw ^ (dyns->ts.domain_origin ==
                                  VK_TESSELLATION_DOMAIN_ORIGIN_LOWER_LEFT);
   }

   if (!chain->gpu_params) {
      /* Vertices that don't make a whole patch are dropped. */
      const uint32_t in_patches = api->vertex.count / tess->patch_size;
      const uint32_t vertex_count = in_patches * tess->patch_size;
      const uint64_t unrolled_patches =
         (uint64_t)in_patches * api->instance.count;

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

      poly_vertex_params_set_draw(vp, vertex_count, api->instance.count);

      const uint64_t vb_size =
         (uint64_t)vertex_count * api->instance.count * vs_out_size;

      /* The outputs of the control shader, then for each patch where its
       * domain points are and how many indices it has. */
      const uint64_t tcs_out_size =
         unrolled_patches * tcs_info->tcs_output_stride;
      const uint64_t patch_arrays_size =
         unrolled_patches * 2 * sizeof(uint32_t);
      const uint64_t draw_count =
         DIV_ROUND_UP(unrolled_patches, POLY_TES_MAX_PATCHES_PER_DRAW);

      /* The kernels and the shaders compute offsets in these buffers with
       * 32 bits, and the draws have to fit in a job chain. */
      if (vb_size > UINT32_MAX ||
          tcs_out_size + patch_arrays_size > UINT32_MAX ||
          draw_count > max_draws)
         return VK_ERROR_OUT_OF_DEVICE_MEMORY;

      /* Allocate if there are any outputs, or use the null sink to trap
       * reads if there aren't. Those reads are undefined but should not
       * fault. */
      const struct pan_ptr vb =
         panvk_cmd_alloc_dev_mem(cmdbuf, varying, vb_size, 16);
      if (vb_size && !vb.gpu)
         return VK_ERROR_OUT_OF_DEVICE_MEMORY;

      vp->output_buffer = vb_size ? vb.gpu : PAN_SHADER_OOB_ADDRESS;

      const struct pan_ptr blob = panvk_cmd_alloc_dev_mem(
         cmdbuf, varying, tcs_out_size + patch_arrays_size, 16);
      if (!blob.gpu)
         return VK_ERROR_OUT_OF_DEVICE_MEMORY;

      tp->tcs_buffer = blob.gpu;
      tp->coord_allocs = blob.gpu + tcs_out_size;
      tp->counts = tp->coord_allocs + (unrolled_patches * sizeof(uint32_t));
      tp->patches_per_instance = in_patches;
      tp->nr_patches = unrolled_patches;

      tess->draw_count = draw_count;
   } else {
      /* The setup kernel takes what the stages need for each patch from the
       * heap, and drops the draw if that doesn't fit: no more patches than
       * this get tessellated. */
      const uint64_t patch_size_B =
         tcs_info->tcs_output_stride + (2 * sizeof(uint32_t)) +
         ((uint64_t)tess->patch_size * vs_out_size);
      const uint64_t max_patches =
         pan_kmod_bo_size(dev->poly_heap.buffer->bo) / patch_size_B;

      tess->draw_count = CLAMP(
         DIV_ROUND_UP(max_patches, POLY_TES_MAX_PATCHES_PER_DRAW), 1,
         max_draws);
   }

   /* The draws the prefix sum kernel writes for the rasterizer or for the
    * geometry shader stages, VkDrawIndexedIndirectCommand. */
   const struct pan_ptr out_draws = panvk_cmd_alloc_dev_mem(
      cmdbuf, desc, tess->draw_count * sizeof(VkDrawIndexedIndirectCommand),
      4);
   if (!out_draws.gpu)
      return VK_ERROR_OUT_OF_DEVICE_MEMORY;

   tess->out_draws = out_draws.gpu;
   tp->out_draws = out_draws.gpu;

   const struct pan_ptr vp_mem =
      panvk_cmd_upload_dev_mem(cmdbuf, desc, vp, sizeof(*vp), 8);
   if (!vp_mem.gpu)
      return VK_ERROR_OUT_OF_DEVICE_MEMORY;

   cmdbuf->state.gfx.poly.vp_addr = vp_mem.gpu;

   /* The parameters of each draw. The tessellator works from the first
    * element, which the prefix sum kernel copies to the others. */
   const struct pan_ptr tp_mem = panvk_cmd_alloc_dev_mem(
      cmdbuf, desc, tess->draw_count * sizeof(*tp), 8);
   if (!tp_mem.gpu)
      return VK_ERROR_OUT_OF_DEVICE_MEMORY;

   memset(tp_mem.cpu, 0, tess->draw_count * sizeof(*tp));
   memcpy(tp_mem.cpu, tp, sizeof(*tp));

   tess->tess_params = tp_mem.gpu;
   cmdbuf->state.gfx.poly.tp_addr = tp_mem.gpu;

   chain->draw.max_emits = tess->draw_count;

   if (chain->gs) {
      chain->draw.extra_jobs +=
         tess->draw_count * PANVK_JM_TESS_GS_JOBS_PER_DRAW;

      return tess_prepare_gs_params(cmdbuf, chain);
   }

   return VK_SUCCESS;
}

void
panvk_per_arch(jm_tess_init_raster_draw)(struct panvk_cmd_buffer *cmdbuf,
                                         struct panvk_jm_poly_chain *chain)
{
   struct panvk_device *dev = to_panvk_device(cmdbuf->vk.base.device);
   const struct panvk_jm_tess_chain *tess = &chain->tess;

   if (chain->gs) {
      /* The geometry shader stages behind the tessellator are sized by the
       * GPU, whatever the draw of the application is. */
      const bool gpu_params = chain->gpu_params;

      chain->gpu_params = true;
      panvk_per_arch(jm_poly_init_gs_raster_draw)(cmdbuf, chain);
      chain->gpu_params = gpu_params;
      return;
   }

   chain->draw.info = (struct panvk_draw_info){
      .prim = panvk_tess_output_prim(&tess->info),

      /* VkDrawIndexedIndirectCommand::firstIndex is an offset in the heap,
       * see panlib_tess_prefix_sum. */
      .index.index_size = sizeof(uint32_t),
      .index.buffer_dev_addr = dev->poly_heap.buffer->addr.dev,
      .index.buffer_size = pan_kmod_bo_size(dev->poly_heap.buffer->bo),

      /* The counts come from the GPU, see struct panvk_jm_draw. */
      .vertex.count = 1,
      .instance.count = 1,
      .indirect.buffer_dev_addr = tess->out_draws,
      .indirect.draw_count = 1,
   };
}

VkResult
panvk_per_arch(jm_tess_reset_heap)(struct panvk_cmd_buffer *cmdbuf,
                                   struct panvk_jm_poly_chain *chain)
{
   struct panvk_device *dev = to_panvk_device(cmdbuf->vk.base.device);
   struct panvk_batch *batch = cmdbuf->cur_batch;

   struct pan_ptr job = panvk_cmd_alloc_desc(cmdbuf, WRITE_VALUE_JOB);
   if (!job.gpu)
      return VK_ERROR_OUT_OF_DEVICE_MEMORY;

   pan_section_pack(job.cpu, WRITE_VALUE_JOB, PAYLOAD, payload) {
      payload.type = MALI_WRITE_VALUE_TYPE_IMMEDIATE_32;
      payload.address = panvk_priv_mem_dev_addr(dev->poly_heap.state) +
                        offsetof(struct poly_heap, bottom);
      payload.immediate_value = 0;
   }

   /* What is in the heap is for the draws queued so far, the last of which
    * waits for all the others (rule 3 of jm/panvk_cmd_jobs.h), and the chain
    * in front of this one may still be writing to it. The reset runs whether
    * the draw is predicated or not: it only touches memory the chains
    * own. */
   chain->last_job =
      panvk_jm_add_job(batch, MALI_JOB_TYPE_WRITE_VALUE, 0,
                       batch->vtc_jc.tiler_dep, chain->last_job, &job);

   /* A tessellated draw leaves the heap for the next chain to reset. */
   batch->poly.heap_ready = true;
   batch->poly.heap_draws = 1;
   batch->poly.heap_tess = chain->tess.tcs != NULL;
   cmdbuf->state.uses_poly_heap = true;
   return VK_SUCCESS;
}

/* Allocate and fill the COMPUTE job of a precompiled kernel of the chain,
 * without queueing it (see panvk_per_arch(jm_prepare_gfx_cs)() for why). The
 * job runs wg_count workgroups, or as many as the setup stage writes in it
 * if gpu_wg_count is set. */
static VkResult
tess_prepare_kernel_job(struct panvk_cmd_buffer *cmdbuf,
                        enum libpan_shaders_program program, const void *args,
                        size_t args_size, struct pan_compute_dim wg_count,
                        bool gpu_wg_count, struct pan_ptr *job)
{
   struct panvk_device *dev = to_panvk_device(cmdbuf->vk.base.device);
   const struct panvk_shader_variant *shader =
      panvk_per_arch(precomp_cache_get)(dev->precomp_cache, program);

   if (!shader)
      return VK_ERROR_OUT_OF_DEVICE_MEMORY;

   /* A kernel whose size comes from the GPU is not told how many workgroups
    * there are, so it can't be one that asks. */
   assert(!gpu_wg_count || !shader->info.cs.precomp_num_workgroups_mask);

   /* Precompiled kernels take their arguments through FAUs only, behind
    * the kernel sysvals. */
   const size_t faus_size = BIFROST_PRECOMPILED_KERNEL_SYSVALS_SIZE + args_size;
   const struct pan_ptr faus =
      panvk_cmd_alloc_dev_mem(cmdbuf, desc, faus_size, 16);
   if (!faus.gpu)
      return VK_ERROR_OUT_OF_DEVICE_MEMORY;

   struct bifrost_precompiled_kernel_sysvals sysvals = {
      .num_workgroups.x = gpu_wg_count ? 0 : wg_count.x,
      .num_workgroups.y = gpu_wg_count ? 0 : wg_count.y,
      .num_workgroups.z = gpu_wg_count ? 0 : wg_count.z,
      .printf_buffer_address = dev->printf.bo->addr.dev,
   };

   bifrost_precompiled_kernel_prepare_push_uniforms(faus.cpu, args, args_size,
                                                    &sysvals);

   const uint64_t tsd = panvk_per_arch(cmd_dispatch_prepare_tls)(
      cmdbuf, shader, &wg_count, gpu_wg_count);
   if (!tsd)
      return VK_ERROR_OUT_OF_DEVICE_MEMORY;

   *job = panvk_cmd_alloc_desc(cmdbuf, COMPUTE_JOB);
   if (!job->gpu)
      return VK_ERROR_OUT_OF_DEVICE_MEMORY;

   const struct panvk_jm_compute_job_info job_info = {
      .shader = shader,
      .wg_count = wg_count,
      .gpu_wg_count = gpu_wg_count,
      .tsd = tsd,
      .fau = faus.gpu,
      .fau_count = DIV_ROUND_UP(faus_size, 8),
   };

   panvk_jm_fill_compute_job(to_panvk_physical_device(dev->vk.physical),
                             &job_info, job->cpu);
   return VK_SUCCESS;
}

/* The COMPUTE job of the tessellation control shader: one workgroup per
 * patch and instance, whose threads are the vertices of the output patch. */
static VkResult
tess_prepare_tcs_job(struct panvk_cmd_buffer *cmdbuf,
                     struct panvk_jm_poly_chain *chain)
{
   const struct poly_tess_params *tp = &cmdbuf->state.gfx.poly.tp;
   const struct poly_vertex_params *vp = &cmdbuf->state.gfx.poly.vp;

   const struct panvk_jm_gfx_cs_info info = {
      .cs = panvk_shader_only_variant(chain->tess.tcs),
      .desc = &cmdbuf->state.gfx.tcs.desc,
      .wg_count = {tp->patches_per_instance, vp->grid[1], 1},
      .gpu_wg_count = chain->gpu_params,
   };

   return panvk_per_arch(jm_prepare_gfx_cs)(cmdbuf, &info,
                                            &chain->tess.tcs_job);
}

/* The COMPUTE jobs of the tessellator: the counting pass, the prefix sum and
 * the pass that writes the domain points and the indices. */
static VkResult
tess_prepare_tessellator_jobs(struct panvk_cmd_buffer *cmdbuf,
                              struct panvk_jm_poly_chain *chain)
{
   const struct poly_tess_params *tp = &cmdbuf->state.gfx.poly.tp;
   struct panvk_jm_tess_chain *tess = &chain->tess;
   const struct pan_compute_dim per_patch = {tp->nr_patches, 1, 1};
   const struct pan_compute_dim once = {1, 1, 1};
   enum libpan_shaders_program count_program, tess_program;
   VkResult result;

   /* The kernels of the three domains take the same arguments. */
   switch (tess->info.mode) {
   case TESS_PRIMITIVE_ISOLINES:
      count_program = PANLIB_TESS_ISOLINE(POLY_TESS_MODE_COUNT);
      tess_program = PANLIB_TESS_ISOLINE(POLY_TESS_MODE_WITH_COUNTS);
      break;
   case TESS_PRIMITIVE_TRIANGLES:
      count_program = PANLIB_TESS_TRI(POLY_TESS_MODE_COUNT);
      tess_program = PANLIB_TESS_TRI(POLY_TESS_MODE_WITH_COUNTS);
      break;
   case TESS_PRIMITIVE_QUADS:
      count_program = PANLIB_TESS_QUAD(POLY_TESS_MODE_COUNT);
      tess_program = PANLIB_TESS_QUAD(POLY_TESS_MODE_WITH_COUNTS);
      break;
   default:
      UNREACHABLE("Tessellation domain is specified by one of the shaders");
   }

   const struct panlib_tess_quad_args tess_args = {.p = tess->tess_params};
   static_assert(sizeof(struct panlib_tess_isoline_args) == sizeof(tess_args),
                 "the tessellator kernels take the same arguments");
   static_assert(sizeof(struct panlib_tess_tri_args) == sizeof(tess_args),
                 "the tessellator kernels take the same arguments");

   result =
      tess_prepare_kernel_job(cmdbuf, count_program, &tess_args,
                              sizeof(tess_args), per_patch, chain->gpu_params,
                              &tess->count_job);
   if (result != VK_SUCCESS)
      return result;

   const struct panlib_tess_prefix_sum_args sum_args = {
      .p = tess->tess_params,
      .nr_draws = tess->draw_count,
   };

   result = tess_prepare_kernel_job(cmdbuf, PANLIB_TESS_PREFIX_SUM, &sum_args,
                                    sizeof(sum_args), once, false,
                                    &tess->prefix_sum_job);
   if (result != VK_SUCCESS)
      return result;

   return tess_prepare_kernel_job(cmdbuf, tess_program, &tess_args,
                                  sizeof(tess_args), per_patch,
                                  chain->gpu_params, &tess->tess_job);
}

VkResult
panvk_per_arch(jm_tess_stage_setup_indirect)(struct panvk_cmd_buffer *cmdbuf,
                                             struct panvk_jm_poly_chain *chain)
{
   const struct panvk_draw_info *ia = &chain->ia;
   struct panvk_jm_tess_chain *tess = &chain->tess;
   VkResult result;

   if (!chain->gpu_params)
      return VK_SUCCESS;

   assert(ia->indirect.buffer_dev_addr && chain->uses_heap);

   /* The jobs the kernel completes are prepared here, for it to have their
    * address, and queued by their own stages. */
   result = panvk_per_arch(jm_poly_prepare_sw_vs_job)(cmdbuf, chain);
   if (result != VK_SUCCESS)
      return result;

   result = tess_prepare_tcs_job(cmdbuf, chain);
   if (result != VK_SUCCESS)
      return result;

   result = tess_prepare_tessellator_jobs(cmdbuf, chain);
   if (result != VK_SUCCESS)
      return result;

   const struct panvk_jm_predicate pred = panvk_jm_cmd_predicate(cmdbuf);
   struct panlib_tess_setup_indirect_jm_args setup = {
      .p = tess->tess_params,
      .vp = cmdbuf->state.gfx.poly.vp_addr,
      .draw = ia->indirect.buffer_dev_addr,
      .vs_outputs = chain->sw_vs->info.outputs_written,
      .nr_draws = tess->draw_count,
      .vs_job = chain->vs_job.gpu,
      .tcs_job = tess->tcs_job.gpu,
      .count_job = tess->count_job.gpu,
      .prefix_sum_job = tess->prefix_sum_job.gpu,
      .tess_job = tess->tess_job.gpu,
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
   chain->patched_jobs_left = (chain->vs_job.gpu ? 1 : 0) + 4;

   struct panvk_precomp_ctx ctx = panvk_per_arch(precomp_cs)(cmdbuf);
   panlib_tess_setup_indirect_jm_struct(&ctx,
                                        panvk_jm_poly_kernel_grid(chain, 1),
                                        panvk_jm_poly_kernel_barrier(chain),
                                        setup);
   panvk_jm_poly_job_queued(cmdbuf, chain);
   chain->setup_job = chain->last_job;

   return VK_SUCCESS;
}

VkResult
panvk_per_arch(jm_tess_stage_tcs)(struct panvk_cmd_buffer *cmdbuf,
                                  struct panvk_jm_poly_chain *chain)
{
   if (!chain->gpu_params) {
      VkResult result = tess_prepare_tcs_job(cmdbuf, chain);
      if (result != VK_SUCCESS)
         return result;
   }

   panvk_jm_poly_add_compute_job(cmdbuf, chain, &chain->tess.tcs_job,
                                 chain->gpu_params);
   return VK_SUCCESS;
}

VkResult
panvk_per_arch(jm_tess_stage_tessellate)(struct panvk_cmd_buffer *cmdbuf,
                                         struct panvk_jm_poly_chain *chain)
{
   struct panvk_jm_tess_chain *tess = &chain->tess;

   if (!chain->gpu_params) {
      VkResult result = tess_prepare_tessellator_jobs(cmdbuf, chain);
      if (result != VK_SUCCESS)
         return result;
   }

   panvk_jm_poly_add_compute_job(cmdbuf, chain, &tess->count_job,
                                 chain->gpu_params);
   panvk_jm_poly_add_compute_job(cmdbuf, chain, &tess->prefix_sum_job,
                                 chain->gpu_params);
   panvk_jm_poly_add_compute_job(cmdbuf, chain, &tess->tess_job,
                                 chain->gpu_params);
   return VK_SUCCESS;
}

VkResult
panvk_per_arch(jm_tess_stage_count_prims)(struct panvk_cmd_buffer *cmdbuf,
                                          struct panvk_jm_poly_chain *chain)
{
   const struct panvk_jm_query_state *queries = &cmdbuf->state.queries;
   const struct panvk_jm_tess_chain *tess = &chain->tess;

   /* Behind a geometry shader, the pre-GS kernel counts what that stage
    * emits for each generated draw. */
   if (chain->gs)
      return VK_SUCCESS;

   /* Without a geometry shader, the primitives of vertex stream 0 are those
    * the tessellator generates, the other streams get none, and all of them
    * reach the clipper. */
   const struct panvk_query_counter *counters[] = {
      &queries->prims_generated[0],
      &queries->stats[util_logbase2(
         VK_QUERY_PIPELINE_STATISTIC_CLIPPING_INVOCATIONS_BIT)],
      &queries->stats[util_logbase2(
         VK_QUERY_PIPELINE_STATISTIC_CLIPPING_PRIMITIVES_BIT)],
   };

   if (!panvk_query_counter_active(counters[0]) &&
       !panvk_query_counter_active(counters[1]) &&
       !panvk_query_counter_active(counters[2]))
      return VK_SUCCESS;

   /* The jobs of the setup stage are all queued: nothing is fetched early
    * past this one. */
   assert(chain->patched_jobs_left == 0);

   const struct panvk_jm_predicate pred = panvk_jm_cmd_predicate(cmdbuf);
   const struct panlib_tess_count_prims_args args = {
      .draws = tess->out_draws,
      .nr_draws = tess->draw_count,
      .verts_per_prim =
         mesa_vertices_per_prim(panvk_tess_output_prim(&tess->info)),
      .prims_generated = counters[0]->gpu_report,
      .clipping_invocations = counters[1]->gpu_report,
      .clipping_primitives = counters[2]->gpu_report,
      .pred_addr = pred.addr,
      .pred_inverted = pred.inverted,
   };

   /* The kernel waits for the tessellator like the other jobs of the chain.
    * The job barrier keeps it apart from the other jobs that add to the
    * reports. */
   struct panvk_precomp_ctx ctx = panvk_per_arch(precomp_cs)(cmdbuf);
   panlib_tess_count_prims_struct(&ctx, panvk_jm_poly_kernel_grid(chain, 1),
                                  PANLIB_BARRIER_JM_BARRIER, args);
   panvk_jm_poly_job_queued(cmdbuf, chain);

   return VK_SUCCESS;
}

/* Point the shaders that are prepared from now on to the parameters of
 * generated draw i: the hardware vertex stage of the draw, and with a
 * geometry shader the compute jobs of its stages, whose vertex parameters are
 * those of the evaluation shader. The FAUs of all of them are made when their
 * job is. */
static void
tess_select_draw(struct panvk_cmd_buffer *cmdbuf,
                 const struct panvk_jm_poly_chain *chain, uint32_t i)
{
   const struct panvk_jm_tess_chain *tess = &chain->tess;
   struct panvk_cmd_graphics_state *gfx = &cmdbuf->state.gfx;

   gfx->poly.tp_addr =
      tess->tess_params + ((uint64_t)i * sizeof(struct poly_tess_params));
   gfx->sysvals.poly.tess_params = gfx->poly.tp_addr;

   if (chain->gs) {
      gfx->poly.vp_addr = tess->gs_vertex_params +
                          ((uint64_t)i * sizeof(struct poly_vertex_params));
      gfx->poly.gp_addr = tess->gs_geometry_params +
                          ((uint64_t)i * sizeof(struct poly_geometry_params));
      gfx->sysvals.poly.vertex_params = gfx->poly.vp_addr;
      gfx->sysvals.poly.geometry_params = gfx->poly.gp_addr;

      gfx_state_set_dirty(cmdbuf, GS_PUSH_UNIFORMS);
   } else {
      gfx_state_set_dirty(cmdbuf, TES_PUSH_UNIFORMS);
   }
}

/* The geometry shader stages of generated draw i, whose parameters are
 * selected: the setup kernel sizes them from the draw the prefix sum kernel
 * wrote, then the evaluation shader runs for each of its indices, and the
 * geometry shader for each of its primitives. Leaves the draw of the
 * rasterization variant in chain->draw.info. */
static VkResult
tess_stage_gs(struct panvk_cmd_buffer *cmdbuf,
              struct panvk_jm_poly_chain *chain, uint32_t i)
{
   struct panvk_device *dev = to_panvk_device(cmdbuf->vk.base.device);
   const struct panvk_jm_tess_chain *tess = &chain->tess;
   const struct poly_gs_info *gsi = &chain->gs->gs_info;
   const uint64_t draw =
      tess->out_draws + ((uint64_t)i * sizeof(VkDrawIndexedIndirectCommand));
   VkResult result;

   assert(chain->patched_jobs_left == 0);

   /* From here on the chain is the one of an indirect draw with a geometry
    * shader, whose vertex shader is the evaluation shader. */
   chain->gpu_params = true;
   chain->sw_vs = panvk_sw_tes_variant(cmdbuf->state.gfx.tes.shader);
   chain->sw_vs_desc = &cmdbuf->state.gfx.tes.desc;
   chain->sw_vs_faus = 0;

   result = panvk_per_arch(jm_poly_prepare_sw_vs_job)(cmdbuf, chain);
   if (result != VK_SUCCESS)
      return result;

   result = panvk_per_arch(jm_poly_prepare_gs_jobs)(cmdbuf, chain);
   if (result != VK_SUCCESS)
      return result;

   const struct panvk_jm_predicate pred = panvk_jm_cmd_predicate(cmdbuf);
   const struct panlib_tess_gs_setup_jm_args setup = {
      .vp = cmdbuf->state.gfx.poly.vp_addr,
      .gp = cmdbuf->state.gfx.poly.gp_addr,
      .heap = panvk_priv_mem_dev_addr(dev->poly_heap.state),
      .draw = draw,
      .vs_outputs = chain->sw_vs->info.outputs_written,
      .prim = panvk_tess_output_prim(&tess->info),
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

   chain->patched_jobs_left =
      (chain->vs_job.gpu ? 1 : 0) + (chain->gs_job.gpu ? 1 : 0) +
      (chain->count_job.gpu ? 1 : 0) + (chain->pre_gs_job.gpu ? 1 : 0) +
      (chain->xfb_job.gpu ? 1 : 0);

   struct panvk_precomp_ctx ctx = panvk_per_arch(precomp_cs)(cmdbuf);
   panlib_tess_gs_setup_jm_struct(&ctx, panvk_jm_poly_kernel_grid(chain, 1),
                                  panvk_jm_poly_kernel_barrier(chain), setup);
   panvk_jm_poly_job_queued(cmdbuf, chain);
   chain->setup_job = chain->last_job;

   result = panvk_per_arch(jm_poly_queue_gs_stages)(cmdbuf, chain);
   if (result != VK_SUCCESS)
      return result;

   panvk_per_arch(jm_poly_init_gs_raster_draw)(cmdbuf, chain);
   return VK_SUCCESS;
}

VkResult
panvk_per_arch(jm_tess_stage_draws)(struct panvk_cmd_buffer *cmdbuf,
                                    struct panvk_jm_poly_chain *chain)
{
   const struct panvk_jm_tess_chain *tess = &chain->tess;
   struct panvk_batch *batch = cmdbuf->cur_batch;
   VkResult result = VK_SUCCESS;

   /* Nothing may be left for the setup stage to patch: the draws have their
    * own patchers. */
   assert(chain->patched_jobs_left == 0);

   for (uint32_t i = 0; i < tess->draw_count && result == VK_SUCCESS; i++) {
      tess_select_draw(cmdbuf, chain, i);

      if (chain->gs) {
         ASSERTED const unsigned first_job = panvk_jm_last_job(batch);

         result = tess_stage_gs(cmdbuf, chain, i);
         if (result != VK_SUCCESS)
            break;

         /* What jm_tess_prepare_params() reserved for the stages. */
         assert(panvk_jm_last_job(batch) - first_job <=
                panvk_jm_job_slots(PANVK_JM_TESS_GS_JOBS_PER_DRAW));
      } else {
         chain->draw.info.indirect.buffer_dev_addr =
            tess->out_draws +
            ((uint64_t)i * sizeof(VkDrawIndexedIndirectCommand));
      }

      /* The draw waits for the last compute job of the chain, through its
       * helper. */
      chain->draw.indirect_dep = chain->last_job;

      result = panvk_per_arch(jm_draw_emit)(cmdbuf, &chain->draw);
   }

   if (result != VK_SUCCESS)
      vk_command_buffer_set_error(&cmdbuf->vk, result);

   /* Whatever uses the heap next starts by emptying it, behind these draws:
    * the last job the tiler was given waits for the chain. */
   batch->poly.last_job = MAX2(chain->last_job, batch->vtc_jc.tiler_dep);
   batch->poly.heap_ready = false;

   return result;
}
