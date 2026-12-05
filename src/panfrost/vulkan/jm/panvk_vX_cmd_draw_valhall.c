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
 * Several viewports work the same way. A job has a single scissor and the
 * viewport transform is done by the vertex stage, so when that stage writes
 * gl_ViewportIndex, the draw is also replayed for each viewport, with the
 * scissor, viewport transform and depth range of that viewport, and
 * gl_ViewportIndex writes are a primitive filter on the viewport_id sysval.
 * A draw then has one job per viewport and layer, see
 * jm_draw_viewport_count(). The "Scissor array enable" bit of the v9
 * Primitive descriptor stays clear: the code makes no assumption about where
 * that bit takes its scissors from.
 *
 * The primitives of a replayed draw reach the rasterizer viewport by
 * viewport, not in primitive order: where two viewports share samples, the
 * depth/stencil tests and blending of those samples see the primitives in
 * another order than the one the specification asks for.
 *
 * A draw goes through three stages (see struct panvk_jm_draw in
 * jm/panvk_cmd_buffer.h):
 *
 *  - jm_draw_prepare() does what doesn't depend on the vertex/index range of
 *    the draw: shaders, layers and viewports of the draw, job index
 *    reservation, framebuffer/TLS, descriptors, blend, depth/stencil,
 *    sysvals, DCD.
 *  - jm_draw_emit() queues the jobs: for each viewport and layer, the FAUs
 *    of the hardware vertex stage, the tiler context, the MALLOC_VERTEX job
 *    and, for indirect draws, the helper that patches it.
 *  - jm_draw_finish() does the dirty state tracking.
 *
 * When rasterization is discarded, draw->skip_raster is set: prepare leaves
 * out what only the rasterizer needs and emit queues nothing. Such a draw is
 * only kept if something else gives it an effect, see
 * jm_draw_has_pre_raster_effects().
 *
 * Job chain of a draw, in queueing order ("dep" is dependency slot 1, the
 * tiler chain takes slot 2, "SP" is Suppress Prefetch, see
 * jm/panvk_cmd_jobs.h):
 *
 *    direct:    MALLOC_VERTEX(layer 0), MALLOC_VERTEX(layer 1), ...
 *    indirect:  COMPUTE helper(SP),
 *               MALLOC_VERTEX(draw 0, layer 0, dep = helper, SP),
 *               MALLOC_VERTEX(draw 0, layer 1, dep = helper, SP), ...
 *               MALLOC_VERTEX(draw 1, layer 0, dep = helper, SP), ...
 *               MALLOC_VERTEX(last draw, last layer, dep = helper)
 *
 * With several viewports, "layer" stands for the jobs of a draw, the layers
 * of viewport 0 first, then those of viewport 1, and so on.
 *
 * With conditional rendering (VK_EXT_conditional_rendering) the helper of an
 * indirect draw also checks the predicate, and a direct draw becomes
 *
 *    direct:    [COMPUTE predicate patcher(SP)],
 *               MALLOC_VERTEX(layer 0, dep = patcher, SP),
 *               MALLOC_VERTEX(layer 1, dep = patcher, SP), ...
 *
 * where consecutive draws share the patcher, see rule 6 of
 * jm/panvk_cmd_jobs.h.
 *
 * Draw parameters that only the GPU knows
 * ---------------------------------------
 *
 * The parameters of an indirect draw are in a buffer the CPU must not read,
 * and the hardware can't fetch them by itself. The CPU emits complete jobs
 * with placeholder counts, and one compute job, the helper
 * (panlib_draw_indirect_array_helper in libpan/draw_helper.cl, one invocation
 * per draw), completes them before they run. For each draw it writes:
 *
 *  - in each of the draw's jobs (one per layer and viewport, next to each
 *    other in an array): the job type (Null if there's nothing to draw),
 *    index/vertex count, base vertex, instance count, address of the first
 *    index;
 *  - in the FAUs of the hardware vertex stage: gl_BaseVertex,
 *    gl_BaseInstance and gl_DrawID. Each draw has its own FAU block(s),
 *    see prepare_indirect_hw_vs_faus();
 *  - in the attribute descriptors: the offset of per-instance attributes,
 *    which depends on the base instance. Each draw has its own copy of the VS
 *    driver set and resource table then (gfx.vs.desc_repeat_count), see
 *    prepare_vs_desc().
 *
 * The same mechanism serves draws whose command is written by an earlier job
 * of the batch (geometry and tessellation emulation): hand jm_draw_emit() an
 * indirect draw whose command is poly_geometry_params::draw and whose index
 * buffer is the poly heap, see the kernel's comment.
 */

#include "genxml/gen_macros.h"

#include "panvk_buffer.h"
#include "panvk_clip_distance.h"
#include "panvk_cmd_alloc.h"
#include "panvk_cmd_buffer.h"
#include "panvk_cmd_desc_state.h"
#include "panvk_cmd_draw.h"
#include "panvk_cmd_jobs.h"
#include "panvk_cmd_meta.h"
#include "panvk_cmd_poly.h"
#include "panvk_cmd_precomp.h"
#include "panvk_device.h"
#include "panvk_entrypoints.h"
#include "panvk_image.h"
#include "panvk_image_view.h"
#include "panvk_instance.h"
#include "panvk_meta.h"
#include "panvk_priv_bo.h"
#include "panvk_robust2.h"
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

/* With nullDescriptor and maintenance6, a null index buffer reads as zero
 * indices. v9 has no index buffer size to make the hardware do that, so such
 * draws are fed zeroed 8-bit indices instead. A direct draw knows how many
 * it needs. An indirect one doesn't, it gets this many and the helper clamps
 * the index count to what is left of them after firstIndex. Only point
 * lists can tell (everything else is degenerate with a single vertex), and
 * only by the number of points drawn on top of each other. */
#define PANVK_JM_NULL_INDEX_COUNT 4096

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

/* Give the tiler contexts of the current batch another provoking vertex
 * mode. The framebuffer descriptors follow when the batch is closed. */
static void
set_tiler_provoking_vertex(struct panvk_cmd_buffer *cmdbuf, bool first)
{
   struct panvk_batch *batch = cmdbuf->cur_batch;
   struct mali_tiler_context_packed *ctxs = batch->tiler.ctx_descs.cpu;

   pan_unpack(&batch->tiler.ctx_templ, TILER_CONTEXT, ctx);
   ctx.first_provoking_vertex = first;
   pan_pack(&batch->tiler.ctx_templ, TILER_CONTEXT, cfg) {
      cfg = ctx;
   }

   for (uint32_t i = 0; i < cmdbuf->state.gfx.render.layer_count; i++)
      memcpy(&ctxs[i], &batch->tiler.ctx_templ, sizeof(*ctxs));
}

/* All the draws of a batch share the provoking vertex mode of its tiler
 * contexts and framebuffer descriptors. A draw that wants the other mode
 * after the batch got its tiler contexts starts a new batch: the render pass
 * goes on there, its attachments stored and loaded again as after a barrier.
 * This lets the mode change within a render pass, from one pipeline to the
 * next or through vkCmdSetProvokingVertexModeEXT().
 *
 * vk_meta draws don't depend on the mode, they take the one of the batch.
 * While a batch has nothing else, its tiler contexts change mode in place
 * instead: a clear of the attachments in front of the draws doesn't cost a
 * new batch.
 *
 * Call this before anything of the draw is queued: it may close the current
 * batch. */
static void
split_batch_on_provoking_vertex_change(struct panvk_cmd_buffer *cmdbuf)
{
   struct panvk_cmd_graphics_state *state = &cmdbuf->state.gfx;
   struct panvk_batch *batch = cmdbuf->cur_batch;

   if (state->vk_meta ||
       state->render.first_provoking_vertex == U_TRISTATE_UNSET)
      return;

   /* Draws with rasterization discarded don't reach the tiler: they keep
    * the mode of the batch. */
   if (cmdbuf->vk.dynamic_graphics_state.rs.rasterizer_discard_enable)
      return;

   const enum u_tristate first_provoking_vertex = u_tristate_make(
      cmdbuf->vk.dynamic_graphics_state.rs.provoking_vertex ==
      VK_PROVOKING_VERTEX_MODE_FIRST_VERTEX_EXT);

   if (state->render.first_provoking_vertex == first_provoking_vertex)
      return;

   if (batch && batch->tiler.ctx_descs.gpu) {
      if (batch->has_app_draws) {
         panvk_per_arch(cmd_close_batch)(cmdbuf);
         panvk_per_arch(cmd_open_batch)(cmdbuf);
      } else {
         set_tiler_provoking_vertex(cmdbuf,
                                    first_provoking_vertex == U_TRISTATE_YES);
      }
   }

   state->render.first_provoking_vertex = first_provoking_vertex;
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
 * hardware vertex stage unless a geometry or tessellation shader is bound.
 *
 * repeat_count identical sets are emitted next to each other,
 * driver_set.size bytes apart, for the draws of an indirect draw call whose
 * attribute descriptors are patched by the GPU. */
static VkResult
prepare_vs_driver_set(struct panvk_cmd_buffer *cmdbuf, uint32_t repeat_count)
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

   /* The layout of the set is fixed, but the vertex shader only loads the
    * attribute descriptors of the inputs it reads, and the indirect draw
    * helper only patches those of the vertex input state: the slots above
    * both are left as they are. */
   const struct panvk_shader *vs = cmdbuf->state.gfx.vs.shader;
   uint64_t inputs_read = 0;
   for (unsigned v = 0; v < panvk_shader_num_variants(MESA_SHADER_VERTEX); v++)
      inputs_read |= vs->variants[v].info.attributes_read;

   const uint32_t attrib_count =
      MIN2(util_last_bit(vi->attributes_valid |
                         (uint32_t)(inputs_read >> VERT_ATTRIB_GENERIC0)),
           MAX_VS_ATTRIBS);

   const struct panvk_descriptor_state *desc_state =
      &cmdbuf->state.gfx.desc_state;
   struct pan_ptr driver_set = panvk_cmd_alloc_dev_mem(
      cmdbuf, desc, repeat_count * desc_count * PANVK_DESCRIPTOR_SIZE,
      PANVK_DESCRIPTOR_SIZE);
   struct panvk_opaque_desc *descs = driver_set.cpu;

   if (!driver_set.gpu)
      return VK_ERROR_OUT_OF_DEVICE_MEMORY;

   for (uint32_t r = 0; r < repeat_count; r++) {
      for (uint32_t i = 0; i < attrib_count; i++) {
         if (vi->attributes_valid & BITFIELD_BIT(i)) {
            emit_vs_attrib(cmdbuf, i, vb_offset,
                           (struct mali_attribute_packed *)(&descs[i]));
         } else {
            /* Write a specialized AttributeDescriptor and rely on OOB
             * behavior */
            pan_cast_and_pack(&descs[i], ATTRIBUTE, cfg) {
               cfg.table = 17; /* Invalid table, ensuring OOB access */
               cfg.format = (MALI_R16F << 12) | MALI_RGB_COMPONENT_ORDER_RGBA;
            }
         }
      }

      /* pandecode decodes every slot of the resource table entry: zero the
       * unused ones so that recycled descriptor pool memory holds valid null
       * descriptors when tracing or dumping. */
      if ((PANVK_DEBUG(TRACE) || PANVK_DEBUG(DUMP)) &&
          attrib_count < MAX_VS_ATTRIBS)
         memset(&descs[attrib_count], 0,
                (MAX_VS_ATTRIBS - attrib_count) * sizeof(*descs));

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

      descs += desc_count;
   }

   vs_desc_state->driver_set.dev_addr = driver_set.gpu;
   vs_desc_state->driver_set.size = desc_count * PANVK_DESCRIPTOR_SIZE;
   return VK_SUCCESS;
}

/* Whether the hardware vertex stage is the API vertex shader, i.e. whether
 * the MALLOC_VERTEX jobs are what consumes the vertex attributes. */
static bool
hw_vs_is_api_vs(struct panvk_cmd_buffer *cmdbuf)
{
   return get_hw_vs_desc_state(cmdbuf) == &cmdbuf->state.gfx.vs.desc;
}

/* The draw the API vertex shader and its attributes go by: the draw of the
 * application, which is not draw->info when that one was generated for the
 * rasterizer (see panvk_jm_draw::api_info). */
static const struct panvk_draw_info *
jm_draw_api_info(const struct panvk_jm_draw *draw)
{
   return draw->api_info ? draw->api_info : &draw->info;
}

/* Whether the per-instance attribute descriptors of an indirect draw call
 * are completed by the GPU, see the top of the file. indirect is about the
 * draw of the application.
 *
 * Who does it depends on who consumes the attributes. When the hardware
 * vertex stage is the API vertex shader, the helper of the draw does, see
 * hw_vs_attribs_gpu_patched(). With a geometry or tessellation shader, the
 * hardware vertex stage has no vertex attributes and the command it draws
 * from is a generated one, with a zero base instance: whoever runs the API
 * vertex shader has to see to it (jm/panvk_vX_cmd_draw_poly.c dispatches
 * the helper with jobs_per_draw = 0 to do just that). */
static bool
gpu_patches_instance_attribs(struct panvk_cmd_buffer *cmdbuf, bool indirect)
{
   return indirect &&
          cmdbuf->state.gfx.vi.attribs_changing_on_base_instance != 0;
}

/* Whether the helper of an indirect draw patches the attribute descriptors
 * the MALLOC_VERTEX jobs read. draw->instance_attribs says that the GPU
 * patches them at all. */
static bool
hw_vs_attribs_gpu_patched(struct panvk_cmd_buffer *cmdbuf,
                          const struct panvk_jm_draw *draw)
{
   return draw->instance_attribs != 0 && hw_vs_is_api_vs(cmdbuf);
}

/* Whether the driver set of the API vertex shader must be rebuilt. Of the
 * bound descriptor sets, it only holds copies of the dynamic buffers: binding
 * other sets is only a matter of resource table for a shader that has none. */
static bool
vs_driver_set_dirty(struct panvk_cmd_buffer *cmdbuf, bool indirect)
{
   /* Indirect draws patch the per-instance attribute offsets on the GPU, so
    * they need their own copy of the descriptors. */
   if (cmdbuf->state.gfx.vi.attribs_changing_on_base_instance &&
       (indirect || gfx_state_dirty(cmdbuf, BASE_INSTANCE)))
      return true;

   if (dyn_gfx_state_dirty(cmdbuf, VI) ||
       dyn_gfx_state_dirty(cmdbuf, VI_BINDINGS_VALID) ||
       dyn_gfx_state_dirty(cmdbuf, VI_BINDING_STRIDES) ||
       gfx_state_dirty(cmdbuf, VB) || gfx_state_dirty(cmdbuf, VS))
      return true;

   return gfx_state_dirty(cmdbuf, DESC_STATE) &&
          cmdbuf->state.gfx.vs.shader->desc_info.dyn_bufs.count > 0;
}

/* Driver set and resource table of the API vertex shader. info is the draw
 * (or array of indirect draws) of the application they are prepared for. */
static VkResult
prepare_vs_desc(struct panvk_cmd_buffer *cmdbuf,
                const struct panvk_draw_info *info)
{
   struct panvk_shader_desc_state *vs_desc_state = &cmdbuf->state.gfx.vs.desc;
   const bool indirect = info->indirect.buffer_dev_addr != 0;

   prepare_vi(cmdbuf);

   if (vs_driver_set_dirty(cmdbuf, indirect)) {
      /* When the GPU writes the per-instance attribute offsets, each draw of
       * the call may end up with different ones: give each of them its own
       * driver set, and its own resource table to point to it. Draw i uses
       * res_table + i * (panvk_shader_res_table_count() * pan_size(RESOURCE))
       * and driver_set.dev_addr + i * driver_set.size.
       *
       * As on CSF, a non-zero repeat count also means that the descriptors
       * can't be reused by the next draw, which jm_draw_finish() sees to by
       * leaving BASE_INSTANCE dirty after an indirect draw: the driver set
       * is always rebuilt then, and the repeat count of the resource table
       * below is that of the driver set. */
      cmdbuf->state.gfx.vs.desc_repeat_count =
         gpu_patches_instance_attribs(cmdbuf, indirect)
            ? info->indirect.draw_count
            : 0;

      VkResult result = prepare_vs_driver_set(
         cmdbuf, MAX2(cmdbuf->state.gfx.vs.desc_repeat_count, 1));
      if (result != VK_SUCCESS)
         return result;
   } else if (!gfx_state_dirty(cmdbuf, DESC_STATE) && vs_desc_state->res_table) {
      return VK_SUCCESS;
   }

   /* The resource table points to the driver set and to the bound sets. */
   return panvk_per_arch(cmd_prepare_shader_res_table)(
      cmdbuf, &cmdbuf->state.gfx.desc_state,
      &cmdbuf->state.gfx.vs.shader->desc_info, vs_desc_state,
      MAX2(cmdbuf->state.gfx.vs.desc_repeat_count, 1));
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
   return VK_SUCCESS;
}

static VkResult
prepare_fs_desc(struct panvk_cmd_buffer *cmdbuf)
{
   const bool shaders_dirty = fs_user_dirty(cmdbuf) || hw_vs_user_dirty(cmdbuf);

   if (!shaders_dirty && !gfx_state_dirty(cmdbuf, DESC_STATE))
      return VK_SUCCESS;

   const struct panvk_shader *fs = get_fs(cmdbuf);
   struct panvk_shader_desc_state *fs_desc_state = &cmdbuf->state.gfx.fs.desc;

   if (!fs) {
      memset(fs_desc_state, 0, sizeof(*fs_desc_state));
      return VK_SUCCESS;
   }

   /* The driver set holds the varying descriptors, made from the outputs of
    * the hardware vertex stage, and copies of the dynamic buffers of the
    * bound sets. Binding other sets only changes the resource table of a
    * shader that has no dynamic buffer. */
   if (shaders_dirty || !fs_desc_state->driver_set.dev_addr ||
       fs->desc_info.dyn_bufs.count > 0) {
      VkResult result = prepare_fs_driver_set(cmdbuf);
      if (result != VK_SUCCESS)
         return result;
   }

   return panvk_per_arch(cmd_prepare_shader_res_table)(
      cmdbuf, &cmdbuf->state.gfx.desc_state, &fs->desc_info, fs_desc_state, 1);
}

static VkResult
prepare_descs(struct panvk_cmd_buffer *cmdbuf,
              const struct panvk_draw_info *info)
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

   result = prepare_vs_desc(cmdbuf, info);
   if (result != VK_SUCCESS)
      return result;

   /* The stages that only exist as compute jobs, or behind the hardware
    * vertex stage (see get_hw_vs_desc_state()). */
   result = panvk_per_arch(jm_poly_prepare_descs)(cmdbuf);
   if (result != VK_SUCCESS)
      return result;

   return prepare_fs_desc(cmdbuf);
}

/* Blend, depth/stencil and draw descriptors are kept across draws, in
 * cmdbuf->state.draw_descs, and rebuilt when what they are made from changed
 * (struct panvk_jm_draw_descs). The dirty lists below follow the ones of the
 * CSF backend, with these differences:
 *
 *  - A descriptor that was never built is dirty: nothing marks the state of
 *    a command buffer dirty when it starts.
 *
 *  - RENDER_STATE is in all of them: whether a depth or stencil attachment
 *    is bound and how many render targets there are comes from the render
 *    pass.
 *
 *  - The fragment shader is compared instead of going by fs_user_dirty(). A
 *    fragment shader that is bound and that draws have no use for stays
 *    dirty for as long as that lasts (clear_dirty_after_draw()), which is
 *    every draw of a depth-only pass. What the descriptors depend on is the
 *    shader get_fs() returns, and that one doesn't change then.
 *
 * A draw whose rasterization is discarded builds none of them but clears
 * the dirty bits all the same: it throws the descriptors away, see
 * jm_draw_prepare(). */
static bool
blend_dirty(struct panvk_cmd_buffer *cmdbuf,
            const struct panvk_shader_variant *fs)
{
   const struct panvk_jm_draw_descs *descs = &cmdbuf->state.draw_descs;

   return !descs->blend || descs->blend_fs != fs ||
          dyn_gfx_state_dirty(cmdbuf, MS_ALPHA_TO_ONE_ENABLE) ||
          dyn_gfx_state_dirty(cmdbuf, CB_LOGIC_OP_ENABLE) ||
          dyn_gfx_state_dirty(cmdbuf, CB_LOGIC_OP) ||
          dyn_gfx_state_dirty(cmdbuf, CB_ATTACHMENT_COUNT) ||
          dyn_gfx_state_dirty(cmdbuf, CB_COLOR_WRITE_ENABLES) ||
          dyn_gfx_state_dirty(cmdbuf, CB_BLEND_ENABLES) ||
          dyn_gfx_state_dirty(cmdbuf, CB_BLEND_EQUATIONS) ||
          dyn_gfx_state_dirty(cmdbuf, CB_WRITE_MASKS) ||
          dyn_gfx_state_dirty(cmdbuf, CB_BLEND_CONSTANTS) ||
          dyn_gfx_state_dirty(cmdbuf, COLOR_ATTACHMENT_MAP) ||
          gfx_state_dirty(cmdbuf, RENDER_STATE);
}

static VkResult
prepare_blend(struct panvk_cmd_buffer *cmdbuf,
              const struct panvk_shader_variant *fs)
{
   struct panvk_jm_draw_descs *descs = &cmdbuf->state.draw_descs;

   if (!blend_dirty(cmdbuf, fs))
      return VK_SUCCESS;

   uint32_t bd_count = cmdbuf->state.gfx.render.fb.layout.rt_count;
   struct pan_ptr ptr = panvk_cmd_alloc_desc_array(cmdbuf, bd_count, BLEND);
   struct mali_blend_packed *bds = ptr.cpu;

   assert(bd_count > 0);
   if (!ptr.gpu)
      return VK_ERROR_OUT_OF_DEVICE_MEMORY;

   if (fs) {
      /* This also updates the blend descriptors stored in the FS sysvals,
       * which BLEND instructions read, so it must happen before
       * cmd_prepare_draw_sysvals(). It marks the fragment FAUs dirty too,
       * which is why it is not called for nothing. */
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

   descs->blend = ptr.gpu;
   descs->blend_count = bd_count;
   descs->blend_fs = fs;
   return VK_SUCCESS;
}

static bool
zsd_dirty(struct panvk_cmd_buffer *cmdbuf,
          const struct panvk_shader_variant *fs)
{
   const struct panvk_jm_draw_descs *descs = &cmdbuf->state.draw_descs;

   return !descs->zsd || descs->zsd_fs != fs ||
          dyn_gfx_state_dirty(cmdbuf, DS_DEPTH_TEST_ENABLE) ||
          dyn_gfx_state_dirty(cmdbuf, DS_DEPTH_WRITE_ENABLE) ||
          dyn_gfx_state_dirty(cmdbuf, DS_DEPTH_COMPARE_OP) ||
          dyn_gfx_state_dirty(cmdbuf, DS_STENCIL_TEST_ENABLE) ||
          dyn_gfx_state_dirty(cmdbuf, DS_STENCIL_OP) ||
          dyn_gfx_state_dirty(cmdbuf, DS_STENCIL_COMPARE_MASK) ||
          dyn_gfx_state_dirty(cmdbuf, DS_STENCIL_WRITE_MASK) ||
          dyn_gfx_state_dirty(cmdbuf, DS_STENCIL_REFERENCE) ||
          dyn_gfx_state_dirty(cmdbuf, RS_DEPTH_CLAMP_ENABLE) ||
          dyn_gfx_state_dirty(cmdbuf, RS_DEPTH_CLIP_ENABLE) ||
          dyn_gfx_state_dirty(cmdbuf, RS_DEPTH_BIAS_ENABLE) ||
          dyn_gfx_state_dirty(cmdbuf, RS_DEPTH_BIAS_FACTORS) ||
          gfx_state_dirty(cmdbuf, RENDER_STATE);
}

static VkResult
prepare_zsd(struct panvk_cmd_buffer *cmdbuf,
            const struct panvk_shader_variant *fs)
{
   if (!zsd_dirty(cmdbuf, fs))
      return VK_SUCCESS;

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

   cmdbuf->state.draw_descs.zsd = zsd.gpu;
   cmdbuf->state.draw_descs.zsd_fs = fs;
   return VK_SUCCESS;
}

/* The state the flags of the DCD are computed from, apart from what is in
 * struct panvk_jm_dcd_key. The fragment shader is in the key, and so are the
 * blend descriptors, which get a new address whenever the blend info
 * (any_dest_read, needs_shader) is recomputed. */
static bool
dcd_flags_dirty(struct panvk_cmd_buffer *cmdbuf)
{
   return dyn_gfx_state_dirty(cmdbuf, RS_CULL_MODE) ||
          dyn_gfx_state_dirty(cmdbuf, RS_FRONT_FACE) ||
          dyn_gfx_state_dirty(cmdbuf, RS_LINE_MODE) ||
          dyn_gfx_state_dirty(cmdbuf, MS_RASTERIZATION_SAMPLES) ||
          dyn_gfx_state_dirty(cmdbuf, MS_SAMPLE_MASK) ||
          dyn_gfx_state_dirty(cmdbuf, MS_ALPHA_TO_COVERAGE_ENABLE) ||
          /* writes_depth(), writes_stencil(), ds_test_always_passes() */
          dyn_gfx_state_dirty(cmdbuf, DS_DEPTH_TEST_ENABLE) ||
          dyn_gfx_state_dirty(cmdbuf, DS_DEPTH_WRITE_ENABLE) ||
          dyn_gfx_state_dirty(cmdbuf, DS_DEPTH_COMPARE_OP) ||
          dyn_gfx_state_dirty(cmdbuf, DS_STENCIL_TEST_ENABLE) ||
          dyn_gfx_state_dirty(cmdbuf, DS_STENCIL_OP) ||
          dyn_gfx_state_dirty(cmdbuf, DS_STENCIL_WRITE_MASK) ||
          /* Which render targets the fragment shader reads and writes. */
          dyn_gfx_state_dirty(cmdbuf, COLOR_ATTACHMENT_MAP) ||
          dyn_gfx_state_dirty(cmdbuf, INPUT_ATTACHMENT_MAP) ||
          gfx_state_dirty(cmdbuf, RENDER_STATE);
}

static void
fill_dcd_key(struct panvk_cmd_buffer *cmdbuf,
             const struct panvk_shader_variant *fs,
             const struct panvk_jm_draw *draw, uint64_t fs_fau,
             struct panvk_jm_dcd_key *key)
{
   const struct vk_dynamic_graphics_state *dyns =
      &cmdbuf->vk.dynamic_graphics_state;
   float min_z, max_z;

   panvk_depth_range(&cmdbuf->state.gfx, &dyns->vp, &min_z, &max_z);

   /* The key is compared as memory. */
   memset(key, 0, sizeof(*key));
   key->tls = draw->tls;
   key->blend = draw->blend;
   key->blend_count = draw->blend_count;
   key->zsd = draw->zsd;
   key->occlusion = cmdbuf->state.gfx.occlusion_query.ptr;
   key->occlusion_mode = cmdbuf->state.gfx.occlusion_query.mode;
   key->rasterization_order_access = dyns->rasterization_order_access;
   key->reduced_prim = u_reduced_prim(draw->info.prim);
   key->min_z = min_z;
   key->max_z = max_z;
   key->tess_flips_front_face =
      panvk_per_arch(jm_tess_flips_front_face)(cmdbuf);
   if (fs) {
      key->fs_res_table = cmdbuf->state.gfx.fs.desc.res_table;
      key->fs_spd = panvk_priv_mem_dev_addr(fs->spd);
      key->fs_fau = fs_fau;
      key->fs_fau_count = fs->fau.total_count;
      key->fs_clips = panvk_per_arch(jm_clip_distance_active)(draw->hw_vs, fs);
   }
}

static void
pack_dcd(struct panvk_cmd_buffer *cmdbuf,
         const struct panvk_shader_variant *fs,
         const struct panvk_jm_dcd_key *key, struct mali_draw_packed *dcd)
{
   const struct vk_dynamic_graphics_state *dyns =
      &cmdbuf->vk.dynamic_graphics_state;
   const struct vk_rasterization_state *rs = &dyns->rs;
   const enum mesa_prim reduced_prim = key->reduced_prim;
   bool alpha_to_coverage = dyns->ms.alpha_to_coverage_enable;
   bool writes_z = writes_depth(cmdbuf);
   bool writes_s = writes_stencil(cmdbuf);
   uint8_t rt_mask = cmdbuf->state.gfx.render.bound_attachments &
                     MESA_VK_RP_ATTACHMENT_ANY_COLOR_BITS;
   uint32_t rt_written = 0, rt_read = 0;
   bool msaa = dyns->ms.rasterization_samples > 1;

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

   pan_pack(dcd, DRAW, cfg) {
      if (fs) {
         enum pan_earlyzs_zs_tilebuf_read zs_read =
            PAN_EARLYZS_ZS_TILEBUF_NOT_READ;

         /* With rasterization order attachment access, a fragment reads what
          * the earlier fragments of the same pixel wrote without a barrier in
          * between: none of them may be killed by a later one before it is
          * done, and the depth/stencil tile buffer is read in order. The
          * code assumes that a v9 tile buffer load, of color or
          * depth/stencil, waits for the earlier fragments of the pixel that
          * access the tile buffer; the gallium driver relies on the same for
          * coherent framebuffer fetch of color. */
         const VkImageAspectFlags roa =
            dyns->rasterization_order_access;

         if (z_attachment_read(fs, &dyns->ial) ||
             s_attachment_read(fs, &dyns->ial) ||
             (roa & (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT)))
            zs_read = PAN_EARLYZS_ZS_TILEBUF_READ_NO_OPT;

         /* A shader that only changes coverage for clip distances is,
          * behind a vertex stage that writes none, the shader it would be
          * without them: see jm/panvk_clip_distance.h. Forward pixel kill
          * is possible if nothing else than that prevents it. */
         const bool inert_clip = fs->fs.clip_is_only_kill && !key->fs_clips;
         const bool can_fpk =
            fs->info.fs.can_fpk ||
            (inert_clip && !fs->info.fs.writes_depth &&
             !fs->info.fs.writes_stencil && !fs->info.fs.outputs_read);

         cfg.flags_0.allow_forward_pixel_to_kill =
            can_fpk && !(rt_mask & ~rt_written) &&
            !(rt_read & rt_written) && !alpha_to_coverage &&
            !cmdbuf->state.gfx.cb.info.any_dest_read &&
            !(roa & VK_IMAGE_ASPECT_COLOR_BIT);

         cfg.flags_0.allow_forward_pixel_to_be_killed =
            !fs->info.writes_global;

         bool oq = key->occlusion_mode != MALI_OCCLUSION_MODE_DISABLED;
         struct pan_earlyzs_state earlyzs =
            pan_earlyzs_get(inert_clip ? fs->fs.earlyzs_lut_no_clip
                                       : fs->fs.earlyzs_lut,
                            writes_z || writes_s || oq, alpha_to_coverage,
                            ds_test_always_passes(cmdbuf), zs_read);

         /* A clipped sample must not update depth, stencil or the
          * occlusion counter, even if the shader asks for early fragment
          * tests, see jm/panvk_clip_distance.h. */
         if (key->fs_clips && (writes_z || writes_s || oq))
            earlyzs.update = MALI_PIXEL_KILL_FORCE_LATE;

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
         cfg.flags_0.shader_modifies_coverage =
            ((fs->info.fs.writes_coverage || fs->info.fs.can_discard) &&
             !inert_clip) ||
            alpha_to_coverage;

         cfg.blend = key->blend;
         cfg.blend_count = key->blend_count;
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

      /* The tessellator has a winding of its own, see
       * jm_tess_flips_front_face(). */
      cfg.flags_0.front_face_ccw =
         (rs->front_face == VK_FRONT_FACE_COUNTER_CLOCKWISE) ^
         (key->tess_flips_front_face != 0);

      /* Points and lines don't have a facing, don't let the cull bits
       * discard them. */
      const bool non_polygon = reduced_prim != MESA_PRIM_TRIANGLES;
      cfg.flags_0.cull_front_face =
         !non_polygon && (rs->cull_mode & VK_CULL_MODE_FRONT_BIT) != 0;
      cfg.flags_0.cull_back_face =
         !non_polygon && (rs->cull_mode & VK_CULL_MODE_BACK_BIT) != 0;

      cfg.flags_0.multisample_enable = msaa;
      cfg.flags_0.occlusion_query = key->occlusion_mode;
      cfg.flags_0.alpha_to_coverage = alpha_to_coverage;
      cfg.flags_0.scissor_to_bounding_box = true;

      cfg.flags_1.sample_mask = dyns->ms.sample_mask;
      cfg.flags_1.render_target_mask = rt_written;

      /* The vertex packets are allocated by the tiler, which fills the
       * pointer and strides. */
      cfg.vertex_array.packet = true;

      cfg.minimum_z = key->min_z;
      cfg.maximum_z = key->max_z;
      cfg.depth_stencil = key->zsd;
      cfg.occlusion = key->occlusion;

      if (fs) {
         cfg.shader.resources = key->fs_res_table;
         cfg.shader.shader = key->fs_spd;
         cfg.shader.thread_storage = key->tls;
         cfg.shader.fau = key->fs_fau;
         cfg.shader.fau_count = key->fs_fau_count;
      }
   }
}

/* Everything in the DCD but the shader environment is shared by all the
 * layers of a draw on viewport 0, and by the draws that follow until
 * something it is made from changes: it is packed once, kept in the command
 * buffer state and copied in each job. Must come after everything it points
 * to was prepared: local storage, blend and depth/stencil descriptors,
 * resource table and FAUs of the fragment shader, viewport sysvals. */
static void
prepare_dcd(struct panvk_cmd_buffer *cmdbuf,
            const struct panvk_shader_variant *fs,
            struct panvk_jm_draw *draw)
{
   struct panvk_jm_draw_descs *descs = &cmdbuf->state.draw_descs;

   draw->blend = descs->blend;
   draw->blend_count = descs->blend_count;
   draw->zsd = descs->zsd;

   struct panvk_jm_dcd_key key;
   fill_dcd_key(cmdbuf, fs, draw, cmdbuf->state.gfx.fs.push_uniforms, &key);

   if (descs->dcd.valid && !dcd_flags_dirty(cmdbuf) &&
       !memcmp(&key, &descs->dcd.key, sizeof(key))) {
      draw->dcd = descs->dcd.desc;
      return;
   }

   pack_dcd(cmdbuf, fs, &key, &descs->dcd.desc);
   descs->dcd.key = key;
   descs->dcd.valid = true;
   draw->dcd = descs->dcd.desc;
}

/* Scissor of viewport viewport_idx: the scissor of that index, within the
 * viewport. */
static void
emit_scissor(struct panvk_cmd_buffer *cmdbuf, uint32_t viewport_idx,
             struct mali_scissor_packed *out)
{
   const VkViewport *viewport =
      &cmdbuf->vk.dynamic_graphics_state.vp.viewports[viewport_idx];
   const VkRect2D *scissor =
      &cmdbuf->vk.dynamic_graphics_state.vp.scissors[viewport_idx];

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

/* Whether the tiler may start a triangle from another of its vertices. A
 * rotation keeps the winding but changes the first vertex, which is the one
 * flat varyings are taken from, so not if the fragment shader reads any.
 * Lines are rasterized differently depending on their direction, so not for
 * them either. The gallium driver uses the same rule for lines and flat
 * varyings (allow_rotating_primitives() in pan_cmdstream.h); triangles that
 * are not filled are treated like lines. */
static bool
allow_rotating_primitives(const struct panvk_cmd_buffer *cmdbuf,
                          const struct panvk_shader_variant *fs,
                          enum mesa_prim prim)
{
   const struct vk_rasterization_state *rs =
      &cmdbuf->vk.dynamic_graphics_state.rs;

   if (u_reduced_prim(prim) == MESA_PRIM_LINES)
      return false;

   if (u_reduced_prim(prim) == MESA_PRIM_TRIANGLES &&
       rs->polygon_mode != VK_POLYGON_MODE_FILL)
      return false;

   return !fs || !fs->info.bifrost.uses_flat_shading;
}

/* What a MALLOC_VERTEX job doesn't share with the other jobs of its draw
 * call: the resource table and the FAUs of the hardware vertex stage. They
 * differ between layers when the shader reads the layer, between viewports,
 * and between the draws of an indirect draw call, whose parameters are
 * written by the GPU. The DCD and the scissor are those of the viewport. */
struct jm_vertex_job_env {
   uint64_t res_table;
   uint64_t fau;
   const struct mali_draw_packed *dcd;
   uint32_t viewport;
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

   /* Of the shaders that run as the hardware vertex stage, the
    * rasterization variant of a geometry shader and a tessellation
    * evaluation shader write gl_PrimitiveID. */
   bool writes_prim_id = vs->info.outputs_written & VARYING_BIT_PRIMITIVE_ID;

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

      /* gl_PrimitiveID in the fragment shader is the index the hardware
       * counts for the primitives of the draw, unless the override is set:
       * then it is the index the position shader stored with the vertices,
       * in the second half of their position FIFO entries (next to the point
       * size). A geometry shader that writes gl_PrimitiveID needs the
       * override, the primitives the hardware sees are its output.
       *
       * A v9 job has no position FIFO format (v10 picks the basic or the
       * extended layout explicitly, and the CSF backend only sets the
       * override when the fragment shader reads the index). This assumes
       * that, as with the point size array format, the flag that consumes
       * the second half of the entries is what makes the hardware lay them
       * out with one. The position shader stores the index whether the
       * fragment shader reads it or not, so the flags follow the store. */
      cfg.primitive_index_enable = fs_reads_prim_id || writes_prim_id;
      cfg.primitive_index_override = writes_prim_id;
      cfg.allow_rotating_primitives =
         !writes_prim_id && allow_rotating_primitives(cmdbuf, fs, info->prim);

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

   emit_scissor(cmdbuf, env->viewport,
                pan_section_ptr(job, MALLOC_VERTEX_JOB, SCISSOR));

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

   memcpy(pan_section_ptr(job, MALLOC_VERTEX_JOB, DRAW), env->dcd,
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

/* Number of jobs a draw has, one per viewport and layer, see
 * jm_draw_viewport_count(). */
static uint32_t
jm_draw_jobs_per_draw(const struct panvk_jm_draw *draw)
{
   return draw->layer_count * draw->viewports.count;
}

/* Index of the job of layer index l and viewport v among the jobs of a draw:
 * the jobs of viewport 0 come first, in the order the layers are
 * replayed. */
static uint32_t
jm_draw_job_index(const struct panvk_jm_draw *draw, uint32_t v, uint32_t l)
{
   return (v * draw->layer_count) + l;
}

/* Whether the hardware vertex stage reads sysvals that differ between the
 * jobs of a draw: the layer, or the viewport transform and index of a draw
 * that is replayed per viewport. */
static bool
jm_draw_has_per_job_sysvals(const struct panvk_jm_draw *draw)
{
   return draw->hw_vs_uses_layer_id || draw->viewports.count > 1;
}

/* The FAU blocks of the hardware vertex stage for an array of indirect
 * draws: draw i owns per_draw consecutive blocks, stride bytes apart, starting
 * at addr + i * per_draw * stride. That is one block per job of the draw if
 * jm_draw_has_per_job_sysvals() (the block of a job comes at its
 * jm_draw_job_index()), one for all the jobs otherwise. per_draw is zero if
 * the shader has no FAU at all. */
struct jm_indirect_faus {
   uint64_t addr;
   void *cpu;
   uint32_t stride;
   uint32_t per_draw;
};

/* Each draw of an indirect draw call gets its draw parameters written in its
 * FAUs by the GPU, so they can't share them. All the blocks start as copies
 * of what a direct draw would get on viewport 0. emit_indirect_draws() then
 * writes in each block what differs between the jobs of a draw, see
 * patch_replay_sysvals(). */
static VkResult
prepare_indirect_hw_vs_faus(struct panvk_cmd_buffer *cmdbuf,
                            const struct panvk_jm_draw *draw,
                            uint32_t draw_count, struct jm_indirect_faus *faus)
{
   const struct panvk_shader_variant *vs = draw->hw_vs;

   *faus = (struct jm_indirect_faus){
      .stride = vs->fau.total_count * sizeof(uint64_t),
   };

   if (!vs->fau.total_count)
      return VK_SUCCESS;

   faus->per_draw =
      jm_draw_has_per_job_sysvals(draw) ? jm_draw_jobs_per_draw(draw) : 1;

   struct pan_ptr push_uniforms;
   VkResult result = panvk_per_arch(cmd_prepare_gfx_push_uniforms)(
      cmdbuf, vs, &push_uniforms, draw_count * faus->per_draw);
   if (result != VK_SUCCESS)
      return result;

   faus->addr = push_uniforms.gpu;
   faus->cpu = push_uniforms.cpu;

   /* Nothing reuses those, jm_draw_finish() marks them dirty, but don't
    * leave a stale pointer behind. */
   cmdbuf->state.gfx.hw_vs.push_uniforms = push_uniforms.gpu;
   return VK_SUCCESS;
}

/* Copy the sysvals that differ between the jobs of a draw, the layer, the
 * viewport transform and the viewport index, from sysvals into a FAU block of
 * the hardware vertex stage, as far as the shader reads them. Copies whole
 * FAU words: the other sysvals that share them are the same in sysvals and
 * in the block. */
static void
patch_replay_sysvals(const struct panvk_shader_variant *vs, uint8_t *block,
                     const struct panvk_graphics_sysvals *sysvals)
{
   const struct {
      uint32_t start, end;
   } ranges[] = {
      {
         sysval_fau_start(graphics, layer_id),
         sysval_fau_end(graphics, layer_id),
      },
      {
         sysval_fau_start(graphics, viewport),
         sysval_fau_end(graphics, viewport),
      },
      {
         sysval_fau_start(graphics, viewport_id),
         sysval_fau_end(graphics, viewport_id),
      },
   };

   for (uint32_t i = 0; i < ARRAY_SIZE(ranges); i++) {
      for (uint32_t w = ranges[i].start; w <= ranges[i].end; w++) {
         if (!BITSET_TEST(vs->fau.used_sysvals, w))
            continue;

         memcpy(block + shader_remapped_sysval_offset(vs, w * FAU_WORD_SIZE),
                (const uint8_t *)sysvals + (w * FAU_WORD_SIZE), FAU_WORD_SIZE);
      }
   }
}

/* Queue the helper that completes the jobs, FAUs and attribute descriptors
 * of an array of indirect draws (info->indirect.draw_count of them,
 * jm_draw_jobs_per_draw() jobs each, at jobs). Returns the index of the
 * helper job, which is the patcher of those jobs: they must be queued right
 * after, with panvk_jm_add_patched_job_array(), or start the next batch with
 * the jm_split debug switch (see emit_indirect_draws()). */
static unsigned
emit_indirect_draw_helper(struct panvk_cmd_buffer *cmdbuf,
                          const struct panvk_jm_draw *draw,
                          const struct panvk_draw_info *info, uint64_t jobs,
                          const struct jm_indirect_faus *faus)
{
   struct panvk_batch *batch = cmdbuf->cur_batch;
   const struct panvk_shader_variant *vs = draw->hw_vs;
   const struct panvk_shader_desc_state *api_vs_desc_state =
      &cmdbuf->state.gfx.vs.desc;
   struct panvk_precomp_ctx precomp_ctx = panvk_per_arch(precomp_cs)(cmdbuf);
   const struct panvk_jm_predicate pred = panvk_jm_cmd_predicate(cmdbuf);
   const uint32_t draw_count = info->indirect.draw_count;
   const bool indexed = info->index.index_size != 0;
   const bool patch_attribs = hw_vs_attribs_gpu_patched(cmdbuf, draw);
   unsigned heap_dep = 0;
   uint64_t robust_heap = 0, robust_copies = 0;
   if (indexed && !draw->api_info &&
       panvk_per_arch(cmd_robust2_indices)(cmdbuf)) {
      robust_heap = panvk_per_arch(cmd_robust2_prepare_indirect)(
         cmdbuf, draw_count, &heap_dep, &robust_copies);
      if (!robust_heap)
         return 0;
   }

   const struct panlib_draw_indirect_array_helper_args args = {
      .jobs = jobs,
      .job_stride = pan_size(MALLOC_VERTEX_JOB),
      .jobs_per_draw = jm_draw_jobs_per_draw(draw),

      .cmds = info->indirect.buffer_dev_addr,
      .cmd_stride = info->indirect.stride,

      /* The array holds the draws [first_draw, first_draw + draw_count) of
       * the draw call. Only the count buffer can leave some of them out. */
      .max_draw_count = draw->first_draw + draw_count,
      .draw_count_addr = info->indirect.count_buffer_dev_addr,
      .first_draw = draw->first_draw,

      .index_size_log2 = indexed ? util_logbase2(info->index.index_size) : 0,
      .index_buffer = info->index.buffer_dev_addr,
      .index_range_el =
         indexed ? info->index.buffer_size / info->index.index_size : 0,
      .robust_heap = robust_heap,
      .robust_copies = robust_copies,

      .faus = faus->addr,
      .fau_stride = faus->stride,
      .faus_per_draw = faus->per_draw,
      .first_vertex_offset = shader_sysval_fau_offset(vs, vs.first_vertex),
      .base_instance_offset = shader_sysval_fau_offset(vs, vs.base_instance),
      .draw_id_offset = shader_sysval_fau_offset(vs, vs.draw_id),

      /* The attribute descriptors are at the start of the driver set of the
       * API vertex shader, one set per draw. */
      .attribs_stride = patch_attribs ? api_vs_desc_state->driver_set.size : 0,
      .attribs = patch_attribs ? api_vs_desc_state->driver_set.dev_addr : 0,
      .instance_attribs = patch_attribs ? draw->instance_attribs : 0,
      .instance_attribs_mask =
         patch_attribs ? cmdbuf->state.gfx.vi.attribs_changing_on_base_instance
                       : 0,

      .pred_addr = pred.addr,
      .pred_inverted = pred.inverted,
   };

   /* The helper must be done with the jobs before the job manager fetches
    * them, hence PANVK_JM_PATCHER_BARRIER. It reads the commands itself, so
    * if a job of this batch writes them, it has to wait for that job, and it
    * takes memory from the poly heap after the heap is reset. */
   assert(draw->indirect_dep <= panvk_jm_last_job(batch));
   panlib_draw_indirect_array_helper_struct(
      &precomp_ctx,
      panlib_1d_with_jm_deps(draw_count, draw->indirect_dep, heap_dep),
      PANVK_JM_PATCHER_BARRIER, args, indexed);

   unsigned patcher = panvk_jm_last_job(batch);

   if (robust_heap) {
      patcher = panvk_per_arch(cmd_robust2_copy_indirect)(
         cmdbuf, robust_copies, draw_count, info->index.index_size, patcher);
   }

   return patcher;
}

/* The table the helper computes per-instance attribute offsets from, see
 * struct panlib_jm_instance_attrib. Only needed if the GPU patches them. */
static VkResult
prepare_instance_attribs(struct panvk_cmd_buffer *cmdbuf,
                         struct panvk_jm_draw *draw)
{
   const bool indirect = jm_draw_api_info(draw)->indirect.buffer_dev_addr != 0;

   draw->instance_attribs = 0;
   if (!gpu_patches_instance_attribs(cmdbuf, indirect))
      return VK_SUCCESS;

   const struct vk_dynamic_graphics_state *dyns =
      &cmdbuf->vk.dynamic_graphics_state;
   const struct vk_vertex_input_state *vi = dyns->vi;
   struct pan_ptr table = panvk_cmd_alloc_dev_mem(
      cmdbuf, desc, MAX_VS_ATTRIBS * sizeof(struct panlib_jm_instance_attrib),
      sizeof(uint32_t));
   struct panlib_jm_instance_attrib *attribs = table.cpu;

   if (!table.gpu)
      return VK_ERROR_OUT_OF_DEVICE_MEMORY;

   memset(attribs, 0, MAX_VS_ATTRIBS * sizeof(*attribs));
   u_foreach_bit(i, cmdbuf->state.gfx.vi.attribs_changing_on_base_instance) {
      /* Same as emit_vs_attrib() for a zero base instance. */
      attribs[i] = (struct panlib_jm_instance_attrib){
         .offset = vi->attributes[i].offset,
         .stride = dyns->vi_binding_strides[vi->attributes[i].binding],
      };
   }

   draw->instance_attribs = table.gpu;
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
 * pre-rasterization stage. Features that add such an effect must report it
 * here, otherwise draws with rasterizerDiscardEnable are dropped as a whole,
 * and they must queue their own jobs between jm_draw_prepare() and
 * jm_draw_emit() (the latter queues nothing when draw->skip_raster is set).
 *
 * The poly chain captures transform feedback, and counts the statistics of
 * the geometry shader stage and the primitives it generates. What the vertex
 * stage adds to queries is counted before the draw is prepared. */
static bool
jm_draw_has_pre_raster_effects(const struct panvk_cmd_buffer *cmdbuf)
{
   const struct panvk_jm_query_state *queries = &cmdbuf->state.queries;
   uint64_t first_report;

   if (!panvk_jm_poly_needed(cmdbuf))
      return false;

   if (panvk_jm_xfb_capturing(cmdbuf))
      return true;

   for (unsigned i = 0; i < POLY_MAX_VERTEX_STREAMS; i++) {
      if (panvk_query_counter_active(&queries->prims_generated[i]))
         return true;
   }

   return panvk_jm_query_stats_counted(queries, &first_report) &
          PANVK_QUERY_GS_STATS;
}

/* Number of viewports a draw is replayed for when hw_vs is its hardware
 * vertex stage: the viewport count if the stage writes gl_ViewportIndex (it
 * reads the viewport_id sysval then), one otherwise, as all the primitives
 * go to viewport 0. A single viewport needs no replay either: an index other
 * than 0 selects an undefined viewport, and the filter drops the primitive. */
static uint32_t
jm_draw_viewport_count(const struct panvk_cmd_buffer *cmdbuf,
                       const struct panvk_shader_variant *hw_vs)
{
   const uint32_t viewport_count =
      cmdbuf->vk.dynamic_graphics_state.vp.viewport_count;

   if (viewport_count <= 1 ||
       !shader_uses_sysval(hw_vs, graphics, viewport_id))
      return 1;

   return viewport_count;
}

bool
panvk_per_arch(jm_draw_prepare)(struct panvk_cmd_buffer *cmdbuf,
                                struct panvk_jm_draw *draw)
{
   const struct panvk_shader_variant *vs = get_hw_vs(cmdbuf);
   const struct vk_rasterization_state *rs =
      &cmdbuf->vk.dynamic_graphics_state.rs;
   const struct panvk_draw_info *api_info = jm_draw_api_info(draw);
   const bool indirect = draw->info.indirect.buffer_dev_addr != 0;
   VkResult result;

   /* If the hardware vertex stage has no shader, nothing generates
    * positions and there is nothing to rasterize, as when rasterization is
    * discarded. Only the stages that have an effect of their own are left
    * then, and there may be none. */
   draw->skip_raster = rs->rasterizer_discard_enable ||
                       !panvk_priv_mem_check_alloc(vs->spds.pos_triangles);
   if (draw->skip_raster && !jm_draw_has_pre_raster_effects(cmdbuf))
      return false;

   /* Valhall only has memory-allocated IDVS on JM. */
   assert(vs->info.vs.idvs ||
          !panvk_priv_mem_check_alloc(vs->spds.pos_triangles));

   /* Nothing is clipped if nothing is rasterized. */
   if (!draw->skip_raster &&
       panvk_per_arch(jm_clip_distance_bind_fs)(cmdbuf, vs) != VK_SUCCESS)
      return false;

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

   /* And on each viewport if the shader writes gl_ViewportIndex. */
   draw->viewports.count = jm_draw_viewport_count(cmdbuf, vs);
   draw->viewports.fs_reads_id =
      fs && shader_uses_sysval(fs, graphics, viewport_id);

   /* Each jm_draw_emit() queues one job per layer and viewport for a direct
    * draw, and the helper plus as many jobs for each draw of an array of
    * indirect draws. With conditional rendering the jobs of a direct draw,
    * and those the caller queues, may come with patchers of their own, while
    * the helper of indirect draws takes the predicate itself. All of them
    * must land in the same batch as the jobs the caller queues for this draw,
    * and nothing that is prepared below survives a batch split. */
   assert(!indirect || draw->info.indirect.draw_count > 0);
   const uint32_t jobs_per_emit =
      indirect
         ? 1 + (draw->info.indirect.draw_count * jm_draw_jobs_per_draw(draw))
         : jm_draw_jobs_per_draw(draw);
   const uint32_t raster_jobs =
      draw->skip_raster ? 0 : MAX2(draw->max_emits, 1) * jobs_per_emit;
   const uint32_t patchers = panvk_jm_predicate_patcher_count(
      cmdbuf, (indirect ? 0 : raster_jobs) + draw->extra_jobs);
   struct panvk_batch *batch = panvk_jm_reserve_jobs(
      cmdbuf, raster_jobs + patchers + draw->extra_jobs);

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
   if (cmdbuf->state.gfx.vi.base_instance != api_info->instance.base) {
      cmdbuf->state.gfx.vi.base_instance = api_info->instance.base;
      gfx_state_set_dirty(cmdbuf, BASE_INSTANCE);
   }

   result = prepare_descs(cmdbuf, api_info);
   if (result != VK_SUCCESS)
      return false;

   result = prepare_instance_attribs(cmdbuf, draw);
   if (result != VK_SUCCESS)
      return false;

   batch->tlsinfo.tls.size = MAX3(vs->info.tls_size, fs ? fs->info.tls_size : 0,
                                  batch->tlsinfo.tls.size);

   /* The blend descriptors feed the fragment shader sysvals, so they come
    * before cmd_prepare_draw_sysvals(). */
   if (draw->skip_raster) {
      /* jm_draw_finish() clears dirty bits that nobody looked at on behalf
       * of the descriptors only the rasterizer needs. */
      memset(&cmdbuf->state.draw_descs, 0, sizeof(cmdbuf->state.draw_descs));
   } else {
      result = prepare_blend(cmdbuf, fs);
      if (result != VK_SUCCESS)
         return false;

      result = prepare_zsd(cmdbuf, fs);
      if (result != VK_SUCCESS)
         return false;
   }

   /* The draw parameters in the sysvals are those of the application's
    * draw: whatever runs the API vertex shader reads them. A hardware vertex
    * stage that is fed a generated draw doesn't. */
   panvk_per_arch(cmd_prepare_draw_sysvals)(cmdbuf, api_info, fs);

   if (!draw->skip_raster) {
      result = prepare_fs_push_uniforms(cmdbuf, fs);
      if (result != VK_SUCCESS)
         return false;

      prepare_dcd(cmdbuf, fs, draw);
   }

   return true;
}

/* Set things up for the jobs of viewport v > 0 of a draw that is replayed
 * per viewport: the viewport sysvals, which the FAUs of the hardware vertex
 * stage uploaded from now on carry, and the DCD of the viewport, with its
 * depth range and, if the fragment shader reads gl_ViewportIndex, its own
 * fragment shader FAUs. jm_draw_prepare() did that for viewport 0, whose DCD
 * is draw->dcd, and jm_draw_emit() sets the sysvals back to viewport 0 once
 * the jobs are queued. */
static VkResult
select_viewport(struct panvk_cmd_buffer *cmdbuf,
                const struct panvk_jm_draw *draw, uint32_t v,
                struct mali_draw_packed *dcd)
{
   assert(v > 0 && v < draw->viewports.count);

   panvk_per_arch(cmd_set_viewport_sysvals)(cmdbuf, v);

   uint64_t fs_fau = cmdbuf->state.gfx.fs.push_uniforms;

   if (draw->fs && draw->viewports.fs_reads_id) {
      struct pan_ptr push_uniforms;
      VkResult result = panvk_per_arch(cmd_prepare_gfx_push_uniforms)(
         cmdbuf, draw->fs, &push_uniforms, 1);
      if (result != VK_SUCCESS)
         return result;

      fs_fau = push_uniforms.gpu;
   }

   /* Pack directly without touching cmdbuf->state.draw_descs.dcd, which
    * keeps the cached viewport 0 DCD across draws. */
   struct panvk_jm_dcd_key key;
   fill_dcd_key(cmdbuf, draw->fs, draw, fs_fau, &key);
   pack_dcd(cmdbuf, draw->fs, &key, dcd);
   return VK_SUCCESS;
}

/* Queue the jobs of a direct draw: one MALLOC_VERTEX job per viewport and
 * layer, each waiting for draw->indirect_dep if the caller set it. Nothing
 * patches those jobs, so conditional rendering has to predicate them one by
 * one. */
static VkResult
emit_direct_draw(struct panvk_cmd_buffer *cmdbuf,
                 const struct panvk_jm_draw *draw,
                 const struct panvk_draw_info *info)
{
   const struct panvk_shader_variant *vs = draw->hw_vs;
   VkResult result;

   for (uint32_t v = 0; v < draw->viewports.count; v++) {
      struct mali_draw_packed viewport_dcd;
      uint32_t remaining_views = draw->view_mask;

      if (v > 0) {
         result = select_viewport(cmdbuf, draw, v, &viewport_dcd);
         if (result != VK_SUCCESS)
            return result;
      }

      for (uint32_t i = 0; i < draw->layer_count; i++) {
         const uint32_t layer =
            draw->view_mask ? u_bit_scan(&remaining_views) : i;

         /* When the draw is replayed per viewport, the FAUs uploaded last
          * carry the viewport sysvals of another viewport: the previous
          * one, or in a later jm_draw_emit() of the same draw, the last one.
          * Before that, they are those of viewport 0: jm_draw_finish()
          * marks them dirty after a replayed draw. */
         bool force_vs_push_uniforms = draw->viewports.count > 1 && i == 0 &&
                                       (v > 0 || draw->emitted > 1);

         if (draw->hw_vs_uses_layer_id &&
             cmdbuf->state.gfx.sysvals.layer_id != (int32_t)layer) {
            cmdbuf->state.gfx.sysvals.layer_id = layer;
            force_vs_push_uniforms = true;
         }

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
            .dcd = v > 0 ? &viewport_dcd : &draw->dcd,
            .viewport = v,
         };

         fill_malloc_vertex_job(cmdbuf, draw, info, &env, job.cpu);
         panvk_jm_add_predicated_job(cmdbuf, MALI_JOB_TYPE_MALLOC_VERTEX, 0,
                                     draw->indirect_dep, 0, &job);
      }
   }

   return VK_SUCCESS;
}

/* The jm_split debug switch (panvk_cmd_jobs.h): end the batch after the
 * helper of an array of indirect draws, and start a new one for its jobs.
 * What jm_draw_prepare() tied to the batch is made again for the new one:
 * framebuffer descriptor, local storage, and the DCD that points to it. */
static VkResult
split_batch_after_helper(struct panvk_cmd_buffer *cmdbuf,
                         struct panvk_jm_draw *draw)
{
   panvk_per_arch(cmd_close_batch)(cmdbuf);
   struct panvk_batch *batch = panvk_per_arch(cmd_open_batch)(cmdbuf);

   VkResult result = prepare_raster_target(cmdbuf);
   if (result != VK_SUCCESS)
      return result;

   result = panvk_per_arch(cmd_alloc_tls_desc)(cmdbuf, true);
   if (result != VK_SUCCESS)
      return result;

   draw->tls = batch->tls.gpu;
   batch->tlsinfo.tls.size =
      MAX2(draw->hw_vs->info.tls_size, draw->fs ? draw->fs->info.tls_size : 0);

   prepare_dcd(cmdbuf, draw->fs, draw);
   return VK_SUCCESS;
}

/* Queue the jobs of an array of indirect draws: the helper, then one
 * MALLOC_VERTEX job per draw, viewport and layer, all patched by the helper.
 * See the top of the file. */
static VkResult
emit_indirect_draws(struct panvk_cmd_buffer *cmdbuf,
                    struct panvk_jm_draw *draw,
                    const struct panvk_draw_info *info)
{
   const struct panvk_shader_variant *vs = draw->hw_vs;
   struct panvk_shader_desc_state *vs_desc_state =
      get_hw_vs_desc_state(cmdbuf);
   const uint32_t draw_count = info->indirect.draw_count;
   const uint32_t jobs_per_draw = jm_draw_jobs_per_draw(draw);
   const uint32_t job_stride = pan_size(MALLOC_VERTEX_JOB);
   VkResult result;

   assert(draw_count > 0 && jobs_per_draw > 0);

   /* An array of jobs has no padding between its elements. */
   STATIC_ASSERT(
      !(pan_size(MALLOC_VERTEX_JOB) & (pan_alignment(MALLOC_VERTEX_JOB) - 1)));

   /* If the GPU patches the attribute descriptors, each draw has its own
    * resource table, see prepare_vs_desc(). */
   uint32_t res_table_stride = 0;
   if (hw_vs_attribs_gpu_patched(cmdbuf, draw)) {
      assert(cmdbuf->state.gfx.vs.desc_repeat_count >= draw_count);
      res_table_stride =
         panvk_shader_res_table_count(vs_desc_state) * pan_size(RESOURCE);
   }

   struct jm_indirect_faus faus;
   result = prepare_indirect_hw_vs_faus(cmdbuf, draw, draw_count, &faus);
   if (result != VK_SUCCESS)
      return result;

   struct pan_ptr jobs = panvk_cmd_alloc_desc_array(
      cmdbuf, draw_count * jobs_per_draw, MALLOC_VERTEX_JOB);
   if (!jobs.gpu)
      return VK_ERROR_OUT_OF_DEVICE_MEMORY;

   /* The helper only needs the address of the jobs: they are filled once
    * the batch that runs them is known. */
   const unsigned helper =
      emit_indirect_draw_helper(cmdbuf, draw, info, jobs.gpu, &faus);
   if (!helper)
      return VK_ERROR_OUT_OF_DEVICE_MEMORY;

   const bool split =
      PANVK_DEBUG(JM_SPLIT) && !draw->api_info && !draw->extra_jobs;
   if (split) {
      result = split_batch_after_helper(cmdbuf, draw);
      if (result != VK_SUCCESS)
         return result;
   }

   struct panvk_batch *batch = cmdbuf->cur_batch;

   /* When the shader reads sysvals that differ between the jobs of a draw,
    * each job has its own FAU blocks and the CPU writes those sysvals in
    * them, also when the draw has a single job: the layer in
    * cmdbuf->state.gfx.sysvals is the one the last direct draw was issued
    * for. */
   const bool per_job_sysvals =
      faus.cpu != NULL && jm_draw_has_per_job_sysvals(draw);

   for (uint32_t v = 0; v < draw->viewports.count; v++) {
      struct mali_draw_packed viewport_dcd;
      uint32_t remaining_views = draw->view_mask;

      if (v > 0) {
         result = select_viewport(cmdbuf, draw, v, &viewport_dcd);
         if (result != VK_SUCCESS)
            return result;
      }

      /* The sysvals of the jobs of this viewport, for their FAU blocks. */
      struct panvk_graphics_sysvals job_sysvals = cmdbuf->state.gfx.sysvals;

      for (uint32_t l = 0; l < draw->layer_count; l++) {
         const uint32_t layer =
            draw->view_mask ? u_bit_scan(&remaining_views) : l;
         const uint32_t j = jm_draw_job_index(draw, v, l);

         job_sysvals.layer_id = layer;

         result = panvk_per_arch(cmd_prepare_tiler_context)(cmdbuf, layer);
         if (result != VK_SUCCESS)
            return result;

         for (uint32_t d = 0; d < draw_count; d++) {
            const uint32_t fau_block =
               (d * faus.per_draw) + (per_job_sysvals ? j : 0);
            const struct jm_vertex_job_env env = {
               .res_table =
                  vs_desc_state->res_table + ((uint64_t)d * res_table_stride),
               .fau = faus.addr
                         ? faus.addr + ((uint64_t)fau_block * faus.stride)
                         : 0,
               .dcd = v > 0 ? &viewport_dcd : &draw->dcd,
               .viewport = v,
            };

            if (per_job_sysvals) {
               patch_replay_sysvals(vs,
                                    (uint8_t *)faus.cpu +
                                       ((size_t)fau_block * faus.stride),
                                    &job_sysvals);
            }

            fill_malloc_vertex_job(
               cmdbuf, draw, info, &env,
               (uint8_t *)jobs.cpu +
                  ((size_t)(d * jobs_per_draw + j) * job_stride));
         }
      }
   }

   if (split) {
      for (uint32_t i = 0; i < draw_count * jobs_per_draw; i++) {
         const struct pan_ptr job = pan_ptr_offset(jobs, i * job_stride);

         panvk_jm_add_job(batch, MALI_JOB_TYPE_MALLOC_VERTEX, 0, 0, 0, &job);
      }
   } else {
      panvk_jm_add_patched_job_array(batch, MALI_JOB_TYPE_MALLOC_VERTEX,
                                     helper, &jobs, job_stride,
                                     draw_count * jobs_per_draw);
   }
   return VK_SUCCESS;
}

VkResult
panvk_per_arch(jm_draw_emit)(struct panvk_cmd_buffer *cmdbuf,
                             struct panvk_jm_draw *draw)
{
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
   assert(jm_draw_api_info(draw)->instance.base ==
          (int32_t)cmdbuf->state.gfx.vi.base_instance);
   assert(!hw_vs_attribs_gpu_patched(cmdbuf, draw) || indirect);

   assert(draw->indirect_dep <= panvk_jm_last_job(cmdbuf->cur_batch));

   /* The draw parameters and the attributes of a generated draw belong to
    * the application's draw, and are the same every time it is emitted. */
   if (draw->emitted > 0 && !draw->api_info) {
      /* jm_draw_prepare() only knew about the parameters of the first draw,
       * refresh the sysvals that carry draw parameters. */
      panvk_per_arch(cmd_prepare_draw_sysvals)(cmdbuf, &info, draw->fs);

      /* The attribute descriptors the previous indirect draws had patched
       * are theirs, these ones need their own. */
      if (draw->vs_desc_patched) {
         result = prepare_vs_desc(cmdbuf, &info);
         if (result != VK_SUCCESS)
            return result;

         draw->vs_desc_patched = false;
      }
   }

   draw->emitted++;

   /* A null index buffer reads as zero indices, see
    * PANVK_JM_NULL_INDEX_COUNT. */
   if (info.index.index_size && !info.index.buffer_dev_addr) {
      const uint32_t index_count =
         indirect ? PANVK_JM_NULL_INDEX_COUNT : info.vertex.count;
      struct pan_ptr zeros =
         panvk_cmd_alloc_dev_mem(cmdbuf, desc, index_count, 64);
      if (!zeros.gpu)
         return VK_ERROR_OUT_OF_DEVICE_MEMORY;

      memset(zeros.cpu, 0, index_count);
      info.index.buffer_dev_addr = zeros.gpu;
      info.index.buffer_size = index_count;
      info.index.index_size = 1;
      info.index.offset = 0;
   }

   if (indirect) {
      result = emit_indirect_draws(cmdbuf, draw, &info);
      if (result == VK_SUCCESS && hw_vs_attribs_gpu_patched(cmdbuf, draw))
         draw->vs_desc_patched = true;
   } else {
      result = emit_direct_draw(cmdbuf, draw, &info);
   }

   /* Leave the viewport sysvals as cmd_prepare_draw_sysvals() expects to
    * find them. */
   if (draw->viewports.count > 1)
      panvk_per_arch(cmd_set_viewport_sysvals)(cmdbuf, 0);

   return result;
}

void
panvk_per_arch(jm_draw_finish)(struct panvk_cmd_buffer *cmdbuf,
                               const struct panvk_jm_draw *draw)
{
   const bool indirect = draw->info.indirect.buffer_dev_addr != 0;
   const bool api_indirect =
      jm_draw_api_info(draw)->indirect.buffer_dev_addr != 0;

   clear_dirty_after_draw(cmdbuf);

   /* The GPU patched the sysvals of the hardware vertex stage, or they are
    * those of the last viewport the draw was replayed for: don't let the
    * next draw reuse them. */
   if (indirect || draw->viewports.count > 1)
      hw_vs_push_uniforms_set_dirty(cmdbuf);

   /* And maybe the per-instance attribute offsets of the API vertex
    * shader. */
   if (api_indirect)
      gfx_state_set_dirty(cmdbuf, BASE_INSTANCE);
}

/* A v9 job has no index buffer size: nothing stops the hardware from
 * reading indices past the end of the bound range, and what is there may not
 * even be mapped. So a direct draw doesn't ask for more indices than the
 * range holds after firstIndex. This is the CPU twin of what
 * panlib_draw_indirect_array_helper does for indirect draws.
 *
 * The indices that are left out read as undefined values without
 * robustBufferAccess2, and as zeros with it, see
 * panvk_per_arch(cmd_draw_indexed_robust2)(). A null index buffer, whose
 * address is zero, is not a range to stay in: jm_draw_emit() replaces it
 * with as many zeros as the draw wants. */
static uint32_t
clamp_index_count(const struct panvk_cmd_buffer *cmdbuf, uint32_t first_index,
                  uint32_t index_count)
{
   if (!cmdbuf->state.gfx.ib.dev_addr)
      return index_count;

   const uint32_t range_el =
      cmdbuf->state.gfx.ib.size / cmdbuf->state.gfx.ib.index_size;

   return MIN2(index_count,
               first_index < range_el ? range_el - first_index : 0);
}

static void
queue_draw(struct panvk_cmd_buffer *cmdbuf, struct panvk_jm_draw *draw)
{
   /* Statistics count the draw of the application, whatever it becomes,
    * rasterizer discard included. */
   panvk_per_arch(jm_query_count_draw)(cmdbuf, &draw->info, draw->first_draw);

   /* Stages the hardware doesn't have run as compute jobs in front of the
    * draw, which then becomes a different draw, see jm/panvk_cmd_poly.h. */
   if (panvk_jm_poly_needed(cmdbuf)) {
      const bool indirect = draw->info.indirect.buffer_dev_addr != 0;
      const uint32_t draw_count = indirect ? draw->info.indirect.draw_count : 1;

      /* The poly chain takes indirect draws one at a time, and sees to the
       * count buffer of the draw call for each of them. It gives a draw the
       * gl_DrawID of its index in the draw call, which is info.draw_id for
       * direct ones. */
      const uint32_t first_draw =
         indirect ? draw->first_draw : draw->info.draw_id;

      for (uint32_t i = 0; i < draw_count; i++) {
         struct panvk_draw_info info = draw->info;

         if (indirect) {
            info.indirect.buffer_dev_addr +=
               (uint64_t)i * info.indirect.stride;
            info.indirect.draw_count = 1;
         }

         /* The chains of a batch wait for each other. The job the commands
          * come from waited for everything queued before it, the earlier
          * chains included: the next chain only has to wait for that one. */
         if (draw->dep_batch && draw->dep_batch == cmdbuf->cur_batch) {
            cmdbuf->cur_batch->poly.last_job =
               MAX2(cmdbuf->cur_batch->poly.last_job, draw->dep);
         }

         panvk_per_arch(jm_poly_draw)(cmdbuf, &info, first_draw + i);
      }

      return;
   }

   if (!panvk_per_arch(jm_draw_prepare)(cmdbuf, draw))
      return;

   /* An earlier batch is done before this one starts. */
   if (draw->dep_batch && draw->dep_batch == cmdbuf->cur_batch)
      draw->indirect_dep = draw->dep;

   if (panvk_per_arch(jm_draw_emit)(cmdbuf, draw) != VK_SUCCESS)
      return;

   panvk_per_arch(jm_draw_finish)(cmdbuf, draw);
}

/* First thing a draw call does: the stages its draws go through depend on
 * whether transform feedback is being captured, see
 * panvk_per_arch(jm_xfb_bind_passthrough_gs)(). */
static void
begin_draw_call(struct panvk_cmd_buffer *cmdbuf)
{
   panvk_per_arch(jm_xfb_bind_passthrough_gs)(cmdbuf,
                                              panvk_get_client_prim(cmdbuf));
}

static void
panvk_cmd_draw(struct panvk_cmd_buffer *cmdbuf, struct panvk_jm_draw *draw)
{
   split_batch_on_provoking_vertex_change(cmdbuf);

   queue_draw(cmdbuf, draw);

   /* The batch the draw ended up in, after the splits it may have caused.
    * A draw with rasterization discarded doesn't use the tiler contexts. */
   if (!cmdbuf->state.gfx.vk_meta &&
       !cmdbuf->vk.dynamic_graphics_state.rs.rasterizer_discard_enable &&
       cmdbuf->cur_batch)
      cmdbuf->cur_batch->has_app_draws = true;
}

/* A direct draw, draw_id being its gl_DrawID. */
static void
cmd_draw(struct panvk_cmd_buffer *cmdbuf, uint32_t vertexCount,
         uint32_t instanceCount, uint32_t firstVertex, uint32_t firstInstance,
         uint32_t draw_id)
{
   if (instanceCount == 0 || vertexCount == 0)
      return;

   begin_draw_call(cmdbuf);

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
         .draw_id = draw_id,
      },
   };

   panvk_cmd_draw(cmdbuf, &draw);
}

VKAPI_ATTR void VKAPI_CALL
panvk_per_arch(CmdDraw)(VkCommandBuffer commandBuffer, uint32_t vertexCount,
                        uint32_t instanceCount, uint32_t firstVertex,
                        uint32_t firstInstance)
{
   VK_FROM_HANDLE(panvk_cmd_buffer, cmdbuf, commandBuffer);

   cmd_draw(cmdbuf, vertexCount, instanceCount, firstVertex, firstInstance, 0);
}

/* The draws of a multi-draw are direct draws that only differ from
 * successive vkCmdDraw() calls by their gl_DrawID. */
VKAPI_ATTR void VKAPI_CALL
panvk_per_arch(CmdDrawMultiEXT)(VkCommandBuffer commandBuffer,
                                uint32_t drawCount,
                                const VkMultiDrawInfoEXT *pVertexInfo,
                                uint32_t instanceCount, uint32_t firstInstance,
                                uint32_t stride)
{
   VK_FROM_HANDLE(panvk_cmd_buffer, cmdbuf, commandBuffer);
   uint32_t i = 0;

   vk_foreach_multi_draw(draw, i, pVertexInfo, drawCount, stride) {
      cmd_draw(cmdbuf, draw->vertexCount, instanceCount, draw->firstVertex,
               firstInstance, i);
   }
}

/* A direct indexed draw, draw_id being its gl_DrawID. */
static void
cmd_draw_indexed(struct panvk_cmd_buffer *cmdbuf, uint32_t indexCount,
                 uint32_t instanceCount, uint32_t firstIndex,
                 int32_t vertexOffset, uint32_t firstInstance,
                 uint32_t draw_id)
{
   if (instanceCount == 0 || indexCount == 0)
      return;

   begin_draw_call(cmdbuf);

   /* gl_BaseInstance is a signed integer, and it should expose the value of
    * firstInstance. */
   assert(firstInstance < INT32_MAX);

   struct panvk_jm_draw draw = {
      .info = {
         .index = panvk_draw_info_index(cmdbuf, firstIndex),
         .vertex.base = vertexOffset,
         .vertex.count = indexCount,
         .instance.base = firstInstance,
         .instance.count = instanceCount,
         .prim = panvk_get_client_prim(cmdbuf),
         .draw_id = draw_id,
      },
   };

   /* Unlike Bifrost, the hardware consumes the index buffer directly, so
    * there's no need to look for the index range. The poly chain reads the
    * indices of the application itself, zeros past the range; a draw entirely
    * past the range reads them from PAN_SHADER_OOB_ADDRESS, which the code
    * assumes reads as zero on v9. */
   const uint32_t in_range = clamp_index_count(cmdbuf, firstIndex, indexCount);
   if (in_range < indexCount) {
      if (!panvk_per_arch(cmd_robust2_indices)(cmdbuf)) {
         if (in_range == 0)
            return;

         draw.info.vertex.count = in_range;
      } else if (!panvk_jm_poly_needed(cmdbuf)) {
         panvk_per_arch(cmd_draw_indexed_robust2)(cmdbuf, &draw, in_range);
         return;
      }
   }

   panvk_cmd_draw(cmdbuf, &draw);
}

VKAPI_ATTR void VKAPI_CALL
panvk_per_arch(CmdDrawIndexed)(VkCommandBuffer commandBuffer,
                               uint32_t indexCount, uint32_t instanceCount,
                               uint32_t firstIndex, int32_t vertexOffset,
                               uint32_t firstInstance)
{
   VK_FROM_HANDLE(panvk_cmd_buffer, cmdbuf, commandBuffer);

   cmd_draw_indexed(cmdbuf, indexCount, instanceCount, firstIndex,
                    vertexOffset, firstInstance, 0);
}

VKAPI_ATTR void VKAPI_CALL
panvk_per_arch(CmdDrawMultiIndexedEXT)(
   VkCommandBuffer commandBuffer, uint32_t drawCount,
   const VkMultiDrawIndexedInfoEXT *pIndexInfo, uint32_t instanceCount,
   uint32_t firstInstance, uint32_t stride, const int32_t *pVertexOffset)
{
   VK_FROM_HANDLE(panvk_cmd_buffer, cmdbuf, commandBuffer);
   uint32_t i = 0;

   vk_foreach_multi_draw_indexed(draw, i, pIndexInfo, drawCount, stride) {
      const int32_t vertexOffset =
         pVertexOffset ? *pVertexOffset : draw->vertexOffset;

      cmd_draw_indexed(cmdbuf, draw->indexCount, instanceCount,
                       draw->firstIndex, vertexOffset, firstInstance, i);
   }
}

/* An upper bound of the number of jobs per draw (layers it is replayed on
 * times viewports), for callers that need it before jm_draw_prepare()
 * picked the shaders. */
static uint32_t
jm_draw_max_jobs_per_draw(const struct panvk_cmd_buffer *cmdbuf)
{
   const uint32_t view_mask = cmdbuf->state.gfx.render.view_mask;
   const uint32_t max_layer_count =
      view_mask ? util_bitcount(view_mask)
                : MAX2(cmdbuf->state.gfx.render.layer_count, 1);

   return max_layer_count * jm_draw_viewport_count(cmdbuf, get_hw_vs(cmdbuf));
}

static void panvk_cmd_draw_indirect_after(struct panvk_cmd_buffer *cmdbuf,
                                          const struct panvk_draw_info *info,
                                          const struct panvk_batch *dep_batch,
                                          unsigned dep);

/* Indirect draw call: info->indirect describes all its draws. They are cut
 * in arrays of draws that one helper can patch and that fit in a job chain,
 * each array being prepared and emitted on its own (a new batch may start in
 * between). The counts are patched on the GPU, but the instance count must be
 * non-zero for the jobs to be considered valid if the helper leaves them
 * untouched: info->vertex.count and info->instance.count must be 1. */
static void
panvk_cmd_draw_indirect(struct panvk_cmd_buffer *cmdbuf,
                        const struct panvk_draw_info *info)
{
   panvk_cmd_draw_indirect_after(cmdbuf, info, NULL, 0);
}

/* panvk_cmd_draw_indirect() for commands that job dep of batch dep_batch
 * writes: the draws that end up in that batch wait for it. dep_batch is NULL
 * if the commands come from outside the command buffer. */
static void
panvk_cmd_draw_indirect_after(struct panvk_cmd_buffer *cmdbuf,
                              const struct panvk_draw_info *info,
                              const struct panvk_batch *dep_batch,
                              unsigned dep)
{
   const uint32_t draw_count = info->indirect.draw_count;
   const bool robust_indexed =
      info->index.index_size != 0 && panvk_per_arch(cmd_robust2_indices)(cmdbuf);
   /* The reset of the poly heap and the index copy kernel, see
    * cmd_robust2_prepare_indirect() and cmd_robust2_copy_indirect(). */
   const uint32_t extra_jobs = robust_indexed ? 2 : 0;
   const uint32_t extra_slots =
      extra_jobs + panvk_jm_predicate_patcher_count(cmdbuf, extra_jobs);
   const uint32_t jobs_per_draw = jm_draw_max_jobs_per_draw(cmdbuf);
   const uint32_t max_draws = MIN2(
      panvk_jm_draws_per_helper(jobs_per_draw),
      (panvk_jm_max_job_group() - 1 - extra_slots) / jobs_per_draw);

   for (uint32_t first = 0; first < draw_count; first += max_draws) {
      struct panvk_jm_draw draw = {
         .info = *info,
         .first_draw = first,
         .extra_jobs = extra_jobs,
         .dep_batch = dep_batch,
         .dep = dep,
      };

      draw.info.indirect.buffer_dev_addr +=
         (uint64_t)first * info->indirect.stride;
      draw.info.indirect.draw_count = MIN2(draw_count - first, max_draws);

      panvk_cmd_draw(cmdbuf, &draw);

      if (robust_indexed)
         panvk_per_arch(cmd_robust2_finish_indirect)(cmdbuf);
   }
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

   begin_draw_call(cmdbuf);

   const struct panvk_draw_info info = {
      .vertex.count = 1,
      .instance.count = 1,
      .indirect.buffer_dev_addr = panvk_buffer_gpu_ptr(buffer, offset),
      .indirect.draw_count = drawCount,
      .indirect.stride = stride,
      .prim = panvk_get_client_prim(cmdbuf),
   };

   panvk_cmd_draw_indirect(cmdbuf, &info);
}

VKAPI_ATTR void VKAPI_CALL
panvk_per_arch(CmdDrawIndexedIndirect)(VkCommandBuffer commandBuffer,
                                       VkBuffer _buffer, VkDeviceSize offset,
                                       uint32_t drawCount, uint32_t stride)
{
   VK_FROM_HANDLE(panvk_cmd_buffer, cmdbuf, commandBuffer);
   VK_FROM_HANDLE(panvk_buffer, buffer, _buffer);

   if (drawCount == 0)
      return;

   begin_draw_call(cmdbuf);

   /* The helper keeps the draws inside the index buffer: it clamps the
    * index count to what info.index.buffer_size holds after firstIndex. A
    * null index buffer is replaced in jm_draw_emit(). */
   const struct panvk_draw_info info = {
      .index = panvk_draw_info_index(cmdbuf, 0),
      .vertex.count = 1,
      .instance.count = 1,
      .indirect.buffer_dev_addr = panvk_buffer_gpu_ptr(buffer, offset),
      .indirect.draw_count = drawCount,
      .indirect.stride = stride,
      .prim = panvk_get_client_prim(cmdbuf),
   };

   panvk_cmd_draw_indirect(cmdbuf, &info);
}

/* A draw call with a count buffer that lays down more MALLOC_VERTEX jobs
 * than this is reported as a performance problem. */
#define PANVK_JM_COUNT_DRAW_PERF_JOBS 4096

/* How many draws to lay down for a draw call with a count buffer. Each of
 * them costs its jobs and descriptors whether the count lets it happen or
 * not, and maxDrawCount is only bound by the size of the buffer holding the
 * commands. The count is what a valid application keeps within
 * maxDrawIndirectCount (VUID-vkCmdDrawIndirectCount-countBuffer-02717), so
 * the draws past that limit can't happen.
 *
 * The draws the count leaves out still take memory until the command buffer
 * is reset, the job manager walks their Null jobs, and with a geometry shader
 * each of them has a chain of compute jobs in front of it. A draw call whose
 * draws may take more than PANVK_JM_COUNT_DRAW_PERF_JOBS jobs, counted with
 * the upper bound of jm_draw_max_jobs_per_draw() jobs per draw, is reported
 * through vk_perf(). */
static uint32_t
clamp_max_draw_count(struct panvk_cmd_buffer *cmdbuf, uint32_t max_draw_count)
{
   const struct panvk_physical_device *phys_dev =
      to_panvk_physical_device(cmdbuf->vk.base.device->physical);
   const uint32_t draw_count =
      MIN2(max_draw_count, phys_dev->vk.properties.maxDrawIndirectCount);
   const uint32_t jobs_per_draw = jm_draw_max_jobs_per_draw(cmdbuf);

   if ((uint64_t)draw_count * jobs_per_draw > PANVK_JM_COUNT_DRAW_PERF_JOBS) {
      const bool gs = panvk_jm_poly_needed(cmdbuf);

      vk_perf(VK_LOG_OBJS(&cmdbuf->vk.base),
              "Indirect draw with a count buffer: %u draws of up to %u jobs "
              "each%s are laid down, whatever the count",
              draw_count, jobs_per_draw,
              gs ? " and a geometry shader chain" : "");
   }

   return draw_count;
}

VKAPI_ATTR void VKAPI_CALL
panvk_per_arch(CmdDrawIndirectByteCountEXT)(
   VkCommandBuffer commandBuffer, uint32_t instanceCount,
   uint32_t firstInstance, VkBuffer counterBuffer,
   VkDeviceSize counterBufferOffset, uint32_t counterOffset,
   uint32_t vertexStride)
{
   VK_FROM_HANDLE(panvk_cmd_buffer, cmdbuf, commandBuffer);
   VK_FROM_HANDLE(panvk_buffer, counter_buffer, counterBuffer);

   if (instanceCount == 0)
      return;

   begin_draw_call(cmdbuf);

   /* The vertex count is a division away from what is in the counter buffer:
    * a job makes an indirect draw command of it, and the draw is an ordinary
    * indirect draw from there. */
   const struct panvk_jm_xfb_byte_count byte_count = {
      .counter = panvk_buffer_gpu_ptr(counter_buffer, counterBufferOffset),
      .counter_offset = counterOffset,
      .vertex_stride = vertexStride,
      .instance_count = instanceCount,
      .first_instance = firstInstance,
   };
   const uint64_t cmd =
      panvk_per_arch(jm_xfb_byte_count_draw)(cmdbuf, &byte_count);
   if (!cmd)
      return;

   const struct panvk_draw_info info = {
      .vertex.count = 1,
      .instance.count = 1,
      .indirect.buffer_dev_addr = cmd,
      .indirect.draw_count = 1,
      .indirect.stride = sizeof(VkDrawIndirectCommand),
      .prim = panvk_get_client_prim(cmdbuf),
   };

   panvk_cmd_draw_indirect_after(cmdbuf, &info, cmdbuf->cur_batch,
                                 panvk_jm_last_job(cmdbuf->cur_batch));
}

VKAPI_ATTR void VKAPI_CALL
panvk_per_arch(CmdDrawIndirectCount)(VkCommandBuffer commandBuffer,
                                     VkBuffer _buffer, VkDeviceSize offset,
                                     VkBuffer countBuffer,
                                     VkDeviceSize countBufferOffset,
                                     uint32_t maxDrawCount, uint32_t stride)
{
   VK_FROM_HANDLE(panvk_cmd_buffer, cmdbuf, commandBuffer);
   VK_FROM_HANDLE(panvk_buffer, buffer, _buffer);
   VK_FROM_HANDLE(panvk_buffer, count_buffer, countBuffer);

   begin_draw_call(cmdbuf);

   maxDrawCount = clamp_max_draw_count(cmdbuf, maxDrawCount);
   if (maxDrawCount == 0)
      return;

   const struct panvk_draw_info info = {
      .vertex.count = 1,
      .instance.count = 1,
      .indirect.buffer_dev_addr = panvk_buffer_gpu_ptr(buffer, offset),
      .indirect.count_buffer_dev_addr =
         panvk_buffer_gpu_ptr(count_buffer, countBufferOffset),
      .indirect.draw_count = maxDrawCount,
      .indirect.stride = stride,
      .prim = panvk_get_client_prim(cmdbuf),
   };

   panvk_cmd_draw_indirect(cmdbuf, &info);
}

VKAPI_ATTR void VKAPI_CALL
panvk_per_arch(CmdDrawIndexedIndirectCount)(VkCommandBuffer commandBuffer,
                                            VkBuffer _buffer,
                                            VkDeviceSize offset,
                                            VkBuffer countBuffer,
                                            VkDeviceSize countBufferOffset,
                                            uint32_t maxDrawCount,
                                            uint32_t stride)
{
   VK_FROM_HANDLE(panvk_cmd_buffer, cmdbuf, commandBuffer);
   VK_FROM_HANDLE(panvk_buffer, buffer, _buffer);
   VK_FROM_HANDLE(panvk_buffer, count_buffer, countBuffer);

   begin_draw_call(cmdbuf);

   maxDrawCount = clamp_max_draw_count(cmdbuf, maxDrawCount);
   if (maxDrawCount == 0)
      return;

   /* See CmdDrawIndexedIndirect() for the index buffer. */
   const struct panvk_draw_info info = {
      .index = panvk_draw_info_index(cmdbuf, 0),
      .vertex.count = 1,
      .instance.count = 1,
      .indirect.buffer_dev_addr = panvk_buffer_gpu_ptr(buffer, offset),
      .indirect.count_buffer_dev_addr =
         panvk_buffer_gpu_ptr(count_buffer, countBufferOffset),
      .indirect.draw_count = maxDrawCount,
      .indirect.stride = stride,
      .prim = panvk_get_client_prim(cmdbuf),
   };

   panvk_cmd_draw_indirect(cmdbuf, &info);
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

   /* The render pass lowering can fold the layout transition of an
    * attachment into vkCmdBeginRendering() instead of a barrier. */
   panvk_per_arch(jm_crc_invalidate_for_rendering)(cmdbuf, pRenderingInfo);

   state->render.active = true;
}

VKAPI_ATTR void VKAPI_CALL
panvk_per_arch(CmdEndRendering2KHR)(
   VkCommandBuffer commandBuffer,
   UNUSED const VkRenderingEndInfoKHR *pRenderingEndInfo)
{
   VK_FROM_HANDLE(panvk_cmd_buffer, cmdbuf, commandBuffer);

   cmdbuf->state.gfx.render.active = false;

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
