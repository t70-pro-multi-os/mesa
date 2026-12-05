/*
 * Copyright © 2024 Collabora Ltd.
 *
 * Derived from tu_cmd_buffer.c which is:
 * Copyright © 2016 Red Hat.
 * Copyright © 2016 Bas Nieuwenhuizen
 * Copyright © 2015 Intel Corporation
 *
 * SPDX-License-Identifier: MIT
 */

#include <stdint.h>
#include "genxml/gen_macros.h"

#include "panvk_buffer.h"
#include "panvk_cmd_alloc.h"
#include "panvk_cmd_buffer.h"
#include "panvk_cmd_desc_state.h"
#include "panvk_cmd_jobs.h"
#include "panvk_cmd_precomp.h"
#include "panvk_device.h"
#include "panvk_entrypoints.h"
#include "panvk_macros.h"
#include "panvk_meta.h"
#include "panvk_physical_device.h"

#include "pan_desc.h"
#include "pan_encoder.h"
#include "pan_jc.h"
#include "pan_props.h"

#include <vulkan/vulkan_core.h>

uint64_t
panvk_per_arch(cmd_dispatch_prepare_tls)(
   struct panvk_cmd_buffer *cmdbuf, const struct panvk_shader_variant *cs,
   const struct pan_compute_dim *dim, bool indirect)
{
   struct panvk_batch *batch = cmdbuf->cur_batch;

   assert(batch);

   struct panvk_physical_device *phys_dev =
      to_panvk_physical_device(cmdbuf->vk.base.device->physical);

   panvk_per_arch(cmd_alloc_tls_desc)(cmdbuf, false);

   batch->tlsinfo.tls.size = MAX2(cs->info.tls_size, batch->tlsinfo.tls.size);

   /* All the jobs of a batch share one local storage descriptor, and a batch
    * can hold several compute jobs: the precompiled kernel that patches an
    * indirect dispatch next to the dispatch itself, the dispatches recorded
    * between two barriers (Valhall, see cmd_dispatch()), or the compute jobs
    * of a render pass. Keep the largest workgroup storage any of them asked
    * for, both in size and in number of instances: a shader is fine with
    * more of either than it needs. */
   if (cs->info.wls_size) {
      unsigned core_id_range =
         pan_query_core_id_range(&phys_dev->kmod.dev->props);
      unsigned instances = pan_calc_wls_instances(
         &cs->cs.local_size, &phys_dev->kmod.dev->props, indirect ? NULL : dim);

      batch->tlsinfo.wls.size =
         MAX2(cs->info.wls_size, batch->tlsinfo.wls.size);
      batch->tlsinfo.wls.instances =
         MAX2(instances, batch->tlsinfo.wls.instances);
      batch->wls_total_size = pan_calc_total_wls_size(
         batch->tlsinfo.wls.size, batch->tlsinfo.wls.instances, core_id_range);
   }

   return batch->tls.gpu;
}

#if PAN_ARCH >= 9
/* Fill the driver-owned descriptor set of the compute shader: a dummy sampler
 * followed by the dynamic buffers. The layout is fixed by
 * panvk_vX_nir_lower_descriptors.c and mirrors what the CSF backend does. */
static VkResult
prepare_driver_set(struct panvk_cmd_buffer *cmdbuf)
{
   const struct panvk_shader_desc_info *cs_desc_info =
      &cmdbuf->state.compute.shader->desc_info;
   const struct panvk_descriptor_state *desc_state =
      &cmdbuf->state.compute.desc_state;
   struct panvk_shader_desc_state *cs_desc_state =
      &cmdbuf->state.compute.cs.desc;
   uint32_t desc_count = cs_desc_info->dyn_bufs.count + 1;
   struct pan_ptr driver_set = panvk_cmd_alloc_dev_mem(
      cmdbuf, desc, desc_count * PANVK_DESCRIPTOR_SIZE, PANVK_DESCRIPTOR_SIZE);
   struct panvk_opaque_desc *descs = driver_set.cpu;

   if (!driver_set.gpu)
      return VK_ERROR_OUT_OF_DEVICE_MEMORY;

   /* Dummy sampler always comes first. */
   pan_cast_and_pack(&descs[0], SAMPLER, cfg) {
      cfg.clamp_integer_array_indices = false;
   }

   panvk_per_arch(cmd_fill_dyn_bufs)(desc_state, cs_desc_info,
                                     (struct mali_buffer_packed *)(&descs[1]));

   cs_desc_state->driver_set.dev_addr = driver_set.gpu;
   cs_desc_state->driver_set.size = desc_count * PANVK_DESCRIPTOR_SIZE;
   return VK_SUCCESS;
}
#endif

static void
cmd_dispatch(struct panvk_cmd_buffer *cmdbuf, struct panvk_dispatch_info *info)
{
   const struct panvk_shader_variant *cs =
      panvk_shader_only_variant(cmdbuf->state.compute.shader);
   VkResult result;

   /* If there's no compute shader, we can skip the dispatch. */
#if PAN_ARCH >= 9
   if (!panvk_priv_mem_check_alloc(cs->spd))
      return;
#else
   if (!panvk_priv_mem_check_alloc(cs->rsd))
      return;
#endif

#if PAN_ARCH >= 9
   /* A dispatch goes on the batch that is open, if any, instead of getting a
    * job chain of its own: the dispatches and transfers recorded since the
    * last barrier share one chain. That batch is not a render pass: render
    * passes close their batch when they end, and no action command can sit
    * between a suspended render pass and its resumption. A dispatch only has
    * to be ordered against what came before it if a barrier separates them,
    * and CmdPipelineBarrier2() then either closes the batch or queues a job
    * that every job queued after it waits for (rule 7 of
    * jm/panvk_cmd_jobs.h). What the driver prepares for
    * a dispatch (driver set, resource table, FAUs) is written by the CPU, or
    * by the indirect dispatch kernel it depends on, so it doesn't have to
    * wait for any other job of the chain either.
    *
    * The jobs of a batch share its local storage descriptor, sized for the
    * largest of them, see cmd_dispatch_prepare_tls(). This assumes that
    * compute jobs running at the same time can share the workgroup local
    * storage instances of one descriptor: the hardware holds back workgroups
    * until an instance is free (see pan_calc_wls_instances()).
    *
    * Writes deferred to the end of the open batch (timestamps, availability
    * of queries, see panvk_per_arch(cmd_defer_write_value)()) belong between
    * what was recorded before them and this dispatch: the batch is closed
    * then, so that they are not delayed until the dispatch is done. */
   if (cmdbuf->cur_batch &&
       util_dynarray_num_elements(&cmdbuf->cur_batch->deferred_writes,
                                  struct panvk_jm_deferred_write) > 0)
      panvk_per_arch(cmd_close_batch)(cmdbuf);
#else
   /* Bifrost fills the descriptor tables of a dispatch on the GPU, with the
    * descriptor copy job, which is only queued when the descriptors or the
    * shader change. A dispatch that uses the tables of an earlier one doesn't
    * depend on the job that fills them: give each dispatch a job chain of its
    * own, chains run one after the other. */
   panvk_per_arch(cmd_close_batch)(cmdbuf);
#endif

#if PAN_ARCH == 9
   /* Count statistics before reserving the dispatch jobs: the stats helper may
    * open or split a batch on its own, and the dispatch needs its full job
    * reservation on the batch it actually lands in. */
   panvk_per_arch(jm_query_count_dispatch)(cmdbuf, cs, info);
#endif

   /* Three jobs at most: the indirect dispatch kernel, the descriptor copy
    * job (Bifrost) and the dispatch. */
   struct panvk_batch *batch = panvk_jm_reserve_jobs(cmdbuf, 3);

   const struct panvk_shader_desc_info *cs_desc_info =
      &cmdbuf->state.compute.shader->desc_info;
   struct panvk_descriptor_state *desc_state =
      &cmdbuf->state.compute.desc_state;
   struct panvk_shader_desc_state *cs_desc_state =
      &cmdbuf->state.compute.cs.desc;

   struct pan_compute_dim wg_count = {
      info->direct.wg_count.x,
      info->direct.wg_count.y,
      info->direct.wg_count.z,
   };
   bool indirect = info->indirect.buffer_dev_addr != 0;
   uint64_t tsd = panvk_per_arch(cmd_dispatch_prepare_tls)(cmdbuf, cs,
                                                           &wg_count, indirect);

   result = panvk_per_arch(cmd_prepare_push_descs)(
      cmdbuf, desc_state, cs_desc_info->used_set_mask);
   if (result != VK_SUCCESS)
      return;

   struct pan_ptr copy_desc_job = {0};

   if (compute_state_dirty(cmdbuf, CS) ||
       compute_state_dirty(cmdbuf, DESC_STATE)) {
#if PAN_ARCH >= 9
      /* Valhall consumes descriptor sets directly through a resource table,
       * there's no descriptor copy job like on Bifrost. The driver set must
       * be ready before the resource table is emitted since it's entry 0. */
      result = prepare_driver_set(cmdbuf);
      if (result != VK_SUCCESS)
         return;

      result = panvk_per_arch(cmd_prepare_shader_res_table)(
         cmdbuf, desc_state, cs_desc_info, cs_desc_state, 1);
      if (result != VK_SUCCESS)
         return;
#else
      result = panvk_per_arch(cmd_prepare_shader_desc_tables)(
         cmdbuf, desc_state, cs_desc_info, true, cs_desc_state);
      if (result != VK_SUCCESS)
         return;

      result = panvk_per_arch(cmd_prepare_dyn_ssbos)(
         cmdbuf, desc_state, cs_desc_info, cs_desc_state);
      if (result != VK_SUCCESS)
         return;

      result = panvk_per_arch(meta_get_copy_desc_job)(
         cmdbuf, cs_desc_info, &cmdbuf->state.compute.desc_state,
         cs_desc_state, 0, &copy_desc_job);
      if (result != VK_SUCCESS)
         return;
#endif
   }

   panvk_per_arch(cmd_prepare_dispatch_sysvals)(cmdbuf, info);

   struct pan_ptr push_uniforms;
   result = panvk_per_arch(cmd_prepare_compute_push_uniforms)(
      cmdbuf, cs, &push_uniforms);
   if (result != VK_SUCCESS)
      return;
   cmdbuf->state.compute.push_uniforms = push_uniforms.gpu;

   struct pan_ptr job = panvk_cmd_alloc_desc(cmdbuf, COMPUTE_JOB);
   if (!job.gpu)
      return;

#if PAN_ARCH >= 9
   /* Valhall has a single flat payload section. For indirect dispatches the
    * workgroup counts are patched by panlib_indirect_dispatch(). */
   const struct panvk_jm_compute_job_info job_info = {
      .shader = cs,
      .wg_count = wg_count,
      .gpu_wg_count = indirect,
      .res_table = cs_desc_state->res_table,
      .tsd = tsd,
      .fau = cmdbuf->state.compute.push_uniforms,
      .fau_count = cs->fau.total_count,
   };

   panvk_jm_fill_compute_job(
      to_panvk_physical_device(cmdbuf->vk.base.device->physical), &job_info,
      job.cpu);
#else
   if (!indirect) {
      pan_pack_work_groups_compute(
         pan_section_ptr(job.cpu, COMPUTE_JOB, INVOCATION), wg_count.x,
         wg_count.y, wg_count.z, cs->cs.local_size.x,
         cs->cs.local_size.y, cs->cs.local_size.z, false, false);
   }

   pan_section_pack(job.cpu, COMPUTE_JOB, PARAMETERS, cfg) {
      cfg.job_task_split = util_logbase2_ceil(cs->cs.local_size.x + 1) +
                           util_logbase2_ceil(cs->cs.local_size.y + 1) +
                           util_logbase2_ceil(cs->cs.local_size.z + 1);
   }

   pan_section_pack(job.cpu, COMPUTE_JOB, DRAW, cfg) {
      cfg.state = panvk_priv_mem_dev_addr(cs->rsd);
      cfg.attributes = cs_desc_state->img_attrib_table;
      cfg.attribute_buffers =
         cs_desc_state->tables[PANVK_BIFROST_DESC_TABLE_IMG];
      cfg.thread_storage = tsd;
      cfg.uniform_buffers = cs_desc_state->tables[PANVK_BIFROST_DESC_TABLE_UBO];
      cfg.push_uniforms = cmdbuf->state.compute.push_uniforms;
      cfg.textures = cs_desc_state->tables[PANVK_BIFROST_DESC_TABLE_TEXTURE];
      cfg.samplers = cs_desc_state->tables[PANVK_BIFROST_DESC_TABLE_SAMPLER];
   }
#endif

   unsigned indirect_dep = 0;
   if (indirect) {
      /* We redirect write to memory sink for null pointers */
      uint64_t num_work_groups_x_sysval_addr = 0x8ull << 60;
      uint64_t num_work_groups_y_sysval_addr = 0x8ull << 60;
      uint64_t num_work_groups_z_sysval_addr = 0x8ull << 60;

      if (shader_uses_sysval(cs, compute, num_work_groups.x)) {
         num_work_groups_x_sysval_addr =
            cmdbuf->state.compute.push_uniforms +
            shader_remapped_sysval_offset(
               cs, sysval_offset(compute, num_work_groups.x));
      }

      if (shader_uses_sysval(cs, compute, num_work_groups.y)) {
         num_work_groups_y_sysval_addr =
            cmdbuf->state.compute.push_uniforms +
            shader_remapped_sysval_offset(
               cs, sysval_offset(compute, num_work_groups.y));
      }

      if (shader_uses_sysval(cs, compute, num_work_groups.z)) {
         num_work_groups_z_sysval_addr =
            cmdbuf->state.compute.push_uniforms +
            shader_remapped_sysval_offset(
               cs, sysval_offset(compute, num_work_groups.z));
      }

      struct panvk_precomp_ctx precomp_ctx = panvk_per_arch(precomp_cs)(cmdbuf);
      const struct panvk_jm_predicate pred = panvk_jm_cmd_predicate(cmdbuf);
      enum panlib_barrier precomp_barrier =
         copy_desc_job.gpu == 0 ? PANLIB_BARRIER_JM_SUPPRESS_PREFETCH
                                : PANLIB_BARRIER_NONE;

      panlib_indirect_dispatch(
         &precomp_ctx, panlib_1d(1), precomp_barrier,
         info->indirect.buffer_dev_addr, cs->cs.local_size.x,
         cs->cs.local_size.y, cs->cs.local_size.z, job.gpu,
         num_work_groups_x_sysval_addr, num_work_groups_y_sysval_addr,
         num_work_groups_z_sysval_addr, pred.addr, pred.inverted);
      indirect_dep = panvk_jm_last_job(batch);

      /* The jm_split debug switch (panvk_cmd_jobs.h): the job goes in the
       * next batch, which runs once the patcher is done. It keeps the local
       * storage of this one, whose descriptor stays valid. */
      if (PANVK_DEBUG(JM_SPLIT)) {
         panvk_per_arch(cmd_close_batch)(cmdbuf);
         batch = panvk_per_arch(cmd_open_batch)(cmdbuf);
         indirect_dep = 0;
      }
   }

   /* The job is patched by the indirect helper, which has Suppress Prefetch
    * set if the job comes right after it. If the descriptor copy job sits in
    * between (Bifrost only), it gets the bit instead. */
   unsigned copy_desc_dep =
      copy_desc_job.gpu
         ? panvk_jm_add_job(batch, MALI_JOB_TYPE_COMPUTE,
                            indirect ? PANVK_JM_JOB_SUPPRESS_PREFETCH : 0, 0,
                            indirect_dep, &copy_desc_job)
         : indirect_dep;

   /* With conditional rendering, the helper of an indirect dispatch checks
    * the predicate. A direct dispatch has no helper, it gets a patcher that
    * does only that (rule 6 of jm/panvk_cmd_jobs.h). */
   if (indirect) {
      if (!copy_desc_job.gpu && indirect_dep) {
         /* Right behind its patcher: queue it as a patched job, which checks
          * the Suppress Prefetch run of rule 4 in panvk_cmd_jobs.h. */
         panvk_jm_add_patched_job(batch, MALI_JOB_TYPE_NOT_STARTED, 0,
                                  indirect_dep, 0, &job);
      } else {
         panvk_jm_add_job(batch, MALI_JOB_TYPE_NOT_STARTED, 0, 0, copy_desc_dep,
                          &job);
      }
   } else {
      panvk_jm_add_predicated_job(cmdbuf, MALI_JOB_TYPE_COMPUTE, 0, 0,
                                  copy_desc_dep, &job);
   }

#if PAN_ARCH < 9
   panvk_per_arch(cmd_close_batch)(cmdbuf);
#endif
   clear_dirty_after_dispatch(cmdbuf);
}

VKAPI_ATTR void VKAPI_CALL
panvk_per_arch(CmdDispatchBase)(VkCommandBuffer commandBuffer,
                                uint32_t baseGroupX, uint32_t baseGroupY,
                                uint32_t baseGroupZ, uint32_t groupCountX,
                                uint32_t groupCountY, uint32_t groupCountZ)
{
   VK_FROM_HANDLE(panvk_cmd_buffer, cmdbuf, commandBuffer);

   if (groupCountX == 0 || groupCountY == 0 || groupCountZ == 0)
      return;

   struct panvk_dispatch_info info = {
      .wg_base = {baseGroupX, baseGroupY, baseGroupZ},
      .direct.wg_count = {groupCountX, groupCountY, groupCountZ},
   };
   cmd_dispatch(cmdbuf, &info);
}

VKAPI_ATTR void VKAPI_CALL
panvk_per_arch(CmdDispatchIndirect)(VkCommandBuffer commandBuffer,
                                    VkBuffer _buffer, VkDeviceSize offset)
{
   VK_FROM_HANDLE(panvk_cmd_buffer, cmdbuf, commandBuffer);
   VK_FROM_HANDLE(panvk_buffer, buffer, _buffer);
   uint64_t buffer_gpu = panvk_buffer_gpu_ptr(buffer, offset);
   struct panvk_dispatch_info info = {
      .indirect.buffer_dev_addr = buffer_gpu,
   };
   cmd_dispatch(cmdbuf, &info);
}
