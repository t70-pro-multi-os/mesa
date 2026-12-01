/*
 * Copyright © 2024 Collabora Ltd.
 * Copyright © 2026 lexia lim
 *
 * Derived from csf/panvk_vX_cmd_draw.c (launch_gfx_cs()).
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
