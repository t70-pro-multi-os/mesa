/*
 * Copyright © 2026 lexia lim
 * SPDX-License-Identifier: MIT
 */

/*
 * VK_EXT_transform_feedback on Valhall GPUs with a Job Manager frontend (v9)
 * ==========================================================================
 *
 * The hardware captures nothing. Transform feedback is a part of geometry
 * shader emulation (jm/panvk_cmd_poly.h), the way the kernels and the shader
 * lowering of src/poly lay it out: the stage that feeds the rasterizer runs
 * as compute jobs, and one of them, the transform feedback variant of the
 * geometry shader, stores the captured outputs in the buffers. A draw whose
 * last stage is a vertex shader gets a geometry shader that passes its
 * outputs through for the purpose
 * (panvk_per_arch(jm_xfb_bind_passthrough_gs)()), and so does one whose last
 * stage is a tessellation evaluation shader: the geometry shader then runs
 * behind the tessellator, on each of the draws it generates
 * (jm/panvk_cmd_tess.h).
 *
 * This file has the state: the bound buffers, and how far capture got in
 * each of them. The latter is only known to the GPU, and the draws of one
 * batch follow each other without the CPU in between, so it lives in memory
 * of the command buffer (panvk_cmd_buffer::state.xfb.offsets):
 *
 *    vkCmdBeginTransformFeedbackEXT()  a job loads the offsets, from the
 *                                      counter buffers or with zeros
 *    draw                              the pre-GS kernel of the poly chain
 *                                      reads the offsets, clamps what the
 *                                      draw captures to the room that is
 *                                      left and advances them
 *    vkCmdEndTransformFeedbackEXT()    a job stores the offsets in the
 *                                      counter buffers
 *
 * Those jobs wait for everything queued before them (job barrier), and so
 * does the pre-GS kernel: they run in the order they were recorded.
 */

#include "genxml/gen_macros.h"

#include "panvk_buffer.h"
#include "panvk_cmd_alloc.h"
#include "panvk_cmd_buffer.h"
#include "panvk_cmd_draw.h"
#include "panvk_cmd_jobs.h"
#include "panvk_cmd_poly.h"
#include "panvk_cmd_precomp.h"
#include "panvk_device.h"
#include "panvk_entrypoints.h"
#include "panvk_shader.h"

#include "libpan.h"

VKAPI_ATTR void VKAPI_CALL
panvk_per_arch(CmdBindTransformFeedbackBuffersEXT)(
   VkCommandBuffer commandBuffer, uint32_t firstBinding, uint32_t bindingCount,
   const VkBuffer *pBuffers, const VkDeviceSize *pOffsets,
   const VkDeviceSize *pSizes)
{
   VK_FROM_HANDLE(panvk_cmd_buffer, cmdbuf, commandBuffer);

   assert(firstBinding + bindingCount <= POLY_MAX_SO_BUFFERS);

   for (uint32_t i = 0; i < bindingCount; i++) {
      VK_FROM_HANDLE(panvk_buffer, buffer, pBuffers[i]);
      const VkDeviceSize size = pSizes ? pSizes[i] : VK_WHOLE_SIZE;

      cmdbuf->state.xfb.bufs[firstBinding + i].dev_addr =
         panvk_buffer_gpu_ptr(buffer, pOffsets[i]);
      cmdbuf->state.xfb.bufs[firstBinding + i].size =
         panvk_buffer_range(buffer, pOffsets[i], size);
   }
}

/* Device addresses of the counter buffers of a begin or end command, by
 * transform feedback buffer. Zero for the buffers that have none. */
static void
get_counter_addrs(uint32_t first_counter_buffer, uint32_t counter_buffer_count,
                  const VkBuffer *counter_buffers,
                  const VkDeviceSize *counter_buffer_offsets,
                  uint64_t addrs[POLY_MAX_SO_BUFFERS])
{
   assert(first_counter_buffer + counter_buffer_count <= POLY_MAX_SO_BUFFERS);

   memset(addrs, 0, sizeof(uint64_t) * POLY_MAX_SO_BUFFERS);

   if (!counter_buffers)
      return;

   for (uint32_t i = 0; i < counter_buffer_count; i++) {
      VK_FROM_HANDLE(panvk_buffer, buffer, counter_buffers[i]);

      if (!buffer)
         continue;

      addrs[first_counter_buffer + i] = panvk_buffer_gpu_ptr(
         buffer, counter_buffer_offsets ? counter_buffer_offsets[i] : 0);
   }
}

VKAPI_ATTR void VKAPI_CALL
panvk_per_arch(CmdBeginTransformFeedbackEXT)(
   VkCommandBuffer commandBuffer, uint32_t firstCounterBuffer,
   uint32_t counterBufferCount, const VkBuffer *pCounterBuffers,
   const VkDeviceSize *pCounterBufferOffsets)
{
   VK_FROM_HANDLE(panvk_cmd_buffer, cmdbuf, commandBuffer);
   uint64_t counters[POLY_MAX_SO_BUFFERS];

   assert(!cmdbuf->state.xfb.active);

   get_counter_addrs(firstCounterBuffer, counterBufferCount, pCounterBuffers,
                     pCounterBufferOffsets, counters);

   const struct pan_ptr offsets = panvk_cmd_alloc_dev_mem(
      cmdbuf, desc, POLY_MAX_SO_BUFFERS * sizeof(uint32_t), 4);
   if (!offsets.gpu)
      return;

   const struct panlib_xfb_load_offsets_args args = {
      .offsets = offsets.gpu,
      .counter0 = counters[0],
      .counter1 = counters[1],
      .counter2 = counters[2],
      .counter3 = counters[3],
   };

   /* The batch of the render pass, which the draws that capture go to. */
   panvk_jm_reserve_jobs(cmdbuf, 1);

   struct panvk_precomp_ctx ctx = panvk_per_arch(precomp_cs)(cmdbuf);
   panlib_xfb_load_offsets_struct(&ctx, panlib_1d(1),
                                  PANLIB_BARRIER_JM_BARRIER, args);

   cmdbuf->state.xfb.offsets = offsets.gpu;
   cmdbuf->state.xfb.active = true;
}

VKAPI_ATTR void VKAPI_CALL
panvk_per_arch(CmdEndTransformFeedbackEXT)(
   VkCommandBuffer commandBuffer, uint32_t firstCounterBuffer,
   uint32_t counterBufferCount, const VkBuffer *pCounterBuffers,
   const VkDeviceSize *pCounterBufferOffsets)
{
   VK_FROM_HANDLE(panvk_cmd_buffer, cmdbuf, commandBuffer);
   uint64_t counters[POLY_MAX_SO_BUFFERS];
   bool has_counter = false;

   /* Begin failed to allocate the offsets, the error is recorded. */
   if (!cmdbuf->state.xfb.active)
      return;

   get_counter_addrs(firstCounterBuffer, counterBufferCount, pCounterBuffers,
                     pCounterBufferOffsets, counters);

   for (unsigned i = 0; i < POLY_MAX_SO_BUFFERS; i++)
      has_counter |= counters[i] != 0;

   if (has_counter) {
      const struct panlib_xfb_store_offsets_args args = {
         .offsets = cmdbuf->state.xfb.offsets,
         .counter0 = counters[0],
         .counter1 = counters[1],
         .counter2 = counters[2],
         .counter3 = counters[3],
      };

      panvk_jm_reserve_jobs(cmdbuf, 1);

      struct panvk_precomp_ctx ctx = panvk_per_arch(precomp_cs)(cmdbuf);
      panlib_xfb_store_offsets_struct(&ctx, panlib_1d(1),
                                      PANLIB_BARRIER_JM_BARRIER, args);
   }

   cmdbuf->state.xfb.active = false;
   cmdbuf->state.xfb.offsets = 0;
}

void
panvk_per_arch(jm_xfb_bind_passthrough_gs)(struct panvk_cmd_buffer *cmdbuf,
                                           enum mesa_prim prim)
{
   struct panvk_device *dev = to_panvk_device(cmdbuf->vk.base.device);
   const struct panvk_shader *tcs = cmdbuf->state.gfx.tcs.shader;
   const struct panvk_shader *tes = cmdbuf->state.gfx.tes.shader;
   const struct panvk_shader *gs = cmdbuf->state.gfx.gs.shader;
   const struct panvk_shader *passthrough = NULL;

   if (gs && !gs->is_passthrough_gs)
      return;

   /* The last stage in front of the rasterizer: its outputs are what gets
    * captured. Behind the tessellator, the geometry shader is fed the
    * primitives it generates. */
   const struct panvk_shader *last = cmdbuf->state.gfx.vs.shader;
   if (tcs && tes) {
      const struct panvk_tess_info info =
         panvk_shader_merged_tess_info(tcs, tes);

      last = tes;
      prim = panvk_tess_output_prim(&info);
   } else if (tes) {
      last = NULL;
   }

   /* An inactive transform feedback leaves the draw to the hardware vertex
    * stage. */
   if (cmdbuf->state.xfb.active && last && last->passthrough_gs_key) {
      passthrough = panvk_per_arch(get_passthrough_gs)(dev, last, prim);
      if (!passthrough) {
         vk_command_buffer_set_error(&cmdbuf->vk,
                                     VK_ERROR_OUT_OF_HOST_MEMORY);
      }
   }

   if (passthrough == gs)
      return;

   cmdbuf->state.gfx.gs.shader = passthrough;
   gfx_state_set_dirty(cmdbuf, GS);
   gfx_state_set_dirty(cmdbuf, GS_PUSH_UNIFORMS);
}

uint64_t
panvk_per_arch(jm_xfb_byte_count_draw)(
   struct panvk_cmd_buffer *cmdbuf,
   const struct panvk_jm_xfb_byte_count *byte_count)
{
   const struct pan_ptr cmd = panvk_cmd_alloc_dev_mem(
      cmdbuf, desc, sizeof(VkDrawIndirectCommand), 4);
   if (!cmd.gpu)
      return 0;

   const struct panlib_xfb_byte_count_draw_args args = {
      .cmd = cmd.gpu,
      .counter = byte_count->counter,
      .counter_offset = byte_count->counter_offset,
      .vertex_stride = byte_count->vertex_stride,
      .instance_count = byte_count->instance_count,
      .first_instance = byte_count->first_instance,
   };

   panvk_jm_reserve_jobs(cmdbuf, 1);

   struct panvk_precomp_ctx ctx = panvk_per_arch(precomp_cs)(cmdbuf);
   panlib_xfb_byte_count_draw_struct(&ctx, panlib_1d(1),
                                     PANLIB_BARRIER_JM_BARRIER, args);
   return cmd.gpu;
}
