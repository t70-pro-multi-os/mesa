/*
 * Copyright © 2026 lexia lim
 * SPDX-License-Identifier: MIT
 */

#include "genxml/gen_macros.h"

#include "panvk_robust2.h"
#include "panvk_shader.h"

#include "compiler/pan_compiler.h"
#include "compiler/pan_nir.h"
#include "nir_builder.h"
#include "vk_pipeline.h"

#if PAN_ARCH != 9
#error "This file is only meant for Valhall GPUs with a JM frontend"
#endif

/* Shader side of robustBufferAccess2 on v9, see jm/panvk_robust2.h. */

/* Resource table through which the shader reads descriptors as data, see
 * pan_nir_load_va_desc(). */
#define PANVK_DESC_TABLE_RAW 62

static bool
is_robust2(VkPipelineRobustnessBufferBehaviorEXT behavior)
{
   return behavior ==
          VK_PIPELINE_ROBUSTNESS_BUFFER_BEHAVIOR_ROBUST_BUFFER_ACCESS_2_EXT;
}

/* UBO and SSBO loads take a vec2 index, resource handle and array index (see
 * valhall_pack_buf_idx()). Size of the range behind it, as written in its
 * buffer descriptor: rounded up to robustUniformBufferAccessSizeAlignment or
 * robustStorageBufferAccessSizeAlignment, as the specification allows. */
static nir_def *
load_buffer_size(nir_builder *b, nir_def *index)
{
   nir_def *handle =
      nir_iadd(b, nir_channel(b, index, 0), nir_channel(b, index, 1));

   return pan_nir_load_va_desc(b, 1, 32, handle, 1 * 4);
}

static bool
lower_buffer_load(nir_builder *b, nir_intrinsic_instr *intr)
{
   nir_def *index = intr->src[0].ssa;

   /* The descriptor lowering emits loads of its own with a packed handle. */
   if (index->num_components != 2)
      return false;

   /* Inline uniform blocks are read from their descriptor set through the
    * raw descriptor table, see jm/panvk_robust2.h. */
   const nir_scalar h = nir_scalar_resolved(index, 0);
   if (nir_scalar_is_const(h) &&
       pan_res_handle_get_table(nir_scalar_as_uint(h)) == PANVK_DESC_TABLE_RAW)
      return false;

   b->cursor = nir_before_instr(&intr->instr);

   const unsigned access_size =
      intr->def.num_components * intr->def.bit_size / 8;
   nir_def *size = load_buffer_size(b, index);
   nir_def *offset = intr->src[1].ssa;
   nir_def *in_bounds =
      nir_iand(b, nir_ult(b, offset, size),
               nir_uge_imm(b, nir_isub(b, size, offset), access_size));

   /* Out of bounds, load from the start of the range instead, so that the
    * hardware only sees an out-of-bounds access when the range is smaller
    * than the load. Offset 0 has the alignment the load claims only if
    * align_offset is zero, otherwise the claim drops to what align_offset
    * guarantees. */
   nir_src_rewrite(&intr->src[1],
                   nir_bcsel(b, in_bounds, offset, nir_imm_int(b, 0)));
   const unsigned align_offset = nir_intrinsic_align_offset(intr);
   if (align_offset != 0)
      nir_intrinsic_set_align(intr, 1u << (ffs(align_offset) - 1), 0);
   if (nir_intrinsic_has_range_base(intr)) {
      nir_intrinsic_set_range_base(intr, 0);
      nir_intrinsic_set_range(intr, ~0u);
   }

   b->cursor = nir_after_instr(&intr->instr);
   nir_def *zero =
      nir_imm_zero(b, intr->def.num_components, intr->def.bit_size);
   nir_def *res = nir_bcsel(b, in_bounds, &intr->def, zero);
   nir_def_rewrite_uses_after(&intr->def, res);
   return true;
}

/* Texel buffer descriptors are buffer descriptors with the size in bytes and
 * the size of a texel as stride (pan_buffer_texture_emit()). A null
 * descriptor has both at zero and has no texel in bounds. */
static nir_def *
texel_buffer_in_bounds(nir_builder *b, nir_def *handle, nir_def *texel)
{
   nir_def *size = pan_nir_load_va_desc(b, 1, 32, handle, 1 * 4);
   nir_def *stride = pan_nir_load_va_desc(b, 1, 32, handle, 4 * 4);

   return nir_iand(b, nir_ieq_imm(b, nir_umul_high(b, texel, stride), 0),
                   nir_ult(b, nir_imul(b, texel, stride), size));
}

/* Whether the conversion of a texel buffer descriptor fills the alpha
 * channel with one, i.e. whether the format has no alpha. The component
 * order is the low part of the pixel format. */
static nir_def *
texel_format_has_no_alpha(nir_builder *b, nir_def *handle)
{
   nir_def *order =
      nir_iand_imm(b, pan_nir_load_va_buf_cvt(b, handle), BITFIELD_MASK(12));

   /* RGB1, GRB1, BGR1, 1RGB, 1GRB and 1BGR. */
   nir_def *rgb1 =
      nir_iand(b, nir_uge_imm(b, order, MALI_RGB_COMPONENT_ORDER_RGB1),
               nir_ult_imm(b, order, MALI_RGB_COMPONENT_ORDER_1BGR + 1));

   return nir_ior(
      b, rgb1,
      nir_ior(b, nir_ieq_imm(b, order, MALI_RGB_COMPONENT_ORDER_RRR1),
              nir_ieq_imm(b, order, MALI_RGB_COMPONENT_ORDER_0001)));
}

/* Value of an out-of-bounds formatted load: zeros, and one in alpha when the
 * format has no alpha channel. */
static nir_def *
formatted_oob_value(nir_builder *b, nir_def *no_alpha, unsigned num_components,
                    unsigned bit_size, nir_alu_type dest_type)
{
   nir_def *zero = nir_imm_zero(b, 1, bit_size);
   nir_def *comps[NIR_MAX_VEC_COMPONENTS];

   for (unsigned i = 0; i < num_components; i++)
      comps[i] = zero;

   if (num_components == 4) {
      nir_def *one = nir_alu_type_get_base_type(dest_type) == nir_type_float
                        ? nir_imm_floatN_t(b, 1.0, bit_size)
                        : nir_imm_intN_t(b, 1, bit_size);
      comps[3] = nir_bcsel(b, no_alpha, one, zero);
   }

   return nir_vec(b, comps, num_components);
}

/* Run instr only if in_bounds, its result is zero otherwise. */
static void
predicate_instr(nir_builder *b, nir_intrinsic_instr *intr, nir_def *in_bounds)
{
   const bool has_dest = nir_intrinsic_infos[intr->intrinsic].has_dest;
   nir_def *zero = NULL, *res = NULL;

   if (has_dest)
      zero = nir_imm_zero(b, intr->def.num_components, intr->def.bit_size);

   nir_push_if(b, in_bounds);
   {
      nir_instr *clone = nir_instr_clone(b->shader, &intr->instr);
      nir_builder_instr_insert(b, clone);
      if (has_dest)
         res = &nir_instr_as_intrinsic(clone)->def;
   }
   nir_pop_if(b, NULL);

   if (has_dest)
      nir_def_rewrite_uses(&intr->def, nir_if_phi(b, res, zero));

   nir_instr_remove(&intr->instr);
}

/* imageLoad(), imageStore() and image atomics on storage texel buffers. */
static bool
lower_storage_texel_buffer(nir_builder *b, nir_intrinsic_instr *intr)
{
   if (nir_intrinsic_image_dim(intr) != GLSL_SAMPLER_DIM_BUF)
      return false;

   b->cursor = nir_before_instr(&intr->instr);

   nir_def *handle = intr->src[0].ssa;
   nir_def *coord = intr->src[1].ssa;
   nir_def *texel = nir_channel(b, coord, 0);
   nir_def *in_bounds = texel_buffer_in_bounds(b, handle, texel);

   if (intr->intrinsic != nir_intrinsic_image_load) {
      /* Out-of-bounds stores and atomics don't happen. */
      predicate_instr(b, intr, in_bounds);
      return true;
   }

   /* Out of bounds, load texel 0 instead and replace the result. */
   nir_src_rewrite(&intr->src[1],
                   nir_vector_insert_imm(
                      b, coord, nir_bcsel(b, in_bounds, texel, nir_imm_int(b, 0)),
                      0));

   b->cursor = nir_after_instr(&intr->instr);
   nir_def *oob = formatted_oob_value(
      b, texel_format_has_no_alpha(b, handle), intr->def.num_components,
      intr->def.bit_size, nir_intrinsic_dest_type(intr));
   nir_def *res = nir_bcsel(b, in_bounds, &intr->def, oob);
   nir_def_rewrite_uses_after(&intr->def, res);
   return true;
}

/* texelFetch() on uniform texel buffers. */
static bool
lower_uniform_texel_buffer(nir_builder *b, nir_tex_instr *tex)
{
   if (tex->sampler_dim != GLSL_SAMPLER_DIM_BUF || tex->op != nir_texop_txf)
      return false;

   const int handle_idx =
      nir_tex_instr_src_index(tex, nir_tex_src_texture_handle);
   const int coord_idx = nir_tex_instr_src_index(tex, nir_tex_src_coord);
   assert(handle_idx >= 0 && coord_idx >= 0);

   b->cursor = nir_before_instr(&tex->instr);

   nir_def *handle = tex->src[handle_idx].src.ssa;
   nir_def *coord = tex->src[coord_idx].src.ssa;
   nir_def *texel = nir_channel(b, coord, 0);
   nir_def *in_bounds = texel_buffer_in_bounds(b, handle, texel);

   nir_src_rewrite(&tex->src[coord_idx].src,
                   nir_vector_insert_imm(
                      b, coord, nir_bcsel(b, in_bounds, texel, nir_imm_int(b, 0)),
                      0));

   b->cursor = nir_after_instr(&tex->instr);
   nir_def *oob = formatted_oob_value(
      b, texel_format_has_no_alpha(b, handle), tex->def.num_components,
      tex->def.bit_size, tex->dest_type);
   nir_def *res = nir_bcsel(b, in_bounds, &tex->def, oob);
   nir_def_rewrite_uses_after(&tex->def, res);
   return true;
}

static bool
lower_robust2_instr(nir_builder *b, nir_instr *instr, void *data)
{
   const struct vk_pipeline_robustness_state *rs = data;

   if (instr->type == nir_instr_type_tex) {
      if (!is_robust2(rs->uniform_buffers))
         return false;

      return lower_uniform_texel_buffer(b, nir_instr_as_tex(instr));
   }

   if (instr->type != nir_instr_type_intrinsic)
      return false;

   nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
   switch (intr->intrinsic) {
   case nir_intrinsic_load_ubo:
      return is_robust2(rs->uniform_buffers) && lower_buffer_load(b, intr);

   case nir_intrinsic_load_ssbo:
      return is_robust2(rs->storage_buffers) && lower_buffer_load(b, intr);

   case nir_intrinsic_image_load:
   case nir_intrinsic_image_store:
   case nir_intrinsic_image_atomic:
   case nir_intrinsic_image_atomic_swap:
      return is_robust2(rs->storage_buffers) &&
             lower_storage_texel_buffer(b, intr);

   default:
      return false;
   }
}

/* Must run after the descriptor lowering, which gives texel buffer accesses
 * their resource handle, and before the UBO/SSBO indices are packed. SSBO
 * stores and atomics are checked by nir_lower_robust_access() for both
 * robustness levels. */
bool
panvk_per_arch(nir_lower_robust2)(nir_shader *nir,
                                  const struct vk_pipeline_robustness_state *rs)
{
   if (!is_robust2(rs->uniform_buffers) && !is_robust2(rs->storage_buffers))
      return false;

   return nir_shader_instructions_pass(nir, lower_robust2_instr,
                                       nir_metadata_none, (void *)rs);
}

static nir_def *
attrib_mask_bit(nir_builder *b, nir_def *mask, unsigned loc)
{
   return nir_ine_imm(b, nir_iand_imm(b, mask, BITFIELD_BIT(loc)), 0);
}

/* Whether the attribute at location loc is in bounds for the vertex being
 * shaded, see jm/panvk_robust2.h. The element is the one the attribute fetch
 * uses: the raw vertex ID, or the zero-based instance ID plus the base
 * instance, which the hardware folds in the descriptor offset. */
static nir_def *
vs_input_in_bounds(nir_builder *b, unsigned loc)
{
   nir_def *per_instance =
      load_sysval(b, graphics, 32, vs_robust2.per_instance);
   nir_def *unbounded = load_sysval(b, graphics, 32, vs_robust2.unbounded);
   nir_def *elements =
      load_sysval(b, graphics, 32, vs_robust2.attribs[loc].elements);
   nir_def *divisor =
      load_sysval(b, graphics, 32, vs_robust2.attribs[loc].divisor);

   nir_def *vertex_in = nir_ult(b, nir_load_raw_vertex_id(b), elements);

   /* firstInstance + instance / divisor < elements, that is
    * instance < (elements - firstInstance) * divisor for a non-zero divisor,
    * firstInstance < elements otherwise. */
   nir_def *base_instance = nir_load_base_instance(b);
   nir_def *avail =
      nir_bcsel(b, nir_ult(b, base_instance, elements),
                nir_isub(b, elements, base_instance), nir_imm_int(b, 0));
   nir_def *instances_in =
      nir_ior(b, nir_ine_imm(b, nir_umul_high(b, avail, divisor), 0),
              nir_ult(b, nir_load_instance_id(b), nir_imul(b, avail, divisor)));
   nir_def *instance_in = nir_bcsel(b, nir_ieq_imm(b, divisor, 0),
                                    nir_ine_imm(b, avail, 0), instances_in);

   return nir_ior(b, attrib_mask_bit(b, unbounded, loc),
                  nir_bcsel(b, attrib_mask_bit(b, per_instance, loc),
                            instance_in, vertex_in));
}

static bool
lower_vs_input(nir_builder *b, nir_intrinsic_instr *intr, UNUSED void *data)
{
   if (intr->intrinsic != nir_intrinsic_load_input)
      return false;

   /* Indirect input indexing is lowered to if-else trees before this runs. */
   assert(nir_src_is_const(intr->src[0]));
   const unsigned loc =
      nir_intrinsic_base(intr) + nir_src_as_uint(intr->src[0]);
   assert(loc < MAX_VS_ATTRIBS);

   b->cursor = nir_before_instr(&intr->instr);
   nir_def *in_bounds = vs_input_in_bounds(b, loc);

   /* Out of bounds: zeros, and one in alpha if the format has no alpha.
    * The components a 64-bit format lacks are undefined, zero will do. */
   b->cursor = nir_after_instr(&intr->instr);
   const unsigned bit_size = intr->def.bit_size;
   const unsigned first = nir_intrinsic_component(intr);
   nir_def *zero = nir_imm_zero(b, 1, bit_size);
   nir_def *comps[NIR_MAX_VEC_COMPONENTS];

   for (unsigned i = 0; i < intr->def.num_components; i++)
      comps[i] = zero;

   if (bit_size <= 32 && first <= 3 && first + intr->def.num_components > 3) {
      nir_def *no_alpha = attrib_mask_bit(
         b, load_sysval(b, graphics, 32, vs_robust2.no_alpha), loc);
      nir_alu_type dest_type = nir_intrinsic_dest_type(intr);
      nir_def *one = nir_alu_type_get_base_type(dest_type) == nir_type_float
                        ? nir_imm_floatN_t(b, 1.0, bit_size)
                        : nir_imm_intN_t(b, 1, bit_size);
      comps[3 - first] = nir_bcsel(b, no_alpha, one, zero);
   }

   nir_def *oob = nir_vec(b, comps, intr->def.num_components);
   nir_def *res = nir_bcsel(b, in_bounds, &intr->def, oob);
   nir_def_rewrite_uses_after(&intr->def, res);
   return true;
}

/* Vertex attribute bounds for a vertex shader whose vertex input robustness
 * is robustBufferAccess2. Runs on load_input, before the attribute loads are
 * lowered to the hardware fetch. */
bool
panvk_per_arch(nir_lower_robust2_vs_inputs)(nir_shader *nir)
{
   assert(nir->info.stage == MESA_SHADER_VERTEX);

   return nir_shader_intrinsics_pass(nir, lower_vs_input,
                                     nir_metadata_control_flow, NULL);
}
