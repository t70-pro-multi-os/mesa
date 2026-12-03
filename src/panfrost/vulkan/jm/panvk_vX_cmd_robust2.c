/*
 * Copyright © 2026 lexia lim
 * SPDX-License-Identifier: MIT
 */

#include "genxml/gen_macros.h"

#include "panvk_cmd_buffer.h"
#include "panvk_cmd_draw.h"
#include "panvk_robust2.h"
#include "panvk_shader.h"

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
