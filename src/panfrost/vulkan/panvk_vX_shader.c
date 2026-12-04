/*
 * Copyright © 2025 Arm Ltd.
 * Copyright © 2021 Collabora Ltd.
 * Copyright © 2019-2026 Google LLC
 *
 * Also derived from anv_pipeline.c which is
 * Copyright © 2015 Intel Corporation
 *
 * SPDX-License-Identifier: MIT
 */

#include "genxml/gen_macros.h"

#include "panvk_cmd_buffer.h"
#include "panvk_descriptor_set_layout.h"
#include "panvk_device.h"
#include "panvk_instance.h"
#include "panvk_mempool.h"
#include "panvk_nir.h"
#include "panvk_physical_device.h"
#include "panvk_sampler.h"
#include "panvk_shader.h"

#if PAN_ARCH == 9
#include "panvk_clip_distance.h"
#include "panvk_meta.h"
#include "panvk_robust2.h"
#endif

#include "spirv/nir_spirv.h"
#include "util/hash_table.h"
#include "util/memstream.h"
#include "util/mesa-blake3.h"
#include "util/shader_stats.h"
#include "util/u_dynarray.h"
#include "util/u_hexdump.h"
#include "util/u_memory.h"
#include "nir_builder.h"
#include "nir_conversion_builder.h"
#include "nir_deref.h"
#include "poly/nir/poly_nir.h"

#include "shader_enums.h"
#include "vk_graphics_state.h"
#include "vk_nir_convert_ycbcr.h"
#include "vk_shader_module.h"
#include "vk_ycbcr_conversion.h"

#include "compiler/bifrost/bifrost_nir.h"
#include "compiler/bifrost/bifrost_compile.h"
#include "compiler/pan_compiler.h"
#include "compiler/pan_nir.h"
#include "gallium/include/pipe/p_defines.h"
#include "pan_shader.h"

#include "vk_log.h"
#include "vk_pipeline.h"
#include "vk_pipeline_layout.h"
#include "vk_shader.h"
#include "vk_util.h"

#define FAU_WORD_COUNT 64

#if PAN_ARCH == 9
static VkQueryPipelineStatisticFlagBits
pipe_stat_to_vk(enum pipe_statistics_query_index query)
{
   switch (query) {
   case PIPE_STAT_QUERY_IA_VERTICES:
      return VK_QUERY_PIPELINE_STATISTIC_INPUT_ASSEMBLY_VERTICES_BIT;
   case PIPE_STAT_QUERY_IA_PRIMITIVES:
      return VK_QUERY_PIPELINE_STATISTIC_INPUT_ASSEMBLY_PRIMITIVES_BIT;
   case PIPE_STAT_QUERY_VS_INVOCATIONS:
      return VK_QUERY_PIPELINE_STATISTIC_VERTEX_SHADER_INVOCATIONS_BIT;
   case PIPE_STAT_QUERY_GS_INVOCATIONS:
      return VK_QUERY_PIPELINE_STATISTIC_GEOMETRY_SHADER_INVOCATIONS_BIT;
   case PIPE_STAT_QUERY_GS_PRIMITIVES:
      return VK_QUERY_PIPELINE_STATISTIC_GEOMETRY_SHADER_PRIMITIVES_BIT;
   case PIPE_STAT_QUERY_C_INVOCATIONS:
      return VK_QUERY_PIPELINE_STATISTIC_CLIPPING_INVOCATIONS_BIT;
   case PIPE_STAT_QUERY_C_PRIMITIVES:
      return VK_QUERY_PIPELINE_STATISTIC_CLIPPING_PRIMITIVES_BIT;
   case PIPE_STAT_QUERY_PS_INVOCATIONS:
      return VK_QUERY_PIPELINE_STATISTIC_FRAGMENT_SHADER_INVOCATIONS_BIT;
   case PIPE_STAT_QUERY_HS_INVOCATIONS:
      return VK_QUERY_PIPELINE_STATISTIC_TESSELLATION_CONTROL_SHADER_PATCHES_BIT;
   case PIPE_STAT_QUERY_DS_INVOCATIONS:
      return VK_QUERY_PIPELINE_STATISTIC_TESSELLATION_EVALUATION_SHADER_INVOCATIONS_BIT;
   case PIPE_STAT_QUERY_CS_INVOCATIONS:
      return VK_QUERY_PIPELINE_STATISTIC_COMPUTE_SHADER_INVOCATIONS_BIT;
   default:
      UNREACHABLE("Statistic without a Vulkan counterpart");
   }
}

/* Where a kernel of src/poly adds to a statistic: the GPU report of its
 * counter in the active pipeline statistics query, the out-of-bounds address
 * (writes are dropped) if the statistic is not being counted.
 *
 * The poly.pipeline_stats sysval is the GPU report of the first counter of
 * the query and poly.pipeline_stats_flags its statistics, both zero if no
 * query is active. The counters are in the order of the statistic bits,
 * PANVK_QUERY_COUNTER_STRIDE bytes apart (panvk_query_pool.h). Geometry
 * shader statistics only count when the geometry shader is the application's
 * (poly.is_api_gs). */
static nir_def *
load_stat_query_address(nir_builder *b, enum pipe_statistics_query_index query)
{
   const VkQueryPipelineStatisticFlagBits stat = pipe_stat_to_vk(query);
   nir_def *base = load_sysval(b, graphics, 64, poly.pipeline_stats);
   nir_def *flags = load_sysval(b, graphics, 32, poly.pipeline_stats_flags);
   nir_def *counter = nir_bit_count(b, nir_iand_imm(b, flags, stat - 1));
   nir_def *addr = nir_iadd(
      b, base,
      nir_u2u64(b, nir_imul_imm(b, counter, PANVK_QUERY_COUNTER_STRIDE)));
   nir_def *counted = nir_ine_imm(b, nir_iand_imm(b, flags, stat), 0);

   if (query == PIPE_STAT_QUERY_GS_INVOCATIONS ||
       query == PIPE_STAT_QUERY_GS_PRIMITIVES) {
      nir_def *is_api_gs = load_sysval(b, graphics, 32, poly.is_api_gs);
      counted = nir_iand(b, counted, nir_ine_imm(b, is_api_gs, 0));
   }

   return nir_bcsel(b, counted, addr, nir_imm_int64(b, PAN_SHADER_OOB_ADDRESS));
}
#endif

struct panvk_lower_sysvals_context {
   struct panvk_shader_variant *shader;
   const struct vk_graphics_pipeline_state *state;
};

static bool
panvk_lower_sysvals(nir_builder *b, nir_instr *instr, void *data)
{
   if (instr->type != nir_instr_type_intrinsic)
      return false;

   const struct panvk_lower_sysvals_context *ctx = data;
   nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
   unsigned bit_size = intr->def.bit_size;
   nir_def *val = NULL;
   b->cursor = nir_before_instr(instr);

   switch (intr->intrinsic) {
   case nir_intrinsic_load_base_workgroup_id:
      val = load_sysval(b, compute, bit_size, base);
      break;
   case nir_intrinsic_load_num_workgroups:
      val = load_sysval(b, compute, bit_size, num_work_groups);
      break;
   case nir_intrinsic_load_workgroup_size:
      val = load_sysval(b, compute, bit_size, local_group_size);
      break;
   case nir_intrinsic_load_viewport_scale:
      val = load_sysval(b, graphics, bit_size, viewport.scale);
      break;
   case nir_intrinsic_load_viewport_offset:
      val = load_sysval(b, graphics, bit_size, viewport.offset);
      break;
   case nir_intrinsic_load_first_vertex:
      val = load_sysval(b, graphics, bit_size, vs.first_vertex);
      break;
   case nir_intrinsic_load_base_instance:
      val = load_sysval(b, graphics, bit_size, vs.base_instance);
      break;
   case nir_intrinsic_load_noperspective_varyings_pan:
      /* TODO: use a VS epilog specialized on constant noperspective_varyings
       * with VK_EXT_graphics_pipeline_libraries and VK_EXT_shader_object */
      assert(b->shader->info.stage == MESA_SHADER_VERTEX);
      val = load_sysval(b, graphics, bit_size, vs.noperspective_varyings);
      break;

#if PAN_ARCH < 9
   case nir_intrinsic_load_raw_vertex_offset:
      val = load_sysval(b, graphics, bit_size, vs.raw_vertex_offset);
      break;
   case nir_intrinsic_load_layer_id:
      assert(b->shader->info.stage == MESA_SHADER_FRAGMENT);
      val = load_sysval(b, graphics, bit_size, layer_id);
      break;
   case nir_intrinsic_load_view_index:
      assert(b->shader->info.stage != MESA_SHADER_COMPUTE);
      if (ctx->state->mv->view_mask == 0)
         val = nir_imm_zero(b, 1, 32);
      else
         val = load_sysval(b, graphics, bit_size, layer_id);
      break;
#else
   case nir_intrinsic_load_view_index:
      if (ctx->state->mv->view_mask == 0) {
         val = nir_imm_zero(b, 1, 32);
         break;
      } else if (b->shader->info.stage == MESA_SHADER_VERTEX) {
#if PAN_ARCH == 9
         /* v9 has no hardware multiview and the JM backend replays the draw
          * once per view, passing the view index as the layer_id sysval,
          * exactly like Bifrost.
          */
         val = load_sysval(b, graphics, bit_size, layer_id);
         break;
#else
         /* On v14+ we have real multiview and view_index comes from a preload
          * in the vertex stage.  On v10-v13, view_index in vertex shaders gets
          * lowered away by nir_lower_multiview() so we should never see it
          * here.
          */
         assert(PAN_ARCH >= 14);
         return false;
#endif
      }

      /* For fragment shaders, it's the same as layer_id */
      assert(b->shader->info.stage == MESA_SHADER_FRAGMENT);
      FALLTHROUGH;

   case nir_intrinsic_load_layer_id:
      val = nir_load_frame_arg_pan(b);
      val = nir_extract_u8_imm(b, nir_u2u32(b, val), 0);
      break;
#endif

   case nir_intrinsic_load_draw_id:
      /* Multidraw is supported on v10. */
      if (PAN_ARCH >= 10)
         return false;

      /* The vertex shader, or its compute variant when it feeds a geometry
       * shader: that one is a compute shader by the time it gets here. */
      assert(b->shader->info.stage == MESA_SHADER_VERTEX ||
             b->shader->info.stage == MESA_SHADER_COMPUTE);
#if PAN_ARCH == 9
      /* There is no draw ID in a MALLOC_VERTEX job. The indirect draw
       * helper writes it in the FAUs along with the other draw
       * parameters. */
      val = load_sysval(b, graphics, bit_size, vs.draw_id);
#else
      /* TODO: We only implement single-draw direct and indirect draws, so this
       * is sufficient. We'll revisit this when we get around to implementing
       * multidraw. */
      val = nir_imm_int(b, 0);
#endif
      break;

   case nir_intrinsic_load_printf_buffer_address:
      val = load_sysval(b, common, bit_size, printf_buffer_address);
      break;

   case nir_intrinsic_load_blend_descriptor_pan: {
      uint32_t loc = nir_intrinsic_base(intr);
      val = load_sysval(b, graphics, bit_size, fs.blend_descs[loc]);
      break;
   }

   case nir_intrinsic_load_input_attachment_target_pan: {
      const struct vk_input_attachment_location_state *ial =
         ctx->state ? ctx->state->ial : NULL;

      if (ial && nir_src_is_const(intr->src[0])) {
         uint32_t index = nir_src_as_uint(intr->src[0]);
         uint32_t depth_idx = ial->depth_att == MESA_VK_ATTACHMENT_NO_INDEX
                                 ? 0
                                 : ial->depth_att + 1;
         uint32_t stencil_idx = ial->stencil_att == MESA_VK_ATTACHMENT_NO_INDEX
                                   ? 0
                                   : ial->stencil_att + 1;
         uint32_t target = ~0;

         if (depth_idx == index || stencil_idx == index) {
            target = PANVK_ZS_ATTACHMENT;
         } else {
            for (unsigned i = 0; i < ial->color_attachment_count; i++) {
               if (ial->color_map[i] == MESA_VK_ATTACHMENT_UNUSED)
                  continue;

               if (ial->color_map[i] + 1 == index) {
                  target = PANVK_COLOR_ATTACHMENT(i);
                  break;
               }
            }
         }

         val = nir_imm_int(b, target);
      } else {
         nir_def *ia_info =
            load_sysval_entry(b, graphics, bit_size, iam, intr->src[0].ssa);

         val = nir_channel(b, ia_info, 0);
      }
      break;
   }

   case nir_intrinsic_load_input_attachment_conv_pan: {
      nir_def *ia_info =
         load_sysval_entry(b, graphics, bit_size, iam, intr->src[0].ssa);

      val = nir_channel(b, ia_info, 1);
      break;
   }

   case nir_intrinsic_load_ro_sink_address_poly:
      val = nir_imm_int64(b, PAN_SHADER_OOB_ADDRESS);
      break;

   case nir_intrinsic_ro_to_rw_poly:
      /* Read-only and read-write mappings are the same address here. */
      val = intr->src[0].ssa;
      break;

   case nir_intrinsic_load_vertex_param_buffer_poly:
      val = load_sysval(b, graphics, bit_size, poly.vertex_params);
      break;
   case nir_intrinsic_load_geometry_param_buffer_poly:
      val = load_sysval(b, graphics, bit_size, poly.geometry_params);
      break;
   case nir_intrinsic_load_tess_param_buffer_poly:
      val = load_sysval(b, graphics, bit_size, poly.tess_params);
      break;
   case nir_intrinsic_load_rasterization_stream:
      val = load_sysval(b, graphics, bit_size, poly.rasterization_stream);
      break;
   case nir_intrinsic_load_provoking_last:
      val = load_sysval(b, graphics, bit_size, poly.provoking_vertex);
      break;

   case nir_intrinsic_load_stat_query_address_poly:
#if PAN_ARCH == 9
      val = load_stat_query_address(b, nir_intrinsic_base(intr));
#else
      /* TODO: we don't support stat queries yet */
      val = nir_imm_int64(b, PAN_SHADER_OOB_ADDRESS);
#endif
      break;

   default:
      return false;
   }

   assert(val->num_components == intr->def.num_components);

   b->cursor = nir_after_instr(instr);
   nir_def_rewrite_uses(&intr->def, val);
   return true;
}

#if PAN_ARCH < 9
struct lower_layer_writes_ctx {
   nir_variable *layer_var;
   nir_variable *pos_var;
};

/* Move the vertex being output out of the way if it doesn't belong to the
 * layer the draw is replayed for. */
static void
filter_layer(nir_builder *b, const struct lower_layer_writes_ctx *ctx)
{
   nir_def *layer = nir_load_var(b, ctx->layer_var);
   nir_def *ref_layer = load_sysval(b, graphics, 32, layer_id);

   nir_push_if(b, nir_ine(b, layer, ref_layer));
   nir_def *inf_pos = nir_imm_vec4(b, INFINITY, INFINITY, INFINITY, 1.0f);
   nir_store_var(b, ctx->pos_var, inf_pos, 0xf);
   nir_pop_if(b, NULL);
}

static bool
filter_layer_at_emit_vertex(nir_builder *b, nir_intrinsic_instr *intr,
                            void *data)
{
   if (intr->intrinsic != nir_intrinsic_emit_vertex)
      return false;

   b->cursor = nir_before_instr(&intr->instr);
   filter_layer(b, data);
   return true;
}

static bool
lower_layer_writes(nir_shader *nir)
{
   if (nir->info.stage == MESA_SHADER_FRAGMENT)
      return false;

   struct lower_layer_writes_ctx ctx = {0};

   nir_foreach_variable_with_modes(var, nir, nir_var_shader_out) {
      if (var->data.location == VARYING_SLOT_LAYER)
         ctx.layer_var = var;

      if (var->data.location == VARYING_SLOT_POS)
         ctx.pos_var = var;
   }

   nir_function_impl *impl = nir_shader_get_entrypoint(nir);
   if (!ctx.layer_var || !ctx.pos_var)
      return nir_no_progress(impl);

   /* Clear nir_variable_data and make it a temporary */
   ctx.layer_var->data = (nir_variable_data) {
      .mode = nir_var_shader_temp,
   };

   if (nir->info.stage == MESA_SHADER_GEOMETRY) {
      /* A geometry shader has no single place where its outputs are final:
       * each EmitVertex() outputs a vertex with the layer and the position
       * written so far. Filter there. The vertices of a primitive are
       * expected to agree on the layer (only the one of the provoking vertex
       * counts), so a primitive goes away as a whole. */
      nir_shader_intrinsics_pass(nir, filter_layer_at_emit_vertex,
                                 nir_metadata_none, &ctx);
   } else {
      nir_builder b = nir_builder_create(impl);
      nir_foreach_pred(block, impl->end_block) {
         b.cursor = nir_after_block_before_jump(block);
         filter_layer(&b, &ctx);
      }
   }

   nir_progress(true, impl, nir_metadata_none);

   /* Finally, fix up any references to layer, which is now a temporary */
   nir_fixup_deref_modes(nir);

   return true;
}
#endif

#if PAN_ARCH == 9
/* The JM backend renders layered framebuffers with one draw per layer, and
 * several viewports with one draw per viewport: a job has a single scissor,
 * and the viewport transform is done by the vertex stage. The vertex stage
 * that runs in the MALLOC_VERTEX job moves the primitives that belong to
 * another layer or viewport out of the way. That stage is the hardware
 * variant of a vertex shader or the rasterization variant of a geometry
 * shader. The filter goes there, once the outputs are store_output
 * intrinsics. The variants that run as compute jobs run once for all the
 * layers and viewports, and keep gl_Layer and gl_ViewportIndex as outputs
 * without filter: only the last pre-rasterization stage selects the layer
 * and the viewport.
 *
 * The position, gl_Layer and gl_ViewportIndex outputs are stored to local
 * variables instead, and the position is output once at the end of the
 * shader, moved out of the way if the layer or the viewport is not the one
 * the draw is replayed for. */
struct replay_filter_ctx {
   nir_variable *pos_var;
   nir_variable *layer_var;
   nir_variable *viewport_var;

   /* How the shader outputs the position. */
   nir_io_semantics pos_sem;
   nir_alu_type pos_type;
   unsigned pos_base;
   unsigned pos_mask;
};

static bool
writes_output(nir_shader *nir, gl_varying_slot location)
{
   nir_foreach_block(block, nir_shader_get_entrypoint(nir)) {
      nir_foreach_instr(instr, block) {
         if (instr->type != nir_instr_type_intrinsic)
            continue;

         nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
         if (intr->intrinsic == nir_intrinsic_store_output &&
             nir_intrinsic_io_semantics(intr).location == location)
            return true;
      }
   }

   return false;
}

static bool
store_replay_output_to_var(nir_builder *b, nir_intrinsic_instr *intr,
                           void *data)
{
   struct replay_filter_ctx *ctx = data;

   if (intr->intrinsic != nir_intrinsic_store_output)
      return false;

   const nir_io_semantics sem = nir_intrinsic_io_semantics(intr);
   const unsigned mask = nir_intrinsic_write_mask(intr)
                         << nir_intrinsic_component(intr);
   nir_variable *var;

   switch (sem.location) {
   case VARYING_SLOT_POS:
      var = ctx->pos_var;
      ctx->pos_sem = sem;
      ctx->pos_type = nir_intrinsic_src_type(intr);
      ctx->pos_base = nir_intrinsic_base(intr);
      ctx->pos_mask |= mask;
      break;
   case VARYING_SLOT_LAYER:
      var = ctx->layer_var;
      break;
   case VARYING_SLOT_VIEWPORT:
      var = ctx->viewport_var;
      break;
   default:
      return false;
   }

   /* None of those outputs is an array, and all are 32-bit. */
   nir_def *value = intr->src[0].ssa;
   assert(nir_src_is_const(intr->src[1]) && nir_src_as_uint(intr->src[1]) == 0);
   assert(value->bit_size == 32);

   b->cursor = nir_before_instr(&intr->instr);

   const unsigned num_comps = glsl_get_vector_elements(var->type);
   nir_def *comps[NIR_MAX_VEC_COMPONENTS];
   for (unsigned c = 0; c < num_comps; c++) {
      comps[c] = (mask & BITFIELD_BIT(c))
                    ? nir_channel(b, value, c - nir_intrinsic_component(intr))
                    : nir_undef(b, 1, 32);
   }

   nir_store_var(b, var, nir_vec(b, comps, num_comps), mask);
   nir_instr_remove(&intr->instr);
   return true;
}

static bool
lower_replay_filter_outputs(nir_shader *nir)
{
   nir_function_impl *impl = nir_shader_get_entrypoint(nir);
   const bool writes_layer = writes_output(nir, VARYING_SLOT_LAYER);
   const bool writes_viewport = writes_output(nir, VARYING_SLOT_VIEWPORT);

   if (!writes_layer && !writes_viewport)
      return nir_no_progress(impl);

   nir_builder b = nir_builder_at(nir_before_impl(impl));
   struct replay_filter_ctx ctx = {
      .pos_var = nir_local_variable_create(impl, glsl_vec4_type(), "pos"),
      .layer_var = nir_local_variable_create(impl, glsl_int_type(), "layer"),
      .viewport_var =
         nir_local_variable_create(impl, glsl_int_type(), "viewport"),
   };

   /* An invocation that doesn't write gl_Layer or gl_ViewportIndex, whose
    * layer or viewport is undefined, goes to layer or viewport 0. */
   nir_store_var(&b, ctx.layer_var, nir_imm_int(&b, 0), 0x1);
   nir_store_var(&b, ctx.viewport_var, nir_imm_int(&b, 0), 0x1);

   nir_shader_intrinsics_pass(nir, store_replay_output_to_var,
                              nir_metadata_control_flow, &ctx);

   /* Without a position, nothing gets rasterized. */
   if (ctx.pos_mask) {
      nir_foreach_pred(block, impl->end_block) {
         b.cursor = nir_after_block_before_jump(block);

         /* Only the sysvals of what the shader writes are read: the draw is
          * replayed per layer or per viewport if the shader reads layer_id
          * or viewport_id. */
         nir_def *reject = nir_imm_false(&b);

         if (writes_layer) {
            nir_def *layer = nir_load_var(&b, ctx.layer_var);
            nir_def *ref_layer = load_sysval(&b, graphics, 32, layer_id);

            reject = nir_ior(&b, reject, nir_ine(&b, layer, ref_layer));
         }

         if (writes_viewport) {
            nir_def *viewport = nir_load_var(&b, ctx.viewport_var);
            nir_def *ref_viewport =
               load_sysval(&b, graphics, 32, viewport_id);

            reject = nir_ior(&b, reject, nir_ine(&b, viewport, ref_viewport));
         }

         nir_def *inf_pos =
            nir_imm_vec4(&b, INFINITY, INFINITY, INFINITY, 1.0f);
         nir_def *pos =
            nir_bcsel(&b, reject, inf_pos, nir_load_var(&b, ctx.pos_var));

         nir_store_output(&b, pos, nir_imm_int(&b, 0), .base = ctx.pos_base,
                          .write_mask = ctx.pos_mask,
                          .src_type = ctx.pos_type,
                          .io_semantics = ctx.pos_sem);
      }
   }

   nir->info.outputs_written &= ~(VARYING_BIT_LAYER | VARYING_BIT_VIEWPORT);

   nir_progress(true, impl, nir_metadata_control_flow);
   return true;
}

static void
panvk_lower_replay_filter(nir_shader *nir)
{
   bool progress = false;

   NIR_PASS(progress, nir, lower_replay_filter_outputs);
   if (progress) {
      NIR_PASS(_, nir, nir_lower_vars_to_ssa);
      NIR_PASS(_, nir, nir_recompute_io_bases, nir_var_shader_out);
   }
}

/* A fragment shader reads gl_ViewportIndex from the viewport_id sysval,
 * which holds the viewport the draw is replayed for, and zero when the draw
 * is not replayed per viewport: the primitives that are drawn then go to
 * viewport 0. */
static bool
lower_fs_viewport_read(nir_shader *nir)
{
   nir_function_impl *impl = nir_shader_get_entrypoint(nir);
   nir_variable *viewport_var = nir_find_variable_with_location(
      nir, nir_var_shader_in, VARYING_SLOT_VIEWPORT);

   if (!viewport_var)
      return nir_no_progress(impl);

   /* Clear nir_variable_data and make it a temporary */
   viewport_var->data = (nir_variable_data){
      .mode = nir_var_shader_temp,
   };

   nir_builder b = nir_builder_at(nir_before_impl(impl));
   nir_store_var(&b, viewport_var, load_sysval(&b, graphics, 32, viewport_id),
                 0x1);

   nir_progress(true, impl, nir_metadata_none);

   /* Fix up the references to the input, which is now a temporary */
   nir_fixup_deref_modes(nir);

   return true;
}
#endif

#if PAN_ARCH >= 9
static bool
mark_all_access_non_uniform(nir_builder *b, nir_instr *instr, void *data)
{
   switch (instr->type) {
   case nir_instr_type_tex: {
      nir_tex_instr *tex = nir_instr_as_tex(instr);

      for (unsigned i = 0; i < tex->num_srcs; i++) {
         switch (tex->src[i].src_type) {
         case nir_tex_src_texture_offset:
         case nir_tex_src_texture_handle:
            tex->texture_non_uniform = true;
            break;

         case nir_tex_src_sampler_offset:
         case nir_tex_src_sampler_handle:
            tex->sampler_non_uniform = true;
            break;

         default:
            break;
         }
      }

      return true;
   }
   case nir_instr_type_intrinsic: {
      nir_intrinsic_instr *intrin = nir_instr_as_intrinsic(instr);

      switch (intrin->intrinsic) {
      case nir_intrinsic_load_ubo:
      case nir_intrinsic_load_ssbo:
      case nir_intrinsic_store_ssbo:
      case nir_intrinsic_ssbo_atomic:
      case nir_intrinsic_ssbo_atomic_swap:
      case nir_intrinsic_image_load:
      case nir_intrinsic_image_sparse_load:
      case nir_intrinsic_image_store:
      case nir_intrinsic_image_atomic:
      case nir_intrinsic_image_atomic_swap:
      case nir_intrinsic_image_size:
      case nir_intrinsic_image_samples:
      case nir_intrinsic_image_deref_load:
      case nir_intrinsic_image_deref_sparse_load:
      case nir_intrinsic_image_deref_store:
      case nir_intrinsic_image_deref_atomic:
      case nir_intrinsic_image_deref_atomic_swap:
      case nir_intrinsic_image_deref_levels:
      case nir_intrinsic_image_deref_size:
      case nir_intrinsic_image_deref_samples:
      case nir_intrinsic_image_deref_samples_identical:
         nir_intrinsic_set_access(
            intrin, nir_intrinsic_access(intrin) | ACCESS_NON_UNIFORM);
         return true;
      default:
         return false;
      }
   }
   default:
      return false;
   }
}
#endif

static bool
panvk_can_merge_workgroups(nir_shader *nir)
{
#if PAN_ARCH < 9
   return false;
#else
   if (!mesa_shader_stage_uses_workgroup(nir->info.stage))
      return false;

   bool allow_merging_workgroups = valhall_can_merge_workgroups(nir);

   /* With merged workgroups, we need to use different divergence analysis
    * options to take into account that threads from different workgroups
    * may be in the same subgroup */
   if (allow_merging_workgroups) {
      nir->options = pan_get_nir_shader_compiler_options(
         PAN_ARCH, MESA_SHADER_COMPUTE, true);
      /* Invalidate the old divergence analysis */
      nir_foreach_function_impl(impl, nir)
         nir_progress(true, impl, ~nir_metadata_divergence);

   }

   return allow_merging_workgroups;
#endif
}

static void
panvk_lower_non_uniform(nir_shader *nir, bool allow_merging_workgroups)
{
#if PAN_ARCH >= 9
   /* Accesses that were uniform in the source shader may now be
    * nonuniform. To handle this, we just flag everything as nonuniform and
    * then let nir_opt_non_uniform_access figure out which ones can really be
    * nonuniform based on divergence analysis
    */
   if (allow_merging_workgroups)
      NIR_PASS(_, nir, nir_shader_instructions_pass,
               mark_all_access_non_uniform,
               nir_metadata_control_flow |
                  nir_metadata_live_defs |
                  nir_metadata_instr_index,
               NULL);
#endif

   /* nir_lower_non_uniform_access needs to run after lowering UBO and SSBO
    * IO. This means we run it after nir_lower_descriptors, which reads the
    * array indices, but it's okay because lower_descriptors treats all
    * dynamic indices the same. */
   enum nir_lower_non_uniform_access_type lower_non_uniform_access_types =
      nir_lower_non_uniform_ubo_access |
      nir_lower_non_uniform_ssbo_access |
      nir_lower_non_uniform_texture_access |
      nir_lower_non_uniform_texture_query |
      nir_lower_non_uniform_image_access |
      nir_lower_non_uniform_image_query |
      nir_lower_non_uniform_get_ssbo_size;
#if PAN_ARCH < 9
   lower_non_uniform_access_types |=
      nir_lower_non_uniform_texture_offset_access;
#endif

   /* In practice, most shaders do not have non-uniform-qualified accesses
    * thus a cheaper and likely to fail check is run first. */
   if (allow_merging_workgroups ||
       nir_has_non_uniform_access(nir, lower_non_uniform_access_types)) {
      NIR_PASS(_, nir, nir_opt_non_uniform_access);
      struct nir_lower_non_uniform_access_options opts = {
         .types = lower_non_uniform_access_types,
      };
      NIR_PASS(_, nir, nir_lower_non_uniform_access, &opts);
   }
}

static void
shared_type_info(const struct glsl_type *type, unsigned *size, unsigned *align)
{
   assert(glsl_type_is_vector_or_scalar(type));

   uint32_t comp_size =
      glsl_type_is_boolean(type) ? 4 : glsl_get_bit_size(type) / 8;
   unsigned length = glsl_get_vector_elements(type);
   *size = comp_size * length, *align = comp_size * (length == 3 ? 4 : length);
}

static inline nir_address_format
panvk_buffer_ubo_addr_format(VkPipelineRobustnessBufferBehaviorEXT robustness)
{
   switch (robustness) {
   case VK_PIPELINE_ROBUSTNESS_BUFFER_BEHAVIOR_DISABLED_EXT:
   case VK_PIPELINE_ROBUSTNESS_BUFFER_BEHAVIOR_ROBUST_BUFFER_ACCESS_EXT:
   case VK_PIPELINE_ROBUSTNESS_BUFFER_BEHAVIOR_ROBUST_BUFFER_ACCESS_2_EXT:
      return PAN_ARCH < 9 ? nir_address_format_32bit_index_offset
                           : nir_address_format_vec2_index_32bit_offset;
   default:
      UNREACHABLE("Invalid robust buffer access behavior");
   }
}

static inline nir_address_format
panvk_buffer_ssbo_addr_format(VkPipelineRobustnessBufferBehaviorEXT robustness)
{
   switch (robustness) {
   case VK_PIPELINE_ROBUSTNESS_BUFFER_BEHAVIOR_DISABLED_EXT:
      return PAN_ARCH < 9 ? nir_address_format_64bit_global_32bit_offset
                           : nir_address_format_vec2_index_32bit_offset;
   case VK_PIPELINE_ROBUSTNESS_BUFFER_BEHAVIOR_ROBUST_BUFFER_ACCESS_EXT:
   case VK_PIPELINE_ROBUSTNESS_BUFFER_BEHAVIOR_ROBUST_BUFFER_ACCESS_2_EXT:
      return PAN_ARCH < 9 ? nir_address_format_64bit_bounded_global
                           : nir_address_format_vec2_index_32bit_offset;
   default:
      UNREACHABLE("Invalid robust buffer access behavior");
   }
}

static const nir_shader_compiler_options *
panvk_get_nir_options(UNUSED struct vk_physical_device *vk_pdev,
                      mesa_shader_stage stage,
                      UNUSED const struct vk_pipeline_robustness_state *rs)
{
   return pan_get_nir_shader_compiler_options(PAN_ARCH, stage, false);
}

static struct spirv_to_nir_options
panvk_get_spirv_options(UNUSED struct vk_physical_device *vk_pdev,
                        UNUSED mesa_shader_stage stage,
                        const struct vk_pipeline_robustness_state *rs)
{
   return (struct spirv_to_nir_options){
      .ubo_addr_format = panvk_buffer_ubo_addr_format(rs->uniform_buffers),
      .ssbo_addr_format = panvk_buffer_ssbo_addr_format(rs->storage_buffers),
      .phys_ssbo_addr_format = nir_address_format_64bit_global,
      .shared_addr_format = nir_address_format_32bit_offset,
      .min_ubo_alignment = 16,
      .min_ssbo_alignment = 16,
      .debug_info = pan_want_debug_info(PAN_ARCH),
   };
}

static void
panvk_preprocess_nir(struct vk_physical_device *vk_pdev,
                     nir_shader *nir,
                     UNUSED const struct vk_pipeline_robustness_state *rs)
{
   struct panvk_physical_device *pdev = to_panvk_physical_device(vk_pdev);

   /* Lower mediump temporary vars before NIR has the chance to screw it up
    * and delete the mediump information.  On the old back-end, this might be
    * a performance regression because of all the extra f2f it may insert but
    * Kraid is good enough at fusing float conversions into other ALU ops that
    * it doesn't really matter.
    */
   if (pan_use_kraid(PAN_ARCH, nir->info.stage, nir->info.internal)) {
      NIR_PASS(_, nir, nir_lower_mediump_vars,
               nir_var_shader_temp | nir_var_function_temp);
   }

   /* Ensure to regroup output variables at the same location */
   if (nir->info.stage == MESA_SHADER_FRAGMENT)
      NIR_PASS(_, nir, nir_opt_vectorize_io_vars, nir_var_shader_out);

#if PAN_ARCH < 9
   /* The Bifrost JM backend renders layered framebuffers with one draw per
    * layer, so gl_Layer writes are turned into a per-layer primitive filter.
    * v9 does the same in the variant that feeds the rasterizer, see
    * lower_replay_filter_outputs().
    *
    * This needs to be done before lower_io_vars_to_temporaries, because we
    * generate additional writes to gl_Position and we want those to be
    * collected into one by lower_io_vars_to_temporaries.
    */
   NIR_PASS(_, nir, lower_layer_writes);
#endif

#if PAN_ARCH == 9
   if (nir->info.stage == MESA_SHADER_FRAGMENT)
      NIR_PASS(_, nir, lower_fs_viewport_read);
#endif

   NIR_PASS(_, nir, nir_lower_io_vars_to_temporaries,
            nir_shader_get_entrypoint(nir), nir_var_shader_out);

   NIR_PASS(_, nir, nir_lower_global_vars_to_local);
   NIR_PASS(_, nir, nir_split_var_copies);

   NIR_PASS(_, nir, nir_opt_copy_prop_vars);
   NIR_PASS(_, nir, nir_opt_combine_stores, nir_var_all);
   NIR_PASS(_, nir, nir_opt_loop);

   NIR_PASS(_, nir, nir_opt_barrier_modes);
   NIR_PASS(_, nir, nir_opt_acquire_release_barriers, SCOPE_DEVICE);

   /* Do texture lowering here. We need to lower texture stuff
    * now, before we call panvk_per_arch(nir_lower_descriptors)() because some
    * of the texture lowering generates nir_texop_txs which we handle as part
    * of descriptor lowering.
    *
    * TODO: We really should be doing this in common code, not duplicated in
    * panvk. In order to do that, we need to rework the panfrost compile
    * flow to look more like the Intel flow:
    *
    *  1. Compile SPIR-V to NIR and maybe do a tiny bit of lowering that needs
    *     to be done really early.
    *
    *  2. pan_preprocess_nir: Does common lowering and runs the optimization
    *     loop.  Nothing here should be API-specific.
    *
    *  3. Do additional lowering in panvk
    *
    *  4. pan_postprocess_nir: Does final lowering and runs the optimization
    *     loop again.  This can happen as part of the final compile.
    *
    * This would give us a better place to do panvk-specific lowering.
    */
   NIR_PASS(_, nir, nir_lower_system_values);

   nir_lower_compute_system_values_options options = {
      .has_base_workgroup_id = true,
      .shuffle_local_ids_for_quad_derivatives = true,
   };

   NIR_PASS(_, nir, nir_lower_compute_system_values, &options);

   if (nir->info.stage == MESA_SHADER_FRAGMENT)
      NIR_PASS(_, nir, nir_lower_wpos_center);

   assert(pdev->kmod.dev->props.shader_present != 0);
   uint64_t core_max_id =
      util_last_bit(pdev->kmod.dev->props.shader_present) - 1;
   NIR_PASS(_, nir, nir_inline_sysval, nir_intrinsic_load_core_max_id_arm,
            core_max_id);

   pan_preprocess_nir(nir, PAN_ARCH);
}

#if PAN_ARCH == 9
/* Whether the pipeline state tells that the draws of a fragment shader have
 * one sample. */
static bool
fs_is_single_sample(const struct vk_graphics_pipeline_state *state)
{
   return state && state->ms &&
          !BITSET_TEST(state->dynamic,
                       MESA_VK_DYNAMIC_MS_RASTERIZATION_SAMPLES) &&
          state->ms->rasterization_samples == 1;
}
#endif

static void
panvk_hash_state(struct vk_physical_device *device,
                 const struct vk_graphics_pipeline_state *state,
                 const struct vk_features *enabled_features,
                 VkShaderStageFlags stages, blake3_hash blake3_out)
{
   struct mesa_blake3 blake3_ctx;
   _mesa_blake3_init(&blake3_ctx);

   if (state != NULL) {
      /* This doesn't impact the shader compile but it does go in the
       * panvk_shader and gets [de]serialized along with the binary so
       * we need to hash it.
       */
      bool sample_shading_enable =
         state->ms && state->ms->sample_shading_enable;
      _mesa_blake3_update(&blake3_ctx, &sample_shading_enable,
                          sizeof(sample_shading_enable));

      _mesa_blake3_update(&blake3_ctx, &state->mv->view_mask,
                          sizeof(state->mv->view_mask));

      if (state->ial)
         _mesa_blake3_update(&blake3_ctx, state->ial, sizeof(*state->ial));
   }

#if PAN_ARCH == 9
   /* A fragment shader that is compiled alone tests clip distances if the
    * feature is enabled, see jm/panvk_clip_distance.h. */
   if (stages & VK_SHADER_STAGE_FRAGMENT_BIT) {
      const bool clip_distance = enabled_features->shaderClipDistance;
      _mesa_blake3_update(&blake3_ctx, &clip_distance, sizeof(clip_distance));

      /* And the test is another one for draws that have one sample. */
      if (clip_distance) {
         const bool single_sample = fs_is_single_sample(state);
         _mesa_blake3_update(&blake3_ctx, &single_sample,
                             sizeof(single_sample));
      }
   }
#endif

   _mesa_blake3_final(&blake3_ctx, blake3_out);
}

#if PAN_ARCH >= 9
static bool
valhall_pack_buf_idx(nir_builder *b, nir_instr *instr, UNUSED void *data)
{
   if (instr->type != nir_instr_type_intrinsic)
      return false;

   nir_intrinsic_instr *intrin = nir_instr_as_intrinsic(instr);
   unsigned index_src;

   switch (intrin->intrinsic) {
   case nir_intrinsic_load_ubo:
   case nir_intrinsic_load_ssbo:
   case nir_intrinsic_ssbo_atomic:
   case nir_intrinsic_ssbo_atomic_swap:
      index_src = 0;
      break;

   case nir_intrinsic_store_ssbo:
      index_src = 1;
      break;

   default:
      return false;
   }

   nir_def *index = intrin->src[index_src].ssa;

   /* The descriptor lowering pass can add UBO loads, and those already have the
    * right index format. */
   if (index->num_components == 1)
      return false;

   b->cursor = nir_before_instr(&intrin->instr);

   /* The valhall backend expects nir_address_format_32bit_index_offset,
    * but address mode is nir_address_format_vec2_index_32bit_offset to allow
    * us to store the array size, set and index without losing information
    * while walking the descriptor deref chain (needed to do a bound check on
    * the array index when we reach the end of the chain).
    * Turn it back to nir_address_format_32bit_index_offset after IOs
    * have been lowered. */
   nir_def *packed_index =
      nir_iadd(b, nir_channel(b, index, 0), nir_channel(b, index, 1));
   nir_src_rewrite(&intrin->src[index_src], packed_index);
   return true;
}
#endif

static bool
is_robust_ssbo_intr(const nir_intrinsic_instr *intr, UNUSED const void *data)
{
   switch (intr->intrinsic) {
   case nir_intrinsic_store_ssbo:
   case nir_intrinsic_ssbo_atomic:
   case nir_intrinsic_ssbo_atomic_swap:
      return true;
   default:
      return false;
   }
}

static bool
valhall_lower_get_ssbo_size(struct nir_builder *b,
                            nir_intrinsic_instr *intr, void *data)
{
   if (intr->intrinsic != nir_intrinsic_get_ssbo_size)
      return false;

   b->cursor = nir_before_instr(&intr->instr);

   nir_def *res_handle = nir_channel(b, intr->src[0].ssa, 0);
   nir_def *table_idx = nir_ushr_imm(b, res_handle, 24);
   nir_def *res_idx = nir_iand_imm(b, res_handle, BITFIELD_MASK(24));
   nir_def *res_table = nir_ior_imm(b, table_idx, pan_res_handle(62, 0));
   nir_def *buf_idx = nir_iadd(b, res_idx, nir_channel(b, intr->src[0].ssa, 1));
   nir_def *desc_offset = nir_imul_imm(b, buf_idx, PANVK_DESCRIPTOR_SIZE);
   nir_def *size = nir_load_ubo(
      b, 1, 32, res_table, nir_iadd_imm(b, desc_offset, 4), .range = ~0u,
      .align_mul = PANVK_DESCRIPTOR_SIZE, .align_offset = 4);

   nir_def_replace(&intr->def, size);
   return true;
}

static bool
collect_push_constant(struct nir_builder *b, nir_intrinsic_instr *intr,
                      void *data)
{
   if (intr->intrinsic != nir_intrinsic_load_push_constant)
      return false;

   struct panvk_shader_variant *shader = data;
   uint32_t base = nir_intrinsic_base(intr);
   bool is_sysval = base >= SYSVALS_PUSH_CONST_BASE;
   uint32_t offset, size;

   if (is_sysval)
      base -= SYSVALS_PUSH_CONST_BASE;

   /* If the offset is dynamic, we need to flag [base:base+range] as used, to
    * allow global mem access. */
   if (!nir_src_is_const(intr->src[0])) {
      offset = base;
      size = nir_intrinsic_range(intr);

      /* Flag the push_uniforms sysval as needed if we have an indirect offset.
       */
      shader_use_sysval(shader, common, push_uniforms);
   } else {
      offset = base + nir_src_as_uint(intr->src[0]);
      size = (intr->def.bit_size / 8) * intr->def.num_components;
   }

   if (is_sysval)
      shader_use_sysval_range(shader, offset, size);
   else
      shader_use_push_const_range(shader, offset, size);

   return true;
}

static bool
move_push_constant(struct nir_builder *b, nir_intrinsic_instr *intr, void *data)
{
   if (intr->intrinsic != nir_intrinsic_load_push_constant)
      return false;

   struct panvk_shader_variant *shader = data;
   unsigned base = nir_intrinsic_base(intr);
   bool is_sysval = base >= SYSVALS_PUSH_CONST_BASE;

   if (is_sysval)
      base -= SYSVALS_PUSH_CONST_BASE;

   b->cursor = nir_before_instr(&intr->instr);

   if (nir_src_is_const(intr->src[0])) {
      unsigned offset = base + nir_src_as_uint(intr->src[0]);

      /* We place the sysvals first, and then comes the user push constants.
       * We do that so we always have the blend constants at offset 0 for
       * blend shaders. */
      if (is_sysval)
         offset = shader_remapped_sysval_offset(shader, offset);
      else
         offset = shader_remapped_push_const_offset(shader, offset);

      nir_src_rewrite(&intr->src[0], nir_imm_int(b, offset));

      /* We always set the range/base to zero, to make sure no pass is using it
       * after that point. */
      nir_intrinsic_set_base(intr, 0);
      nir_intrinsic_set_range(intr, 0);
   } else {
      /* We don't use load_sysval() on purpose, because it would set
       * .base=SYSVALS_PUSH_CONST_BASE, and we're supposed to force a base of
       * zero in this pass. */
      unsigned push_const_buf_offset = shader_remapped_sysval_offset(
         shader, sysval_offset(common, push_uniforms));
      nir_def *push_const_buf = nir_load_push_constant(
         b, 1, 64, nir_imm_int(b, push_const_buf_offset));
      unsigned push_const_offset = is_sysval ?
         shader_remapped_sysval_offset(shader, base) :
         shader_remapped_push_const_offset(shader, base);
      nir_def *offset = nir_iadd_imm(b, intr->src[0].ssa, push_const_offset);
      unsigned align = nir_combined_align(nir_intrinsic_align_mul(intr),
                                          nir_intrinsic_align_offset(intr));

      /* We assume an alignment of 64-bit max for packed push-constants. */
      align = MIN2(align, FAU_WORD_SIZE);
      nir_def *value = nir_load_global(
         b, intr->def.num_components, intr->def.bit_size,
         nir_iadd(b, push_const_buf, nir_u2u64(b, offset)), .align_mul = align);

      nir_def_replace(&intr->def, value);
   }

   return true;
}

static void
lower_load_push_consts(nir_shader *nir, struct panvk_shader_variant *shader)
{
   /* Before we lower load_push_constant()s with a dynamic offset to global
    * loads, we want to run a few optimization passes to get rid of offset
    * calculation involving only constant values. */
   bool progress = false;
   do {
      progress = false;
      NIR_PASS(progress, nir, nir_opt_copy_prop);
      NIR_PASS(progress, nir, nir_opt_remove_phis);
      NIR_PASS(progress, nir, nir_opt_dce);
      NIR_PASS(progress, nir, nir_opt_dead_cf);
      NIR_PASS(progress, nir, nir_opt_cse);

      nir_opt_peephole_select_options peephole_select_options = {
         .limit = 64,
         .expensive_alu_ok = true,
      };
      NIR_PASS(progress, nir, nir_opt_peephole_select, &peephole_select_options);
      NIR_PASS(progress, nir, nir_opt_algebraic);
      NIR_PASS(progress, nir, nir_opt_constant_folding);
   } while (progress);

   /* We always reserve the 4 blend constant words for fragment shaders,
    * because we don't know the blend configuration at this point, and
    * we might end up with a blend shader reading those blend constants. */
   if (nir->info.stage == MESA_SHADER_FRAGMENT) {
      /* We rely on blend constants being placed first and covering 4 words. */
      STATIC_ASSERT(
         offsetof(struct panvk_graphics_sysvals, blend.constants) == 0 &&
         sizeof(((struct panvk_graphics_sysvals *)NULL)->blend.constants) ==
            16);

      shader_use_sysval(shader, graphics, blend.constants);
   }

   progress = false;
   NIR_PASS(progress, nir, nir_shader_intrinsics_pass, collect_push_constant,
            nir_metadata_all, shader);

   /* Some load_push_constant instructions might be eliminated after
    * scalarization+dead-code-elimination. Since these pass happen in
    * bifrost_compile(), we can't run the push_constant packing after the
    * optimization took place, so let's just have our own FAU count instead
    * of using info.fau.end to make it consistent with the
    * used_{sysvals,push_consts} bitmaps, even if it sometimes implies loading
    * more than we really need. Doing that also takes into account the fact
    * blend constants are never loaded from the fragment shader, but might be
    * needed in the blend shader. */
   shader->fau.sysval_count = BITSET_COUNT(shader->fau.used_sysvals);
   /* 32 FAUs (256 bytes) are reserved for API push constants */
   assert(shader->fau.sysval_count <= FAU_WORD_COUNT - 32 &&
          "too many sysval FAUs");
   shader->fau.total_count =
      shader->fau.sysval_count + BITSET_COUNT(shader->fau.used_push_consts);
   assert(shader->fau.total_count <= FAU_WORD_COUNT &&
          "asking for more FAUs than the hardware has to offer");

   if (!progress)
      return;

   NIR_PASS(_, nir, nir_shader_intrinsics_pass, move_push_constant,
            nir_metadata_control_flow, shader);
}

struct lower_ycbcr_state {
   uint32_t set_layout_count;
   struct vk_descriptor_set_layout *const *set_layouts;
};

static const struct vk_ycbcr_conversion_state *
lookup_ycbcr_conversion(const void *_state, uint32_t set,
                        uint32_t binding, uint32_t array_index)
{
   const struct lower_ycbcr_state *state = _state;
   assert(set < state->set_layout_count);
   assert(state->set_layouts[set] != NULL);
   const struct panvk_descriptor_set_layout *set_layout =
      to_panvk_descriptor_set_layout(state->set_layouts[set]);
   assert(binding < set_layout->binding_count);

   const struct panvk_descriptor_set_binding_layout *bind_layout =
      &set_layout->bindings[binding];

   if (bind_layout->immutable_samplers == NULL)
      return NULL;

   array_index = MIN2(array_index, bind_layout->desc_count - 1);

   const struct panvk_sampler *sampler =
      bind_layout->immutable_samplers[array_index];

   if (!sampler || !sampler->vk.ycbcr_conversion)
      return NULL;

   const struct vk_ycbcr_conversion_state *conversion =
      &sampler->vk.ycbcr_conversion->state;
   if (panvk_image_use_yuv_tex(PAN_ARCH, conversion->format))
      return NULL;

   return conversion;
}

static unsigned
glsl_type_size(const struct glsl_type *type, bool bindless)
{
   return glsl_count_attribute_slots(type, false);
}

static void
panvk_lower_nir(struct panvk_device *dev, nir_shader *nir,
                uint32_t set_layout_count,
                struct vk_descriptor_set_layout *const *set_layouts,
                const struct vk_pipeline_robustness_state *rs,
                const struct vk_graphics_pipeline_state *state,
                struct panvk_shader_desc_info *desc_info)
{
   mesa_shader_stage stage = nir->info.stage;

   NIR_PASS(_, nir, nir_opt_large_constants, NULL, 32);

   /* Run before descriptor and explicit-IO lowering so the memory derefs this
    * pass emits get lowered by them.
    */
   NIR_PASS(_, nir, panvk_nir_lower_cooperative_matrix,
            pan_subgroup_size(PAN_ARCH));

   const nir_opt_access_options access_options = {
      .is_vulkan = true,
   };
   NIR_PASS(_, nir, nir_opt_access, &access_options);

   const struct lower_ycbcr_state ycbcr_state = {
      .set_layout_count = set_layout_count,
      .set_layouts = set_layouts,
   };
   NIR_PASS(_, nir, nir_vk_lower_ycbcr_tex, lookup_ycbcr_conversion,
            &ycbcr_state);

   /* We need to do this before nir_lower_descriptors so any image_deref_size
    * intrinsics generated can be lowered there.
    */
   if (PAN_ARCH < 9)
      NIR_PASS(_, nir, pan_nir_lower_image_ms);

   panvk_per_arch(nir_lower_descriptors)(nir, dev, rs, set_layout_count,
                                         set_layouts, state, desc_info);

   NIR_PASS(_, nir, nir_split_var_copies);
   NIR_PASS(_, nir, nir_lower_var_copies);
   NIR_PASS(_, nir, nir_lower_memcpy);

   NIR_PASS(_, nir, nir_lower_explicit_io, nir_var_mem_ubo,
            panvk_buffer_ubo_addr_format(rs->uniform_buffers));
   NIR_PASS(_, nir, nir_lower_explicit_io, nir_var_mem_ssbo,
            panvk_buffer_ssbo_addr_format(rs->storage_buffers));
   NIR_PASS(_, nir, nir_lower_explicit_io, nir_var_mem_push_const,
            nir_address_format_32bit_offset);
   NIR_PASS(_, nir, nir_lower_explicit_io, nir_var_mem_global,
            nir_address_format_64bit_global);

   /* nir_lower_ssbo lowers SSBO writes to unbounded store_global, so the
    * descriptor-level bounds check Mali HW does for native buffer
    * loads/stores is bypassed. Insert software bounds checks here for SSBO
    * accesses when robust storage buffer access is requested. */
   if (rs->storage_buffers != VK_PIPELINE_ROBUSTNESS_BUFFER_BEHAVIOR_DISABLED_EXT) {
      NIR_PASS(_, nir, nir_lower_robust_access, is_robust_ssbo_intr, NULL);
      NIR_PASS(_, nir, nir_opt_constant_folding);
      NIR_PASS(_, nir, nir_opt_dce);
   }

#if PAN_ARCH == 9
   NIR_PASS(_, nir, panvk_per_arch(nir_lower_robust2), rs);
#endif

#if PAN_ARCH >= 9
   NIR_PASS(_, nir, nir_shader_intrinsics_pass, valhall_lower_get_ssbo_size,
            nir_metadata_control_flow, NULL);
   NIR_PASS(_, nir, nir_shader_instructions_pass, valhall_pack_buf_idx,
            nir_metadata_control_flow, NULL);
#endif

   if (mesa_shader_stage_uses_workgroup(stage)) {
      NIR_PASS(_, nir, nir_lower_vars_to_explicit_types, nir_var_mem_shared,
               shared_type_info);

      NIR_PASS(_, nir, nir_lower_explicit_io, nir_var_mem_shared,
               nir_address_format_32bit_offset);
   }

   if (nir->info.zero_initialize_shared_memory && nir->info.shared_size > 0) {
      /* Align everything up to 16 bytes to take advantage of load store
       * vectorization. */
      nir->info.shared_size = align(nir->info.shared_size, 16);
      NIR_PASS(_, nir, nir_zero_initialize_shared_memory, nir->info.shared_size,
               16);

      /* We need to call lower_compute_system_values again because
       * nir_zero_initialize_shared_memory generates load_invocation_id which
       * has to be lowered to load_invocation_index.
       */
      NIR_PASS(_, nir, nir_lower_compute_system_values, NULL);
   }

   /* Needed to turn shader_temp into function_temp since the backend only
    * handles the latter for now.
    */
   NIR_PASS(_, nir, nir_lower_global_vars_to_local);

   nir_shader_gather_info(nir, nir_shader_get_entrypoint(nir));
   if (PANVK_DEBUG(NIR)) {
      mesa_logi("translated nir:");
      nir_log_shaderi(nir);
   }
}

static void
panvk_lower_nir_io(nir_shader *nir)
{
   NIR_PASS(_, nir, nir_lower_var_copies);
   NIR_PASS(_, nir, nir_lower_indirect_derefs_to_if_else_trees,
            nir_var_shader_in | nir_var_shader_out, UINT32_MAX);
   NIR_PASS(_, nir, nir_lower_io, nir_var_shader_in | nir_var_shader_out,
            glsl_type_size, nir_lower_io_use_interpolated_input_intrinsics);

   /* nir_lower_io just computes offsets based on the original deref and
    * lower_indirect_derefs ensures that the array derefs have a constant
    * index.  Constant-fold and copy-prop before we go into
    * poly_nir_lower_sw_vs() or poly_nir_lower_gs() so it sees actual constants.
    */
   NIR_PASS(_, nir, nir_opt_copy_prop);
   NIR_PASS(_, nir, nir_opt_constant_folding);
   NIR_PASS(_, nir, nir_opt_dce);
}

static VkResult
panvk_compile_nir(struct panvk_device *dev, nir_shader *nir,
                  VkShaderCreateFlagsEXT shader_flags,
                  const struct pan_compile_inputs *compile_input,
                  const struct vk_graphics_pipeline_state *state,
                  const uint32_t *noperspective_varyings,
                  struct panvk_shader_desc_info *desc_info,
                  struct panvk_shader_variant *shader)
{
   const bool dump_asm =
      shader_flags & VK_SHADER_CREATE_CAPTURE_INTERNAL_REPRESENTATIONS_BIT_MESA;

   /* We're going to modify this so make our own copy to be nicer to callers */
   struct pan_compile_inputs input = *compile_input;

   bool allow_merging_workgroups = panvk_can_merge_workgroups(nir);
   panvk_lower_non_uniform(nir, allow_merging_workgroups);

   pan_postprocess_nir(nir, &input, &shader->info);

   if (noperspective_varyings && nir->info.stage == MESA_SHADER_VERTEX) {
      NIR_PASS(_, nir, nir_inline_sysval,
               nir_intrinsic_load_noperspective_varyings_pan,
               *noperspective_varyings);
   }

   struct panvk_lower_sysvals_context lower_sysvals_ctx = {
      .shader = shader,
      .state = state,
   };

   NIR_PASS(_, nir, nir_shader_instructions_pass, panvk_lower_sysvals,
            nir_metadata_control_flow, &lower_sysvals_ctx);

   lower_load_push_consts(nir, shader);

   /* Reserve sysvals/push-const, the compiler may fill the remaining space with
    * promoted constants. */
   input.fau.reserved = shader->fau.total_count * 2;
   input.fau.promote_immediates = true;

   struct util_dynarray binary = UTIL_DYNARRAY_INIT;
   pan_shader_compile(nir, &input, &binary, &shader->info);

   /* Propagate potential additional FAU values into the panvk info struct. */
   /* FAU consts are pushed as 32bit values, but total_count is for 64bit
    * ones. */
   shader->fau.total_count = DIV_ROUND_UP(shader->info.fau.count, 2);

   void *bin_ptr = util_dynarray_element(&binary, uint8_t, 0);
   unsigned bin_size = util_dynarray_num_elements(&binary, uint8_t);

   shader->bin_size = 0;
   shader->bin_ptr = NULL;

   if (bin_size) {
      void *data = malloc(bin_size);

      if (data == NULL)
         return panvk_error(dev, VK_ERROR_OUT_OF_HOST_MEMORY);

      memcpy(data, bin_ptr, bin_size);
      shader->bin_size = bin_size;
      shader->bin_ptr = data;
   }
   util_dynarray_fini(&binary);

#if PAN_ARCH < 9
   if (nir->constant_data_size) {
      shader->data_ptr = mem_dup(nir->constant_data, nir->constant_data_size);

      if (shader->data_ptr == NULL)
         return panvk_error(dev, VK_ERROR_OUT_OF_HOST_MEMORY);

      shader->data_size = nir->constant_data_size;
   }
#endif

   if (dump_asm) {
      shader->nir_str = nir_shader_as_str(nir, NULL);

      char *data = NULL;
      size_t disasm_size = 0;

      if (shader->bin_size) {
         struct u_memstream mem;
         if (u_memstream_open(&mem, &data, &disasm_size)) {
            FILE *const stream = u_memstream_get(&mem);
            struct panvk_physical_device *phys_dev =
               to_panvk_physical_device(dev->vk.physical);
            pan_disassemble(stream, shader->bin_ptr, shader->bin_size,
                            phys_dev->kmod.dev->props.gpu_id, false);
            if (nir->constant_data_size) {
               fprintf(stream, "constant data (%u bytes):\n",
                       nir->constant_data_size);
               u_hexdump_words(stream, nir->constant_data, nir->constant_data_size);
            }
            u_memstream_close(&mem);
         }
      }

      char *asm_str = malloc(disasm_size + 1);
      memcpy(asm_str, data, disasm_size);
      asm_str[disasm_size] = '\0';
      free(data);

      shader->asm_str = asm_str;
   }

   /* Pad the total to the 64-bit-aligned FAU count; it's used to initialize the
    * RSD in pan_shader_prepare_rsd().
    */
   shader->info.fau.count = shader->fau.total_count * 2;

#if PAN_ARCH < 9
   /* Patch the descriptor count */
   shader->info.ubo_count =
      desc_info->others.count[PANVK_BIFROST_DESC_TABLE_UBO] +
      desc_info->dyn_ubos.count;
   shader->info.texture_count =
      desc_info->others.count[PANVK_BIFROST_DESC_TABLE_TEXTURE];
   shader->info.sampler_count =
      desc_info->others.count[PANVK_BIFROST_DESC_TABLE_SAMPLER];

   /* Dummy sampler. */
   if (!shader->info.sampler_count && shader->info.texture_count)
      shader->info.sampler_count++;

   if (nir->info.stage == MESA_SHADER_VERTEX) {
      /* We leave holes in the attribute locations, but pan_shader.c assumes the
       * opposite. Patch attribute_count accordingly, so
       * pan_shader_prepare_rsd() does what we expect.
       */
      uint32_t gen_attribs =
         (shader->info.attributes_read & VERT_BIT_GENERIC_ALL) >>
         VERT_ATTRIB_GENERIC0;

      shader->info.attribute_count = util_last_bit(gen_attribs);

      /* NULL IDVS shaders are not allowed. */
      if (!bin_size)
         shader->info.vs.idvs = false;
   }

   /* Image attributes start at MAX_VS_ATTRIBS in the VS attribute table,
    * and zero in other stages.
    */
   if (desc_info->others.count[PANVK_BIFROST_DESC_TABLE_IMG] > 0)
      shader->info.attribute_count =
         desc_info->others.count[PANVK_BIFROST_DESC_TABLE_IMG] +
         (nir->info.stage == MESA_SHADER_VERTEX ? MAX_VS_ATTRIBS : 0);
#endif

   switch (nir->info.stage) {
   case MESA_SHADER_COMPUTE:
   case MESA_SHADER_KERNEL:
      shader->cs.local_size.x = nir->info.workgroup_size[0];
      shader->cs.local_size.y = nir->info.workgroup_size[1];
      shader->cs.local_size.z = nir->info.workgroup_size[2];
      shader->info.cs.allow_merging_workgroups = allow_merging_workgroups;
      break;

   case MESA_SHADER_FRAGMENT:
      shader->fs.earlyzs_lut = pan_earlyzs_analyze(&shader->info, PAN_ARCH);
      break;

   default:
      break;
   }

   return VK_SUCCESS;
}

#if PAN_ARCH >= 9
static enum mali_flush_to_zero_mode
shader_ftz_mode(struct panvk_shader_variant *shader)
{
   if (shader->info.ftz_fp32) {
      if (shader->info.ftz_fp16)
         return MALI_FLUSH_TO_ZERO_MODE_ALWAYS;
      else
         return MALI_FLUSH_TO_ZERO_MODE_DX11;
   } else {
      /* We don't have a "flush FP16, preserve FP32" mode, but APIs
       * should not be able to generate that.
       */
      assert(!shader->info.ftz_fp16 && !shader->info.ftz_fp32);
      return MALI_FLUSH_TO_ZERO_MODE_PRESERVE_SUBNORMALS;
   }
}
#endif

static VkResult
panvk_shader_upload(struct panvk_device *dev,
                    struct panvk_shader_variant *shader,
                    const VkAllocationCallbacks *pAllocator)
{
   shader->code_mem = (struct panvk_priv_mem){0};

#if PAN_ARCH < 9
   shader->data_mem = (struct panvk_priv_mem){0};
   shader->rsd = (struct panvk_priv_mem){0};
#else
   shader->spd = (struct panvk_priv_mem){0};
#endif

   if (!shader->bin_size)
      return VK_SUCCESS;

   shader->code_mem = panvk_pool_upload_aligned(
      &dev->mempools.exec, shader->bin_ptr, shader->bin_size, 128);
   if (!panvk_priv_mem_check_alloc(shader->code_mem))
      return panvk_error(dev, VK_ERROR_OUT_OF_DEVICE_MEMORY);

#if PAN_ARCH >= 9
   /* The inline constant pool is addressed as PC plus a 32-bit offset */
   ASSERTED uint64_t code_dev_addr = panvk_priv_mem_dev_addr(shader->code_mem);
   assert(code_dev_addr >> 32 == (code_dev_addr + shader->bin_size - 1) >> 32);
#endif

#if PAN_ARCH < 9
   if (shader->data_size) {
      shader->data_mem = panvk_pool_upload_aligned(
         &dev->mempools.rw, shader->data_ptr, shader->data_size, 64);
      if (!panvk_priv_mem_check_alloc(shader->data_mem))
         return panvk_error(dev, VK_ERROR_OUT_OF_DEVICE_MEMORY);
   }

   if (shader->info.stage == MESA_SHADER_FRAGMENT)
      return VK_SUCCESS;

   shader->rsd = panvk_pool_alloc_desc(&dev->mempools.rw, RENDERER_STATE);
   if (!panvk_priv_mem_check_alloc(shader->rsd))
      return panvk_error(dev, VK_ERROR_OUT_OF_DEVICE_MEMORY);

   panvk_priv_mem_write_desc(shader->rsd, 0, RENDERER_STATE, cfg) {
      pan_shader_prepare_rsd(&shader->info,
                             panvk_shader_variant_get_dev_addr(shader), &cfg);
   }
#else
   if (shader->info.stage != MESA_SHADER_VERTEX) {
      shader->spd = panvk_pool_alloc_desc(&dev->mempools.rw, SHADER_PROGRAM);
      if (!panvk_priv_mem_check_alloc(shader->spd))
         return panvk_error(dev, VK_ERROR_OUT_OF_DEVICE_MEMORY);

      panvk_priv_mem_write_desc(shader->spd, 0, SHADER_PROGRAM, cfg) {
         cfg.stage = pan_shader_stage(&shader->info);

         if (cfg.stage == MALI_SHADER_STAGE_FRAGMENT)
            cfg.fragment_coverage_bitmask_type = MALI_COVERAGE_BITMASK_TYPE_GL;
#if PAN_ARCH < 12
         else if (cfg.stage == MALI_SHADER_STAGE_VERTEX)
            cfg.vertex_warp_limit = MALI_WARP_LIMIT_HALF;
#endif

         cfg.register_allocation =
            pan_register_allocation(shader->info.work_reg_count);
         cfg.binary = panvk_shader_variant_get_dev_addr(shader);
         cfg.preload.r48_r63 = (shader->info.preload >> 48);
         cfg.flush_to_zero_mode = shader_ftz_mode(shader);

         if (cfg.stage == MALI_SHADER_STAGE_FRAGMENT)
            cfg.requires_helper_threads = shader->info.contains_barrier;
      }
   } else {
#if PAN_ARCH >= 12
      shader->spds.all_points =
         panvk_pool_alloc_desc(&dev->mempools.rw, SHADER_PROGRAM);
      if (!panvk_priv_mem_check_alloc(shader->spds.all_points))
         return panvk_error(dev, VK_ERROR_OUT_OF_DEVICE_MEMORY);

      panvk_priv_mem_write_desc(shader->spds.all_points, 0, SHADER_PROGRAM,
                                cfg) {
         cfg.stage = pan_shader_stage(&shader->info);
         cfg.register_allocation =
            pan_register_allocation(shader->info.work_reg_count);
         cfg.binary = panvk_shader_variant_get_dev_addr(shader);
         cfg.preload.r48_r63 = (shader->info.preload >> 48);
         cfg.flush_to_zero_mode = shader_ftz_mode(shader);
      }

      shader->spds.all_triangles =
         panvk_pool_alloc_desc(&dev->mempools.rw, SHADER_PROGRAM);
      if (!panvk_priv_mem_check_alloc(shader->spds.all_triangles))
         return panvk_error(dev, VK_ERROR_OUT_OF_DEVICE_MEMORY);

      panvk_priv_mem_write_desc(shader->spds.all_triangles, 0, SHADER_PROGRAM,
                                cfg) {
         cfg.stage = pan_shader_stage(&shader->info);
         cfg.register_allocation =
            pan_register_allocation(shader->info.work_reg_count);
         cfg.binary = panvk_shader_variant_get_dev_addr(shader) +
                      shader->info.vs.no_psiz_offset;
         cfg.preload.r48_r63 = (shader->info.preload >> 48);
         cfg.flush_to_zero_mode = shader_ftz_mode(shader);
      }
#else
      shader->spds.pos_points =
         panvk_pool_alloc_desc(&dev->mempools.rw, SHADER_PROGRAM);
      if (!panvk_priv_mem_check_alloc(shader->spds.pos_points))
         return panvk_error(dev, VK_ERROR_OUT_OF_DEVICE_MEMORY);

      panvk_priv_mem_write_desc(shader->spds.pos_points, 0, SHADER_PROGRAM,
                                cfg) {
         cfg.stage = pan_shader_stage(&shader->info);
         cfg.vertex_warp_limit = MALI_WARP_LIMIT_HALF;
         cfg.register_allocation =
            pan_register_allocation(shader->info.work_reg_count);
         cfg.binary = panvk_shader_variant_get_dev_addr(shader);
         cfg.preload.r48_r63 = (shader->info.preload >> 48);
         cfg.flush_to_zero_mode = shader_ftz_mode(shader);
      }

      shader->spds.pos_triangles =
         panvk_pool_alloc_desc(&dev->mempools.rw, SHADER_PROGRAM);
      if (!panvk_priv_mem_check_alloc(shader->spds.pos_triangles))
         return panvk_error(dev, VK_ERROR_OUT_OF_DEVICE_MEMORY);

      panvk_priv_mem_write_desc(shader->spds.pos_triangles, 0, SHADER_PROGRAM,
                                cfg) {
         cfg.stage = pan_shader_stage(&shader->info);
         cfg.vertex_warp_limit = MALI_WARP_LIMIT_HALF;
         cfg.register_allocation =
            pan_register_allocation(shader->info.work_reg_count);
         cfg.binary = panvk_shader_variant_get_dev_addr(shader) +
                      shader->info.vs.no_psiz_offset;
         cfg.preload.r48_r63 = (shader->info.preload >> 48);
         cfg.flush_to_zero_mode = shader_ftz_mode(shader);
      }

      if (shader->info.vs.secondary_enable) {
         shader->spds.var =
            panvk_pool_alloc_desc(&dev->mempools.rw, SHADER_PROGRAM);
         if (!panvk_priv_mem_check_alloc(shader->spds.var))
            return panvk_error(dev, VK_ERROR_OUT_OF_DEVICE_MEMORY);

         panvk_priv_mem_write_desc(shader->spds.var, 0, SHADER_PROGRAM, cfg) {
            unsigned work_count = shader->info.vs.secondary_work_reg_count;

            cfg.stage = pan_shader_stage(&shader->info);
            cfg.vertex_warp_limit = MALI_WARP_LIMIT_FULL;
            cfg.register_allocation = pan_register_allocation(work_count);
            cfg.binary = panvk_shader_variant_get_dev_addr(shader) +
                         shader->info.vs.secondary_offset;
            cfg.preload.r48_r63 = (shader->info.vs.secondary_preload >> 48);
            cfg.flush_to_zero_mode = shader_ftz_mode(shader);
         }
      }
#endif
   }
#endif

   return VK_SUCCESS;
}

static void
panvk_shader_variant_destroy(struct panvk_shader_variant *shader)
{
   free((void *)shader->asm_str);
   ralloc_free((void *)shader->nir_str);

   panvk_pool_free_mem(&shader->code_mem);

#if PAN_ARCH < 9
   panvk_pool_free_mem(&shader->data_mem);
   panvk_pool_free_mem(&shader->rsd);
#else
   if (shader->info.stage != MESA_SHADER_VERTEX) {
      panvk_pool_free_mem(&shader->spd);
   } else {
#if PAN_ARCH >= 12
      panvk_pool_free_mem(&shader->spds.all_points);
      panvk_pool_free_mem(&shader->spds.all_triangles);
#else
      panvk_pool_free_mem(&shader->spds.var);
      panvk_pool_free_mem(&shader->spds.pos_points);
      panvk_pool_free_mem(&shader->spds.pos_triangles);
#endif
   }
#endif

#if PAN_ARCH < 9
   free((void *)shader->data_ptr);
#endif

   if (shader->own_bin)
      free((void *)shader->bin_ptr);
}

static void
panvk_shader_destroy(struct vk_device *vk_dev, struct vk_shader *vk_shader,
                     const VkAllocationCallbacks *pAllocator)
{
   struct panvk_shader *shader =
      container_of(vk_shader, struct panvk_shader, vk);

   panvk_shader_foreach_variant(shader, variant) {
      panvk_shader_variant_destroy(variant);
   }

#if PAN_ARCH < 9
   panvk_pool_free_mem(&shader->desc_info.others.map);
#endif

   free(shader->passthrough_gs_key);

   vk_shader_free(vk_dev, pAllocator, &shader->vk);
}

static const struct vk_shader_ops panvk_shader_ops;

static void
panvk_nir_make_compute_shader(nir_shader *nir)
{
   if (nir == NULL)
      return;

   nir->info.stage = MESA_SHADER_COMPUTE;
   nir->info.workgroup_size[0] = 1;
   nir->info.workgroup_size[1] = 1;
   nir->info.workgroup_size[2] = 1;
   memset(&nir->info.cs, 0, sizeof(nir->info.cs));

   nir->xfb_info = NULL;
}

static bool
lower_compute_vs_id_intrin(struct nir_builder *b,
                           nir_intrinsic_instr *intr, void *data)
{
   nir_def *global_id;
   switch (intr->intrinsic) {
   case nir_intrinsic_load_vertex_id_zero_base:
      b->cursor = nir_before_instr(&intr->instr);
      global_id = nir_load_global_invocation_id(b, 32);
      nir_def_replace(&intr->def, nir_channel(b, global_id, 0));
      return true;

   case nir_intrinsic_load_instance_id:
      b->cursor = nir_before_instr(&intr->instr);
      global_id = nir_load_global_invocation_id(b, 32);
      nir_def_replace(&intr->def, nir_channel(b, global_id, 1));
      return true;

   default:
      return false;
   }
}

#if PAN_ARCH == 9
static bool
collect_passthrough_gs_output(nir_builder *b, nir_intrinsic_instr *intr,
                              void *data)
{
   struct poly_passthrough_gs_key *key = data;

   if (intr->intrinsic != nir_intrinsic_store_output)
      return false;

   assert(nir_src_is_const(intr->src[1]));
   const nir_io_semantics sem = nir_intrinsic_io_semantics(intr);
   const gl_varying_slot slot = sem.location + nir_src_as_uint(intr->src[1]);
   const unsigned comps = nir_intrinsic_component(intr) +
                          util_last_bit(nir_intrinsic_write_mask(intr));

   key->output_components[slot] = MAX2(key->output_components[slot], comps);
   if (key->output_types[slot] == nir_type_invalid)
      key->output_types[slot] = nir_intrinsic_src_type(intr);

   return false;
}

/* What it takes to build the geometry shader that captures the transform
 * feedback of a vertex or tessellation evaluation shader
 * (panvk_per_arch(get_passthrough_gs)()), but for the primitive type, which
 * is only known when drawing. nir is the shader with its I/O lowered.
 *
 * primitive_id is set for an evaluation shader whose hardware variant writes
 * the ID of the patch for the fragment shader: the geometry shader stands in
 * for that variant, and passes on the ID the compute variant writes. */
static VkResult
collect_passthrough_gs_key(struct panvk_device *dev, nir_shader *nir,
                           bool primitive_id,
                           struct poly_passthrough_gs_key **key_out,
                           size_t *size_out)
{
   const uint16_t output_count = nir->xfb_info->output_count;
   const size_t key_size = poly_passthrough_gs_key_size(output_count);
   struct poly_passthrough_gs_key *key = calloc(1, key_size);
   if (!key)
      return panvk_error(dev, VK_ERROR_OUT_OF_HOST_MEMORY);

   key->outputs = nir->info.outputs_written;
   key->clip_distance_array_size = nir->info.clip_distance_array_size;
   key->cull_distance_array_size = nir->info.cull_distance_array_size;
   memcpy(key->xfb_stride, nir->info.xfb_stride, sizeof(key->xfb_stride));
   memcpy(&key->xfb_info, nir->xfb_info, nir_xfb_info_size(output_count));

   nir_shader_intrinsics_pass(nir, collect_passthrough_gs_output,
                              nir_metadata_all, key);

   if (primitive_id) {
      key->outputs |= VARYING_BIT_PRIMITIVE_ID;
      key->output_components[VARYING_SLOT_PRIMITIVE_ID] = 1;
      key->output_types[VARYING_SLOT_PRIMITIVE_ID] = nir_type_uint32;
   }

   /* Outputs that are declared and never stored are passed along as
    * undefined values of a type the geometry shader can load. */
   u_foreach_bit64(loc, key->outputs) {
      if (key->output_components[loc] == 0) {
         key->output_components[loc] =
            nir_slot_num_components(loc, MESA_SHADER_VERTEX) ?: 4;
      }

      if (key->output_types[loc] == nir_type_invalid) {
         key->output_types[loc] =
            (loc == VARYING_SLOT_POS || loc == VARYING_SLOT_PSIZ)
               ? nir_type_float32
               : nir_type_uint32;
      }
   }

   *key_out = key;
   *size_out = key_size;
   return VK_SUCCESS;
}
#endif

static void
panvk_nir_lower_compute_vs(nir_shader *nir)
{
   /* We need to lower VS inputs now, before we call the libpoly passes so
    * that they're already tied into gl_VertexID as needed.  There's no need
    * to worry about double-lowering inputs here because this shader will be
    * treated as a compute shader by panvk_compile_nir() and it won't lower
    * any I/O for us.
    */
   pan_nir_lower_vs_inputs(nir);

   /* pan_nir_lower_vs_inputs() produces a LOT of load_vertex_id intrinsics
    * which will become control-flow.
    */
   NIR_PASS(_, nir, nir_opt_cse);

   NIR_PASS(_, nir, poly_nir_lower_sw_vs);
   NIR_PASS(_, nir, poly_nir_lower_vs_before_gs);
   NIR_PASS(_, nir, poly_nir_lower_sysvals);

   panvk_nir_make_compute_shader(nir);

   NIR_PASS(_, nir, nir_shader_intrinsics_pass, lower_compute_vs_id_intrin,
            nir_metadata_control_flow, NULL);
}

/* Whether every generic varying of layout is in other, in the same format.
 * The other varyings have the slot the hardware gives them in any layout. */
static bool
varying_layout_is_subset(const struct pan_varying_layout *layout,
                         const struct pan_varying_layout *other)
{
   for (unsigned i = 0; i < layout->count; i++) {
      const struct pan_varying_slot *slot =
         pan_varying_layout_slot_at(layout, i);
      if (!slot || slot->section != PAN_VARYING_SECTION_GENERIC)
         continue;

      const struct pan_varying_slot *other_slot =
         pan_varying_layout_find_slot(other, slot->location);
      if (!other_slot || other_slot->alu_type != slot->alu_type ||
          other_slot->ncomps != slot->ncomps ||
          other_slot->section != slot->section)
         return false;
   }

   return true;
}

/* Add the hardware slots of from that layout lacks, behind the slots it
 * has: the generic varyings and their indices stay as they are. */
static void
varying_layout_add_hw_slots(struct pan_varying_layout *layout,
                            const struct pan_varying_layout *from)
{
   for (unsigned i = 0; i < from->count; i++) {
      const struct pan_varying_slot *slot =
         pan_varying_layout_slot_at(from, i);

      if (!slot || slot->section == PAN_VARYING_SECTION_GENERIC ||
          pan_varying_layout_find_slot(layout, slot->location))
         continue;

      assert(layout->count < ARRAY_SIZE(layout->slots));
      layout->slots[layout->count++] = *slot;
   }
}

/* Vertex outputs name their slot in the varying layout by index: point
 * the stores of a shader at the slots of a layout it was not collected
 * from. Every output must have a slot there
 * (varying_layout_is_subset()). */
static bool
remap_output_to_layout(nir_builder *b, nir_intrinsic_instr *intr, void *data)
{
   const struct pan_varying_layout *layout = data;

   if (intr->intrinsic != nir_intrinsic_store_output)
      return false;

   const gl_varying_slot location =
      nir_intrinsic_io_semantics(intr).location + nir_src_as_uint(intr->src[1]);

   for (unsigned i = 0; i < layout->count; i++) {
      const struct pan_varying_slot *slot =
         pan_varying_layout_slot_at(layout, i);

      if (slot && slot->location == location) {
         nir_intrinsic_set_base(intr, i);
         return true;
      }
   }

   UNREACHABLE("Output without a slot in the layout");
}

#if PAN_ARCH == 9
/* The early-ZS table of a fragment shader whose only changes of coverage are
 * those of clip distances no vertex stage writes, see
 * jm/panvk_clip_distance.h. */
static void
fs_init_no_clip_state(struct panvk_shader_variant *variant)
{
   if (!variant->fs.clip_is_only_kill)
      return;

   struct pan_shader_info info = variant->info;

   info.fs.can_discard = false;
   info.fs.writes_coverage = false;
   variant->fs.earlyzs_lut_no_clip = pan_earlyzs_analyze(&info, PAN_ARCH);
}

/* A tessellation control shader runs as a compute job with one workgroup per
 * patch and one invocation per output vertex, so barrier() has to hold back
 * the whole workgroup. poly_nir_lower_tcs() narrows the barriers that only
 * guard shader outputs to a subgroup, which is smaller than the biggest
 * output patch here. */
static bool
widen_tcs_barrier(UNUSED nir_builder *b, nir_intrinsic_instr *intr,
                  UNUSED void *data)
{
   if (intr->intrinsic != nir_intrinsic_barrier ||
       nir_intrinsic_execution_scope(intr) != SCOPE_SUBGROUP)
      return false;

   nir_intrinsic_set_execution_scope(intr, SCOPE_WORKGROUP);
   if (nir_intrinsic_memory_scope(intr) == SCOPE_SUBGROUP)
      nir_intrinsic_set_memory_scope(intr, SCOPE_WORKGROUP);

   return true;
}

/* Whether the hardware variant of a tessellation evaluation shader has to
 * output the ID of the patch for the fragment shader. fs is the fragment
 * shader it is compiled with, NULL if it is not known here: one that is
 * linked later may read the ID. Writing it costs every draw the primitive
 * index of the rasterizer, so it is only done when something reads it. */
static bool
panvk_tes_feeds_primitive_id(const nir_shader *fs)
{
   if (!fs)
      return true;

   if (fs->info.inputs_read & VARYING_BIT_PRIMITIVE_ID)
      return true;

   nir_foreach_shader_in_variable(var, fs) {
      if (var->data.location == VARYING_SLOT_PRIMITIVE_ID)
         return true;
   }

   return false;
}

static struct panvk_tess_info
panvk_nir_tess_info(const nir_shader *nir)
{
   return (struct panvk_tess_info){
      .mode = nir->info.tess._primitive_mode,
      .spacing = nir->info.tess.spacing,
      .points = nir->info.tess.point_mode,
      .ccw = nir->info.tess.ccw,
   };
}
#endif

static VkResult
panvk_compile_shader(struct panvk_device *dev,
                     struct vk_shader_compile_info *info,
                     const struct vk_graphics_pipeline_state *state,
                     const struct pan_varying_layout *vs_varying_layout,
                     const uint32_t *noperspective_varyings,
                     unsigned fs_clip_distances,
                     const nir_shader *linked_fs,
                     const VkAllocationCallbacks *pAllocator,
                     struct vk_shader **shader_out)
{
   struct panvk_physical_device *phys_dev =
      to_panvk_physical_device(dev->vk.physical);

   struct panvk_shader *shader;
   VkResult result;

   size_t size =
      sizeof(struct panvk_shader) + sizeof(struct panvk_shader_variant) *
                                       panvk_shader_num_variants(info->stage);
   shader = vk_shader_zalloc(&dev->vk, &panvk_shader_ops, info->stage,
                             pAllocator, size);
   if (shader == NULL)
      return panvk_error(dev, VK_ERROR_OUT_OF_HOST_MEMORY);

   nir_variable_mode robust_modes = 0;
   if (info->robustness->uniform_buffers != VK_PIPELINE_ROBUSTNESS_BUFFER_BEHAVIOR_DISABLED_EXT)
      robust_modes |= nir_var_mem_ubo;
   if (info->robustness->storage_buffers != VK_PIPELINE_ROBUSTNESS_BUFFER_BEHAVIOR_DISABLED_EXT)
      robust_modes |= nir_var_mem_ssbo;

   struct pan_compile_inputs inputs = {
      .arch = PAN_ARCH,
      .model = phys_dev->model,
      .view_mask = (state && state->rp) ? state->mv->view_mask : 0,
      .robust_modes = robust_modes,
      .robust_descriptors = dev->vk.enabled_features.nullDescriptor,
   };

   switch (info->stage) {
   case MESA_SHADER_VERTEX: {
      VkShaderStageFlags next_stage_mask = info->next_stage_mask;

      /* Transform feedback is layered on top of geometry shaders. If there
       * is not a geometry shader in the pipeline, we will compile a geometry
       * shader for the purpose. Update the next_stage mask accordingly.
       */
      if (info->nir->xfb_info != NULL)
         next_stage_mask |= VK_SHADER_STAGE_GEOMETRY_BIT;

      /* If this VS might get paired with a geometry or tessellation shader
       * then we'll use the compute version in that case.
       */
      const bool needs_compute_vs =
         (next_stage_mask & (VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT |
                             VK_SHADER_STAGE_GEOMETRY_BIT));

#if PAN_ARCH == 9
      shader->variants[PANVK_VS_VARIANT_HW].vs.clip_distance_count =
         info->nir->info.clip_distance_array_size;
#endif

      panvk_lower_nir(dev, info->nir, info->set_layout_count,
                      info->set_layouts, info->robustness,
                      state, &shader->desc_info);

      STATIC_ASSERT(PANVK_VS_VARIANT_HW == 0);
      STATIC_ASSERT(PANVK_VS_VARIANT_SW == 1);
      const enum panvk_vs_variant last_variant =
         needs_compute_vs ? PANVK_VS_VARIANT_SW : PANVK_VS_VARIANT_HW;

      for (enum panvk_vs_variant v = 0; v <= last_variant; v++) {
         struct panvk_shader_variant *variant = &shader->variants[v];

         struct pan_compile_inputs variant_inputs = inputs;

         /* Each variant gets its own NIR. To save an extra clone, we use the
          * original NIR for the last stage.
          */
         const bool clone_nir = (v != last_variant);
         nir_shader *nir =
            clone_nir ? nir_shader_clone(NULL, info->nir) : info->nir;

#if PAN_ARCH >= 10 && PAN_ARCH < 14
         /* TODO: We need a new plan for GS + multiview */
         if (v == PANVK_VS_VARIANT_HW && variant_inputs.view_mask) {
            nir_lower_multiview_options options = {
               .view_mask = variant_inputs.view_mask,
               .allowed_per_view_outputs = ~0
            };

            /* The only case where this should fail is with memory/image
             * writes, which we don't support in vertex shaders
             */
            assert(nir_can_lower_multiview(nir, options));
            NIR_PASS(_, nir, nir_lower_multiview, options);

            /* Pull output writes out of the loop and give them constant
             * offsets for pan_lower_store_components
             */
            NIR_PASS(_, nir, nir_lower_io_vars_to_temporaries,
                     nir_shader_get_entrypoint(nir), nir_var_shader_out);
            NIR_PASS(_, nir, nir_lower_global_vars_to_local);
            NIR_PASS(_, nir, nir_split_var_copies);
         }
#endif

         /* We need the driver_location to match the vertex attribute
          * location, so we can use the attribute layout described by
          * vk_vertex_input_state where there are holes in the attribute
          * locations.
          */
         nir_foreach_shader_in_variable(var, nir) {
            /* Vulkan input locations go past VERT_ATTRIB_GENERIC15 when more
             * than 16 attributes are exposed. */
            assert(var->data.location >= VERT_ATTRIB_GENERIC0 &&
                   var->data.location < VERT_ATTRIB_GENERIC0 + MAX_VS_ATTRIBS);
            var->data.driver_location =
               var->data.location - VERT_ATTRIB_GENERIC0;
         }
         nir_assign_io_var_locations(nir, nir_var_shader_out);

         panvk_lower_nir_io(nir);

#if PAN_ARCH == 9
         if (info->robustness->vertex_inputs ==
             VK_PIPELINE_ROBUSTNESS_BUFFER_BEHAVIOR_ROBUST_BUFFER_ACCESS_2_EXT)
            NIR_PASS(_, nir, panvk_per_arch(nir_lower_robust2_vs_inputs));

         if (v == PANVK_VS_VARIANT_HW)
            panvk_lower_replay_filter(nir);
#endif

         /* TODO: mediump IO with SW VS and libpoly. A vertex shader that
          * captures transform feedback is replaced by the rasterization
          * variant of a passthrough geometry shader while it does, which
          * must write the varyings the way this variant does: keep the
          * types the software variant and that geometry shader see. */
         if (v == PANVK_VS_VARIANT_HW && info->nir->xfb_info == NULL)
            pan_nir_lower_mediump_io(nir);

         /* This somehow folds the location for multi-slot nir_load/nir_store */
         NIR_PASS(_, nir, nir_opt_constant_folding);

         struct pan_varying_layout varying_layout;
         pan_varying_collect_formats(&varying_layout, nir, PAN_ARCH,
                                     v == PANVK_VS_VARIANT_SW);
         pan_build_varying_layout_compact(&varying_layout, nir, PAN_ARCH);
         variant_inputs.varying_layout = &varying_layout;

         if (v == PANVK_VS_VARIANT_SW) {
#if PAN_ARCH == 9
            if (nir->xfb_info != NULL) {
               result = collect_passthrough_gs_key(
                  dev, nir, false, &shader->passthrough_gs_key,
                  &shader->passthrough_gs_key_size);
               if (result != VK_SUCCESS) {
                  if (clone_nir)
                     ralloc_free(nir);
                  panvk_shader_destroy(&dev->vk, &shader->vk, pAllocator);
                  return result;
               }
            }
#endif
            panvk_nir_lower_compute_vs(nir);
         }

         variant->own_bin = true;

         result = panvk_compile_nir(dev, nir, info->flags, &variant_inputs,
                                    state, noperspective_varyings,
                                    &shader->desc_info, variant);

         /* If we cloned, it's our job to clean up */
         if (clone_nir)
            ralloc_free(nir);

         if (result != VK_SUCCESS) {
            panvk_shader_destroy(&dev->vk, &shader->vk, pAllocator);
            return result;
         }

         /* We dispatch SW VS with 1x1x1 workgroups and rely on workgroup
          * merging. Nothing an application VS can do should inhibit merging.
          */
         if (v == PANVK_VS_VARIANT_SW)
            assert(variant->info.cs.allow_merging_workgroups);
      }
      break;
   }

#if PAN_ARCH == 9
   case MESA_SHADER_TESS_CTRL: {
      /* compile_shaders() refuses tessellation shaders with multiview. */
      assert(inputs.view_mask == 0);

      struct panvk_shader_variant *variant =
         (struct panvk_shader_variant *)panvk_shader_only_variant(shader);
      nir_shader *nir = info->nir;

      panvk_lower_nir(dev, nir, info->set_layout_count, info->set_layouts,
                      info->robustness, state, &shader->desc_info);
      panvk_lower_nir_io(nir);

      /* The layout of the outputs, which the tessellator and the evaluation
       * shader read them by. Gathered before the outputs are lowered. */
      shader->tess_info = (struct panvk_shader_tess_info){
         .info = panvk_nir_tess_info(nir),
         .tcs_output_patch_size = nir->info.tess.tcs_vertices_out,
         .tcs_nr_patch_outputs = util_last_bit(nir->info.patch_outputs_written),
         .tcs_output_stride = poly_tcs_output_stride(nir),
         .tcs_per_vertex_outputs = poly_tcs_per_vertex_outputs(nir),
      };

      /* Inputs come from the buffer the compute variant of the vertex shader
       * writes, outputs go to a buffer the draw allocates, and the patch and
       * the invocation are taken from the workgroup and the thread. */
      NIR_PASS(_, nir, poly_nir_lower_tcs, false);

      /* The shader becomes a compute shader, where the per-vertex variables
       * of a tessellation control shader are not valid declarations (a
       * compact array such as gl_out[].gl_ClipDistance is an array of
       * arrays there), and nothing refers to them any more. */
      NIR_PASS(_, nir, nir_remove_dead_variables,
               nir_var_shader_in | nir_var_shader_out, NULL);

      NIR_PASS(_, nir, nir_shader_intrinsics_pass, widen_tcs_barrier,
               nir_metadata_control_flow, NULL);
      NIR_PASS(_, nir, poly_nir_lower_sysvals);
      NIR_PASS(_, nir, nir_lower_global_vars_to_local);

      panvk_nir_make_compute_shader(nir);
      nir->info.workgroup_size[0] = shader->tess_info.tcs_output_patch_size;

      variant->own_bin = true;

      result = panvk_compile_nir(dev, nir, info->flags, &inputs, state,
                                 noperspective_varyings, &shader->desc_info,
                                 variant);
      if (result != VK_SUCCESS) {
         panvk_shader_destroy(&dev->vk, &shader->vk, pAllocator);
         return result;
      }
      break;
   }

   case MESA_SHADER_TESS_EVAL: {
      /* compile_shaders() refuses tessellation shaders with multiview. */
      assert(inputs.view_mask == 0);

      /* Transform feedback is captured by the geometry shader stage. If
       * the pipeline has none, a geometry shader that passes the outputs of
       * the evaluation shader through is bound behind it while it captures,
       * see panvk_per_arch(get_passthrough_gs)(). */
      const bool captures_xfb = info->nir->xfb_info != NULL;

      /* In front of a geometry shader, the evaluation shader runs as a
       * compute job, like a vertex shader does. */
      const bool needs_compute_tes =
         (info->next_stage_mask & VK_SHADER_STAGE_GEOMETRY_BIT) ||
         captures_xfb;

      /* Without a geometry shader, the primitive ID a fragment shader reads
       * is the one of the patch. */
      const bool feeds_primitive_id = panvk_tes_feeds_primitive_id(linked_fs);

      shader->variants[PANVK_TES_VARIANT_HW].vs.clip_distance_count =
         info->nir->info.clip_distance_array_size;

      panvk_lower_nir(dev, info->nir, info->set_layout_count,
                      info->set_layouts, info->robustness, state,
                      &shader->desc_info);

      nir_assign_io_var_locations(info->nir, nir_var_shader_out);
      panvk_lower_nir_io(info->nir);

      /* The variants are shaders of other stages, where the per-vertex
       * input variables of a tessellation evaluation shader are not valid
       * declarations, and nothing refers to them any more. */
      NIR_PASS(_, info->nir, nir_remove_dead_variables, nir_var_shader_in,
               NULL);

      shader->tess_info = (struct panvk_shader_tess_info){
         .info = panvk_nir_tess_info(info->nir),
      };

      STATIC_ASSERT(PANVK_TES_VARIANT_HW == 0);
      STATIC_ASSERT(PANVK_TES_VARIANT_SW == 1);
      const enum panvk_tes_variant last_variant =
         needs_compute_tes ? PANVK_TES_VARIANT_SW : PANVK_TES_VARIANT_HW;

      for (enum panvk_tes_variant v = 0; v <= last_variant; v++) {
         struct panvk_shader_variant *variant = &shader->variants[v];
         struct pan_compile_inputs variant_inputs = inputs;

         /* Each variant gets its own NIR, the last one the original. */
         const bool clone_nir = (v != last_variant);
         nir_shader *nir =
            clone_nir ? nir_shader_clone(NULL, info->nir) : info->nir;

         if (v == PANVK_TES_VARIANT_HW && feeds_primitive_id) {
            /* The primitives of the generated draw are numbered across
             * patches, so the shader outputs the ID of the patch for the
             * rasterizer to take, like the rasterization variant of a
             * geometry shader does. */
            nir_builder b =
               nir_builder_at(nir_after_impl(nir_shader_get_entrypoint(nir)));
            nir_store_output(&b, nir_load_primitive_id(&b), nir_imm_int(&b, 0),
                             .src_type = nir_type_uint32,
                             .io_semantics.location = VARYING_SLOT_PRIMITIVE_ID,
                             .io_semantics.num_slots = 1);
            nir->info.outputs_written |= VARYING_BIT_PRIMITIVE_ID;
         }

         if (v == PANVK_TES_VARIANT_HW) {
            /* The evaluation shader becomes the vertex shader of an indexed
             * draw the tessellator generates: the index names the patch and
             * the vertex in the patch, which is where the tessellation
             * coordinate and the outputs of the control shader are fetched
             * from. */
            NIR_PASS(_, nir, poly_nir_lower_tes, true);
            assert(nir->info.stage == MESA_SHADER_VERTEX);

            panvk_lower_replay_filter(nir);

            /* The rasterization variant of a passthrough geometry shader
             * replaces this variant while transform feedback is captured,
             * and must write the varyings the same way: keep the types the
             * compute variant and that geometry shader see. */
            if (!captures_xfb)
               pan_nir_lower_mediump_io(nir);

            NIR_PASS(_, nir, nir_recompute_io_bases, nir_var_shader_out);
         } else {
            /* The geometry shader reads the ID of the patch as its primitive
             * ID, from an output the evaluation shader writes when it knows
             * what follows. */
            nir->info.next_stage = MESA_SHADER_GEOMETRY;
         }

         NIR_PASS(_, nir, nir_opt_constant_folding);

         struct pan_varying_layout varying_layout;
         if (v == PANVK_TES_VARIANT_HW) {
            pan_varying_collect_formats(&varying_layout, nir, PAN_ARCH, false);
            pan_build_varying_layout_compact(&varying_layout, nir, PAN_ARCH);
            variant_inputs.varying_layout = &varying_layout;
         }

         if (v == PANVK_TES_VARIANT_SW) {
            if (captures_xfb) {
               result = collect_passthrough_gs_key(
                  dev, nir, feeds_primitive_id, &shader->passthrough_gs_key,
                  &shader->passthrough_gs_key_size);
               if (result != VK_SUCCESS) {
                  if (clone_nir)
                     ralloc_free(nir);
                  panvk_shader_destroy(&dev->vk, &shader->vk, pAllocator);
                  return result;
               }
            }

            /* One invocation per index of the generated draw: the index is
             * read from the buffer the tessellator wrote, and the outputs go
             * to the buffer the geometry shader reads its inputs from. */
            NIR_PASS(_, nir, poly_nir_lower_tes, false);
            NIR_PASS(_, nir, poly_nir_lower_vs_before_gs);
            NIR_PASS(_, nir, poly_nir_lower_sysvals);

            panvk_nir_make_compute_shader(nir);
         }

         variant->own_bin = true;

         result = panvk_compile_nir(dev, nir, info->flags, &variant_inputs,
                                    state, noperspective_varyings,
                                    &shader->desc_info, variant);

         if (clone_nir)
            ralloc_free(nir);

         if (result != VK_SUCCESS) {
            panvk_shader_destroy(&dev->vk, &shader->vk, pAllocator);
            return result;
         }

         /* The compute variant is dispatched with 1x1x1 workgroups, like
          * the one of a vertex shader. */
         if (v == PANVK_TES_VARIANT_SW)
            assert(variant->info.cs.allow_merging_workgroups);
      }
      break;
   }
#endif

   case MESA_SHADER_GEOMETRY: {
      /* compile_shaders() refuses geometry shaders with multiview. */
      assert(inputs.view_mask == 0);

      nir_shader *main = info->nir;

#if PAN_ARCH == 9
      shader->variants[PANVK_GS_VARIANT_RAST].vs.clip_distance_count =
         main->info.clip_distance_array_size;
#endif

      panvk_lower_nir(dev, main, info->set_layout_count,
                      info->set_layouts, info->robustness,
                      state, &shader->desc_info);

      nir_assign_io_var_locations(main, nir_var_shader_in);
      nir_assign_io_var_locations(main, nir_var_shader_out);
      panvk_lower_nir_io(main);

      /* The variants are shaders of other stages, where the per-vertex
       * input variables of a geometry shader are not valid declarations,
       * and nothing refers to them any more. */
      NIR_PASS(_, main, nir_remove_dead_variables, nir_var_shader_in, NULL);

      nir_shader *count = NULL, *rast = NULL, *xfb = NULL, *pre = NULL;
#if PAN_ARCH == 9
      /* The hardware vertex stage shades vertices more than once and only
       * those the tiler keeps: transform feedback is captured by a compute
       * variant instead of the rasterization variant. */
      NIR_PASS(_, main, poly_nir_lower_gs_xfb_cs, &count, &rast, &xfb, &pre,
               &shader->gs_info);
#else
      NIR_PASS(_, main, poly_nir_lower_gs, &count, &rast, &pre,
               &shader->gs_info);
#endif

      assert(!pre || pre->info.stage == MESA_SHADER_COMPUTE);
      assert(!xfb || xfb->info.stage == MESA_SHADER_COMPUTE);
      panvk_nir_make_compute_shader(count);
      panvk_nir_make_compute_shader(main);
      assert(rast->info.stage == MESA_SHADER_VERTEX);

      if (rast) {
#if PAN_ARCH == 9
         panvk_lower_replay_filter(rast);
#endif

         pan_nir_lower_mediump_io(rast);

         /* The GS rasterization needs proper bases later on */
         NIR_PASS(_, rast, nir_recompute_io_bases, nir_var_shader_out);
      }

      struct {
         nir_shader *in;
         struct panvk_shader_variant *out;
      } variants[] = {
         {main, &shader->variants[PANVK_GS_VARIANT_MAIN]},
         {pre, &shader->variants[PANVK_GS_VARIANT_PRE]},
         {count, &shader->variants[PANVK_GS_VARIANT_COUNT]},
         {rast, &shader->variants[PANVK_GS_VARIANT_RAST]},
         {xfb, &shader->variants[PANVK_GS_VARIANT_XFB]},
      };

      for (unsigned v = 0; v < ARRAY_SIZE(variants); ++v) {
         if (variants[v].in == NULL)
            continue;

         struct pan_compile_inputs variant_inputs = inputs;

         nir_shader *nir = variants[v].in;
         struct panvk_shader_variant *variant = variants[v].out;

         NIR_PASS(_, nir, poly_nir_lower_sysvals);
         NIR_PASS(_, nir, nir_lower_global_vars_to_local);

         variant->own_bin = true;

         struct pan_varying_layout varying_layout;
         if (variant - shader->variants == PANVK_GS_VARIANT_RAST) {
            pan_varying_collect_formats(&varying_layout, nir, PAN_ARCH, false);
            pan_build_varying_layout_compact(&varying_layout, nir, PAN_ARCH);

            /* A geometry shader that stands in for the hardware variant of
             * a vertex shader lays its varyings out the same way, for the
             * fragment shaders that were linked against that variant. Its
             * generic outputs are those of the vertex shader, so each has a
             * slot in that layout. What it writes on top (the size of the
             * points of a vertex shader that writes none) goes to a slot
             * of the hardware, which no fragment shader reads its inputs
             * from. */
            if (vs_varying_layout) {
               if (!varying_layout_is_subset(&varying_layout,
                                             vs_varying_layout)) {
                  assert(!"Passthrough GS output without a slot in the "
                          "varying layout of the vertex shader");
                  result = panvk_error(dev, VK_ERROR_UNKNOWN);
                  break;
               }

               const struct pan_varying_layout own_layout = varying_layout;

               varying_layout = *vs_varying_layout;
               varying_layout_add_hw_slots(&varying_layout, &own_layout);
               NIR_PASS(_, nir, nir_shader_intrinsics_pass,
                        remap_output_to_layout, nir_metadata_all,
                        &varying_layout);
            }

            variant_inputs.varying_layout = &varying_layout;
         }

         result = panvk_compile_nir(dev, nir, info->flags,
                                    &variant_inputs, state,
                                    noperspective_varyings, &shader->desc_info,
                                    variant);

         /* We dispatch GS compute shaders with 1x1x1 workgroups and rely on
          * workgroup merging. Nothing an application GS can do should inhibit
          * merging.
          */
         if (nir->info.stage == MESA_SHADER_COMPUTE)
            assert(variant->info.cs.allow_merging_workgroups);

         if (result != VK_SUCCESS)
            break;
      }

      /* All of the variants except MAIN are cloned shaders, so we are
       * responsible for freeing them */
      for (unsigned v = 1; v < ARRAY_SIZE(variants); ++v)
         ralloc_free(variants[v].in);

      if (result != VK_SUCCESS) {
         panvk_shader_destroy(&dev->vk, &shader->vk, pAllocator);
         return result;
      }

      break;
   }

   case MESA_SHADER_FRAGMENT: {
      struct panvk_shader_variant *variant =
         (struct panvk_shader_variant *)panvk_shader_only_variant(shader);

      nir_shader *nir = info->nir;

      if (state && state->ms && state->ms->sample_shading_enable)
         nir->info.fs.uses_sample_shading = true;

#if PAN_ARCH == 9
      bool clip_is_only_kill;
      NIR_PASS(_, nir, panvk_per_arch(nir_lower_fs_clip_distance),
               fs_clip_distances, fs_is_single_sample(state),
               &clip_is_only_kill);
      variant->fs.clip_distances = fs_clip_distances != 0;
      variant->fs.clip_is_only_kill =
         clip_is_only_kill &&
         fs_clip_distances == PANVK_FS_CLIP_DISTANCES_DYNAMIC;
#endif

      /* We need to lower input attachments before we lower descriptors */
      NIR_PASS(_, nir, panvk_per_arch(nir_lower_input_attachment_loads),
               state, &variant->fs.input_attachment_read);

      NIR_PASS(_, nir, panvk_nir_lower_tile_image,
               &variant->fs.tile_image_color_read,
               &variant->fs.tile_image_z_read,
               &variant->fs.tile_image_s_read);

      /* Lower input intrinsics for fragment shaders early to get the max
       * number of varying loads, as this number is required during descriptor
       * lowering for v9+.
       */
      nir_assign_io_var_locations(nir, nir_var_shader_in);

      /* VS (if known) decides the memory layout */
      inputs.varying_layout = vs_varying_layout;

      panvk_lower_nir(dev, nir, info->set_layout_count, info->set_layouts,
                      info->robustness, state, &shader->desc_info);

      nir_assign_io_var_locations(nir, nir_var_shader_out);
      panvk_lower_nir_io(nir);
      pan_nir_lower_mediump_io(nir);

      /* Lower FS outputs now so that we can lower load_blend_descriptor_pan
       * to a driver-provided FAU instead of using the blend descriptors
       * uploaded by the hardware.  See panvk_vX_blend.c for details.
       */
      NIR_PASS(_, nir, pan_nir_lower_fs_outputs, false, PAN_ARCH, inputs.model,
               0 /* fragcolor_nr_cbufs */);

      variant->own_bin = true;

      result = panvk_compile_nir(dev, nir, info->flags, &inputs, state,
                                 noperspective_varyings,
                                 &shader->desc_info, variant);
      if (result != VK_SUCCESS) {
         panvk_shader_destroy(&dev->vk, &shader->vk, pAllocator);
         return result;
      }

#if PAN_ARCH == 9
      fs_init_no_clip_state(variant);
#endif

      #if PAN_ARCH >= 9
      /* LD_VAR_BUF[_IMM] has a fixed-size offset, when shaders overflow
       * that they fall back to LD_VAR[_IMM] and require descriptors.
       * TODO: We could only emit descriptors that overflow the offset,
       *       saving a bit of space.
       */
      shader->desc_info.fs_varying_attr_desc_count =
         variant->info.bifrost.uses_ld_var ? nir->num_inputs : 0;
      #endif

      break;
   }

   case MESA_SHADER_COMPUTE: {
      struct panvk_shader_variant *variant =
         (struct panvk_shader_variant *)panvk_shader_only_variant(shader);

      nir_shader *nir = info->nir;

      panvk_lower_nir(dev, nir, info->set_layout_count, info->set_layouts,
                      info->robustness, state, &shader->desc_info);
      variant->own_bin = true;

      result = panvk_compile_nir(dev, nir, info->flags, &inputs, state,
                                 noperspective_varyings,
                                 &shader->desc_info, variant);
      if (result != VK_SUCCESS) {
         panvk_shader_destroy(&dev->vk, &shader->vk, pAllocator);
         return result;
      }
      break;
   }

   default:
      UNREACHABLE("Unknown shader stage");
   }

   panvk_shader_foreach_variant(shader, variant) {
      result = panvk_shader_upload(dev, variant, pAllocator);
      if (result != VK_SUCCESS) {
         panvk_shader_destroy(&dev->vk, &shader->vk, pAllocator);
         return result;
      }
   }

   *shader_out = &shader->vk;

   return result;
}

VkResult
panvk_per_arch(create_shader_from_binary)(struct panvk_device *dev,
                                          const struct pan_shader_info *info,
                                          struct pan_compute_dim local_size,
                                          const void *bin_ptr, size_t bin_size,
                                          struct panvk_shader **shader_out)
{
   struct panvk_shader *shader;
   VkResult result;

   size_t size =
      sizeof(struct panvk_shader) + sizeof(struct panvk_shader_variant) *
                                       panvk_shader_num_variants(info->stage);
   shader = vk_shader_zalloc(&dev->vk, &panvk_shader_ops, info->stage,
                             &dev->vk.alloc, size);
   if (shader == NULL)
      return panvk_error(dev, VK_ERROR_OUT_OF_HOST_MEMORY);

   assert(panvk_shader_num_variants(info->stage) == 1);

   struct panvk_shader_variant *variant = &shader->variants[0];
   variant->info = *info;
   variant->cs.local_size = local_size;
   variant->bin_ptr = bin_ptr;
   variant->bin_size = bin_size;
   variant->own_bin = false;
   variant->nir_str = NULL;
   variant->asm_str = NULL;

   result = panvk_shader_upload(dev, variant, &dev->vk.alloc);

   if (result != VK_SUCCESS) {
      panvk_shader_destroy(&dev->vk, &shader->vk, &dev->vk.alloc);
      return result;
   }

   *shader_out = shader;

   return result;
}

static VkResult
compile_shaders(struct vk_device *vk_dev, uint32_t shader_count,
                struct vk_shader_compile_info *infos,
                const struct vk_graphics_pipeline_state *state,
                const struct vk_features *enabled_features,
                const VkAllocationCallbacks *pAllocator,
                struct vk_shader **shaders_out)
{
   struct panvk_device *dev = to_panvk_device(vk_dev);
   bool use_static_noperspective = false;
   uint32_t noperspective_varyings = 0;
   unsigned fs_clip_distances = 0;
   VkResult result;
   int32_t i;

   /* multiviewGeometryShader is not supported: the compute stages that
    * emulate a geometry shader run once per draw, whatever the view mask. A
    * pipeline that combines the two anyway is invalid usage. It is refused
    * as a whole with VK_ERROR_VALIDATION_FAILED, the result for invalid
    * usage the implementation detects, before any of its stages is compiled
    * for a view mask it can't honour. */
   if (state && state->rp && state->mv->view_mask != 0) {
      for (uint32_t s = 0; s < shader_count; s++) {
         /* multiviewTessellationShader is not supported either, for the
          * same reason. */
         if (infos[s].stage == MESA_SHADER_GEOMETRY ||
             infos[s].stage == MESA_SHADER_TESS_CTRL ||
             infos[s].stage == MESA_SHADER_TESS_EVAL) {
            result = panvk_error(dev, VK_ERROR_VALIDATION_FAILED);
            i = 0;
            goto err_cleanup;
         }
      }
   }

   /* If we are linking VS and FS, we can use the static interpolation
    * qualifiers from the FS in the VS.  Vulkan runtime passes us shaders in
    * stage order, so the FS will always be last if it exists.
    */
   const nir_shader *linked_fs = NULL;
   if (infos[shader_count - 1].nir->info.stage == MESA_SHADER_FRAGMENT) {
      nir_shader *nir = infos[shader_count - 1].nir;
      noperspective_varyings = pan_nir_collect_noperspective_varyings_fs(nir);
      use_static_noperspective = true;

#if PAN_ARCH == 9
      /* The fragment shader clips, see jm/panvk_clip_distance.h: against the
       * distances of the stage in front of it if this is the one it runs
       * with, against those of whatever stage a draw pairs it with if not. */
      if (shader_count > 1 && infos[shader_count - 2].next_stage_mask ==
                                 VK_SHADER_STAGE_FRAGMENT_BIT) {
         fs_clip_distances =
            infos[shader_count - 2].nir->info.clip_distance_array_size;
      } else if (enabled_features->shaderClipDistance) {
         fs_clip_distances = PANVK_FS_CLIP_DISTANCES_DYNAMIC;
      }
#endif
      linked_fs = nir;
   }

   /* After tessellation, the primitive ID of a geometry shader is the ID of
    * the patch, which it has to be told: the stages of a pipeline that has
    * both are compiled together. */
   for (uint32_t s = 1; s < shader_count; s++) {
      if (infos[s].stage == MESA_SHADER_GEOMETRY &&
          infos[s - 1].stage == MESA_SHADER_TESS_EVAL)
         infos[s].nir->info.prev_stage = MESA_SHADER_TESS_EVAL;
   }

   /* Vulkan runtime passes us shaders in stage order */
   for (i = 0; i < shader_count; i++) {
      const uint32_t *noperspective_varyings_ptr =
         use_static_noperspective ? &noperspective_varyings : NULL;

      /* For fragment shaders, Look at the previous stage to see if we can
       * find a varying layout we can use instead of making up our own.
       */
      const struct pan_varying_layout *vs_varying_layout = NULL;
      if (infos[i].stage == MESA_SHADER_FRAGMENT && i > 0 &&
          infos[i - 1].next_stage_mask == VK_SHADER_STAGE_FRAGMENT_BIT) {
         struct panvk_shader *prev_shader =
            container_of(shaders_out[i - 1], struct panvk_shader, vk);

         /* The last geometry stage before the FS will always have a HW vertex
          * shader variant.
          */
         panvk_shader_foreach_variant(prev_shader, variant) {
            if (variant->info.stage == MESA_SHADER_VERTEX) {
               vs_varying_layout = &variant->info.varyings.formats;
               pan_varying_layout_require_layout(vs_varying_layout);
               break;
            }
         }
      }

      result = panvk_compile_shader(dev, &infos[i], state, vs_varying_layout,
                                    noperspective_varyings_ptr,
                                    fs_clip_distances, linked_fs, pAllocator,
                                    &shaders_out[i]);

      if (result != VK_SUCCESS)
         goto err_cleanup;

      /* Clean up NIR for the current shader */
      ralloc_free(infos[i].nir);
   }

   /* TODO: If we get multiple shaders here, we can perform part of the link
    * logic at compile time. */

   return VK_SUCCESS;

err_cleanup:
   /* Clean up all the shaders before this point */
   for (int32_t j = 0; j < i; j++)
      panvk_shader_destroy(&dev->vk, shaders_out[j], pAllocator);

   /* Clean up all the NIR from this point */
   for (int32_t j = i; j < shader_count; j++)
      ralloc_free(infos[j].nir);

   /* Memset the output array */
   memset(shaders_out, 0, shader_count * sizeof(*shaders_out));

   return result;
}

static simple_mtx_t compiler_mutex = SIMPLE_MTX_INITIALIZER;

void
panvk_per_arch(compiler_lock)(void)
{
   if (pan_will_dump_shaders(PAN_ARCH) || PANVK_DEBUG(NIR))
      simple_mtx_lock(&compiler_mutex);
}

void
panvk_per_arch(compiler_unlock)(void)
{
   if (pan_will_dump_shaders(PAN_ARCH) || PANVK_DEBUG(NIR))
      simple_mtx_unlock(&compiler_mutex);
}

static VkResult
panvk_compile_shaders(struct vk_device *vk_dev, uint32_t shader_count,
                      struct vk_shader_compile_info *infos,
                      const struct vk_graphics_pipeline_state *state,
                      const struct vk_features *enabled_features,
                      const VkAllocationCallbacks *pAllocator,
                      struct vk_shader **shaders_out)
{
   panvk_per_arch(compiler_lock)();

   VkResult result = compile_shaders(vk_dev, shader_count, infos, state,
                                     enabled_features, pAllocator,
                                     shaders_out);

   panvk_per_arch(compiler_unlock)();

   return result;
}

static VkResult
shader_desc_info_deserialize(struct panvk_device *dev,
                             struct blob_reader *blob,
                             struct panvk_shader *shader)
{
   shader->desc_info.used_set_mask = blob_read_uint32(blob);

#if PAN_ARCH < 9
   shader->desc_info.dyn_ubos.count = blob_read_uint32(blob);
   if (shader->desc_info.dyn_ubos.count >
       ARRAY_SIZE(shader->desc_info.dyn_ubos.map))
      return panvk_error(shader, VK_ERROR_INCOMPATIBLE_SHADER_BINARY_EXT);
   blob_copy_bytes(blob, shader->desc_info.dyn_ubos.map,
                   sizeof(*shader->desc_info.dyn_ubos.map) *
                      shader->desc_info.dyn_ubos.count);
   shader->desc_info.dyn_ssbos.count = blob_read_uint32(blob);
   if (shader->desc_info.dyn_ssbos.count >
       ARRAY_SIZE(shader->desc_info.dyn_ssbos.map))
      return panvk_error(shader, VK_ERROR_INCOMPATIBLE_SHADER_BINARY_EXT);
   blob_copy_bytes(blob, shader->desc_info.dyn_ssbos.map,
                   sizeof(*shader->desc_info.dyn_ssbos.map) *
                      shader->desc_info.dyn_ssbos.count);

   uint32_t others_count = 0;
   for (unsigned i = 0; i < ARRAY_SIZE(shader->desc_info.others.count); i++) {
      shader->desc_info.others.count[i] = blob_read_uint32(blob);
      if (shader->desc_info.others.count[i] > UINT32_MAX - others_count)
         return panvk_error(shader, VK_ERROR_INCOMPATIBLE_SHADER_BINARY_EXT);
      others_count += shader->desc_info.others.count[i];
   }

   if (others_count) {
      struct panvk_pool_alloc_info alloc_info = {
         .size = others_count * sizeof(uint32_t),
         .alignment = sizeof(uint32_t),
      };
      shader->desc_info.others.map =
         panvk_pool_alloc_mem(&dev->mempools.rw, alloc_info);
      if (!panvk_priv_mem_check_alloc(shader->desc_info.others.map))
         return panvk_error(shader, VK_ERROR_OUT_OF_DEVICE_MEMORY);

      panvk_priv_mem_write_array(shader->desc_info.others.map, 0, uint32_t,
                                 others_count, copy_table) {
         blob_copy_bytes(blob, copy_table, others_count * sizeof(*copy_table));
      }
   }
#else
   shader->desc_info.dyn_bufs.count = blob_read_uint32(blob);
   if (shader->desc_info.dyn_bufs.count >
       ARRAY_SIZE(shader->desc_info.dyn_bufs.map))
      return panvk_error(shader, VK_ERROR_INCOMPATIBLE_SHADER_BINARY_EXT);
   blob_copy_bytes(blob, shader->desc_info.dyn_bufs.map,
                   sizeof(*shader->desc_info.dyn_bufs.map) *
                      shader->desc_info.dyn_bufs.count);
   shader->desc_info.fs_varying_attr_desc_count = blob_read_uint32(blob);
#endif

   return VK_SUCCESS;
}

static VkResult
panvk_deserialize_shader_variant(struct vk_device *vk_dev,
                                 struct blob_reader *blob,
                                 const VkAllocationCallbacks *pAllocator,
                                 struct panvk_shader_variant *shader)
{
   struct panvk_device *device = to_panvk_device(vk_dev);
   struct pan_shader_info info;
   VkResult result;

   blob_copy_bytes(blob, &info, sizeof(info));
   if (blob->overrun)
      return panvk_error(device, VK_ERROR_INCOMPATIBLE_SHADER_BINARY_EXT);

   shader->info = info;
   blob_copy_bytes(blob, &shader->fau, sizeof(shader->fau));

   switch (shader->info.stage) {
   case MESA_SHADER_COMPUTE:
   case MESA_SHADER_KERNEL:
      blob_copy_bytes(blob, &shader->cs.local_size,
                      sizeof(shader->cs.local_size));
      break;

   case MESA_SHADER_FRAGMENT:
      shader->fs.earlyzs_lut = pan_earlyzs_analyze(&shader->info, PAN_ARCH);
      blob_copy_bytes(blob, &shader->fs.input_attachment_read,
                      sizeof(shader->fs.input_attachment_read));
      blob_copy_bytes(blob, &shader->fs.tile_image_color_read,
                      sizeof(shader->fs.tile_image_color_read));
      blob_copy_bytes(blob, &shader->fs.tile_image_z_read,
                      sizeof(shader->fs.tile_image_z_read));
      blob_copy_bytes(blob, &shader->fs.tile_image_s_read,
                      sizeof(shader->fs.tile_image_s_read));
#if PAN_ARCH == 9
      shader->fs.clip_distances = blob_read_uint8(blob);
      shader->fs.clip_is_only_kill = blob_read_uint8(blob);
      fs_init_no_clip_state(shader);
#endif
      break;

#if PAN_ARCH == 9
   case MESA_SHADER_VERTEX:
      shader->vs.clip_distance_count = blob_read_uint8(blob);
      break;
#endif

   default:
      break;
   }

   shader->bin_size = blob_read_uint32(blob);

   if (blob->overrun)
      return panvk_error(device, VK_ERROR_INCOMPATIBLE_SHADER_BINARY_EXT);

   shader->bin_ptr = malloc(shader->bin_size);
   if (shader->bin_ptr == NULL)
      return panvk_error(device, VK_ERROR_OUT_OF_HOST_MEMORY);

   shader->own_bin = true;
   blob_copy_bytes(blob, (void *)shader->bin_ptr, shader->bin_size);

#if PAN_ARCH < 9
   shader->data_size = blob_read_uint32(blob);

   if (shader->data_size) {
      shader->data_ptr = malloc(shader->data_size);

      if (shader->data_ptr == NULL)
         return panvk_error(device, VK_ERROR_OUT_OF_HOST_MEMORY);

      blob_copy_bytes(blob, (void *)shader->data_ptr, shader->data_size);
   }
#endif

   uint32_t nir_str_size = blob_read_uint32(blob);
   uint32_t asm_str_size = blob_read_uint32(blob);
   const char *nir_str = blob_read_bytes(blob, nir_str_size);
   const char *asm_str = blob_read_bytes(blob, asm_str_size);

   if (blob->overrun)
      return panvk_error(device, VK_ERROR_INCOMPATIBLE_SHADER_BINARY_EXT);

   if (nir_str_size > 0) {
      shader->nir_str = ralloc_strndup(NULL, nir_str, nir_str_size);
      if (shader->nir_str == NULL)
         return panvk_error(device, VK_ERROR_OUT_OF_HOST_MEMORY);
   }

   if (asm_str_size > 0) {
      shader->asm_str = strndup(asm_str, asm_str_size);
      if (shader->asm_str == NULL)
         return panvk_error(device, VK_ERROR_OUT_OF_HOST_MEMORY);
   }

   result = panvk_shader_upload(device, shader, pAllocator);

   if (result != VK_SUCCESS)
      return result;

   return result;
}

static VkResult
panvk_deserialize_shader(struct vk_device *vk_dev, struct blob_reader *blob,
                         uint32_t binary_version,
                         const VkAllocationCallbacks *pAllocator,
                         struct vk_shader **shader_out)
{
   struct panvk_device *device = to_panvk_device(vk_dev);
   struct panvk_shader *shader;
   VkResult result;

   mesa_shader_stage stage = blob_read_uint8(blob);
   if (blob->overrun)
      return vk_error(device, VK_ERROR_INCOMPATIBLE_SHADER_BINARY_EXT);

   size_t size =
      sizeof(struct panvk_shader) +
      sizeof(struct panvk_shader_variant) * panvk_shader_num_variants(stage);
   shader =
      vk_shader_zalloc(vk_dev, &panvk_shader_ops, stage, pAllocator, size);
   if (shader == NULL)
      return panvk_error(device, VK_ERROR_OUT_OF_HOST_MEMORY);

   result = shader_desc_info_deserialize(device, blob, shader);
   if (result != VK_SUCCESS) {
      panvk_shader_destroy(vk_dev, &shader->vk, pAllocator);
      return result;
   }

   if (shader->vk.stage == MESA_SHADER_GEOMETRY) {
      blob_copy_bytes(blob, &shader->gs_info, sizeof(shader->gs_info));
      shader->is_passthrough_gs = blob_read_uint8(blob) != 0;
      if (blob->overrun) {
         panvk_shader_destroy(vk_dev, &shader->vk, pAllocator);
         return vk_error(device, VK_ERROR_INCOMPATIBLE_SHADER_BINARY_EXT);
      }
   } else if (shader->vk.stage == MESA_SHADER_TESS_CTRL ||
              shader->vk.stage == MESA_SHADER_TESS_EVAL) {
      blob_copy_bytes(blob, &shader->tess_info, sizeof(shader->tess_info));
      if (blob->overrun) {
         panvk_shader_destroy(vk_dev, &shader->vk, pAllocator);
         return vk_error(device, VK_ERROR_INCOMPATIBLE_SHADER_BINARY_EXT);
      }
   }

   if (shader->vk.stage == MESA_SHADER_VERTEX ||
       shader->vk.stage == MESA_SHADER_TESS_EVAL) {
      shader->passthrough_gs_key_size = blob_read_uint32(blob);
      if (blob->overrun) {
         panvk_shader_destroy(vk_dev, &shader->vk, pAllocator);
         return vk_error(device, VK_ERROR_INCOMPATIBLE_SHADER_BINARY_EXT);
      }
      if (shader->passthrough_gs_key_size > 0) {
         shader->passthrough_gs_key = malloc(shader->passthrough_gs_key_size);
         if (!shader->passthrough_gs_key) {
            panvk_shader_destroy(vk_dev, &shader->vk, pAllocator);
            return panvk_error(device, VK_ERROR_OUT_OF_HOST_MEMORY);
         }
         blob_copy_bytes(blob, shader->passthrough_gs_key,
                         shader->passthrough_gs_key_size);

         /* The key is as long as its transform feedback outputs make it. */
         const size_t key_size = shader->passthrough_gs_key_size;
         if (blob->overrun ||
             key_size < sizeof(struct poly_passthrough_gs_key) ||
             key_size != poly_passthrough_gs_key_size(
                            shader->passthrough_gs_key->xfb_info.output_count)) {
            panvk_shader_destroy(vk_dev, &shader->vk, pAllocator);
            return vk_error(device, VK_ERROR_INCOMPATIBLE_SHADER_BINARY_EXT);
         }
      }
   }

   panvk_shader_foreach_variant(shader, variant) {
      result = panvk_deserialize_shader_variant(vk_dev, blob, pAllocator,
                                                variant);
      if (result != VK_SUCCESS) {
         panvk_shader_destroy(vk_dev, &shader->vk, pAllocator);
         return result;
      }
   }

   *shader_out = &shader->vk;

   return VK_SUCCESS;
}

static void
shader_desc_info_serialize(struct blob *blob,
                           const struct panvk_shader *shader)
{
   blob_write_uint32(blob, shader->desc_info.used_set_mask);

#if PAN_ARCH < 9
   blob_write_uint32(blob, shader->desc_info.dyn_ubos.count);
   blob_write_bytes(blob, shader->desc_info.dyn_ubos.map,
                    sizeof(*shader->desc_info.dyn_ubos.map) *
                       shader->desc_info.dyn_ubos.count);
   blob_write_uint32(blob, shader->desc_info.dyn_ssbos.count);
   blob_write_bytes(blob, shader->desc_info.dyn_ssbos.map,
                    sizeof(*shader->desc_info.dyn_ssbos.map) *
                       shader->desc_info.dyn_ssbos.count);

   unsigned others_count = 0;
   for (unsigned i = 0; i < ARRAY_SIZE(shader->desc_info.others.count); i++) {
      blob_write_uint32(blob, shader->desc_info.others.count[i]);
      others_count += shader->desc_info.others.count[i];
   }

   /* No need to wrap this one in panvk_priv_mem_readback(), because the
    * GPU is not supposed to touch it. */
   blob_write_bytes(blob,
                    panvk_priv_mem_host_addr(shader->desc_info.others.map),
                    sizeof(uint32_t) * others_count);
#else
   blob_write_uint32(blob, shader->desc_info.dyn_bufs.count);
   blob_write_bytes(blob, shader->desc_info.dyn_bufs.map,
                    sizeof(*shader->desc_info.dyn_bufs.map) *
                       shader->desc_info.dyn_bufs.count);
   blob_write_uint32(blob, shader->desc_info.fs_varying_attr_desc_count);
#endif
}

static bool
panvk_shader_serialize_variant(struct vk_device *vk_dev,
                               const struct panvk_shader_variant *shader,
                               struct blob *blob)
{
   blob_write_bytes(blob, &shader->info, sizeof(shader->info));
   blob_write_bytes(blob, &shader->fau, sizeof(shader->fau));

   switch (shader->info.stage) {
   case MESA_SHADER_COMPUTE:
   case MESA_SHADER_KERNEL:
      blob_write_bytes(blob, &shader->cs.local_size,
                       sizeof(shader->cs.local_size));
      break;

   case MESA_SHADER_FRAGMENT:
      blob_write_bytes(blob, &shader->fs.input_attachment_read,
                       sizeof(shader->fs.input_attachment_read));
      blob_write_bytes(blob, &shader->fs.tile_image_color_read,
                       sizeof(shader->fs.tile_image_color_read));
      blob_write_bytes(blob, &shader->fs.tile_image_z_read,
                       sizeof(shader->fs.tile_image_z_read));
      blob_write_bytes(blob, &shader->fs.tile_image_s_read,
                       sizeof(shader->fs.tile_image_s_read));
#if PAN_ARCH == 9
      blob_write_uint8(blob, shader->fs.clip_distances);
      blob_write_uint8(blob, shader->fs.clip_is_only_kill);
#endif
      break;

#if PAN_ARCH == 9
   case MESA_SHADER_VERTEX:
      blob_write_uint8(blob, shader->vs.clip_distance_count);
      break;
#endif

   default:
      break;
   }

   blob_write_uint32(blob, shader->bin_size);
   blob_write_bytes(blob, shader->bin_ptr, shader->bin_size);

#if PAN_ARCH < 9
   blob_write_uint32(blob, shader->data_size);
   blob_write_bytes(blob, shader->data_ptr, shader->data_size);
#endif

   /* Include the terminating NULL in the serialization */
   uint32_t nir_str_size = shader->nir_str ? strlen(shader->nir_str) + 1 : 0;
   uint32_t asm_str_size = shader->asm_str ? strlen(shader->asm_str) + 1 : 0;
   blob_write_uint32(blob, nir_str_size);
   blob_write_uint32(blob, asm_str_size);
   blob_write_bytes(blob, shader->nir_str, nir_str_size);
   blob_write_bytes(blob, shader->asm_str, asm_str_size);

   return !blob->out_of_memory;
}

static bool
panvk_shader_serialize(struct vk_device *vk_dev,
                       const struct vk_shader *vk_shader, struct blob *blob)
{
   struct panvk_shader *shader =
      container_of(vk_shader, struct panvk_shader, vk);

   blob_write_uint8(blob, vk_shader->stage);

   shader_desc_info_serialize(blob, shader);

   if (shader->vk.stage == MESA_SHADER_GEOMETRY) {
      blob_write_bytes(blob, &shader->gs_info, sizeof(shader->gs_info));
      blob_write_uint8(blob, shader->is_passthrough_gs ? 1 : 0);
   } else if (shader->vk.stage == MESA_SHADER_TESS_CTRL ||
              shader->vk.stage == MESA_SHADER_TESS_EVAL) {
      blob_write_bytes(blob, &shader->tess_info, sizeof(shader->tess_info));
   }

   if (shader->vk.stage == MESA_SHADER_VERTEX ||
       shader->vk.stage == MESA_SHADER_TESS_EVAL) {
      blob_write_uint32(blob, shader->passthrough_gs_key_size);
      if (shader->passthrough_gs_key_size > 0)
         blob_write_bytes(blob, shader->passthrough_gs_key,
                          shader->passthrough_gs_key_size);
   }

   panvk_shader_foreach_variant(shader, variant) {
      panvk_shader_serialize_variant(vk_dev, variant, blob);
   }

   return !blob->out_of_memory;
}

static VkResult
panvk_shader_get_executable_properties(
   UNUSED struct vk_device *device, const struct vk_shader *vk_shader,
   uint32_t *executable_count, VkPipelineExecutablePropertiesKHR *properties)
{
   struct panvk_shader *shader =
      container_of(vk_shader, struct panvk_shader, vk);

   VK_OUTARRAY_MAKE_TYPED(VkPipelineExecutablePropertiesKHR, out, properties,
                          executable_count);

   panvk_shader_foreach_variant(shader, variant) {
      /* Ignore absent variants */
      if (variant->bin_size == 0)
         continue;

      const char *variant_name = panvk_shader_variant_name(shader, variant);
      const char *stage_name = _mesa_shader_stage_to_string(shader->vk.stage);

      vk_outarray_append_typed(VkPipelineExecutablePropertiesKHR, &out, props)
      {
         props->stages = mesa_to_vk_shader_stage(shader->vk.stage);
         props->subgroupSize = pan_subgroup_size(PAN_ARCH);

         if (variant_name != NULL) {
            VK_PRINT_STR(props->name, "%s %s", variant_name, stage_name);
            VK_PRINT_STR(props->description, "%s %s shader", variant_name,
                         stage_name);
         } else {
            VK_COPY_STR(props->name, stage_name);
            VK_PRINT_STR(props->description, "%s shader", stage_name);
         }
      }

      if (variant->info.stage == MESA_SHADER_VERTEX &&
          variant->info.vs.secondary_offset) {
         vk_outarray_append_typed(VkPipelineExecutablePropertiesKHR, &out,
                                  props)
         {
            props->stages = mesa_to_vk_shader_stage(shader->vk.stage);
            props->subgroupSize = pan_subgroup_size(PAN_ARCH);

            if (variant_name != NULL) {
               VK_PRINT_STR(props->name, "%s %s varying", variant_name,
                            stage_name);
               VK_PRINT_STR(props->description, "%s %s varying shader",
                            variant_name, stage_name);
            } else {
               VK_PRINT_STR(props->name, "%s varying", stage_name);
               VK_PRINT_STR(props->description, "%s varying shader",
                            stage_name);
            }
         }
      }
   }

   return vk_outarray_status(&out);
}

static const struct panvk_shader_variant *
get_variant_from_executable_index(struct panvk_shader *shader,
                                  uint32_t executable_index,
                                  bool *idvs_varying)
{
   *idvs_varying = false;
   uint32_t i = 0;

   panvk_shader_foreach_variant(shader, variant) {
      /* Ignore absent variants */
      if (variant->bin_size == 0)
         continue;

      if (i == executable_index)
         return variant;

      i++;

      /* VS variants that have a separate IDVS varying shader get two indices,
       * the first for the position shader and the second for the varying
       * shader
       */
      if (variant->info.stage == MESA_SHADER_VERTEX &&
          variant->info.vs.secondary_offset) {
         if (i == executable_index) {
            *idvs_varying = true;
            return variant;
         }

         i++;
      }
   }

   return NULL;
}

static VkResult
panvk_shader_get_executable_statistics(
   UNUSED struct vk_device *device, const struct vk_shader *vk_shader,
   uint32_t executable_index, uint32_t *statistic_count,
   VkPipelineExecutableStatisticKHR *statistics)
{
   struct panvk_shader *shader =
      container_of(vk_shader, struct panvk_shader, vk);

   bool needs_vary = false;

   const struct panvk_shader_variant *variant =
      get_variant_from_executable_index(shader, executable_index, &needs_vary);
   assert(variant != NULL);

   VK_OUTARRAY_MAKE_TYPED(VkPipelineExecutableStatisticKHR, out, statistics,
                          statistic_count);

   const struct pan_stats *stats =
      needs_vary ? &variant->info.stats_idvs_varying : &variant->info.stats;

   vk_add_pan_stats(out, stats);
   return vk_outarray_status(&out);
}

static bool
write_ir_text(VkPipelineExecutableInternalRepresentationKHR *ir,
              const char *data)
{
   ir->isText = VK_TRUE;

   size_t data_len = strlen(data) + 1;

   if (ir->pData == NULL) {
      ir->dataSize = data_len;
      return true;
   }

   strncpy(ir->pData, data, ir->dataSize);
   if (ir->dataSize < data_len)
      return false;

   ir->dataSize = data_len;
   return true;
}

static VkResult
panvk_shader_get_executable_internal_representations(
   UNUSED struct vk_device *device, const struct vk_shader *vk_shader,
   uint32_t executable_index, uint32_t *internal_representation_count,
   VkPipelineExecutableInternalRepresentationKHR *internal_representations)
{
   struct panvk_shader *shader =
      container_of(vk_shader, struct panvk_shader, vk);

   VK_OUTARRAY_MAKE_TYPED(VkPipelineExecutableInternalRepresentationKHR, out,
                          internal_representations,
                          internal_representation_count);

   bool needs_vary = false;

   const struct panvk_shader_variant *variant =
      get_variant_from_executable_index(shader, executable_index, &needs_vary);
   assert(variant != NULL);

   /* XXX: Varying shader assembly */
   if (needs_vary)
      return vk_outarray_status(&out);

   bool incomplete_text = false;

   if (variant->nir_str != NULL) {
      vk_outarray_append_typed(VkPipelineExecutableInternalRepresentationKHR,
                               &out, ir)
      {
         VK_COPY_STR(ir->name, "NIR shader");
         VK_COPY_STR(ir->description,
                     "NIR shader before sending to the back-end compiler");
         if (!write_ir_text(ir, variant->nir_str))
            incomplete_text = true;
      }
   }

   if (variant->asm_str != NULL) {
      vk_outarray_append_typed(VkPipelineExecutableInternalRepresentationKHR,
                               &out, ir)
      {
         VK_COPY_STR(ir->name, "Assembly");
         VK_COPY_STR(ir->description, "Final Assembly");
         if (!write_ir_text(ir, variant->asm_str))
            incomplete_text = true;
      }
   }

   return incomplete_text ? VK_INCOMPLETE : vk_outarray_status(&out);
}

#if PAN_ARCH < 9
static mali_pixel_format
get_varying_format(mesa_shader_stage stage, gl_varying_slot loc,
                   enum pipe_format pfmt)
{
   switch (loc) {
   case VARYING_SLOT_PNTC:
   case VARYING_SLOT_PSIZ:
#if PAN_ARCH <= 6
      return (MALI_R16F << 12) | pan_get_default_swizzle(1);
#else
      return (MALI_R16F << 12) | MALI_RGB_COMPONENT_ORDER_R000;
#endif
   case VARYING_SLOT_POS:
#if PAN_ARCH <= 6
      return (MALI_SNAP_4 << 12) | pan_get_default_swizzle(4);
#else
      return (MALI_SNAP_4 << 12) | MALI_RGB_COMPONENT_ORDER_RGBA;
#endif
   default:
      assert(pfmt != PIPE_FORMAT_NONE);
      return GENX(pan_format_from_pipe_format)(pfmt)->hw;
   }
}

static inline enum panvk_varying_buf_id
varying_buf_id(gl_varying_slot loc)
{
   switch (loc) {
   case VARYING_SLOT_POS:
      return PANVK_VARY_BUF_POSITION;
   case VARYING_SLOT_PSIZ:
      return PANVK_VARY_BUF_PSIZ;
   default:
      return PANVK_VARY_BUF_GENERAL;
   }
}

static mali_pixel_format
varying_format(gl_varying_slot loc, enum pipe_format pfmt)
{
   switch (loc) {
   case VARYING_SLOT_PNTC:
   case VARYING_SLOT_PSIZ:
#if PAN_ARCH <= 6
      return (MALI_R16F << 12) | pan_get_default_swizzle(1);
#else
      return (MALI_R16F << 12) | MALI_RGB_COMPONENT_ORDER_R000;
#endif
   case VARYING_SLOT_POS:
#if PAN_ARCH <= 6
      return (MALI_SNAP_4 << 12) | pan_get_default_swizzle(4);
#else
      return (MALI_SNAP_4 << 12) | MALI_RGB_COMPONENT_ORDER_RGBA;
#endif
   default:
      return GENX(pan_format_from_pipe_format)(pfmt)->hw;
   }
}

static VkResult
emit_varying_attrs(struct panvk_pool *desc_pool,
                   const struct pan_varying_layout *varyings,
                   const unsigned *bit_sizes, const unsigned *buf_offsets,
                   struct panvk_priv_mem *mem)
{
   const unsigned varying_count = varyings->count;
   if (!varying_count) {
      *mem = (struct panvk_priv_mem){0};
      return VK_SUCCESS;
   }

   *mem = panvk_pool_alloc_desc_array(desc_pool, varying_count, ATTRIBUTE);
   if (!panvk_priv_mem_check_alloc(*mem))
      return VK_ERROR_OUT_OF_DEVICE_MEMORY;

   panvk_priv_mem_write_array(*mem, 0, struct mali_attribute_packed,
                              varying_count, attrs) {
      unsigned attr_idx = 0;

      for (unsigned i = 0; i < varying_count; i++) {
         pan_pack(&attrs[attr_idx++], ATTRIBUTE, cfg) {
            const struct pan_varying_slot *slot =
               pan_varying_layout_slot_at(varyings, i);
            if (!slot)
               continue;

            gl_varying_slot loc = slot->location;

            enum pipe_format pfmt = PIPE_FORMAT_NONE;
            bool is_hw = loc < VARYING_SLOT_VAR0;
            bool is_present = is_hw || bit_sizes[loc] != 0;

            if (is_present && !is_hw) {
               nir_alu_type base_type =
                  nir_alu_type_get_base_type(slot->alu_type);
               pfmt =
                  pan_varying_format(base_type | bit_sizes[loc], slot->ncomps);
            }

            if (!is_present) {
#if PAN_ARCH >= 7
               cfg.format =
                  (MALI_CONSTANT << 12) | MALI_RGB_COMPONENT_ORDER_0000;
#else
               cfg.format = (MALI_CONSTANT << 12) | PAN_V6_SWIZZLE(0, 0, 0, 0);
#endif
            } else {
               cfg.buffer_index = varying_buf_id(loc);
               cfg.offset = buf_offsets[loc];
               cfg.format = varying_format(loc, pfmt);
            }
            cfg.offset_enable = false;
         }
      }
   }

   return VK_SUCCESS;
}

VkResult
panvk_per_arch(link_shaders)(struct panvk_pool *desc_pool,
                             const struct panvk_shader_variant *vs,
                             const struct panvk_shader_variant *fs,
                             struct panvk_shader_link *link)
{
   unsigned buf_strides[PANVK_VARY_BUF_MAX] = {0};
   unsigned buf_offsets[VARYING_SLOT_MAX] = {0};
   unsigned buf_sizes[VARYING_SLOT_MAX] = {0};

   assert(vs && vs->info.stage == MESA_SHADER_VERTEX);
   assert(!fs || fs->info.stage == MESA_SHADER_FRAGMENT);
   const struct pan_varying_layout *vs_layout = &vs->info.varyings.formats;
   pan_varying_layout_require_layout(vs_layout);

   /* Handle the position and point size buffers explicitly, as they are
    * passed through separate buffer pointers to the tiler job.
    */
   const struct pan_varying_slot *vs_pos_slot =
      pan_varying_layout_find_slot(vs_layout, VARYING_SLOT_POS);
   const struct pan_varying_slot *vs_psiz_slot =
      pan_varying_layout_find_slot(vs_layout, VARYING_SLOT_PSIZ);

   if (vs_pos_slot) {
      buf_strides[PANVK_VARY_BUF_POSITION] = sizeof(uint32_t) * 4;
      buf_sizes[VARYING_SLOT_POS] =
         nir_alu_type_get_type_size(vs_pos_slot->alu_type);
   }
   if (vs_psiz_slot) {
      buf_strides[PANVK_VARY_BUF_PSIZ] = sizeof(uint16_t);
      buf_sizes[VARYING_SLOT_PSIZ] =
         nir_alu_type_get_type_size(vs_psiz_slot->alu_type);
   }
   buf_strides[PANVK_VARY_BUF_GENERAL] = vs_layout->generic_size_B;

   /* When no fragment shader is present we can just ignore all
    * generic varyings writes.
    */
   const uint32_t fs_var_count = fs ? fs->info.varyings.formats.count : 0;
   for (uint32_t i = 0; i < fs_var_count; i++) {
      const struct pan_varying_slot *fs_var =
         pan_varying_layout_slot_at(&fs->info.varyings.formats, i);
      if (!fs_var)
         continue;

      const gl_varying_slot pos = fs_var->location;
      /* Skip special varyings. */
      if (pos < VARYING_SLOT_VAR0)
         continue;

      /* Special buffers are handled explicitly before this loop, everything
       * else should be laid out in the general varying buffer.
       */
      assert(varying_buf_id(pos) == PANVK_VARY_BUF_GENERAL);

      const struct pan_varying_slot *vs_slot =
         pan_varying_layout_find_slot(vs_layout, fs_var->location);
      if (vs_slot) {
         buf_offsets[pos] = vs_slot->offset;
         buf_sizes[pos] = nir_alu_type_get_type_size(vs_slot->alu_type);
      }
   }

   panvk_shader_link_cleanup(link);
   VkResult result = emit_varying_attrs(desc_pool, vs_layout, buf_sizes,
                                        buf_offsets, &link->vs.attribs);
   if (result != VK_SUCCESS)
      return result;

   if (fs) {
      pan_varying_layout_require_format(&fs->info.varyings.formats);
      result = emit_varying_attrs(desc_pool, &fs->info.varyings.formats,
                                  buf_sizes, buf_offsets, &link->fs.attribs);
      if (result != VK_SUCCESS)
         return result;
   }

   memcpy(link->buf_strides, buf_strides, sizeof(link->buf_strides));
   return VK_SUCCESS;
}
#endif

static const struct vk_shader_ops panvk_shader_ops = {
   .destroy = panvk_shader_destroy,
   .serialize = panvk_shader_serialize,
   .get_executable_properties = panvk_shader_get_executable_properties,
   .get_executable_statistics = panvk_shader_get_executable_statistics,
   .get_executable_internal_representations =
      panvk_shader_get_executable_internal_representations,
};

static void
panvk_cmd_bind_shader(struct panvk_cmd_buffer *cmd, const mesa_shader_stage stage,
                      struct panvk_shader *shader)
{
   switch (stage) {
   case MESA_SHADER_COMPUTE:
      if (cmd->state.compute.shader != shader) {
         cmd->state.compute.shader = shader;
         compute_state_set_dirty(cmd, CS);
         compute_state_set_dirty(cmd, PUSH_UNIFORMS);
      }
      break;
   case MESA_SHADER_VERTEX:
      if (cmd->state.gfx.vs.shader != shader) {
         cmd->state.gfx.vs.shader = shader;
         gfx_state_set_dirty(cmd, VS);
         gfx_state_set_dirty(cmd, VS_PUSH_UNIFORMS);
      }
      break;
   case MESA_SHADER_TESS_CTRL:
      if (cmd->state.gfx.tcs.shader != shader) {
         cmd->state.gfx.tcs.shader = shader;
         gfx_state_set_dirty(cmd, TCS);
         gfx_state_set_dirty(cmd, TCS_PUSH_UNIFORMS);
      }
      break;
   case MESA_SHADER_TESS_EVAL:
      if (cmd->state.gfx.tes.shader != shader) {
         cmd->state.gfx.tes.shader = shader;
         gfx_state_set_dirty(cmd, TES);
         gfx_state_set_dirty(cmd, TES_PUSH_UNIFORMS);
      }
      break;
   case MESA_SHADER_GEOMETRY:
      if (cmd->state.gfx.gs.shader != shader) {
         cmd->state.gfx.gs.shader = shader;
         gfx_state_set_dirty(cmd, GS);
         gfx_state_set_dirty(cmd, GS_PUSH_UNIFORMS);
      }
      break;
   case MESA_SHADER_FRAGMENT:
      if (cmd->state.gfx.fs.shader != shader) {
         cmd->state.gfx.fs.shader = shader;
         gfx_state_set_dirty(cmd, FS);
         gfx_state_set_dirty(cmd, FS_PUSH_UNIFORMS);
      }
      break;
   default:
      assert(!"Unsupported stage");
      break;
   }
}

static void
panvk_cmd_bind_shaders(struct vk_command_buffer *vk_cmd, uint32_t stage_count,
                       const mesa_shader_stage *stages,
                       struct vk_shader **const shaders)
{
   struct panvk_cmd_buffer *cmd =
      container_of(vk_cmd, struct panvk_cmd_buffer, vk);

   for (uint32_t i = 0; i < stage_count; i++) {
      struct panvk_shader *shader =
         container_of(shaders[i], struct panvk_shader, vk);

      panvk_cmd_bind_shader(cmd, stages[i], shader);
   }
}

const struct vk_device_shader_ops panvk_per_arch(device_shader_ops) = {
   .get_nir_options = panvk_get_nir_options,
   .get_spirv_options = panvk_get_spirv_options,
   .preprocess_nir = panvk_preprocess_nir,
   .hash_state = panvk_hash_state,
   .compile = panvk_compile_shaders,
   .deserialize = panvk_deserialize_shader,
   .cmd_set_dynamic_graphics_state = vk_cmd_set_dynamic_graphics_state,
   .cmd_bind_shaders = panvk_cmd_bind_shaders,
};

static void
panvk_internal_shader_destroy(struct vk_device *vk_dev,
                              struct vk_shader *vk_shader,
                              const VkAllocationCallbacks *pAllocator)
{
   struct panvk_device *dev = to_panvk_device(vk_dev);
   struct panvk_internal_shader *shader =
      container_of(vk_shader, struct panvk_internal_shader, vk);

   panvk_pool_free_mem(&shader->code_mem);

#if PAN_ARCH < 9
   panvk_pool_free_mem(&shader->rsd);
#else
   panvk_pool_free_mem(&shader->spd);
#endif

   vk_shader_free(&dev->vk, pAllocator, &shader->vk);
}

static const struct vk_shader_ops panvk_internal_shader_ops = {
   .destroy = panvk_internal_shader_destroy,
};

VkResult
panvk_per_arch(create_internal_shader)(
   struct panvk_device *dev, nir_shader *nir,
   struct pan_compile_inputs *compiler_inputs,
   struct panvk_internal_shader **shader_out)
{
   struct panvk_internal_shader *shader =
      vk_shader_zalloc(&dev->vk, &panvk_internal_shader_ops, nir->info.stage,
                       NULL, sizeof(*shader));
   if (shader == NULL)
      return panvk_error(dev, VK_ERROR_OUT_OF_HOST_MEMORY);

   VkResult result;
   struct util_dynarray binary;

   panvk_per_arch(compiler_lock)();

   pan_postprocess_nir(nir, compiler_inputs, &shader->info);

   util_dynarray_init(&binary, nir);
   pan_shader_compile(nir, compiler_inputs, &binary, &shader->info);

   panvk_per_arch(compiler_unlock)();

   unsigned bin_size = util_dynarray_num_elements(&binary, uint8_t);
   if (bin_size) {
      shader->code_mem = panvk_pool_upload_aligned(&dev->mempools.exec,
                                                   binary.data, bin_size, 128);
      if (!panvk_priv_mem_check_alloc(shader->code_mem)) {
         result = panvk_error(dev, VK_ERROR_OUT_OF_DEVICE_MEMORY);
         goto err_free_shader;
      }
   }

   *shader_out = shader;
   return VK_SUCCESS;

err_free_shader:
   vk_shader_free(&dev->vk, NULL, &shader->vk);
   return result;
}

static VkResult
create_shader(struct panvk_device *dev, nir_shader *nir,
              const struct pan_varying_layout *vs_varying_layout,
              struct panvk_shader **shader_out)
{
   const struct vk_pipeline_robustness_state rs = {
      .images = VK_PIPELINE_ROBUSTNESS_IMAGE_BEHAVIOR_DISABLED_EXT,
      .storage_buffers = VK_PIPELINE_ROBUSTNESS_BUFFER_BEHAVIOR_DISABLED_EXT,
      .uniform_buffers = VK_PIPELINE_ROBUSTNESS_BUFFER_BEHAVIOR_DISABLED_EXT,
      .vertex_inputs = VK_PIPELINE_ROBUSTNESS_BUFFER_BEHAVIOR_DISABLED_EXT,
   };

   struct vk_shader_compile_info info = {
      .stage = nir->info.stage,
      .nir = nir,
      .robustness = &rs,
   };

   panvk_preprocess_nir(dev->vk.physical, nir, &rs);

   struct vk_shader *vk_shader;
   VkResult result = panvk_compile_shader(dev, &info, NULL, vs_varying_layout,
                                          NULL, 0, NULL, NULL, &vk_shader);
   if (result != VK_SUCCESS)
      return result;

   *shader_out = container_of(vk_shader, struct panvk_shader, vk);

   return VK_SUCCESS;
}

VkResult panvk_per_arch(create_shader)(
   struct panvk_device *dev, nir_shader *nir, struct panvk_shader **shader_out)
{
   return create_shader(dev, nir, NULL, shader_out);
}

#if PAN_ARCH == 9
/*
 * Passthrough geometry shaders
 * ============================
 *
 * Transform feedback is captured by the geometry shader stage (src/poly).
 * When the last stage of a draw that captures is a vertex shader or a
 * tessellation evaluation shader, a geometry shader that passes its outputs
 * through stands in. It derives from that shader
 * (struct panvk_shader::passthrough_gs_key) and from the primitives the draw
 * feeds it, so it is built when the first such draw is recorded, and kept by
 * the device, like Honeykrisp does (hk_handle_passthrough_gs() in
 * src/asahi/vulkan/hk_cmd_draw.c).
 *
 * Its rasterization variant replaces the hardware variant of the shader in
 * front of it, and takes the varying layout of that variant.
 */
struct panvk_passthrough_gs_cache_key {
   struct pan_varying_layout layout;
   size_t size;
   struct poly_passthrough_gs_key key;
};

static uint32_t
passthrough_gs_key_hash(const void *data)
{
   const struct panvk_passthrough_gs_cache_key *k = data;
   uint32_t hash = _mesa_hash_data(&k->layout, sizeof(k->layout));

   return _mesa_hash_data_with_seed(&k->key, k->size, hash);
}

static bool
passthrough_gs_key_equals(const void *a_, const void *b_)
{
   const struct panvk_passthrough_gs_cache_key *a = a_;
   const struct panvk_passthrough_gs_cache_key *b = b_;

   return a->size == b->size &&
          memcmp(&a->layout, &b->layout, sizeof(a->layout)) == 0 &&
          memcmp(&a->key, &b->key, a->size) == 0;
}

void
panvk_per_arch(cleanup_passthrough_gs_cache)(struct panvk_device *dev)
{
   if (!dev->jm.passthrough_gs.ht)
      return;

   hash_table_foreach(dev->jm.passthrough_gs.ht, entry) {
      struct panvk_shader *gs = entry->data;

      panvk_shader_destroy(&dev->vk, &gs->vk, NULL);
      free((void *)entry->key);
   }

   _mesa_hash_table_destroy(dev->jm.passthrough_gs.ht, NULL);
   dev->jm.passthrough_gs.ht = NULL;
}

const struct panvk_shader *
panvk_per_arch(get_passthrough_gs)(struct panvk_device *dev,
                                   const struct panvk_shader *last,
                                   enum mesa_prim prim)
{
   assert(last->passthrough_gs_key);

   const struct panvk_shader_variant *hw_variant =
      last->vk.stage == MESA_SHADER_TESS_EVAL ? panvk_hw_tes_variant(last)
                                              : panvk_hw_vs_variant(last);
   const size_t key_size = last->passthrough_gs_key_size;
   struct panvk_passthrough_gs_cache_key *key = calloc(
      1, offsetof(struct panvk_passthrough_gs_cache_key, key) + key_size);
   if (!key)
      return NULL;

   key->layout = hw_variant->info.varyings.formats;
   key->size = key_size;
   memcpy(&key->key, last->passthrough_gs_key, key_size);
   key->key.prim = u_decomposed_prim(prim);

   const struct panvk_shader *gs = NULL;

   simple_mtx_lock(&dev->jm.passthrough_gs.lock);

   if (!dev->jm.passthrough_gs.ht) {
      dev->jm.passthrough_gs.ht = _mesa_hash_table_create(
         NULL, passthrough_gs_key_hash, passthrough_gs_key_equals);
   }

   struct hash_entry *entry =
      dev->jm.passthrough_gs.ht
         ? _mesa_hash_table_search(dev->jm.passthrough_gs.ht, key)
         : NULL;
   if (entry) {
      gs = entry->data;
      free(key);
   } else if (dev->jm.passthrough_gs.ht) {
      nir_builder b = nir_builder_init_simple_shader(
         MESA_SHADER_GEOMETRY,
         pan_get_nir_shader_compiler_options(PAN_ARCH, MESA_SHADER_GEOMETRY,
                                             false),
         "passthrough GS");
      struct panvk_shader *new_gs = NULL;

      poly_nir_passthrough_gs(&b, &key->key);

      panvk_per_arch(compiler_lock)();
      const VkResult result =
         create_shader(dev, b.shader, &key->layout, &new_gs);
      panvk_per_arch(compiler_unlock)();
      ralloc_free(b.shader);

      if (result == VK_SUCCESS) {
         new_gs->is_passthrough_gs = true;
         _mesa_hash_table_insert(dev->jm.passthrough_gs.ht, key, new_gs);
         gs = new_gs;
      } else {
         free(key);
      }
   } else {
      free(key);
   }

   simple_mtx_unlock(&dev->jm.passthrough_gs.lock);
   return gs;
}

VkResult
panvk_per_arch(create_clip_distance_fs)(struct panvk_device *dev,
                                        struct panvk_shader **shader_out)
{
   const struct vk_pipeline_robustness_state rs = {
      .images = VK_PIPELINE_ROBUSTNESS_IMAGE_BEHAVIOR_DISABLED_EXT,
      .storage_buffers = VK_PIPELINE_ROBUSTNESS_BUFFER_BEHAVIOR_DISABLED_EXT,
      .uniform_buffers = VK_PIPELINE_ROBUSTNESS_BUFFER_BEHAVIOR_DISABLED_EXT,
      .vertex_inputs = VK_PIPELINE_ROBUSTNESS_BUFFER_BEHAVIOR_DISABLED_EXT,
   };
   const enum panvk_meta_object_key_type key =
      PANVK_META_OBJECT_KEY_CLIP_DISTANCE_FS;

   nir_builder b = nir_builder_init_simple_shader(
      MESA_SHADER_FRAGMENT,
      pan_get_nir_shader_compiler_options(PAN_ARCH, MESA_SHADER_FRAGMENT,
                                          false),
      "panvk-clip-distance-fs");
   PAN_NIR_SET_BLAKE3_INTERNAL(b.shader, &key);

   struct vk_shader_compile_info info = {
      .stage = MESA_SHADER_FRAGMENT,
      .nir = b.shader,
      .robustness = &rs,
   };

   panvk_per_arch(compiler_lock)();
   panvk_preprocess_nir(dev->vk.physical, b.shader, &rs);

   struct vk_shader *vk_shader;
   VkResult result =
      panvk_compile_shader(dev, &info, NULL, NULL, NULL,
                           PANVK_FS_CLIP_DISTANCES_DYNAMIC, NULL, NULL,
                           &vk_shader);
   panvk_per_arch(compiler_unlock)();
   ralloc_free(b.shader);

   if (result != VK_SUCCESS)
      return result;

   struct panvk_shader *shader =
      container_of(vk_shader, struct panvk_shader, vk);
   struct panvk_shader_variant *variant =
      (struct panvk_shader_variant *)panvk_shader_only_variant(shader);

   variant->fs.clip_distances_only = true;
   *shader_out = shader;
   return VK_SUCCESS;
}
#endif
