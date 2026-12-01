/*
 * Copyright © 2024 Collabora Ltd.
 * Copyright © 2026 lexia lim
 *
 * Derived from csf/panvk_vX_cmd_draw.c (launch_gfx_cs() and the
 * prepare_*_desc() helpers).
 *
 * SPDX-License-Identifier: MIT
 */

/*
 * Compute jobs of render batches for Valhall GPUs with a Job Manager frontend
 * (v9), see jm/panvk_cmd_poly.h.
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
   gfx_state_set_dirty(cmdbuf, DESC_STATE);
   return VK_SUCCESS;
}

static VkResult
prepare_poly_shader_desc(struct panvk_cmd_buffer *cmdbuf,
                         const struct panvk_shader *shader,
                         struct panvk_shader_desc_state *shader_desc_state)
{
   if (!shader) {
      memset(shader_desc_state, 0, sizeof(*shader_desc_state));
      return VK_SUCCESS;
   }

   VkResult result =
      prepare_poly_shader_driver_set(cmdbuf, shader, shader_desc_state);
   if (result != VK_SUCCESS)
      return result;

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
                                   &cmdbuf->state.gfx.gs.desc);
}

static VkResult
prepare_tcs_desc(struct panvk_cmd_buffer *cmdbuf)
{
   if (!gfx_state_dirty(cmdbuf, TCS) && !gfx_state_dirty(cmdbuf, DESC_STATE))
      return VK_SUCCESS;

   return prepare_poly_shader_desc(cmdbuf, cmdbuf->state.gfx.tcs.shader,
                                   &cmdbuf->state.gfx.tcs.desc);
}

static VkResult
prepare_tes_desc(struct panvk_cmd_buffer *cmdbuf)
{
   if (!gfx_state_dirty(cmdbuf, TES) && !gfx_state_dirty(cmdbuf, DESC_STATE))
      return VK_SUCCESS;

   return prepare_poly_shader_desc(cmdbuf, cmdbuf->state.gfx.tes.shader,
                                   &cmdbuf->state.gfx.tes.desc);
}

VkResult
panvk_per_arch(jm_poly_prepare_descs)(struct panvk_cmd_buffer *cmdbuf)
{
   VkResult result;

   /* Same order as the CSF backend. Tessellation shaders can't be bound
    * (the feature is off), their states are just kept zeroed. */
   result = prepare_tes_desc(cmdbuf);
   if (result != VK_SUCCESS)
      return result;

   result = prepare_tcs_desc(cmdbuf);
   if (result != VK_SUCCESS)
      return result;

   return prepare_gs_desc(cmdbuf);
}
