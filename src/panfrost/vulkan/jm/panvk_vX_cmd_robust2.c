/*
 * Copyright © 2026 lexia lim
 * SPDX-License-Identifier: MIT
 */

#include "genxml/gen_macros.h"

#include "panvk_cmd_alloc.h"
#include "panvk_cmd_buffer.h"
#include "panvk_cmd_draw.h"
#include "panvk_cmd_jobs.h"
#include "panvk_cmd_poly.h"
#include "panvk_cmd_precomp.h"
#include "panvk_device.h"
#include "panvk_priv_bo.h"
#include "panvk_robust2.h"
#include "panvk_shader.h"

#include "jm_robust_index.h"
#include "poly/geometry.h"

#include "util/format/u_format.h"
#include "vk_format.h"

#if PAN_ARCH != 9
#error "This file is only meant for Valhall GPUs with a JM frontend"
#endif

/* Number of elements of a binding in which an attribute lies entirely,
 * counting from element 0, for a non-zero stride. */
static uint32_t
attrib_elements(uint64_t range, uint32_t offset, uint32_t size,
                uint32_t stride)
{
   assert(stride != 0);

   if ((uint64_t)offset + size > range)
      return 0;

   return MIN2((range - offset - size) / stride + 1, UINT32_MAX);
}

static bool
vs_uses_robust2(const struct panvk_shader *vs_shader)
{
   panvk_shader_foreach_variant_const(vs_shader, vs) {
      if (shader_uses_sysval(vs, graphics, vs_robust2.per_instance))
         return true;
   }

   return false;
}

/* Vertex attribute bounds, see jm/panvk_robust2.h. They only depend on the
 * vertex input state and the vertex buffers: the base instance is applied by
 * the shader. */
void
panvk_per_arch(cmd_prepare_vs_robust2_sysvals)(struct panvk_cmd_buffer *cmdbuf,
                                               BITSET_WORD *dirty_sysvals)
{
   if (!vs_uses_robust2(cmdbuf->state.gfx.vs.shader))
      return;

   if (!gfx_state_dirty(cmdbuf, VS) &&
       !dyn_gfx_state_dirty(cmdbuf, VI) &&
       !dyn_gfx_state_dirty(cmdbuf, VI_BINDINGS_VALID) &&
       !dyn_gfx_state_dirty(cmdbuf, VI_BINDING_STRIDES) &&
       !gfx_state_dirty(cmdbuf, VB))
      return;

   const struct vk_dynamic_graphics_state *dyns =
      &cmdbuf->vk.dynamic_graphics_state;
   const struct vk_vertex_input_state *vi = dyns->vi;
   uint32_t per_instance = 0, no_alpha = 0, unbounded = 0;

   for (uint32_t i = 0; i < MAX_VS_ATTRIBS; i++) {
      uint32_t elements = 0, divisor = 0;

      if (vi->attributes_valid & BITFIELD_BIT(i)) {
         const struct vk_vertex_attribute_state *attrib = &vi->attributes[i];
         const struct vk_vertex_binding_state *binding =
            &vi->bindings[attrib->binding];
         const uint32_t stride = dyns->vi_binding_strides[attrib->binding];
         const enum pipe_format format =
            vk_format_to_pipe_format(attrib->format);
         const uint32_t size = util_format_get_blocksize(format);
         const uint64_t range =
            (vi->bindings_valid & BITFIELD_BIT(attrib->binding))
               ? cmdbuf->state.gfx.vb.bufs[attrib->binding].size
               : 0;

         if (stride != 0)
            elements = attrib_elements(range, attrib->offset, size, stride);
         else if ((uint64_t)attrib->offset + size <= range)
            unbounded |= BITFIELD_BIT(i);

         if (binding->input_rate == VK_VERTEX_INPUT_RATE_INSTANCE) {
            per_instance |= BITFIELD_BIT(i);
            divisor = binding->divisor;
         }

         if (util_format_description(format)->swizzle[3] == PIPE_SWIZZLE_1)
            no_alpha |= BITFIELD_BIT(i);
      }

      set_gfx_sysval(cmdbuf, dirty_sysvals, vs_robust2.attribs[i].elements,
                     elements);
      set_gfx_sysval(cmdbuf, dirty_sysvals, vs_robust2.attribs[i].divisor,
                     divisor);
   }

   set_gfx_sysval(cmdbuf, dirty_sysvals, vs_robust2.per_instance,
                  per_instance);
   set_gfx_sysval(cmdbuf, dirty_sysvals, vs_robust2.no_alpha, no_alpha);
   set_gfx_sysval(cmdbuf, dirty_sysvals, vs_robust2.unbounded, unbounded);
}

/* Index buffers, see libpan/jm_robust_index.h. */

bool
panvk_per_arch(cmd_robust2_indices)(const struct panvk_cmd_buffer *cmdbuf)
{
   return cmdbuf->vk.base.device->enabled_features.robustBufferAccess2;
}

/* A direct indexed draw of which only the first in_range indices are in the
 * bound range: they are copied, followed by zeros, by a compute job the draw
 * waits for. With no index in range, there is nothing to copy and the draw
 * reads zeros like with a null index buffer. */
void
panvk_per_arch(cmd_draw_indexed_robust2)(struct panvk_cmd_buffer *cmdbuf,
                                         struct panvk_jm_draw *draw,
                                         uint32_t in_range)
{
   struct panvk_draw_info *info = &draw->info;
   const uint32_t index_size = info->index.index_size;

   assert(in_range < info->vertex.count);
   info->vertex.count =
      in_range + MIN2(info->vertex.count - in_range,
                      PANLIB_JM_ROBUST_ZERO_INDICES);

   if (in_range == 0)
      info->index.buffer_dev_addr = 0;
   else
      draw->extra_jobs++;

   if (!panvk_per_arch(jm_draw_prepare)(cmdbuf, draw))
      return;

   if (in_range != 0) {
      const size_t size = (size_t)info->vertex.count * index_size;
      struct pan_ptr copy = panvk_cmd_alloc_dev_mem(cmdbuf, desc, size, 64);

      if (!copy.gpu)
         return;

      /* The zeros are never overwritten, the copy is done again each time
       * the command buffer is submitted. */
      memset((uint8_t *)copy.cpu + (size_t)in_range * index_size, 0,
             size - (size_t)in_range * index_size);

      struct panvk_precomp_ctx precomp_ctx =
         panvk_per_arch(precomp_cs)(cmdbuf);
      const struct panlib_jm_copy_indices_args args = {
         .dst = copy.gpu,
         .src = info->index.buffer_dev_addr +
                (uint64_t)info->index.offset * index_size,
         .count = in_range,
      };

      panlib_jm_copy_indices_struct(&precomp_ctx,
                                    panlib_1d(DIV_ROUND_UP(in_range, 64)),
                                    PANLIB_BARRIER_NONE, args,
                                    util_logbase2(index_size));

      draw->indirect_dep = panvk_jm_last_job(cmdbuf->cur_batch);
      info->index.buffer_dev_addr = copy.gpu;
      info->index.buffer_size = size;
      info->index.offset = 0;
   }

   if (panvk_per_arch(jm_draw_emit)(cmdbuf, draw) != VK_SUCCESS)
      return;

   panvk_per_arch(jm_draw_finish)(cmdbuf, draw);
}

/* Prepare the poly heap and copy-request table for an indirect indexed draw
 * array when robustBufferAccess2 is enabled. Returns the address of the poly
 * heap state (zero on out-of-memory), sets *dep to the job the helper has to
 * wait for (the heap reset or a later poly job in this batch) and *copies_out
 * to the per-draw copy request table.
 *
 * The reset is a WRITE_VALUE job queued by the first such draw of the batch
 * (like geometry chains in jm/panvk_cmd_poly.h) and becomes batch->poly.last_job
 * so a later geometry chain waits for it. Each draw is counted in
 * batch->poly.heap_draws so cmd_robust2_finish_indirect() splits the batch
 * before the heap fills up. */
uint64_t
panvk_per_arch(cmd_robust2_prepare_indirect)(struct panvk_cmd_buffer *cmdbuf,
                                             uint32_t draw_count,
                                             unsigned *dep,
                                             uint64_t *copies_out)
{
   struct panvk_device *dev = to_panvk_device(cmdbuf->vk.base.device);
   struct panvk_batch *batch = cmdbuf->cur_batch;

   *dep = 0;
   *copies_out = 0;
   assert(panvk_per_arch(cmd_robust2_indices)(cmdbuf));

   struct pan_ptr copies = panvk_cmd_alloc_dev_mem(
      cmdbuf, desc, (size_t)draw_count * sizeof(struct panlib_jm_robust_index_copy),
      alignof(struct panlib_jm_robust_index_copy));
   if (!copies.gpu)
      return 0;

   if (!batch->poly.heap_ready) {
      struct pan_ptr job =
         pan_pool_alloc_desc(&cmdbuf->desc_pool.base, WRITE_VALUE_JOB);
      if (!job.gpu) {
         vk_command_buffer_set_error(&cmdbuf->vk,
                                     VK_ERROR_OUT_OF_DEVICE_MEMORY);
         return 0;
      }

      pan_section_pack(job.cpu, WRITE_VALUE_JOB, PAYLOAD, payload) {
         payload.type = MALI_WRITE_VALUE_TYPE_IMMEDIATE_32;
         payload.address = panvk_priv_mem_dev_addr(dev->poly_heap.state) +
                           offsetof(struct poly_heap, bottom);
         payload.immediate_value = 0;
      }

      batch->poly.last_job =
         panvk_jm_add_job(batch, MALI_JOB_TYPE_WRITE_VALUE, 0,
                          batch->poly.last_job, 0, &job);
      batch->poly.heap_ready = true;
      cmdbuf->state.uses_poly_heap = true;
   }

   batch->poly.heap_draws += draw_count;
   *dep = batch->poly.last_job;
   *copies_out = copies.gpu;
   return panvk_priv_mem_dev_addr(dev->poly_heap.state);
}

/* Dispatch the wide index-copy kernel between the indirect draw helper and the
 * MALLOC_VERTEX jobs it patched. Keeps Suppress Prefetch set so rule 4b of
 * jm/panvk_cmd_jobs.h holds across the helper, the copy job and the patched
 * draw array. */
unsigned
panvk_per_arch(cmd_robust2_copy_indirect)(struct panvk_cmd_buffer *cmdbuf,
                                          uint64_t copies,
                                          uint32_t draw_count,
                                          uint32_t index_size, unsigned helper)
{
   struct panvk_precomp_ctx precomp_ctx = panvk_per_arch(precomp_cs)(cmdbuf);
   const struct panlib_jm_copy_indirect_indices_args args = {
      .copies = copies,
   };

   panlib_jm_copy_indirect_indices_struct(
      &precomp_ctx, panlib_1d_with_jm_deps(draw_count, helper, 0),
      PANVK_JM_PATCHER_BARRIER, args, util_logbase2(index_size));

   return panvk_jm_last_job(cmdbuf->cur_batch);
}

/* Split the batch once enough indirect draws that may allocate from the poly
 * heap have been queued, matching jm/panvk_vX_cmd_draw_poly.c. */
void
panvk_per_arch(cmd_robust2_finish_indirect)(struct panvk_cmd_buffer *cmdbuf)
{
   struct panvk_batch *batch = cmdbuf->cur_batch;

   if (batch &&
       batch->poly.heap_draws >= PANVK_JM_POLY_MAX_HEAP_DRAWS_PER_BATCH) {
      panvk_per_arch(cmd_close_batch)(cmdbuf);
      panvk_per_arch(cmd_open_batch)(cmdbuf);
      cmdbuf->state.uses_poly_heap = false;
   }
}
