/*
 * Copyright © 2024 Collabora Ltd.
 * Copyright © 2026 lexia lim
 *
 * Derived from csf/panvk_vX_cmd_draw.c and jm/panvk_vX_cmd_draw.c.
 *
 * SPDX-License-Identifier: MIT
 */

/*
 * Draw path for Valhall GPUs with a Job Manager frontend (v9, e.g. Mali-G57,
 * G68, G77, G78).
 *
 * Descriptors follow the Valhall model shared with the CSF backend (resource
 * tables, driver sets, shader program descriptors, DCDs), but work is
 * submitted as job chains like on Bifrost. A draw is a single MALLOC_VERTEX
 * job: the tiler allocates the vertex packets from the heap, so unlike
 * Bifrost there's no varying buffer to size and no vertex job.
 *
 * Layered rendering and multiview reuse the JM approach: one tiler context
 * and FBD per layer, the draw is replayed for each layer, and gl_Layer writes
 * are turned into a primitive filter on the layer_id sysval.
 *
 * A draw goes through three stages (see struct panvk_jm_draw in
 * jm/panvk_cmd_buffer.h):
 *
 *  - jm_draw_prepare() does what doesn't depend on the vertex/index range of
 *    the draw: shaders and layers of the draw, job index reservation,
 *    framebuffer/TLS, descriptors, blend, depth/stencil, sysvals, DCD.
 *  - jm_draw_emit() queues the jobs: for each layer, the FAUs of the
 *    hardware vertex stage, the tiler context, the MALLOC_VERTEX job and,
 *    for indirect draws, the helper that patches it.
 *  - jm_draw_finish() does the dirty state tracking.
 *
 * When rasterization is discarded, draw->skip_raster is set: prepare leaves
 * out what only the rasterizer needs and emit queues nothing. Such a draw is
 * only kept if something else gives it an effect, see
 * jm_draw_has_pre_raster_effects().
 *
 * Job chain of a draw, in queueing order ("dep" is dependency slot 1, the
 * tiler chain takes slot 2, see jm/panvk_cmd_jobs.h):
 *
 *    direct:    MALLOC_VERTEX(layer 0), MALLOC_VERTEX(layer 1), ...
 *    indirect:  COMPUTE helper(layer 0, Suppress Prefetch),
 *               MALLOC_VERTEX(layer 0, dep = helper 0),
 *               COMPUTE helper(layer 1, Suppress Prefetch),
 *               MALLOC_VERTEX(layer 1, dep = helper 1), ...
 */

#include "genxml/gen_macros.h"

#include "panvk_buffer.h"
#include "panvk_cmd_alloc.h"
#include "panvk_cmd_buffer.h"
#include "panvk_cmd_desc_state.h"
#include "panvk_cmd_draw.h"
#include "panvk_cmd_jobs.h"
#include "panvk_cmd_meta.h"
#include "panvk_cmd_precomp.h"
#include "panvk_device.h"
#include "panvk_entrypoints.h"
#include "panvk_image.h"
#include "panvk_image_view.h"
#include "panvk_instance.h"
#include "panvk_meta.h"
#include "panvk_priv_bo.h"
#include "panvk_shader.h"

#include "draw_helper.h"
#include "pan_desc.h"
#include "pan_earlyzs.h"
#include "pan_encoder.h"
#include "pan_format.h"
#include "pan_jc.h"
#include "pan_props.h"
#include "pan_shader.h"

#include "vk_format.h"
#include "vk_meta.h"
#include "vk_pipeline_layout.h"

#if PAN_ARCH != 9
#error "This file is only meant for Valhall GPUs with a JM frontend"
#endif

/* Address of the memory sink: writes to it are dropped. Used by the indirect
 * draw helpers when a sysval is not consumed by the shader. */
#define PANVK_MEMORY_SINK (0x8ull << 60)

static bool
has_depth_att(struct panvk_cmd_buffer *cmdbuf)
{
   return (cmdbuf->state.gfx.render.bound_attachments &
           MESA_VK_RP_ATTACHMENT_DEPTH_BIT) != 0;
}

static bool
has_stencil_att(struct panvk_cmd_buffer *cmdbuf)
{
   return (cmdbuf->state.gfx.render.bound_attachments &
           MESA_VK_RP_ATTACHMENT_STENCIL_BIT) != 0;
}

/* The hardware vertex stage is whatever runs in the MALLOC_VERTEX job and
 * feeds the rasterizer: the vertex shader, or the rasterization variant of a
 * geometry shader or a tessellation evaluation shader when one is bound (the
 * API vertex shader then runs as a compute job). get_hw_vs() returns its
 * shader variant, and the three helpers below, ported from
 * csf/panvk_vX_cmd_draw.c, give the state that goes with it. Don't read
 * cmdbuf->state.gfx.vs for the hardware stage: that one is the API vertex
 * shader, which owns the vertex attributes (prepare_vs_desc()) whoever
 * consumes them. */
static struct panvk_shader_desc_state *
get_hw_vs_desc_state(struct panvk_cmd_buffer *cmdbuf)
{
   if (cmdbuf->state.gfx.gs.shader) {
      return &cmdbuf->state.gfx.gs.desc;
   } else if (cmdbuf->state.gfx.tes.shader) {
      return &cmdbuf->state.gfx.tes.desc;
   } else {
      return &cmdbuf->state.gfx.vs.desc;
   }
}

static bool
hw_vs_push_uniforms_dirty(struct panvk_cmd_buffer *cmdbuf)
{
   if (hw_vs_user_dirty(cmdbuf))
      return true;

   if (cmdbuf->state.gfx.gs.shader)
      return gfx_state_dirty(cmdbuf, GS_PUSH_UNIFORMS);
   else if (cmdbuf->state.gfx.tes.shader)
      return gfx_state_dirty(cmdbuf, TES_PUSH_UNIFORMS);
   else
      return gfx_state_dirty(cmdbuf, VS_PUSH_UNIFORMS);
}

/* For push uniforms the GPU wrote to (indirect draws): the next draw must not
 * reuse them. */
static void
hw_vs_push_uniforms_set_dirty(struct panvk_cmd_buffer *cmdbuf)
{
   if (cmdbuf->state.gfx.gs.shader)
      gfx_state_set_dirty(cmdbuf, GS_PUSH_UNIFORMS);
   else if (cmdbuf->state.gfx.tes.shader)
      gfx_state_set_dirty(cmdbuf, TES_PUSH_UNIFORMS);
   else
      gfx_state_set_dirty(cmdbuf, VS_PUSH_UNIFORMS);
}

static bool
writes_depth(struct panvk_cmd_buffer *cmdbuf)
{
   const struct vk_depth_stencil_state *ds =
      &cmdbuf->vk.dynamic_graphics_state.ds;

   return has_depth_att(cmdbuf) && ds->depth.test_enable &&
          ds->depth.write_enable && ds->depth.compare_op != VK_COMPARE_OP_NEVER;
}

static bool
writes_stencil(struct panvk_cmd_buffer *cmdbuf)
{
   const struct vk_depth_stencil_state *ds =
      &cmdbuf->vk.dynamic_graphics_state.ds;

   return has_stencil_att(cmdbuf) && ds->stencil.test_enable &&
          ((ds->stencil.front.write_mask &&
            (ds->stencil.front.op.fail != VK_STENCIL_OP_KEEP ||
             ds->stencil.front.op.pass != VK_STENCIL_OP_KEEP ||
             ds->stencil.front.op.depth_fail != VK_STENCIL_OP_KEEP)) ||
           (ds->stencil.back.write_mask &&
            (ds->stencil.back.op.fail != VK_STENCIL_OP_KEEP ||
             ds->stencil.back.op.pass != VK_STENCIL_OP_KEEP ||
             ds->stencil.back.op.depth_fail != VK_STENCIL_OP_KEEP)));
}

static bool
ds_test_always_passes(struct panvk_cmd_buffer *cmdbuf)
{
   const struct vk_depth_stencil_state *ds =
      &cmdbuf->vk.dynamic_graphics_state.ds;

   if (!has_depth_att(cmdbuf))
      return true;

   if (ds->depth.test_enable && ds->depth.compare_op != VK_COMPARE_OP_ALWAYS)
      return false;

   if (ds->stencil.test_enable &&
       (ds->stencil.front.op.compare != VK_COMPARE_OP_ALWAYS ||
        ds->stencil.back.op.compare != VK_COMPARE_OP_ALWAYS))
      return false;

   return true;
}

static inline enum mali_func
translate_compare_func(VkCompareOp comp)
{
   STATIC_ASSERT(VK_COMPARE_OP_NEVER == (VkCompareOp)MALI_FUNC_NEVER);
   STATIC_ASSERT(VK_COMPARE_OP_LESS == (VkCompareOp)MALI_FUNC_LESS);
   STATIC_ASSERT(VK_COMPARE_OP_EQUAL == (VkCompareOp)MALI_FUNC_EQUAL);
   STATIC_ASSERT(VK_COMPARE_OP_LESS_OR_EQUAL == (VkCompareOp)MALI_FUNC_LEQUAL);
   STATIC_ASSERT(VK_COMPARE_OP_GREATER == (VkCompareOp)MALI_FUNC_GREATER);
   STATIC_ASSERT(VK_COMPARE_OP_NOT_EQUAL == (VkCompareOp)MALI_FUNC_NOT_EQUAL);
   STATIC_ASSERT(VK_COMPARE_OP_GREATER_OR_EQUAL ==
                 (VkCompareOp)MALI_FUNC_GEQUAL);
   STATIC_ASSERT(VK_COMPARE_OP_ALWAYS == (VkCompareOp)MALI_FUNC_ALWAYS);

   return (enum mali_func)comp;
}

static enum mali_stencil_op
translate_stencil_op(VkStencilOp in)
{
   switch (in) {
   case VK_STENCIL_OP_KEEP:
      return MALI_STENCIL_OP_KEEP;
   case VK_STENCIL_OP_ZERO:
      return MALI_STENCIL_OP_ZERO;
   case VK_STENCIL_OP_REPLACE:
      return MALI_STENCIL_OP_REPLACE;
   case VK_STENCIL_OP_INCREMENT_AND_CLAMP:
      return MALI_STENCIL_OP_INCR_SAT;
   case VK_STENCIL_OP_DECREMENT_AND_CLAMP:
      return MALI_STENCIL_OP_DECR_SAT;
   case VK_STENCIL_OP_INCREMENT_AND_WRAP:
      return MALI_STENCIL_OP_INCR_WRAP;
   case VK_STENCIL_OP_DECREMENT_AND_WRAP:
      return MALI_STENCIL_OP_DECR_WRAP;
   case VK_STENCIL_OP_INVERT:
      return MALI_STENCIL_OP_INVERT;
   default:
      UNREACHABLE("Invalid stencil op");
   }
}

static enum mali_draw_mode
translate_prim(enum mesa_prim prim)
{
   switch (prim) {
   case MESA_PRIM_POINTS:
      return MALI_DRAW_MODE_POINTS;
   case MESA_PRIM_LINES:
      return MALI_DRAW_MODE_LINES;
   case MESA_PRIM_LINE_STRIP:
      return MALI_DRAW_MODE_LINE_STRIP;
   case MESA_PRIM_TRIANGLES:
      return MALI_DRAW_MODE_TRIANGLES;
   case MESA_PRIM_TRIANGLE_STRIP:
      return MALI_DRAW_MODE_TRIANGLE_STRIP;
   case MESA_PRIM_TRIANGLE_FAN:
      return MALI_DRAW_MODE_TRIANGLE_FAN;
   case MESA_PRIM_LINES_ADJACENCY:
      return MALI_DRAW_MODE_LINES_ADJACENCY;
   case MESA_PRIM_LINE_STRIP_ADJACENCY:
      return MALI_DRAW_MODE_LINE_STRIP_ADJACENCY;
   case MESA_PRIM_TRIANGLES_ADJACENCY:
      return MALI_DRAW_MODE_TRIANGLES_ADJACENCY;
   case MESA_PRIM_TRIANGLE_STRIP_ADJACENCY:
      return MALI_DRAW_MODE_TRIANGLE_STRIP_ADJACENCY;
   default:
      UNREACHABLE("Invalid primitive type");
   }
}

static enum mali_index_type
index_size_to_index_type(uint32_t size)
{
   switch (size) {
   case 0:
      return MALI_INDEX_TYPE_NONE;
   case 1:
      return MALI_INDEX_TYPE_UINT8;
   case 2:
      return MALI_INDEX_TYPE_UINT16;
   case 4:
      return MALI_INDEX_TYPE_UINT32;
   default:
      UNREACHABLE("Invalid index size");
   }
}

static void
set_provoking_vertex_mode(struct panvk_cmd_buffer *cmdbuf,
                          enum u_tristate first_provoking_vertex)
{
   struct panvk_cmd_graphics_state *state = &cmdbuf->state.gfx;

   if (first_provoking_vertex != U_TRISTATE_UNSET) {
      /* If this is not the first draw, first_provoking_vertex should match
       * the one from the previous draws. Unfortunately, we can't check it
       * when the render pass is inherited. */
      assert(state->render.first_provoking_vertex == U_TRISTATE_UNSET ||
             state->render.first_provoking_vertex == first_provoking_vertex);
      state->render.first_provoking_vertex = first_provoking_vertex;
   }

   /* The provoking vertex lives in the tiler context and in the FBD, so we
    * have to commit to a mode before emitting any of them. Use the Vulkan
    * default when we don't know yet.
    *
    * TODO: handle this case better */
   if (state->render.first_provoking_vertex == U_TRISTATE_UNSET)
      state->render.first_provoking_vertex = U_TRISTATE_YES;
}

static void
prepare_vi(struct panvk_cmd_buffer *cmdbuf)
{
   if (!dyn_gfx_state_dirty(cmdbuf, VI) &&
       !dyn_gfx_state_dirty(cmdbuf, VI_BINDINGS_VALID) &&
       !dyn_gfx_state_dirty(cmdbuf, VI_BINDING_STRIDES))
      return;

   const struct vk_dynamic_graphics_state *dyns =
      &cmdbuf->vk.dynamic_graphics_state;
   const struct vk_vertex_input_state *vi = dyns->vi;

   cmdbuf->state.gfx.vi.attribs_changing_on_base_instance = 0;
   u_foreach_bit(i, vi->attributes_valid) {
      const struct vk_vertex_binding_state *binding =
         &vi->bindings[vi->attributes[i].binding];
      const uint32_t stride =
         dyns->vi_binding_strides[vi->attributes[i].binding];

      if (binding->input_rate == VK_VERTEX_INPUT_RATE_INSTANCE && stride != 0) {
         cmdbuf->state.gfx.vi.attribs_changing_on_base_instance |=
            BITFIELD_BIT(i);
      }
   }
}

static void
emit_vs_attrib(struct panvk_cmd_buffer *cmdbuf, uint32_t attrib_idx,
               uint32_t vb_desc_offset, struct mali_attribute_packed *desc)
{
   const struct vk_dynamic_graphics_state *dyns =
      &cmdbuf->vk.dynamic_graphics_state;
   const struct vk_vertex_input_state *vi = dyns->vi;
   const struct vk_vertex_attribute_state *attrib_info =
      &vi->attributes[attrib_idx];
   const struct vk_vertex_binding_state *buf_info =
      &vi->bindings[attrib_info->binding];
   const uint32_t stride = dyns->vi_binding_strides[attrib_info->binding];
   bool per_instance = buf_info->input_rate == VK_VERTEX_INPUT_RATE_INSTANCE;
   enum pipe_format f = vk_format_to_pipe_format(attrib_info->format);
   unsigned buf_idx = vb_desc_offset + attrib_info->binding;

   pan_pack(desc, ATTRIBUTE, cfg) {
      cfg.offset = attrib_info->offset;

      /* The job instance offset is kept at zero (instance_id must be zero
       * based for divisors to work), so the base instance is folded in the
       * attribute offset instead. */
      if (per_instance)
         cfg.offset += cmdbuf->state.gfx.vi.base_instance * stride;

      cfg.format = GENX(pan_format_from_pipe_format)(f)->hw;
      cfg.table = 0;
      cfg.buffer_index = buf_idx;
      cfg.stride = stride;
      if (!per_instance) {
         /* Per-vertex */
         cfg.attribute_type = MALI_ATTRIBUTE_TYPE_1D;
         cfg.frequency = MALI_ATTRIBUTE_FREQUENCY_VERTEX;
         cfg.offset_enable = true;
      } else if (buf_info->divisor == 1) {
         cfg.attribute_type = MALI_ATTRIBUTE_TYPE_1D;
         cfg.frequency = MALI_ATTRIBUTE_FREQUENCY_INSTANCE;
      } else if (buf_info->divisor == 0) {
         cfg.attribute_type = MALI_ATTRIBUTE_TYPE_1D;
         /* HW doesn't support a zero divisor, but we can achieve the same by
          * not using a divisor and setting the stride to zero */
         cfg.frequency = MALI_ATTRIBUTE_FREQUENCY_INSTANCE;
         cfg.stride = 0;
      } else if (util_is_power_of_two_or_zero(buf_info->divisor)) {
         /* Per-instance, POT divisor */
         cfg.attribute_type = MALI_ATTRIBUTE_TYPE_1D_POT_DIVISOR;
         cfg.frequency = MALI_ATTRIBUTE_FREQUENCY_INSTANCE;
         cfg.divisor_r = __builtin_ctz(buf_info->divisor);
      } else {
         /* Per-instance, NPOT divisor */
         cfg.attribute_type = MALI_ATTRIBUTE_TYPE_1D_NPOT_DIVISOR;
         cfg.frequency = MALI_ATTRIBUTE_FREQUENCY_INSTANCE;
         cfg.divisor_d = pan_compute_npot_divisor(
            buf_info->divisor, &cfg.divisor_r, &cfg.divisor_e);
      }
   }
}

/* The VS driver set contains the attribute descriptors, a dummy sampler, the
 * dynamic buffers and the vertex buffers. This layout is shared with the CSF
 * backend and is what panvk_vX_nir_lower_descriptors.c expects.
 *
 * This is the driver set of the API vertex shader, which is also the
 * hardware vertex stage unless a geometry or tessellation shader is bound. */
static VkResult
prepare_vs_driver_set(struct panvk_cmd_buffer *cmdbuf)
{
   const struct panvk_shader_desc_info *vs_desc_info =
      &cmdbuf->state.gfx.vs.shader->desc_info;
   struct panvk_shader_desc_state *vs_desc_state = &cmdbuf->state.gfx.vs.desc;
   const struct vk_dynamic_graphics_state *dyns =
      &cmdbuf->vk.dynamic_graphics_state;
   const struct vk_vertex_input_state *vi = dyns->vi;

   uint32_t vb_count = 0;
   u_foreach_bit(i, vi->attributes_valid)
      vb_count = MAX2(vi->attributes[i].binding + 1, vb_count);

   uint32_t vb_offset = vs_desc_info->dyn_bufs.count + MAX_VS_ATTRIBS + 1;
   uint32_t desc_count = vb_offset + vb_count;

   const struct panvk_descriptor_state *desc_state =
      &cmdbuf->state.gfx.desc_state;
   struct pan_ptr driver_set = panvk_cmd_alloc_dev_mem(
      cmdbuf, desc, desc_count * PANVK_DESCRIPTOR_SIZE, PANVK_DESCRIPTOR_SIZE);
   struct panvk_opaque_desc *descs = driver_set.cpu;

   if (!driver_set.gpu)
      return VK_ERROR_OUT_OF_DEVICE_MEMORY;

   for (uint32_t i = 0; i < MAX_VS_ATTRIBS; i++) {
      if (vi->attributes_valid & BITFIELD_BIT(i)) {
         emit_vs_attrib(cmdbuf, i, vb_offset,
                        (struct mali_attribute_packed *)(&descs[i]));
      } else {
         /* Write a specialized AttributeDescriptor and rely on OOB behavior */
         pan_cast_and_pack(&descs[i], ATTRIBUTE, cfg) {
            cfg.table = 17; /* Invalid table, ensuring OOB access */
            cfg.format = (MALI_R16F << 12) | MALI_RGB_COMPONENT_ORDER_RGBA;
         }
      }
   }

   /* Dummy sampler always comes right after the vertex attribs. */
   pan_cast_and_pack(&descs[MAX_VS_ATTRIBS], SAMPLER, cfg) {
      cfg.clamp_integer_array_indices = false;
   }

   panvk_per_arch(cmd_fill_dyn_bufs)(
      desc_state, vs_desc_info,
      (struct mali_buffer_packed *)(&descs[MAX_VS_ATTRIBS + 1]));

   for (uint32_t i = 0; i < vb_count; i++) {
      const struct panvk_attrib_buf *vb = &cmdbuf->state.gfx.vb.bufs[i];
      const bool nulldesc = (vb->address == 0 && vb->size == 0);

      if ((vi->bindings_valid & BITFIELD_BIT(i)) && !nulldesc) {
         pan_cast_and_pack(&descs[vb_offset + i], BUFFER, cfg) {
            cfg.address = vb->address;
            cfg.size = vb->size;
         }
      } else {
         /* Write a NullDescriptor and rely on OOB behavior */
         pan_cast_and_pack(&descs[vb_offset + i], NULL_DESCRIPTOR, cfg)
            ;
      }
   }

   vs_desc_state->driver_set.dev_addr = driver_set.gpu;
   vs_desc_state->driver_set.size = desc_count * PANVK_DESCRIPTOR_SIZE;
   gfx_state_set_dirty(cmdbuf, DESC_STATE);
   return VK_SUCCESS;
}

static bool
vs_desc_dirty(struct panvk_cmd_buffer *cmdbuf, bool indirect)
{
   /* Indirect draws patch the per-instance attribute offsets on the GPU, so
    * they need their own copy of the descriptors. */
   if (cmdbuf->state.gfx.vi.attribs_changing_on_base_instance &&
       (indirect || gfx_state_dirty(cmdbuf, BASE_INSTANCE)))
      return true;

   return dyn_gfx_state_dirty(cmdbuf, VI) ||
          dyn_gfx_state_dirty(cmdbuf, VI_BINDINGS_VALID) ||
          dyn_gfx_state_dirty(cmdbuf, VI_BINDING_STRIDES) ||
          gfx_state_dirty(cmdbuf, VB) || gfx_state_dirty(cmdbuf, VS) ||
          gfx_state_dirty(cmdbuf, DESC_STATE);
}

static VkResult
prepare_vs_desc(struct panvk_cmd_buffer *cmdbuf, bool indirect)
{
   prepare_vi(cmdbuf);

   if (!vs_desc_dirty(cmdbuf, indirect))
      return VK_SUCCESS;

   /* The descriptors are never repeated on JM, we emit one set per draw. */
   cmdbuf->state.gfx.vs.desc_repeat_count = 0;

   VkResult result = prepare_vs_driver_set(cmdbuf);
   if (result != VK_SUCCESS)
      return result;

   return panvk_per_arch(cmd_prepare_shader_res_table)(
      cmdbuf, &cmdbuf->state.gfx.desc_state,
      &cmdbuf->state.gfx.vs.shader->desc_info, &cmdbuf->state.gfx.vs.desc, 1);
}

static void
emit_varying_descs(const struct panvk_cmd_buffer *cmdbuf,
                   struct mali_attribute_packed *descs)
{
   const struct panvk_shader_variant *vs = get_hw_vs(cmdbuf);
   const struct panvk_shader_variant *fs =
      panvk_shader_only_variant(get_fs(cmdbuf));

   const struct pan_varying_layout *vs_layout = &vs->info.varyings.formats;
   const struct pan_varying_layout *fs_format = &fs->info.varyings.formats;
   pan_varying_layout_require_layout(vs_layout);
   pan_varying_layout_require_format(fs_format);

   for (uint32_t i = 0; i < fs_format->count; i++) {
      const struct pan_varying_slot *fs_slot =
         pan_varying_layout_slot_at(fs_format, i);

      /* Skip empty slots and special varyings. */
      if (!fs_slot || fs_slot->section != PAN_VARYING_SECTION_GENERIC)
         continue;

      unsigned offset = 0;
      enum pipe_format format = PIPE_FORMAT_NONE;

      const struct pan_varying_slot *vs_slot =
         pan_varying_layout_find_slot(vs_layout, fs_slot->location);
      if (vs_slot) {
         nir_alu_type base_type = nir_alu_type_get_base_type(fs_slot->alu_type);
         nir_alu_type bit_size = nir_alu_type_get_type_size(vs_slot->alu_type);

         offset = vs_slot->offset;
         format = pan_varying_format(base_type | bit_size, vs_slot->ncomps);
      }

      pan_pack(&descs[i], ATTRIBUTE, cfg) {
         cfg.attribute_type = MALI_ATTRIBUTE_TYPE_VERTEX_PACKET;
         cfg.offset_enable = false;
         cfg.format = GENX(pan_format_from_pipe_format)(format)->hw;
         cfg.table = 61;
         cfg.frequency = MALI_ATTRIBUTE_FREQUENCY_VERTEX;
         cfg.offset = 1024 + offset;
         cfg.buffer_index = 0;
         cfg.attribute_stride = vs_layout->generic_size_B;
         cfg.packet_stride = vs_layout->generic_size_B + 16;
      }
   }
}

static VkResult
prepare_fs_driver_set(struct panvk_cmd_buffer *cmdbuf)
{
   const struct panvk_shader_desc_info *fs_desc_info =
      &cmdbuf->state.gfx.fs.shader->desc_info;
   struct panvk_shader_desc_state *fs_desc_state = &cmdbuf->state.gfx.fs.desc;
   const struct panvk_descriptor_state *desc_state =
      &cmdbuf->state.gfx.desc_state;
   /* If the shader is using LD_VAR_BUF[_IMM], we do not have to set up
    * Attribute Descriptors for varying loads. */
   const uint32_t desc_count = fs_desc_info->fs_varying_attr_desc_count +
                               fs_desc_info->dyn_bufs.count + 1;
   struct pan_ptr driver_set = panvk_cmd_alloc_dev_mem(
      cmdbuf, desc, desc_count * PANVK_DESCRIPTOR_SIZE, PANVK_DESCRIPTOR_SIZE);
   struct panvk_opaque_desc *descs = driver_set.cpu;

   if (desc_count && !driver_set.gpu)
      return VK_ERROR_OUT_OF_DEVICE_MEMORY;

   if (fs_desc_info->fs_varying_attr_desc_count > 0)
      emit_varying_descs(cmdbuf, (struct mali_attribute_packed *)(&descs[0]));

   /* Dummy sampler always comes right after the varyings. */
   const uint32_t sampler_idx = fs_desc_info->fs_varying_attr_desc_count;
   pan_cast_and_pack(&descs[sampler_idx], SAMPLER, cfg) {
      cfg.clamp_integer_array_indices = false;
   }

   panvk_per_arch(cmd_fill_dyn_bufs)(
      desc_state, fs_desc_info,
      (struct mali_buffer_packed *)(&descs[sampler_idx + 1]));

   fs_desc_state->driver_set.dev_addr = driver_set.gpu;
   fs_desc_state->driver_set.size = desc_count * PANVK_DESCRIPTOR_SIZE;
   gfx_state_set_dirty(cmdbuf, DESC_STATE);
   return VK_SUCCESS;
}

static VkResult
prepare_fs_desc(struct panvk_cmd_buffer *cmdbuf)
{
   if (!fs_user_dirty(cmdbuf) && !hw_vs_user_dirty(cmdbuf) &&
       !gfx_state_dirty(cmdbuf, DESC_STATE))
      return VK_SUCCESS;

   const struct panvk_shader *fs = get_fs(cmdbuf);
   struct panvk_shader_desc_state *fs_desc_state = &cmdbuf->state.gfx.fs.desc;

   if (!fs) {
      memset(fs_desc_state, 0, sizeof(*fs_desc_state));
      return VK_SUCCESS;
   }

   VkResult result = prepare_fs_driver_set(cmdbuf);
   if (result != VK_SUCCESS)
      return result;

   return panvk_per_arch(cmd_prepare_shader_res_table)(
      cmdbuf, &cmdbuf->state.gfx.desc_state, &fs->desc_info, fs_desc_state, 1);
}

static VkResult
prepare_descs(struct panvk_cmd_buffer *cmdbuf, bool indirect)
{
   const struct panvk_shader *vs = cmdbuf->state.gfx.vs.shader;
   const struct panvk_shader *tcs = cmdbuf->state.gfx.tcs.shader;
   const struct panvk_shader *tes = cmdbuf->state.gfx.tes.shader;
   const struct panvk_shader *gs = cmdbuf->state.gfx.gs.shader;
   const struct panvk_shader *fs = get_fs(cmdbuf);
   struct panvk_descriptor_state *desc_state = &cmdbuf->state.gfx.desc_state;
   VkResult result;

   if (gfx_state_dirty(cmdbuf, DESC_STATE) || gfx_state_dirty(cmdbuf, VS) ||
       gfx_state_dirty(cmdbuf, TCS) || gfx_state_dirty(cmdbuf, TES) ||
       gfx_state_dirty(cmdbuf, GS) || fs_user_dirty(cmdbuf)) {
      uint32_t used_set_mask = vs->desc_info.used_set_mask;
      used_set_mask |= gs ? gs->desc_info.used_set_mask : 0;
      used_set_mask |= tcs ? tcs->desc_info.used_set_mask : 0;
      used_set_mask |= tes ? tes->desc_info.used_set_mask : 0;
      used_set_mask |= fs ? fs->desc_info.used_set_mask : 0;

      result = panvk_per_arch(cmd_prepare_push_descs)(cmdbuf, desc_state,
                                                      used_set_mask);
      if (result != VK_SUCCESS)
         return result;
   }

   result = prepare_vs_desc(cmdbuf, indirect);
   if (result != VK_SUCCESS)
      return result;

   /* Geometry and tessellation shaders are not supported. Supporting them
    * takes preparing their descriptor state (see get_hw_vs_desc_state())
    * here, like prepare_{tes,tcs,gs}_desc() do on CSF. */
   assert(!tcs && !tes && !gs);

   return prepare_fs_desc(cmdbuf);
}

static VkResult
prepare_blend(struct panvk_cmd_buffer *cmdbuf,
              const struct panvk_shader_variant *fs,
              struct panvk_jm_draw *draw)
{
   uint32_t bd_count = cmdbuf->state.gfx.render.fb.layout.rt_count;
   struct pan_ptr ptr = panvk_cmd_alloc_desc_array(cmdbuf, bd_count, BLEND);
   struct mali_blend_packed *bds = ptr.cpu;

   if (bd_count && !ptr.gpu)
      return VK_ERROR_OUT_OF_DEVICE_MEMORY;

   if (fs) {
      /* This also updates the blend descriptors stored in the FS sysvals,
       * which BLEND instructions read, so it must happen before
       * cmd_prepare_draw_sysvals(). */
      VkResult result = panvk_per_arch(blend_emit_descs)(cmdbuf, bds);
      if (result != VK_SUCCESS)
         return result;
   } else {
      for (unsigned i = 0; i < bd_count; i++) {
         pan_pack(&bds[i], BLEND, cfg) {
            cfg.enable = false;
            cfg.internal.mode = MALI_BLEND_MODE_OFF;
         }
      }
   }

   draw->blend = ptr.gpu;
   draw->blend_count = bd_count;
   return VK_SUCCESS;
}

static VkResult
prepare_zsd(struct panvk_cmd_buffer *cmdbuf,
            const struct panvk_shader_variant *fs,
            struct panvk_jm_draw *draw)
{
   const struct vk_dynamic_graphics_state *dyns =
      &cmdbuf->vk.dynamic_graphics_state;
   const struct vk_depth_stencil_state *ds = &dyns->ds;
   const struct vk_rasterization_state *rs = &dyns->rs;
   bool test_s = has_stencil_att(cmdbuf) && ds->stencil.test_enable;
   bool test_z = has_depth_att(cmdbuf) && ds->depth.test_enable;

   struct pan_ptr zsd = panvk_cmd_alloc_desc(cmdbuf, DEPTH_STENCIL);
   if (!zsd.gpu)
      return VK_ERROR_OUT_OF_DEVICE_MEMORY;

   pan_cast_and_pack(zsd.cpu, DEPTH_STENCIL, cfg) {
      cfg.stencil_test_enable = test_s;
      if (test_s) {
         cfg.front_compare_function =
            translate_compare_func(ds->stencil.front.op.compare);
         cfg.front_stencil_fail =
            translate_stencil_op(ds->stencil.front.op.fail);
         cfg.front_depth_fail =
            translate_stencil_op(ds->stencil.front.op.depth_fail);
         cfg.front_depth_pass = translate_stencil_op(ds->stencil.front.op.pass);
         cfg.back_compare_function =
            translate_compare_func(ds->stencil.back.op.compare);
         cfg.back_stencil_fail = translate_stencil_op(ds->stencil.back.op.fail);
         cfg.back_depth_fail =
            translate_stencil_op(ds->stencil.back.op.depth_fail);
         cfg.back_depth_pass = translate_stencil_op(ds->stencil.back.op.pass);
      }

      cfg.stencil_from_shader = fs ? fs->info.fs.writes_stencil : 0;
      cfg.front_write_mask = ds->stencil.front.write_mask;
      cfg.back_write_mask = ds->stencil.back.write_mask;
      cfg.front_value_mask = ds->stencil.front.compare_mask;
      cfg.back_value_mask = ds->stencil.back.compare_mask;
      cfg.front_reference_value = ds->stencil.front.reference;
      cfg.back_reference_value = ds->stencil.back.reference;

      cfg.depth_cull_enable = vk_rasterization_state_depth_clip_enable(rs);
      if (rs->depth_clamp_enable)
         cfg.depth_clamp_mode = MALI_DEPTH_CLAMP_MODE_BOUNDS;

      if (fs)
         cfg.depth_source = pan_depth_source(&fs->info);

      cfg.depth_write_enable = test_z && ds->depth.write_enable;
      cfg.depth_bias_enable = rs->depth_bias.enable;
      cfg.depth_function = test_z ? translate_compare_func(ds->depth.compare_op)
                                  : MALI_FUNC_ALWAYS;
      cfg.depth_units = rs->depth_bias.constant_factor;
      cfg.depth_factor = rs->depth_bias.slope_factor;
      cfg.depth_bias_clamp = rs->depth_bias.clamp;
   }

   draw->zsd = zsd.gpu;
   return VK_SUCCESS;
}

/* Everything in the DCD but the shader environment is shared by all the
 * layers of a draw, so it's packed once and copied in each job. */
static void
prepare_dcd(struct panvk_cmd_buffer *cmdbuf,
            const struct panvk_shader_variant *fs,
            struct panvk_jm_draw *draw)
{
   const struct vk_dynamic_graphics_state *dyns =
      &cmdbuf->vk.dynamic_graphics_state;
   const struct vk_rasterization_state *rs = &dyns->rs;
   enum mesa_prim reduced_prim = u_reduced_prim(draw->info.prim);
   bool alpha_to_coverage = dyns->ms.alpha_to_coverage_enable;
   bool writes_z = writes_depth(cmdbuf);
   bool writes_s = writes_stencil(cmdbuf);
   uint8_t rt_mask = cmdbuf->state.gfx.render.bound_attachments &
                     MESA_VK_RP_ATTACHMENT_ANY_COLOR_BITS;
   uint32_t rt_written = 0, rt_read = 0;
   bool msaa = dyns->ms.rasterization_samples > 1;
   float min_z, max_z;

   if (reduced_prim == MESA_PRIM_LINES &&
       rs->line.mode == VK_LINE_RASTERIZATION_MODE_BRESENHAM) {
      /* From the Vulkan spec:
       *   "When Bresenham lines are being rasterized, sample locations may
       *    all be treated as being at the pixel center (this may affect
       *    attribute and depth interpolation)."
       */
      msaa = false;
   }

   if (fs) {
      rt_written = color_attachment_written_mask(fs, &dyns->cal);
      rt_read = color_attachment_read_mask(fs, &dyns->ial, rt_mask);
   }

   panvk_depth_range(&cmdbuf->state.gfx, &dyns->vp, &min_z, &max_z);

   pan_pack(&draw->dcd, DRAW, cfg) {
      if (fs) {
         enum pan_earlyzs_zs_tilebuf_read zs_read =
            PAN_EARLYZS_ZS_TILEBUF_NOT_READ;

         if (z_attachment_read(fs, &dyns->ial) ||
             s_attachment_read(fs, &dyns->ial))
            zs_read = PAN_EARLYZS_ZS_TILEBUF_READ_NO_OPT;

         cfg.flags_0.allow_forward_pixel_to_kill =
            fs->info.fs.can_fpk && !(rt_mask & ~rt_written) &&
            !(rt_read & rt_written) && !alpha_to_coverage &&
            !cmdbuf->state.gfx.cb.info.any_dest_read;

         cfg.flags_0.allow_forward_pixel_to_be_killed =
            !fs->info.writes_global;

         bool oq = cmdbuf->state.gfx.occlusion_query.mode !=
                   MALI_OCCLUSION_MODE_DISABLED;
         struct pan_earlyzs_state earlyzs =
            pan_earlyzs_get(fs->fs.earlyzs_lut, writes_z || writes_s || oq,
                            alpha_to_coverage, ds_test_always_passes(cmdbuf),
                            zs_read);

         cfg.flags_0.pixel_kill_operation = (enum mali_pixel_kill)earlyzs.kill;
         cfg.flags_0.zs_update_operation = (enum mali_pixel_kill)earlyzs.update;

         /* Use per-sample shading if required by API. Also use it when a
          * blend shader is used with multisampling, as this is handled by a
          * single ST_TILE in the blend shader with the current sample ID,
          * requiring per-sample shading. */
         cfg.flags_0.evaluate_per_sample =
            (fs->info.fs.sample_shading ||
             cmdbuf->state.gfx.cb.info.needs_shader) &&
            dyns->ms.rasterization_samples > 1;

         /* Unlike Bifrost, alpha-to-coverage must be included here. */
         cfg.flags_0.shader_modifies_coverage = fs->info.fs.writes_coverage ||
                                                fs->info.fs.can_discard ||
                                                alpha_to_coverage;

         cfg.blend = draw->blend;
         cfg.blend_count = draw->blend_count;
      } else {
         /* These operations need to be FORCE to benefit from the depth-only
          * pass optimizations. */
         cfg.flags_0.allow_forward_pixel_to_kill = true;
         cfg.flags_0.allow_forward_pixel_to_be_killed = true;
         cfg.flags_0.pixel_kill_operation = MALI_PIXEL_KILL_FORCE_EARLY;
         cfg.flags_0.zs_update_operation = MALI_PIXEL_KILL_FORCE_EARLY;
         cfg.flags_0.overdraw_alpha0 = true;
         cfg.flags_0.overdraw_alpha1 = true;
      }

      if (rs->line.mode == VK_LINE_RASTERIZATION_MODE_BRESENHAM)
         cfg.flags_0.aligned_line_ends = true;

      cfg.flags_0.front_face_ccw =
         rs->front_face == VK_FRONT_FACE_COUNTER_CLOCKWISE;

      /* Points and lines don't have a facing, don't let the cull bits
       * discard them. */
      const bool non_polygon = reduced_prim != MESA_PRIM_TRIANGLES;
      cfg.flags_0.cull_front_face =
         !non_polygon && (rs->cull_mode & VK_CULL_MODE_FRONT_BIT) != 0;
      cfg.flags_0.cull_back_face =
         !non_polygon && (rs->cull_mode & VK_CULL_MODE_BACK_BIT) != 0;

      cfg.flags_0.multisample_enable = msaa;
      cfg.flags_0.occlusion_query = cmdbuf->state.gfx.occlusion_query.mode;
      cfg.flags_0.alpha_to_coverage = alpha_to_coverage;
      cfg.flags_0.scissor_to_bounding_box = true;

      cfg.flags_1.sample_mask = dyns->ms.sample_mask;
      cfg.flags_1.render_target_mask = rt_written;

      /* The vertex packets are allocated by the tiler, which fills the
       * pointer and strides. */
      cfg.vertex_array.packet = true;

      cfg.minimum_z = min_z;
      cfg.maximum_z = max_z;
      cfg.depth_stencil = draw->zsd;
      cfg.occlusion = cmdbuf->state.gfx.occlusion_query.ptr;

      if (fs) {
         cfg.shader.resources = cmdbuf->state.gfx.fs.desc.res_table;
         cfg.shader.shader = panvk_priv_mem_dev_addr(fs->spd);
         cfg.shader.thread_storage = draw->tls;
         cfg.shader.fau = cmdbuf->state.gfx.fs.push_uniforms;
         cfg.shader.fau_count = fs->fau.total_count;
      }
   }
}

static void
emit_scissor(struct panvk_cmd_buffer *cmdbuf, struct mali_scissor_packed *out)
{
   const VkViewport *viewport =
      &cmdbuf->vk.dynamic_graphics_state.vp.viewports[0];
   const VkRect2D *scissor = &cmdbuf->vk.dynamic_graphics_state.vp.scissors[0];

   pan_pack(out, SCISSOR, cfg) {
      /* The spec says "width must be greater than 0.0" */
      assert(viewport->width >= 0);
      int minx = (int)viewport->x;
      int maxx = (int)(viewport->x + viewport->width);

      /* Viewport height can be negative */
      int miny = MIN2((int)viewport->y, (int)(viewport->y + viewport->height));
      int maxy = MAX2((int)viewport->y, (int)(viewport->y + viewport->height));

      assert(scissor->offset.x >= 0 && scissor->offset.y >= 0);
      minx = MAX2(scissor->offset.x, minx);
      miny = MAX2(scissor->offset.y, miny);
      maxx = MIN2(scissor->offset.x + scissor->extent.width, maxx);
      maxy = MIN2(scissor->offset.y + scissor->extent.height, maxy);

      /* Make sure we don't end up with a max < min when width/height is 0 */
      maxx = maxx > minx ? maxx - 1 : maxx;
      maxy = maxy > miny ? maxy - 1 : maxy;

      /* Clamp viewport scissor to valid range */
      cfg.scissor_minimum_x = CLAMP(minx, 0, UINT16_MAX);
      cfg.scissor_minimum_y = CLAMP(miny, 0, UINT16_MAX);
      cfg.scissor_maximum_x = CLAMP(maxx, 0, UINT16_MAX);
      cfg.scissor_maximum_y = CLAMP(maxy, 0, UINT16_MAX);
   }
}

static void
emit_shader_env(struct MALI_SHADER_ENVIRONMENT *cfg, uint64_t res_table,
                uint64_t spd, uint64_t tls, uint64_t fau, uint32_t fau_count)
{
   cfg->resources = res_table;
   cfg->shader = spd;
   cfg->thread_storage = tls;
   cfg->fau = fau;
   cfg->fau_count = fau_count;
}

/* What a MALLOC_VERTEX job doesn't share with the other jobs of its draw
 * call: the resource table and the FAUs of the hardware vertex stage. They
 * differ between layers when the shader reads the layer, and between the
 * draws of an indirect draw call, whose parameters are written by the GPU. */
struct jm_vertex_job_env {
   uint64_t res_table;
   uint64_t fau;
};

/* Fill the MALLOC_VERTEX job of one layer of a draw. info holds the draw
 * parameters to use, which are draw->info except for what jm_draw_emit()
 * substituted. The tiler context of the layer must be current.
 *
 * Layout of the job (v9), for whoever patches it from the GPU, see
 * panlib_patch_malloc_vertex_job():
 *
 *    JOB_HEADER       type, dependencies, next job (jm/panvk_cmd_jobs.h)
 *    PRIMITIVE        draw mode, index type, restart, base vertex offset,
 *                     index (or vertex) count        <- patched
 *    INSTANCE_COUNT                                  <- patched
 *    ALLOCATION       vertex packet/attribute stride
 *    TILER            tiler context of the layer
 *    SCISSOR
 *    PRIMITIVE_SIZE   fixed point size/line width
 *    INDICES          address of the first index     <- patched
 *    DRAW             the DCD, with the fragment shader environment
 *    POSITION         shader environment of the position shader
 *    VARYING          shader environment of the varying shader
 *
 * There is no index buffer size, no first index and no instance offset
 * that we could use: the first index is folded in the INDICES address, the
 * base instance in the per-instance attribute descriptors. */
static void
fill_malloc_vertex_job(struct panvk_cmd_buffer *cmdbuf,
                       const struct panvk_jm_draw *draw,
                       const struct panvk_draw_info *info,
                       const struct jm_vertex_job_env *env, void *job)
{
   struct panvk_batch *batch = cmdbuf->cur_batch;
   const struct panvk_shader_variant *vs = draw->hw_vs;
   const struct panvk_shader_variant *fs = draw->fs;
   const struct vk_dynamic_graphics_state *dyns =
      &cmdbuf->vk.dynamic_graphics_state;
   const struct vk_rasterization_state *rs = &dyns->rs;
   enum mesa_prim reduced_prim = u_reduced_prim(info->prim);
   bool writes_point_size =
      vs->info.vs.writes_point_size && info->prim == MESA_PRIM_POINTS;
   bool fs_reads_prim_id = fs ? fs->info.fs.reads_primitive_id : false;

   /* The varying shader only feeds the fragment shader, skip it if there's
    * no fragment shader. */
   bool secondary_shader = vs->info.vs.secondary_enable && fs != NULL;
   assert(!secondary_shader || panvk_priv_mem_check_alloc(vs->spds.var));

   /* Some sections, or parts of sections, are left untouched below, and the
    * command buffer memory is recycled. Don't let the hardware see stale
    * data there. */
   memset(job, 0, pan_size(MALLOC_VERTEX_JOB));

   pan_section_pack(job, MALLOC_VERTEX_JOB, PRIMITIVE, cfg) {
      cfg.draw_mode = translate_prim(info->prim);
      cfg.index_type = index_size_to_index_type(info->index.index_size);
      if (writes_point_size)
         cfg.point_size_array_format = MALI_POINT_SIZE_ARRAY_FORMAT_FP16;

      cfg.primitive_index_enable = fs_reads_prim_id;

      /* Rotating primitives can change the provoking vertex, and we don't
       * track flat varyings here. Never allow it for now. */
      cfg.allow_rotating_primitives = false;

      cfg.low_depth_cull = cfg.high_depth_cull =
         vk_rasterization_state_depth_clip_enable(rs);
      cfg.secondary_shader = secondary_shader;
      cfg.primitive_restart =
         info->index.index_size && info->index.restart_enable;

      /* Valhall applies the base vertex to both indexed and non-indexed
       * draws, the instance offset is folded in the attributes instead. For
       * indirect draws these are patched by the draw helper. */
      cfg.base_vertex_offset = info->vertex.base;
      cfg.instance_offset = 0;
      cfg.index_count = info->vertex.count;
   }

   pan_section_pack(job, MALLOC_VERTEX_JOB, INSTANCE_COUNT, cfg) {
      cfg.count = info->instance.count;
   }

   pan_section_pack(job, MALLOC_VERTEX_JOB, ALLOCATION, cfg) {
      if (secondary_shader) {
         unsigned sz = vs->info.varyings.formats.generic_size_B;

         cfg.vertex_packet_stride = sz + 16;
         cfg.vertex_attribute_stride = sz;
      } else {
         /* Hardware requirement for "no varyings" */
         cfg.vertex_packet_stride = 16;
         cfg.vertex_attribute_stride = 0;
      }
   }

   pan_section_pack(job, MALLOC_VERTEX_JOB, TILER, cfg) {
      cfg.address = batch->tiler.ctx.valhall.desc;
   }

   emit_scissor(cmdbuf, pan_section_ptr(job, MALLOC_VERTEX_JOB, SCISSOR));

   pan_section_pack(job, MALLOC_VERTEX_JOB, PRIMITIVE_SIZE, cfg) {
      /* If the point size is written, the hardware takes it from the vertex
       * packet. "If maintenance5 is enabled and a value is not written to a
       * variable decorated with PointSize, a value of 1.0 is used as the
       * size of points." */
      if (!writes_point_size) {
         cfg.fixed_sized =
            reduced_prim == MESA_PRIM_LINES ? rs->line.width : 1.0f;
      }
   }

   pan_section_pack(job, MALLOC_VERTEX_JOB, INDICES, cfg) {
      if (info->index.index_size) {
         cfg.address = info->index.buffer_dev_addr +
                       (uint64_t)info->index.offset *
                          info->index.index_size;
      }
   }

   memcpy(pan_section_ptr(job, MALLOC_VERTEX_JOB, DRAW), &draw->dcd,
          pan_size(DRAW));

   const uint64_t pos_spd = info->prim == MESA_PRIM_POINTS
                               ? panvk_priv_mem_dev_addr(vs->spds.pos_points)
                               : panvk_priv_mem_dev_addr(vs->spds.pos_triangles);

   pan_section_pack(job, MALLOC_VERTEX_JOB, POSITION, cfg) {
      emit_shader_env(&cfg, env->res_table, pos_spd, draw->tls, env->fau,
                      vs->fau.total_count);
   }

   if (secondary_shader) {
      /* The varying shader shares the environment of the position shader. */
      pan_section_pack(job, MALLOC_VERTEX_JOB, VARYING, cfg) {
         emit_shader_env(&cfg, env->res_table,
                         panvk_priv_mem_dev_addr(vs->spds.var), draw->tls,
                         env->fau, vs->fau.total_count);
      }
   }
}

static VkResult
prepare_hw_vs_push_uniforms(struct panvk_cmd_buffer *cmdbuf,
                            const struct panvk_shader_variant *vs, bool force)
{
   if (!force && !hw_vs_push_uniforms_dirty(cmdbuf))
      return VK_SUCCESS;

   struct pan_ptr push_uniforms;
   VkResult result = panvk_per_arch(cmd_prepare_gfx_push_uniforms)(
      cmdbuf, vs, &push_uniforms, 1);
   if (result != VK_SUCCESS)
      return result;

   cmdbuf->state.gfx.hw_vs.push_uniforms = push_uniforms.gpu;
   return VK_SUCCESS;
}

static VkResult
prepare_fs_push_uniforms(struct panvk_cmd_buffer *cmdbuf,
                         const struct panvk_shader_variant *fs)
{
   if (!fs ||
       (!fs_user_dirty(cmdbuf) && !gfx_state_dirty(cmdbuf, FS_PUSH_UNIFORMS)))
      return VK_SUCCESS;

   struct pan_ptr push_uniforms;
   VkResult result = panvk_per_arch(cmd_prepare_gfx_push_uniforms)(
      cmdbuf, fs, &push_uniforms, 1);
   if (result != VK_SUCCESS)
      return result;

   cmdbuf->state.gfx.fs.push_uniforms = push_uniforms.gpu;
   return VK_SUCCESS;
}

static uint64_t
vs_sysval_addr(struct panvk_cmd_buffer *cmdbuf,
               const struct panvk_shader_variant *vs, uint32_t sysval_offset,
               bool used)
{
   if (!used)
      return PANVK_MEMORY_SINK;

   return cmdbuf->state.gfx.hw_vs.push_uniforms +
          shader_remapped_sysval_offset(vs, sysval_offset);
}

/* Queue the helper that patches an indirect draw job. Returns the index of
 * the helper job, which is the patcher to pass to panvk_jm_add_patched_job()
 * when queueing the draw job right after. */
static unsigned
emit_indirect_draw_helper(struct panvk_cmd_buffer *cmdbuf,
                          const struct panvk_jm_draw *draw,
                          const struct panvk_draw_info *info,
                          uint64_t job_addr, bool patch_attribs)
{
   struct panvk_batch *batch = cmdbuf->cur_batch;
   const struct panvk_shader_variant *vs = draw->hw_vs;
   struct panvk_precomp_ctx precomp_ctx = panvk_per_arch(precomp_cs)(cmdbuf);
   uint64_t first_vertex_sysval =
      vs_sysval_addr(cmdbuf, vs, sysval_offset(graphics, vs.first_vertex),
                     shader_uses_sysval(vs, graphics, vs.first_vertex));
   uint64_t first_instance_sysval =
      vs_sysval_addr(cmdbuf, vs, sysval_offset(graphics, vs.base_instance),
                     shader_uses_sysval(vs, graphics, vs.base_instance));
   /* The attribute descriptors are in the driver set of the API vertex
    * shader, whatever the hardware vertex stage is. All the layers of a draw
    * share them, so the attribute offsets must only be adjusted once. */
   uint32_t instance_attribs_mask =
      patch_attribs && draw->instance_attrib_strides
         ? cmdbuf->state.gfx.vi.attribs_changing_on_base_instance
         : 0;
   const struct panvk_jm_predicate pred = panvk_jm_cmd_predicate(cmdbuf);

   /* The helper must have finished patching the job before the job manager
    * fetches it, hence PANVK_JM_PATCHER_BARRIER. */
   if (info->index.index_size) {
      const struct panlib_draw_indexed_indirect_helper_args args = {
         .cmd = info->indirect.buffer_dev_addr,
         .job = job_addr,
         .index_buffer = info->index.buffer_dev_addr,
         .first_vertex_sysval = first_vertex_sysval,
         .first_instance_sysval = first_instance_sysval,
         .attribs = cmdbuf->state.gfx.vs.desc.driver_set.dev_addr,
         .attrib_strides = draw->instance_attrib_strides,
         .instance_attribs_mask = instance_attribs_mask,
         .pred_addr = pred.addr,
         .pred_inverted = pred.inverted,
      };
      panlib_draw_indexed_indirect_helper_struct(
         &precomp_ctx, panlib_1d(1), PANVK_JM_PATCHER_BARRIER, args,
         util_logbase2(info->index.index_size));
   } else {
      const struct panlib_draw_indirect_helper_args args = {
         .cmd = info->indirect.buffer_dev_addr,
         .job = job_addr,
         .first_vertex_sysval = first_vertex_sysval,
         .first_instance_sysval = first_instance_sysval,
         .attribs = cmdbuf->state.gfx.vs.desc.driver_set.dev_addr,
         .attrib_strides = draw->instance_attrib_strides,
         .instance_attribs_mask = instance_attribs_mask,
         .pred_addr = pred.addr,
         .pred_inverted = pred.inverted,
      };
      panlib_draw_indirect_helper_struct(&precomp_ctx, panlib_1d(1),
                                         PANVK_JM_PATCHER_BARRIER, args);
   }

   return panvk_jm_last_job(batch);
}

static VkResult
prepare_instance_attrib_strides(struct panvk_cmd_buffer *cmdbuf,
                                struct panvk_jm_draw *draw)
{
   uint32_t attribs = cmdbuf->state.gfx.vi.attribs_changing_on_base_instance;

   draw->instance_attrib_strides = 0;
   if (!draw->info.indirect.buffer_dev_addr || !attribs)
      return VK_SUCCESS;

   const struct vk_dynamic_graphics_state *dyns =
      &cmdbuf->vk.dynamic_graphics_state;
   const struct vk_vertex_input_state *vi = dyns->vi;
   struct pan_ptr strides = panvk_cmd_alloc_dev_mem(
      cmdbuf, desc, MAX_VS_ATTRIBS * sizeof(uint32_t), sizeof(uint32_t));
   uint32_t *strides_cpu = strides.cpu;

   if (!strides.gpu)
      return VK_ERROR_OUT_OF_DEVICE_MEMORY;

   memset(strides_cpu, 0, MAX_VS_ATTRIBS * sizeof(uint32_t));
   u_foreach_bit(i, attribs)
      strides_cpu[i] = dyns->vi_binding_strides[vi->attributes[i].binding];

   draw->instance_attrib_strides = strides.gpu;
   return VK_SUCCESS;
}

/* The part of the draw state that is tied to the render target and only
 * needed if something gets rasterized: provoking vertex mode, sample count
 * and the framebuffer descriptor of the batch. */
static VkResult
prepare_raster_target(struct panvk_cmd_buffer *cmdbuf)
{
   const struct vk_rasterization_state *rs =
      &cmdbuf->vk.dynamic_graphics_state.rs;
   struct panvk_batch *batch = cmdbuf->cur_batch;

   if (cmdbuf->state.gfx.vk_meta) {
      /* vk_meta doesn't care about the provoking vertex mode, we should use
       * the same mode that the application uses. */
      set_provoking_vertex_mode(cmdbuf, U_TRISTATE_UNSET);
   } else {
      set_provoking_vertex_mode(
         cmdbuf, u_tristate_make(rs->provoking_vertex ==
                                 VK_PROVOKING_VERTEX_MODE_FIRST_VERTEX_EXT));
   }

   {
      ASSERTED const struct pan_fb_layout *fb =
         &cmdbuf->state.gfx.render.fb.layout;
      uint32_t *nr_samples = &cmdbuf->state.gfx.render.fb.nr_samples;
      uint32_t rasterization_samples =
         cmdbuf->vk.dynamic_graphics_state.ms.rasterization_samples;

      /* If there's no attachment, and the FB descriptor hasn't been allocated
       * yet, we patch nr_samples to match rasterization_samples, otherwise, we
       * make sure those two numbers match. */
      if (!batch->fb.desc.gpu && !cmdbuf->state.gfx.render.bound_attachments) {
         assert(rasterization_samples > 0);
         *nr_samples = rasterization_samples;
      } else {
         assert(rasterization_samples == *nr_samples);
      }

      assert(fb->sample_count == 0 ||
             fb->sample_count == cmdbuf->state.gfx.render.fb.nr_samples);
   }

   VkResult result = panvk_per_arch(cmd_alloc_fb_desc)(cmdbuf);
   if (result != VK_SUCCESS)
      return result;

   panvk_per_arch(cmd_select_tile_size)(cmdbuf);
   return VK_SUCCESS;
}

/* Whether the draw does something that is visible even if nothing gets
 * rasterized: capturing transform feedback, counting for a pipeline
 * statistics or primitives generated query, writing memory from a
 * pre-rasterization stage. None of that exists on this path. Features
 * that add such an effect must report it here, otherwise draws with
 * rasterizerDiscardEnable are dropped as a whole, and they must queue their
 * own jobs between jm_draw_prepare() and jm_draw_emit() (the latter queues
 * nothing when draw->skip_raster is set). */
static bool
jm_draw_has_pre_raster_effects(UNUSED const struct panvk_cmd_buffer *cmdbuf)
{
   return false;
}

bool
panvk_per_arch(jm_draw_prepare)(struct panvk_cmd_buffer *cmdbuf,
                                struct panvk_jm_draw *draw)
{
   const struct panvk_shader_variant *vs = get_hw_vs(cmdbuf);
   const struct vk_rasterization_state *rs =
      &cmdbuf->vk.dynamic_graphics_state.rs;
   const bool indirect = draw->info.indirect.buffer_dev_addr != 0;
   VkResult result;

   /* If the hardware vertex stage has no shader, nothing generates
    * positions, skip the draw. */
   if (!panvk_priv_mem_check_alloc(vs->spds.pos_triangles))
      return false;

   /* With rasterization discarded only the stages that have an effect of
    * their own are left, and there may be none. */
   draw->skip_raster = rs->rasterizer_discard_enable;
   if (draw->skip_raster && !jm_draw_has_pre_raster_effects(cmdbuf))
      return false;

   /* Valhall only has memory-allocated IDVS on JM. */
   assert(vs->info.vs.idvs);

   /* Needs to be done before get_fs() is called because it depends on
    * fs.required being initialized. */
   cmdbuf->state.gfx.fs.required =
      fs_required(&cmdbuf->state.gfx, &cmdbuf->vk.dynamic_graphics_state);

   const struct panvk_shader_variant *fs =
      panvk_shader_only_variant(get_fs(cmdbuf));
   const uint32_t view_mask = cmdbuf->state.gfx.render.view_mask;

   draw->hw_vs = vs;
   draw->fs = fs;
   draw->view_mask = view_mask;
   draw->hw_vs_uses_layer_id = shader_uses_sysval(vs, graphics, layer_id);
   draw->emitted = 0;
   draw->vs_desc_patched = false;

   /* The draw is replayed for each view with multiview. Without multiview,
    * primitives only go to layer 0 unless the vertex shader writes
    * gl_Layer, in which case we replay it on all layers and let the shader
    * filter out the primitives that don't belong to the current layer. */
   draw->layer_count = view_mask ? util_bitcount(view_mask)
                                 : (draw->hw_vs_uses_layer_id
                                       ? cmdbuf->state.gfx.render.layer_count
                                       : 1);

   /* Each jm_draw_emit() queues up to two jobs per layer (the indirect
    * helper and the draw). They must land in the same batch as the jobs the
    * caller queues for this draw, and nothing that is prepared below
    * survives a batch split. */
   const uint32_t raster_jobs =
      draw->skip_raster ? 0 : MAX2(draw->max_emits, 1) * 2 * draw->layer_count;
   struct panvk_batch *batch =
      panvk_jm_reserve_jobs(cmdbuf, raster_jobs + draw->extra_jobs);

   if (!draw->skip_raster) {
      result = prepare_raster_target(cmdbuf);
      if (result != VK_SUCCESS)
         return false;
   }

   result = panvk_per_arch(cmd_alloc_tls_desc)(cmdbuf, true);
   if (result != VK_SUCCESS)
      return false;

   draw->tls = batch->tls.gpu;

   /* Indirect draws get the base instance from the GPU, the per-instance
    * attributes are patched by the helper instead. */
   if (cmdbuf->state.gfx.vi.base_instance != draw->info.instance.base) {
      cmdbuf->state.gfx.vi.base_instance = draw->info.instance.base;
      gfx_state_set_dirty(cmdbuf, BASE_INSTANCE);
   }

   result = prepare_descs(cmdbuf, indirect);
   if (result != VK_SUCCESS)
      return false;

   result = prepare_instance_attrib_strides(cmdbuf, draw);
   if (result != VK_SUCCESS)
      return false;

   batch->tlsinfo.tls.size = MAX3(vs->info.tls_size, fs ? fs->info.tls_size : 0,
                                  batch->tlsinfo.tls.size);

   /* The blend descriptors feed the fragment shader sysvals, so they come
    * before cmd_prepare_draw_sysvals(). */
   if (!draw->skip_raster) {
      result = prepare_blend(cmdbuf, fs, draw);
      if (result != VK_SUCCESS)
         return false;

      result = prepare_zsd(cmdbuf, fs, draw);
      if (result != VK_SUCCESS)
         return false;
   }

   panvk_per_arch(cmd_prepare_draw_sysvals)(cmdbuf, &draw->info, fs);

   if (!draw->skip_raster) {
      result = prepare_fs_push_uniforms(cmdbuf, fs);
      if (result != VK_SUCCESS)
         return false;

      prepare_dcd(cmdbuf, fs, draw);
   }

   return true;
}

VkResult
panvk_per_arch(jm_draw_emit)(struct panvk_cmd_buffer *cmdbuf,
                             struct panvk_jm_draw *draw)
{
   struct panvk_batch *batch = cmdbuf->cur_batch;
   const struct panvk_shader_variant *vs = draw->hw_vs;
   const bool indirect = draw->info.indirect.buffer_dev_addr != 0;
   struct panvk_draw_info info = draw->info;
   VkResult result;

   assert(draw->emitted < MAX2(draw->max_emits, 1));

   /* Nothing gets rasterized. What the draw still does, if anything, was
    * queued by the caller. */
   if (draw->skip_raster) {
      draw->emitted++;
      return VK_SUCCESS;
   }

   /* jm_draw_prepare() baked those in the descriptors. */
   assert(info.instance.base == (int32_t)cmdbuf->state.gfx.vi.base_instance);
   assert((draw->instance_attrib_strides != 0) ==
          (indirect &&
           cmdbuf->state.gfx.vi.attribs_changing_on_base_instance != 0));

   if (draw->emitted > 0) {
      /* jm_draw_prepare() only knew about the parameters of the first draw,
       * refresh the sysvals that carry draw parameters. */
      panvk_per_arch(cmd_prepare_draw_sysvals)(cmdbuf, &info, draw->fs);

      /* The helper of the previous indirect draw added its base instance
       * to the per-instance attribute offsets, this one needs pristine
       * attribute descriptors. */
      if (draw->vs_desc_patched) {
         result = prepare_vs_desc(cmdbuf, true);
         if (result != VK_SUCCESS)
            return result;

         draw->vs_desc_patched = false;
      }
   }

   draw->emitted++;

   /* With nullDescriptor and maintenance6, a null index buffer reads as
    * zero indices. v9 has no index buffer size to make the hardware do
    * that, so feed it zeroed 8-bit indices instead. Indirect draws with a
    * null index buffer are dropped in CmdDrawIndexedIndirect(). */
   if (info.index.index_size && !info.index.buffer_dev_addr && !indirect) {
      struct pan_ptr zeros =
         panvk_cmd_alloc_dev_mem(cmdbuf, desc, info.vertex.count, 64);
      if (!zeros.gpu)
         return VK_ERROR_OUT_OF_DEVICE_MEMORY;

      memset(zeros.cpu, 0, info.vertex.count);
      info.index.buffer_dev_addr = zeros.gpu;
      info.index.index_size = 1;
      info.index.offset = 0;
   }

   uint32_t remaining_views = draw->view_mask;
   for (uint32_t i = 0; i < draw->layer_count; i++) {
      const uint32_t layer = draw->view_mask ? u_bit_scan(&remaining_views) : i;
      bool force_vs_push_uniforms = indirect;

      if (draw->hw_vs_uses_layer_id &&
          cmdbuf->state.gfx.sysvals.layer_id != (int32_t)layer) {
         cmdbuf->state.gfx.sysvals.layer_id = layer;
         force_vs_push_uniforms = true;
      }

      /* Indirect draws get their VS sysvals patched on the GPU, give them
       * their own copy. */
      result =
         prepare_hw_vs_push_uniforms(cmdbuf, vs, force_vs_push_uniforms);
      if (result != VK_SUCCESS)
         return result;

      result = panvk_per_arch(cmd_prepare_tiler_context)(cmdbuf, layer);
      if (result != VK_SUCCESS)
         return result;

      struct pan_ptr job = panvk_cmd_alloc_desc(cmdbuf, MALLOC_VERTEX_JOB);
      if (!job.gpu)
         return VK_ERROR_OUT_OF_DEVICE_MEMORY;

      const struct jm_vertex_job_env env = {
         .res_table = get_hw_vs_desc_state(cmdbuf)->res_table,
         .fau = cmdbuf->state.gfx.hw_vs.push_uniforms,
      };

      fill_malloc_vertex_job(cmdbuf, draw, &info, &env, job.cpu);

      if (indirect) {
         /* All the layers share the attribute descriptors, only the first
          * helper adjusts them. */
         unsigned helper =
            emit_indirect_draw_helper(cmdbuf, draw, &info, job.gpu, i == 0);

         panvk_jm_add_patched_job(batch, MALI_JOB_TYPE_MALLOC_VERTEX, 0,
                                  helper, 0, &job);
      } else {
         panvk_jm_add_job(batch, MALI_JOB_TYPE_MALLOC_VERTEX, 0, 0, 0, &job);
      }
   }

   if (draw->instance_attrib_strides)
      draw->vs_desc_patched = true;

   return VK_SUCCESS;
}

void
panvk_per_arch(jm_draw_finish)(struct panvk_cmd_buffer *cmdbuf,
                               const struct panvk_jm_draw *draw)
{
   const bool indirect = draw->info.indirect.buffer_dev_addr != 0;

   clear_dirty_after_draw(cmdbuf);

   if (indirect) {
      /* The GPU patched the VS sysvals and maybe the per-instance attribute
       * offsets, don't let the next draw reuse them. */
      hw_vs_push_uniforms_set_dirty(cmdbuf);
      gfx_state_set_dirty(cmdbuf, BASE_INSTANCE);
   }
}

static void
panvk_cmd_draw(struct panvk_cmd_buffer *cmdbuf, struct panvk_jm_draw *draw)
{
   if (!panvk_per_arch(jm_draw_prepare)(cmdbuf, draw))
      return;

   if (panvk_per_arch(jm_draw_emit)(cmdbuf, draw) != VK_SUCCESS)
      return;

   panvk_per_arch(jm_draw_finish)(cmdbuf, draw);
}

VKAPI_ATTR void VKAPI_CALL
panvk_per_arch(CmdDraw)(VkCommandBuffer commandBuffer, uint32_t vertexCount,
                        uint32_t instanceCount, uint32_t firstVertex,
                        uint32_t firstInstance)
{
   VK_FROM_HANDLE(panvk_cmd_buffer, cmdbuf, commandBuffer);

   if (instanceCount == 0 || vertexCount == 0)
      return;

   /* gl_BaseVertexARB is a signed integer, and it should expose the value of
    * firstVertex in a non-indexed draw. */
   assert(firstVertex < INT32_MAX);

   /* gl_BaseInstance is a signed integer, and it should expose the value of
    * firstInstance. */
   assert(firstInstance < INT32_MAX);

   struct panvk_jm_draw draw = {
      .info = {
         .vertex.base = firstVertex,
         .vertex.count = vertexCount,
         .instance.base = firstInstance,
         .instance.count = instanceCount,
         .prim = panvk_get_client_prim(cmdbuf),
      },
   };

   panvk_cmd_draw(cmdbuf, &draw);
}

VKAPI_ATTR void VKAPI_CALL
panvk_per_arch(CmdDrawIndexed)(VkCommandBuffer commandBuffer,
                               uint32_t indexCount, uint32_t instanceCount,
                               uint32_t firstIndex, int32_t vertexOffset,
                               uint32_t firstInstance)
{
   VK_FROM_HANDLE(panvk_cmd_buffer, cmdbuf, commandBuffer);

   if (instanceCount == 0 || indexCount == 0)
      return;

   /* gl_BaseInstance is a signed integer, and it should expose the value of
    * firstInstance. */
   assert(firstInstance < INT32_MAX);

   /* Unlike Bifrost, the hardware consumes the index buffer directly, so
    * there's no need to look for the index range. */
   struct panvk_jm_draw draw = {
      .info = {
         .index = panvk_draw_info_index(cmdbuf, firstIndex),
         .vertex.base = vertexOffset,
         .vertex.count = indexCount,
         .instance.base = firstInstance,
         .instance.count = instanceCount,
         .prim = panvk_get_client_prim(cmdbuf),
      },
   };

   panvk_cmd_draw(cmdbuf, &draw);
}

VKAPI_ATTR void VKAPI_CALL
panvk_per_arch(CmdDrawIndirect)(VkCommandBuffer commandBuffer, VkBuffer _buffer,
                                VkDeviceSize offset, uint32_t drawCount,
                                uint32_t stride)
{
   VK_FROM_HANDLE(panvk_cmd_buffer, cmdbuf, commandBuffer);
   VK_FROM_HANDLE(panvk_buffer, buffer, _buffer);

   if (drawCount == 0)
      return;

   /* multiDrawIndirect is not exposed on JM. */
   assert(drawCount == 1);

   /* The counts are patched on the GPU, but the instance count must be
    * non-zero for the job to be considered valid if the helper leaves it
    * untouched. */
   struct panvk_jm_draw draw = {
      .info = {
         .vertex.count = 1,
         .instance.count = 1,
         .indirect.buffer_dev_addr = panvk_buffer_gpu_ptr(buffer, offset),
         .indirect.draw_count = drawCount,
         .indirect.stride = stride,
         .prim = panvk_get_client_prim(cmdbuf),
      },
   };

   panvk_cmd_draw(cmdbuf, &draw);
}

VKAPI_ATTR void VKAPI_CALL
panvk_per_arch(CmdDrawIndexedIndirect)(VkCommandBuffer commandBuffer,
                                       VkBuffer _buffer, VkDeviceSize offset,
                                       uint32_t drawCount, uint32_t stride)
{
   VK_FROM_HANDLE(panvk_cmd_buffer, cmdbuf, commandBuffer);
   VK_FROM_HANDLE(panvk_buffer, buffer, _buffer);

   /* A null index buffer (maintenance6 + nullDescriptor) reads as zero
    * indices, so every primitive is degenerate except points. The index
    * count is only known by the GPU here, so drop the draw instead of
    * sizing zeroed indices for it. This is wrong for point lists.
    *
    * TODO: let the indirect helper clamp the count to a zeroed buffer.
    */
   if (drawCount == 0 || cmdbuf->state.gfx.ib.size == 0)
      return;

   /* multiDrawIndirect is not exposed on JM. */
   assert(drawCount == 1);

   struct panvk_jm_draw draw = {
      .info = {
         .index = panvk_draw_info_index(cmdbuf, 0),
         .vertex.count = 1,
         .instance.count = 1,
         .indirect.buffer_dev_addr = panvk_buffer_gpu_ptr(buffer, offset),
         .indirect.draw_count = drawCount,
         .indirect.stride = stride,
         .prim = panvk_get_client_prim(cmdbuf),
      },
   };

   panvk_cmd_draw(cmdbuf, &draw);
}

VKAPI_ATTR void VKAPI_CALL
panvk_per_arch(CmdBeginRendering)(VkCommandBuffer commandBuffer,
                                  const VkRenderingInfo *pRenderingInfo)
{
   VK_FROM_HANDLE(panvk_cmd_buffer, cmdbuf, commandBuffer);
   struct panvk_cmd_graphics_state *state = &cmdbuf->state.gfx;
   bool resuming = pRenderingInfo->flags & VK_RENDERING_RESUMING_BIT;

   /* When resuming from a suspended pass, the state should be unchanged. */
   if (resuming && cmdbuf->cur_batch) {
      state->render.flags = pRenderingInfo->flags;
   } else {
      /* If we're not resuming, cur_batch should be NULL.  However, this
       * currently isn't true because of how events are implemented.
       *
       * XXX: Rewrite events to not close and open batch and add an assert here.
       */
      if (cmdbuf->cur_batch)
         panvk_per_arch(cmd_close_batch)(cmdbuf);

      panvk_per_arch(cmd_init_render_state)(cmdbuf, pRenderingInfo);
      cmdbuf->state.gfx.render.fb.needs_load = !resuming;
   }

   if (!cmdbuf->cur_batch)
      panvk_per_arch(cmd_open_batch)(cmdbuf);
}

VKAPI_ATTR void VKAPI_CALL
panvk_per_arch(CmdEndRendering2KHR)(
   VkCommandBuffer commandBuffer,
   UNUSED const VkRenderingEndInfoKHR *pRenderingEndInfo)
{
   VK_FROM_HANDLE(panvk_cmd_buffer, cmdbuf, commandBuffer);

   if (!(cmdbuf->state.gfx.render.flags & VK_RENDERING_SUSPENDING_BIT)) {
      const struct pan_fb_load *fb_load = &cmdbuf->state.gfx.render.fb.load;
      bool always_load = fb_load->z.always || fb_load->s.always;
      for (unsigned rt = 0; rt < PAN_MAX_RTS; rt++) {
         if (fb_load->rts[rt].always)
            always_load = true;
      }

      if (always_load)
         panvk_per_arch(cmd_alloc_fb_desc)(cmdbuf);

      cmdbuf->state.gfx.render.fb.needs_store = true;

      panvk_per_arch(cmd_close_batch)(cmdbuf);
      cmdbuf->cur_batch = NULL;
      panvk_per_arch(cmd_meta_resolve_attachments)(cmdbuf);
   }
}
